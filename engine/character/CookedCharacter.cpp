#include "engine/character/CookedCharacter.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <fstream>

#include "engine/core/BinaryArchive.hpp"
#include "engine/core/Log.hpp"

namespace character {

namespace {

constexpr char kBaseMagic[4] = { 'M', 'C', 'H', 'R' };
constexpr char kPackMagic[4] = { 'M', 'M', 'R', 'P' };
// Sanity bound on every count read from a file, not a design limit.
constexpr u32 kMaxCount = 16u * 1024u * 1024u;

bool readCount(core::ByteReader& in, u32& count) {
    return in.u32_(count) && count <= kMaxCount;
}

void writeIndices(core::ByteWriter& out, const vector<u32>& values) {
    out.u32_(static_cast<u32>(values.size()));
    for (const u32 value : values) {
        out.u32_(value);
    }
}

bool readIndices(core::ByteReader& in, vector<u32>& values) {
    u32 count = 0;
    if (!readCount(in, count) || in.remaining() < size_t { count } * 4) {
        return false;
    }
    values.resize(count);
    for (u32& value : values) {
        in.u32_(value);
    }
    return true;
}

void writeStrings(core::ByteWriter& out, const vector<str>& values) {
    out.u32_(static_cast<u32>(values.size()));
    for (const str& value : values) {
        out.str_(value);
    }
}

bool readStrings(core::ByteReader& in, vector<str>& values) {
    u32 count = 0;
    if (!readCount(in, count)) {
        return false;
    }
    values.resize(count);
    for (str& value : values) {
        if (!in.str_(value)) {
            return false;
        }
    }
    return true;
}

bool allBelow(const vector<u32>& values, size_t bound) {
    return std::all_of(values.begin(), values.end(),
                       [bound](u32 value) { return value < bound; });
}

std::optional<vector<u8>> readFile(const std::filesystem::path& path) {
    std::ifstream file { path, std::ios::binary | std::ios::ate };
    if (!file) {
        return std::nullopt;
    }
    const std::streamsize size = file.tellg();
    file.seekg(0);
    vector<u8> bytes(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!file) {
        return std::nullopt;
    }
    return bytes;
}

bool writeFile(const std::filesystem::path& path, const vector<u8>& bytes) {
    std::ofstream file { path, std::ios::binary | std::ios::trunc };
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(file);
}

} // namespace

MorphTarget makeMorphTarget(str name, std::span<const u32> vertices,
                            std::span<const Vec3> offsets, u32 vertexCount,
                            f32 epsilon) {
    MorphTarget target;
    target.name = std::move(name);
    f32 largest = 0.0f;
    vector<u32> kept;
    for (size_t i = 0; i < vertices.size(); ++i) {
        const Vec3& offset = offsets[i];
        const f32 extent = std::max({ std::abs(offset.x), std::abs(offset.y),
                                      std::abs(offset.z) });
        if (extent > epsilon) {
            kept.push_back(static_cast<u32>(i));
            largest = std::max(largest, extent);
        }
    }
    if (kept.empty()) {
        return target;
    }
    target.scale = largest / 32767.0f;
    const auto quantise = [&](f32 value) {
        return static_cast<i16>(std::lround(value / target.scale));
    };
    // Sparse costs 8 bytes an offset, dense 6 a vertex.
    const bool dense = kept.size() * 8 > size_t { vertexCount } * 6;
    if (dense) {
        target.deltas.assign(size_t { vertexCount } * 3, 0);
    } else {
        target.indices.reserve(kept.size());
        target.deltas.reserve(kept.size() * 3);
    }
    for (const u32 i : kept) {
        const Vec3& offset = offsets[i];
        if (dense) {
            const size_t at = size_t { vertices[i] } * 3;
            target.deltas[at] = quantise(offset.x);
            target.deltas[at + 1] = quantise(offset.y);
            target.deltas[at + 2] = quantise(offset.z);
        } else {
            target.indices.push_back(static_cast<u16>(vertices[i]));
            target.deltas.push_back(quantise(offset.x));
            target.deltas.push_back(quantise(offset.y));
            target.deltas.push_back(quantise(offset.z));
        }
    }
    return target;
}

std::optional<MorphTarget> parseTargetText(std::string_view text, str name,
                                           u32 vertexCount, f32 unitScale) {
    std::map<u32, Vec3> offsets; // ascending; a repeated vertex keeps its last
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const str line { text.substr(at, end - at) };
        at = end + 1;
        const size_t first = line.find_first_not_of(" \t\r");
        if (first == str::npos || line[first] == '#') {
            continue;
        }
        const char* cursor = line.c_str() + first;
        char* stop = nullptr;
        const unsigned long vertex = std::strtoul(cursor, &stop, 10);
        bool complete = stop != cursor;
        Vec3 offset { 0.0f };
        for (int c = 0; c < 3 && complete; ++c) {
            cursor = stop;
            offset[c] = static_cast<f32>(std::strtod(cursor, &stop));
            complete = stop != cursor;
        }
        if (!complete || vertex >= vertexCount) {
            return std::nullopt;
        }
        offsets[static_cast<u32>(vertex)] = offset * unitScale;
    }
    vector<u32> vertices;
    vector<Vec3> values;
    vertices.reserve(offsets.size());
    values.reserve(offsets.size());
    for (const auto& [vertex, offset] : offsets) {
        vertices.push_back(vertex);
        values.push_back(offset);
    }
    return makeMorphTarget(std::move(name), vertices, values, vertexCount);
}

void encodeCharacterBase(const CharacterBase& base, vector<u8>& out) {
    core::ByteWriter writer { out };
    writer.bytes(kBaseMagic, 4);
    writer.u32_(kCookedCharacterFormatVersion);

    writer.u32_(static_cast<u32>(base.positions.size()));
    for (const Vec3& position : base.positions) {
        writer.f32_(position.x);
        writer.f32_(position.y);
        writer.f32_(position.z);
    }
    writeIndices(writer, base.mirror);
    writer.u32_(static_cast<u32>(base.skin.size()));
    for (const SkinInfluences& skin : base.skin) {
        for (const u8 bone : skin.bones) {
            writer.u8_(bone);
        }
        for (const f32 weight : skin.weights) {
            writer.f32_(weight);
        }
    }
    writeIndices(writer, base.renderBase);
    writer.u32_(static_cast<u32>(base.renderUv.size()));
    for (const Vec2& uv : base.renderUv) {
        writer.f32_(uv.x);
        writer.f32_(uv.y);
    }
    writeIndices(writer, base.indices);

    writer.u32_(static_cast<u32>(base.sections.size()));
    for (const Section& section : base.sections) {
        writer.str_(section.name);
        writer.u32_(section.firstIndex);
        writer.u32_(section.indexCount);
    }
    writer.u32_(static_cast<u32>(base.groups.size()));
    for (const VertexGroup& group : base.groups) {
        writer.str_(group.name);
        writer.u32_(static_cast<u32>(group.ranges.size()));
        for (const auto& [first, last] : group.ranges) {
            writer.u32_(first);
            writer.u32_(last);
        }
    }
    writer.u32_(static_cast<u32>(base.bones.size()));
    for (const BaseBone& bone : base.bones) {
        writer.str_(bone.name);
        writer.i32_(bone.parent);
        writeIndices(writer, bone.head);
        writeIndices(writer, bone.tail);
        writer.f32_(bone.roll);
    }
    writer.u32_(static_cast<u32>(base.macroAxes.size()));
    for (const MacroAxis& axis : base.macroAxes) {
        writer.str_(axis.name);
        writer.u32_(static_cast<u32>(axis.parts.size()));
        for (const MacroPart& part : axis.parts) {
            writer.f32_(part.lowest);
            writer.f32_(part.highest);
            writer.str_(part.low);
            writer.str_(part.high);
        }
    }
    writeStrings(writer, base.blendComponents);
}

std::optional<CharacterBase> decodeCharacterBase(std::span<const u8> bytes) {
    core::ByteReader in { bytes };
    char magic[4] = {};
    u32 version = 0;
    if (!in.bytes_(magic, 4) || std::memcmp(magic, kBaseMagic, 4) != 0 ||
        !in.u32_(version) || version != kCookedCharacterFormatVersion) {
        return std::nullopt;
    }
    CharacterBase base;
    u32 count = 0;

    if (!readCount(in, count) || in.remaining() < size_t { count } * 12) {
        return std::nullopt;
    }
    base.positions.resize(count);
    for (Vec3& position : base.positions) {
        in.f32_(position.x);
        in.f32_(position.y);
        in.f32_(position.z);
    }
    const size_t vertexCount = base.positions.size();
    if (!readIndices(in, base.mirror) || base.mirror.size() != vertexCount ||
        !allBelow(base.mirror, vertexCount)) {
        return std::nullopt;
    }
    if (!readCount(in, count) || count != vertexCount ||
        in.remaining() < size_t { count } * 20) {
        return std::nullopt;
    }
    base.skin.resize(count);
    for (SkinInfluences& skin : base.skin) {
        for (u8& bone : skin.bones) {
            in.u8_(bone);
        }
        for (f32& weight : skin.weights) {
            in.f32_(weight);
        }
    }
    if (!readIndices(in, base.renderBase) ||
        !allBelow(base.renderBase, vertexCount)) {
        return std::nullopt;
    }
    const size_t renderCount = base.renderBase.size();
    if (!readCount(in, count) || count != renderCount ||
        in.remaining() < size_t { count } * 8) {
        return std::nullopt;
    }
    base.renderUv.resize(count);
    for (Vec2& uv : base.renderUv) {
        in.f32_(uv.x);
        in.f32_(uv.y);
    }
    if (!readIndices(in, base.indices) || base.indices.size() % 3 != 0 ||
        !allBelow(base.indices, renderCount)) {
        return std::nullopt;
    }

    if (!readCount(in, count)) {
        return std::nullopt;
    }
    base.sections.resize(count);
    for (Section& section : base.sections) {
        if (!in.str_(section.name) || !in.u32_(section.firstIndex) ||
            !in.u32_(section.indexCount) ||
            size_t { section.firstIndex } + section.indexCount >
                base.indices.size()) {
            return std::nullopt;
        }
    }
    if (!readCount(in, count)) {
        return std::nullopt;
    }
    base.groups.resize(count);
    for (VertexGroup& group : base.groups) {
        u32 ranges = 0;
        if (!in.str_(group.name) || !readCount(in, ranges)) {
            return std::nullopt;
        }
        group.ranges.resize(ranges);
        for (auto& [first, last] : group.ranges) {
            if (!in.u32_(first) || !in.u32_(last) || first > last ||
                last >= vertexCount) {
                return std::nullopt;
            }
        }
    }
    if (!readCount(in, count) || count > 255) {
        return std::nullopt;
    }
    base.bones.resize(count);
    for (size_t i = 0; i < base.bones.size(); ++i) {
        BaseBone& bone = base.bones[i];
        if (!in.str_(bone.name) || !in.i32_(bone.parent) ||
            !readIndices(in, bone.head) || !readIndices(in, bone.tail) ||
            !in.f32_(bone.roll) || bone.parent >= static_cast<i32>(i) ||
            bone.head.empty() || bone.tail.empty() ||
            !allBelow(bone.head, vertexCount) ||
            !allBelow(bone.tail, vertexCount)) {
            return std::nullopt;
        }
    }
    for (const SkinInfluences& skin : base.skin) {
        for (const u8 bone : skin.bones) {
            if (bone >= base.bones.size()) {
                return std::nullopt;
            }
        }
    }
    if (!readCount(in, count)) {
        return std::nullopt;
    }
    base.macroAxes.resize(count);
    for (MacroAxis& axis : base.macroAxes) {
        u32 parts = 0;
        if (!in.str_(axis.name) || !readCount(in, parts)) {
            return std::nullopt;
        }
        axis.parts.resize(parts);
        for (MacroPart& part : axis.parts) {
            if (!in.f32_(part.lowest) || !in.f32_(part.highest) ||
                !in.str_(part.low) || !in.str_(part.high)) {
                return std::nullopt;
            }
        }
    }
    if (!readStrings(in, base.blendComponents) || in.remaining() != 0) {
        return std::nullopt;
    }
    return base;
}

void encodeMorphPack(const MorphPack& pack, vector<u8>& out) {
    core::ByteWriter writer { out };
    writer.bytes(kPackMagic, 4);
    writer.u32_(kCookedCharacterFormatVersion);
    writer.u32_(pack.vertexCount);
    writer.u32_(static_cast<u32>(pack.targets.size()));
    for (const MorphTarget& target : pack.targets) {
        writer.str_(target.name);
        writeStrings(writer, target.components);
        writer.f32_(target.scale);
        writer.u32_(static_cast<u32>(target.indices.size()));
        for (const u16 index : target.indices) {
            writer.u16_(index);
        }
        writer.u32_(static_cast<u32>(target.deltas.size()));
        for (const i16 delta : target.deltas) {
            writer.u16_(static_cast<u16>(delta));
        }
    }
}

std::optional<MorphPack> decodeMorphPack(std::span<const u8> bytes) {
    core::ByteReader in { bytes };
    char magic[4] = {};
    u32 version = 0;
    MorphPack pack;
    u32 count = 0;
    if (!in.bytes_(magic, 4) || std::memcmp(magic, kPackMagic, 4) != 0 ||
        !in.u32_(version) || version != kCookedCharacterFormatVersion ||
        !in.u32_(pack.vertexCount) || pack.vertexCount > 65536 ||
        !readCount(in, count)) {
        return std::nullopt;
    }
    pack.targets.resize(count);
    for (MorphTarget& target : pack.targets) {
        u32 indices = 0;
        u32 deltas = 0;
        if (!in.str_(target.name) || !readStrings(in, target.components) ||
            !in.f32_(target.scale) || !readCount(in, indices) ||
            in.remaining() < size_t { indices } * 2) {
            return std::nullopt;
        }
        target.indices.resize(indices);
        for (u16& index : target.indices) {
            in.u16_(index);
            if (index >= pack.vertexCount) {
                return std::nullopt;
            }
        }
        if (!readCount(in, deltas) || in.remaining() < size_t { deltas } * 2) {
            return std::nullopt;
        }
        // Sparse: one offset an index. Dense: one a vertex, or none at all.
        const size_t offsets = indices > 0 ? indices
                               : deltas > 0 ? pack.vertexCount : 0;
        if (deltas != offsets * 3) {
            return std::nullopt;
        }
        target.deltas.resize(deltas);
        for (i16& delta : target.deltas) {
            u16 bits = 0;
            in.u16_(bits);
            delta = static_cast<i16>(bits);
        }
    }
    if (in.remaining() != 0) {
        return std::nullopt;
    }
    return pack;
}

bool saveCharacterBase(const std::filesystem::path& path,
                       const CharacterBase& base) {
    vector<u8> bytes;
    encodeCharacterBase(base, bytes);
    if (!writeFile(path, bytes)) {
        LOG_ERROR("saveCharacterBase: cannot write {}", path.string());
        return false;
    }
    return true;
}

std::optional<CharacterBase> loadCharacterBase(
    const std::filesystem::path& path) {
    const auto bytes = readFile(path);
    if (!bytes) {
        LOG_ERROR("loadCharacterBase: cannot open {}", path.string());
        return std::nullopt;
    }
    auto base = decodeCharacterBase(*bytes);
    if (!base) {
        LOG_ERROR("loadCharacterBase: not a MCHR v{} file: {}",
                  kCookedCharacterFormatVersion, path.string());
    }
    return base;
}

bool saveMorphPack(const std::filesystem::path& path, const MorphPack& pack) {
    vector<u8> bytes;
    encodeMorphPack(pack, bytes);
    if (!writeFile(path, bytes)) {
        LOG_ERROR("saveMorphPack: cannot write {}", path.string());
        return false;
    }
    return true;
}

std::optional<MorphPack> loadMorphPack(const std::filesystem::path& path) {
    const auto bytes = readFile(path);
    if (!bytes) {
        LOG_ERROR("loadMorphPack: cannot open {}", path.string());
        return std::nullopt;
    }
    auto pack = decodeMorphPack(*bytes);
    if (!pack) {
        LOG_ERROR("loadMorphPack: not a MMRP v{} file: {}",
                  kCookedCharacterFormatVersion, path.string());
    }
    return pack;
}

} // namespace character
