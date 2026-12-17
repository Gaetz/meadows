#pragma once

#include <cmath>
#include <unordered_map>

#include <glm/glm.hpp>

#include "engine/core/ChunkStreamer.hpp" // chunkKey
#include "engine/core/Defines.hpp"

// What STANDS on the ground and water must flow round: the solid rock a
// renderer builds over the terrain (the masoned cliffs), as the height
// of its top over a grid of chunks. The water simulation reads the
// ground as the higher of the terrain and this (WaterSimControl), so a
// source or the rain meets the same stone the traveler walks on. Rock
// is read as a height field: what an overhang shelters counts as rock.
// Immutable once published; chunks are shared between publications.

namespace render::terrain {

struct GroundRelief {
    static constexpr f32 kCell = 1.0f; // metres a side
    static constexpr f32 kNone = -1.0e30f;

    f32 chunkSize { 64.0f };
    u32 cells { 64 }; // per side of a chunk
    // By core::chunkKey: `cells * cells` tops, row by row along z,
    // kNone where nothing stands. Looked up, never walked.
    std::unordered_map<u64, sptr<const vector<f32>>> chunks;

    // The top of what stands at a point of the world, kNone if nothing.
    f32 topAt(f32 x, f32 z) const {
        const i32 cx = static_cast<i32>(std::floor(x / chunkSize));
        const i32 cz = static_cast<i32>(std::floor(z / chunkSize));
        const auto at = chunks.find(core::chunkKey(cx, cz));
        if (at == chunks.end()) {
            return kNone;
        }
        const i32 last = static_cast<i32>(cells) - 1;
        const i32 i = glm::clamp(
            static_cast<i32>((x - static_cast<f32>(cx) * chunkSize) / kCell),
            0, last);
        const i32 j = glm::clamp(
            static_cast<i32>((z - static_cast<f32>(cz) * chunkSize) / kCell),
            0, last);
        return (*at->second)[static_cast<size_t>(j) * cells +
                             static_cast<size_t>(i)];
    }
};

} // namespace render::terrain
