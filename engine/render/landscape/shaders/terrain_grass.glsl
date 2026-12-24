// The GRASS ground and what the climate settles on it, for every
// surface that wears it: the terrain (terrain.frag) and the turfed parts
// of the masoned cliffs (prop_rock.glsl). Include after
// terrain_weights.glsl and terrain_zones.glsl, with GRASS_SPLAT and
// GRASS_SPLAT_NORMAL defined as the splat albedo and normal arrays
// (SplatTextures.hpp).

// The lattice at a point: three vertices, each with its uv offset, and
// their weights. Far away the weights collapse to the dominant tap
// (mip-blurred texels do not need the blend).
void grassLattice(vec2 worldXz, float camDist, out ivec2 hexV[3],
                  out vec2 hexOff[3], out vec3 hexW, out int hexDom) {
    hexGrass(worldXz, hexV[0], hexV[1], hexV[2], hexW);
    hexOff[0] = hexOffsetOf(hexV[0]);
    hexOff[1] = hexOffsetOf(hexV[1]);
    hexOff[2] = hexOffsetOf(hexV[2]);
    float hexFar = smoothstep(25.0, 40.0, camDist);
    hexDom = hexW.y > hexW.x ? (hexW.z > hexW.y ? 2 : 1)
                             : (hexW.z > hexW.x ? 2 : 0);
    vec3 hexOneHot = vec3(hexDom == 0 ? 1.0 : 0.0,
                          hexDom == 1 ? 1.0 : 0.0,
                          hexDom == 2 ? 1.0 : 0.0);
    hexW = mix(hexW, hexOneHot, hexFar);
}

// The stages that DEPOSIT per pixel over the green grass, each a band
// of the climate and a patch field that gnaws its edge — never a weight
// threshold (hard cutouts) nor a per-vertex flip (it paints the
// lattice), both measured:
//  - the steppe's dry grass, where the biome's SANDINESS says the
//    climate dries;
//  - the subalpine heath approaching the snow line, the dry olive turf
//    first, the yellow alpine meadow above it;
//  - frost, then white snow, across the snow line.
struct GrassStages {
    float snowBand;
    float snowPatch;
    float turfBand;
    float turfPatch;
    float meadowBand;
    float meadowPatch;
    float dryBand;
    float dryPatch;
};

// `level` is the height the altitude rules read (h + wander * 26),
// `snowLine` the biome's own.
GrassStages grassStages(vec2 worldXz, float level, float snowLine,
                        float sandiness) {
    GrassStages s;
    s.snowBand = smoothstep(snowLine - 90.0, snowLine + 60.0, level);
    s.snowPatch = s.snowBand > 0.001 ? snowPatch01(worldXz) : 0.5;
    float heathLevel = level - snowLine;
    s.turfBand = smoothstep(-uHeathInfo.x, -uHeathInfo.y, heathLevel);
    s.turfPatch = s.turfBand > 0.001 ? snowPatch01(worldXz * 0.31) : 0.5;
    s.meadowBand = smoothstep(-uHeathInfo.z, -uHeathInfo.w, heathLevel);
    s.meadowPatch =
        s.meadowBand > 0.001 ? snowPatch01(worldXz * 0.27 + 91.0) : 0.5;
    s.dryBand = smoothstep(0.10, 0.42, sandiness);
    s.dryPatch =
        s.dryBand > 0.001 ? snowPatch01(worldXz * 0.23 + 57.0) : 0.5;
    return s;
}

struct GrassGround {
    vec3 albedo;
    vec2 nxy;    // tangent normal, xy
    float green; // how much is still green meadow under the stages
    // How far each stage covers.
    float dry;
    float turf;
    float meadow;
    float frost;
    float snow;
};

// How far each stage covers, from the climate and the grass tile's own
// height (`relief`: a stage settles in its hollows first). No texture is
// read: it is what tells grassGround which ones are worth reading.
GrassGround grassCover(float relief, GrassStages s) {
    GrassGround g;
    g.albedo = vec3(0.0);
    g.nxy = vec2(0.0);
    float bias = relief - 0.5;
    // The steppe dry grass is the climate's ground state: it settles
    // first, heath then frost then snow stack above.
    g.dry = s.dryBand > 0.001
                ? smoothstep(0.08, 0.75,
                             s.dryBand * 1.05 - s.dryPatch * 0.45 -
                                 bias * 0.3)
                : 0.0;
    // The subalpine heath settles under the frost, turf then alpine
    // meadow: each a feathered coverage shaped by its own coarser patch
    // instance — the transition grounds emerge in gnawed pools.
    g.turf = s.turfBand > 0.001
                 ? smoothstep(0.08, 0.75,
                              s.turfBand * 1.1 - s.turfPatch * 0.5 -
                                  bias * 0.35)
                 : 0.0;
    g.meadow = s.meadowBand > 0.001
                   ? smoothstep(0.08, 0.75,
                                s.meadowBand * 1.1 - s.meadowPatch * 0.5 -
                                    bias * 0.35)
                   : 0.0;
    // Two-stage snow DEPOSITION over the blended grass: frost settles
    // first, white snow buries it — hollows of the tile relief first,
    // tongues and bays from the fractal patch field. The weight-level
    // snow only takes over ABOVE, once this is fully white.
    g.frost = 0.0;
    g.snow = 0.0;
    if (s.snowBand > 0.001) {
        g.frost = smoothstep(0.05, 0.6,
                             s.snowBand * 1.15 - s.snowPatch * 0.3 -
                                 bias * 0.55);
        g.snow = smoothstep(0.4, 0.95,
                            s.snowBand * 1.25 - s.snowPatch * 0.5 -
                                bias * 0.8);
    }
    g.green = (1.0 - g.dry) * (1.0 - g.turf) * (1.0 - g.meadow) *
              (1.0 - g.frost) * (1.0 - g.snow);
    return g;
}

// One material over the lattice: xyz albedo and the tangent normal, laid
// over what is already there by `cover`. The taps ride the SAME hex offsets
// as the grass (a single tap re-exposed the 4 m tile grid as visible lines,
// measured), at detuned scales so nothing aligns with the grass tiles either.
void grassLay(inout GrassGround g, vec2 baseUv, vec2 hexOff[3], vec3 hexW,
              float scale, vec3 layers, float cover) {
    vec3 albedo = vec3(0.0);
    vec2 nxy = vec2(0.0);
    for (int t = 0; t < 3; ++t) {
        if (hexW[t] > 0.003) {
            vec3 at = vec3((baseUv + hexOff[t]) * scale, layers[t]);
            albedo += hexW[t] * texture(GRASS_SPLAT, at, uAaInfo.z).rgb;
            nxy += hexW[t] * (texture(GRASS_SPLAT_NORMAL, at, uAaInfo.z).rg * 2.0 - 1.0);
        }
    }
    g.albedo = mix(g.albedo, albedo, cover);
    g.nxy = mix(g.nxy, nxy, cover);
}

// The grass at `baseUv` on the lattice, under its stages. Inside a stage the
// lattice vertex picks one of its members (terrain_zones.glsl). A material
// is read only where it shows: covered at all, and not buried whole by a
// stage above it — six materials of six taps each otherwise, over half the
// screen.
GrassGround grassGround(vec2 baseUv, ivec2 hexV[3], vec2 hexOff[3],
                        vec3 hexW, float relief, GrassStages s) {
    GrassGround g = grassCover(relief, s);
    float overFrost = 1.0 - g.snow;
    float overMeadow = overFrost * (1.0 - g.frost);
    float overTurf = overMeadow * (1.0 - g.meadow);
    float overDry = overTurf * (1.0 - g.turf);
    if (g.green > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 1.0,
                 vec3(hexFamilyLayer(0, hexV[0], 0.0),
                      hexFamilyLayer(0, hexV[1], 0.0),
                      hexFamilyLayer(0, hexV[2], 0.0)),
                 1.0);
    }
    if (g.dry * overDry > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 0.77,
                 vec3(steppeLayerOf(hexV[0]), steppeLayerOf(hexV[1]),
                      steppeLayerOf(hexV[2])),
                 g.dry);
    }
    if (g.turf * overTurf > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 0.71,
                 vec3(heathTurfLayerOf(hexV[0]), heathTurfLayerOf(hexV[1]),
                      heathTurfLayerOf(hexV[2])),
                 g.turf);
    }
    if (g.meadow * overMeadow > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 0.67,
                 vec3(heathMeadowLayerOf(hexV[0]), heathMeadowLayerOf(hexV[1]),
                      heathMeadowLayerOf(hexV[2])),
                 g.meadow);
    }
    if (g.frost * overFrost > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 0.83, vec3(kFrostGrassLayer),
                 g.frost);
    }
    if (g.snow > 0.0) {
        grassLay(g, baseUv, hexOff, hexW, 1.19, vec3(2.0), g.snow);
    }
    return g;
}
