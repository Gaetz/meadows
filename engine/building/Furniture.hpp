#pragma once

#include "engine/building/Building.hpp"
#include "engine/core/Guid.hpp"

// What stands in a building one walks into (docs/BATI.md): a few pieces
// of plain joinery, generated like the buildings — the same vertex format
// and shader, a handful of boxes each — and where they go in the rooms of
// one building. Headless and deterministic.

namespace building {

enum class FurnitureKind : u8 { Bed, Table, Bench, Stool, Chest, Count };

// One piece, standing on y = 0 around its own origin, used from its +z
// side (a bed is got into from there, a chest opens to it).
render::MeshData furnitureMesh(FurnitureKind kind);

// The mesh asset identity of a kind: what the furniture records of
// game/data/base/building-kit.toml name as their model.
core::Guid furnitureMeshGuid(FurnitureKind kind);

// One piece set in a building, in the building's local frame.
struct Furnishing {
    FurnitureKind kind { FurnitureKind::Bed };
    Vec3 position { 0.0f }; // on the floor
    f32 yaw { 0.0f };       // radians about +y: where its +z side looks
};

// The pieces of one building: in every ground room a door leads into,
// against its walls and clear of its doors and hearth. `dwelling` = people
// sleep and eat there (a bed, a table, a chest); else it is a store.
vector<Furnishing> furnish(const BuildingBake& bake, u32 seed, bool dwelling);

} // namespace building
