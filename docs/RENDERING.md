# RENDERING — architecture, state, lessons & roadmap of the 3D renderer

> The single reference for Meadows' graphics stack. It consolidates six
> former documents (2026-07-26); their full brick-by-brick journals are
> preserved under `docs/archive/` — this file keeps the *state, the
> decisions with their why, the durable lessons, and what remains*.
> Read this before touching `engine/rhi/`, `engine/render/` (incl. the
> `WorldRenderer` orchestrator), or `LandscapeScene::render`.

## 0. Archive map

| Archived doc (`docs/archive/`) | Superseded by section |
|---|---|
| `VULKAN.md` — Vulkan/MoltenVK backend journal (V0→V8) | §1 RHI & backends, §4 Performance, §5 Lessons |
| `3D-RENDERER.md` — landscape renderer bricks 1–34 | §2 Frame & systems, §6 Roadmap |
| `LIGHTING.md` — light architecture + clustered chantier | §3.1–3.3 |
| `RADIANCE-CASCADES.md` — GI chantier (G0→G8) | §3.4 |
| `VOLUMETRIC.md` — fog-as-lighting (V1→V4, H1→H4) | §3.5–3.6 |
| `GPU-PERF.md` — measurement tooling + perf chantiers (P/PG series) | §4, §6 |

Exact §/brick numbers cited by older code comments refer to the archived
files; the sections below carry everything still load-bearing.

## 1. RHI & backends

**Vulkan is the final renderer** (decision 2026-07-12, confirmed by the
memory `renderer-backend-lineup`): GL 4.6 stays as the PC fallback, a
GL 4.1 low-spec mode is a someday-item, macOS is Vulkan-only (via
MoltenVK). Backend selection is **runtime** (`rhi::Device::create`
factory, preference chain Vulkan→GL); OS selection is compile-time
(CLAUDE.md §3.1). Everything goes through `engine/rhi/` — no gameplay,
world or UI code touches a graphics API.

### 1.1 Interface shape

Explicit, Vulkan-shaped concepts: command buffer, pipeline state objects
(depth/cull/blend/bias/wireframe/topology), bind groups (list of writes,
push-descriptor style), render passes (dynamic rendering — no VkRenderPass
objects), samplers (incl. comparison/PCF), texture arrays & 3D volumes,
mip control, `copyTexture`/`copyBuffer`, per-feature `DeviceCaps` (systems
gate on flags, never on API versions). Compute extension:
`BufferUsage::Storage` (+ `readback` staging buffers),
`createComputePipeline`, `dispatch`, storage images with mip selection.

**Barriers are scoped** (parallelism chantier PG1): `memoryBarrier(dst)`
takes `BarrierStage_{Compute,Fragment,Vertex,Transfer,All}` — the
destination scope is what *permits* the GPU to overlap independent passes;
the historical no-arg overload is the serialize-everything `All`.
`readBarrier(src)` is the execution-only WAR fence (prior reads finish
before subsequent compute writes; no-op on GL where ordering is implicit).

**Async compute** (PG3): `caps().asyncCompute` + `asyncComputeCmd()` /
`endAsyncCompute()` — a second command buffer submitted to a dedicated
compute-capable queue family *after* the frame's graphics (it waits it via
a timeline semaphore) and awaited by the *next* frame's consumers at their
consuming stages only (fragment / compute / depth-writes; vertex and
transfer overlap freely). While the async window is open, `updateBuffer`
staging copies are routed into the compute CB (they execute on the compute
queue, ordered with the chain that reads them). Resources are created with
CONCURRENT sharing across the two families (prototype simplicity; Metal
ignores it, PC pays a minor bandwidth cost — refine to EXCLUSIVE +
ownership transfers post-demo if a PC re-baseline justifies it).

### 1.2 Vulkan backend — settled decisions (bring-up V0→V8)

- **One GLSL corpus for both backends.** shaderc compiles GLSL 460 →
  SPIR-V at *runtime* (hot-reload preserved). The corpus was already
  explicit (`layout(binding=)`, std140/430); the only divergences were
  varying locations (numbered) and `gl_VertexID` (`compat.glsl`, keyed on
  the `VULKAN` predefine). GL needs no injection.
- **Binding remap by descriptor class**: GL has separate namespaces for
  UBO/sampler/SSBO/image bindings, Vulkan has one per set. The backend
  rewrites `binding = N` into per-class ranges while compiling, and that
  rewrite doubles as the reflection that builds pipeline layouts
  (`ShaderDesc::uniformBlocks/samplers` are GL-4.1-only and ignored here).
- **Dynamic rendering + push descriptors** (both verified on MoltenVK) —
  no render-pass/framebuffer/descriptor-pool objects; a bind group is a
  list of writes pushed against the bound pipeline's layout.
- **Coordinate conventions absorbed in the backend**: Y-flip via
  negative-height viewport (front-face inverted at pipeline build to keep
  GL winding semantics); depth 0..1 everywhere —
  `GLM_FORCE_DEPTH_ZERO_TO_ONE` with GL adopting the convention through
  `glClipControl(GL_ZERO_TO_ONE)`.
- **Swapchain B8G8R8A8_UNORM (not sRGB)** — the tonemap owns gamma.
- **VMA** for memory; **mini deletion queue** (destroy after
  `kFramesInFlight` frames, fence-proven; mid-recording destroys are the
  reason a plain `vkDeviceWaitIdle` is not enough).
- **`recordHostUpdate`** (the V7e lesson, see §5): while a frame records,
  dynamic-buffer updates go through a staged `vkCmdCopyBuffer` *in the
  frame's command buffer*, barriered both ways — in-place writes raced the
  in-flight frame (CSM matrices flipped mid-frame → flickering shadow
  plates). In-place remains only for init/tools and inside-pass updates
  (ImGui vertex streams). The two barriers are **scoped to the buffer's
  declared usage** (`bufferReadScope`: vertex → VERTEX_INPUT, uniform →
  the shader stages, …), not a fixed all-read mask — the PG1 principle
  applied to uploads. The staging is a slice of a **persistent-mapped
  staging ring** (one per frame slot, reset fence-proven in beginFrame,
  growth parks the old buffer in the deletion queue): the former P6
  lever — no more per-update `vmaCreateBuffer` + deletion-queue entry.
- **`StoreOp` on render passes**: `RenderPassDesc.storeOp/depthStoreOp`
  (default Store) map to `STORE_OP_DONT_CARE` for transient attachments —
  on a tiled GPU (M1) a DontCare attachment never leaves the tile. First
  user: the reflection pass's depth (mirror-only scaffolding). GL 4.3+
  maps it to `glInvalidateFramebuffer`; GL 4.1 silently keeps Store.
- **Per-queue GPU timestamps**: a second query pool serves the async
  compute stream (reset at the top of the compute cb — same-queue
  ordering with its writes; harvest rides the slot's timeline wait). The
  rc* scopes are measurable in async mode — first reading on M1:
  inject 3.0 / build 2.5 / merge 3.3 ms, ~8.9 ms of async chain that was
  invisible. `GpuProbe` holds a slot's resolution two device frames so a
  mixed graphics+compute slot never reads an in-flight compute query.
- **Upload (transfer) queue**: in-frame DEVICE-LOCAL buffer uploads
  record into a per-slot transfer cb, submitted at endFrame before the
  graphics submit. Sync: its OWN timeline (a third queue interleaving on
  the shared one could signal out of order — forbidden); waits last
  frame's graphics value (WAR), graphics waits its value at the
  reader stages; buffers AND images are CONCURRENT across the three
  families (an EXCLUSIVE image written from the upload family without
  an ownership transfer is undefined — it was, until 2026-10-01). Every
  barrier's stage masks are clamped to what the recording queue's
  family can execute (`clampStagesToQueue`: no shader stages on the
  transfer-only upload queue, no graphics stages on the async-compute
  queue; a stage dropped takes its access bits with it, the timeline
  semaphore carries the cross-queue visibility). On PC
  the transfer-only family is a real DMA engine; MoltenVK gives a third
  generic queue (family 2) — same topology, so M1 sync-validates the PC
  path. The compute chain does NOT wait uploads (the rc chain reads no
  streamed buffer — extend the wait if that changes). Dynamic-UBO
  updates stay on the frame cb (they need in-stream ordering);
  compute-window updates stay on the compute cb.
- **Persisted VkPipelineCache** (`vulkan-pipeline-cache.bin`) — Metal
  shader compilation happens on first launch only; the title screen warms
  the main-path variants.
- **Sync validation on demand**: `MEADOWS_VK_SYNC_VALIDATION=1` (or a
  `vk_layer_settings.txt` with `khronos_validation.validate_sync`) chains
  the synchronization-validation feature; messages land in spdlog
  (`[vk-validation]`) with an end-of-run verdict. **Every RHI chantier
  must run clean under it** — standard validation sees none of these races
  (proven three times: V7e, V8a's three classes, PG3's two hazards).
- `tools/vksmoke` — windowless-engine bring-up harness (device, clears,
  resources, shaders, draw), still the quickest backend smoke.

### 1.3 GL backends

GL 4.6 (DSA + bindless-style paths) implements the full caps set and is
the PC fallback; it does not run on macOS (Apple GL is 4.1). The GL 4.1
degraded mode (no compute/SSBO/volumes — CPU occlusion as Hi-Z fallback,
features off via caps) remains a backlog item. After the barrier-scoping
work, GL compiles but has not been smoked — **first PC run must visually
re-validate GL 4.6 parity**.

## 2. Frame anatomy, systems & data flow

### 2.1 Who orchestrates (and the known entanglement)

The reusable **systems** live in `engine/render/landscape/`:
`TerrainSystem` (64 m streamed chunks, 4 LODs + skirts, deterministic
world-space noise; the material layer — cooked BC7/BC5/R16 `.mtex` splat
arrays with an A/B against the procedural tiles, height-based layer
blending, per-layer normal mapping over the planar-UV tangent basis,
POM on the dominant layer, bi-frequency anti-repetition, and the
`TerrainShadeMap` region bands feeding biome rules + macro tint — is the
TERRAIN-TEXTURING chantier, journal + knobs: `docs/PAYSAGE.md §1.6`),
`GrassSystem` (Quick_Grass blades,
metric density prefix; blades **inherit the terrain albedo at their
root** — the scatter bakes the splat blotch color per instance
(packed in `groundNormal.w`) and the panel colors are tints ×ground,
so meadow and terrain share ONE color source: dry blotches tint the
blades above them, and the distance fade dissolves into the ground —
the BotW raccord, completing the ground-normal shading; root AO eases
out with the LOD for the same reason), `VegetationSystem` (12 variants, deterministic
forest-belt scatter, canopy LOD + low twins, space-colonization trees by
default with lobe trees as A/B), `TreeGenerator` /
`SpaceColonizationTree`, `SkySystem` (analytic day/night palette, weather
grading, 512² cloud-map bake, cumulonimbus billboards), `ShadowMapper`
(CSM), `WaterSystem` (sea plane, planar reflection, pool-depth bake),
`PostFx` (bloom, god rays, 2D volumetric march, froxel fog, ground
mist, contact shadows, auto-exposure, SSAO — half-res Alchemy taps over
the depth snapshot, tonemap multiplier like contact. LIGHTING CONTRACT:
short radius only (~0.7 m, `uSsaoInfo`) — contact-scale crevices the RC
GI probes cannot resolve; distance-faded by 140 m (far occlusion belongs
to RC + mist); sky neutral; grass blades exempt via the scene alpha
flag; sun-independent so interiors keep it. CSM/froxels untouched — the
pass reads only the depth copy), `MistMap` /
`NoiseVolume` (valley bake + shared Perlin-Worley volume — §3.5
"Ground mist"), `RadianceCascades` (GI),
`LightClusters` (clustered-forward culling), `ChunkOcclusion` (CPU
horizon) + `GpuOcclusion` (Hi-Z compute cull -> indirect commands, no readback),
`TerrainLightMap` (worker-baked far sun shadows + sky aperture),
`FxRenderer` (CPU particles), `ShaderLibrary` (includes, hot-reload).

The **orchestrator**: `engine/render/WorldRenderer.{hpp,cpp}`
(`render::WorldRenderer`, engine-side since R4 of §7) owns pass order,
FrameUbo composition (via `render::FrameComposer`), offscreen targets,
light UBO fill, key-shadow selection, and the per-subsystem
`RendererConfig` (R3). Game-side remain the ImGui tuning panels
(`game/ui/RenderTuningPanels`, R1) and the Forms↔flat-params tuning seam
(`game/scenes/RenderTuningIo` — the engine never sees a Form, CLAUDE.md
§4); neither is a `friend` any more: they reach the sub-system knobs
through named public accessors (`grassScatterTuning()`, `giTuning()`,
`postFxSystem()`, …), the scene owns `TerrainParams` and hands it to the
renderer per frame through `RenderView::terrain`, and chunk rebuilds are
requested with `requestRemesh/requestRescatter` (drained at the renderer's
safe point). The chantier's proof runs: `TreeCreationScene` mounts a
partial config (R5). `AnimPreviewPanel` still hand-rolls its own RHI
offscreen pipeline — moving it onto a second configured instance is a
follow-up.

### 2.2 Pass order (one frame)

Graphics queue: streaming/occlusion pumps → cluster-light culling
(compute) → cloud-map bake 512² → key-shadow atlas tiles → rain occlusion
(storm only) → CSM ×3 (round-robin; per-cascade caster cull) → GI
consumer fence (pipelined GI) → planar reflection (half-res, sea visible
only, non-oblique culling frustum) → opaque HDR pass (terrain, props,
grass, meshes, skinned NPCs, sky, water volumes; frustum + CPU∪GPU
occlusion) → color+depth copies → Hi-Z build + cull (writes next frame's indirect commands) →
water composite → PostFx (bloom/god rays/froxel or march
volumetric/contact/ground mist/auto-expo) → **GI chain recording
(pipelined)** →
tonemap composite (+ RmlUi in-pass, ImGui after) →
**async compute submit** (GI chain on the second queue, overlapping
present and the next frame's front).

The sim/render seam is the Phase-5 snapshot: `extractScene → 
RenderSnapshot → submit`; the renderer never touches the ECS `World`.
`FrameComposer` resolves per-frame uniforms (interior mode, weather
crossfade, froxel reach 48/800 m…); `LandscapeTuningForm` /
`RcTuningForm` / tree tuning forms (moddable TOML, CLAUDE.md §5) map to
flat engine params at the scene boundary — the engine never sees a Form.
Live tuning: render panels + "Save render tuning" →
`data/mods/render-tuning.toml` (an ordinary plugin layer).

### 2.3 FrameUbo discipline

`FrameUniforms` (C++) and the GLSL `FrameUbo` block are BOTH generated
from one X-macro table, `engine/render/landscape/FrameLanes.hpp` (type,
name, GLSL name, channel doc per lane; a second list for the constants
shared with GLSL: cluster grid, light caps, water materials, grass
species, mist band, far-tree reach, sea-quad half span). `common.glsl`
includes the generated `shaders/frame_ubo.glsl`; `tests/FrameLanesTest`
pins the file byte for byte against the generator and the offsets
against std140, and prints the regenerated text on mismatch. The rule is
no longer append-only: **edit the table, regenerate the file (the test
tells you how), the struct and every shader follow** — the historical
"one mid-struct insertion desyncs ~14 shaders" cannot happen any more.
The LightsUbo (binding 5) is still a hand-written mirror and keeps the
append-only rule.

## 3. Lighting & atmosphere

One forward model everywhere; interior vs exterior differ by *parameters*
not algorithms. Outdoors the big shadowed light is the sun (CSM is its
map) and local lights decorate; indoors the locals ARE the lighting.

### 3.1 Sun, shadows, shadow policy

- **CSM**: 3 cascades, 2048² Depth32F, ~800 m, PCF, quantized sun
  (~0.4°/8 s hysteresis so cascades re-fit rarely), **round-robin**
  (cascade 0 every frame, far cascades alternate; a sun step re-renders
  all), **per-cascade caster culling** (the V8b ÷7 win — the ortho volume
  includes caster reach, so distant mountain shadows survive). The cull
  covers EVERY caster family: terrain/vegetation take the cascade frustum
  in their drawDepth, and scene meshes (local AABB through the model
  matrix, `instanceVisible`) + skinned NPCs (conservative 3 m sphere) are
  tested per cascade, per key tile (perspective frustum), and against the
  rain window; the main opaque pass culls the same mesh AABBs against the
  view frustum. Cross-system contract: culling happens in LIGHT space
  with the very matrices the receivers, the froxel volumetric and the GI
  inject sample through — inside each ortho/tile volume the map content
  is bit-identical, and the fitted near plane (kCasterReach 350 m) keeps
  off-screen towers casting into the slice (pinned by
  tests/ShadowCullTest.cpp). Not-yet-resident meshes always pass
  (placeholder box; residency must keep being requested).
- **Key-shadow atlas** (interior-grade exact shadows): the up-to-4
  best-scored `castsShadow` lights render one 1024² tile each into a
  2048² atlas (one caster UBO per tile); shaders find a light's tile via
  `LightsUbo.windowInfo.z` (slot+1, 0 = unshadowed). PCF taps stay one
  texel inside the tile.
- **Window projectors**: a window's light is its authored rectangle
  extruded along the *live* sun — the aperture is DATA
  (`LightForm.windowHalfWidth/Height`), not a shadow map; the UBO
  direction carries the window's into-room normal (marker w = −3), the
  facing gate lives in the shader. Sheared floor pools that stretch at
  sunset, froxel dust slabs, ~zero cost. Limit: the frame clips, not the
  furniture (that is the key shadow's job).
- **Per-light policy is data** (`LightForm.shadowMode`): `""/none`,
  `"key"` (atlas), `"rcOnly"` (routed entirely through the GI field —
  free soft penumbrae; the light leaves the direct path and the froxels,
  its GI blob carries everything). Distant torches never get shadows —
  their night readability is froxel halo + bloom.
- Deferred rendering is **rejected** (recorded so it stays rejected):
  per-surface-TYPE stylization would need a fat G-buffer or shader IDs,
  cutout/transparency regress to special cases, M1 pays G-buffer
  bandwidth without tile-memory access, and clustered forward gives the
  same scalability without refactoring shaders.

### 3.2 Clustered forward (Forward+)

- **Light budget 64** (LightsUbo binding 5), CPU-selected per frame:
  sphere-vs-frustum cull (`render::Frustum` + `intersectsSphere`) +
  importance score `intensity/(1+dist²)`; the returned list stays
  nearest-first (flicker phases per index stay stable; the GI takes the
  first 24 = the nearest for its ~32 m window). Legacy/no-compute path
  and the planar-reflection pass clamp to the 24 nearest.
- **Cluster grid 16×9×64** = the froxel grid downsampled ×8 in XY with
  **identical exponential z-slices** (shared `clusters.glsl` — change the
  mapping in lockstep or the grids shear). `cluster_cull.comp`
  (`LightClusters`): one thread per cell, conservative sphere test
  against the cell's world AABB (4 corner rays × 2 shell depths + far
  face center — slices are camera-distance shells), writes
  `count + idx[31]` per cell into an SSBO riding binding 4 of the frame
  bind group. **Capacity lesson**: at 15 slots the interior hall
  (~18 overlapping light spheres) overflowed and dropped the
  farthest-from-camera lights — the far windows lost their pools; 32
  covers the worst current stack, overflow drops nearest-last.
- Surface shaders (`locallights.glsl`, shared `shadeLocalLight`) find
  their cell from `gl_FragCoord` + camera-distance slice and loop only
  the cell's list; `froxel_inject` reads the same lists (xy downsample,
  same z). A/B: "Clustered lights" toggle (default ON).
- Local light model: windowed inverse-square falloff, spot cones with
  relative edge, interior wrap diffuse + small normal-free bounce (omni
  only — the room takes its hue; beams bounce via GI).

### 3.3 Interior model ("Helios")

Interior ambient = artistic base × daylight(sun elevation) ×
weather.ambientIntensity, weight knob (H1). `sunLinked` lights take the
sun's *live* color/gate in the direct path AND their GI blobs (H2) — a
window ray and its pool pale under storm and die at night. The
**buried rule** (`WorldspaceForm.buriedBelowY`, 4 m fade band, evaluated
per-position): below it a cellar decouples from the outside even inside a
windowed house (H3). Interior dust = froxels (H4) — the removed
FXShaft-style blade meshes lost the A/B; window projectors light the dust
slabs for real.

**Interior reach and generated dungeons (2026-12-21,
`docs/DUNGEON-GEN.md` §8).** The cross-system contract for a dungeon
with voids to see across:

- *Sun and sky*: none indoors (sun colour zeroed, no sun shadows, no sky
  ambient); the ambient is `interiorAmbient`, faded by the worldspace's
  `buriedBelowY` — a dungeon is buried whole.
- *Local lights (clustered forward)* and *lit dust (froxels)* share one
  far reach, `volumetricReach`. Indoors it was a constant 48 m, the room
  scale. It is now the worldspace's `WorldspaceForm.interiorReach` when
  set (clamped 24..240 m): the dungeon records write the longest void's
  diagonal + 16 m, capped at 160 m, so a torch at the far end of a gorge
  is shaded from the near end. The cost is depth resolution: the same 64
  slices over a longer range, coarser dust near the camera. A dungeon
  without a void keeps 48 m.
- *Radiance cascades*: unchanged — local lights keep the full splat
  indoors, no terrain bake.
- *Shadows*: dungeon torches cast none (`castsShadow` false); nothing in
  this contract adds a shadow caster.
- *Rock surface*: the dungeon chunks go through the BUILDING shader
  (`building.frag`) on a second set of material arrays
  (`dungeonMaterials`, `game/data/base/dungeons/materials.toml`),
  selected by `MaterialForm.dungeon`. Two per-draw switches ride
  `uMeshInfo`: `y` projects the materials from world space (the rock is
  cut into one mesh per cell and must not restart at a seam), `z` is the
  meters one tile covers. The shader's moss deposit reads layer 15 of
  whichever library is bound: both manifests keep moss there.

Not measured yet: frame cost of a 160 m reach and of the building
shader's parallax on rock, on the M1 Air.

### 3.4 Global illumination — Radiance Cascades

World-space radiance cascades (Sannikov), rebuilt every frame
(single-shot, no ghosting by construction):

- **Voxel clipmap** 2 levels 64³ RGBA16F (0.5 m / 2 m voxels; spans
  ~32 m / ~128 m), camera-snapped. Injection each frame: analytic
  terrain (height/normal/material palette; solid below ground), props &
  NPCs as AABBs (SSBO; box occlusion assumed stylized), vegetation
  (canopies as semi-transparent green boxes — per-voxel opacity ~0.12,
  high values saturate to a black lid), and the frame's local lights
  splatted with the same windowed falloff as the direct path.
- **Cascades**: 5 levels, 8·4ⁱ octahedral directions, cascade 0
  dir-major for hardware trilinear; build raymarches the clipmap;
  **interval extension** (march a quarter, double twice by shift+merge)
  makes long intervals affordable; merge top→0; apply = `giAmbient()`
  (cosine-weighted 8 dirs, classic-ambient fade at volume edges, banding
  ramp available but default smooth — the cel ramp lives on direct
  light) and `giAir()` (direction-averaged, for fog).
- **Multi-bounce** via temporal feedback (inject reads last frame's
  merged cascade 0, knob 0.5). **rcOnly lights** (§3.1). **Splat
  re-contract** (clustered era): with clustered direct on every surface,
  a normal light's splat drops to its *bounce share* ("Light splat
  bounce", 0.35) — **exterior only**: interiors draw no terrain/grass,
  clustered adds no new receiver there, and the factor was killing the
  tuned window glow (dev-caught regression).
- **Pipelined N−1 + async compute** (PG2/PG3): the chain records at the
  END of the frame, consumers read last frame's cascade 0 (invisible —
  the field is already temporal); the chain ends *unfenced*, the next
  frame posts the consumer fence before its first GI reader; with
  `caps().asyncCompute` the whole chain (its staged uniform copies
  included) runs on the second queue. RC keeps its own 24-light cap
  (nearest of the 64 budget). **N−1 origin contract** (fix 2026-07-27):
  `uGiGridInfo` carries the PREVIOUS inject's origin — the one matching
  the content readers actually sample. Publishing the current frame's
  snap shifted the whole GI field by one voxel for one frame on every
  0.5 m camera step ("GI blinks while walking"; `updateInterval` could
  not hide it — every inject frame mismatched). Touches the RC apply
  (`giAmbient`/`giAir`, froxels included) only; froxel injection,
  shadows and the chain's own build origins are unchanged.
  **Per-cascade lattice origins** (fix 2026-07-28): the probe lattices
  used to hang off the shared FINE origin (rc_build: origin +
  k·spacing·2^i); a fine-granular origin translated the upper cascades
  by FRACTIONS of their own spacing on every 0.5 m camera step — a
  low-frequency color ripple sweeping surfaces while moving (worst on
  dark uniform walls: cliffs). First cure (coarsest-spacing anchor,
  8 m) killed the ripple but made the fine window — and the apply's
  border fade — JUMP 8 m per recenter (GI popping in on the ground).
  Final design: each cascade snaps its own origin to its own spacing
  (the CSM texel-snap lesson per level; DDGI scrolling volumes /
  clipmap toroidal levels are the same cure) — world-fixed probes at
  every level AND the fine window back to its smooth 0.5 m creep, so
  the border fade appears progressively again. Plumbing: rc_build takes
  the lattice origin from push constants (c.yzw); rc_merge adds the
  dst→src lattice offset (parent-probe units) to its index-space parent
  lookup; scene clips, apply, feedback and health probe stay on the
  fine origin — froxels/shadows untouched. KNOWN residual: on a
  perfectly uniform albedo, a probe-period dark speckle (child/parent
  PARITY — every other fine probe inherits an exact parent, the rest an
  interpolated average; near the ground the parent variance makes the
  difference visible). Any albedo variation masks it (a ±1% ground
  drift suffices); real cures if a flat-color look ever needs one: the
  RC community's bilinear-fix (child rays reprojected per parent, ~4×
  build cost) or a probe-space smoothing pass on merged cascade 0.
  Two follow-ups the first cut
  needed: CENTERED origin snap (round — floor let a parent lattice
  trail the fine window by its full spacing), and a COVERAGE fade in
  the merge — where the parent lattice falls short (≤ spacing/2), the
  gather used to freeze at the border texel (a C1 break reading as
  ground bands at sunset); it now fades to the far-field sky, the top
  level's own fallback. Separately, the inject lights terrain voxels at
  the TRUE surface point (litPos, exact tile height) instead of the
  voxel center: the 0.5 m surface-voxel staircase along a slope
  quantized the grazing-sun CSM/light-map terms — terraced bounce bands
  following the slope contours (occlusion stays voxelized). The tile
  also bakes the ANALYTIC terrain normal (RGBA8 rg, [-1,1] remap):
  deriving the normal from the bilinear height in the inject faceted it
  per 0.625 m tile texel — residual grazing-sun ndl bands along slopes.
  **Buried-probe relocation** (the actual cure for the ~1 m sinusoid
  bands following slopes): probes below the terrain surface marched
  from inside solid ground — black — and the apply's trilinear against
  those black layers oscillated along the slope with a probe-spacing
  period. rc_build now starts such probes' rays one fine voxel above
  the tile surface (continuous height → the relocated content follows
  the slope smoothly); the DDGI probe-relocation idea, terrain-flavored.
  Interiors no-op (placeholder tile).
- RC replaces the INDIRECT term only — sun/CSM/direct never route
  through it. What RC "shadows" is directional occlusion of the ambient
  (the AO reading) plus occluded light bounce.
- Anti-lesson on record: the adaptive stylized ramp (scene-measured
  quantization) was removed — it measured the sky, moved with weather,
  coupled to multi-bounce. Quantization anchors are artistic values,
  never scene measurements.

#### Directional sky ambient (validated by the dev)

The far-field ambient (everything outside the cascades, and the floor
inside them) was ONE colour for every normal. `render::SkyAmbient`
(`landscape/SkyAmbient.hpp`, pure, tested headless) replaces it by a
function of the normal: the sky the dome paints, low clouds included,
projected on first-order spherical harmonics (4 coefficients per channel)
plus the ground's return under the lower hemisphere. The composer
evaluates it once per frame on the CPU (96 directions) into five FrameUbo
lanes (`uSkyAmbient0/X/Y/Z`, `uSkyBounce`); surface shaders call
`skyAmbient(n, sunVis)` (common.glsl) where they read `uAmbientColor`.

- **The level stays authored.** With "sky level" 0 an up-facing surface
  receives exactly the luminance of the classic ambient colour: weather
  and hour keep their lever. Measured: by day the painted sky would send
  about 2x the authored ambient (1.3x at 17.3 h, 0.36x at night). The
  "sky level" slider raises the level toward the sky's own, never below
  the authored one (nights stay readable).
- **Sun bounce is gated by the receiver** (`uSkyBounce` x far terrain
  shadow x cloud shadow): the ground under a cloud or behind a ridge
  returns no sunlight. The RC inject passes 0 — the cascades carry their
  own bounce. (The baked sun bounce below replaces this gate.)
- Panel "Lighting & shadows": "Directional sky ambient (A/B)", "sky
  colour" (0 = authored hue), "sky level", "ground bounce" (colour).
  Off = byte-identical. Off indoors (the room ambient is authored).
- Cost: not measurable on the GPU. Sandbox, clear 14 h, cascades on,
  3 runs each way (120-frame averages): mainPass 5.32 ms off / 5.32 on
  (runs spread 5.10-5.47), frame 11.66 / 11.63, rcInject 0.22 / 0.19 —
  every difference sits inside the run-to-run noise (~0.2 ms). The CPU
  evaluation (96 directions per frame) was not timed.
- Known limits: first order only (a bright horizon leaks ~7% onto
  undersides); the C++ sky gradient mirrors `skyGradient` (sky.glsl) by
  hand; the cascades still seed their sky from `rcSkyRadiance`, which
  knows neither the sunward horizon nor the clouds; the high cloud layer
  is ignored; trees and far terrain have no sky-aperture term.
- Research behind the choice (Community Shaders' SH ambient +
  skylighting + screen-space bounce, Ghost of Tsushima's baked sky
  visibility) and the next step: a half-resolution screen-space bounce
  as a quality option. The cascades stay as they are for the near field,
  interiors and local lights.

#### Baked sun bounce (validated by the dev)

`TerrainLightMap` had two free channels; its worker bake now fills them
with what the terrain returns of the sunlight, gathered on the texel
grid itself after the sun pass (no extra terrain evaluation):

- **B, ground return**: mean over ~75 m of (sun visibility x cosine of
  the sun on the slope). Replaces the receiver-only gate of the sky
  ambient's ground term: a point in shade next to a lit meadow gets its
  bounce, a slope turned away from the sun over unlit ground does not.
- **A, slope return**: the same quantity on the terrain rising above the
  texel's horizon, weighted by the solid angle it takes of an up-facing
  hemisphere (8 azimuths, 6 steps, ~290 m reach, half resolution). A lit
  valley wall fills the valley floor and the shaded wall facing it.
- `terrainLight()` (terrainlight.glsl) returns both next to the sun and
  sky factors — one fetch, as before. Panel "Lighting & shadows":
  "Baked sun bounce (A/B)" (off = the receiver gate above),
  "Sun bounce: slope return" (strength).
- Measured (sandbox, 16.2 h): a shaded ravine slope facing a lit wall
  gains ~15-20% luminance, ~40% with the slope strength at 3; rolling
  shaded hillsides turned away from the sun LOSE ~20% (their ground is
  not lit, the flat-ground gate assumed it was). Slope return is small
  by nature: mean 4% of full sun over the sandbox map, 25% at the 99th
  percentile.
- Cost: nothing measurable per frame (mainPass 5.13 ms off / 5.13 on, 3
  runs each); the bake goes from ~1.35 s to ~1.56 s per sun step on its
  worker (the B/A pass is ~0.21 s).
- Not done, on purpose: DIRECTIONAL sky visibility. The map had two
  free channels, and its only occluder is the terrain height field —
  horizons 200-500 m away bend the sky ambient very little. What a
  directional term would really buy is occlusion by canopies and
  buildings, which this map does not know (the cascades do, within
  their window). Trees and far terrain do not read the map at all.

#### Trees and rocks read the terrain light map (validated by the dev)

`tree.frag` (near trees, rocks) reads `terrainLight()` like the ground
under it: the relief's long shadow, the valley's narrower sky, the baked
returns. Measured at 17.3 h on a wooded hill in a mountain's shadow:
-9% over the trees, which no longer stay sunlit on a dark slope.

The far ring reads it too (`far_terrain.frag`, `far_tree.frag`), neutral
past the map's 1536 m: with the default distances only the tree
impostors between ~770 m and the map's edge are concerned (the near
terrain reaches ~1900 m), no measurable change on three views.

#### Far relief light (validated by the dev)

Past the terrain light map nothing carried a relief shadow. Each far
ring now bakes, with its mesh, the terrain's horizon in 8 azimuths per
vertex (`FarTerrain::bakeHorizons`, steps of 1 to 64 cells: ~4.5 km on
the 18 km ring, ~14 km on the horizon ring) into two RGBA8 textures.
`far_horizon.glsl` interpolates the horizon toward the sun's azimuth
and compares it to the sun's elevation: sun-independent, so the long
shadows follow the hours without a rebake; the 8 horizons also give a
sky openness for the ambient. Read by `far_terrain.frag` and
`far_tree.frag` (min with the terrain light map where both exist).
Toggle "Far relief shadows (A/B)" (Terrain panel), console
`farrelief <0|1>`. No per-frame pass: two texture reads per far pixel.

The near terrain reaches ~1900 m, past the light map's 1536 m: there
`terrain.frag` reads the inner ring's horizons (lane `farHorizonInfo`,
unit 15 of the receiver group, rebuilt when a bake lands), faded in over
the map's rim (validated by the dev). At 17.4 h the share of
pixels darkened by the toggle goes from 6.3% to 9.3%.

#### The cascades read the same sky

With the directional sky ambient on, the far-field seed of the top
cascade (`rcSkyRadiance`, rc_common.glsl) is the ambient's sky instead
of the horizon/zenith gradient: the radiance c0 + 1.5 c1.dir whose
cosine-weighted mean is the ambient's A(n), so an open probe lights a
surface like the ambient does outside the grid. Measured: the control
probe turns slightly warmer (up: red +19%, blue -10%); the image does
not change (zone means within 1/255 at 8 h, 14 h, sunset, overcast).
Kept for consistency between the two techniques.

#### Screen-space occlusion + bounce (validated by the dev, on by default)

A quality option, the third layer after the sky ambient and the baked
returns: what stands ON SCREEN (walls, eaves, props, canopies) hides the
ambient and sends one bounce of its lit colour.

- **Pass** `screengi.frag` (PostFx, half-res RGBA16F + the shared 3x3
  blur, next to SSAO): per pixel, a few screen directions are walked
  outward over the depth snapshot; a sample rising above the horizon
  found so far hides that much more of the cosine-weighted hemisphere
  and contributes the scene colour there. rgb = bounce (ambient units),
  a = open share. Normal from the depth snapshot, each axis taking the
  neighbour of closest depth (plain derivatives drew black outlines at
  every silhouette).
- **Applied in the forward shaders, one frame late**: forward has no
  albedo buffer, so a composite over the finished image could only
  multiply everything, sun included. `screenGiAmbient()` (screengi.glsl;
  terrain, building, mesh, skinned) reprojects the surface point through
  `uScreenGiViewProj` (the view the buffer was rendered with) and
  returns `ambient * open + bounce`; the albedo multiplies it as usual.
  The texture rides the main pass's slot-5 group (unit 14) — all twelve
  group slots are taken.
- Grass does not RECEIVE (the meadow stays one flat mass) but hides and
  lights what stands in it — excluding it as an occluder removed almost
  every wall foot of a village.
- Panel "Lighting & shadows": "Screen-space bounce (A/B)", occlusion,
  light, radius, max distance, directions, steps. "Post-processing" >
  "Debug buffer" shows the raw occlusion and bounce. Console:
  `screengi <0|1> [directions] [steps]`, `debugbuffer <n>`.
- Measured (village, 1920x1080, RTX 4070 SUPER; overcast for the look, clear 14 h for the
  cost): a wall under its eave loses ~10%, beside a door 7-11%, open
  wall and path 0-2%. Cost: the pass 0.17 ms at 2 directions x 6 steps,
  0.52 ms at 4 x 12; mainPass +0.18 ms (inside its run-to-run spread);
  frame 12.23 -> 12.56 ms. The pass scales with the pixel count; later
  runs on the hill view read it at 0.09 ms.
- Known limits: no disocclusion test on the one-frame-late read (a
  moving silhouette can drag its value one frame); half-res without a
  depth-aware upsample (values bleed one texel across edges); uniform
  thickness (a thin post occludes like a wall); only what is on screen;
  stacks with the tonemap SSAO at contact scale; not applied to grass.
  Trees and rocks read it at unit 3 (`tree.frag`: unit 14 is the bark's
  normal map); no measurable change on a
  distant tree line.
- SSAO on top of it, measured (village wall, overcast): with the
  screen pass on, cutting SSAO changes the wall under its eave by 0%,
  beside the door by +3%; cutting both, +11.5%. SSAO is nearly redundant
  on buildings and costs ~0.07 ms; left on, the dev's call. Console:
  `ssao <0|1>`.

### 3.5 Volumetric — fog as lighting

The founding inversion: fog color = ambient in-scatter **+ sun
in-scatter × per-step visibility** — lit and shadowed air no longer
converge to the same grey; the fog structures light instead of
flattening it. No raytracing (industry-standard shadow-map raymarch;
MoltenVK exposes no RT anyway).

- **V1 analytic**: `applyFog` gains the sun lobe
  (`skyGradient + sunColor × phase^k × strength`), weather-crossfaded
  (`WeatherForm.fogSunScatter`). Night: dies with sunColor.
- **Ceiling envelope** (all three density sites — froxel inject, 2D
  march, `applyFog`): density × `exp(-(y − seaLevel) × fogCeiling)`
  (`WeatherForm.fogCeiling`, crossfaded; panel "Fog ceiling falloff").
  The fog is a GROUND layer: upward rays exit it so the sky stays
  readable instead of greying under the in-scatter of the whole reach,
  while horizontal rays keep the full fog band and its cloud-shadow ray
  curtains. The old behavior = 0.
- **Froxel fog (V4/H4)**: 128×72×64 grid (RGBA16F ×2 ping-pong,
  ~5 MB), exponential camera-distance slices, 48 m interior; exterior
  far = `clamp(fogStart × 3, 800, 2400)` (`volumetricReach`,
  FrameComposer.hpp — the ONE formula, shared with the light-cluster
  grid far since both grids share z slices §5 B5): a far-fog weather
  (high start) pushes the froxel band and its cloud-shadow ray curtains
  into the distance instead of spending ~90% of the slices on clear air
  (with start 450 and the old fixed 800 far, the visible band held ~6 of
  64 slices). The analytic fog keeps the tail beyond, and CARRIES the
  cloud pattern there: terrain/grass/tree pass `cloudShadowFactor` into
  the `applyFog(color, pos, cloudVis)` overload (sun lobe × cloudVis,
  gradient dimmed a touch) so the curtains continue to the horizon —
  water/mesh/skinned keep the neutral overload (no cloud map bound in
  those passes; revisit if the seam shows on the distant sea). Skinned
  characters shade skin, hair and eyes with their own sun terms in that
  same forward pass (`character_light.glsl`; models, sources and the
  lighting contract: `docs/PERSONNAGES.md`, "shaders de peau, de cheveux et
  d'yeux"). Inject computes density (height fog + interior dust with
  drifting value-noise "wisps") and light (sun × phase × CSM+cloud
  visibility + `giAir` + the cell's cluster-listed local lights, window
  projectors carving dust slabs, key-shadow atlas clipping beams);
  integrate per column; apply = one trilinear fetch at pixel depth into
  the same target the 2D march writes (tonemap composite untouched).
  **Temporal accumulation**: white-in-time jitter (integer hash of
  cell+frame — a rolled spatial pattern only *translates* and the EMA
  can never erase its marching bands), reprojection into last frame's
  volume, EMA 0.1; **selective jitter** (only hard-depth signals — CSM
  boundaries, beam edges, key shadow — sample at jittered depth; smooth
  analytic terms sample slice centers); display-only 7-tap cross blur
  (history stays sharp). History invalidated on teleport/reach
  change/frames without froxels. Fallback + A/B: the 20-step ½-res 2D
  march (also the no-compute path); its `giAir` is sampled once per step
  PAIR and held — the 8 slab fetches were the step's dominant cost and
  the field is trilinear over metre-scale probes, so a one-step hold
  stays under its own filtering radius. Measured ~0.5 ms (M1 Debug).
- **Metal** (`metal_light.glsl`, `MaterialForm.metal`): a placed mesh whose
  uv is metalness and roughness, its colour the metal's reflectance; the
  first user is the default sword (`game/WeaponMeshes`). One evaluation in
  `mesh_surface.glsl`, no pass, no cube map. Contract: the sky is
  `skyGradient` along the reflected ray, greyed by the cloud cover
  (`uCloudInfo.x`) since the clouds themselves are not in it; everything
  below the horizon, and all of an interior, is the GI already there
  (`giAmbient`, `screenGiAmbient`) read along that ray; the sun is one GGX
  highlight, capped, under the far terrain shadow only (no cascades on this
  path, as for every placed mesh); local lights are their diffuse term
  turned to the reflected ray. Fog unchanged. Classic look only: the cel
  look keeps its ramp. Trees and props are not mirrored.
- **Blade trail** (`fxtrail.vert/.frag`, `RenderSnapshot::fxTrails`): one
  more batch of `FxRenderer`, a ribbon of quads whose four corners are the
  instance. The path is not gathered from past frames but recorded once from
  the clip at 240 keys a second (`PlayerBody::traceBlade`), so a strike of
  three frames still leaves a whole arc. Lit by the sky ambient and a share
  of the sun, greyed: it is steel too fast to see, and is dark in the dark.
  Local lights do not reach it. Alpha-blended last, no depth write.
- **Effect batches have a buffer slice per frame** (`kSlices`): they are
  uploaded inside the main pass, where the write goes straight to memory the
  frame in flight may still read. Particles hid the race; a ribbon does not.
- **Object uniforms go up before the passes** (`uploadInstances`), for the
  same reason: written inside the main pass, characters and held weapons were
  drawn with the NEXT frame's matrices under this frame's camera. Ahead of
  the shadow passes, the copies are ordered with the frame, and shadows no
  longer trail a frame behind the skinned poses. A static mesh is written
  once. **Rule: `updateBuffer` on anything that moves belongs outside a
  render pass.**
- **What is held before the eye is placed from the eye** (`fromEye` +
  `eyeTransform` on mesh and skinned instances, `eye_clip.glsl`): at 4 km
  from the origin a world position is good to half a millimetre, one to two
  pixels at arm's length. `transform` still serves lighting and shadows.
  Two companions: the player's body and weapon are posed AFTER he and the
  camera moved (`LandscapeScene::update`), and `Camera3D::view` turns at the
  origin before it moves. Measured, hand in view, frame to frame: 50 to 300
  mm walking and up to 4 mm standing before, 0.1 to 0.3 mm after.
- Screen-space god rays remain (foliage, sunsets — taste call),
  deliberately CLOUD-BLIND (a cloud coupling was tried 2026-07-30 and
  reverted: it overpowered and drowned the tree/ground occluders). The
  shaft fade now survives the sun sitting a full screen off-edge
  (side-lit shafts; the radial march converges fine off-screen).
- **The cloud-ray-curtain chain** (ONE mechanism, the same knobs —
  fogDensity/fogCeiling, fogSunScatter/fogSunPhase × the volumetric
  slider, cloudShadowFactor for the pattern): the froxels own
  [fogStart, volumetricReach] — ground-to-cloud shafts and shadow
  curtains, any time of day; the surfaces' analytic `applyFog` tail
  (with its one cloud tap) owns beyond. The SUN term rides a 3x SOFTER
  altitude envelope than the extinction (fogCeiling × 0.35 — the sky
  stays readable while the curtains keep their medium) and FADES toward
  the cloud base (0.45→0.9 of cloudHeight — kilometres of near-base air
  otherwise pile into a glowing cushion under the deck). A separate
  far-sky "tail" march was tried in the sky-cloud pass (2026-07-30) and
  REMOVED after two containments: all it could still light was the air
  BETWEEN the clouds — negative visual value (the tuning-form field
  `skyCloudRays` stays, unused, so records keep resolving).
- **Horizon closure** (`fogLayerInfo.y` = the terrain streaming edge,
  composer-set from the ring radius): `applyFog` guarantees geometry is
  FULLY dissolved into the sky gradient over the last quarter of the
  streaming ring, whatever the weather's fog — chunks are born inside
  the veil instead of popping and trees stop sprouting from bare
  ground. 0 disables (tool scenes without terrain). The ring radius is
  LIVE-TUNABLE (`TerrainSystem::viewRadius`, panel "View radius",
  `LandscapeTuningForm::terrainViewRadius`, 8-45 chunks = 512-2880 m;
  chunk count grows (2r+1)² — watch F6).
- **Far terrain** (`FarTerrain`, 2026-07-30 — the "see the landscape"
  chantier; TWO rings since HORIZON §6.0c, 2026-10-15: inner 18 km +
  horizon 57.6 km/225 m cells, reach 24 192 m): coarse worker-baked
  grids (257² each, ~131k tris per ring) of the same height function,
  drawn under the near terrain in the main pass — ridgeline
  silhouettes to the map limit, painted
  with the SHARED `terrainColor` palette and raised+darkened by the
  SHARED `forestMask` (both made public for it), so the distant forest
  fringe continues the real scatter past the vegetation ring.
  **In-ring containment is MIN-SAMPLING, not a sink** (fix 2026-07-31:
  the original fixed 12 m sink could not absorb a 62 m cell's
  interpolation overshoot on slopes, and the baked canopy raise ate
  most of it — big triangles rose through the fine terrain). The bake
  takes each vertex as the MIN of the true height over its quad
  support (half-cell grid) so a coarse triangle can never rise above
  the true surface; the residual 12 m in-ring sink only covers
  sub-half-cell relief, and what the min gave up (true-height delta +
  canopy raise) rides uv.x, restored by the vertex shader beyond the
  streaming ring where the crests must keep their real silhouettes.
  The horizon closure moves out to `FarTerrain::reach()` (~7.5 km) when
  it stands in. Flat shading (color × (ambient + sun·N·L × cloud
  shadow)) + `applyFog` — the veil does the silhouette work. Rebake on
  1440 m stray; a tile-publish burst coalesces (1 s of content-stamp
  quiet, one rebake per burst) and the bake samples the shared height
  pyramid when available (docs/CPU-PERF.md); toggle "Far terrain"
  (persisted `farTerrain`).
  **Tree impostors** ride the same bake: cylindrical billboards
  scattered with the REAL forestMask + tree gates at 3.5x the real
  spacing (700 m → 5.2 km, IGN-dither dissolve at both ends, so they
  take over exactly where the true trees fade ~880 m). The silhouette
  is ANALYTIC in the fragment (hash-jittered crown discs + trunk — the
  lobe-tree read at distance, no texture bake), instanced in one draw
  (the vegetation Instance layout, corners from the vertex index), lit
  flat (ambient + sun × cloud shadow) and dissolved by `applyFog`.
  **Impostor size/shape is MEASURED, not authored**:
  `VegetationSystem::treeSilhouette()` averages the AABB of the
  generated tree variants (height, crown-width ratio, bare-trunk
  fraction, captured in `uploadVariantMesh`) × the scatter scale range
  — instance height, billboard width (`aParams.z`), trunk/crown split
  (`aParams.w`) and the far-mesh canopy raise (~60 % of tree height)
  all derive from it, so a future tree-type change reshapes the far
  woods automatically (the bake keys on the silhouette height and
  re-runs when the async variant meshes land). A pre-rendered impostor
  atlas from the real tree pipeline remains the upgrade path if the
  analytic read ever falls short.
- **Bilateral composite** (the ground-mist brique 8, done): the
  tonemap's ½-res volumetric taps (mist + sky clouds) are
  depth-weighted (full-res depth at binding 8) — silhouette edges stop
  bleeding 1-px halos across ridges and cloud/mountain boundaries.
- **Mist puffiness** (`mistPuffInfo.x`, panel + persisted): the cloud
  floret pass ported to the mist's patch borders (3.7x fine tap, edge
  band only, dropout + segment-LOD gated).

#### Ground mist — the erasing mist (2026-07-29)

A SEPARATE raymarched medium (`mist.frag`, PostFx pass, tonemap
binding 4) for the world-eating valley mist — not fog tuning: authored
density with crisp fronts, which the froxel grid is too coarse to hold.
Schneider/Frostbite family: envelope × noise erosion, Beer-Lambert +
powder + dual-lobe HG, IGN-jittered ½-res march (16 steps default,
live knob) + temporal EMA.

- **Density** = valley envelope × coverage gate × vertical profile ×
  3D erosion. The envelope is CPU-baked (`MistMap`, 256²/2048 m RGBA8,
  worker; R = box-blurred terrain height = the "water table" the mist
  pools under, G = valleyness `(smoothed − h)/16 m` — ordinary vales
  read as misty, not only gorges; underwater floors are gated out with
  a ±2/+3 m shore fade, or the sea/lakes would read as perfect valleys
  and blanket the water). Bake is
  sun-independent and center-snapped to the texel grid ⇒ overlap texels
  of consecutive bakes are bit-identical ⇒ **no rebake crossfade needed
  by construction**. Coverage = wind-drifted `cloudFbm` threshold
  (which valleys hold mist — sparse so the player keeps landmarks);
  erosion = shared `NoiseVolume` Perlin-Worley 128³ (analytic `fbm3`
  fallback + A/B), mean-preserving distance dropout.
- **Lighting contract**: mist RECEIVES `cloudShadowFactor` + one CSM tap
  per step; ambient = `giAir` with a shadow floor; sun transmittance is
  ANALYTIC (Beer over the slab-exit path toward the sun + one ceiling
  refinement tap — no light march). The powder term is DIRECTIONAL
  (blended out toward the sun, the Schneider/repo formula) — applied
  flat it kills the silver lining at the thin lit rim; the sun beam
  carries a gain knob (`mistSunBoost`, the normalized HG phase alone is
  too dim against the full-sky ambient). The light-shaping kit lives in
  `mistLightInfo` (panel "Mist lighting", persisted): forward HG lobe g
  (rim tightness), backscatter weight, ambient gain (the silver-lining
  contrast is ambient-vs-sun) and shadow floor. Mist does NOT cast shadows, is NOT
  injected into RC or the froxels (v1), does not appear in the
  reflection pass or interiors. The `volumetric shafts` slider does not
  drive it — density/coverage are per-weather (`WeatherForm.mistDensity/
  mistCoverage`, ~30 s crossfade), structure knobs are
  `LandscapeTuningForm.mist*` (Save render tuning persists them).
- **Composite order**: contact → **mist** → froxel/2D fog → bloom → god
  rays — the air fog veils distant mist, never the reverse (both media
  overlap in the same meters; independent transmittances multiply ≈
  combined Beer; only additive glow can stack — tune misty weathers'
  `fogLowBoost` down). Debug buffer 4 isolates the target.
- **Temporal**: world-space reprojection of the pixel's depth point
  (`temporal_resolve.glsl`, reusable), EMA 0.15 with a soft clamp toward
  the current sample, history = `postcopy` blit of the target (no
  ping-pong — the tonemap blit group stays static), golden-ratio-rolled
  IGN. Invalidated on camera jump >10 m / resize / mist-off frames.
  NEAR geometry (< ~25 m ray length) takes little to no history: its
  reprojection error is the largest and moving foreground objects
  (carried weapon, swaying grass tips) would drag mist ghosts — that
  plus the clamp tolerance is the anti-trail contract.
- **Slab clip**: the ray is clipped to
  `[seaLevel−64, maxBakedTop+lift]` before marching — sky and peak
  pixels exit before the loop; `NoiseVolume` bakes on frame 1 (one-shot
  ~50 ms during scene load, never mid-play).
- **Measured (M1 Air Release, worst case: camera INSIDE dense mist,
  density 0.12, full screen): 1.6/1.9 ms avg/max**; typical distant-
  valley mist is far cheaper (slab clip + coverage early-outs), mist-off
  is a ½-res clear. In dense mist the transmittance early-out ends the
  march at the same optical depth regardless of the step knob — the
  per-step cost is not the lever there. History via `postcopy` blit, NOT
  `copyTexture` (that cost ~1.0 ms of MoltenVK layout transitions).
  Escalation levers, in order: steps 16→12, ¼-res + temporal (HZD
  pattern — the temporal brick makes the switch trivial), MistMap 128²,
  erosion dropout closer.
- **Shared with the future volumetric sky clouds** (§8 contract):
  `volumetric_media.glsl` (HG/dual-lobe/powder/Schneider-remap/
  multi-octave scattering/integration), `NoiseVolume` (R channel + B/A
  reserved for the sky), `temporal_resolve.glsl`, and the ½-res+temporal
  pattern proven here. A volumetric sky would bake its vertical
  transmittance into the existing 512² map behind `cloudShadowFactor` —
  the GLSL seam does not move.
- **Vulkan note**: post passes must bind their extra maps at their OWN
  slots (`renderMist`: cloud map @5, mist map @6) — `PostFx::render`
  overwrites slot 3 with the GI group, and an overwritten Vulkan slot
  loses its bindings where GL's texture units stay sticky. The
  pre-existing case was CONFIRMED AND FIXED (2026-07-30): the cloud-map
  group bound at slot 3 before `postFx.render` was clobbered by the GI
  group, so the froxel inject and the 2D march sampled a DUMMY for
  `uCloudMap` on Vulkan — the fog's cloud-shadow ray curtains were dead
  on macOS the whole time (GL sticky units masked it). `PostFx::render`
  now takes the cloud-map group and binds it at slot 5 for both fog
  paths.

### 3.6 Sky, weather, clouds, water, post

- **Sky**: analytic day/night palette (dawn ≠ dusk), sun disc + glow;
  weather grading CPU-side. **Weather**: `WeatherForm` records (moddable
  TOML), ~30 s crossfades; wind time is ACCUMULATED (`+= dt×speed`) so
  clouds/waves never teleport on weather change. Storm front
  (cumulonimbus billboard towers on the horizon ring), rain (procedural
  hash-scrolled streaks in a camera cylinder, count × intensity),
  wetness (albedo darkening), rain occlusion (top-down ortho depth —
  no rain under roofs or tree canopies; trees render their solid
  shadow proxies through the same caster path, one chunk of reach).
- **Clouds today**: one 512² cloud-map texture baked once per frame
  (every shadow consumer taps a texture, not an FBM);
  `cloudShadowFactor()` (clouds.glsl) consumed by terrain, grass, trees,
  froxels, RC inject, volumetric march; `cloudInfo`/`cloudMapInfo`
  FrameUbo fields. See §8 for the extensibility contract.
- **Volumetric sky clouds** (2026-07-29, the §8 swap, on the ground-mist
  socle): `skyclouds.frag`, a ½-res+temporal PostFx pass (the exact mist
  family: history blit, EMA, golden-rolled IGN) marching the altitude
  slab `[cloudInfo.y, +cloudVolInfo.y]`. Density = the SAME analytic
  coverage field as the dome and the shadow bake
  (`cloudDensityAnalytic` — ground shadows match the volumetric clouds
  by construction, the `cloudShadowFactor` seam untouched) × a rounded
  vertical profile (cores tower with coverage) × Perlin-Worley erosion
  (`NoiseVolume` R channel — the lane reserved for the sky). Lighting =
  3-tap sun march feeding `mediaMultiOctaveScattering` + directional
  powder + height-graded sky ambient; knobs in `cloudVolInfo`/
  `cloudVolLightInfo` (panel "Sky clouds", persisted in
  LandscapeTuningForm). Tonemap binding 7, composited FIRST (farthest
  medium — mist and fog veil it); scene depth occludes (mountains mask
  clouds behind them); debug buffer 5. When active it gates the 2D dome
  layer — RESOLVED only, so the planar REFLECTION pass draws the 2D
  layer (same coverage field, so the patterns agree). **Clouds in the
  water** come from screen-space reprojection, not the mirror: the
  water shader (uSkyClouds, binding 4) follows the reflected ray from
  the main camera — clouds sit at quasi-infinity, so direction alone
  reprojects them into last frame's cloud display buffer — and
  composites `refl × a + rgb` where it lands on-screen, fading to the
  mirrored 2D dome near the screen edges. Occlusion is inherited: a
  ridge the main view sees leaves the buffer neutral there. Gated on
  the NoiseVolume caps: without compute+3D textures the 2D dome IS the
  fallback. **Far clouds** (the classical
  flattening): sky pixels bypass the depth clamp (the far-plane
  reconstruction sits closer than a slanted slab entry — without this,
  clouds exist only overhead), the volumetric fades out over elevation
  0.10→0.04 and the 2D dome fades IN complementarily (`domeShare` in
  `applyClouds`) — a grazing slab is one 2D sample, and the dome is
  that sample on the same coverage field. Cost control: step count
  scales with the traversed span (8 overhead → 24 grazing), the sun
  march drops to 1 tap beyond 3 km, span capped at 15 km. The sun
  lighting is TWO terms — multi-octave body + direct-transmission
  lining `exp(−τ)·HG(g≈0.9)` (the silver lining; per-tap light-march
  coverage so edges measure thin) — and the slab thickness scales with
  the weather's coverage (`cloudVolShapeInfo.x`, up to ×5: full skies
  tower). **Shape (the Nubis 2015/2017 subset)**: per-column top
  variation (a fixed-z volume tap), height-mixed erosion (wispy
  Perlin-Worley bases → round Worley billows at the tops), a fractal
  floret pass on the low-density edge band (`skyCloudPuffiness`), and a
  curl-style domain warp (slow vertical advection — boiling edges;
  amplitude rides puffiness). **Anti-flicker contract**: steps target a
  fixed ~40 m segment (max 40) and EVERY noise octave — warp included —
  fades toward its mean once a segment exceeds half its wavelength (the
  mist LOD lesson; light-march taps too, so the lighting stays stable
  on tall slabs); plus a display-only 3×3 blur on the composite tap
  (the froxel lesson — the EMA history stays sharp). Measured (M1
  Release, coverage 0.3): ~0.3-2.3 ms depending on sky content.
- **Weather-map clouds** (2026-12-14, A/B "Weather-map clouds" against
  the FBM clouds above; validated on screen by the dev).
  Same family (Nubis), different inputs:
  - **Weather map** (`cloud_weather.frag`, SkySystem, 1024² RGBA8 baked
    once, tileable over 32.8 km at the reference cloud scale, binding 16
    in the cloud-map group): R = cellular field thresholded by the
    weather's coverage, G = banks / clear lanes, B = cloud type (top
    height). `cloudWeatherCover` (clouds.glsl) is the one reader — dome,
    march and bake.
  - **3D form** (`cloud_volume.glsl`, `cloudDensityWeather`): the
    envelope (weather map × a height gradient that NARROWS with height)
    is the threshold of the low-frequency Perlin-Worley lane; the
    erosion octaves are taken off the threshold MARGIN, so they move the
    surface. Lesson: with the envelope at 1 in the cores the noise only
    frays the rim — one smooth grey mass.
  - **Display blur bug (fixed, affects BOTH cloud modes)**: the sky
    clouds' display blur ran `postblur.frag`, a single-channel filter
    writing `(r, r, r, 1)` — the tonemap received a transmittance of 1
    and a grey in-scatter, so clouds were ADDED to the sky and never hid
    it or the sun. The filter is now four-channel. Every cloud light gain
    tuned before that date was tuned against the broken composite (the
    FBM clouds look different too): `skyCloudBaseDark` 7.4 blacks out the
    cloud at 0.38 coverage once the alpha works.
  - **Self-shadowing, two ranges**: the first 90 m toward the sun are two
    density taps; beyond, the 512² cloud map (RGBA16F, 16.4 km span in
    this mode: r = optical depth through the slab along
    `cloudLightDir()` = the ground shadow, g = height of the LIT
    SURFACE) gives the share of the slab's depth above the point. No sun
    march. Lessons: four stored depth levels over-shadowed every lit
    flank; the bake's 32 m texels alone draw strata on steep sides.
  - **Light, weather mode**: the sun body is a diffuse-transmission law
    `1 / (1 + k tau)`, view-independent; the FBM sliders drive it through
    the `kWeather*Share` constants of `skyclouds.frag`; the storm dimming
    only sets in above ~0.45 coverage.
  - **Contour-line lesson** (same symptom from three sources — strata on
    flanks, rings on bases): one march step is optically thick, so
    (1) the view march bisects back to the surface when it enters a
    cloud and lights from just under it, (2) the bake bisects the lit
    surface height, (3) the bake's samples are dithered per texel and
    the reader's tap per pixel.
  - Marched down to ~1° of elevation (the dome keeps the last sliver),
    geometric step growth on long spans, aerial perspective toward the
    sky behind (`cloudWeatherInfo.w`), ambient by height with a grey
    base. Lane `cloudWeatherInfo` (BASE: the mirror's dome reads the
    same map). Not done: amortization (quarter-res or a sky panorama).
  - **Cloud layers** (lane `cloudLayerInfo`, BASE; validated by the dev).
    Three additions, all weather-driven:
    - *Base height*: `WeatherForm.cloudHeight` per state (dry fair
      weather high, humid and stormy low) plus a daily climb,
      `skyCloudDailyRise` × `cloudBaseDailyRise(hour)` (WorldRenderer:
      up from 7 h to 15 h, back down from 18 h to 23 h), added in the
      composer (`cloudHeightOffset`).
    - *High layer* (`WeatherForm.highCloudCover`): cirrus painted on the
      dome by `applyHighClouds` (clouds.glsl) from the weather map's
      ALPHA channel (fibres along the map's x axis), at
      `skyCloudHighHeight`; drawn before the low clouds, so the march
      composites over it. No shadow, no parallax of its own.
    - *Sheet* (`WeatherForm.cloudStratus`, state "Sea of Clouds"): the
      low layer loses its gaps (`cloudWeatherCover`) and takes a flat
      profile of thickness `skyCloudSheetThickness`; `cloudCoverage`
      stays low in that state because it also drives the overcast gloom
      of the light. `cloudShadowFactor` now lets a point ABOVE the layer
      stand in the sun (weather mode only). Swell: the sheet's top
      follows the weather map's cells (`cloudWeatherCover().y`) and the
      3D form carves its upper two thirds. Lesson: that relief is
      INVISIBLE evenly lit — its slopes are flatter than the sun is high,
      so nothing self-shadows; skyclouds.frag shades the slopes turned
      away from the sun's azimuth (one density probe) and the troughs. The sheet's base height is
      map-dependent: 700 m suits the sandbox's valleys.
    - The low layer's thickness is composed once in C++
      (`cloudLayerInfo.w`) for the march, the bake and the shadows.
    - Tool: console `weather <index> [seconds]`.
  - Tool: console `capture <file.png>` (`render::FrameCapture`) writes
    the frame read back from the GPU targets — an approximation of the
    composite (no bloom, mist, fog, auto-exposure).
- **Water**: global sea plane (planar mirror + oblique clip; culling
  frustum from the NON-oblique projection — Lengyel's trick corrupts the
  far plane), pool-depth bake killing foam on small ponds, submersion
  tint via effective-surface uniform. The pipeline carries a NEGATIVE
  depth bias (-4/-2.5): where the sheet lies centimetres over the
  ground (shallow shelves, flooded meadow dips) the two planes sit
  inside the far-field 0..1-depth quantization noise and the surface
  flickered per pixel — contour-line moiré fringes; the bias rides the
  format's local precision so near geometry is untouched (retire with
  reversed-Z, roadmap). **Placed water volumes**
  (`WaterVolumeForm`, spec decided): box volumes whose top face is the
  surface, per-volume tint/chop, sea keeps the mirror, volumes get a
  "deaf" sky-fresnel surface; per-cell water heights rejected (two
  mechanisms for one thing).
- **Stylized pass** (`stylized.glsl`): 2-step BotW ramp, snapped CSM
  pools, gated SSS, stepped rim, all behind `uAmbientColor.w` A/B.
  The cel ramp lives on the SUN only — local-light diffuse stays smooth
  by design ("stylized shadows, soft lighting": routing torch pools
  through a hard step cut them with a brutal edge). Key-light shadows
  de-detach via a receiver NORMAL offset + tiny z-bias (a constant
  z-bias in a perspective shadow map is meters of world detachment).
  **Grading**: analytic vibrance/split-tone/contrast in tonemap (LUT 3D
  someday — deferred spec in §6.1). **Auto-exposure**: log-luminance 64² → mip 1×1 → asymmetric
  adaptation ping-pong; slider is the EV bias. **Contact shadows**
  (Bend-style, ½-res, 12 steps toward the sun; toggle = white-cleared
  texture; NEAREST depth/color taps — linear taps at thin silhouettes
  blended near/far into phantom hits around grass-blade tips; fades out
  below ~0.3 sun elevation — the grazing march read the terrain as its
  own occluder, a half-res darkening film that SPARED the strip behind
  raised occluders: inverted bright "shadows" behind rocks at sunset;
  GATED to sunlit pixels via the STYLIZED CSM factor AND the stylized
  DIFFUSE ramp (receiver normal from depth derivatives) — the tonemap's
  fullscreen multiply otherwise darkened the ambient inside CSM shadow
  and below the terminator (down-sun slopes at grazing sun: unoccluded,
  so the CSM gate alone stayed open), a second darker shadow where
  receiver holes read as anti-shadows. The composition contract: the
  direct term = sun x stylizedDiffuse x stylizedShadow — contact must
  be neutral wherever ANY factor is already zero; it is sunlit-area
  detail, never a shadow of its own).
  **Terrain light map** (worker-baked 512², ~1.5 km): R = far
  sun visibility beyond CSM reach, G = sky aperture multiplying ambient
  (valley grounding). **Vertex AO** baked at mesh decode (disk cache).

#### Cloud display and shadow fixes (validated by the dev)

- **Bright squares/outlines around foliage and far summits in front of
  clouds.** The half-res cloud texel under a leaf was neutral, so the
  sky pixels sharing it lost their cloud. Now a texel is marched with the
  FARTHEST depth of the pixels it covers (`skyclouds.frag`), the display
  blur only mixes texels of matching depth (`postblur_depth.frag`), and
  the tonemap matches each pixel against the depth its texel was marched
  with (`cloudUpsample`): a pixel no texel matches gets no cloud. Depth
  matches are RELATIVE — under reversed-Z a far summit sits within 1e-4
  of the sky and no absolute tolerance separates them (the shared
  `bilateralWeights` gained the same term, mist included).
- **Cloud shadow edges flickering on the ground.** The sun bake dithers
  its sample heights per frame; only the view march had a temporal
  resolve. The bake now averages its optical depth against the previous
  map (two maps swapped per frame, lane `cloudMapHistory`, 90% kept).
  Not measured in numbers; judged on screen.
- **Amortized clouds (validated by the dev).** One pixel in N
  (1, 2, 4; `skyCloudAmortize`, "Cloud march: 1 pixel in N", console
  `cloudmarch`) is marched per frame in `skyclouds.frag`, the others
  keep their reprojected history; `cloud_bake.frag` integrates one texel
  in N the same way (exact copy: the map moves by whole texels). The
  turn comes from the frame counter (`uTime.y`), not from the clock: a
  clock skips turns below 60 fps. Measured at N = 4, 1920x1080, RTX 4070
  SUPER: bake 0.51 -> 0.18 ms, march 0.21 -> 0.15 ms. The ground shadow
  follows its cloud N times more slowly (same share of history kept).
- **Sea of clouds sliders (validated by the dev).** Lane
  `cloudSheetInfo`: swell depth (troughs, share of the thickness), slope
  shading, trough shading — "Cloud sea: ..." in Fog & clouds, console
  `cloudsea <swell> [slope] [trough]`; defaults = the former constants.
- **Far trees behind a cumulus (validated by the dev).** A pixel no
  half-res tap matches is nearer than what its texels were marched to:
  `cloudUpsample` gives it no cloud only when it stands in front of the
  slab's entry along its ray (`cloud_slab.glsl`, shared with the march);
  past the entry it takes the taps' cloud. Not covered: the grazing
  band, where the 2D dome draws on sky pixels only.
- **Trail of a tree across the clouds when the camera slides
  sideways.** The sky a tree uncovers had no cloud history, and the
  resolve blended that "nothing" in. A texel behind geometry now writes
  a transmittance a hair above 1 (`kHidden`, `skyclouds.frag`); the
  resolve reads the mark back and takes the fresh march alone there.

## 4. Performance

### 4.1 Tooling

- **GpuProbe / F6 panel**: per-pass GPU ms (ring of 4 frames, never
  blocking), CPU column (FrameProbe), geometry counters (Mtri per system
  — the honest dissection on Metal, where mid-pass timestamps are
  structurally meaningless: `caps().midPassTimestamps`).
- **JobProbe / "Worker jobs" F6 table + `cpu bakes` log line**: named
  worker-bake costs (the CPU side the GPU table never saw). The CPU
  economy work — the shared `render::HeightField` pyramid the coarse
  maps (light/shade/mist/pool, occlusion, far terrain, minimap) sample
  instead of pointwise `terrain::height()`, the rect-scoped
  `contentTouchedSince` invalidation, the trigger hysteresis knobs —
  is journaled in **`docs/CPU-PERF.md`** (baseline, per-brick numbers,
  invariants). Master A/B: "Shared height field" (Terrain panel).
- **`gpu budget` log line**: the F6 table auto-logged once at frame 2000
  (warmup passed, window full) — measurement for scripted/headless
  sessions.
- **Protocol**: Release, 4 spots (exterior ridge with sea, village,
  interior hall, storm), avg+max per pass, 360° + fast movement.
  Measure first — a pass under 0.5 ms is not worth a brick. The spawn
  spot deliberately faces a wall (kept so baselines stay comparable).
- Sync validation on every barrier/queue change (§1.2).

### 4.2 Current numbers (2026-07-26)

- **M1 Release, spawn spot**: serial baseline **34.7 ms** → scoped
  barriers (PG1) **26.4 ms** → +pipelined GI (PG2, neutral on M1 —
  MoltenVK doesn't overlap across submits, but composite drops
  0.33→0.02 ms and the structure is the PC prerequisite) → +async
  compute (PG3) **19.2 ms** — the RC chain (~7.5 ms) fully hidden.
  In-game: forest 15–17 fps before the chantier → **27 fps min** after.
  Sum-of-passes ≈ total means no overlap; totals below sums prove it.
- **M1 verdict: vertex-bound** (V8c: quarter-res pixels changed mainPass
  by ~1 ms) — the M1 levers are geometry (imposters, low-twin veg in
  main/reflection, grass density), not resolution. Render scale was
  built, measured useless on M1, and retired (the measurement was the
  deliverable).
- **CSM caster cull** (V8b): shadows 35–50 ms → ~5 ms (÷7) once culled
  per cascade volume.
- **RTX 4070 baseline (10 ms) is STALE** — pre-RC/froxels/clustered, on
  GL. First PC session: re-baseline via the gpu-budget line, sync
  validation pass, GL 4.6 visual parity check.

### 4.3 Remaining levers (see roadmap)

CSM static/dynamic split cache (P5b) — only if `shadows` still dominates
after round-robin+cull; upload stall re-measure (P6 — the
persistent-mapped staging ring IS built, §1.2; what remains is
re-measuring the terrain streamer and a byte budget if it still bites);
grass = knobs + measurement only until its visual redo; vegetation
imposters (deferred decision); per-queue GPU timestamps and the
transfer queue are BUILT (§1.2) — first rc* reading on M1: inject 3.0 +
build 2.5 + merge 3.3 ≈ 8.9 ms of async chain, which promotes the RC
tuning pass (targets 1–2 ms via the GI panel knobs) to the biggest
single lever on the table.

### 4.4 View distance at scale (chantier 2026-08-02)

The terrain ring is live-tunable **8–45 chunks (512–2880 m), default
30**. Everything that pinned the old 960 m ring now derives from the
radius — the checklist, for the next time a cap hides somewhere:

- **Camera far plane** follows the ring (`updateCameraFarPlane`,
  ≥ ring × 1.3; the fixed 1600 clipped everything past it).
- **Terrain LOD4** (4 quads/side) beyond 12 chunks; `lodForDistance`
  bands and the pool cores (`kLod3CoreSide`/`kLod4CoreSide`) are the
  same truth, `kMaxViewRadius` is THE single slider/pool/clamp cap.
  Pools ≈ 45 MB at radius 45 (LOD4 slots are 2.6× cheaper than LOD3).
- **Coarse LODs stay under the water** (`terrain::meshHeight`,
  `MeshWater`): a 4-16 m triangle between a bank vertex and a bed or
  lake-floor vertex crossed the water surface (ground drawn through a
  sheet's rim at a cliff foot, ribbons narrower than the spacing
  bridged shut — measured 48 % of ribbon axes and 8 % of lake cells
  at LOD4). Every vertex whose triangles reach wet water (a sheet, or
  a ribbon whose exact ground lies under its surface) is clamped
  0.3 m under the lowest such surface; a buried ribbon clamps
  nothing. Price: a water-level shelf no wider than the spacing. The
  water is gathered once per chunk from `TerrainParams::water`; a
  lakes-only publish re-meshes the chunks it covers; A/B in the
  terrain panel (Culling & debug). Journal: `docs/PAYSAGE.md` §7.7.
- **The far rings are cut under the resident chunks**
  (`FarResidencyUbo`, `far_terrain.frag`): the 62 m backdrop's min
  envelope (35 m half-cells of the 16 m pyramid) misses slots a few
  metres wide, and the ring-edge restoration of true heights starts at
  0.85 × ring while LOD4 chunks stay resident to 1.0 × — the far mesh
  bridged gorges over the exact floor. One bit per resident chunk of
  the ring (+2), refilled every frame (`TerrainSystem::collectResidency`),
  the fragment discards where the exact ground is drawn; a streaming
  hole keeps its backdrop. A/B in the terrain panel.
- **Baked tree impostors** (`TreeImpostorAtlas`, `far_tree.*`): the
  far-tree billboards read an atlas of the real variants — each tree
  rendered with its own pipeline and materials from 8 azimuths × 2
  elevation rings into 128 px tiles under a bake frame (ortho camera
  per view, white ambient, no sun/fog/season/wind/fire), re-baked
  when the variant meshes land. The fragment blends the two nearest
  azimuth tiles, un-premultiplies by the baked coverage and lights
  with an ellipsoid normal. The analytic discs stay as the A/B
  (`ImpostorPush.info.x`). Journal: `docs/PAYSAGE.md` §7.7.
- **Far impostors = the real trees** (`replayTreeScatter`,
  `VegetationScatter.cpp`; `FarTerrain` bake): the far bake replays the
  vegetation scatter's tree rule chunk by chunk on its own 35 m
  half-grid — same candidate grid, seed, draw order and gates — so each
  billboard stands where its tree will, with its variant, scale
  (`TreeSilhouette::heights`), yaw and tint. Past `kFullReplay` (1.2 km)
  the candidates thin to a stable hash subset (`kThinnedKeep` 0.25 by
  `kThinnedBy` 2.6 km), decided before any terrain work.
- **Real-tree / impostor handoff** (`propPresence`, `prop_encoding.glsl`,
  `uVegInfo.w`): the prop keeps its size and dissolves by screen dither
  (IGN, depth writes kept, no blending) over a band at the end of its
  reach — `tree.frag` keeps the pixels whose presence beats the noise,
  `far_tree.frag` the complement, `shadow_prop.frag` dithers the caster
  in shadow-texel space (PCF softens it). Fully absent impostor quads
  collapse in the vertex shader. A/B (`Tuning::treeDitherHandoff`, off =
  the legacy scale shrink over the last 14 %) + band slider in the
  terrain panel, Vegetation.
- **ChunkOcclusion** rings/rays follow the ring (`configure`): reach =
  the full ring, fan doubles past 1 km so a ray still subtends < 1
  chunk. Horizon table cost grows with both.
- **GpuOcclusion** `kMaxCandidates` 49152: a candidate without an
  indirect command NEVER draws, so the list must never truncate —
  a clip logs loudly and falls back to the full CPU path.
- **Vegetation**: ring 4–24 chunks; the per-instance tree fade
  (`treeFadeEnd`, baked at scatter) and the far-impostor fade-in
  (`uFogLayerInfo.w`) track it together; instance pool sized for the
  max ring (~40 MB).
- **TerrainLightMap** span 3072 m (1024² keeps ~3 m texels).
- Request budget doubles past radius 24 (cold-start fill).
- Does NOT scale: grass (192 m by design), shadow cascades (800 m),
  FarTerrain (rings 18/57.6 km, already past any ring), fog closure (reads the
  ring from the UBO).

M1 Air protocol at radius 30 and 45: F6 four-spot numbers + GPU memory
(pools + instance pool + Hi-Z buffers ≈ +75 MB vs the r15 build), and
the `GpuOcclusion … clip` warning must never appear.

### 4.5 Chantier PERF (2026-12-17) — baseline and journal

Target: the PC (RTX 4070 SUPER, 1920x1080, Vulkan, Release). Protocol:
`MEADOWS_BOOT=sandbox` + `MEADOWS_BOOT_CONSOLE`, four spots on map
(0, 0) seed 1337 — *spawn* (as booted), *hills*
(`look 4424 3984 60 5400 4800`), *high* (`look 4424 3984 400 7000 6500`),
*village* (`village 0`) — each read with `gpuperf reset; wait 4;
gpuperf; cpuperf`. Tools added for it: the `cpu frame` log line next to
`gpu budget`, the `cpuperf` console command, the "Main thread" table of
the perf panel (`core::FrameProbe` keeps a 120-frame window per scope),
and the main-pass sub-timers on a discrete Vulkan GPU
(`midPassTimestamps`): `mainVeg`, `mainGrass`, `mainTerrain`,
`mainMeshes`, `mainFar`.

Baseline, GPU ms (avg over the window):

| Spot | frame | mainPass | mainVeg | mainTerrain | mainGrass | ssdm | shadows | veg Mtri |
|---|---|---|---|---|---|---|---|---|
| Spawn | 8.73 | 3.94 | 2.68 | 0.94 | 0.26 | 2.44 | 0.98 | 4.9 |
| Hills | 6.70 | 4.24 | 2.49 | 1.24 | 0.27 | 0.30 | 0.87 | 7.5 |
| High | 4.27 | 2.35 | 1.28 | 0.92 | — | 0.25 | 0.43 | 4.5 |
| Village | 8.34 | 5.09 | 2.83 | 1.26 | 0.93 | 1.04 | 0.92 | 4.2 |

Main thread, ms: frame period 16.7 (vertical sync holds the frame at
60 Hz), `update` 0.2-0.3, `render` 3.7-4.4, of which `copyHizWater`
1.3 (the cull candidate list), `shadows` 0.8, `water` 0.3-0.6. Worker
bakes over the boot window: 21.2 s — waterSim 1616 x 4 ms, cliffMasonry
289 x 18 ms, terrainLightMap 2 x 1.7 s, vegScatter 841 x 4 ms. Boot:
scene rebuild 7.07 s (map world 3.2 s, render resources 3.3 s), veil
gone 1.1 s later.

What the baseline says:

- **The vegetation is the frame**, not the ground: 2.5-2.8 ms of a
  4-5 ms main pass, 4 to 7.5 million triangles submitted (all passes).
  The ground shader, taken for the costliest, is 0.9-1.3 ms.
- **The main thread is not the limit** (4 ms of a 16.7 ms period): a
  render thread would buy nothing here.
- The boot duplicates measured in October (each chunk meshed and
  scattered twice) are gone: 3721 meshes, 841 scatters, 49 grass chunks.

**Brick 1 — a variant is submitted only within its reach.** The
`vegload` console command (ring triangles by variant and level) showed
34.5 million triangles resident, 16 of them the "mass" plants whose
instances dissolve at 35 m, drawn over the whole 900 m ring; plants
(60 m), pebbles (90 m) and debris (300 m) likewise. Each chunk now keeps,
per variant, the farthest fade end of its instances (`Chunk::reach`),
and neither the cull candidates, the CPU draw nor the shadow casters
submit a variant whose chunk lies farther than that from the camera.
The image is unchanged by construction: past its fade end a prop's
presence is 0 and every one of its pixels was discarded
(`propPresence`, `tree.frag`).

| Spot | frame | mainPass | mainVeg | shadows | cull list (CPU) |
|---|---|---|---|---|---|
| Spawn | 8.73 -> 8.70 | 3.94 -> 2.56 | 2.68 -> 1.32 | 0.98 -> 0.72 | 1.33 -> 0.78 |
| Hills | 6.70 -> 5.20 | 4.24 -> 3.13 | 2.49 -> 1.53 | 0.87 -> 0.72 | 1.31 -> 0.77 |
| High | 4.27 -> 4.05 | 2.35 -> 1.91 | 1.28 -> 0.61 | 0.43 -> 0.37 | 1.30 -> 0.78 |
| Village | 8.34 -> 5.82 | 5.09 -> 3.04 | 2.83 -> 0.97 | 0.92 -> 0.60 | 1.41 -> 0.79 |

(The spawn frame did not move because `ssdm` read 4.19 ms in that run
against 2.44 in the baseline: the pass varies from run to run at that
spot, to be looked into.)

**Brick 2 — the ground draws after the vegetation and the grass.**
Its fragments under a tree, a rock or a blade of grass are now rejected
by the depth test before they are shaded (`terrain.frag` neither
discards nor writes depth). `mainTerrain` 0.94 -> 0.28 ms at the spawn,
1.25 -> 0.75 in the hills; the vegetation gives part of it back (the
ground no longer hides the props behind a rise: `mainVeg` 1.32 -> 1.80
and 1.53 -> 1.64). Net main pass: 2.56 -> 2.36, 3.13 -> 2.72,
1.91 -> 1.76, 3.04 -> 3.08 (spawn, hills, high, village). Same image.

**Brick 3 — the screen relief scatters instead of searching.** The
SSDM resolve was 98 % of its chain (3.81 of 3.89 ms at the spawn, a
trunk filling a fifth of the screen): each destination pixel walked the
bounds quadtree, up to 160 nodes where the relief is dense. The same
verdict is now written by the SOURCES: three compute dispatches, one
thread per chain pixel (`ssdm_scatter_*.comp`) — clear, raise the
nearest displaced depth of every pixel a moved source lands on
(`atomicMax` over a word per pixel), then claim the pixel for the
source that holds that depth. The resolve reads the claim
(`SSDM_SCATTER` in `ssdm_resolve_body.glsl`); the gather fallback of the
holes, the half mode and the upsample are untouched. Among equal
depths the claim key orders the sources as the walk met them (last
16 px tile first, then last child at each level). A device without
compute shaders keeps the quadtree walk.

Checked with a build whose resolve ran both and coloured every pixel
where they picked different sources: none in the village and the hills;
0.04 to 0.09 % of the forest views, all but a dozen being a nearer
source the walk had missed (its bounds prune drops a few), the dozen
being equal depths picked in another order. `ssdmwalk` forces the walk
and `freeze` holds the render clocks, for such comparisons.

| Spot | ssdm | frame (baseline -> now) |
|---|---|---|
| Spawn | 3.89 -> 0.20 | 8.73 -> 4.96 |
| Hills | 0.30 -> 0.16 | 6.70 -> 5.38 |
| High | 0.25 -> 0.17 | 4.27 -> 3.48 |
| Village | 1.04 -> 0.16 | 8.34 -> 5.17 |

**Found on the way — the water simulation map was garbage under
Vulkan.** `WaterRenderer::uploadSimTextures` hands `createTexture` f32
RGBA for an `RGBA16F` texture, as the GL backend expects (`GL_FLOAT`);
the Vulkan backend copied the bytes raw, so the surface shader read f32
halves as half floats (depth and current of the live window). Same
defect as the one already fixed for `R16F`; the contract is now one for
both half-float formats (f32 components in, converted on upload;
`kFormatTraits` says 16 upload bytes for `RGBA16F`). Its own commit: the
water of the live window changes slightly under Vulkan (depth tint,
foam flag), to be judged by eye.

**Render scale, and what it says of this GPU's frame.**
`WorldRenderer::Tuning::renderScale` ("Render scale" slider, console
`renderscale`): the offscreen target, the Hi-Z pyramid and the frame
uniforms take the window's size times the scale, the composite stretches
the scene to the window, the UI stays at the window's size. 1 = the
image as before.

Measured at the spawn spot, 1080p window:

| scale | pixels | frame | mainVeg | mainTerrain | mainGrass |
|---|---|---|---|---|---|
| 1.00 | 100 % | 4.56 - 4.65 | 1.87 - 1.93 | 0.27 - 0.31 | 0.23 |
| 0.75 | 56 % | 4.75 | 1.98 | 0.28 | 0.22 |
| 0.50 | 25 % | 4.36 | 1.64 | 0.25 | 0.21 |

A quarter of the pixels buys 5 % of the frame: on the RTX 4070 SUPER the
frame is bound by geometry and by fixed-size work (4.7 to 5.5 M
vegetation triangles, the cascades, the radiance cascades' compute), not
by shading. Three structural ideas are closed by this on this machine,
and stay open for a pixel-bound GPU (the MacBook Air), where the scale
itself is the first lever:

- temporal undersampling (render low, reconstruct) — ceiling 0.2 ms;
- a ground material cache (the terrain's shading is 0.3 ms and does not
  follow the pixel count);
- a visibility buffer (already closed: the main pass is geometry).

**Cached sun shadows, closed by measurement.** Without the terrain in the
cascades the pass costs the same within noise (0.68 against 0.71 ms at
spawn): the cost is the vegetation casters, and they sway with the wind
and fade with the camera's distance (`shadow_prop.vert`) — a cached
cascade would freeze their shadows.

**Vegetation culled cell by cell around the camera.** The frame being
geometry, the question was which triangles are submitted for nothing: a
vegetation candidate was a whole chunk of one variant, its box the 64 m
chunk padded for the largest prop of any family (26 m to each side, 86 m
up) — 116 m wide. Around the camera such a box nearly always touches the
frustum and is never hidden by the Hi-Z pyramid: the chunk drew whole.

Within `kFineCullRing` (4 chunks) a variant's instances now go cell by
cell (`kCullCells` = 4 per chunk side, 16 m): the instances are packed
in cell order when the chunk lands, and each cell's candidate carries
the box of ITS instances grown by the variant's measured extent
(`VariantExtent`: every detail level's vertices, the leaf cards'
expansion, the gust's reach; grown as meshes land, never shrunk). No
shader changes, no new pass: more candidates through the same cull, with
the cull's own one-frame slack (NDC guard band 1.15, 16 m plane margin)
as for the terrain. `kFineCullBudget` bounds the cell candidates of a
frame; past it a chunk goes whole.

Measured by alternating the old and new candidates in ONE run (the GPU's
clock drifts from run to run by more than the gain):

| Spot | veg candidates | mainVeg | frame | CPU copyHizWater |
|---|---|---|---|---|
| Spawn | 2 705 -> 4 995 | 1.95 -> 1.55 | 4.99 -> 4.74 | 0.38 -> 0.48 |
| Hills | 2 700 -> 4 968 | 1.91 -> 1.49 | 5.05 -> 4.73 | 0.38 -> 0.48 |
| Village | 2 515 -> 4 362 | 1.06 -> 0.55 | 4.98 -> 4.89 | 0.39 -> 0.48 |

Captures of four scripted views, cells on against cells off, differ as
much as two runs with cells off (the run-to-run noise). To judge by eye:
a tree now CAN be hidden by a ridge or a house, so it can appear one
frame late when the camera clears the occluder at speed — the terrain's
existing behaviour, new for the vegetation.

**The sun cascades take the same cells.** `drawDepth` tests each cell of
a chunk within `kFineCullRing` against the cascade's volume and draws
the cells that pass; the first cascade is narrower than a padded chunk.
Alternated in one run: caster triangles 4.7 M -> 2.9 M (spawn, hills),
4.8 M -> 2.7 to 3.5 M (village); GPU `shadows` 0.84 -> 0.62 ms, 0.85 ->
0.57, 0.67 -> 0.54; CPU `shadows` 0.50 -> 0.61 ms (one draw per cell
instead of one per chunk). Note: the « vegetation triangles drawn » of
`gpuperf` counts the CPU-submitted draws only — the shadow casters; the
main pass goes through indirect commands the CPU cannot count.

**Grass culled and thinned cell by cell.** Same finding, larger: the
grass reaches 190 m and its chunks are 64 m, so the camera's chunk drew
every blade behind the camera, and its density prefix was cut for the
chunk's NEAREST point — full density for a whole chunk the camera stands
in. A chunk's blades now go in cells of 16 m (`GrassSystem::kCells`),
key-sorted inside each cell (the worker orders them after
`scatterGrass`, whose output and golden do not change). `draw()` tests
each cell's box (roots grown by the tallest blade's reach) and cuts each
cell's prefix at the cell's own nearest distance, read from a table of
counts per density step (`Cell::kept`): a superset of what `grass.vert`
keeps, by construction, where the chunk-wide cut relied on a 3 % margin
for sampling noise. One `drawIndexed` per cell with a first instance;
front-to-back order is per cell.

Measured by alternating both in one run:

| Spot | blades submitted | mainGrass |
|---|---|---|
| Spawn | 83 000 -> 34 000 | 0.29 -> 0.18 |
| Hills | 134 000 -> 32 000 | 0.29 -> 0.07 |
| Hills, other side | 177 000 -> 58 000 | 0.38 -> 0.12 |
| Village | 431 000 -> 166 000 | 1.0 -> 0.49 |

CPU `mainPass` unchanged (0.21 to 0.35 ms). Captures: equal to the
run-to-run noise. `gpuperf` now prints the blades submitted.

**Grass born on the GPU — not built, by this measure.** What the cells
leave on the table is the blades of a visible cell that are hidden or
off screen (at most the 0.07 to 0.49 ms above) and the worker scatter
(49 chunks x ~21 ms for a full ring, ~7 chunks per 64 m walked). Moving
the scatter to compute would port every rule it reads (density, species,
water, paths, slope) and drop its golden, for under half a millisecond
of frame on this machine. To reopen on the small machine if `mainGrass`
weighs there.

## 5. Durable lessons (cross-chantier)

1. **Measure first.** Remedies without measurements are hypotheses —
   paid twice (P0 rule; render scale retired by its own measurement).
2. **UBO lockstep through the lane table** (§2.3). After any shared-type layout
   change: clean rebuild (ninja header-dep miss → stale-object heap
   corruption).
3. **Fill-rate cutout is enemy #1** (leaf-cards verdict). Opaque +
   early-Z wherever possible.
4. **Barriers are permission, not bookkeeping**: a broad barrier
   serializes the whole GPU; scope destinations (PG1: −8 ms from
   scoping alone). Under overlap, per-pass timestamps blur — trust the
   frame total.
5. **Standard validation sees zero races; sync validation sees them
   all** (V7e, V8a ×3, PG3 ×2). Vulkan work ships with a clean
   sync-validation run, every time.
6. **In-place dynamic-buffer writes race frames in flight** — staged
   copies inside the frame CB (`recordHostUpdate`); GL only *looked*
   immune because the driver versions updates.
7. **Temporal jitter must be white in time** (integer hash per
   cell+frame). A translated spatial pattern gives the EMA marching
   bands it can never erase; don't jitter smooth analytic signals at
   all (variance without banding to hide).
8. **Quantization anchors are artistic constants**, never scene
   measurements (adaptive ramp post-mortem).
9. **GPU→CPU readbacks**: staging + fence, poll never block (a sync
   readback once cost 25 ms/frame); keep last verdict while pending.
10. **Wind/cloud phase time is accumulated**, never `t × speed`.
11. **Tiled GPUs (Metal) can't time mid-pass** — gate sub-probes on
    `midPassTimestamps`, dissect with geometry counters instead.
12. **Planar-reflection culling uses the non-oblique projection.**
13. **Hi-Z pyramids in compute** (fragment self-feedback is UB).
14. **Check Apple clang before blaming code** (nested-class default
    initializers, missing libc++ features) and mind the Vulkan loader
    RPATH — both bit at first M1 build.
15. **Shader-compile failure at first load aborts** (only hot-reload
    keeps the old program) — RHI hardening candidate.
16. **Billboards face the viewpoint of the pass drawing them** — never
    "the camera". The contract as implemented: `tree.vert` expands leaf
    cards from the bound frame UBO's viewProj rows (main or mirrored
    view), `shadow_prop.vert` from the bound ShadowUbo's matrix (sun
    cascades, rain occlusion) — so any new pass (cubemap capture,
    impostor bake, top-down) gets correct orientation by construction,
    just by binding its own matrix. One rider: a MIRRORED pass must
    also tell billboard shaders to flip their corners
    (`uLeafLodInfo.z`) — a self-orienting quad keeps its screen winding
    under the mirror, so the pass's inverted front face back-face-culls
    it while static geometry renders fine (the leafless-reflected-trees
    bug).

17. **A barrier is recorded FOR a queue family.** Stage masks a family
    cannot execute (shader stages on the transfer-only upload queue,
    graphics stages on the async-compute queue) and EXCLUSIVE images
    touched from a second family are undefined behaviour the standard
    validation layer DOES report — and for three weeks the game shipped
    them on every texture upload while an intermittent access violation
    inside `nvoglv64.dll` (five crash dumps, same offset) was filed as
    "driver flakiness". Lesson: a validation error at exit or in a tool
    is never noise; read the first one. And `MEADOWS_BOOT=story|sandbox`
    + `MEADOWS_BOOT_SECONDS=N` boot the real scene unattended, so a
    crash seen in play can be reproduced and stress-run from a shell.
    Second half of the same lesson: **an unfenced async submit made
    BETWEEN frames is covered only by the NEXT frame's fence.** The
    deferred-free queue parked such a copy's staging and command buffer
    under the current frame counter, whose slot fence had already been
    submitted — freed one frame too early at every scene load ("buffer
    in use"), and the validation layer itself crashed at exit on it.
    `asyncParkFrame()` parks one frame later outside a frame; the pools
    are reset after the teardown idle (a buffer left recording by a
    quit). vksmoke went from a segfault halfway through to 40 PASS and
    a clean validation run.

### 4.x Screen relief walk and draw order (measured)

1920x1080, RTX 4070 SUPER, clear 14 h, frame / mainPass / ssdm in ms
(two runs each, ~0.1 ms apart):

| View | Before | Relief walk | + draw order |
|---|---|---|---|
| Hills | 11.24 / 5.25 / 3.42 | 9.01 / 5.17 / 1.40 | 8.59 / 4.79 / 1.27 |
| Village | 12.16 / 6.00 / 3.60 | 9.84 / 5.95 / 1.30 | 9.14 / 5.49 / 1.09 |
| High, far | 10.36 / 4.67 / 3.27 | 7.33 / 4.91 / 0.26 | 7.07 / 4.58 / 0.26 |

- **Relief walk (SSDM).** The bounds quadtree holds the MOVED pixels
  only (flow alpha; under 0.3 px a displacement is dropped) and an
  unmoved pixel is its own first candidate: no walk where no relief
  reaches. The full-res `bounds0` pass is gone (the tree starts at 2x2,
  `ssdm_bounds1.frag`). Bounds are padded by the half-float rounding of
  a pixel coordinate.
- **Draw order.** The far rings draw after every nearer opaque (inner
  ring first) instead of first; the cull candidates are sorted nearest
  first, an order the dispatch keeps inside each group, so the indirect
  terrain and tree draws run front to back. The CPU fallback path
  (`TerrainSystem::draw`) is still unsorted.

## 6. Roadmap (consolidated next steps)

### 6.0a Chantier REVERSED-Z (in progress)

Uniform depth precision to the horizon (0..1 non-reversed loses
~d²·1.2e-6 m; two workarounds already shipped — FarTerrain's
distance-growing sink, the water pipeline's negative bias). Scope: the
CAMERA-PERSPECTIVE path only. The whole shadow path (CSM ortho, rainOcc
ortho, keyShadow perspective-light, caster pipelines `Less`, PCF
samplers `LessEqual`, positive caster biases) and the 2D sprite path
stay non-reversed — ortho depth is linear, there is nothing to fix, and
the light-space conventions are self-consistent.

- **R1 — matrices/pipelines/clears**: `Camera3D::proj` swaps
  near/far in `glm::perspective` (the ZO idiom); the 12 camera
  pipelines flip `Less→Greater` (sky `LessEqual→GreaterEqual`); main +
  reflection passes clear depth to 0; water bias signs flip to
  positive; `SceneEditor::mouseRayDirection` swaps its near/far ndc z;
  `Frustum` near/far labels updated (volume unchanged — plane
  extraction is label-agnostic).
- **R2 — oblique clip rederived**: the mirror plane becomes the NEAR
  boundary (ndc z = 1, clip z = w); the preserved corner q sits at ndc
  z = 0. rowZ' = rowW − C/dot(C,q) with q = inv(P)·(±1, ±1, 0, 1).
- **R3 — Hi-Z & shader constants**: hiz_first/hiz_down max→min
  (farthest = smallest now), chunk_cull nearest=max / compare and
  guard flips, sky.vert far-pin 1→0, sky-detect epsilons in
  godrays/contactshadow/skyclouds.
  **Lesson — ray constructions hide depth constants.** Three shaders
  built per-pixel ray DIRECTIONS from two unprojected ndc depths
  (froxel_inject/cluster_cull at 0.1/0.9, rc_debug at 0/1) — not
  comparisons, so the audit grep missed them. Reversed, `far − near`
  pointed BACKWARD: the froxel fog injected for the opposite
  hemisphere (its sky ceiling tested altitudes behind the camera — fog
  shimmering in the sky) and the light clusters binned the wrong
  cells. Near is ndc z ≈ 1 now; the constants swap.
  **Lesson — sky epsilons do NOT mirror.** `depth >= 0.99995` flipped
  to `<= 0.00005` classified all terrain beyond ~900 m as sky (the
  reversed hyperbola flattens toward 0 far faster than the old one
  flattened toward 1): the sky clouds and god rays marched over the
  far hills and the epsilon frontier shimmered per pixel. Sky is
  EXACTLY the far clear (0.0, the dome writes no depth) — the correct
  reversed test is `depth < 1e-8`, effectively "the untouched clear".
- **R4 — validation**: sync validation 0 hazards; budget line
  unchanged; the readback occlusion verdict is the ORACLE for the
  flipped Hi-Z (same occluded ballpark, panel counter) — one reason I6
  runs after this chantier; dev visual pass, then optionally soften
  the two precision workarounds to confirm the root cause is gone
  (they stay: harmless and they cover the GL fallback if it ever runs
  non-reversed).

### 6.0 Chantier GPU-DRIVEN INDIRECT (in progress)

Replace the Hi-Z cull's CPU fence readback with GPU-written indirect
draws — the cull's verdict never leaves the GPU. Motive: PC scales with
scene density through submission cost; the readback machinery
(fence/staging/pendingKeys + per-chunk CPU loops) is the part that
doesn't. Same one-frame verdict latency as today (pyramid from frame N
depth, commands consumed frame N+1).

- **I1 — RHI bricks (DONE)**: `BufferUsage::Indirect` (SSBO-writable +
  indirect-readable, its own `bufferReadScope`),
  `CommandBuffer::drawIndexedIndirect(buffer, offset, drawCount,
  stride)` + `rhi::DrawIndexedIndirectCommand` (identical Vulkan/GL
  layout), `DeviceCaps::multiDrawIndirect`, `BarrierStage_Indirect`.
  GL46 = `glMultiDrawElementsIndirect`; GL41 caps off (CPU path
  remains, degraded-mode contract).
- **I2 — terrain vertex pool (DONE)**: per-chunk vertex buffers became
  fixed slots in one pooled buffer per LOD (slot index × slotVerts IS
  the `vertexOffset`; 4485/1221/357/117 verts per slot). Sized for the
  slider's max radius (~30 MB total, no growth path; a full pool drops
  the upload with a warning and the chunk re-streams). Uploads ride
  the upload queue — whose last-frame-graphics WAR wait is what makes
  overwriting a live slot legal. Freed slots COOL FOR TWO FRAMES
  before reuse (a stale command may still reference them: one frame of
  ping-pong + one of cull back-pressure).
  **Lesson — pool-full must STEAL, never just drop.** V1 dropped the
  upload and re-requested: in fast flight the trail of chunks awaiting
  their LOD swap holds every near-LOD slot, and the CENTER-OUT request
  budget (8/frame) is then entirely consumed by the near ring's doomed
  re-requests — the far swaps that would free the slots are never even
  asked for. A LIVELOCK: the terrain under the camera stops streaming
  for good. Fix: `stealFurthestSlot` frees the furthest resident chunk
  of that LOD (overdue for its swap anyway; the far mesh covers it) so
  the retry converges once cooling passes, plus LOD 0-2 headroom of
  several rings (64/128/384 slots, ~46 MB total).
- **I3 — chunk_cull writes commands (DONE)**: candidates carry
  group(=lod)/indexCount/vertexOffset, arrive counting-sorted by group;
  the dispatch writes one command per candidate (culled =
  `instanceCount 0` — no drawIndirectCount dependency), into a
  PING-PONG pair (the frame consuming side N-1 never races the write).
  The command adds a frustum test with a 1.15 guard band (commands are
  consumed with a one-frame-stale camera); the CPU-readback verdict
  stays pure occlusion (its consumer applies a fresh frustum).
- **I4 — terrain indirect draw (DONE)**: per LOD one
  `drawIndexedIndirect(drawCount = lodCandidates)`; the cull's barrier
  covers Transfer | Indirect. "Indirect draw" checkbox next to the
  Hi-Z one (A/B); falls back to the per-chunk loop whenever the
  commands aren't fresh (interiors, back-pressure > 1 frame, GL 4.1).
  Sync validation: 0 hazards, 75 s. **Pending dev visual A/B** (valley
  floor + fast rotation + LOD-swap watch: a wrong-mesh flash would
  mean the slot cooling window is too short).
- **I5 — vegetation indirect (DONE)**: per-chunk instance buffers pool
  into ONE buffer (variable-size blocks, first-fit + coalescing,
  two-frame cooling like the terrain slots; ~12 MB, overflow drops the
  chunk's scatter with a warning and it re-streams). Candidates: one
  per chunk×variant, group = 4 + variant*3 + level — the LOD level is
  picked at candidate time exactly like draw() picks it, consumed one
  frame later. The command carries
  `instanceCount = counts[v]` and `firstInstance = poolOffset +
  firstInstance[v]` (the cull entry grew a second uvec4;
  kMaxCandidates 8192, kMaxGroups 40 — a clipped candidate list makes
  run() report the commands unfit and the frame falls back to the CPU
  loops, since a missing command would be silently missing geometry).
  The vegetation readback keys only ever ADD verdict entries the
  terrain AABBs already imply (bigger boxes). Showcase mode and the
  reflection/shadow passes stay on the legacy path. Sync validation:
  0 hazards, 75 s. **Pending dev visual A/B** (forest belts at every
  LOD ring boundary + chunk streaming while flying).
  **Lesson — the command frustum needs TWO tests.** V1 kept the Hi-Z
  verdict's "near-plane corner → visible" conservatism: the whole back
  half of the ring drew (the vegetation pads make every nearby box
  near-plane-adjacent) and mainPass DOUBLED (6.6 → 13.7 ms on M1).
  Boxes the projection can judge use the proportional NDC guard band
  (1.15 — covers a frame of rotation at any distance); near-plane
  straddlers use the frustum PLANES with a 16 m world margin (they are
  close, a frame of motion is small in meters). mainPass 13.7 → 8.0;
  the remaining ~+1 ms vs the CPU loop is the guard band's overdraw —
  the GPU-driven trade (M1 pays a little vertex work, the PC sheds its
  per-chunk submission cost), tunable via the guard scale if it bites.
- **I6 — readback retirement (DONE)**: stagingBuffer/fence/pendingKeys/
  collectResults and the chunk_cull visibility SSBO are gone — the
  cull's verdict lives ONLY in the indirect commands and never crosses
  the CPU. The legacy draw paths (interiors, GL 4.1, candidate
  overflow) keep `ChunkOcclusion` (CPU horizon) + fresh frustum; the
  panel's "occluded GPU" counter went with the readback (the culling
  now shows in `drawn` when the indirect path is on). The chantier is
  COMPLETE: the Hi-Z pipeline is pyramid → cull → commands, one
  dispatch, zero round-trips.

Out of scope (deliberate): shadow/rain/reflection passes keep their
Chebyshev/frustum CPU culling (they never consulted the occlusion
verdict); grass and FarTerrain are outside the verdict entirely.

**Pending dev validations** (features live, eyes needed): Hi-Z occlusion
visual check (valley floor + fast rotation, A/B checkboxes); volumetric
at critical hours (dawn/noon/dusk/night/storm, Morning Mist fogStart
re-tune); torchbench night session — clustered A/B, "Light splat bounce"
exterior tune, F6 numbers into §4; key-shadow atlas orientation check
(TableSpot interior); GI latency sanity pan (pipelined+async, should be
indistinguishable).

**Lighting**: light LOD (beyond X m a torch = emissive + bloom + froxel
halo, zero direct slot — a natural `shadowMode` tier); stylized local
specular (torch glints) + ambience cubemap; moon as the night CSM
directional (pure data); cached key-shadow atlas (round-robin static
tiles) if >4 keys ever needed.

**GI**: dev perf pass on the GI panel knobs (target 3 → 1–2 ms); G8
spatial index / sparse voxels only if measured necessary; fine interior
triangles if kit-box leaks show.

**Volumetric**: froxel reprojection reserve (kept in design, unused);
particles for individual dust motes (fx, not froxels).

**Perf**: RC tuning pass (~8.9 ms of measured async chain → 1–2 ms
targets — the biggest lever since the per-queue timestamps landed);
reversed-Z (glClipControl already 0..1 by design, "one switch away"):
the distance z-fight class — FarTerrain vs sea/flats needed a
distance-growing sink (far_terrain.vert) that reversed-Z would retire,
along with every other far-field depth-precision workaround;
P5b CSM static/dynamic split (only if shadows still dominate);
P6 terrain upload stall (staging ring + upload queue built — re-measure,
byte budget if it still bites); P7 grass knobs+measure (structural work
waits for the visual redo); vegetation imposters (decision deferred —
the V8e geometry counters are the input); PC return bundle:
re-baseline, GL 4.6 parity smoke, sync validation on the PC driver,
CONCURRENT→EXCLUSIVE sharing refinement.

**Features**: placed water volumes (brique-32 spec in archive:
surface+submersion first, no foam v1, swimming = gameplay chantier);
cumulonimbus/rain polish as WeatherForm content; GL 4.1 degraded mode;
TAA, 3D LUT, caustics, Gerstner water — backlog.

**Ground-mist deferred (reviewed 2026-07-29, end of chantier)**: the
optimization bricks (NoiseVolume, temporal EMA, coverage-lerp) were
built INTO the chantier, not deferred. Still open: (1) bilateral ½-res
upsample — conditional on the dev SEEING silhouette halos in the tuning
session (recipe: depth-weighted 4-tap in tonemap.frag + a ½-res depth
fetch); (2) gameplay coupling of the mist (region signal for the sim —
danger/visibility/progression) = a sim chantier, Forms + References,
headless (§2.10); (3) volumetric sky clouds on the shared socle (§8
contract — see "Chantiers ready to start"); (4) TerrainLightMap.R as
far sun visibility in the mist march if lit far mist in mountain shadow
reads wrong; (5) GL 4.6 runtime parity smoke on PC (macOS runs GL 4.1
only — compile-verified here, runtime check rides the PC return
bundle).

**Chantiers ready to start**: the new clouds implementation against the
§8 contract (RENDERER-EXTRACT §7 is complete — follow-ups: tree types →
forest scatter; AnimPreviewPanel onto a configured WorldRenderer;
postFx-less blit fallback hardening on Vulkan). The ground-mist chantier
(§3.5, 2026-07-29) pre-built the sky-clouds socle: `volumetric_media.glsl`,
`NoiseVolume`, `temporal_resolve.glsl` and the ½-res+temporal pattern.

### 6.0c Chantier HORIZON (2026-10-15, in progress)

**Goal (dev)**: see to the MAP LIMIT in normal play — low-poly backdrop
to 24 km+, real detail pushed farther, budget set by the bench (M1 Air,
30 fps milestone, vertex-bound). Exploration finding: the far stack
already runs in normal play (FarTerrain 18 km span / 7 560 m reach,
±5.2 km tree impostors, ±9 km sea and far water) — only the farPlane
(2 496 m at r30) cuts it; the Overview toggle changes nothing else than
farPlane + a fog override.

**Physical window (assume, don't fight)**: with the BotW haze
(density × (1+lowBoost·e^(−0.02Δ)) × e^(−0.0035Δ), Δ = mid-ray altitude
above sea), a 24 km horizon reads from Δ ≥ ~640 m in Clear — mid-slope
and crests. Lowland keeps its 2-5 km misty closure by design. The
target is "the horizon is EARNED by climbing", not "24 km everywhere";
the H2 tail compression widens that window ~×3 past the knee without
touching the near field.

**Architecture (decided)**: two rings — the 18 km ring unchanged
(3-7 km quality, impostors) + an outer `farHorizon` ring 257² @
57 600 m (225 m cells, reach 24 192 m), no impostors, −16 m under the
inner ring, drawn first. Single widened span rejected (225 m cells at
3 km where the far mesh is the only geometry); 513² grid rejected
(524 k tris uncolled + bake ×4). farPlane becomes a derivative of
`WorldRenderer::horizonReach()`; the fog horizon closure is ≤ farPlane
by construction. Reversed-Z sink clamped to `min(d, 2000)·0.008`
(unclamped it sank coasts 192 m under the sea quad at 24 km). Far
water COLLECTION stays at 9 km (worker churn; beyond, lakes are
painted into the outer ring's vertex colors). Sea quad follows the
outer span (±28 800 m) through a shared constant.

**Lighting contract (cross-system, per house rule)**: CSM (splits
{0.5, 90, 320, 1600} m), TerrainLightMap (3 072 m), froxels/light
clusters (volumetricReach = clamp(fogStart·3, 800, 2400), shared z
slices), RC clipmaps (32/128 m): **UNCHANGED**. The 2.5-24 km zone is
lit analytically (ambient + N·L + cloud shadow + haze) — already the
FarTerrain model. No mountain shadow past ~3 km: assumed, the veil
dominates. The H2 fog knee (2 500 m) sits above volumetricReach's cap
(2 400 m) so froxels, clusters and the weather TOMLs see no change;
`fogStart` is untouched.

**Bench protocol**: Release, M1 Air; 5 spots — S1 crest+sea, S2
village, S3 dense forest (the §4.2 27 fps floor), S4 storm, S5 fast
flight 60 s. `MEADOWS_BOOT=sandbox MEADOWS_BOOT_SECONDS=75` for the
frame-2000 `gpu budget` line; F6 panel for per-pass GPU avg/max, Mtri
terrain/trees/grass, JobProbe (farTerrain/farHorizon/farWater), pool
memory, GpuOcclusion "clip" warnings; 360° + fast move for fps min.
Decisions taken on the numbers: outer grid 256 vs 192, far mesh in the
reflection pass (≤0.4 ms), real-detail steps (r36/veg14 then r42/veg16
— veg 24 rejected up front: ~7 Mtri of trees vs 1.8 today).

**Bricks**: H1 farPlane coherence + sink clamp → H2 fog tail
compression (knee 2 500, `fogHorizonTail` 0.30, Overview ×0.08 override
removed) → H3 HeightField L3 (256 m/65 km — L2 stops at ±16.4 km) →
H4 outer ring + sea span + painted far lakes → H5 clouds (cloud-map
edge fade to mean coverage; 2D dome seen from ABOVE the 950 m base —
today the sky is empty from exactly the viewpoints that see 24 km) →
H6 far mesh in reflection (bench-gated) → H7 r36/veg14 + tree/impostor
handoff fix (per-instance frozen fade vs live impostor fade-in) → H8
conditional r42/veg16 (≥3 ms margin on S3) → H9 closure.

**Journal** (one entry per brick, with "Measured"):
- **2026-10-15 — H0 baseline** (M1 travel Air, Release, DEV's live
  render-tuning, `MEADOWS_BOOT=sandbox` spawn, frame-2000 window):
  **frame 58.08/60.68 ms avg/max (~17 fps)** — mainPass 24.94, ssdm
  18.55, shadows 7.66, rc chain 7.5 (async), mist 1.55, skyclouds
  1.23, copyHizWater 1.24, volumetric 0.55. CPU bakes 34.4 s/window:
  terrainLightMap 7×637 ms, heightField.L2 2×1 543 ms, farTerrain
  2×543 ms, waterSimPreRoll 1 411 ms, waterSim 1 954×9 ms. Reading:
  far off the §4.2 19.2 ms era — the dev's settings (ssdm on, heavy
  shadows) own most of the frame; HORIZON's own additions (~1 ms far
  mesh) are small against it, and the real-detail steps (H7/H8) must
  be judged against THIS frame, not §4.2's. To consolidate with F6
  spot measures in the dev session (S1-S5).
- **2026-10-15 — H1: farPlane follows the horizon, sink clamped.**
  `WorldRenderer::horizonReach()` is the single source of truth: the
  camera farPlane takes `max(ring·1.3, reach·1.1)` (8 316 m with the
  18 km ring — the Overview special case is gone) and the fog horizon
  closure is capped at `farPlane·0.95` (it always finishes before the
  clip). The far mesh sink becomes `min(d, 2000)·0.008` (≤16 m): the
  unbounded slope was the GL-era anti-z-fight and sank 24 km coasts
  192 m under the sea quad; GL past 2 km = assumed regression (frozen
  backend). **Measured** (spawn boot A/B, dev settings): frame
  58.08 → 60.45 ms avg (+2.4 — mainPass +1.6: the 2.5-7.5 km far-mesh
  band actually renders now, mist +0.5), the horizon closes in fog
  instead of clipping. Visual z-fight check at the ring seam and the
  coast = dev tour. Fast suite 706/706.
- **2026-10-15 — H2: fog optical-tail compression, Overview override
  gone.** `applyFog` counts each meter past a 2 500 m knee as only
  `fogHorizonTail` (default 0.30) of optical depth — new appended UBO
  lane `fogTailInfo` (2288→2304, mirrored in common.glsl; the
  "unused" lanes scouted first were all LIES: fogLayerInfo.w carries
  treeFadeEnd, terrainInfo.w carries reflectionsActive). The knee
  sits above volumetricReach's cap (2 400), so froxels, light
  clusters and the weather TOMLs are untouched by construction; below
  2.4 km nothing changes. Tunable: LandscapeForms `fogHorizonTail` +
  RenderTuningIo lane + "Fog horizon tail" slider (Fog & clouds).
  The Overview ×0.08/fogStart-2500 submit override is REMOVED — the
  tail keeps altitude views readable under the TRUE weather.
  **Measured** (spawn boot): frame 58.18 ms ≈ baseline (free, one
  madd), zero validation errors on the grown UBO. Weather pass
  (Clear/mist/rain/storm) = dev tour. Fast suite 706/706.
- **2026-10-15 — H3: HeightField L3 (256 m / 65 km).** Fourth pyramid
  level for the horizon ring's bake (L2 stops at ±16.4 km; without L3
  ~60 % of a 57.6 km bake would pay the analytic stack). The
  coarsest-first fill order hands the analytic bill to L3 and lets L2
  upsample it on uncovered sandbox — a fidelity trade on ground only
  seen veiled (8-16 km), documented at the LevelSpec. **Measured**
  (spawn boot): heightField.L3 802 ms avg (the new analytic payer),
  **L2 1 543 → 853 ms**, L1/L0 unchanged, frame 58.7 ≈ baseline.
  Fast suite 706/706.
- **2026-10-15 — H4: the 57.6 km horizon ring, and the sea follows.**
  FarTerrain's constexpr span/grid became a per-instance `Config`
  (defaults = the historical inner ring, config survives destroy());
  `WorldRenderer::farHorizon` runs the same code at {span 57 600,
  grid 256² (225 m cells), no impostors, extraSink 16 m (permanent
  z-separation under the inner ring), minTexel 256 (the L3 level),
  probe "farHorizon"} — reach **24 192 m**, drawn before the inner
  ring, `horizonReach()` prefers it, so the farPlane rides to
  ~26.6 km. The sea quad's half-span rides the new fogTailInfo.z
  (composer-set, 28 800 m with the ring — the water.vert 9 000 was a
  phantom constant whose comment already lied). Water past the far
  sheets' 9 km collection is PAINTED into the ring's vertex colors
  (kFarWaterTint on the existing underLocalWater verdict, both
  rings). Toggle `farHorizon` (form + lane + checkbox).
  **Lesson**: the two rings share shaders — a second
  ShaderLibrary::load() DESTROYS the first ring's modules under its
  live pipeline (hot-reload semantics, "no graphics stages" at every
  draw): load once, get thereafter. **Measured** (spawn boot): zero
  errors, farHorizon bake 1 471 ms (≤2.5 s gauge), inner 552 ms,
  frame 58.2 ms — mainPass +0.5 ms for the extra 131 k tris (≤1 ms
  gauge). Mountain chains to ~24 km + no phantom land = dev tour
  (S1). Fast suite 706/706.
- **2026-10-15 — H5: clouds at 24 km.** (a) `cloudDensityAt` fades to
  the coverage mean at the baked field's border (the CLAMP sampler
  stretched its edge texel into frozen shadow streaks across the
  4-24 km landscape — same bank idiom as the dome's horizon LOD).
  (b) The 2D dome now draws the layer SEEN FROM ABOVE (downward rays
  intersect the same field as a mostly-lit top deck, full dome share)
  — before, both the dome and the volumetric march exited above the
  950 m base: the sky was EMPTY from exactly the ridges that see the
  far horizon. The volumetric march from above stays out of scope
  (deferred). The 15 km march cap is untouched (dome handoff is
  complementary by design). **Measured**: frame 58.7 ≈ baseline,
  zero errors; storm 360° from a crest + streak check = dev tour.
  Fast suite 706/706.
- **2026-10-15 — H6: far silhouettes in the water mirror.** The
  reflection pass draws the INNER far ring (the horizon ring adds
  nothing at half-res over waves) — a dusk lake no longer mirrors
  sky where the eye sees mountains. **Measured**: frame 58.97 ≈
  baseline at the spawn, where the reflection auto-skips (no water
  within 600 m) — the ≤0.4 ms gauge reads at a LAKE spot in the dev
  tour (F6 "reflection" row); revert = drop the one draw if it
  busts. Fast suite 706/706.
- **2026-10-19 — H7: real-detail step, bench-arbitrated.** (a) The
  tree/impostor HANDOFF is now live-safe: resident veg chunks freeze
  their fade-out per instance at scatter while the impostors' fade-in
  reads the live uniform — a radius change used to open a treeless
  900-1 200 m band until natural eviction; the ring now re-scatters
  itself when treeFadeEnd changes (VegetationStreaming, one
  invalidateAll). (b) far_tree.vert's 4200/5200 fade-out is
  comment-locked to the inner ring's Config.treeFar on both sides
  (phantom-constant guard). (c) Defaults: `vegViewRadius` 12→**14**;
  `terrainViewRadius` stays **30** — **measured** (spawn boot, dev
  settings, ×2 runs): r36 costs **+8.1 ms** (frame 58.2→66.2,
  mainPass +4.1) because the 1.9-2.3 km band switches from the far
  mesh's flat shading to the FULL terrain shader — the real price of
  "real detail farther", intrinsic, not waste. On a 58 ms frame the
  default does not swallow it; the slider (now live-safe) opts in.
  NOTE: the dev's live render-tuning.toml pins vegViewRadius = 12 —
  the new default only shows after moving the slider (or dropping the
  line). No GpuOcclusion "clip", zero errors. Fast suite 706/706.
  H8 (r42/veg16) is therefore NOT taken: the ≥3 ms margin gate was
  already unmet at r36.
- **2026-10-19 — H9: HORIZON closed.** Stale references refreshed
  (FarTerrain header, WorldRenderer draw-site, §3.5 far-terrain entry,
  §4.4 ring range 8-45). **Conditional levers: NONE consumed** — the
  horizon ring held its ≤1 ms gauge, so outer grid 192/128, ring hole,
  sector cull, kTreeSpacing 26 and stray hysteresis stay documented
  levers only (this list). **Deferred, reviewed**: volumetric cloud
  march seen from above (the 2D dome stands in, H5 — CONSUMED by H5b
  below, 2026-10-19: the dead band was 800 m thick); far-water
  collection past 9 km (painted vertex tint stands in, H4); crest
  shimmer at 20 km without a temporal resolver (veiled — revisit with
  TAA, §6.1 backlog); H6's ≤0.4 ms reflection gauge and H2's weather
  pass read at the dev tour; the real-detail axis stops at the
  bench-arbitrated H7 (the full-shader band is the intrinsic cost —
  any future step pays it knowingly). **Chantier total** (7 commits,
  `cb9562c5..`): in-game horizon 2.5 km → **24 km** (farPlane
  ~26.6 km), fog closure coherent by construction, Overview = a plain
  camera mode, clouds correct from above and past the map, sea to the
  horizon, distant lakes painted, mirror silhouettes, live-safe radius
  sliders — for **+0.5 ms** measured at the spawn. Dev tour: S1-S5 +
  the visibility window (the horizon is earned by climbing).
  Full Release suite green before push.
- **2026-10-19 — H5b (post-closure fix): crossing the cloud layer.**
  Dev report: climbing past ~700 m the clouds vanished at once. Two
  hard camera-height gates flipped at the layer BASE (780 m in the
  dev's live tuning; thickness there ≈ 814 m): the volumetric march
  exited (`uCameraPos.y >= base`, its slab test assumed the camera
  below) and the dome's H5 top deck draws downward rays only — the
  whole [base, top] band showed an empty sky. Fix: (a) skyclouds.frag
  slab intersection GENERALIZED to any camera height (entry/exit from
  |tBase|/|tTop|, t0 clamped to 0 inside — the in-cloud whiteout is
  now real, and the H9-deferred "march seen from above" comes free:
  sunlit volumetric tops on downward rays); the grazing handoff to
  the dome is overridden while inside the slab (the dome has no plane
  to intersect there), with a 40 m continuity band at each face.
  (b) clouds.glsl dome share unified: the same `rayDown` horizon-band
  handoff on BOTH sides of the layer (the H5 full-share top deck would
  now double-paint the march's tops); reflection pass untouched
  (cloudVolInfo.x = 0 keeps the full 2D layer). Residual, accepted:
  the dome's up/down band swap at exactly the base (grazing rays only,
  both read the bank mean), and ground mist composites OVER the tops
  seen from above (mist sits below the slab — revisit only if a dev
  shot shows it). **Measured**: spawn boot 170 s, frame 66.31 ≈ 66.36
  baseline (same dev settings, skyclouds 1.48 ms — the below-layer
  path is byte-identical math), zero shader errors. Fast suite
  706/706. Visual gauge = dev climb through the layer (780→1 600 m):
  approach, whiteout, break through to sunlit tops — no pop.

### 6.1 Post & grading — deferred ideas (survey of SH2 "New Dawn", 2026-08-12)

Reviewed a state-of-the-art Skyrim ENB stack; most of it is cinematic
garnish or already covered (SSAO, bloom, volumetrics, GI). Three ideas
retained as cheap, high-leverage deferrals — all tonemap-pass-local,
none blocks anything:

1. **3D LUT grading, blended per state** — upgrades the "(LUT 3D
   someday)" note in §3.6: one tetrahedral-interpolated LUT fetch in
   the tonemap replaces/augments the analytic vibrance/split-tone. The
   leverage is making LUTs DATA (§5): a base LUT plus per-weather /
   day-night / interior variants layered like any Form, blended by
   states the frame already knows (`interiorMode`, quantized sun
   elevation, `buriedBelowY`, `WeatherForm`). First candidate if the
   terrain-texturing DA verdict calls for a global color-coherence
   tool.
2. **Blue-noise dither before quantization** — a gaussian-distributed
   blue-noise nudge in the tonemap output. Trivial, and our stylized
   flat-albedo gradients (sky domes, fog banks) are the worst case for
   8-bit banding.
3. **Log-space grading hygiene** — when the tonemapper is next
   touched: run grain/grading math in log space before the output
   curve (stabler highlight compression, better-behaved artistic
   controls, LUTs included).

## 7. Chantier RENDERER-EXTRACT (prepared, not yet executed)

**Goal**: the orchestrator becomes an engine-side, multi-instance
`engine/render/` component usable by any 3D scene — the game world
(LandscapeScene), the anim-preview tool, a coming tree-builder scene —
ending the AnimPreviewPanel-style duplication. The Vulkan backend needs
nothing: the coupling to dissolve is orchestrator↔scene.

Bricks (each lands alone, LandscapeScene byte-identical at every step):

- **R1 — UI/renderer split. DONE (2026-07-26).** The four panels
  (render, terrain & streaming, tree builder, GPU perf) moved to
  `game/ui/RenderTuningPanels` — a stateless static class, friend of
  `LandscapeRenderer`, editing its live knobs in place. Pure move
  (labels and behavior byte-identical; `LandscapeRenderer.cpp` no
  longer includes ImGui, −518 lines). The live-tuning workflow (panels
  + "Save render tuning" → `consumeSaveTuningRequest` → the scene's
  plugin write) is unchanged.
- **R2 — Neutralize game/ types. DONE (2026-07-26).** The snapshot types
  (`RenderSnapshot`/`SceneLight`/`WaterVolumeInstance`) live in
  `engine/render/SceneView.hpp` (namespace `render`); `game/SceneSubmit`
  keeps the extract functions plus `using` aliases so scene/test callers
  are untouched. The dependency audit came back clean (engine-only
  includes), so `ResidencyCache`/`MeshCache`/`TextureCache` moved
  **wholesale** to `engine/render/` (namespace `render`, lib
  `meadows-render` — they need rhi, so NOT the base lib: the §2.10
  simlink proof stays intact, re-verified). `FrameComposer`/
  `AtmosphereParams` follow the orchestrator at R4 as planned.
- **R3 — RendererConfig (per-subsystem opt-in). DONE (2026-07-26).**
  `RendererConfig` construction flags: terrain (ring streaming + terrain
  light map folded in), water, sky (weather/cloud bake/rain), vegetation,
  grass, gi, froxels (implies postFx), occlusion (CPU horizon + Hi-Z),
  postFx. A system left off is never created, allocated or ticked;
  defaults = everything, so `LandscapeScene::create(device, jobs)` is
  unchanged and the full-config call sequence is identical by
  construction. The always-on core: meshes + skinned NPCs + CSM/key
  shadows + lights + tonemap (the postFx-less blit fallback already
  existed for caps-poor devices and now serves `postFx=false` too).
  Structural side-fix: the scene color/depth copies (Hi-Z + postFx
  inputs) are decoupled from the water bind group — the copy pass gates
  on `sceneColorCopy`, not `waterSceneBindGroup`; `depthSampler` moved
  out of the water gate. **Multi-instance audit verdict: per-instance
  ShaderLibrary** — each renderer owns its programs and hot-reload
  generations; sharing would couple instance lifetimes for a compile
  cost the persisted pipeline cache already amortizes. Revisit only if
  a tool scene's startup measures slow. Proof of the opt-in path = R5's
  first consumer (this brick is validated full-config-identical only).
- **R4 — Move. DONE (2026-07-26).** The orchestrator is
  `engine/render/WorldRenderer.{hpp,cpp}` (`render::WorldRenderer`), in
  lib `meadows-render`; `FrameComposer` and `AtmosphereParams` moved
  with it (namespace `render`; the headless FrameComposer test now
  targets `render::`). One extraction the move forced: the
  `applyTuning`/`captureTuning` family took `data::*Form` arguments —
  engine code never sees a Form (CLAUDE.md §4) — so the whole
  Forms↔flat-params seam became `game/scenes/RenderTuningIo` (static,
  stateless, friend of the renderer, same bodies verbatim); the scene
  calls `RenderTuningIo::applyTuning(renderer, …)` where it called
  `renderer.applyTuning(…)`. The renderer's game-side friends are
  forward-declared names only (`::game::RenderTuningPanels`,
  `::game::RenderTuningIo`) — no game include enters the engine.
  Note: `WorldRenderer.cpp` references `ui::UiSystem` (the in-pass game
  UI composite); as a static-lib member this resolves when the exe links
  `meadows-ui` — tools that skip both never pull the object.
- **R5 — First consumer. DONE (2026-07-26).** `TreeCreationScene`
  (game/scenes/) — the tree-TYPE authoring tool: flat terrain (zero
  amplitudes — the ground plane is ordinary terrain, so splat/shadows/
  grass just work), sky, grass, one showcased tree; config
  `{water,gi,froxels,occlusion}=false` — the first real partial mount.
  The tree renders through a small VegetationSystem **showcase mode**
  (explicit instances of variant 0's full-detail mesh replace the
  streamed scatter; update() skips streaming) — the tree pipeline
  (cards, leaf mask, sway, casters) reused as-is, no hand-rolled
  offscreen path. Tree types are ordinary records of the two
  *TreeTuningForm types (the algorithm IS the record type) in the
  `mods/tree-types.toml` layer — the forest singletons untouched;
  wiring types into the forest scatter is a follow-up chantier, as is
  replacing AnimPreviewPanel's hand-rolled pipeline with a second
  configured instance. Entered from the Edit-mode scene strip, which
  REPLACES the world (no warm overlay — the tool runs alone).

**Invariants**: §2.10 headless untouched (renderer stays out of
sim/tests); FrameUbo append-only; each brick A/B byte-identical on
LandscapeScene; no parallel mechanism — one orchestrator, configured.

## 8. Case study — swapping the clouds (extensibility contract)

The test the dev asked for: could a different cloud implementation
(e.g. volumetric skyscapes) replace the current one without surgery?

**Current coupling** (what a swap touches today): `SkySystem` hard-owns
the 512² bake (`bakeCloudMap`, `cloud_bake.frag`, FBM pattern), the
cumulonimbus billboards and the storm front; FrameUbo carries
`cloudInfo` (coverage/height/scale/shadow strength) and `cloudMapInfo`
(bake center/span); `clouds.glsl`'s `cloudShadowFactor(p)` is included
by terrain/grass/tree/froxel/RC/volumetric shaders; `WeatherForm` drives
coverage/storm.

**The contract to extract** — any clouds implementation must provide:
1. **Sky visual** — a draw hook in the sky portion of the opaque pass
   (dome-time billboards, raymarched slab, whatever).
2. **Sun-visibility field** — the query every lighting consumer already
   uses: *a texture + mapping uniforms behind `cloudShadowFactor(p)`*.
   The GLSL entry point stays; only its sampling source varies. This is
   the hard requirement: GI, froxels, volumetric and every surface
   shader read cloud shadows through this one function today — keep it
   the single seam.
3. **Coverage scalar(s)** — what weather/ambient/froxel density read
   (`cloudInfo.x` today), fed from `WeatherForm` like everything else.

**What violates the contract today**: the bake resolution/pattern is
hard-wired in SkySystem rather than behind an interface; FrameUbo field
names assume "a baked map" (acceptable — fields are opaque vec4s; a new
impl reuses the slots or appends); cumulonimbus/storm visuals live in
the same class as the shadow field. **Conformance path** (cheap, can
ride R3 or precede it): split `SkySystem` clouds into a `CloudField`
unit owning bake+uniforms behind the three-point contract above; the
sky dome, palette and sun stay in SkySystem. Then "new clouds" = a
second CloudField implementation behind a toggle — an exchange, not
surgery. Verdict: the architecture is one small seam away from
swappable; the consumers are already funneled through one GLSL function
and two vec4s.
