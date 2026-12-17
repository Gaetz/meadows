#pragma once

#include <functional>

#include "engine/core/Defines.hpp"
#include "engine/terrain/PathField.hpp"
#include "engine/terrain/generation/Settlements.hpp"

// The BUILDINGS of the villages (docs/BATI.md): where each one stands on
// its village's terraces. A village is its through path and a few
// streets — across the slope on a stair, in rings on a mound —, houses
// on both sides facing them, shoulder to shoulder at the heart and
// thinning outward. Nothing stands on a bank, a ramp, the path or the
// skirt. Pure functions of the map's villages and paths (its settlements
// sidecar): no bake, the same lots on every machine.

namespace render::terraingen {

// What a building is to its village. The building types' forms hold it
// by value: the order is the format.
enum class LotRole : u8 { Dwelling, Farm, Outbuilding };
// A form's role, its value clamped to the roles.
constexpr LotRole lotRoleOf(i32 value) {
    return value <= 0 ? LotRole::Dwelling
           : value == 1 ? LotRole::Farm
                        : LotRole::Outbuilding;
}

// A kind of building a village may hold: the flat mirror of a building
// type, in the order the caller keeps its types.
struct LotKind {
    LotRole role { LotRole::Dwelling };
    f32 frequency { 1.0f }; // its weight when a village draws its kinds
};

// The ground one building covers, in its own frame (x along its façade,
// the façade on -z): everything built onto it and its yard included.
struct LotBox {
    f32 minX { -4.0f };
    f32 maxX { 4.0f };
    f32 front { 3.0f }; // m from the origin to the front of the lot
    f32 back { 3.0f };
};

// The footprint of one building of a kind: the caller draws it from its
// type and the seed. A pure function, called from several threads (the
// villages are laid out side by side).
using LotBoxFn = std::function<LotBox(u32 kind, u32 seed)>;

// What became of a village: lived in, or left — and for how long.
struct VillageState {
    bool inhabited { false };
    f32 decay { 0.0f }; // 0 kept up .. 1 long gone; the ruin its buildings lean to
    f32 age { 0.6f };
};

// One or two villages of a map are lived in (two from six villages up),
// the others abandoned to a degree drawn per village. A hamlet draws
// its own fate, whatever its neighbours'.
vector<VillageState> villageStates(const vector<Village>& villages);

struct BuildingLot {
    u32 village { 0 };
    u32 terrace { 0 };
    Vec3 position { 0.0f }; // the building's origin, on its terrace
    f32 yaw { 0.0f };       // radians about +y
    u32 kind { 0 };
    u32 seed { 0 };
    f32 age { 0.6f };
    f32 ruin { 0.0f };
    LotBox box;
};

struct VillagePlan {
    vector<BuildingLot> lots; // grouped by village, in village order
    // The streets the houses face, where houses stand along them: trodden
    // like the paths.
    vector<PathRun> streets;
};

// `pathHalfWidth` is the paths' bench (FinalizeParams::pathHalfWidth).
// No lot without a dwelling kind. A hamlet holds two to five buildings
// (a shepherd's camp is one), farms first, along its way or round a
// yard.
VillagePlan placeBuildings(const vector<Village>& villages,
                           const vector<MapPath>& paths,
                           const vector<LotKind>& kinds, const LotBoxFn& boxOf,
                           f32 pathHalfWidth);

} // namespace render::terraingen
