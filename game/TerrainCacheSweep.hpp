#pragma once

#include <filesystem>

#include "engine/core/Defines.hpp"

namespace game {

// A world's folder of baked ground (terrain-cache/<seed>), cleared of what
// no build reads again: the slices of older bakes (kTileBakeVersion), and
// the files of the windowed bake that came before the maps. The grounds and
// networks of its continents, remade at will and one per set of parameters,
// are held under a size, the longest unused first. A file is known by its
// whole name; anything else there (images, reports) is left alone. Runs on a
// worker beside the bakes. Returns the bytes removed.
u64 sweepTerrainCache(const std::filesystem::path& seedFolder);

} // namespace game
