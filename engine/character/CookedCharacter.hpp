#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

// The cooked character base and its morph packs (docs/PERSONNAGES.md §3).
//
// A character is ONE base mesh shared by every body; its shape comes from
// morph targets summed over the base vertices. The base carries more than
// what is drawn: helper geometry (clothes will bind to it) and the joint
// cubes the skeleton is rebuilt from, both moved by the same targets.
//
// Everything is indexed by BASE vertex. The drawn mesh is a second index
// space, the render vertices: a base vertex split once per UV it carries.
// Morphs, skin weights and normals live on base vertices, so a seam in the
// UVs is never a seam in the shape.
//
// Files (little-endian, engine/core/BinaryArchive.hpp):
//   .mchar   magic "MCHR", u32 format version, then the CharacterBase.
//   .mmorph  magic "MMRP", u32 format version, then the MorphPack.
// Headless: plain structs, no dependency on data/ or on the renderer.

namespace character {

constexpr u32 kCookedCharacterFormatVersion = 1;

// A joint end sits at the mean of these base vertices: the eight corners of
// a joint cube, a single vertex, or a pair.
using JointAnchor = vector<u32>;

struct BaseBone {
    str name;
    i32 parent { -1 }; // index into CharacterBase::bones, -1 = root
    JointAnchor head;
    JointAnchor tail;
    f32 roll { 0.0f }; // radians about the head->tail axis, as authored
};

// A run of triangles drawn with one material: "skin", "eyes", "teeth",
// "tongue", "lashes".
struct Section {
    str name;
    u32 firstIndex { 0 };
    u32 indexCount { 0 };
};

// Named set of base vertices, as inclusive [first, last] runs.
struct VertexGroup {
    str name;
    vector<std::pair<u32, u32>> ranges;
};

// One stretch of a macro axis: between `lowest` and `highest` the axis
// value fades the `low` component out and the `high` one in. An empty name
// is a stretch end that drives no target.
struct MacroPart {
    f32 lowest { 0.0f };
    f32 highest { 1.0f };
    str low;
    str high;
};

// A macro slider (gender, age, muscle, weight...), value in [0, 1].
struct MacroAxis {
    str name;
    vector<MacroPart> parts;
};

struct SkinInfluences {
    array<u8, 4> bones { 0, 0, 0, 0 };
    array<f32, 4> weights { 0.0f, 0.0f, 0.0f, 0.0f }; // sum to 1
};

struct CharacterBase {
    vector<Vec3> positions;      // per base vertex, metres
    vector<u32> mirror;          // per base vertex: its left/right twin
    vector<SkinInfluences> skin; // per base vertex
    vector<u32> renderBase;      // per render vertex: its base vertex
    vector<Vec2> renderUv;       // per render vertex
    vector<u32> indices;         // triangles over the render vertices
    vector<Section> sections;
    vector<VertexGroup> groups;
    vector<BaseBone> bones;      // parents before children
    vector<MacroAxis> macroAxes;
    // Components weighted directly rather than by an axis; the weights of
    // the set are normalised to sum to 1.
    vector<str> blendComponents;
};

// One morph target: per-vertex offsets, quantised. An offset is
// `deltas[3 * i + c] * scale` metres. `indices` empty = dense, one offset
// per base vertex in order.
struct MorphTarget {
    str name;
    // Macro targets only: the target's weight is the product of the values
    // of these components. Empty = a detail target, weighted by its slider.
    vector<str> components;
    f32 scale { 0.0f };
    vector<u16> indices;
    vector<i16> deltas;
};

struct MorphPack {
    u32 vertexCount { 0 }; // base vertices the pack was cooked against
    vector<MorphTarget> targets; // sorted by name
};

// Quantises `offsets` (one Vec3 per entry of `vertices`, metres) into a
// target, dropping the offsets no longer than `epsilon` and choosing the
// dense layout when it is the smaller one. `vertices` must be ascending.
MorphTarget makeMorphTarget(str name, std::span<const u32> vertices,
                            std::span<const Vec3> offsets, u32 vertexCount,
                            f32 epsilon = 1.0e-5f);

// A target as MakeHuman writes it and MakeTarget exports it: one line per
// moved vertex, `index dx dy dz`, `#` comments. Offsets are multiplied by
// `unitScale` (MakeHuman works in decimetres: 0.1). nullopt when a line
// cannot be read or names a vertex the base does not have — a target made
// for another topology must not bend this one.
std::optional<MorphTarget> parseTargetText(std::string_view text, str name,
                                           u32 vertexCount,
                                           f32 unitScale = 0.1f);

void encodeCharacterBase(const CharacterBase& base, vector<u8>& out);
std::optional<CharacterBase> decodeCharacterBase(std::span<const u8> bytes);
void encodeMorphPack(const MorphPack& pack, vector<u8>& out);
std::optional<MorphPack> decodeMorphPack(std::span<const u8> bytes);

bool saveCharacterBase(const std::filesystem::path& path,
                       const CharacterBase& base);
std::optional<CharacterBase> loadCharacterBase(
    const std::filesystem::path& path);
bool saveMorphPack(const std::filesystem::path& path, const MorphPack& pack);
std::optional<MorphPack> loadMorphPack(const std::filesystem::path& path);

} // namespace character
