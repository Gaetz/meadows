#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// A mesh that rides the character base: hair, eyebrows, eyelashes, eyeballs,
// and later clothes (docs/PERSONNAGES.md). Each of its vertices is bound to
// three vertices of the base, so the part follows every morph: it is
// re-placed from the morphed base at bake, never morphed itself.
//
// The binding is MakeHuman's (.mhclo): a weighted point on a base triangle
// plus an offset. The offset was measured on the unmorphed base; it is
// scaled, axis by axis, by how much a reference span of the base (the width,
// height and depth of the head, for hair) has grown or shrunk.
//
// File (little-endian): magic "MFIT", u32 format version, the FittedPart.
// Headless: plain structs, no dependency on data/ or on the renderer.

namespace character {

constexpr u32 kFittedPartFormatVersion = 1;

struct FittedVertex {
    array<u32, 3> base { 0, 0, 0 };          // base vertices
    array<f32, 3> weights { 1.0f, 0.0f, 0.0f }; // sum to 1
    Vec3 offset { 0.0f };                     // metres, at the reference span
};

// One axis of the offset scale: the distance between two base vertices
// along that axis, and what it measured when the part was bound. A null
// reference leaves the axis unscaled.
struct ScaleSpan {
    u32 from { 0 };
    u32 to { 0 };
    f32 reference { 0.0f }; // metres
};

struct FittedPart {
    vector<FittedVertex> vertices;
    array<ScaleSpan, 3> scale {};
    // The drawn mesh: a part vertex split once per UV it carries.
    vector<u32> renderVertex; // per render vertex: its part vertex
    vector<Vec2> renderUv;
    vector<u32> indices;      // triangles over the render vertices
    // Base vertices the part covers, as inclusive runs: what a garment
    // hides of the body. Carried for the clothes work; not applied yet.
    vector<std::pair<u32, u32>> hidden;
};

// The part's vertices placed on a (morphed) base. `out` is resized to the
// part's vertex count; a binding naming a vertex the base lacks stays at
// the origin.
void fitPart(const FittedPart& part, std::span<const Vec3> basePositions,
             vector<Vec3>& out);

// MakeHuman's binding and mesh as text -> a part. `mhclo` is the .mhclo,
// `obj` the Wavefront file it names. Lengths are multiplied by `unitScale`
// (MakeHuman works in decimetres: 0.1). nullopt when the two disagree on
// the vertex count, or a line cannot be read.
std::optional<FittedPart> parseFittedPart(std::string_view mhclo,
                                          std::string_view obj,
                                          f32 unitScale = 0.1f);

void encodeFittedPart(const FittedPart& part, vector<u8>& out);
// `baseVertexCount`: bindings past it are refused (a part bound to another
// base). 0 = unchecked.
std::optional<FittedPart> decodeFittedPart(std::span<const u8> bytes,
                                           u32 baseVertexCount = 0);
bool saveFittedPart(const std::filesystem::path& path, const FittedPart& part);
std::optional<FittedPart> loadFittedPart(const std::filesystem::path& path,
                                         u32 baseVertexCount = 0);

} // namespace character
