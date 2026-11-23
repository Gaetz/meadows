#include "game/RendererAssets.hpp"

#include <algorithm>
#include <filesystem>

#include "data/forms/LandscapeForms.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "engine/assets/Image.hpp"

namespace game {

void packDispIntoNormalAlpha(assets::Image& normal,
                             const assets::Image& disp) {
    if (disp.width != normal.width || disp.height != normal.height) {
        return;
    }
    const size_t pixels =
        static_cast<size_t>(normal.width) * normal.height;
    u8 lo = 255;
    u8 hi = 0;
    u64 sum = 0;
    for (size_t p = 0; p < pixels; ++p) {
        const u8 v = disp.pixels[p * 4 + 0];
        lo = std::min(lo, v);
        hi = std::max(hi, v);
        sum += v;
    }
    if (hi <= lo) {
        return; // flat map: keep the "no height" alpha
    }
    const f32 span = static_cast<f32>(hi - lo);
    const f32 mean01 =
        (static_cast<f32>(sum) / static_cast<f32>(pixels) - lo) / span;
    // Largest symmetric gain that keeps [0,1] around the 0.5 center.
    const f32 gain = 0.5f / glm::max(mean01, 1.0f - mean01);
    for (size_t p = 0; p < pixels; ++p) {
        const f32 v01 =
            (static_cast<f32>(disp.pixels[p * 4 + 0]) - lo) / span;
        // 253 max: the shader treats a >= 0.995 (253.7/255) as "no
        // disp map" — 254 would drop the tallest crests into the guard.
        normal.pixels[p * 4 + 3] = static_cast<u8>(glm::clamp(
            (0.5f + (v01 - mean01) * gain) * 255.0f, 0.0f, 253.0f));
    }
}

assets::AssetDatabase buildAssetDatabase(const data::PluginStack& stack) {
    assets::AssetDatabase assetDb;
    for (const data::Plugin& plugin : stack.plugins) {
        for (const data::AssetEntry& entry : plugin.assets) {
            assetDb.add(entry.id, plugin.baseDir, entry.path);
        }
    }
    return assetDb;
}

void applyCookedTerrainPaths(render::RendererConfig& config,
                             const data::FormDatabase& forms,
                             const assets::AssetDatabase& assetDb) {
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const auto pathOf = [&](const core::Guid& id) -> str {
        if (!id.isValid()) {
            return {};
        }
        const auto path = assetDb.resolve(id);
        return path ? path->string() : str {};
    };
    config.terrainAlbedoPath = pathOf(tuning.terrainAlbedoArray);
    config.terrainNormalPath = pathOf(tuning.terrainNormalArray);
    config.terrainOrmPath = pathOf(tuning.terrainOrmArray);
    config.terrainHeightPath = pathOf(tuning.terrainHeightArray);
    config.buildingMaterialPaths = { pathOf(tuning.buildingAlbedoArray),
                                     pathOf(tuning.buildingNormalArray),
                                     pathOf(tuning.buildingOrmArray),
                                     pathOf(tuning.buildingHeightArray) };
}

void loadTreeBark(rhi::Device& device, render::WorldRenderer& renderer,
                  const assets::AssetDatabase& assetDb,
                  const data::FormDatabase& forms) {
    // Bark sources come from the tuning form like the terrain arrays —
    // moddable through §5, defaults = the shipped scans.
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const auto oakPath = assetDb.resolve(tuning.barkOakDiffuse);
    const auto pinePath = assetDb.resolve(tuning.barkPineDiffuse);
    // Per bark: albedo + a PACKED normal-height image (nor_gl RGB,
    // displacement in alpha — sibling files of the diffuse).
    const auto loadBark = [](const std::filesystem::path& diffPath,
                             render::VegetationSystem::BarkImage& albedo,
                             render::VegetationSystem::BarkImage&
                                 nrmHeight) {
        auto diff = assets::loadImageFile(diffPath);
        if (!diff) {
            return false;
        }
        str name = diffPath.filename().string();
        const auto sub = [&](const char* tag) -> std::filesystem::path {
            const size_t at = name.find("_diff_");
            if (at == str::npos) {
                return {}; // modded filename without the tag: albedo only
            }
            str s = name;
            s.replace(at, sizeof("_diff_") - 1, tag);
            return diffPath.parent_path() / s;
        };
        auto nor = assets::loadImageFile(sub("_nor_gl_"));
        if (nor) {
            if (const auto disp = assets::loadImageFile(sub("_disp_"))) {
                packDispIntoNormalAlpha(*nor, *disp);
            }
            nrmHeight = { nor->width, nor->height,
                          std::move(nor->pixels) };
        }
        albedo = { diff->width, diff->height, std::move(diff->pixels) };
        return true;
    };
    render::VegetationSystem::BarkImage oakA, oakN, pineA, pineN;
    if (oakPath && pinePath && loadBark(*oakPath, oakA, oakN) &&
        loadBark(*pinePath, pineA, pineN)) {
        renderer.setVegetationBark(device, std::move(oakA),
                                   std::move(oakN), std::move(pineA),
                                   std::move(pineN));
    }
}

} // namespace game
