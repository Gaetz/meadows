# RENDERING — the 3D renderer: architecture, contracts, performance, lessons

> Read this before touching `engine/rhi/`, `engine/render/` or a shader. It
> holds the present state, the why of the decisions, the lessons that stop a
> mistake from being made twice, and the open work. It is not a journal.
>
> **Full journal: `docs/archive/RENDERING-JOURNAL.md`** (every brick, every
> measurement, the failed tries).
>
> **Section numbers are stable**: code comments cite them (§2.3, §5.1, §6.0…).
> Rewrite a section in place, never renumber.

**The look** is semi-realistic: scanned CC0 materials, realistic bodies, dynamic
light, global illumination, volumetric air. The content is generated: nothing
may rely on hand placement to look right.

**The two machines.** The MacBook Air M1 (macOS, MoltenVK) is the floor to hold;
the PC with an RTX 4070 (Windows and Linux) is the comfortable target. Measure a
gain on both before claiming it (§4).

## 0. Archive map
In `docs/archive/`:

| Archived file | Now covered by |
|---|---|
| `RENDERING-JOURNAL.md` — the former version of this file | all sections |
| `VULKAN.md` — Vulkan/MoltenVK bring-up (V0→V8) | §1, §4, §5.2 |
| `3D-RENDERER.md` — landscape renderer, bricks 1–34 | §2, §3.6 |
| `LIGHTING.md` — light architecture, clustered lights | §3.1–3.3, §5 |
| `RADIANCE-CASCADES.md` — GI (G0→G8) | §3.4 |
| `VOLUMETRIC.md` — fog as lighting (V1→V4, H1→H4) | §3.3, §3.5 |
| `GPU-PERF.md` — measuring tools, perf bricks (P, PG) | §1.1, §4 |
| `chantiers/CPU-PERF.md` — worker bakes and main thread | §4.1 |

Tags that code comments attribute to this file:

| Tag | Meaning | Where |
|---|---|---|
| PG1, PG2, PG3 | scoped barriers; pipelined GI; async compute | §1.1, §3.4 |
| V1, V2, V3, V4 | fog: sun scatter; the march owns the near fog; GI in the air; froxels | §3.5 |
| H1, H2, H3, H4 | interiors: daylight coupling; sun-linked lights; the buried rule; lit dust | §3.3 |
| G7a, G7b, G7c | GI: multi-bounce; lights through the field only; interval extension | §3.4 |
| B0 … B6 | clustered lights and the key-shadow atlas | §5 |
| I1 … I6 | GPU-driven indirect drawing | §6.0 |
| R1 … R5 | the renderer as a configurable component | §7 |
| E3 | the shared height pyramid | §4.1 |
| V8b, V8f | caster culling per cascade; the third tree level | §3.1, §4.4 |
| brick 27b | space-colonization trees | `3D-RENDERER.md` in the archive |

The archives' other "H1–H9" are bricks of the horizon work (§6.0c).

## 1. RHI and backends
**Vulkan is the renderer**, through MoltenVK on macOS. New features are written
for it alone. The backend is a runtime choice, the OS a compile-time one.
Nothing outside `engine/rhi/backends/` calls a graphics API.

### 1.1 Interface shape
Explicit, Vulkan-shaped: command buffer, pipeline objects, bind groups (a list
of writes, push-descriptor style), dynamic rendering, samplers with comparison,
texture arrays and volumes, `copyTexture` / `copyBuffer`, compute, storage
images, indirect draws. Systems test `DeviceCaps` flags, never an API version.
- **`kFormatTraits`** (`Rhi.hpp`) is the one table of format properties. Both
  half-float formats take f32 components at creation and convert on upload;
  `TextureDesc::pixelsAreHalf` says they are already halves.
- **`updateTexture`** rewrites the base level of a single-mip texture in place.
  It returns false when the backend cannot do it now; the caller then creates a
  new one.
- **Barriers are scoped (PG1).** `memoryBarrier(dst)` takes the stages that will
  read; the destination scope is what allows the GPU to overlap independent
  passes. Without argument it serializes everything. `readBarrier(src)` is
  execution only: earlier reads end before later compute writes.
- **Async compute (PG3).** `asyncComputeCmd()` / `endAsyncCompute()`: a second
  command buffer on a compute family, submitted after the frame's graphics and
  awaited by the next frame at its reading stages only. While the window is
  open, `updateBuffer` copies go into that command buffer, in order with the
  work that reads them.
- **Indirect.** `BufferUsage::Indirect` is writable as an SSBO;
  `drawIndexedIndirect` reads `DrawIndexedIndirectCommand`. A culled entry has
  `instanceCount` 0, so no count buffer is needed.

### 1.2 Vulkan backend: settled decisions
- **GLSL compiled at runtime.** shaderc turns GLSL 460 into SPIR-V, so shaders
  hot-reload. Every binding and location is explicit. Two caches sit beside the
  executable: `vulkan-spirv-cache/` (one file per stage, keyed by the hash of
  the expanded source and the compiler's SPIR-V version) and
  `vulkan-pipeline-cache.bin`. Delete them to rebuild.
- **Bindings are remapped per descriptor class** while compiling: GLSL keeps
  separate numbers for UBO, sampler, SSBO and image, Vulkan has one space per
  set. The same pass is the reflection that builds pipeline layouts. It parses
  literal numbers only: a binding given by a macro is not seen.
- **Dynamic rendering and push descriptors**: no render-pass, framebuffer or
  descriptor-pool object. A bind group is pushed against the bound pipeline's
  layout. **A slot overwritten by a later `setBindGroup` loses all its
  bindings**: a pass binds its extra maps at slots of its own and never relies
  on a group bound earlier.
- **Coordinates**: negative-height viewport for the Y flip; clip depth 0..1
  (`GLM_FORCE_DEPTH_ZERO_TO_ONE`), reversed on the camera path (§6.0a).
- **Swapchain `B8G8R8A8_UNORM`**, not sRGB: the tonemap writes gamma. Memory is
  VMA; destroyed objects wait `kFramesInFlight` (2) frames.
- **Dynamic buffers.** While a frame records, outside a pass, `updateBuffer`
  goes through a persistent staging ring and `recordHostUpdate`: a copy in the
  command buffer, with barriers scoped to the buffer's usage
  (`bufferReadScope`). Inside a render pass a copy is illegal, so the write is
  in place and races the frame in flight. **Rule: whatever moves is updated
  before the passes.** `WorldRenderer::uploadInstances` does it for meshes and
  characters. A batch that must be written inside a pass takes one buffer slice
  per frame (`kSlices` in `FxRenderer`).
- **Upload queue.** Device-local uploads record into a transfer command buffer
  submitted before the graphics, on its own timeline semaphore. It waits for the
  last frame's graphics, so overwriting a live pool slot is legal, and the
  graphics waits for it at the reading stages. The GI chain does not wait for
  it: extend the wait if that chain ever reads a streamed resource.
- **Three queue families.** Buffers and images are CONCURRENT across them. Every
  barrier's stages are cut to what the recording family can execute
  (`clampStagesToQueue`); the timeline carries the rest. A copy submitted
  between frames is parked one frame later (`asyncParkFrame`), because only the
  next frame's fence covers it.
- **`StoreOp::DontCare`** keeps an attachment nobody samples on a tiled GPU's
  tile.
- **Validation** is compiled into debug builds only and logs `[vk-validation]`,
  with a count at exit. `MEADOWS_VK_SYNC_VALIDATION=1` adds synchronization
  validation. **Every change to a barrier, a queue or an upload runs clean under
  it**: the standard layer sees none of those races.
- **`tools/vksmoke`** drives the backend without the engine: resources round
  trip, the whole shader corpus compiled, the GPU cull checked against a CPU
  reference. Run it after any shader edit: the build does not compile them.

### 1.3 GL backends
Frozen code, not a target. `engine/rhi/backends/gl/` holds a GL 4.6 device and a
GL 4.1 one, still compiled and still the fallback of `Engine::init` when Vulkan
cannot start. The 4.6 device advertises what it could do when it was frozen
(compute, volumes, indirect draws); everything since stays off
(`textureCompressionBC`, `asyncCompute`), so the ground falls back to procedural
tiles. The 4.1 device never ran the 3D renderer, and macOS has nothing newer
than 4.1. No parity work: keep it compiling or remove it.

## 2. Frame anatomy, systems and data flow

### 2.1 Who does what
**`render::WorldRenderer`** (`engine/render/WorldRenderer.{hpp,cpp}`) owns the
pass order, the frame uniforms, the offscreen targets, the light buffer and
every system. `render()` reads as the frame's table of contents: one `record*`
method per pass. The pure per-frame decisions are in `landscape/FrameDecisions`,
the uniform composition in `FrameComposer`; both are free of GPU handles, so
tests can run them.

It consumes only two things:
- **`RenderSnapshot`** (`SceneView.hpp`), filled by `game/SceneSubmit`: meshes,
  characters with their pose, lights, water volumes, particles. The renderer
  never sees the ECS world.
- **`RenderView`**: camera, atmosphere, interior flag, `TerrainParams`,
  residency caches.

The systems, in `engine/render/landscape/`:

| System | Holds |
|---|---|
| `TerrainSystem` | streamed 64 m chunks, 5 levels, pooled vertices, the cooked material arrays (§4.4) |
| `FarTerrain` ×2, `TreeImpostorAtlas` | the 18 km and 57.6 km rings, their relief light, the distant trees |
| `VegetationSystem` | trees, rocks, bushes, debris, plants, pebbles, outcrops (32 variants), masoned cliffs, their stones near the eye and their far tiles |
| `GrassSystem` | tufts of blades as geometry, 190 m; short turf, 34 m |
| `WaterSystem`, `WaterRenderer` | sea, lakes, rivers, live simulation |
| `SkySystem`, `Atmosphere`, `NoiseVolume`, `SkyAmbient` | palette, weather map, cloud map; the air's scattering; the 128³ noise; the directional ambient |
| `ShadowMapper`, `RadianceCascades`, `LightClusters` | sun cascades; global illumination; light lists per cell |
| `PostFx`, `SsdmChain` | bloom, god rays, fog, mist, clouds, contact, SSAO, screen GI, exposure; screen relief |
| `TemporalAa`, `LocalExposure` | the picture gathered over the frames at the window's size; the brightness grid (§3.7) |
| `TerrainLightMap`, `TerrainShadeMap`, `TerrainPathMap`, `MistMap`, `HeightField` | worker-baked maps around the camera |
| `BuildingMaterials` | material arrays of buildings and of dungeon rock |
| `FireScorchMap`, `FxRenderer` | burnt ground; particles, flames, haze, trails |
| `ChunkOcclusion`, `GpuOcclusion`, `FrameCapture` | CPU horizon; Hi-Z and indirect commands; the `capture` command |

`ShaderLibrary` (includes, hot reload) and `WatchedPipeline` (a pipeline that
rebuilds itself when a shader its recipe used changes) serve them all. The order
of creation is the `kSystems` table of `WorldRenderer.cpp`.

What is drawn is described elsewhere: ground, water, vegetation and rock in
`docs/PAYSAGE.md`, then `docs/BATI.md`, `docs/DUNGEON-GEN.md`,
`docs/PERSONNAGES.md` and `docs/FIRE-RENDER.md`.

**Tuning.** Knobs are public structs: `WorldRenderer::tuning` and one per
system. The tables of `game/scenes/RenderTuningIo` pair each knob with its Form
field, and one row loads, saves and draws it (`game/ui/RenderTuningPanels`).
"Save render tuning" writes `mods/render-tuning.toml`, an ordinary plugin,
**beside the running executable**: debug and release each have their own.

### 2.2 Pass order
1. Pipeline refresh, chunk requests, streaming and bakes (`pumpStreaming`).
2. Shadow cascades fitted, uniforms composed, light list filled.
3. `clusterCull` (compute), `cloudBake`.
4. Instance uniforms uploaded, before any pass.
5. `keyShadow` tiles, `rainOcc` when it rains, `shadows` (cascades).
6. GI consumer fence, when the GI is pipelined without async compute.
7. The impostor atlas, on the frames that rebake it.
8. `reflection`: half-res mirror, only when the sea can show.
9. `mainPass`: vegetation, grass, ground, meshes, characters, far rings (inner
   first), sky, water volumes, particles, rain. Outdoors the sky covers the
   background, so the colour is not cleared.
10. `copyHizWater`: colour and depth copies, Hi-Z pyramid and cull (it writes
    the commands of the next frame), then the water surfaces.
11. Post: `skyclouds`, `bloom`, `godrays`, `volumetric`, `ssdm`, `contact`,
    `ssao`, `screenGi`, `mist`, `autoExpo`.
12. GI chain recorded: `rcInject`, `rcBuild`, `rcExtend`, `rcMerge`.
13. `velocity` (before the post passes): what moves by itself writes its motion.
14. `temporalAa`: the finished picture composed at the scene's size, then
    gathered at the window's; `localExpo`: the brightness grid.
15. `composite`: the screen's curve, game UI in the same pass; ImGui after.

These names are the rows of `gpuperf` and of the F6 panel.

**The ground draws after the vegetation and the grass**: its shader is the
costliest and it neither discards nor writes depth, so what stands in front
rejects it first. The far rings draw last for the same reason.

**The picture is composed in this order** (`scene_compose.glsl`, then
`display.glsl` from the curve on): SSAO and contact shadow on the surface,
sky clouds, mist, fog, bloom, god rays, exposure, underwater tint, filmic curve,
grade, gamma. Far media first: the fog veils the mist, never the reverse.

**GI texture layouts** (`rc_common.glsl`): cascade 0 is **direction-major**
(slabs along z, neighbouring probes of one direction contiguous, so the surface
shaders get hardware trilinear per direction); cascades 1 and up are
**direction-tiled** in xy, and the merge interpolates their probes by hand.

### 2.3 Frame uniforms
`FrameUniforms` (C++) and the GLSL `FrameUbo` block come from one table,
`landscape/FrameLanes.hpp`: type, names and meaning of each lane, plus a second
list for the constants shared with GLSL (cluster grid, light caps, mist band,
impostor reach…). `shaders/frame_ubo.glsl` is the generated file;
`tests/FrameLanesTest` pins it byte for byte, checks the offsets against std140
and prints the new text when they differ.
- To change a lane: edit the table, rebuild, run the test, paste its text,
  update the offsets in `FrameUniforms.hpp`. Every lane is a vec4 or a mat4.
- `LightsUbo` (binding 5) is mirrored by hand in `FrameDecisions.hpp`,
  `locallights.glsl`, `froxel_inject.comp` and `cluster_cull.comp`: append only,
  all four together.
- Two variants leave the composer. **Base** goes to the reflection pass;
  **resolved** to the main view. What needs a history or a buffer the mirror
  does not have (GI, clusters, screen GI, mist, volumetric clouds) is in
  *resolved* only; what the mirror must match (seasons, wind, bark, cloud field)
  is in *base*.

## 3. Lighting and atmosphere
One forward model everywhere. Outdoors the sun is the big shadowed light and
local lights decorate; indoors the local lights are the lighting. Interior and
exterior differ by parameters, not by algorithm.

**A lighting plan states its contract with each of these**: sun cascades, key
shadows, clustered lights, GI field, froxel fog, screen passes, reflection. They
overlap, so moving one moves the others (double light, holes).

**What each surface receives today** (read from the shaders):

| Surface | Sun cascades | Cloud shadow | Relief shadow and sky opening | GI field | Screen GI | Local lights |
|---|---|---|---|---|---|---|
| Ground (`terrain.frag`) | yes | yes | yes | yes | yes | yes |
| Buildings, dungeon rock (`building.frag`) | yes | yes | yes | yes | yes | yes |
| Trees, rocks, plants, cliffs (`prop_surface.glsl`) | yes | yes | yes | **no** | yes | yes |
| Grass (`grass.frag`) | yes | yes | yes | yes | no (chosen) | yes |
| Placed meshes, weapons (`mesh_surface.glsl`) | yes | yes | yes | yes | yes | yes |
| Characters (`skinned.frag`) | yes | yes | yes | yes | yes | yes |
| Far rings, impostors | no | yes | yes | no | no | no |

Buildings, placed meshes and characters take the sun through one function,
`sunReach()` (`sun_receive.glsl`): cascades × clouds × relief. A texel of the
first cascade is about 10 cm: a tree or a wall shades a body, a finger does not
shade a palm. Light *through* thin skin is tested 25 cm toward the sun, past the
thickness it crosses, or an ear would always shade itself.

### 3.1 Sun, shadows, shadow policy
- **Cascades** (`ShadowMapper`): 3, Depth32F, splits at 90, 320 and 1 600 m,
  2048² by default. The two far ones render into a quarter of their layer
  (`kFarCascadeScale`), which pays for their reach. Sphere fit and texel snap,
  3×3 PCF.
- **The sun is quantized** for the cascades: a step of about 0.4°, every 8 s or
  so. A light that turns every frame re-bases the texel snap and the edges
  crawl. The visible sun stays smooth.
- **Round robin**: cascade 0 every frame, the others in turn. A skipped cascade
  keeps its previous matrix, because a map must be read with the matrix it was
  drawn with.
- **Casters are culled per cascade** (V8b) in light space, with the very matrix
  the receivers use: ground and vegetation chunks (cells of 16 m near the
  camera), mesh boxes, characters as a 3 m sphere. A near plane 350 m behind the
  slice (`kCasterReach`) keeps an off-screen tower in the map
  (`tests/ShadowCullTest`). Far cascades cast solid proxies instead of leaf
  cards. A mesh not yet resident always passes.
- **Window projectors**: a window's light is its rectangle, extruded along the
  live sun. The opening is data (`LightForm.windowHalfWidth/Height`), not a
  shadow map; the light's direction holds the window's inward normal and
  `directionAngle.w = -3` marks it. It gives floor pools that stretch at sunset
  and slabs of lit dust, at almost no cost. It clips to the frame, not to the
  furniture: that is the key shadow's job.
- **Shadow policy is data** (`LightForm.shadowMode`): `""` or `"none"`, `"key"`,
  or `"rcOnly"`: the light leaves the direct path and the froxels and lives in
  the GI field, which gives soft penumbrae for free. A distant torch never
  casts: at night it reads by its halo and the bloom.
- **Past the cascades**: `TerrainLightMap` (1024², 3 072 m, worker-baked at each
  sun step) holds the relief's long shadow, the sky opening and two bounce terms
  (§3.4). Beyond it, the far rings carry their own horizons (§3.4).
- **Contact shadows** (half-res, 12 steps toward the sun) add what the cascades
  cannot resolve. The tonemap multiplies the whole pixel by them, so they must
  be neutral wherever the direct term is already zero: in cascade shadow, past
  the terminator, at a grazing sun. Grass neither casts nor receives them. Depth
  taps are nearest: a linear one at a thin edge invents an occluder.
- **SSAO** (half-res, 0.7 m, faded out by 140 m) is **off by default**: the
  screen-space bounce darkens the same creases, and the ambient alone, where
  this one darkens the sun too. On, it is for crevices only; larger
  occlusion belongs to the GI and the screen GI.
- **Deferred rendering is rejected**: a style per surface type would need a fat
  G-buffer, cutout and transparency become special cases, the M1 would pay its
  bandwidth, and clustered forward gives the same scaling.

### 3.2 Clustered forward
Up to 64 lights a frame, sorted into a 16×9×64 grid that shares the depth slices
of the froxel fog. Every surface shader and the fog read only the list of their
cell. Details: §5.

Light model (`locallights.glsl`): windowed inverse-square falloff; spots with a
relative edge; indoors a wrapped diffuse and a small bounce without normal, for
point lights only, so that a room takes its light's hue.

### 3.3 Interiors
- **Ambient** (H1) = the worldspace's authored ambient × daylight from the sun's
  elevation × `WeatherForm.ambientIntensity`, by `interiorDaylightWeight`. No
  sun, no cascade, no sky ambient, no analytic fog indoors.
- **`sunLinked` lights** (H2) take the live sun's colour and gate, in the direct
  path and in the GI: a window's ray and its pool pale in a storm and die at
  night.
- **Buried rule** (H3): below `WorldspaceForm.buriedBelowY`, over a 4 m band, a
  place stops following the outside, even inside a house with windows.
- **Dust** (H4) is the froxel fog with a uniform density and drifting wisps.
  Meshes shaped like light shafts were tried and lost.
- The tonemap keeps the hue indoors, or torchlight turns yellow-green.

**Interior reach.** Local lights and lit dust share one far distance,
`volumetricReach` (§5, B5). Indoors it is 48 m, or
`WorldspaceForm.interiorReach` when set (24 to 240 m). A dungeon's records write
the diagonal of its longest void + 16 m, at most 160 m, so a torch at the far
end of a gorge is shaded from the near end. The cost is coarser dust near the
camera: the same 64 slices over a longer range.

**Dungeons** are buried whole and their torches cast no shadow. The rock goes
through `building.frag` on its own material arrays (`dungeonMaterials`,
`game/data/base/dungeons/materials.toml`); `uMeshInfo.y` projects the materials
from world space, since it is cut into one mesh per cell, and `uMeshInfo.z` is
the metres one tile covers. The shader's moss reads layer 15 of whichever
library is bound: both keep moss there.

### 3.4 Global illumination
Three layers for the indirect light, from far to near: the **directional sky
ambient** with the baked returns, the **radiance cascades** around the camera,
the **screen-space** pass on what is visible. Direct light never goes through
them.

#### Radiance cascades (`RadianceCascades`, Sannikov's method)
Rebuilt every frame: no cache to invalidate.
- **Voxel clipmap**: 2 levels of 64³, at 0.5 m and 2 m a voxel (32 m and 128 m),
  following the camera. Injected each frame: the ground (a worker-baked tile of
  height, normal and colour; solid below), props and characters as boxes (256 at
  most), tree crowns as half-transparent boxes, the 24 nearest local lights. A
  crown's opacity is per voxel and multiplies along the ray: at 0.12 a dense
  crown lets a fifth of the sky through, much higher gives a black lid.
- **Cascades**: 5 levels, 8·4ⁱ directions. Interval extension (G7c) makes long
  intervals cheaper by an approximation; it is **off by default**.
- **Apply**: `giAmbient()` on surfaces (8 directions, cosine-weighted), blended
  back to the sky ambient over the last 8 m of the grid, with a floor at 0.7 of
  that ambient; `giAir()` for the fog, without normal or floor.
- **Multi-bounce** (G7a) by reading the last frame's cascade 0. **`rcOnly`** can
  also be forced on every light (G7b, `rcOnlyLights`).
- **Pipelined, one frame late (PG2)**: the chain records at the end of the frame
  and the surfaces read the last one. With `asyncCompute` (PG3) it runs on the
  second queue. **`uGiGridInfo` must carry the origin of the content being
  read**, not the one just snapped: otherwise the whole field shifts by a voxel
  on each step of the camera and the GI blinks while walking.
- **Each cascade snaps its origin to its own spacing.** A shared fine origin
  moves the coarse probes by a fraction of their spacing and a colour ripple
  runs over dark walls; a shared coarse origin makes the fine window jump by
  metres. The merge fades to the sky where the parent lattice falls short.
- **Against bands on slopes**: the injection lights a ground voxel at the true
  surface point, not at its centre; the normal is baked, not derived from the
  height; a probe below ground starts its rays one fine voxel above the surface.
- The far field of the top cascade is the sky of the ambient below, so an open
  probe lights a surface as the ambient does outside the grid.

#### Directional sky ambient (`SkyAmbient`)
The ambient depends on the normal: the painted sky, low clouds included, on
first-order spherical harmonics, plus what the ground returns to a surface
facing down. Computed once a frame on the CPU; shaders call
`surfaceSkyAmbient()`.
- **The level stays authored.** With "sky level" at 0 an upward surface gets the
  luminance of the authored ambient; the slider raises it toward the sky's own,
  never below. Weather and hour keep their lever.
- The sky gradient exists twice, in C++ and in `sky.glsl`: change both.

#### Baked sun bounce (`TerrainLightMap`)
One texture, four channels: R the sun's visibility past the cascades, G the sky
opening, B how sunlit the ground around is (about 75 m), A the light sent back
by the relief above the horizon (about 290 m). `terrainLight()` returns the four
in one fetch. A shaded slope facing a lit one gains 15 to 20 %. The only
occluder is the terrain: roofs and crowns are not in this map.

#### Far relief light (`FarTerrain::bakeHorizons`)
Each far ring bakes, with its mesh, the horizon in 8 azimuths per vertex.
`far_horizon.glsl` compares it to the sun's elevation, so the long shadows
follow the hours without a rebake. The near ground reads the inner ring's past
the light map's 1 536 m.

#### Screen-space occlusion and bounce (`screengi.frag`)
What stands on screen (walls, eaves, crowns) hides the ambient and sends back
one bounce of its lit colour. Half-res, 3 m radius, faded out at 120 m; one
direction × 8 steps a frame, the temporal anti-aliasing averaging them (two
directions without it).
- **A visibility bitmask, not a horizon**: the half-circle of each direction is
  32 sectors of equal cosine weight, a sample fills those between its face and
  its back, `screenGiThickness` (0.4 m) behind. A post hides what is behind it,
  not all the sky above. **Mind the side**: a sample whose back dives under the
  surface leaves by the side its depth leads to; taken by the other one, it
  covers the whole sky and flat walls go black.
- **Applied in the surface shaders, one frame late.** Forward rendering has no
  albedo buffer: composed over the finished image it could only darken
  everything, sun included. `screenGiAmbient()` finds the surface point through
  last frame's view.
- Grass does not receive it, so the meadow stays one mass, but it hides and
  lights what stands in it (most wall feet of a village).
- Limits: no test for what was just uncovered, no depth-aware upsample.

#### Reflections on ordinary matter (`sky_reflection.glsl`)
Ground, stone, wood, leaves, walls and placed meshes mirror 4 % of what falls
square on them and most of what grazes them (`skyReflection`). No cube map and
no pass: the rough read the directional ambient along the mirrored ray, the wet
read the dome itself, and the share of the sky a surface does not receive
(GI, screen occlusion) is taken off its reflection too. One capped GGX
highlight for the sun, under the surface's own shadow.
- **Dry turf mirrors nothing**: it is a depth of blades, not a skin. At full
  strength a meadow against the sun is a white sheet, and it is most of the
  ground there is: not asking is also the saving.
- **Leaves and blades let the sun through** when they stand between it and the
  eye (`leafTranslucency`).
- Contract: adds to the direct sun and the ambient, never to local lights nor
  to the GI field; metal, skin, hair and eyes keep their own answers. Far rings
  and impostors have none.

### 3.5 Volumetrics: fog as light
The colour of the fog is its ambient in-scatter **plus** the sun's, times the
visibility at each step. Lit and shaded air then differ, and the fog gives shape
to the light instead of a grey veil.
- **Analytic fog** (`applyFog`, `sky.glsl`): height fog tinted by `skyGradient`,
  with a sun lobe (V1, `WeatherForm.fogSunScatter`).
  - *Ceiling*: density falls with altitude (`fogCeiling`), so the sky stays
    readable while the horizon keeps its haze.
  - *Tail*: past 2 500 m each metre counts for `fogHorizonTail` (0.30) of
    optical depth. The knee sits above the froxels' largest reach, so nothing
    nearer changes.
  - *Closure*: geometry is fully dissolved into the sky before the end of what
    is drawn, whatever the weather. New chunks are born inside the veil.
  - It starts where the volume ends (V2): `uFogSunInfo.z`.
- **Froxels** (V4): 128×72×64, exponential slices in camera distance. The reach
  is `volumetricReach()`: `clamp(fogStart × 3, 800, 2400)` m outdoors. Each cell
  takes density, sun × phase × cascade and cloud visibility, the GI's air term
  (V3), the lights of its cluster, window projectors and key shadows. One fetch
  per pixel applies it. The 20-step half-res march (`volumetric.frag`) is the
  A/B and the path without compute.
  - *Temporal*: jitter white in time, history reprojected, a blur for display
    only. Only signals with hard edges in depth are sampled at the jittered
    point.
- **Curtains under clouds**: froxels up to their reach, then `applyFog` with its
  cloud tap. The sun term falls more slowly with altitude than the density and
  fades toward the cloud base; otherwise kilometres of air pile into a glowing
  cushion under the deck. Water has no cloud map bound and uses the neutral
  overload.
- **God rays** (screen-space) ignore the clouds on purpose: a coupling drowned
  the shafts carved by trees.

#### Ground mist (`mist.frag`)
A medium of its own, for valley mist with crisp fronts that the froxel grid is
too coarse to hold. Half-res, 16 steps, temporal.
- **Density** = valley envelope × coverage × vertical profile × 3D erosion.
  `MistMap` (256², 2 048 m) holds the smoothed height the mist pools under and
  how deep the hollow is. It ignores the sun and snaps to its texels, so two
  bakes agree where they overlap and no crossfade is needed.
- **Contract**: it receives cloud shadow, one cascade tap a step and `giAir`;
  its sun transmittance is analytic. It casts nothing, is not in the GI, the
  froxels, the reflection or interiors. Density and coverage belong to the
  weather, the shape to the tuning form.
- The powder term is directional. Applied flat it kills the bright rim toward
  the sun.
- A texel on something within 3 m (`kNearReach`: a weapon in hand) is marked, by a
  transmittance a hair above 1; what it uncovers starts afresh. Else the sword leaves
  its shape in a foggy sky. The sky clouds do the same (`kHidden`).
- History is a blit of the target. `copyTexture` cost 1 ms on MoltenVK for the
  same result. Near geometry (under about 25 m) takes almost no history, or a
  moving weapon drags ghosts.

#### Special surfaces: metal, blade trail, what is held, characters
- **Metal** (`metal_light.glsl`, `MeshInstance::metal`): the mesh's uv is
  metalness and roughness, its colour the reflectance. No pass, no cube map. The
  sky is `skyGradient` along the reflected ray, greyed by the cloud cover; below
  the horizon, and everywhere indoors, the GI already there is read along that
  ray. The sun is one capped GGX highlight under the relief shadow; local lights
  are their diffuse term turned to the reflected ray.
- **Blade trail** (`fxtrail.*`, `RenderSnapshot::fxTrails`): a ribbon of quads
  drawn last, without depth write. Its path is recorded once from the clip at
  240 keys a second (`PlayerBody::traceBlade`), so a strike of three frames
  still leaves a whole arc. Lit by the sky ambient and a share of the sun, not
  by local lights.
- **Held before the eye**: 4 km from the origin a world position is good to half
  a millimetre, one to two pixels at arm's length. What the player holds is
  placed from the eye (`fromEye`, `eyeTransform`, `eye_clip.glsl`); `transform`
  still serves lighting and shadows. His body and weapon are posed after he and
  the camera have moved, and `Camera3D::view` turns before it moves.
- **Characters**: skin, hair and eyes answer the sun in `character_light.glsl`,
  in the same pass, chosen per part of the mesh (`docs/PERSONNAGES.md`).

### 3.6 Sky, weather, clouds, far terrain, water, post

#### Sky and weather
**By day the sky is what the air scatters** (`Atmosphere`, after Hillaire 2020:
Rayleigh, haze, ozone, many bounces), **by a low sun and by night the painted
palette** (`SkySystem::evaluate`): the truth is paler than the gold of an
evening and duller than its indigo. The two are crossfaded by the sun's height.
- **A table, not a texture**: 12 heights × a polynomial of the angle to the
  sun's azimuth (`uSkyTable`), computed on the CPU when the sun has moved
  (0.1 ms). The painted gradient fits it exactly, so there is one sky for the
  dome, the fog, the froxels, the ambient, the metal and the reflections, in C++
  (`SkyState::radiance`) and in GLSL (`skyGradient`): change both.
- **Its level is held under the truth** (0.6): the screen has a tenth of the
  range between a sky and the shade under a tree.
- **The clear air is a medium** (`airDensity`, 3 times the real one, for the
  world is small): in `applyFog`, before the fog, it takes the blue out of what
  is far and gives its own back. It is what makes far relief blue.

The dome and the fog call the same `skyGradient`, which is why distance
dissolves into the sky. `WeatherForm`
records crossfade over about 30 s. **Wind and cloud phase are accumulated**, as
a vector for the drift, never `time × speed`: a change of wind would make the
pattern jump.

Rain: 3 000 procedural streaks around the camera, a darkening of wet surfaces,
and a top-down depth over 40 m, so that it does not rain under a roof or a tree.
`WeatherForm.stormFront` is still loaded, but no shader reads it: the towers it
drew cost too much.

#### Clouds
Two implementations behind one switch (`skyCloudWeather`): the **weather-map
clouds** (default) and the FBM clouds. Same march (`skyclouds.frag`: half-res,
temporal), same shadow function.
- **Weather map** (`cloud_weather.frag`, 1024², tiles over 32.8 km, baked once):
  R the cells, G banks and clear lanes, B the cloud type, A the fibres of the
  high layer. `cloudWeatherCover` is its one reader.
- **Form** (`cloud_volume.glsl`): the envelope is the *threshold* of a
  Perlin-Worley noise, and the erosion is taken off the margin. With the
  envelope at 1 in the cores, noise only frays the rim of a smooth grey mass.
- **Cloud map** (512², baked every frame along the sun): R the optical depth
  through the layer, which is the ground's shadow; G the height of the lit
  surface. The march reads its self-shadowing there instead of marching toward
  the sun; the first 90 m are two density taps.
- **Contour lines on the flanks** come from an optically thick step: the march
  and the bake bisect back to the surface, and the samples are dithered.
- **Amortized**: one pixel in N is marched per frame (`skyCloudAmortize`, 4),
  the others keep their history. The turn comes from the frame counter: a clock
  skips turns below 60 fps.
- **Half-res edges**: a texel is marched with the farthest depth it covers; the
  display blur mixes only texels of like depth; the tonemap (`cloudUpsample`)
  gives no cloud to a pixel no texel matches, unless it stands behind the
  cloud's entry. Depth matches are **relative**: under reversed-Z a far summit
  is within 1e-4 of the sky. A texel behind geometry writes a transmittance just
  above 1 (`kHidden`), so the resolve does not blend that nothing into a sky
  just uncovered.
- **Horizon**: the 2D dome takes the last degrees, on the same field. The march
  works below, inside and above the layer.
- **Layers**: the base height is the weather's plus a daily climb; a high cirrus
  layer is painted on the dome; `WeatherForm.cloudStratus` closes the low layer
  into a sea of clouds. Its slopes are too flat to shade themselves, so the
  march darkens those turned away from the sun. A point above the layer stands
  in the sun.
- **Anti-flicker**: every noise octave fades to its mean once a step exceeds
  half its wavelength.

#### Far terrain
Two rings of one class (`FarTerrain`), worker-baked around the camera, drawn
after the near ground: 18 km (about 70 m cells, tree impostors) and 57.6 km
(cells of 225 m, 16 m lower so the two never fight). Together they show 24 km.
- **Each vertex takes the lowest true height of its quad**, so a coarse triangle
  never rises through the near ground. What that gives up is restored past the
  streaming ring, where the crests must keep their silhouette.
- **They are cut under the resident chunks** (`TerrainSystem::collectResidency`,
  one bit each): otherwise the coarse mesh bridges gorges.
- Colours come from the real material weights and the shared `forestMask`. Lakes
  past 9 km are painted into the vertices.
- **Tree impostors stand where the real trees stand**: `replayTreeScatter` runs
  the scatter's own rule. Past 1.2 km they thin to a stable quarter by 2.6 km;
  they fade out over the last km before `Config::treeFar` (5.2 km).
  `TreeImpostorAtlas` renders every tree variant with its own pipeline from 16
  directions; it rebakes when the meshes land.
- **Handoff** (`propPresence`, `prop_encoding.glsl`): the tree dissolves by
  screen dither over `treeHandoffBand` metres, the impostor takes the other
  pixels, and the shadow dithers with them. The ring scatters again when its
  fade distance changes.
- **Cliffs** keep their own blocks to 2 km, one mesh a tile (`VegetationFarCliffs`), then the
  far ground is raised by what the blocks add on average.

#### Water
- **Sea**: a plane that follows the camera, a planar mirror clipped by an
  oblique near plane, and a pool-depth map that keeps foam off puddles. **The
  mirror is culled with the ordinary projection**: the oblique one corrupts its
  far plane. The mirror draws ground, inner far ring, trees and sky; it is
  skipped when no resident chunk within 600 m dips below the sea.
  `reflectionScale` sets its size.
- **Clouds in the water**: the reflected ray is looked up in last frame's cloud
  buffer (at that distance the direction is enough), else in the mirrored dome.
- Water sheets keep a depth bias toward the camera, for shallow ground.
- **Lakes, rivers and the live simulation** share the sea's shading
  (`water_surface.glsl`); what they are and how they are baked is in
  `docs/PAYSAGE.md` §1.5. Placed volumes (`WaterVolumeForm`) and the bodies of
  water a spirit carries are drawn without mirror (`watervolume.frag`).

#### Screen relief (`SsdmChain`)
The scene's alpha packs the material's relief: below 0.5 is grass (exempt from
the screen passes), 0.5 and up is the height. The chain displaces pixels along
the surface normal by up to `ssdmAmp`: crests stand out over their neighbours
and silhouettes gain relief.

Sources **scatter** (keep the nearest displaced depth per pixel with an atomic
max, then claim the pixel). The former search, each pixel walking a quadtree,
was 98 % of the pass; `ssdmwalk` forces it, to compare. Modes: off, half, full
(default).

#### Post
ACES curve; auto-exposure on a 64² log-luminance target with asymmetric
adaptation, the exposure slider being its bias (its targets outlive a resize, or
the eye starts again from the dark); bloom on 5 levels; half a step of noise
before the 8 bits of the screen. The analytic grade is **off by default**, and
so is the **cel look** (`stylized.glsl`, "Stylized lighting"):
`stylizedDiffuse` and its kin then return the plain response. That look applies
to the sun only: a torch pool cut by a hard step looks broken.

### 3.7 Temporal anti-aliasing, upscaling, local exposure

#### The history (`TemporalAa`)
The scene is drawn through a view shifted by a fraction of a pixel, a new one
each frame; the finished picture is gathered over the frames at the window's
size, then shown. There is no other anti-aliasing. **The scene is drawn at the
window's own size** (`renderScale` 1, the dev's choice): under it the same pass
upscales, 3 ms saved at 0.8 and 6 at 0.67 on the M1, for a softer picture.
- **Judge it in motion, on the window.** A still picture gathers dozens of frames
  and is always sharp; a moving one reads its history between the pixels at every
  frame, and that is where it goes to mud. What holds it: a bicubic read with its
  corners (nine taps), a Lanczos gathering of the new frame, twice the weight for
  a new frame when the picture moves, and a sharpening that follows the room its
  neighbours leave (`present.frag`). Measured as the mean step between pixels in a
  slow turn: 19 without it (jagged edges included), 19.7 at scale 1, 15.8 at 0.8,
  13.7 at 0.67, against 6 to 7 for a five-tap read and a Gaussian.
- **The history is kept squeezed under one** (`tame.glsl`): in plain light the
  negative lobes of a sharp filter dig a black line along every roof against a
  bright sky.
- **What stands still is found through its depth** and the two cameras, both
  taken from the eye in doubles (`reprojection`): kilometres from the origin the
  world matrices are not good to a pixel's hundredth.
- **What moves by itself writes its motion** (`recordVelocity`): characters,
  moving meshes, and all that the eye holds, whose depth says nothing of its
  motion on the screen. Drawn over the finished depth, with last frame's place
  and pose.
- **What sways or changes** (leaves, grass, water, fire) is caught by the colour
  test: the history is pulled into the range of the new frame's nine samples,
  wider when nothing moves, or thin blades flicker.
- **Two views in the uniforms**: `uViewProj` is shifted, and is the one a depth
  or a buffer of THIS frame goes with; a history kept over several frames is
  stored and found under `uStableViewProj`.
- **Every screen dither rolls** (`ignJitter`, `uAaInfo.w`): the noise becomes an
  average. A new jittered pass gets it free.
- **Surface textures take a mip bias** (`uAaInfo.z`): the render scale's, plus
  `temporalMipBias` (0: at scale 1 a sharper mip costs and shows nothing). MoltenVK has no sampler bias, hence the argument in each
  fetch, and the scaled gradients of `textureGrad`.
- **Targets are resized before the uniforms are written**: the first frame of a
  new size must know that it has no history. A broken value there would never
  leave.
- In `present.frag`, read by the texture coordinate: `gl_FragCoord` runs the
  other way in the window than in a target, and the picture shows upside down.
  `capture` reads the picture before that pass and cannot see it.

#### Local exposure (`LocalExposure`)
The broad brightness of a place is drawn toward the middle grey, the detail over
it is kept: the sky does not burn, the wood does not go black. A bilateral grid
(32×18 tiles × 16 levels of brightness), filled and smoothed by two small
compute passes. Never more than a stop and a half: night stays night, a cave a
cave. More than 0.2 on the dark side flattens a wood. It needs the temporal path
(it reads its composed picture).

## 4. Performance

### 4.1 Tools and protocol
- **F6 panel and `gpuperf`**: GPU ms per pass (`GpuProbe`, 120-frame window),
  worst passes, blades drawn. `gpuperf reset` starts a window. The "vegetation
  triangles" it prints count the CPU-submitted draws, that is the shadow
  casters: the main pass goes through indirect commands the CPU cannot count.
- **`cpuperf`**: the main thread's scopes (`FrameProbe`). The panel's "Worker
  jobs" table is `JobProbe`: what the bakes cost.
- **At frame 2 000** the log gets `gpu budget`, `cpu frame` and `cpu bakes`
  once: a measurement without a hand on the game.
- **Sub-passes** (`mainVeg`, `mainGrass`, `mainTerrain`, `mainMeshes`,
  `mainFar`) are timed on a discrete GPU only. A tiled GPU runs the pass as one
  unit and a timestamp inside it means nothing (`midPassTimestamps`): use the
  geometry counters there.
- **Scripted runs**: `MEADOWS_BOOT` (`sandbox`, `story`, `dungeon`),
  `MEADOWS_BOOT_SECONDS`, and `MEADOWS_BOOT_CONSOLE`: console lines separated by
  `;`, with `wait s` between them.
- **Same view twice**: `look x z up tx tz [tup]`, `village n`, `settime h`,
  `weather n s` (give the seconds: the default crossfade outlasts a measure),
  `freeze` (holds the hour, the wind and the clouds), `where` (seed, map, spot),
  `capture file.png` (1440×810, read back from the GPU: the finished picture
  without sharpening nor UI; with `taa off`, no bloom, mist or exposure either).
- **Look at the window too** (`screencapture`): a capture stops before the last
  pass.
- **Switches**: `taa`, `renderscale`, `air`, `reflect`, `localexpo`, `screengi`,
  `ssao`; `drift <deg/s> <m/s>` moves the camera by itself, for what only shows
  in motion.
- **What a part costs**: `leaveout veg|grass|ground|meshes|characters|far|sky`
  drops it from the main pass, `groundcast|vegcast|meshcast` from the cascades;
  alone it brings all back. The difference is the cost, on a tiled GPU too.
  Shaders reload while the game runs: swapping a file tells vertices from
  pixels (send every vertex off the screen, or shade flat).
- **A/B from the console**: `gi`, `skyambient`, `skybounce`, `screengi`, `ssao`,
  `farrelief`, `cloudmarch`, `cloudsea`, `ssdmwalk`, `renderscale`,
  `debugbuffer`; load: `vegload` (triangles by variant and level),
  `torchbench n`.

**Protocol.** Release build, map (0, 0), seed 1337, four spots, each read with
`gpuperf reset`, `wait 4`, `gpuperf`, `cpuperf`:

```
spawn     as booted
hills     look 4424 3984 60 5400 4800
high      look 4424 3984 400 7000 6500
village   village 0
```

- **Alternate the two versions in one run**: the GPU's clock drifts from run to
  run by more than most gains.
- **When passes overlap** (async compute, scoped barriers) the time of one pass
  blurs: trust the frame total.
- A pass under 0.5 ms is not worth a brick. Add a storm, an interior or a
  dungeon when the change touches them.

CPU costs, and the height pyramid the coarse bakes share (`HeightField`, 4
levels from 4 m to 256 m a texel): `docs/archive/chantiers/CPU-PERF.md`.

### 4.2 Numbers
**They age.** Each table was true the day it was taken, with the settings of
that day. Re-measure before deciding on one.

**PC: RTX 4070 SUPER, 1920×1080, Vulkan, Release, 2026-12-17/18**, GPU ms:

| Spot | Frame, before the December work | Frame, after | Notes |
|---|---|---|---|
| Spawn | 8.7 | 4.7 | screen relief 3.9 → 0.2 |
| Hills | 6.7 | 4.7 | |
| High | 4.3 | 3.5 | before the cell culling |
| Village | 8.3 | 4.9 | |

After the cell culling: `mainVeg` 0.6 to 1.6, `mainTerrain` 0.3 to 0.8,
`mainGrass` 0.1 to 0.5, `shadows` 0.5 to 0.6, `ssdm` 0.2. Main thread: about
2.5 ms of render work in a frame. The screen GI pass costs 0.1 to 0.2 ms.

**MacBook Air M1, Release**, GPU ms:

| Date | View | Frame | Notes |
|---|---|---|---|
| 2026-07-26 | spawn | 19 | before most of today's image; kept for scale only |
| 2026-10-15 | sandbox spawn, the dev's settings | 58 | main pass 25, screen relief 18.6, shadows 7.7, GI 7.5 (async) |
| 2026-12-22 | village | 45 | 8 more characters: +2.7 |
| 2026-12-22 | another view, close characters | 61 to 64 | 7 more characters: +2.5 to 5 |
| 2026-12-21 | dungeons (cave, crypt, mine) | 17, 15, 18 | `rcInject` 6 to 7 when torches are lit, 1 in the dark; main pass 6 to 7.6 |

The four spots, 2026-12-24 (1440×797, on mains, `settime 12`, clear sky, the
two versions minutes apart): before → after the work on the main pass and the
shadows.

| Spot | Frame | Main pass | Shadows | Vegetation and grass triangles |
|---|---|---|---|---|
| Spawn | 36.4 → 30.8 | 21.4 → 17.7 | 4.8 → 3.4 | 3.6 M → 1.9 M |
| Hills | 35.6 → 30.5 | 22.1 → 18.7 | 4.4 → 3.0 | 2.7 M → 2.0 M |
| High | 21.7 → 19.5 | 9.8 → 8.5 | 2.7 → 2.1 | 2.5 M → 1.5 M |
| Village | 40.0 → 32.3 | 26.5 → 20.8 | 3.9 → 1.9 | 2.5 M → 1.1 M |

**The six image techniques** (temporal anti-aliasing, bitmask occlusion, scattered
sky, reflections, local exposure, uneven rock strata), 2026-12-24, scene at the
window's size, all off → all on by the switches of §4.1: hills 34.8 → 37.8 ms,
village 33.8 → 36.1. Where it goes:

| Part | M1 |
|---|---|
| `compose` + `composite`, against the single `composite` of before | 1.0 against 0.7 |
| `temporalAa` | 1.1 |
| `localExpo` | 0.3 |
| Reflections (main pass) | 0.5 to 1.0 |
| Scattered sky (main pass) | 0.3 |
| Bitmask, against the horizon pass and the SSAO | 0.3 saved |

Not measured on the PC. An effect that is off costs nothing: its target holds the
neutral value, cleared once (`PostFx::RenderTarget::neutral`).

What else the frame holds at the spawn, by switching each off: Hi-Z culling
saves 4.4 ms; the screen relief costs 2.1, the screen GI 1.5, the SSAO 1.4, the
mist 0.9, contact shadows 0.3, sky clouds 0.1. **The radiance cascades cost the
frame nothing** (their 9 ms run beside the main pass, on the async queue).

The main thread's render work is 2.5 to 4 ms of it. `village n` keeps the heading
of the camera that asked for it: keep the order of the spots, or the view is
another one.

### 4.3 What binds each machine
- **RTX 4070**: geometry and fixed-size work (cascades, GI). A quarter of the
  pixels buys 5 % of the frame. The main thread waits, so a render thread would
  gain nothing.
- **M1**: geometry **and** pixels, in about equal parts (2026-12-24, by
  `renderscale 0.5` in one run: a quarter of the pixels takes the main pass from
  21.5 to 14 ms at the spawn, from 13.8 to 8 in a village, and the frame from 37
  to 25 and from 27 to 17). The main pass is 45 to 65 % of the frame: that is
  where to gain. `renderScale` is a real lever there; so is anything that covers
  the ground's costly shader sooner.

Settled levers:

| Idea | Verdict |
|---|---|
| Temporal upscaling | built (§3.7), not used: 6 ms on the M1 at 0.67, 3 at 0.8, for a softer picture. No speed to gain on the RTX, where it runs at the window's own size as anti-aliasing |
| Ground material cache, visibility buffer | closed on the RTX (ceiling 0.2 to 0.3 ms); open on a pixel-bound GPU |
| Cached sun cascades | closed: without the ground the pass costs the same; its cost is trees, which sway and fade |
| Depth pre-pass of the vegetation | refused on the M1: 1.4 to 2.4 ms **more**. Its vertices are drawn twice, and they are half its cost |
| Fewer segments alone on the far blades of grass | refused on the M1: long thin triangles cost it more than the vertices saved. What pays is fewer blades: past 75 m one triangle per tuft and a falling density took 9.2 ms of grass to 5.5 in the village meadow, at equal height and turf |
| Early fragment tests, simpler bark or shadow filter far away | under 0.6 ms each on the M1 |
| Grass born on the GPU | not built: at most 0.5 ms to gain, for a second copy of every scatter rule |
| Vegetation ring of 24 chunks, ground ring of 36 by default | refused on the M1 |
| Render thread | closed on the PC: the main thread is not the limit |
| Disk cache of per-chunk scatter | not on a many-core PC; to reopen on the M1 |

### 4.4 View distance
The ground ring is tunable from 8 to 45 chunks (`terrainViewRadius`, default 30,
that is 1 920 m), the vegetation ring from 4 to 24 (default 14). What must
follow the ring, for the day a cap hides somewhere:
- **Ground levels**: rings at 1, 3, 6 and 12 chunks (`kLodBands`), then the last
  level. `kMaxViewRadius` is the one cap: slider, clamp and pools derive from
  it. **Skirts** hide the cracks between levels; an old mesh draws until the new
  one is resident.
- **Coarse levels stay under the water** (`terrain::meshHeight`, `MeshWater`): a
  wide triangle between a bank and a bed would cut the surface.
- **Pools**: one vertex buffer per ground level (fixed slots, 45 MB), one
  instance buffer for the vegetation (40 MB). A freed slot rests two frames,
  because an indirect command may still name it. A full pool **steals the
  farthest slot**: if it only refuses, the near ring's requests eat the budget
  forever and the ground under the camera stops streaming.
- **Far plane** = max(ring × 1.3, `horizonReach()` × 1.1); the fog closes at
  0.95 of it.
- **`GpuOcclusion::kMaxCandidates`** (49 152): a candidate without a command
  never draws, so the list must never be cut. If it is, the log warns and the
  frame falls back to the CPU path.
- **`ChunkOcclusion`** covers the whole ring and doubles its rays past 1 km.
- **Vegetation levels** by chunk distance (V8f: the far ring holds most
  instances, so the third level is where triangles are saved). Tree fade and
  impostors read the same distance.
- **Not scaled**: grass (190 m), cascades (1 600 m), light map (3 072 m).
- **Budgets**: requests keep the workers' one queue from running dry
  (`requestBudget`), uploads follow the frame time (`core::ChunkStreamer`). Fixed
  counts per frame filled a ring in ten seconds beside idle workers. What is dear to
  make (the cliffs) holds a third of the workers while the plants come in, all but one
  after. Console: `jobs` tells what
  the workers did and what waits.

### 4.5 What makes the frame cheap
- **No `discard` where nothing dissolves** (`prop_wall.frag`). One discard in a
  shader turns off the M1's hidden-surface removal for everything it draws: every
  covered layer is shaded. The cliffs are drawn without it past their fades; their
  stones cost 3 to 4 ms with it and about 1 ms without. Bind groups go in after the
  pipeline.
- **A cliff's vertex takes 20 bytes, not 44** (`StoneMesh.hpp`): 16-bit positions
  over a span the instance carries as its scale, 8-bit normals and shades, 16-bit
  indices where they reach. The vertex stages are the ones of every prop, the
  formats decode in the fetch; only the pipelines differ (`PropSurface::Cliff*`).
  About 40 bytes a triangle, where a `MeshVertex` mesh took 90. It saves memory,
  not time: the frame costs the same.
- **A bevel thinner than a pixel costs as much as a wall**: the stones of a cliff
  keep theirs within 24 m (`CliffLook::roundedDistance`).
- **A variant draws only within its reach** (`Chunk::reach`): past the fade end
  of its instances every pixel was discarded anyway.
- **Vegetation is culled by cells of 16 m** within 4 chunks of the camera
  (`kFineCullRing`, `kCullCells`). A chunk padded for the largest prop is 116 m
  wide: around the camera it nearly always touches the frustum and is never
  hidden. Each cell has the box of its own instances, grown by the measured
  extent of the variant's meshes (`VariantExtent`), wind included.
  `kFineCullBudget` bounds the cells of a frame. The cascades use the same
  cells.
- **Grass is culled and thinned by cells of 8 m** (`GrassSystem::kCells`): each
  cell cuts its density at its own nearest point, from a table of counts per
  density (`Cell::kept`), always a superset of what `grass.vert` keeps, and
  picks its tuft mesh there (`TuftMeshes`). Wider cells drew the rich mesh far
  beyond its use. On the M1 the grass costs 5 to 7 ms; `leaveout grass`
  gives the difference.
- **Draw order** (§2.2). Indirect draws run front to back: the candidates are
  sorted by distance and the cull keeps that order; the near levels of every
  plant go before the far levels of any (1 ms in a wood on the M1).
- **One shader per kind of plant surface** (`prop_surface.glsl`: wood and leaf,
  scanned, stone). Code a draw never runs still costs: registers, fetches.
  Splitting it gave 2 ms in a wood on the M1, for the same image.
- **Foliage is sprigs, not billboards** (`TreeSpecies.hpp`): a card fixed in
  space pictures a leafy twig, so a crown needs 5 to 9 layers of cards where the
  clouds of small ones took up to 17. The far level keeps a sixth of them, twice
  as large. The bar the picture is cut at comes down with the mips
  (`sprigBar`), and its gaps hold the leaves' mean shade: a crown neither thins
  nor darkens far away. Both faces of a card are drawn, so the wood's pipeline
  culls none. On the M1 the vegetation went from 8.5 to about 7 ms on
  a wooded hillside, from 13.6 to 7 to 10 in a wood.
- **The camera chunk's level belongs to trees alone**: `kGroupBase` gives a cull
  group per (variant, level) and that fourth one only to them. Any other family
  that uploads it writes into another variant's draws, and the picture breaks up.
- **Small foliage steps down by its apparent size**, not by the chunk rings,
  which are cut for trees: a bush a metre high kept 1 900 triangles at 200 m, and
  bushes were more than half of all the triangles drawn
  (`VegetationSystem::canopyLevel`).
- **The ground reads only the materials that show** (`grassCover`): how far dry
  grass, heath, frost and snow cover is known before any texture is read
  (1.5 ms in a meadow on the M1).
- **Shadow casters**: the cost is vertices, never pixels. A bush casts with eight
  solid blobs; a prop smaller than a shadow texel does not cast in that cascade.
- **Screen relief by scatter** (§3.6). `ssdm_scatter.glsl` packs depth and
  source order in one key, so equal depths resolve as the former walk did.
- **Render scale** (`renderScale`): the scene and its passes follow it, the
  interface stays at the window's size, the temporal pass makes up the pixels
  (§3.7).

## 5. Light clusters, and the durable lessons
Clustered lights, by the tags the code cites. Overview: §3.2.
- **B0 — bench.** `torchbench n`: n torches in a spiral around the camera, at
  midnight; 0 removes them.
- **B1 — selection** (`collectLights`, `game/SceneSubmit`). Lights whose sphere
  touches the frustum, scored by intensity / (1 + d²); 64 kept (`kMaxLights`).
  **The list returned is nearest first**: the flicker's phase is per index, and
  the GI takes the first 24. Paths without clusters, the reflection among them,
  use the 24 nearest (`kFallbackLights`).
- **B2 — grid** (`LightClusters`, `cluster_cull.comp`). 16×9×64 cells, one
  thread each, light spheres against the cell's world box. Slices are shells of
  camera distance, so the far face's centre is added to the box. 31 lights a
  cell: at 15 an interior hall (18 overlapping lights) lost its far windows. On
  overflow the nearest stay. The buffer rides binding 4 of the frame's bind
  group.
- **B3 — loop.** `locallights.glsl` finds the cell from the pixel and the camera
  distance. A/B: "Clustered lights".
- **B4 — ground, grass and trees** take local lights **only with clusters on**:
  they fill the screen, and a loop over every light would not hold.
- **B5 — fog.** The froxel grid is the cluster grid ×8 in x and y, with
  **identical slices**. `clusters.glsl` holds the mapping and
  `volumetricReach()` the one reach: change either for both, or the grids shear
  apart.
- **B6 — key-shadow atlas.** One 2048² target, 2×2 tiles of 1024²: the 4 best
  `castsShadow` lights of the frame. A light finds its tile in
  `LightsUbo.windowInfo.z` (slot + 1, 0 = none). Taps stay one texel inside the
  tile. The bias is an offset along the receiver's normal: a constant depth bias
  in a perspective map is metres of detachment.

### 5.1 Contract between clustered lights and the GI
The direct path reaches every surface, so a light splatted whole into the GI
field would light the ground twice:
- **Outdoors a light's splat keeps only its bounce share** (`lightSplatBounce`,
  0.35).
- **Indoors it keeps all of it**: there clusters added no new receiver, and the
  tuned rooms rely on it.
- **`rcOnly` lights always keep it**: the field is their lighting.
- The GI takes the 24 nearest of the 64 (`RadianceCascades::kMaxLights`):
  distant lights never reach its fine window.

### 5.2 Durable lessons
Numbered; other documents cite the numbers.
1. **Measure first.** A remedy without a measurement is a hypothesis. Several
   were built and retired by their own numbers.
2. **After changing a type shared by many files, rebuild clean** if anything
   behaves oddly: stale objects corrupt the heap.
3. **Cutout fill rate is the first enemy**: full canopies of leaf cards lost to
   opaque meshes. Opaque and early depth test wherever possible.
4. **A barrier is a permission.** A broad one serializes the GPU; scoping alone
   saved 8 ms on the M1.
5. **Only synchronization validation sees races.** Standard validation was
   silent on every one of them.
6. **An in-place write to a dynamic buffer races the frame in flight** (§1.2).
   Particles hid it for months; a ribbon and a sword did not.
7. **Temporal jitter must be white in time.** A pattern that only shifts leaves
   bands that no average erases. Do not jitter a smooth signal.
8. **Quantization anchors are artistic constants**, never measurements of the
   scene: an adaptive ramp measured the sky and moved with the weather.
9. **GPU to CPU readback: poll, never wait** (it once cost 25 ms a frame).
10. **Wind and cloud phase are accumulated**, never `time × speed`.
11. **A tiled GPU cannot be timed inside a pass** (§4.1).
12. **Cull the planar mirror with the non-oblique projection.**
13. **Build the Hi-Z pyramid in compute**: a fragment pass that reads what it
    writes is undefined.
14. **Apple clang is stricter** on default member initializers of nested classes
    and lacks some of the standard library.
15. **A shader that fails to compile leaves a null program.** Only a hot reload
    keeps the previous one: run `vksmoke`.
16. **A billboard faces the viewpoint of the pass that draws it**, never "the
    camera": it reads the matrix the pass has bound, so shadow, mirror and atlas
    passes orient it for free. A mirrored pass must also flip its corners, or
    the inverted front face culls it.
17. **A barrier is recorded for a queue family**, and **an unfenced submit made
    between frames is covered only by the next frame's fence** (§1.2). For weeks
    validation errors on uploads were read as noise while the game crashed in
    the driver. A validation error is never noise: read the first one.
18. **Reversed depth hides in ray constructions.** A ray built from two
    unprojected depths points backward once near and far are swapped, and no
    search for depth comparisons finds it. The sky test is `depth < 1e-8`, the
    exact clear value: a mirrored epsilon takes everything past 900 m for sky.
19. **One frame late means last frame's matrices.** Whatever reads last frame's
    buffer must project with the view that made it: GI origin, screen GI,
    clouds, Hi-Z.
20. **Fix a filter before tuning what goes through it.** A blur that wrote one
    channel gave the clouds a transmittance of 1; every gain tuned before the
    fix was wrong.
21. **A one-texel-thin object must not decide for its half-res texel.** March
    the farthest depth, match depths when upsampling (§3.6).
22. **A counter that is not reset lies.** Interiors showed the last exterior
    frame's triangles, and a report blamed vegetation that was not drawn.

## 6. How the image is drawn from near to 24 km

### 6.0 GPU-driven indirect drawing
The Hi-Z cull writes draw commands; its verdict never comes back to the CPU.
1. After the opaque pass, `hiz_first` and `hiz_down` reduce the depth copy to a
   pyramid of farthest depths.
2. `chunk_cull.comp` tests every candidate box (I3) and writes one
   `DrawIndexedIndirectCommand`, with `instanceCount` 0 when culled.
3. **The next frame** draws them, one `drawIndexedIndirect` per group: a ground
   level (I4) or a (variant, level) pair of the vegetation (I5).
- Commands alternate between two buffers and are at most one frame old. After an
  interior, on overflow or with the toggle off, the frame uses the per-chunk CPU
  loops with the frustum and the CPU horizon. The readback of the first version
  is gone (I6).
- **The cull needs two frustum tests.** A box the projection can judge gets a
  guard band of 1.15 in screen space, enough for a frame of rotation. A box
  across the near plane gets the planes with a 16 m margin. Calling the latter
  "visible" drew the back half of the ring and doubled the main pass.
- The level of detail is chosen when the candidate is made (`canopyLevel`,
  shared with the CPU path).
- Shadows, rain, reflection, grass and far rings keep their CPU culling. A thing
  revealed at speed can appear one frame late.

### 6.0a Reversed depth
The camera path maps near to 1 and far to 0 (`Camera3D::proj` swaps the two
planes), so float precision is even up to the horizon. The clear is 0; opaque
passes test `Greater`, the sky `GreaterEqual` (`PipelinePresets.hpp`).
- **The shadow path is not reversed**: orthographic depth is linear. Casters
  test `Less`, the PCF sampler `LessEqual`.
- The mirror's oblique plane is derived for it in `Projection.hpp`, with a test.
- In the pyramid, farthest = minimum. Traps: lesson 18 of §5.2.

### 6.0c The horizon
The player sees 24 km from a height. In the lowlands the haze closes at 2–5 km
by design: **the horizon is earned by climbing.**
- `WorldRenderer::horizonReach()` is the one source: far plane, fog closure and
  the sea's span derive from it.
- The volumetric reach is capped below the fog's knee, so froxels, clusters and
  the weather records are untouched by the long view.

## 7. The renderer as a component
`WorldRenderer` serves any 3D scene. `RendererConfig` says what to mount (R3):
terrain, water, sky, vegetation, grass, gi, froxels, occlusion, postFx, sprites,
and the paths of the cooked material arrays. A system left off is never created.
The core is always there: meshes, characters, sun and key shadows, lights,
tonemap. `resolveMounted` crosses the flags with the device's capabilities,
once.

| User | Mounts |
|---|---|
| `LandscapeScene` | everything |
| `TreeCreationScene` (R5) | no water, grass, GI, froxels or occlusion |
| `RockCreationScene` | the same, without grass |
| `WorldDemoScene` | sprites only |

- A tool draws its specimen through the real pipeline
  (`VegetationSystem::setShowcase`), not a path of its own.
- **Each renderer owns its `ShaderLibrary`.** Sharing one would tie their
  lifetimes for a compile cost the disk caches already remove.
- **The engine never sees a Form.** The scene maps Forms to flat parameters
  (`RenderTuningIo`, `RendererAssets`), and the renderer has no friend class:
  panels go through public accessors and `request*()` verbs, applied at a safe
  point of the frame.
- Without `postFx` the tonemap path is unproven on Vulkan: tool scenes keep it
  on. `AnimPreviewPanel` still has its own offscreen pipeline.

## 8. The clouds' contract
An implementation of the clouds can be replaced without surgery (it was done
twice) as long as it gives:
1. **A sky image**: the dome (`applyClouds`), which the mirror and the horizon
   use, and the march composed by the tonemap.
2. **A sun-visibility field behind `cloudShadowFactor(p)`** (`clouds.glsl`).
   This is the hard requirement: ground, grass, trees, buildings, far rings and
   both fogs read cloud shadow through this one function. Only what it samples
   may change. Dome, march and bake must read **the same field**, or the shadow
   on the ground is not the cloud's.
3. **A coverage value** (`cloudInfo.x`), from `WeatherForm`, for the ambient and
   the metal.

The media passes share `volumetric_media.glsl`, `temporal_resolve.glsl` and
`NoiseVolume` (R the shape of clouds, G the finer noise of the mist).

## 9. Open work
By effect on the image or the frame.

**Image**
1. **The player's full shadow**: his body casts without its head.
2. **Normal maps for placed meshes**, and their alpha cutout.
3. **Impostors for distant buildings.**
4. **Skin and hair under local lights**: only the sun has their specular and
   scattering terms.
5. **Trees in the GI field**: near trees take the sky ambient and the screen
   pass, not the cascades (§3).
6. **Depth-aware upsample of the screen GI**, and a test for what was just
   uncovered.
7. **Colour grading as data**: a LUT per weather, hour and place, layered like
   any Form, in place of the analytic grade that is off.
8. **Decals** (blood, burns), sorted transparency, animated material effects.
9. **The window at the screen's full density on macOS**: today each of its pixels
   covers four of the Mac's. The temporal pass could fill them from the same
   scene; its cost, that of a pass at the window's size, is to measure.
10. **Nights**: under an open sky they are black without a torch.
11. Smaller: glints of torches on stone, the moon as a shadowed light at night,
    mist lit through a mountain's shadow.
12. **Water**, in every place it is found: §9.1.

**Frame**
1. **The main pass on the M1** (§4.2): 22 to 23 ms of a 37 ms frame. What is left
   is spread out, half of it vertices, which the render scale does not touch:
   plants first. Fewer blades and bushes is a matter of taste.
2. **GI injection with lit torches**: 6 to 7 ms on the M1 in a crypt, against 1
   in the dark. Then the whole chain; the knobs are in the GI panel.
3. **A dungeon's own mesh**: 6 to 7.6 ms of main pass on the M1, 120k to 190k
   triangles under a costly shader.
4. **`copyHizWater` indoors** (1.5 to 1.9 ms on the M1). With the screen relief
   on, the scene colour is copied twice a frame; check who still reads the first
   copy indoors. The depth copy is needed there (SSAO).
5. **Cost of a 160 m interior reach**, never measured on its own.
6. Light levels of detail: past some metres a torch could be only halo and
   bloom.

**Backend**
1. **Synchronization validation over `updateTexture`** (the water simulation's
   map): not run yet.
2. Exclusive sharing instead of CONCURRENT, if the PC shows a cost.
3. The tonemap without `postFx` on Vulkan (§7), and `AnimPreviewPanel` on a
   configured renderer.
4. Decide the fate of the GL code (§1.3).

### 9.1 Water: the plan
Approved by the dev on 2026-12-26, base of the water included: foam and current,
switched off near the player until then, may come back. A step that is delivered
leaves this section for §3.6 and `docs/PAYSAGE.md` §1.5. **Next: A0.**

**What is wrong.** Four drawings show the same water in turn, each by its own
rules:

| | Simulated (within 192 m) | Frozen (up to 4 windows left behind) | Baked, near (`meshRiverRibbon`, `meshLakeSheet`) | Baked, far, 9 km (`collectFarWater`) |
|---|---|---|---|---|
| Width of a course | wet cells of 2 m | same | 1.4 x its width | 1.0 x its width |
| Level of a course | capped by what lies downstream (`cap`, 45 m) | same | baked, no cap | baked, **raised up to 6 m** |
| Line | follows the ground | same | the course's points | a point every 48 m |
| Brooks under 4 m | a film of centimetres, discharge x 3 | same | full ribbon | **absent** |
| Lakes | mask and flooded rim | same | rounded mask | **64 m squares**, raised up to 4 m |
| Falls | 2 m facets | same | steep ribbon | steep ribbon |

- **The tall panels of water far off** are those squares: one wet texel fills one.
  On map (0,0) of seed 1337 (bake 174), 56 of 1 188 hang more than 6 m over a
  void.
- **Falls of 3 m and more**: 343, 379 and 622 on maps (0,0), (-1,-1), (1,0); 71,
  119 and 151 of them hold a point of zero width, a hole from afar. Median slope
  near 40 degrees: cascades on rock, few free falls.
- The far water is drawn over the near baked one, which wins only where higher.
- Deep colour and foam are constants (`mDeep`, `mFoam`): no sun, shadow, night or
  torch. Six sines for waves, no wind direction. A lake mirrors the sky alone.
  The beach has a flat white band. `watervolume.frag` (spring, jet) is another
  water altogether.

**The rule, learnt on the cliffs** (one volume at any distance: 0.1 m of gap where
there were 4 to 5.5): **one shape of the water (`WaterShape`), computed once on the
final 2 m ground.** The four drawings derive from it; the simulation starts from it
and departs only for a reason (spell, sculpted ground, rain).
- A course: a section every 8 m or so: level, left bank, right bank, bed,
  discharge, speed, and a kind: held, free, fall, dry.
- A lake: its level and its true outline.
- **A derived cache** with a version of its own, beside the `.twb`:
  `kTileBakeVersion` does not move, so no map is baked again, no save warns, and
  the ground stays the same to the byte.
- The baked equilibrium in place of the simulation (option D) stays out.

#### A. One volume
- **A0, measure.** `cooker water-match <gameDir> <mapX> <mapZ> [windows]`, on
  `WaterBenchTool.cpp`: runs real windows and compares the drawings, per kind of
  water: gap of level, gap of bank, length wet on one side and dry on the other,
  sheet over a void. A GPU probe for the water, apart from `copyHizWater`. The
  views of `tools/scripts/water_views.sh`, plus the same fall and river from 1 500,
  400, 220, 180 and 20 m, at noon, dusk and night. Three seeds. The targets below
  are confirmed or corrected here, figures shown to the dev.
- **A1, lakes, and the end of the panels.** The outline is where the level meets
  the ground, joined to the lake's core: the flood rule of `pinLakes` becomes a
  function that simulation and shape both call. From afar, the same outline
  simplified within a bounded error, **never wider than the true one**. The far
  water leaves out what the near baked one shows.
- **A2, courses.** `engine/terrain/WaterShape.{hpp,cpp}`, pure. *Held water*: the
  cap of `pinRivers` (`passLevel`, `cap`) becomes a shared function. *Free water*
  (rapids, brooks): a depth from discharge, slope and width, fitted to the kernel
  with `water-match`; if it misses the target, the kernel itself runs on those
  reaches when the shape is made. *Banks* where the level meets the ground: the
  factors 1.4 and 1.0 go. A point of zero width is dry everywhere or wet
  everywhere. From afar: the same sections, fewer, neither widened nor raised; the
  **far ground goes down under the water** instead (`terrain::meshHeight`,
  `MeshWater`, extended to `FarTerrain`). Brooks show while they cover about a
  pixel. Past the baked maps only the master network exists: it stays approximate
  and gives way as soon as the map is baked.
- **A3, the simulation starts from the shape**: reservoirs, first filling and
  sources read it. `WaterQuery` outside the window too: one swims in what one sees.
  Sculpted ground and spells hand the place back to the simulation.
- **A4, the seam.** Over the last 32 m the simulated sheet slides to the shape's
  level, vertex by vertex, in `extractSnapshot`. The frozen windows go, with their
  code in `water_surface.glsl`, if the gap is held; decided on the figures.

| Targets, to confirm in A0 | |
|---|---|
| Level, held water and lakes | 0.10 m |
| Level, free water | 0.30 m |
| Bank, 95 % of the sections | 2 m (one cell) |
| Wet on one side, dry on the other | under 2 % of the length |
| Sheet over a void | none |

#### B. Falls, an object apart
- **One description** (`FallShape`) from the "fall" sections: path from lip to
  foot, width, discharge, level of the pool. The same from 9 km to its foot, with
  fewer strands far away.
- **A place kept for it**: the ribbon skips those sections; the simulation still
  flows there, but `extractSnapshot` emits no facet.
- **Corrected near**: the simulation says whether water passes, how much, and where
  the pool stands. Blended over a second or two, never a jump at 192 m. A fall
  without water dries up.
- **Falls only the simulation knows** (runoff, spell): same object, faded in.
- **Two shapes**, chosen by the slope: the cascade that hugs its rock, the free
  fall and its arc. Strands that speed up and tear, lit white water, foam and rings
  at the foot. The spray of `AmbientFxController` reads the same object, not its own
  thresholds.
- **Hard rules** on many seeds: foot on the ground or the pool, nothing in the rock
  nor over a void, the same place near and far.

#### C. The look

| | Simulated | Baked, near and far |
|---|---|---|
| Light, ripples, reflections | same code | same code, ripples flattened by the distance |
| Current | simulated speed, smoothed | the shape's speed |
| Foam | carried by the water in a texture | from slope and speed, same lace, blended over 64 m |
| Wet band, light on the bed | simulated level | the shape's, to the end of the map of levels |

- **C1, light and ripples**: body and foam lit by sun, shadows, sky and torches;
  wave maps made by our own code, scrolled by the wind; a sun glint that stays
  still far away. `watervolume.frag` joins the common recipe.
- **C2, reflections** of banks and trees: the sea's mirror moved to the level of the
  water in view, or a screen march with the sky behind it. Compared, then chosen.
- **C3, the edge**: a map of the levels round the eye, read by ground and rocks: wet
  band, caustics.
- **C4, current and foam**: the current turns the ripples cell by cell without
  stretching them; foam is born on rapids, behind rocks and under falls.
- **C5, sea and beach**: a swell in relief after the weather, waves that run up and
  draw back, sand that stays wet.
- **C6, magic and finish**: a smooth jet that breaks into drops, a spring that
  bubbles, rain rings, wakes, the view from below.

**From Skyrim's Community Shaders 2.1.3, ideas only** (GPL-3: neither code nor
textures): three layers of ripples with their height, near relief by parallax; a lit
body of water; a bent refraction ray refused when it lands before the surface;
caustics read twice, the darker kept, at two scales by depth, on the direct sun
only; the wave map turned per cell of the flow, four cells blended, its mip from the
unturned coordinates or it shimmers; ground wet by its height over the water. The
swell, the surf, the carried foam and the falls are ours.

**Order and budget on the M1**

| Step | Aim |
|---|---|
| A0, A1 | 0 |
| A2, A3, A4 | 0 or less |
| C1 | +0.5 ms |
| B | +0.3 ms |
| C2 | 0, net |
| C3 | +0.4 ms |
| C4 | +0.4 ms |
| C5 | +0.5 ms, by the sea |
| C6 | +0.1 ms |
| Close: both machines measured, what was put off sorted, docs | — |

Two milliseconds more at the worst place. Each step has its switch, is shown to the
dev before the next one, and is one commit when he asks for it.

**Contract with the rest**
- *Sun shadows*: read, as the ground reads them. The water casts none.
- *GI*: the water neither feeds nor reads it; its ambient is the sky's and the light
  map's, the room's indoors.
- *Clustered lights*: read, for the glint and the foam. *Fog*: `applyFog`, unchanged.
- *Temporal pass*: no motion written; judged while walking, on the window.
- *Play*: the swell is only seen.
- *Paid for already* (`docs/PAYSAGE.md` §3.4, §3.5): the colour never reads the raw
  simulated field; the extent of the water is its geometry, no `discard`.
- *Data*: looks go to `WaterMaterialParams` and the tuning Form.

**Checked by**: tests of the shape and of the falls' hard rules; `water-match` on
three seeds, with a test that keeps the gap; `.trg` and `.twb` identical to the byte;
the views before and after, and a walk across the 192 m line; `gpuperf` at each step.

**Places** (sandbox, seed 1337): `tools/scripts/water_views.sh` shoots them.

| View | Where |
|---|---|
| Lake | (1328, 3204), map (0,0), looking to +z |
| River, 72 m half-width | (4500, 3519), looking downstream to (4560, 3549) |
| Fall, 18 m, in a gully | foot near (3136, 5103), seen from (3118, 5130) |
| Falls to add | (1697, 3351) 35 m; (6290, 4674) 23 m; (6041, 2305) 20 m |
| Beach | (-290, -6368), map (-1,-1), looking to (-330, -6385) |
| Jet and spring | the same shore, spells `SpiritWaterJet` and `SpiritWater`; the far panels stand behind both pictures |
