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

// The grass at `baseUv` on the lattice, under its stages. `relief` is
// the grass tile's own height: a stage settles in its hollows first.
// Deposit taps ride the SAME hex offsets as the grass (a single tap
// re-exposed the 4 m tile grid as visible lines, measured), at detuned
// scales so nothing aligns with the grass tiles either. Inside a stage
// the lattice vertex picks one of its members (terrain_zones.glsl).
GrassGround grassGround(vec2 baseUv, ivec2 hexV[3], vec2 hexOff[3],
                        vec3 hexW, float relief, GrassStages s) {
    bool snowHere = s.snowBand > 0.001;
    bool turfHere = s.turfBand > 0.001;
    bool meadowHere = s.meadowBand > 0.001;
    bool dryHere = s.dryBand > 0.001;
    vec3 layer = vec3(0.0);
    vec2 layerN = vec2(0.0);
    vec3 frostA = vec3(0.0);
    vec2 frostN = vec2(0.0);
    vec3 snowA = vec3(0.0);
    vec2 snowN = vec2(0.0);
    vec3 turfA = vec3(0.0);
    vec2 turfN = vec2(0.0);
    vec3 meadowA = vec3(0.0);
    vec2 meadowN = vec2(0.0);
    vec3 dryA = vec3(0.0);
    vec2 dryN = vec2(0.0);
    for (int t = 0; t < 3; ++t) {
        if (hexW[t] > 0.003) {
            vec2 tapUv = baseUv + hexOff[t];
            float lyr = hexFamilyLayer(0, hexV[t], 0.0);
            layer += hexW[t] * texture(GRASS_SPLAT, vec3(tapUv, lyr)).rgb;
            layerN += hexW[t] *
                      (texture(GRASS_SPLAT_NORMAL, vec3(tapUv, lyr)).rg * 2.0 -
                       1.0);
            if (dryHere) {
                vec3 at = vec3(tapUv * 0.77, steppeLayerOf(hexV[t]));
                dryA += hexW[t] * texture(GRASS_SPLAT, at).rgb;
                dryN += hexW[t] *
                        (texture(GRASS_SPLAT_NORMAL, at).rg * 2.0 - 1.0);
            }
            if (turfHere) {
                vec3 at = vec3(tapUv * 0.71, heathTurfLayerOf(hexV[t]));
                turfA += hexW[t] * texture(GRASS_SPLAT, at).rgb;
                turfN += hexW[t] *
                         (texture(GRASS_SPLAT_NORMAL, at).rg * 2.0 - 1.0);
            }
            if (meadowHere) {
                vec3 at = vec3(tapUv * 0.67, heathMeadowLayerOf(hexV[t]));
                meadowA += hexW[t] * texture(GRASS_SPLAT, at).rgb;
                meadowN += hexW[t] *
                           (texture(GRASS_SPLAT_NORMAL, at).rg * 2.0 - 1.0);
            }
            if (snowHere) {
                vec3 frostAt = vec3(tapUv * 0.83, kFrostGrassLayer);
                frostA += hexW[t] * texture(GRASS_SPLAT, frostAt).rgb;
                frostN += hexW[t] *
                          (texture(GRASS_SPLAT_NORMAL, frostAt).rg * 2.0 -
                           1.0);
                vec3 snowAt = vec3(tapUv * 1.19, 2.0);
                snowA += hexW[t] * texture(GRASS_SPLAT, snowAt).rgb;
                snowN += hexW[t] *
                         (texture(GRASS_SPLAT_NORMAL, snowAt).rg * 2.0 - 1.0);
            }
        }
    }
    GrassGround g;
    g.green = 1.0;
    g.dry = 0.0;
    g.turf = 0.0;
    g.meadow = 0.0;
    g.frost = 0.0;
    g.snow = 0.0;
    // The steppe dry grass is the climate's ground state: it settles
    // first, heath then frost then snow stack above.
    if (dryHere) {
        float dryRelief = relief - 0.5;
        g.dry = smoothstep(0.08, 0.75,
                           s.dryBand * 1.05 - s.dryPatch * 0.45 -
                               dryRelief * 0.3);
        layer = mix(layer, dryA, g.dry);
        g.green *= 1.0 - g.dry;
        layerN = mix(layerN, dryN, g.dry);
    }
    // The subalpine heath settles under the frost, turf then alpine
    // meadow: each a feathered coverage shaped by its own coarser patch
    // instance — the transition grounds emerge in gnawed pools.
    if (turfHere) {
        g.turf = smoothstep(0.08, 0.75,
                            s.turfBand * 1.1 - s.turfPatch * 0.5 -
                                (relief - 0.5) * 0.35);
        layer = mix(layer, turfA, g.turf);
        g.green *= 1.0 - g.turf;
        layerN = mix(layerN, turfN, g.turf);
    }
    if (meadowHere) {
        g.meadow = smoothstep(0.08, 0.75,
                              s.meadowBand * 1.1 - s.meadowPatch * 0.5 -
                                  (relief - 0.5) * 0.35);
        layer = mix(layer, meadowA, g.meadow);
        g.green *= 1.0 - g.meadow;
        layerN = mix(layerN, meadowN, g.meadow);
    }
    // Two-stage snow DEPOSITION over the blended grass: frost settles
    // first, white snow buries it — hollows of the tile relief first,
    // tongues and bays from the fractal patch field. The weight-level
    // snow only takes over ABOVE, once this is fully white.
    if (snowHere) {
        float reliefBias = relief - 0.5;
        g.frost = smoothstep(0.05, 0.6,
                             s.snowBand * 1.15 - s.snowPatch * 0.3 -
                                 reliefBias * 0.55);
        g.snow = smoothstep(0.4, 0.95,
                            s.snowBand * 1.25 - s.snowPatch * 0.5 -
                                reliefBias * 0.8);
        layer = mix(mix(layer, frostA, g.frost), snowA, g.snow);
        g.green *= (1.0 - g.frost) * (1.0 - g.snow);
        layerN = mix(mix(layerN, frostN, g.frost), snowN, g.snow);
    }
    g.albedo = layer;
    g.nxy = layerN;
    return g;
}
