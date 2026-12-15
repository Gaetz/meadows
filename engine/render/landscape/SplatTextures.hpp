#pragma once

#include "engine/core/Defines.hpp"

namespace render {

// The terrain splat array: layer indices match shaders/splat_layers.glsl
// (the GLSL mirror of this table — change both together).
enum SplatLayer : u32 {
    SplatLayer_Grass = 0,
    SplatLayer_Rock = 1,
    SplatLayer_Snow = 2,
    SplatLayer_Sand = 3,
    SplatLayer_Cliff = 4,
    SplatLayer_Count = 5,
};

constexpr u32 kSplatTileSize = 256; // texels per side, per layer

// Grass-family ground variants (docs/PAYSAGE.md §1.7): the semantic grass
// layer has 4 texture variants zoned by terrain_zones.glsl / grassZoneAt.
// Variant 0 IS the base grass layer; variants 1-3 live as extra array
// layers after the semantic five. The semantic weights never change —
// variants only redirect the grass FETCH.
constexpr u32 kGrassVariantCount = 4;
// Family variants (hex-tiling per family — terrain_zones.glsl
// hexFamilyLayer mirrors this table): rock 5-way (base + 8/9/10/19),
// snow 4-way (base + 11/12/20), sand 4-way (base + 13/14/15), cliff
// 3-way in 24 m PANELS (base + 17/18 — a per-hex-cell pick would
// patchwork a continuous wall; the strata modulation rides on top).
constexpr u32 kRockVariantCount = 5;
constexpr u32 kSnowVariantCount = 4;
constexpr u32 kSandVariantCount = 4;
constexpr u32 kCliffVariantCount = 3;
// Scree (talus at rock feet — terrain_weights.glsl screeFactor): a
// dedicated sand-family layer the hex pick flips to under the scree
// bias, so it blends with sand at its fringe and with grass through
// the ordinary weight falloff.
constexpr u32 kScreeLayer = 16;
// Frost-grass transition (M3): the grass-family layer the hex pick
// flips to under the frost bias near the snow line — the snow-patch
// rule then drops its patches onto already-frosted grass.
constexpr u32 kFrostGrassLayer = 21;
// Subalpine heath: below the snow line two STAGES of transition ground
// DEPOSIT per-pixel over the blended grass, under the frost — the dry
// olive turf first, the weathered alpine meadow above it. Same recipe
// as the frost layer, never a per-vertex flip BETWEEN stages (off-color
// cell decisions paint the hex lattice, docs/PAYSAGE.md §1.7).
// Deliberately NOT harmonized with grass: the color shift IS the
// transition. Inside a stage the hex vertices pick among its members
// (kHeathTurfMember, kHeathMeadowMemberFirst..), cooked anchored on the
// stage's first texture in albedo, ORM and height.
constexpr u32 kHeathMeadowLayer = 22;
constexpr u32 kHeathTurfLayer = 23;
// Steppe dry grass: deposits per-pixel over the green grass as the
// blended biome sandiness rises (temperate -> steppe -> arid) — the
// arid interior's ground state. Same deposition rules as the heath; its
// members (kSteppeMemberFirst..) are picked per hex vertex.
constexpr u32 kSteppeGrassLayer = 24;
// The trodden path's grounds (shaders/pathmap.glsl): packed earth for
// the bare strip and a stony trail ground for its border, deposited per
// pixel from the path map — never a weight of the splat rule.
constexpr u32 kPathDirtLayer = 25;
constexpr u32 kPathStonesLayer = 26;
// The deposit stages' extra members (anchored on 23, 22, 24).
constexpr u32 kHeathTurfMember = 27;
constexpr u32 kHeathMeadowMemberFirst = 28; // 28..29
constexpr u32 kSteppeMemberFirst = 30;      // 30..31
constexpr u32 kSplatArrayLayers = 32;
constexpr u32 grassVariantLayer(u32 variant) {
    return variant == 0 ? SplatLayer_Grass : SplatLayer_Count + variant - 1;
}
constexpr u32 rockVariantLayer(u32 variant) {
    return variant == 0 ? SplatLayer_Rock
                        : (variant == 4 ? 19 : 7 + variant);
}
constexpr u32 snowVariantLayer(u32 variant) {
    return variant == 0 ? SplatLayer_Snow
                        : (variant == 3 ? 20 : 10 + variant);
}
constexpr u32 sandVariantLayer(u32 variant) {
    return variant == 0 ? SplatLayer_Sand : 12 + variant;
}
constexpr u32 cliffVariantLayer(u32 variant) {
    return variant == 0 ? SplatLayer_Cliff : 16 + variant;
}

// The family an array layer belongs to: the inverse of the variant tables
// above plus the deposit layers (scree is sand-family; frost, heath and
// steppe grass-family). Per-family rules (the placeholder materials, the
// grass bake's base colors) read THIS, never the ordinal ranges.
constexpr SplatLayer splatFamilyOf(u32 layer) {
    if (layer < SplatLayer_Count) {
        return static_cast<SplatLayer>(layer);
    }
    if (layer <= 7 || layer == kFrostGrassLayer ||
        layer == kHeathMeadowLayer || layer == kHeathTurfLayer ||
        layer == kSteppeGrassLayer ||
        (layer >= kHeathTurfMember && layer < kSplatArrayLayers)) {
        return SplatLayer_Grass;
    }
    if (layer <= 10 || layer == 19) {
        return SplatLayer_Rock;
    }
    if (layer <= 12 || layer == 20) {
        return SplatLayer_Snow;
    }
    if (layer <= kScreeLayer || layer == kPathDirtLayer ||
        layer == kPathStonesLayer) {
        return SplatLayer_Sand;
    }
    return SplatLayer_Cliff; // 17, 18
}
static_assert(splatFamilyOf(grassVariantLayer(3)) == SplatLayer_Grass);
static_assert(splatFamilyOf(rockVariantLayer(4)) == SplatLayer_Rock);
static_assert(splatFamilyOf(snowVariantLayer(3)) == SplatLayer_Snow);
static_assert(splatFamilyOf(sandVariantLayer(3)) == SplatLayer_Sand);
static_assert(splatFamilyOf(kScreeLayer) == SplatLayer_Sand);
static_assert(splatFamilyOf(cliffVariantLayer(2)) == SplatLayer_Cliff);
static_assert(splatFamilyOf(kSteppeGrassLayer) == SplatLayer_Grass);
static_assert(splatFamilyOf(kPathStonesLayer) == SplatLayer_Sand);

// The grass's ±1% luminance drift alone (mean 1) — the blade root
// bake multiplies it over the ACTIVE material set's per-variant mean
// color (TerrainSystem::grassAlbedoBase), so the meadow keeps its life on
// the cooked set too.
f32 grassBlotch(f32 u, f32 v);

// The grass ground color at tiled uv in [0,1), in DISPLAY space —
// near-uniform (±1% luminance drift). Grass blades inherit it at their
// root so the carpet and the ground share ONE color source (grass.vert
// decodes to linear like the terrain's sRGB sampler).
Vec3 grassAlbedo(f32 u, f32 v);

} // namespace render
