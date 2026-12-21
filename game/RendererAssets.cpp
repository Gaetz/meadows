#include "game/RendererAssets.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>

#include "data/forms/LandscapeForms.hpp"
#include "data/forms/RockForms.hpp"
#include "data/plugins/PluginConfig.hpp"
#include "data/plugins/TomlWriter.hpp"
#include "engine/assets/Image.hpp"
#include "engine/platform/Paths.hpp"
#include "world/rock/RockTypes.hpp"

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
    config.dungeonMaterialPaths = { pathOf(tuning.dungeonAlbedoArray),
                                    pathOf(tuning.dungeonNormalArray),
                                    pathOf(tuning.dungeonOrmArray),
                                    pathOf(tuning.dungeonHeightArray) };
}

namespace {

// One triplanar matter set from its diffuse file: the albedo and a
// PACKED normal-height image (nor_gl RGB, displacement in alpha — the
// _nor_gl_ / _disp_ sibling files of the diffuse).
bool loadMatterSet(const std::filesystem::path& diffPath,
                   render::VegetationSystem::BarkImage& albedo,
                   render::VegetationSystem::BarkImage& nrmHeight) {
    auto diff = assets::loadImageFile(diffPath);
    if (!diff) {
        return false;
    }
    const str name = diffPath.filename().string();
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
        nrmHeight = { nor->width, nor->height, std::move(nor->pixels) };
    }
    albedo = { diff->width, diff->height, std::move(diff->pixels) };
    return true;
}

} // namespace

void loadTreeBark(rhi::Device& device, render::WorldRenderer& renderer,
                  const assets::AssetDatabase& assetDb,
                  const data::FormDatabase& forms) {
    // Bark sources come from the tuning form like the terrain arrays —
    // moddable through §5, defaults = the shipped scans.
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const auto oakPath = assetDb.resolve(tuning.barkOakDiffuse);
    const auto pinePath = assetDb.resolve(tuning.barkPineDiffuse);
    render::VegetationSystem::BarkImage oakA, oakN, pineA, pineN;
    if (oakPath && pinePath && loadMatterSet(*oakPath, oakA, oakN) &&
        loadMatterSet(*pinePath, pineA, pineN)) {
        renderer.setVegetationBark(device, std::move(oakA),
                                   std::move(oakN), std::move(pineA),
                                   std::move(pineN));
    }
}

void loadRockStone(rhi::Device& device, render::WorldRenderer& renderer,
                   const assets::AssetDatabase& assetDb,
                   const data::FormDatabase& forms) {
    using Veg = render::VegetationSystem;
    const data::LandscapeTuningForm tuning =
        data::resolveLandscapeTuning(forms);
    const array<core::Guid, Veg::kStoneSets> sources {
        tuning.stoneGreyDiffuse, tuning.stoneBrownDiffuse,
        tuning.stoneSlateDiffuse, tuning.stoneCliffDiffuse
    };
    array<Veg::BarkImage, Veg::kStoneSets> albedo;
    array<Veg::BarkImage, Veg::kStoneSets> nrmHeight;
    for (u32 set = 0; set < Veg::kStoneSets; ++set) {
        const auto path = assetDb.resolve(sources[set]);
        if (!path || !loadMatterSet(*path, albedo[set], nrmHeight[set])) {
            LOG_WARN("Stone set {} not found: the generated rocks stay "
                     "plain",
                     set);
            return;
        }
    }
    renderer.setVegetationStone(device, std::move(albedo),
                                std::move(nrmHeight));
}

void wireRockTypes(render::WorldRenderer& renderer,
                   const data::FormDatabase& forms) {
    using Veg = render::VegetationSystem;
    const auto wire = [&](world::RockFamily family, auto& slots) {
        const vector<const data::RockTypeForm*> types =
            world::rockTypesOf(forms, family);
        if (types.empty()) {
            return; // the slots keep the generator's base type
        }
        for (size_t i = 0; i < slots.size(); ++i) {
            const data::RockTypeForm& form = *types[i % types.size()];
            slots[i] = Veg::RockSpecies {
                world::toRockType(form),
                static_cast<u32>(glm::max(form.stoneSet, 0)),
                form.textureScale
            };
        }
    };
    Veg& vegetation = renderer.vegetationSystem();
    wire(world::RockFamily::Boulder, vegetation.boulderSpecies);
    wire(world::RockFamily::Pebble, vegetation.pebbleSpecies);
    // Outcrops, with the slabs on every third slot.
    wire(world::RockFamily::Outcrop, vegetation.outcropSpecies);
    const vector<const data::RockTypeForm*> slabs =
        world::rockTypesOf(forms, world::RockFamily::Slab);
    for (size_t i = 2; !slabs.empty() && i < vegetation.outcropSpecies.size();
         i += 3) {
        const data::RockTypeForm& form = *slabs[(i / 3) % slabs.size()];
        vegetation.outcropSpecies[i] = Veg::RockSpecies {
            world::toRockType(form),
            static_cast<u32>(glm::max(form.stoneSet, 0)), form.textureScale
        };
    }
}

void applyRockLook(render::WorldRenderer& renderer,
                   const data::FormDatabase& forms) {
    const data::RockLookForm form = data::resolveRockLook(forms);
    render::VegetationSystem& vegetation = renderer.vegetationSystem();
    render::VegetationSystem::RockLook& look = vegetation.rockLook;
    look.stones[0] = { form.greyTint, form.greyTilesPerMeter,
                       form.greyBandTurnDeg };
    look.stones[1] = { form.brownTint, form.brownTilesPerMeter,
                       form.brownBandTurnDeg };
    look.stones[2] = { form.slateTint, form.slateTilesPerMeter,
                       form.slateBandTurnDeg };
    look.stones[3] = { form.cliffTint, form.cliffTilesPerMeter,
                       form.cliffBandTurnDeg };
    look.hexCell = form.hexCell;
    look.hexSharpness = form.hexSharpness;
    look.parallax = form.parallax;
    look.depositStrength = form.depositStrength;
    look.depositSlope = form.depositSlope;
    look.snowStrength = form.snowStrength;
    look.mossShare = form.mossShare;
    look.depositSoften = form.depositSoften;
    look.formScale = form.formScale;
    look.formNormal = form.formNormal;
    look.formShade = form.formShade;
    look.cliffTurf = form.cliffTurf;
    look.cliffStreaks = form.cliffStreaks;
    look.cliffPatches = form.cliffPatches;
    look.cliffStrata = form.cliffStrata;
    look.cliffContact = form.cliffContact;
    look.cliffGroundGrass = form.cliffGroundGrass;
    vegetation.scannedRocks = form.scannedRocks;
}

void saveRockLook(const render::WorldRenderer& renderer,
                  const data::FormDatabase& forms,
                  const data::FormTypeRegistry& formTypes) {
    // From the RESOLVED record, the live state laid over it.
    data::RockLookForm form = data::resolveRockLook(forms);
    const render::VegetationSystem& vegetation = renderer.vegetationSystem();
    const render::VegetationSystem::RockLook& look = vegetation.rockLook;
    form.greyTint = look.stones[0].tint;
    form.greyTilesPerMeter = look.stones[0].tilesPerMeter;
    form.greyBandTurnDeg = look.stones[0].bandTurnDeg;
    form.brownTint = look.stones[1].tint;
    form.brownTilesPerMeter = look.stones[1].tilesPerMeter;
    form.brownBandTurnDeg = look.stones[1].bandTurnDeg;
    form.slateTint = look.stones[2].tint;
    form.slateTilesPerMeter = look.stones[2].tilesPerMeter;
    form.slateBandTurnDeg = look.stones[2].bandTurnDeg;
    form.cliffTint = look.stones[3].tint;
    form.cliffTilesPerMeter = look.stones[3].tilesPerMeter;
    form.cliffBandTurnDeg = look.stones[3].bandTurnDeg;
    form.hexCell = look.hexCell;
    form.hexSharpness = look.hexSharpness;
    form.parallax = look.parallax;
    form.depositStrength = look.depositStrength;
    form.depositSlope = look.depositSlope;
    form.snowStrength = look.snowStrength;
    form.mossShare = look.mossShare;
    form.depositSoften = look.depositSoften;
    form.formScale = look.formScale;
    form.formNormal = look.formNormal;
    form.formShade = look.formShade;
    form.cliffTurf = look.cliffTurf;
    form.cliffStreaks = look.cliffStreaks;
    form.cliffPatches = look.cliffPatches;
    form.cliffStrata = look.cliffStrata;
    form.cliffContact = look.cliffContact;
    form.cliffGroundGrass = look.cliffGroundGrass;
    form.scannedRocks = vegetation.scannedRocks;

    data::Plugin plugin;
    plugin.id =
        *core::Guid::fromString("20c4e000-0000-4000-8000-00000000c0fe");
    plugin.name = "rock-look";
    const reflect::TypeInfo& type = data::RockLookForm::staticTypeInfo();
    data::Record record;
    record.formId = data::rockLookGuid();
    record.typeId = type.id;
    record.creates = false;
    reflect::forEachField(type, [&](const reflect::FieldInfo& field) {
        if ((field.flags & reflect::Transient) != 0) {
            return;
        }
        record.fields[field.id] = field.get(&form);
    });
    plugin.records.push_back(std::move(record));

    const auto path =
        platform::executableDir() / "data" / "mods" / "rock-look.toml";
    std::error_code errc;
    std::filesystem::create_directories(path.parent_path(), errc);
    std::ofstream file { path, std::ios::trunc };
    if (!file) {
        LOG_ERROR("Save rock look: cannot write {}", path.string());
        return;
    }
    file << data::writePluginToml(plugin, formTypes);
    LOG_INFO("Rock look saved -> {}", path.string());
}

} // namespace game
