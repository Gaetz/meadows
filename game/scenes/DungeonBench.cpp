#include "game/scenes/DungeonBench.hpp"

#include <algorithm>
#include <sstream>
#include <string>

#include <imgui.h>

#include "data/forms/DungeonForms.hpp"
#include "data/forms/FormQuery.hpp"

namespace game {

namespace {

constexpr f32 kEye = 1.7f;

// The first station playing `role`, -1 when the mission has none.
i32 stationOf(const dungeon::DungeonBakeResult& bake, dungeon::NodeRole role) {
    for (u32 n = 0; n < bake.mission.nodes.size(); ++n) {
        if (bake.mission.nodes[n].role == role) {
            return static_cast<i32>(n);
        }
    }
    return -1;
}

// Standing in a station, looking the way it opens: toward its void when it
// has one, toward its first link otherwise.
void stationView(const dungeon::DungeonBakeResult& bake, u32 index, Vec3& eye,
                 Vec3& target) {
    const dungeon::Station& station = bake.space.stations[index];
    Vec3 facing = station.mouth;
    if (glm::length(facing) < 0.5f) {
        facing = { 1.0f, 0.0f, 0.0f };
        for (const dungeon::Link& link : bake.space.links) {
            if (link.a == index || link.b == index) {
                const Vec3 next = link.a == index
                                      ? link.points[1]
                                      : link.points[link.points.size() - 2];
                const Vec3 flat { next.x - station.floor.x, 0.0f,
                                  next.z - station.floor.z };
                if (glm::length(flat) > 0.5f) {
                    facing = glm::normalize(flat);
                    break;
                }
            }
        }
    }
    eye = station.floor + Vec3 { 0.0f, kEye, 0.0f } -
          facing * (station.radius * 0.5f);
    target = station.floor + Vec3 { 0.0f, kEye * 0.8f, 0.0f } + facing * 6.0f;
}

} // namespace

str DungeonBench::generate(const DungeonBenchContext& ctx, const str& theme,
                           u32 seed) {
    str message;
    const core::Guid arrival =
        ctx.tool.generateNow(ctx.genContext(), theme, seed, message);
    if (arrival.isValid()) {
        arrival_ = arrival;
        seed_ = static_cast<i32>(seed);
        ctx.travel(arrival);
    }
    message_ = message;
    return message;
}

str DungeonBench::view(const DungeonBenchContext& ctx, const str& place) {
    const dungeon::DungeonBakeResult* bake = ctx.tool.lastBake();
    if (!bake || bake->empty()) {
        return "no dungeon: generate one first";
    }
    std::istringstream in { place };
    str word;
    in >> word;
    Vec3 eye { 0.0f };
    Vec3 target { 0.0f };
    if (word == "entrance") {
        eye = bake->entrancePos + Vec3 { 0.0f, kEye, 0.0f };
        target = eye - bake->entranceDir * 6.0f;
    } else if (word == "antechamber" || word == "heart" || word == "goal") {
        const i32 index =
            word == "goal" ? static_cast<i32>(bake->space.goal)
                           : stationOf(*bake, word == "heart"
                                                  ? dungeon::NodeRole::Heart
                                                  : dungeon::NodeRole::Antechamber);
        if (index < 0) {
            return "this dungeon has no " + word;
        }
        stationView(*bake, static_cast<u32>(index), eye, target);
    } else if (word == "station") {
        u32 index = 0;
        in >> index;
        if (index >= bake->space.stations.size()) {
            return "stations: 0.." +
                   std::to_string(bake->space.stations.size() - 1);
        }
        stationView(*bake, index, eye, target);
    } else if (word == "void") {
        u32 index = 0;
        u32 member = 0;
        in >> index >> member;
        if (index >= bake->space.spaces.size()) {
            return bake->space.spaces.empty()
                       ? "this dungeon has no void"
                       : "voids: 0.." +
                             std::to_string(bake->space.spaces.size() - 1);
        }
        const dungeon::Space& space = bake->space.spaces[index];
        const dungeon::Station& station = bake->space.stations
            [space.stations[std::min<size_t>(member,
                                             space.stations.size() - 1)]];
        // At the lip of the station, looking at the middle of the void.
        eye = station.floor + Vec3 { 0.0f, kEye, 0.0f } +
              station.mouth * (bake->space.params.cellSpacing * 0.5f - 1.0f);
        target = (space.boxMin + space.boxMax) * 0.5f;
    } else if (word == "prop" || word == "piece") {
        // prop <n>: a thing a scene placed. piece <name> [n]: a kit piece
        // by the start of its name ("vault", "urn", "rails"...).
        vector<dungeon::DungeonBakeResult::Anchor> found;
        str name;
        if (word == "prop") {
            found = bake->anchorsOf(dungeon::AnchorKind::Prop);
        } else {
            in >> name;
            for (const auto& anchor :
                 bake->anchorsOf(dungeon::AnchorKind::Piece)) {
                if (anchor.piece >= 0 &&
                    bake->pieces[static_cast<size_t>(anchor.piece)]
                            .name.rfind(name, 0) == 0) {
                    found.push_back(anchor);
                }
            }
        }
        u32 index = 0;
        in >> index;
        if (index >= found.size()) {
            return found.empty() ? "this dungeon has none"
                                 : "0.." + std::to_string(found.size() - 1);
        }
        const auto& props = found;
        // From the side of the station it stands in, a few steps off.
        const Vec3 at = props[index].position;
        Vec3 from { 1.0f, 0.0f, 0.0f };
        f32 nearest = 1e9f;
        for (const dungeon::Station& station : bake->space.stations) {
            const Vec3 off = station.floor - at;
            const f32 d = glm::dot(off, off);
            if (d < nearest) {
                nearest = d;
                const Vec3 flat { off.x, 0.0f, off.z };
                from = glm::length(flat) > 0.5f ? glm::normalize(flat)
                                                : Vec3 { 1.0f, 0.0f, 0.0f };
            }
        }
        eye = at + from * 3.2f + Vec3 { 0.0f, kEye * 0.8f, 0.0f };
        target = at + Vec3 { 0.0f, 0.4f, 0.0f };
    } else {
        return "usage: entrance | antechamber | heart | goal | station <n> | "
               "void <n> [member] | prop <n> | piece <name> [n]";
    }
    ctx.lookFrom(eye, target);
    return "at " + place;
}

void DungeonBench::drawPanel(const DungeonBenchContext& ctx, bool* open) {
    if (!ImGui::Begin("Dungeon bench", open)) {
        ImGui::End();
        return;
    }
    vector<const data::DungeonThemeForm*> themes;
    data::forEach<data::DungeonThemeForm>(
        ctx.forms,
        [&](const data::DungeonThemeForm& theme) { themes.push_back(&theme); });
    if (themes.empty()) {
        ImGui::TextDisabled("No dungeon theme in the plugin stack.");
        ImGui::End();
        return;
    }
    themeIndex_ = std::clamp(themeIndex_, 0, static_cast<i32>(themes.size()) - 1);
    const str& theme = themes[static_cast<size_t>(themeIndex_)]->editorId;
    if (ImGui::BeginCombo("Theme", theme.c_str())) {
        for (i32 i = 0; i < static_cast<i32>(themes.size()); ++i) {
            if (ImGui::Selectable(
                    themes[static_cast<size_t>(i)]->editorId.c_str(),
                    i == themeIndex_)) {
                themeIndex_ = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::InputInt("Seed", &seed_);
    if (ImGui::Button("Generate and enter")) {
        generate(ctx, theme, static_cast<u32>(std::max(seed_, 0)));
    }
    ImGui::SameLine();
    if (ImGui::Button("Next seed")) {
        generate(ctx, theme, static_cast<u32>(std::max(seed_, 0) + 1));
    }
    if (!message_.empty()) {
        ImGui::TextWrapped("%s", message_.c_str());
    }
    const dungeon::DungeonBakeResult* bake = ctx.tool.lastBake();
    if (!hasDungeon() || !bake || bake->empty()) {
        ImGui::TextDisabled("Generate a dungeon: the door stands where the "
                            "camera is, the scene goes in.");
        ImGui::End();
        return;
    }
    ImGui::SeparatorText("Look");
    for (const char* place : { "entrance", "antechamber", "heart", "goal" }) {
        if (ImGui::Button(place)) {
            message_ = view(ctx, place);
        }
        ImGui::SameLine();
    }
    ImGui::NewLine();
    for (u32 v = 0; v < bake->space.spaces.size(); ++v) {
        const dungeon::Space& space = bake->space.spaces[v];
        ImGui::Text("%s %u",
                    space.family == dungeon::SpaceFamily::Chamber ? "chamber"
                                                                  : "gorge",
                    v);
        for (u32 m = 0; m < space.stations.size(); ++m) {
            ImGui::SameLine();
            ImGui::PushID(static_cast<int>(v * 64 + m));
            if (ImGui::SmallButton(std::to_string(m).c_str())) {
                message_ = view(ctx, "void " + std::to_string(v) + " " +
                                         std::to_string(m));
            }
            ImGui::PopID();
        }
    }
    const i32 last = static_cast<i32>(bake->space.stations.size()) - 1;
    station_ = std::clamp(station_, 0, last);
    if (ImGui::SliderInt("Station", &station_, 0, last)) {
        message_ = view(ctx, "station " + std::to_string(station_));
    }
    ImGui::SliderFloat("Inspection light", &light, 0.0f, 1.0f, "%.2f");
    ImGui::SeparatorText("Play");
    if (ImGui::Button("Play from the entrance")) {
        ctx.travel(arrival_);
        ctx.play();
    }
    ImGui::TextDisabled("The real game: fight, pull levers, climb, swim. "
                        "Leave Play to come back to the bench.");
    ImGui::End();
}

} // namespace game
