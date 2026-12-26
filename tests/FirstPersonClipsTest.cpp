#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "engine/anim/GltfSkeleton.hpp"

// What the player's own body plays (docs/PERSONNAGES.md §10): the records of
// base/adventure.toml against the clips the script wrote. Read as text: the
// names and the moments are said in both places.

namespace {

struct Record {
    str type;
    std::map<str, str> fields;
};

std::map<str, Record> readRecords(const std::filesystem::path& path) {
    std::ifstream file { path };
    std::map<str, Record> records;
    str line;
    str current;
    while (std::getline(file, line)) {
        const size_t equals = line.find(" = ");
        if (line.empty() || line[0] == '#' || equals == str::npos) {
            continue;
        }
        const str key = line.substr(0, equals);
        str value = line.substr(equals + 3);
        if (value.size() >= 2 && value.front() == '"') {
            value = value.substr(1, value.find('"', 1) - 1);
        }
        if (key == "form") {
            current = value;
        } else if (key == "type") {
            records[current].type = value;
        } else {
            records[current].fields[key] = value;
        }
    }
    return records;
}

} // namespace

TEST_CASE("first person: every clip the data names is there, its moments in "
          "it, seen from an eye of its own") {
    // Run from the repository, or from a build folder inside it.
    std::filesystem::path base = "game/data/base";
    for (int up = 0; up < 4 && !std::filesystem::exists(base); ++up) {
        base = std::filesystem::path("..") / base;
    }
    if (!std::filesystem::exists(base / "models" / "fp_bow.glb")) {
        MESSAGE("no data here: skipped");
        return;
    }
    const std::map<str, Record> records = readRecords(base / "adventure.toml");
    const std::map<str, str> rigs {
        { "2b5e7d10-0000-4000-8000-00000c4a2200", "fp_sword.glb" },
        { "2b5e7d10-0000-4000-8000-00000c4a2201", "fp_bow.glb" }
    };
    std::map<str, std::map<str, f32>> clips; // per rig, name -> seconds
    for (const auto& [asset, file] : rigs) {
        const auto skeleton = anim::loadGltfSkeleton(base / "models" / file);
        REQUIRE(skeleton);
        CHECK(skeleton->findJoint("fp_eye") >= 0);
        for (const anim::GltfClip& clip :
             anim::loadGltfAnimations(base / "models" / file, *skeleton)) {
            clips[asset][clip.name] = clip.clip.duration;
        }
    }
    u32 named = 0;
    for (const auto& [id, record] : records) {
        if (record.type == "AnimClipForm") {
            const auto rig = clips.find(record.fields.at("asset"));
            if (rig != clips.end()) {
                CAPTURE(record.fields.at("editorId"));
                CHECK(rig->second.contains(record.fields.at("animationName")));
                ++named;
            }
        } else if (record.type == "AnimEventForm") {
            const auto clip = records.find(record.fields.at("parent"));
            REQUIRE(clip != records.end());
            const auto rig = clips.find(clip->second.fields.at("asset"));
            if (rig != clips.end()) {
                CAPTURE(clip->second.fields.at("editorId"));
                CHECK(std::stof(record.fields.at("time")) <
                      rig->second.at(clip->second.fields.at("animationName")));
            }
        } else if (record.type == "FirstPersonAnimForm") {
            for (const char* slot : { "idle", "block", "parry", "heavy",
                                      "thrust", "unsheathe", "sheathe", "pull",
                                      "loose" }) {
                const auto field = record.fields.find(slot);
                if (field != record.fields.end()) {
                    CAPTURE(slot);
                    REQUIRE(records.contains(field->second));
                    CHECK(records.at(field->second).type == "AnimClipForm");
                }
            }
        }
    }
    CHECK(named >= 17);
}
