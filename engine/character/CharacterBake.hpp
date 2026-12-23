#pragma once

#include <span>

#include "engine/anim/Anim.hpp"
#include "engine/assets/MeshData.hpp"
#include "engine/character/CookedCharacter.hpp"
#include "engine/character/FittedPart.hpp"

// Turns slider values into one character: an ordinary skinned mesh and the
// rest skeleton that fits it (docs/PERSONNAGES.md §3.3).
//
// The morph targets are summed ONCE, on the CPU, over the base vertices;
// what comes out is drawn and animated like any other skinned mesh. Limb
// proportions are morphs too: the joints are read back from the morphed
// joint cubes, so a longer arm is a longer bone, never a scaled one.
//
// Contract of the baked skeleton, relied on by the retargeting
// (engine/anim/Retarget.hpp): every joint rests with the IDENTITY rotation,
// its axes those of the model. Two characters therefore differ by their
// joint offsets only, and a clip made for one plays on the other.
//
// The character stands on y = 0, at the origin, facing +z.
//
// The eyes get UVs of their own, projected from the front: the centre of
// the texture is where the eye looks, its radius spans the eyeball (the
// base's atlas gives the eyes a corner too small to paint an iris in).

namespace character {

// The sliders of one character. A name absent from a list takes its
// default: 0.5 for an axis, an even share for a blend component, 0 for a
// detail target. Unknown names are ignored.
struct CharacterShape {
    vector<std::pair<str, f32>> axes;    // macro axis -> value in [0, 1]
    vector<std::pair<str, f32>> blend;   // blend component -> share
    vector<std::pair<str, f32>> details; // detail target -> weight in [0, 1]
};

struct BakedCharacter {
    render::SkinnedMeshData mesh;
    vector<Section> sections; // runs of mesh.indices, one material each
    anim::Skeleton skeleton;
    // The morphed base vertices, grounded like the mesh. Clothes fitting
    // and the incremental slider update read them; the drawn mesh does not.
    vector<Vec3> positions;
};

// The value of every macro component for these sliders: a stretch of an
// axis shares 1 between its two ends, the blend components share 1 among
// themselves.
vector<std::pair<str, f32>> macroComponents(const CharacterBase& base,
                                            const CharacterShape& shape);

// The weight of each target of `pack`, in order: the product of its
// components for a macro target, its slider for a detail one.
vector<f32> targetWeights(const CharacterBase& base, const MorphPack& pack,
                          const CharacterShape& shape);

// positions += weight x target.
void applyTarget(const MorphTarget& target, f32 weight,
                 std::span<Vec3> positions);

// A fitted part to bake with the character, and the name of the section
// its triangles form in the baked mesh.
struct BakedPart {
    const FittedPart* part { nullptr };
    str section;
};

// Every pack must have been cooked against `base` (same vertex count);
// one that was not is skipped with an error. Each part is placed on the
// morphed base, skinned by the base vertices it is bound to, and appended
// to the mesh as a section of its own.
BakedCharacter bakeCharacter(const CharacterBase& base,
                             std::span<const MorphPack* const> packs,
                             const CharacterShape& shape,
                             std::span<const BakedPart> parts = {});

} // namespace character
