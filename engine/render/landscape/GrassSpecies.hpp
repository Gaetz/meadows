#pragma once

#include "engine/core/Defines.hpp"

#include <glm/glm.hpp>

namespace render {

// What grows in a meadow. A species is DATA on one tuft geometry
// (GrassSystem): how its blades stand, what colour they take, what they bear
// at the tip, and the climate it lives in. Its record is GrassSpeciesForm
// (base/grass.toml); a mod adds one or moves its habitat.
enum class GrassHead : u8 {
    None = 0,
    Ear = 1,     // a tight spike
    Plume = 2,   // a loose, drooping panicle
    Flower = 3,  // petals around a heart
    Cattail = 4, // a dense brown cylinder
};

// Tall grass gathers in patches; turf is the short sward between them, the
// ground's own skin seen near.
enum class GrassTier : u8 { Tall = 0, Turf = 1 };

// Where a value is at home: 1 between lo and hi, falling to 0 over a margin.
struct GrassRange {
    f32 lo { -1.0e6f };
    f32 hi { 1.0e6f };
    f32 fit(f32 value, f32 margin) const {
        return glm::smoothstep(lo - margin, lo, value) *
               (1.0f - glm::smoothstep(hi, hi + margin, value));
    }
};

struct GrassSpeciesParams {
    GrassTier tier { GrassTier::Tall };
    // The tuft, in metres.
    f32 height { 0.45f };
    f32 heightVariety { 0.3f };   // share of it that varies from tuft to tuft
    f32 halfWidth { 0.0025f };    // of a blade
    f32 spread { 0.13f };         // radius the blades stand in
    f32 lean { 0.9f };            // how far a tip bends over (rad)
    f32 stiffness { 0.2f };       // 0 = the wind has it, 1 = it stands
    f32 roundness { 0.0f };       // 0 = a pointed blade, 1 = a leaf
    // Colour: the ground's own under it, shifted; `own` of it its own.
    Vec3 base { 1.0f };
    Vec3 tip { 1.0f };
    Vec3 colour { 0.3f, 0.35f, 0.12f }; // linear
    f32 own { 0.0f };
    f32 dead { 0.05f }; // share of straw blades
    GrassHead head { GrassHead::None };
    f32 headShare { 0.0f }; // of the tufts
    f32 headSize { 0.05f };
    Vec3 headColour { 0.5f };
    Vec3 headHeart { 0.5f };
    // Habitat: the biome's climate, the forest over it, the height against
    // the snow line (m).
    f32 abundance { 1.0f };
    f32 patch { 9.0f }; // size of its colonies (m)
    GrassRange temperature;
    GrassRange wetness;
    GrassRange forest;
    GrassRange altitude;
};

// Rows of the shader's species tables, and the 4 bits of an instance.
constexpr u32 kGrassSpeciesCount = 16;

struct GrassFlora {
    vector<GrassSpeciesParams> species; // at most kGrassSpeciesCount
};

// How much a species belongs somewhere: 0 = it does not grow there.
struct GrassClimate {
    f32 temperature { 0.0f };
    f32 wetness { 0.0f };
    f32 forest { 0.0f };
    f32 altitude { -1000.0f }; // against the snow line (m)
};
inline f32 grassHabitat(const GrassSpeciesParams& species,
                        const GrassClimate& climate) {
    return species.abundance *
           species.temperature.fit(climate.temperature, 0.15f) *
           species.wetness.fit(climate.wetness, 0.15f) *
           species.forest.fit(climate.forest, 0.2f) *
           species.altitude.fit(climate.altitude, 60.0f);
}

} // namespace render
