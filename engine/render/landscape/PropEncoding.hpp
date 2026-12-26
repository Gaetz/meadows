#pragma once

#include <algorithm>

#include "engine/core/Defines.hpp"

// The prop FLAG PROTOCOL shared by the tree generators, the scatter and
// the vegetation shaders. shaders/prop_encoding.glsl mirrors this file
// constant for constant — change both together. Flags ride lanes real
// data never drives negative, so no extra attribute is needed:
//
// Per VERTEX (MeshVertex::uv):
//   wood / lobe        uv.x = sway weight in [0,1], uv.y = height01
//   bark (procedural)  uv.y = kBarkUvY (below kBarkThreshold): tree.frag
//                      samples the slot's bark triplanarly, no mesh uv.
//   sprig card         uv.x at or below kSprigBias (see sprigUv).
//   textured prop      uv = real texture coordinates; the INSTANCE
//                      carries the flag (next block).
// Per INSTANCE (VegetationSystem::Instance::params):
//   x = yaw; lowPlantYaw(yaw) = two whole turns more, the same yaw: a bush or
//       a plant, which burns and grows back with the ground it stands in.
//   z = sway phase; rigidPhase(phase) < 0 = never sways (rocks, scans).
//   w = fade end (m); texturedFade(fadeEnd) < 0 = textured prop
//       (|w| stays the fade end).
namespace render::propenc {

inline constexpr i32 kLeafTileCount = 16; // tiles of the leaf atlas
inline constexpr f32 kBarkUvY = -1.0f;
inline constexpr f32 kBarkThreshold = -0.5f;

// A SPRIG card (TreeSpecies.hpp): a quad that stands in space as it is, with
// the picture of a leafy twig. uv.x = kSprigBias - slot * 2 - u, u in [0, 1];
// uv.y = the card's number (0..255) + v * 0.5: the shaders tell the cards
// apart by it when the leaves fall.
inline constexpr f32 kSprigBias = -200.0f;
inline constexpr f32 kSprigThreshold = -190.0f;

inline Vec2 sprigUv(i32 slot, u32 number, f32 u, f32 v) {
    return { kSprigBias -
                 2.0f * static_cast<f32>(std::clamp(slot, 0,
                                                    kLeafTileCount - 1)) -
                 u,
             static_cast<f32>(number & 255u) + v * 0.5f };
}

// Instance yaw lane of a low plant.
inline constexpr f32 kLowPlantYaw = 12.566371f; // 4 pi
inline constexpr f32 kLowPlantThreshold = 9.0f;
constexpr f32 lowPlantYaw(f32 yaw) {
    return yaw < kLowPlantThreshold ? yaw + kLowPlantYaw : yaw;
}

// Instance sway-phase lane of a rigid prop.
constexpr f32 rigidPhase(f32 phase) { return -(phase + 1.0f); }

// Instance fade lane of a textured prop.
constexpr f32 texturedFade(f32 fadeEnd) { return -fadeEnd; }

} // namespace render::propenc
