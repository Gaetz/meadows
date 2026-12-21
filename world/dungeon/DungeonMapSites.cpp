#include "world/dungeon/DungeonMapSites.hpp"

#include <algorithm>
#include <array>
#include <tuple>

#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"

namespace world {

namespace {

using render::terraingen::DungeonKind;

constexpr size_t kKinds = static_cast<size_t>(DungeonKind::Count);
// DungeonThemeForm.mapSite, in DungeonKind order.
constexpr const char* kKindNames[kKinds] = { "cave", "mine", "icecave",
                                             "crypt", "barrow" };

// The themes answering each kind, in guid order: the draw must not depend
// on the order plugins were loaded in.
struct Answer {
    core::Guid theme;
    str name;
    i32 perMap { 0 };
};

std::array<vector<Answer>, kKinds> themesByKind(const data::FormDatabase& forms) {
    std::array<vector<Answer>, kKinds> out;
    data::forEach<data::DungeonThemeForm>(
        forms, [&](const data::DungeonThemeForm& theme) {
            if (theme.perMap <= 0) {
                return;
            }
            for (size_t k = 0; k < kKinds; ++k) {
                if (theme.mapSite == kKindNames[k]) {
                    out[k].push_back({ theme.id, theme.editorId, theme.perMap });
                }
            }
        });
    for (auto& answers : out) {
        std::sort(answers.begin(), answers.end(),
                  [](const Answer& a, const Answer& b) {
                      return std::tie(a.theme, a.name) <
                             std::tie(b.theme, b.name);
                  });
    }
    return out;
}

} // namespace

render::terraingen::DungeonSiteParams dungeonSiteParams(
    const data::FormDatabase& forms, f32 snowLine) {
    render::terraingen::DungeonSiteParams params;
    params.snowLine = snowLine;
    const auto themes = themesByKind(forms);
    for (size_t k = 0; k < kKinds; ++k) {
        params.perMap[k] = 0;
        for (const Answer& answer : themes[k]) {
            params.perMap[k] += answer.perMap;
        }
    }
    return params;
}

MapDungeonPlan planMapDungeons(
    const data::FormDatabase& forms, const core::Guid& mapGuid,
    const str& mapName, const vector<render::terraingen::DungeonSite>& sites) {
    MapDungeonPlan plan;
    plan.mapGuid = mapGuid;
    const auto themes = themesByKind(forms);
    std::array<i32, kKinds> ordinal {};
    for (const render::terraingen::DungeonSite& site : sites) {
        const size_t k = static_cast<size_t>(site.kind);
        if (k >= kKinds || themes[k].empty()) {
            continue;
        }
        // One of the kind's themes, each as likely as its quota is large.
        i32 total = 0;
        for (const Answer& answer : themes[k]) {
            total += answer.perMap;
        }
        i32 draw = static_cast<i32>(site.seed % static_cast<u32>(total));
        const Answer* chosen = &themes[k].back();
        for (const Answer& answer : themes[k]) {
            if (draw < answer.perMap) {
                chosen = &answer;
                break;
            }
            draw -= answer.perMap;
        }
        MapDungeon dungeon;
        dungeon.site = site;
        dungeon.theme = chosen->theme;
        dungeon.id = core::Guid::combine(
            core::Guid::combine(
                mapGuid,
                core::Guid { static_cast<u64>(site.seed),
                             0x64756E67656F6E73ull }),
            chosen->theme);
        dungeon.name = mapName + "_" + chosen->name + "_" +
                       std::to_string(ordinal[k]++);
        plan.dungeons.push_back(std::move(dungeon));
    }
    return plan;
}

} // namespace world
