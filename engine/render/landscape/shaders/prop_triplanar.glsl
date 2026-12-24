// Triplanar MATTER of the flagged prop vertices (prop_encoding.glsl,
// hasBark): the bark of the procedural wood and the stone of the generated
// rocks share this one path — no mesh uv, the relief lives in the material
// (parallax + packed normal-height). Include after the prop varyings
// (vObjPos, vObjNormal, vWorldPos, vColor) and the uBark / uBarkNrm
// samplers. The push mirrors VegetationSystem.cpp BarkPush field for
// field.

MEADOWS_PUSH_CONSTANTS(BarkPush) {
    vec4 uBarkTintTile; // rgb = tint multiplier, w = tiles per meter
    // x = lattice cell (uv), y = seam sharpness, z = projection tilt
    // about the object's x axis (rad), w = band turn of the side planes
    // (rad).
    vec4 uBarkHex;
    // x = 1 on stone (0 = wood), 2 on stone whose turf is the ground's
    // own grass (prop_rock.glsl), y = parallax amplitude (uv units),
    // z = deposit strength, w = the upward slope a deposit starts at.
    vec4 uMatter;
    // Stone deposits: x = snow, y = moss share of the soil, z = how far
    // the deposit softens the stone's relief, w = the share of the
    // ground's region tint the stone takes.
    vec4 uMatter2;
    // The FORM of a rock face, read from the same normal-height map many
    // times larger: x = its scale (tiles of form per tile of grain,
    // 0 = none), y = how far it turns the normal, z = how far its
    // hollows darken; w = turf on the flat tops (prop_rock.glsl).
    vec4 uMatter3;
    // What a face of many metres carries beyond its photo
    // (prop_rock.glsl, rockFace): x = streaks run down it, y = patches
    // of lighter and darker stone, z = strata along its beds; w = the
    // width (m) of the band where it meets the ground, 0 = the draw
    // carries no ground map (groundContact).
    vec4 uMatter4;
};

// Hex-tiling for the bark planes (Heitz-Neyret, the terrain_zones
// pattern): a triangle lattice assigns each vertex a random uv offset;
// the two dominant barycentric weights (pow-sharpened, smallest vertex
// dropped) blend the taps. Repeats stop aligning along the trunk while
// each patch keeps whole features (the knots stay knots).

vec2 hexBarkOffset(ivec2 v) {
    uint h = uint(v.x) * 0x9e3779b9u ^ uint(v.y) * 0x85ebca6bu;
    h *= 0x27d4eb2du;
    h ^= h >> 15u;
    return vec2(float(h & 0xffffu), float((h >> 16u) & 0xffffu)) /
           65536.0;
}

void hexBark(vec2 uv, out vec2 offA, out vec2 offB, out vec2 w) {
    vec2 q = uv / max(uBarkHex.x, 0.05);
    vec2 s = vec2(q.x - q.y * 0.57735027, q.y * 1.15470054);
    ivec2 base = ivec2(floor(s));
    vec2 f = s - vec2(base);
    ivec2 v0, v1, v2;
    vec3 b;
    if (f.x + f.y < 1.0) {
        v0 = base;
        v1 = base + ivec2(1, 0);
        v2 = base + ivec2(0, 1);
        b = vec3(1.0 - f.x - f.y, f.x, f.y);
    } else {
        v0 = base + ivec2(1, 1);
        v1 = base + ivec2(0, 1);
        v2 = base + ivec2(1, 0);
        b = vec3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y);
    }
    b = pow(b, vec3(uBarkHex.y));
    if (b.x <= b.y && b.x <= b.z) {
        w = vec2(b.y, b.z);
        offA = hexBarkOffset(v1);
        offB = hexBarkOffset(v2);
    } else if (b.y <= b.z) {
        w = vec2(b.x, b.z);
        offA = hexBarkOffset(v0);
        offB = hexBarkOffset(v2);
    } else {
        w = vec2(b.x, b.y);
        offA = hexBarkOffset(v0);
        offB = hexBarkOffset(v1);
    }
    w /= (w.x + w.y);
}

// The normal-height map over the lattice, for a plane of weight `share`: a
// plane the surface does not face is worth no fetch.
vec4 formTap(vec2 uv, vec2 dx, vec2 dy, float share) {
    if (share < 0.02) {
        return vec4(0.5, 0.5, 1.0, 0.5);
    }
    vec2 offA, offB, w;
    hexBark(uv, offA, offB, w);
    vec4 tap = textureGrad(uBarkNrm, uv + offA, dx, dy) * w.x;
    return w.y < 0.03 ? tap / w.x
                      : tap + textureGrad(uBarkNrm, uv + offB, dx, dy) * w.y;
}

// Shades one fragment of flagged matter: replaces the base colour and the
// shading normal, returns the material's height (0..1, 0.5 = the surface
// level) for the screen-space relief and the deposits.
//
// Triplanar over the object-space position — no seams on bent branches.
// Parallax bump-offset shifts the taps along the view, the packed normal
// map perturbs the shading normal (whiteout blend), and the vertex colour
// keeps carrying the baked occlusion.
float triplanarMatter(inout vec3 baseColor, inout vec3 shadeN) {
    float yaw = barkYaw(vObjPos.w);
    float yc = cos(yaw);
    float ys = sin(yaw);
    // The projection frame: the object frame turned about x by the
    // slot's tilt, so a rock's planes follow its dipping beds (zero
    // for wood: the object frame itself).
    float tc = cos(uBarkHex.z);
    float ts = sin(uBarkHex.z);
    vec3 ppos = vec3(vObjPos.x, vObjPos.y * tc + vObjPos.z * ts,
                     -vObjPos.y * ts + vObjPos.z * tc);
    vec3 onrm = normalize(vObjNormal);
    onrm = vec3(onrm.x, onrm.y * tc + onrm.z * ts,
                -onrm.y * ts + onrm.z * tc);
    // The side planes' uv turned by the material's band angle, so a
    // photo's strata lie along the beds.
    float bc = cos(uBarkHex.w);
    float bs = sin(uBarkHex.w);
    mat2 band = mat2(bc, bs, -bs, bc);
    mat2 bandBack = transpose(band);
    vec3 an = abs(onrm) + 1.0e-5;
    vec3 bw = an / (an.x + an.y + an.z);
    if (uMatter.x > 0.5) {
        // Stone has flat faces, many of them askew: a plane the face hardly
        // looks at lays its photo there drawn out several times over, and
        // in plain proportion it still showed as streaks. The nearest plane
        // takes the face; one worth nothing is not read.
        bw = bw * bw;
        bw = bw * bw;
        bw /= bw.x + bw.y + bw.z;
        bw = max(bw - 0.02, 0.0);
        bw /= bw.x + bw.y + bw.z;
    }
    // Too-fine tilings mip the displacement to mid-gray and the
    // SSDM warp flattens — boulder-scale features are what read.
    float barkTile = uBarkTintTile.w; // tiles per meter
    vec2 uvx = band * (ppos.zy * barkTile);
    vec2 uvy = ppos.xz * barkTile;
    vec2 uvz = band * (ppos.xy * barkTile);
    // View in OBJECT space (inverse of the vertex yaw rotation).
    vec3 vw = normalize(uCameraPos.xyz - vWorldPos);
    vec3 vo = vec3(vw.x * yc + vw.z * ys, vw.y,
                   -vw.x * ys + vw.z * yc);
    vo = vec3(vo.x, vo.y * tc + vo.z * ts, -vo.y * ts + vo.z * tc);
    // Hex lattice per plane, from the UNSHIFTED uv (the parallax
    // below never crawls the seams); explicit gradients of the base
    // uv keep the mips honest across the per-hex offset jumps. The
    // blended height stays a continuous field, so the SSDM relief
    // sees no seam.
    vec2 xoA, xoB, xw;
    vec2 yoA, yoB, yw;
    vec2 zoA, zoB, zw;
    hexBark(uvx, xoA, xoB, xw);
    hexBark(uvy, yoA, yoB, yw);
    hexBark(uvz, zoA, zoB, zw);
    float mipScale = exp2(uAaInfo.z);
    vec2 gxx = dFdx(uvx) * mipScale, gxy = dFdy(uvx) * mipScale;
    vec2 gyx = dFdx(uvy) * mipScale, gyy = dFdy(uvy) * mipScale;
    vec2 gzx = dFdx(uvz) * mipScale, gzy = dFdy(uvz) * mipScale;
    // Normal-height taps (unshifted): the height drives the offset,
    // the normals perturb through per-plane axis frames.
    vec4 nhx = vec4(0.5, 0.5, 1.0, 0.5);
    vec4 nhy = nhx;
    vec4 nhz = nhx;
    if (bw.x > 0.0) {
        nhx = textureGrad(uBarkNrm, uvx + xoA, gxx, gxy) * xw.x +
              textureGrad(uBarkNrm, uvx + xoB, gxx, gxy) * xw.y;
    }
    if (bw.y > 0.0) {
        nhy = textureGrad(uBarkNrm, uvy + yoA, gyx, gyy) * yw.x +
              textureGrad(uBarkNrm, uvy + yoB, gyx, gyy) * yw.y;
    }
    if (bw.z > 0.0) {
        nhz = textureGrad(uBarkNrm, uvz + zoA, gzx, gzy) * zw.x +
              textureGrad(uBarkNrm, uvz + zoB, gzx, gzy) * zw.y;
    }
    float height =
        nhx.a * bw.x + nhy.a * bw.y + nhz.a * bw.z;
    float sink = (height - 0.5) * uMatter.y;
    uvx += band * (vec2(vo.z, vo.y) / max(abs(vo.x), 0.35) * sink);
    uvy += vec2(vo.x, vo.z) / max(abs(vo.y), 0.35) * sink;
    uvz += band * (vec2(vo.x, vo.y) / max(abs(vo.z), 0.35) * sink);
    vec3 bark = vec3(0.0);
    if (bw.x > 0.0) {
        bark += (textureGrad(uBark, uvx + xoA, gxx, gxy).rgb * xw.x +
                 textureGrad(uBark, uvx + xoB, gxx, gxy).rgb * xw.y) * bw.x;
    }
    if (bw.y > 0.0) {
        bark += (textureGrad(uBark, uvy + yoA, gyx, gyy).rgb * yw.x +
                 textureGrad(uBark, uvy + yoB, gyx, gyy).rgb * yw.y) * bw.y;
    }
    if (bw.z > 0.0) {
        bark += (textureGrad(uBark, uvz + zoA, gzx, gzy).rgb * zw.x +
                 textureGrad(uBark, uvz + zoB, gzx, gzy).rgb * zw.y) * bw.z;
    }
    // LUMINANCE-only vertex modulation: the baked AO and vertical
    // gradient survive, but the texture keeps its OWN hue — the
    // generators' dark-brown wood color must not re-tint the bark
    // texture sets.
    // Stone: the generator's vertex colours are near white (a tint
    // per block times the baked occlusion) and multiply as they are.
    float vLuma = dot(vColor, vec3(0.299, 0.587, 0.114));
    float vertexShade =
        uMatter.x > 0.5 ? vLuma : min(vLuma * 2.6, 1.4);
    baseColor = bark * uBarkTintTile.rgb * vertexShade;
    // The form: breaks and hollows of several metres over a face the
    // mesh leaves flat, over the same lattice as the grain: a wall holds
    // dozens of its tiles, and showed them.
    vec3 formN = vec3(0.0);
    if (uMatter3.x > 0.0) {
        float ratio = uMatter3.x;
        float formTile = barkTile * ratio;
        const vec2 kFormShift = vec2(0.37, 0.61);
        vec4 fhx = formTap(band * (ppos.zy * formTile) + kFormShift,
                           gxx * ratio, gxy * ratio, bw.x);
        vec4 fhy = formTap(ppos.xz * formTile + kFormShift, gyx * ratio,
                           gyy * ratio, bw.y);
        vec4 fhz = formTap(band * (ppos.xy * formTile) + kFormShift,
                           gzx * ratio, gzy * ratio, bw.z);
        vec2 fx = bandBack * (fhx.xy * 2.0 - 1.0);
        vec2 fy = fhy.xy * 2.0 - 1.0;
        vec2 fz = bandBack * (fhz.xy * 2.0 - 1.0);
        formN = (vec3(0.0, fx.y, fx.x) * bw.x + vec3(fy.x, 0.0, fy.y) * bw.y +
                 vec3(fz.x, fz.y, 0.0) * bw.z) *
                uMatter3.y;
        float formH = fhx.a * bw.x + fhy.a * bw.y + fhz.a * bw.z;
        baseColor *= max(1.0 + (formH - 0.5) * 2.0 * uMatter3.z, 0.2);
    }
    // Triplanar normal blend (axis frames per plane), rotated back
    // to world by the instance yaw.
    vec3 tnx = nhx.xyz * 2.0 - 1.0;
    vec3 tny = nhy.xyz * 2.0 - 1.0;
    vec3 tnz = nhz.xyz * 2.0 - 1.0;
    tnx.xy = bandBack * tnx.xy;
    tnz.xy = bandBack * tnz.xy;
    vec3 nObj = normalize(
        vec3(tnx.z * sign(onrm.x), tnx.y, tnx.x) * bw.x +
        vec3(tny.x, tny.z * sign(onrm.y), tny.y) * bw.y +
        vec3(tnz.x, tnz.y, tnz.z * sign(onrm.z)) * bw.z +
        formN + onrm * 1.5);
    nObj = vec3(nObj.x, nObj.y * tc - nObj.z * ts,
                nObj.y * ts + nObj.z * tc);
    shadeN = normalize(vec3(nObj.x * yc - nObj.z * ys, nObj.y,
                            nObj.x * ys + nObj.z * yc));
    return height;
}
