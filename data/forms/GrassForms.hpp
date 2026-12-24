#pragma once

#include "data/forms/Form.hpp"

namespace data {

class FormTypeRegistry;

// One plant of the meadows (render::GrassSpeciesParams; docs/PAYSAGE.md
// §1.7). Sixteen at most grow in a game; the ones past that are left out,
// with a warning.
struct GrassSpeciesForm : Form {
    i32 order { 0 };      // rank in the table, then the editorId's
    bool turf { false };  // the short sward between the tall patches
    // The tuft, in metres.
    f32 height { 0.45f };
    f32 heightVariety { 0.3f };
    f32 halfWidth { 0.0025f };
    f32 spread { 0.13f };
    f32 lean { 0.9f };
    f32 stiffness { 0.2f };
    f32 roundness { 0.0f };
    // Multipliers of the ground's colour at the foot and at the tip, then a
    // colour of its own (linear) and how much of it shows.
    Vec3 base { 1.0f };
    Vec3 tip { 1.0f };
    Vec3 colour { 0.3f, 0.35f, 0.12f };
    f32 own { 0.0f };
    f32 dead { 0.05f };
    str head; // "", "Ear", "Plume", "Flower", "Cattail"
    f32 headShare { 0.0f };
    f32 headSize { 0.05f };
    Vec3 headColour { 0.5f };
    Vec3 headHeart { 0.5f };
    // Habitat, lowest and highest: BiomeForm's temperature and wetness, the
    // forest over the spot (0 open .. 1 wood), metres above the snow line.
    f32 abundance { 1.0f };
    f32 patch { 9.0f };
    Vec2 temperature { -2.0f, 2.0f };
    Vec2 wetness { -1.0f, 2.0f };
    Vec2 forest { -1.0f, 9.0f };
    Vec2 altitude { -9000.0f, 9000.0f };

    REFLECT_BEGIN(GrassSpeciesForm, Form)
        REFLECT_FIELD(order)
        REFLECT_FIELD(turf)
        REFLECT_FIELD_RANGE(height, 0.01f, 2.5f, 3)
        REFLECT_FIELD_RANGE(heightVariety, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(halfWidth, 0.0005f, 0.03f, 4)
        REFLECT_FIELD_RANGE(spread, 0.02f, 0.4f, 2)
        REFLECT_FIELD_RANGE(lean, 0.0f, 2.0f, 2)
        REFLECT_FIELD_RANGE(stiffness, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(roundness, 0.0f, 1.0f, 2)
        REFLECT_FIELD(base)
        REFLECT_FIELD(tip)
        REFLECT_FIELD(colour)
        REFLECT_FIELD_RANGE(own, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(dead, 0.0f, 1.0f, 2)
        REFLECT_FIELD(head)
        REFLECT_FIELD_RANGE(headShare, 0.0f, 1.0f, 2)
        REFLECT_FIELD_RANGE(headSize, 0.0f, 0.4f, 3)
        REFLECT_FIELD(headColour)
        REFLECT_FIELD(headHeart)
        REFLECT_FIELD_RANGE(abundance, 0.0f, 4.0f, 2)
        REFLECT_FIELD_RANGE(patch, 1.0f, 60.0f, 1)
        REFLECT_FIELD(temperature)
        REFLECT_FIELD(wetness)
        REFLECT_FIELD(forest)
        REFLECT_FIELD(altitude)
    REFLECT_END()
};

void registerGrassFormTypes(FormTypeRegistry& registry);

} // namespace data
