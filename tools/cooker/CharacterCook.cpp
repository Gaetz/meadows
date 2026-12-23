#include "CharacterCook.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#include "Json.hpp"
#include "engine/character/CookedCharacter.hpp"
#include "engine/character/FittedPart.hpp"
#include "engine/core/Log.hpp"

namespace cooker {

namespace {

namespace fs = std::filesystem;
using character::CharacterBase;

// MakeHuman works in decimetres.
constexpr f32 kSourceToMetres = 0.1f;

// The characters are adults: the targets and the stretches of the macro
// axes that carry one of these components are left out of the cook.
const std::set<str> kExcludedComponents = { "baby", "child" };

// Face group of the source mesh -> the section it is drawn in. The groups
// absent from this table (clothes helpers, joint cubes) are not drawn. The
// hair helper is one of them: it is the envelope long hair is fitted in,
// face included, not a head of hair.
const vector<std::pair<str, str>> kSectionOfGroup = {
    { "body", "skin" },
    { "helper-l-eye", "eyes" },
    { "helper-r-eye", "eyes" },
    { "helper-upper-teeth", "teeth" },
    { "helper-lower-teeth", "teeth" },
    { "helper-tongue", "tongue" },
    { "helper-l-eyelashes-1", "lashes" },
    { "helper-l-eyelashes-2", "lashes" },
    { "helper-r-eyelashes-1", "lashes" },
    { "helper-r-eyelashes-2", "lashes" },
};
const vector<str> kSectionOrder = { "skin", "eyes", "teeth", "tongue",
                                    "lashes" };

std::optional<str> readText(const fs::path& path) {
    std::ifstream file { path, std::ios::binary };
    if (!file) {
        LOG_ERROR("cook-character: cannot open {}", path.string());
        return std::nullopt;
    }
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

std::optional<json::Value> readJson(const fs::path& path) {
    const auto text = readText(path);
    if (!text) {
        return std::nullopt;
    }
    auto value = json::parse(*text);
    if (!value) {
        LOG_ERROR("cook-character: malformed JSON in {}", path.string());
    }
    return value;
}

vector<str> splitDashes(const str& name) {
    vector<str> tokens;
    size_t start = 0;
    while (start <= name.size()) {
        const size_t dash = name.find('-', start);
        const size_t end = dash == str::npos ? name.size() : dash;
        tokens.push_back(name.substr(start, end - start));
        start = end + 1;
    }
    return tokens;
}

// --- Base mesh ----------------------------------------------------------------

struct SourceFace {
    array<u32, 4> vertices {};
    array<u32, 4> uvs {};
    u32 corners { 0 };
    str group;
};

struct SourceMesh {
    vector<Vec3> positions;
    vector<Vec2> uvs;
    vector<SourceFace> faces;
};

std::optional<SourceMesh> readObj(const fs::path& path) {
    const auto text = readText(path);
    if (!text) {
        return std::nullopt;
    }
    SourceMesh mesh;
    str group;
    std::istringstream lines { *text };
    str line;
    while (std::getline(lines, line)) {
        if (line.rfind("v ", 0) == 0) {
            Vec3 p { 0.0f };
            std::sscanf(line.c_str() + 2, "%f %f %f", &p.x, &p.y, &p.z);
            mesh.positions.push_back(p * kSourceToMetres);
        } else if (line.rfind("vt ", 0) == 0) {
            Vec2 uv { 0.0f };
            std::sscanf(line.c_str() + 3, "%f %f", &uv.x, &uv.y);
            // OBJ puts the origin bottom-left, the engine top-left.
            mesh.uvs.push_back({ uv.x, 1.0f - uv.y });
        } else if (line.rfind("g ", 0) == 0) {
            group = line.substr(2);
            while (!group.empty() && (group.back() == '\r' ||
                                      group.back() == ' ')) {
                group.pop_back();
            }
        } else if (line.rfind("f ", 0) == 0) {
            SourceFace face;
            face.group = group;
            const char* cursor = line.c_str() + 2;
            while (*cursor && face.corners < 4) {
                char* end = nullptr;
                const long vertex = std::strtol(cursor, &end, 10);
                if (end == cursor || *end != '/') {
                    break;
                }
                cursor = end + 1;
                const long uv = std::strtol(cursor, &end, 10);
                if (end == cursor) {
                    break;
                }
                cursor = end;
                face.vertices[face.corners] = static_cast<u32>(vertex - 1);
                face.uvs[face.corners] = static_cast<u32>(uv - 1);
                ++face.corners;
            }
            if (face.corners < 3) {
                LOG_ERROR("cook-character: unreadable face '{}'", line);
                return std::nullopt;
            }
            mesh.faces.push_back(face);
        }
    }
    for (const SourceFace& face : mesh.faces) {
        for (u32 c = 0; c < face.corners; ++c) {
            if (face.vertices[c] >= mesh.positions.size() ||
                face.uvs[c] >= mesh.uvs.size()) {
                LOG_ERROR("cook-character: face index out of range in {}",
                          path.string());
                return std::nullopt;
            }
        }
    }
    return mesh;
}

// Splits each base vertex once per UV it carries and triangulates, section
// by section.
void buildRenderMesh(const SourceMesh& mesh, CharacterBase& base) {
    std::map<std::pair<u32, u32>, u32> renderVertex;
    const auto corner = [&](const SourceFace& face, u32 c) {
        const std::pair<u32, u32> key { face.vertices[c], face.uvs[c] };
        const auto [it, added] =
            renderVertex.emplace(key, static_cast<u32>(base.renderBase.size()));
        if (added) {
            base.renderBase.push_back(key.first);
            base.renderUv.push_back(mesh.uvs[key.second]);
        }
        return it->second;
    };
    for (const str& sectionName : kSectionOrder) {
        character::Section section;
        section.name = sectionName;
        section.firstIndex = static_cast<u32>(base.indices.size());
        for (const SourceFace& face : mesh.faces) {
            const auto drawn = std::find_if(
                kSectionOfGroup.begin(), kSectionOfGroup.end(),
                [&](const auto& entry) { return entry.first == face.group; });
            if (drawn == kSectionOfGroup.end() ||
                drawn->second != sectionName) {
                continue;
            }
            for (u32 c = 1; c + 1 < face.corners; ++c) {
                base.indices.push_back(corner(face, 0));
                base.indices.push_back(corner(face, c));
                base.indices.push_back(corner(face, c + 1));
            }
        }
        section.indexCount =
            static_cast<u32>(base.indices.size()) - section.firstIndex;
        base.sections.push_back(std::move(section));
    }
}

// --- Metadata -----------------------------------------------------------------

bool readGroups(const fs::path& path, CharacterBase& base) {
    const auto root = readJson(path);
    if (!root || !root->isObject()) {
        return false;
    }
    for (const auto& [name, ranges] : root->members) {
        character::VertexGroup group;
        group.name = name;
        for (const json::Value& range : ranges.items) {
            if (range.items.size() != 2) {
                return false;
            }
            const u32 first = static_cast<u32>(range.items[0].number);
            const u32 last = static_cast<u32>(range.items[1].number);
            if (first > last || last >= base.positions.size()) {
                LOG_ERROR("cook-character: group '{}' out of range", name);
                return false;
            }
            group.ranges.emplace_back(first, last);
        }
        base.groups.push_back(std::move(group));
    }
    std::sort(base.groups.begin(), base.groups.end(),
              [](const auto& a, const auto& b) { return a.name < b.name; });
    return true;
}

bool readMirror(const fs::path& path, CharacterBase& base) {
    const auto text = readText(path);
    if (!text) {
        return false;
    }
    base.mirror.resize(base.positions.size());
    for (u32 i = 0; i < base.mirror.size(); ++i) {
        base.mirror[i] = i;
    }
    std::istringstream lines { *text };
    str line;
    while (std::getline(lines, line)) {
        u32 from = 0;
        u32 to = 0;
        if (std::sscanf(line.c_str(), "%u %u", &from, &to) != 2) {
            continue;
        }
        if (from >= base.mirror.size() || to >= base.mirror.size()) {
            LOG_ERROR("cook-character: mirror entry out of range '{}'", line);
            return false;
        }
        base.mirror[from] = to;
    }
    return true;
}

// --- Rig ----------------------------------------------------------------------

bool readAnchor(const json::Value& end, const CharacterBase& base,
                character::JointAnchor& anchor) {
    const str strategy = end.text("strategy");
    if (strategy == "CUBE") {
        const str cube = end.text("cube_name");
        for (const character::VertexGroup& group : base.groups) {
            if (group.name == cube) {
                for (const auto& [first, last] : group.ranges) {
                    for (u32 v = first; v <= last; ++v) {
                        anchor.push_back(v);
                    }
                }
            }
        }
        if (anchor.empty()) {
            LOG_ERROR("cook-character: no joint cube '{}'", cube);
        }
    } else if (strategy == "VERTEX") {
        if (const json::Value* vertex = end.find("vertex_index")) {
            anchor.push_back(static_cast<u32>(vertex->number));
        }
    } else if (strategy == "MEAN") {
        if (const json::Value* vertices = end.find("vertex_indices")) {
            for (const json::Value& vertex : vertices->items) {
                anchor.push_back(static_cast<u32>(vertex.number));
            }
        }
    } else {
        LOG_ERROR("cook-character: unknown joint strategy '{}'", strategy);
    }
    return !anchor.empty() &&
           std::all_of(anchor.begin(), anchor.end(), [&](u32 v) {
               return v < base.positions.size();
           });
}

bool readRig(const fs::path& path, CharacterBase& base) {
    const auto root = readJson(path);
    if (!root || !root->isObject()) {
        return false;
    }
    // Parents first, names in order within a generation: the bone order is
    // a function of the rig alone.
    vector<const std::pair<str, json::Value>*> pending;
    for (const auto& member : root->members) {
        pending.push_back(&member);
    }
    std::sort(pending.begin(), pending.end(),
              [](const auto* a, const auto* b) { return a->first < b->first; });
    std::map<str, i32> indexOf;
    while (!pending.empty()) {
        vector<const std::pair<str, json::Value>*> later;
        const size_t before = base.bones.size();
        // The generation is resolved against the bones placed BEFORE it.
        const std::map<str, i32> placed = indexOf;
        for (const auto* member : pending) {
            const str parent = member->second.text("parent");
            const auto parentIt = placed.find(parent);
            if (!parent.empty() && parentIt == placed.end()) {
                later.push_back(member);
                continue;
            }
            character::BaseBone bone;
            bone.name = member->first;
            bone.parent = parent.empty() ? -1 : parentIt->second;
            const json::Value* head = member->second.find("head");
            const json::Value* tail = member->second.find("tail");
            if (!head || !tail || !readAnchor(*head, base, bone.head) ||
                !readAnchor(*tail, base, bone.tail)) {
                LOG_ERROR("cook-character: bone '{}' has no usable ends",
                          bone.name);
                return false;
            }
            if (const json::Value* roll = member->second.find("roll")) {
                bone.roll = static_cast<f32>(roll->number);
            }
            indexOf[bone.name] = static_cast<i32>(base.bones.size());
            base.bones.push_back(std::move(bone));
        }
        if (base.bones.size() == before) {
            LOG_ERROR("cook-character: the rig has a parent cycle or a "
                      "missing parent");
            return false;
        }
        pending = std::move(later);
    }
    if (base.bones.size() > 255) {
        LOG_ERROR("cook-character: {} bones, the skin stores 255 at most",
                  base.bones.size());
        return false;
    }
    return true;
}

bool readWeights(const fs::path& path, CharacterBase& base) {
    const auto root = readJson(path);
    const json::Value* weights = root ? root->find("weights") : nullptr;
    if (!weights || !weights->isObject()) {
        LOG_ERROR("cook-character: no weights in {}", path.string());
        return false;
    }
    vector<vector<std::pair<f32, u8>>> perVertex(base.positions.size());
    for (const auto& [boneName, entries] : weights->members) {
        const auto bone = std::find_if(
            base.bones.begin(), base.bones.end(),
            [&](const auto& candidate) { return candidate.name == boneName; });
        if (bone == base.bones.end()) {
            LOG_ERROR("cook-character: weights name the unknown bone '{}'",
                      boneName);
            return false;
        }
        const u8 index = static_cast<u8>(bone - base.bones.begin());
        for (const json::Value& entry : entries.items) {
            if (entry.items.size() != 2) {
                return false;
            }
            const u32 vertex = static_cast<u32>(entry.items[0].number);
            if (vertex >= perVertex.size()) {
                return false;
            }
            perVertex[vertex].emplace_back(
                static_cast<f32>(entry.items[1].number), index);
        }
    }
    base.skin.resize(base.positions.size());
    u32 unweighted = 0;
    u32 reduced = 0;
    for (size_t v = 0; v < perVertex.size(); ++v) {
        auto& influences = perVertex[v];
        // Heaviest first; the bone index settles the ties.
        std::sort(influences.begin(), influences.end(),
                  [](const auto& a, const auto& b) {
                      return a.first != b.first ? a.first > b.first
                                                : a.second < b.second;
                  });
        reduced += influences.size() > 4;
        if (influences.size() > 4) {
            influences.resize(4);
        }
        f32 total = 0.0f;
        for (const auto& influence : influences) {
            total += influence.first;
        }
        character::SkinInfluences& skin = base.skin[v];
        if (influences.empty() || total <= 0.0f) {
            ++unweighted;
            skin.weights[0] = 1.0f; // rides the root
            continue;
        }
        for (size_t i = 0; i < influences.size(); ++i) {
            skin.bones[i] = influences[i].second;
            skin.weights[i] = influences[i].first / total;
        }
    }
    LOG_INFO("cook-character: skin — {} vertices cut to 4 influences, {} "
             "unweighted", reduced, unweighted);
    return true;
}

// --- Macro axes -----------------------------------------------------------------

bool readMacroAxes(const fs::path& path, CharacterBase& base) {
    const auto root = readJson(path);
    const json::Value* axes = root ? root->find("macrotargets") : nullptr;
    if (!axes || !axes->isObject()) {
        LOG_ERROR("cook-character: no macrotargets in {}", path.string());
        return false;
    }
    const auto snapped = [](f64 value) {
        return static_cast<f32>(
            std::clamp(std::round(value * 100.0) / 100.0, 0.0, 1.0));
    };
    for (const auto& [name, definition] : axes->members) {
        const json::Value* parts = definition.find("parts");
        if (!parts) {
            return false;
        }
        character::MacroAxis axis;
        axis.name = name;
        bool dropped = false;
        for (const json::Value& source : parts->items) {
            character::MacroPart part;
            part.low = source.text("low");
            part.high = source.text("high");
            if (kExcludedComponents.contains(part.low) ||
                kExcludedComponents.contains(part.high)) {
                dropped = true;
                continue;
            }
            const json::Value* lowest = source.find("lowest");
            const json::Value* highest = source.find("highest");
            if (!lowest || !highest) {
                return false;
            }
            // The source pads its bounds (-0.01, 0.49998): snapped, the
            // axis reaches each component exactly.
            part.lowest = snapped(lowest->number);
            part.highest = snapped(highest->number);
            axis.parts.push_back(std::move(part));
        }
        if (axis.parts.empty()) {
            continue;
        }
        if (dropped) {
            // What is left of the axis takes the whole [0, 1].
            f32 low = 1.0f;
            f32 high = 0.0f;
            for (const character::MacroPart& part : axis.parts) {
                low = std::min(low, part.lowest);
                high = std::max(high, part.highest);
            }
            for (character::MacroPart& part : axis.parts) {
                part.lowest = (part.lowest - low) / (high - low);
                part.highest = (part.highest - low) / (high - low);
            }
        }
        base.macroAxes.push_back(std::move(axis));
    }
    return true;
}

std::set<str> axisComponents(const CharacterBase& base) {
    std::set<str> components;
    for (const character::MacroAxis& axis : base.macroAxes) {
        for (const character::MacroPart& part : axis.parts) {
            if (!part.low.empty()) {
                components.insert(part.low);
            }
            if (!part.high.empty()) {
                components.insert(part.high);
            }
        }
    }
    return components;
}

// --- Targets --------------------------------------------------------------------

std::optional<character::MorphTarget> readTarget(const fs::path& path,
                                                 const str& name,
                                                 u32 vertexCount) {
    const auto text = readText(path);
    if (!text) {
        return std::nullopt;
    }
    auto target = character::parseTargetText(*text, name, vertexCount,
                                             kSourceToMetres);
    if (!target) {
        LOG_ERROR("cook-character: unreadable target {}", path.string());
    }
    return target;
}

size_t packBytes(const character::MorphPack& pack) {
    vector<u8> bytes;
    character::encodeMorphPack(pack, bytes);
    return bytes.size();
}

} // namespace

int cookFitted(const char* mhcloPath, const char* outPath) {
    const fs::path mhclo { mhcloPath };
    const auto binding = readText(mhclo);
    if (!binding) {
        return 1;
    }
    // The mesh is the file the binding names, next to it.
    str objName;
    std::istringstream lines { *binding };
    for (str line; std::getline(lines, line);) {
        if (line.rfind("obj_file", 0) == 0) {
            std::istringstream fields { line };
            str key;
            fields >> key >> objName;
        }
    }
    if (objName.empty()) {
        LOG_ERROR("cook-fitted: {} names no obj_file", mhclo.string());
        return 1;
    }
    const auto obj = readText(mhclo.parent_path() / objName);
    if (!obj) {
        return 1;
    }
    const auto part =
        character::parseFittedPart(*binding, *obj, kSourceToMetres);
    if (!part) {
        LOG_ERROR("cook-fitted: {} and {} do not make a part (vertex counts "
                  "apart, or an unreadable line)", mhclo.string(), objName);
        return 1;
    }
    std::error_code ignored;
    fs::create_directories(fs::path { outPath }.parent_path(), ignored);
    if (!character::saveFittedPart(outPath, *part)) {
        return 1;
    }
    std::printf("fitted  %-22s %zu vertices, %zu triangles\n",
                mhclo.stem().string().c_str(), part->vertices.size(),
                part->indices.size() / 3);
    return 0;
}

int cookCharacter(const char* sourceDir, const char* outDir, const char* rig) {
    const fs::path source { sourceDir };
    const fs::path out { outDir };

    const auto mesh = readObj(source / "3dobjs" / "base.obj");
    if (!mesh) {
        return 1;
    }
    if (mesh->positions.size() > 65536) {
        LOG_ERROR("cook-character: {} base vertices, the morph packs index "
                  "65536 at most", mesh->positions.size());
        return 1;
    }
    CharacterBase base;
    base.positions = mesh->positions;
    buildRenderMesh(*mesh, base);

    const fs::path metadata = source / "mesh_metadata";
    const fs::path rigs = source / "rigs" / "standard";
    const fs::path targets = source / "targets";
    if (!readGroups(metadata / "basemesh_vertex_groups.json", base) ||
        !readMirror(metadata / "hm08.mirror", base) ||
        !readRig(rigs / (str { "rig." } + rig + ".json"), base) ||
        !readWeights(rigs / (str { "weights." } + rig + ".json"), base) ||
        !readMacroAxes(targets / "macrodetails" / "macro.json", base)) {
        return 1;
    }
    const std::set<str> components = axisComponents(base);

    // Every target file, in path order: the packs are a function of the
    // sources alone.
    vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(targets)) {
        if (entry.is_regular_file() &&
            entry.path().extension() == ".target") {
            files.push_back(entry.path());
        }
    }
    std::sort(files.begin(), files.end());

    character::MorphPack macro;
    character::MorphPack detail;
    macro.vertexCount = detail.vertexCount =
        static_cast<u32>(base.positions.size());
    std::set<str> blend;
    u32 excluded = 0;
    u32 expressions = 0;
    for (const fs::path& file : files) {
        const fs::path relative = fs::relative(file, targets);
        const str folder = relative.begin()->string();
        if (folder == "expression") {
            ++expressions; // cooked with the facial-expression work
            continue;
        }
        const str name = file.stem().string();
        const vector<str> tokens = splitDashes(name);
        const bool underMacro = folder == "macrodetails";
        const bool isMacro =
            underMacro || std::all_of(tokens.begin(), tokens.end(),
                                      [&](const str& token) {
                                          return components.contains(token) ||
                                                 kExcludedComponents.contains(
                                                     token);
                                      });
        if (isMacro &&
            std::any_of(tokens.begin(), tokens.end(), [](const str& token) {
                return kExcludedComponents.contains(token);
            })) {
            ++excluded;
            continue;
        }
        auto target = readTarget(file, name, macro.vertexCount);
        if (!target) {
            return 1;
        }
        if (isMacro) {
            for (const str& token : tokens) {
                if (token == "universal") {
                    continue;
                }
                if (!components.contains(token)) {
                    blend.insert(token);
                }
                target->components.push_back(token);
            }
            macro.targets.push_back(std::move(*target));
        } else {
            detail.targets.push_back(std::move(*target));
        }
    }
    base.blendComponents.assign(blend.begin(), blend.end());
    for (character::MorphPack* pack : { &macro, &detail }) {
        std::sort(pack->targets.begin(), pack->targets.end(),
                  [](const auto& a, const auto& b) { return a.name < b.name; });
        for (size_t i = 1; i < pack->targets.size(); ++i) {
            if (pack->targets[i].name == pack->targets[i - 1].name) {
                LOG_ERROR("cook-character: two targets are named '{}'",
                          pack->targets[i].name);
                return 1;
            }
        }
    }

    std::error_code ignored;
    fs::create_directories(out, ignored);
    if (!character::saveCharacterBase(out / "human.mchar", base) ||
        !character::saveMorphPack(out / "human-macro.mmorph", macro) ||
        !character::saveMorphPack(out / "human-detail.mmorph", detail)) {
        return 1;
    }

    std::printf("base    %zu vertices, %zu drawn, %zu triangles, %zu bones, "
                "%zu groups\n",
                base.positions.size(), base.renderBase.size(),
                base.indices.size() / 3, base.bones.size(),
                base.groups.size());
    for (const character::Section& section : base.sections) {
        std::printf("  section %-7s %u triangles\n", section.name.c_str(),
                    section.indexCount / 3);
    }
    std::printf("macro   %zu targets, %.1f MB (%u left out as non-adult)\n",
                macro.targets.size(),
                static_cast<f64>(packBytes(macro)) / (1024.0 * 1024.0),
                excluded);
    std::printf("detail  %zu targets, %.1f MB\n", detail.targets.size(),
                static_cast<f64>(packBytes(detail)) / (1024.0 * 1024.0));
    std::printf("skipped %u expression targets\n", expressions);
    return 0;
}

} // namespace cooker
