// What settles on the ledges of a generated rock: the snow the ground
// around it carries, soil and moss below it. Include after
// terrain_weights.glsl (borderWander, snowPatch01), prop_triplanar.glsl
// (the uMatter push) and the uTerrainShade0 / uTerrainShade1 samplers.
//
// `geoN` is the mesh normal (where matter can lie), `shadeN` the
// material's (softened under a deposit), `height` the stone's relief:
// hollows fill first.
// What a face of many metres carries beyond its photo, which repeats
// every few metres: patches of lighter and darker stone, strata along
// the beds, and the streaks water leaves running down a wall. All three
// are fields of the world, so they run on across the joints between
// blocks. `height` is the stone's relief: seams and stains settle in
// its hollows.
vec3 rockFace(vec3 albedo, vec3 geoN, vec3 worldPos, float height) {
    float wall = 1.0 - smoothstep(0.45, 0.8, geoN.y);

    // Patches, tens of metres across, read in the three axes.
    float patchy =
        snowPatch01(worldPos.xz * 0.9 + worldPos.y * vec2(0.7, 0.45) + 71.0);
    float warm = wanderValue01(worldPos.xz * (1.0 / 31.0) +
                               worldPos.y * (1.0 / 19.0) + 5.0);
    vec3 patches = vec3(0.70 + 0.60 * patchy) *
                   mix(vec3(0.95, 1.0, 1.06), vec3(1.07, 1.0, 0.90), warm);
    albedo *= mix(vec3(1.0), patches, uMatter4.y);

    // Strata: beds that roll a little, each of its own tone, a dark seam
    // where two meet. Evenly thick, they read as lined paper from afar: a
    // bed swells and thins several times over up the wall, some seams are
    // deep and others hardly there, and none runs unbroken along the face.
    float bedY = worldPos.y + dot(worldPos.xz, vec2(0.05, 0.03)) +
                 (wanderValue01(worldPos.xz * (1.0 / 23.0)) - 0.5) * 3.0;
    float bed = bedY * (1.0 / 4.4);
    bed += wanderValue01(vec2(bed * 0.21, 5.0)) * 3.2 +
           wanderValue01(vec2(bed * 0.83, 9.0)) * 0.9;
    float bedId = floor(bed);
    float inBed = bed - bedId;
    float tone = wanderLattice(int(bedId), 7);
    float seam = 1.0 - smoothstep(0.0, 0.07, min(inBed, 1.0 - inBed) +
                                                 (height - 0.5) * 0.06);
    float strata = uMatter4.z * wall;
    float deep = wanderLattice(int(bedId + (inBed > 0.5 ? 1.0 : 0.0)), 19);
    float runs = wanderValue01(worldPos.xz * (1.0 / 13.0) +
                               vec2(bedId * 7.3, bedId * 3.1));
    seam *= deep * deep * smoothstep(0.25, 0.6, runs);
    albedo *= mix(1.0, 0.74 + 0.52 * tone, strata);
    albedo *= 1.0 - seam * 0.6 * strata;

    // Streaks: narrow across the face, long down it. Read along x on a
    // face turned to z and along z on one turned to x.
    float along = mix(worldPos.z, worldPos.x,
                      abs(geoN.z) / (abs(geoN.x) + abs(geoN.z) + 1.0e-4));
    float run = wanderValue01(vec2(along * 0.5, worldPos.y * 0.05) + 11.0) *
                (0.55 + 0.45 * wanderValue01(vec2(along * 0.13,
                                                  worldPos.y * 0.04) + 3.0));
    float streaks = uMatter4.x * wall;
    float dark = smoothstep(0.42, 0.75, run + (0.5 - height) * 0.15);
    float pale = smoothstep(0.80, 0.97,
                            wanderValue01(vec2(along * 0.4,
                                               worldPos.y * 0.05) + 47.0));
    albedo *= 1.0 - dark * 0.5 * streaks;
    albedo = mix(albedo, albedo * 1.35 + vec3(0.02), pale * 0.6 * streaks);
    return albedo;
}

// Where a masoned cliff meets its ground. The draw binds the ground's
// heights around the mesh at uPropNormal (which no generated rock reads
// otherwise): one texel a metre, centred on the mesh's origin, in its
// own frame. x = how near the ground lies (1 on it, 0 a band away, the
// edge frayed), y = how gentle that ground is, z = the distance (m);
// `groundN` is that ground's normal, in the world.
vec3 groundContact(vec3 worldPos, float height, out vec3 groundN) {
    float size = float(textureSize(uPropNormal, 0).x);
    float texel = 1.0 / size;
    vec2 uv = vObjPos.xz * texel + 0.5;
    float h = texture(uPropNormal, uv).r;
    float hx = texture(uPropNormal, uv + vec2(texel, 0.0)).r -
               texture(uPropNormal, uv - vec2(texel, 0.0)).r;
    float hz = texture(uPropNormal, uv + vec2(0.0, texel)).r -
               texture(uPropNormal, uv - vec2(0.0, texel)).r;
    float ny = 2.0 * inversesqrt(hx * hx + hz * hz + 4.0);
    float yaw = barkYaw(vObjPos.w);
    vec2 slopeXz = vec2(-hx, -hz) * (0.5 * ny);
    groundN = vec3(slopeXz.x * cos(yaw) - slopeXz.y * sin(yaw), ny,
                   slopeXz.x * sin(yaw) + slopeXz.y * cos(yaw));
    // The distance to the ground's plane, not the height above it: on a
    // wall the two differ by metres.
    float clear = (vObjPos.y - h) * ny;
    float fray = snowPatch01(worldPos.xz * 2.3 + worldPos.y * 1.9 + 23.0);
    float near = 1.0 - smoothstep(0.0, uMatter4.w,
                                  clear + (fray - 0.5) * uMatter4.w * 0.9 +
                                      (height - 0.5) * 0.4);
    return vec3(near, smoothstep(0.55, 0.8, ny), clear);
}

vec3 rockDeposits(vec3 albedo, inout vec3 shadeN, vec3 geoN, vec3 worldPos,
                  float height) {
    // Where the stone meets the ground it GIVES WAY to it: the last
    // few decimetres are not drawn, along a line the stone's own relief
    // and a patch field fray, and the ground behind shows there with
    // its real grass. Nothing of the ground is painted up the face (a
    // ground texture laid from above runs in streaks down a wall).
    // Above that line a short band takes the ground's colour and its
    // normal, so the light does not break at the meeting.
    vec3 touch = vec3(0.0, 0.0, 1.0e3);
    vec3 groundN = geoN;
    if (uMatter4.w > 0.0) {
        touch = groundContact(worldPos, height, groundN);
        float bite = snowPatch01(worldPos.xz * 5.1 + worldPos.y * 3.7 + 9.0);
        // Only a face that STANDS on the ground gives way: one that lies
        // along it (a top or a back flush with the turf) is the
        // block's skin there, and a hole in it shows the inside.
        float stands = 1.0 - smoothstep(0.35, 0.7, dot(geoN, groundN));
        float gone = uMatter4.w * mix(0.25, 0.6, touch.y) * stands *
                     (0.35 * bite + 0.65 * (1.0 - height));
#ifndef PROP_SOLID
        if (touch.z < gone) {
            discard;
        }
#endif
    }
    // The ground's own grass comes up only over a face that lies nearly as
    // the ground does: laid from above it would run in streaks down one
    // that stands. There soil is splashed up instead, and thins out.
    float lying = smoothstep(0.55, 0.85, dot(geoN, groundN));
    float splash = touch.x * touch.y * (1.0 - lying);
    float meet = touch.x * touch.y * lying;
    float lie = geoN.y + (0.5 - height) * 0.3;
    // A step between two stones of a wall is too narrow for soil and turf
    // (rock/Solid.hpp, kBareBlue).
    float holds = smoothstep(0.35, 0.6, vColor.b / max(vColor.r, 1.0e-3));
    float settled = smoothstep(uMatter.w, uMatter.w + 0.18, lie) * uMatter.z *
                    mix(0.35, 1.0, holds);

    vec2 suv = (worldPos.xz - uTerrainShadeMapInfo.xy) *
                   uTerrainShadeMapInfo.z +
               0.5;
    bool shadeValid = uTerrainShadeMapInfo.w > 0.5 &&
                      all(greaterThan(suv, vec2(0.0))) &&
                      all(lessThan(suv, vec2(1.0)));
    vec4 shade = shadeValid ? texture(uTerrainShade0, suv)
                            : vec4(1.0, 1.0, 1.0, 0.0);

    // A stone of the ground itself (a masoned cliff) takes the region's
    // tint as the ground does, at the ground's own strength.
    albedo *= mix(vec3(1.0), mix(vec3(1.0), shade.rgb, uSplatDetailInfo.y),
                  uMatter2.w);
    if (uMatter4.x + uMatter4.y + uMatter4.z > 0.0) {
        albedo = rockFace(albedo, geoN, worldPos, height);
    }

    // The ground's own snow rule (terrain.frag: the deposition band, its
    // patch field, then the weight-level snow above), so a rock whitens
    // where the ground under it does. Snow holds on steeper faces than
    // soil.
    float snowOffset =
        shadeValid ? (texture(uTerrainShade1, suv).g * 255.0 - 128.0) * 8.0
                   : 0.0;
    float snowLine = uTerrainInfo.y + snowOffset;
    float level =
        worldPos.y + borderWander(worldPos.xz * uTerrainInfo.z * 0.06) * 26.0;
    float band = smoothstep(snowLine - 90.0, snowLine + 60.0, level);
    float frost = 0.0;
    float snow = 0.0;
    if (band > 0.001) {
        float patchField = snowPatch01(worldPos.xz);
        float relief = height - 0.5;
        frost = smoothstep(0.05, 0.6,
                           band * 1.15 - patchField * 0.3 - relief * 0.55);
        snow = max(smoothstep(0.4, 0.95,
                              band * 1.25 - patchField * 0.5 - relief * 0.8),
                   smoothstep(snowLine - 20.0, snowLine + 80.0, level)) *
               smoothstep(uMatter.w - 0.25, uMatter.w - 0.05, lie) *
               uMatter2.x;
    }

    // Soil in patches, mossier where the ground is wet, in the region's
    // tint; it gives way as the frost comes.
    const vec3 kSoil = vec3(0.060, 0.048, 0.034); // hand-tuned
    const vec3 kMoss = vec3(0.040, 0.058, 0.022); // hand-tuned
    vec3 ground = mix(kSoil, kMoss, clamp(uMatter2.y + shade.a, 0.0, 1.0)) *
                  mix(vec3(1.0), shade.rgb, 0.5);
    float patchy = snowPatch01(worldPos.xz * 6.0 + 17.0);
    float soil = settled *
                 smoothstep(0.40, 0.70, patchy * 0.8 + settled * 0.35) *
                 (1.0 - frost);
    albedo = mix(albedo, ground, soil * (1.0 - snow));
    albedo = mix(albedo, ground * mix(0.8, 1.3, height),
                 splash * (0.35 + 0.45 * smoothstep(0.35, 0.7, patchy)) *
                     (1.0 - snow));
    // Against steep ground (the side of a block, a face in the wall) the
    // meeting is a crease: damp, dark, mossy in places. Any meeting ends
    // in a line of shade.
    float crease = touch.x * (1.0 - touch.y);
    albedo *= 1.0 - crease * 0.4;
    albedo = mix(albedo, kMoss * mix(vec3(1.0), shade.rgb, 0.5) * 1.5,
                 crease * smoothstep(0.35, 0.7, patchy) * 0.5 * (1.0 - snow));
    albedo *= mix(0.6, 1.0, smoothstep(0.0, 0.3, touch.z));
    // Turf on the flat tops of a masoned cliff: the meadow above carries
    // on over the blocks, in the ground's own grass and region tint.
    // Worn, in patches over the soil: a ledge is no lawn.
    // Its edge wanders down the rounded shoulder of a block (a finer
    // field, read in the three axes so it also varies down a face). Only
    // what lies nearly flat holds it: on leaning fronts it drew every block
    // out in green.
    const vec3 kTurf = vec3(0.052, 0.078, 0.021); // hand-tuned
    float fray = snowPatch01(worldPos.xz * 2.3 + worldPos.y * 1.9 + 41.0);
    float turf = uMatter3.w * holds *
                 smoothstep(0.66, 0.94, lie + (fray - 0.5) * 0.35) *
                 (0.45 + 0.55 * smoothstep(0.30, 0.62, patchy)) *
                 (1.0 - frost);
    vec3 regionTint = mix(vec3(1.0), shade.rgb, uSplatDetailInfo.y);
    vec3 turfColour =
        mix(ground, kTurf, 0.75) * regionTint * mix(0.7, 1.3, height);
    vec3 turfN = geoN;
    float grassShare = 0.0;
    if (uMatter.x > 1.5 && max(turf, meet) > 0.003) {
        // The ground's own grass, read as the ground reads it: the same
        // lattice, the same stages of the climate, the same tint. Laid
        // from above, as on the ground.
        ivec2 hexV[3];
        vec2 hexOff[3];
        vec3 hexW;
        int hexDom;
        grassLattice(worldPos.xz, distance(worldPos, uCameraPos.xyz), hexV,
                     hexOff, hexW, hexDom);
        float sandiness = shadeValid ? texture(uTerrainShade1, suv).b : 0.0;
        GrassGround grass =
            grassGround(worldPos.xz * uTerrainInfo.z, hexV, hexOff, hexW, 0.5,
                        grassStages(worldPos.xz, level, snowLine, sandiness));
        turfColour = grass.albedo * regionTint;
        vec3 T = normalize(vec3(1.0, 0.0, 0.0) - geoN * geoN.x);
        vec3 B = cross(T, geoN);
        turfN = normalize(
            T * grass.nxy.x + B * grass.nxy.y +
            geoN * sqrt(max(1.0 - dot(grass.nxy, grass.nxy), 0.0)));
        grassShare = turf * (1.0 - snow);
    }
    albedo = mix(albedo, turfColour, max(turf, meet * 0.85) * (1.0 - snow));
    soil = max(soil, turf);
    // Hand-tuned to the ground's snow layer; the stone's relief still
    // reads through it.
    albedo = mix(albedo, vec3(0.74, 0.77, 0.82) * mix(0.86, 1.0, height),
                 snow);
    shadeN = normalize(mix(shadeN, geoN, max(soil, snow) * uMatter2.z));
    shadeN = normalize(mix(shadeN, turfN, grassShare));
    shadeN = normalize(mix(shadeN, groundN, meet * 0.75));
    return albedo;
}
