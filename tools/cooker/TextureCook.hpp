#pragma once

// cook-terrain-materials — manifest of source PNG maps -> the four .mtex
// texture arrays the terrain material system samples (albedo BC7_SRGB,
// normal BC5, ORM BC7_UNORM, height R16_UNORM), 512² with offline mips.
// Pipeline and layout contract: docs/archive/audits/2026-07/TERRAIN-TEXTURING.md §3-4 and
// engine/assets/CookedTexture.hpp.
namespace cooker {

// `prefix` names the four files (<prefix>_albedo.mtex ...): "terrain"
// for the ground's splat set, "building" for the buildings' set.
int cookTerrainMaterials(const char* manifestPath, const char* outDir,
                         const char* prefix = "terrain");

} // namespace cooker
