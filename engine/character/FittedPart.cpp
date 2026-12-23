#include "engine/character/FittedPart.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

#include "engine/core/BinaryArchive.hpp"
#include "engine/core/Log.hpp"

namespace character {

namespace {

constexpr char kMagic[4] = { 'M', 'F', 'I', 'T' };
constexpr u32 kMaxCount = 16u * 1024u * 1024u;

// Calls `fn(line)` for every line of `text`, end-of-line characters off.
template<typename Fn>
void forEachLine(std::string_view text, Fn&& fn) {
    size_t at = 0;
    while (at <= text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view line = text.substr(at, end - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' ||
                                 line.back() == '\t')) {
            line.remove_suffix(1);
        }
        fn(line);
        at = end + 1;
    }
}

vector<str> words(std::string_view line) {
    vector<str> out;
    size_t at = 0;
    while (at < line.size()) {
        while (at < line.size() && (line[at] == ' ' || line[at] == '\t')) {
            ++at;
        }
        size_t end = at;
        while (end < line.size() && line[end] != ' ' && line[end] != '\t') {
            ++end;
        }
        if (end > at) {
            out.emplace_back(line.substr(at, end - at));
        }
        at = end;
    }
    return out;
}

bool isNumber(const str& word) {
    char* end = nullptr;
    std::strtod(word.c_str(), &end);
    return end != word.c_str() && *end == '\0';
}

} // namespace

void fitPart(const FittedPart& part, std::span<const Vec3> basePositions,
             vector<Vec3>& out) {
    Vec3 scale { 1.0f };
    for (int axis = 0; axis < 3; ++axis) {
        const ScaleSpan& span = part.scale[static_cast<size_t>(axis)];
        if (span.reference > 0.0f && span.from < basePositions.size() &&
            span.to < basePositions.size()) {
            scale[axis] = std::abs(basePositions[span.to][axis] -
                                   basePositions[span.from][axis]) /
                          span.reference;
        }
    }
    out.assign(part.vertices.size(), Vec3 { 0.0f });
    for (size_t v = 0; v < part.vertices.size(); ++v) {
        const FittedVertex& vertex = part.vertices[v];
        if (vertex.base[0] >= basePositions.size() ||
            vertex.base[1] >= basePositions.size() ||
            vertex.base[2] >= basePositions.size()) {
            continue;
        }
        out[v] = basePositions[vertex.base[0]] * vertex.weights[0] +
                 basePositions[vertex.base[1]] * vertex.weights[1] +
                 basePositions[vertex.base[2]] * vertex.weights[2] +
                 vertex.offset * scale;
    }
}

std::optional<FittedPart> parseFittedPart(std::string_view mhclo,
                                          std::string_view obj,
                                          f32 unitScale) {
    FittedPart part;
    enum class Section { Header, Vertices, Hidden };
    Section section = Section::Header;
    bool failed = false;
    forEachLine(mhclo, [&](std::string_view line) {
        const vector<str> fields = words(line);
        if (fields.empty()) {
            section = Section::Header; // a blank line closes a section
            return;
        }
        const str& key = fields[0];
        if (key[0] == '#' || key == "material" ||
            key.starts_with("vertexboneweights")) {
            return; // legal anywhere, the vertex block included
        }
        if (section == Section::Vertices && isNumber(key)) {
            FittedVertex vertex;
            if (fields.size() == 1) {
                vertex.base = { static_cast<u32>(std::atoi(key.c_str())), 0, 0 };
                vertex.base[1] = vertex.base[2] = vertex.base[0];
            } else if (fields.size() >= 9) {
                for (size_t i = 0; i < 3; ++i) {
                    vertex.base[i] =
                        static_cast<u32>(std::atoi(fields[i].c_str()));
                    vertex.weights[i] =
                        static_cast<f32>(std::atof(fields[3 + i].c_str()));
                    vertex.offset[static_cast<int>(i)] =
                        static_cast<f32>(std::atof(fields[6 + i].c_str())) *
                        unitScale;
                }
            } else {
                failed = true;
                return;
            }
            part.vertices.push_back(vertex);
            return;
        }
        if (section == Section::Hidden && isNumber(key)) {
            // "a - b" runs and lone indices, any number a line.
            for (size_t i = 0; i < fields.size(); ++i) {
                if (!isNumber(fields[i])) {
                    continue;
                }
                const u32 first = static_cast<u32>(std::atoi(fields[i].c_str()));
                u32 last = first;
                if (i + 2 < fields.size() && fields[i + 1] == "-" &&
                    isNumber(fields[i + 2])) {
                    last = static_cast<u32>(std::atoi(fields[i + 2].c_str()));
                    i += 2;
                }
                part.hidden.emplace_back(std::min(first, last),
                                         std::max(first, last));
            }
            return;
        }
        // Anything else closes the section it interrupts, then is read as
        // a key.
        section = Section::Header;
        if (key == "verts") {
            section = Section::Vertices;
        } else if (key == "delete_verts") {
            section = Section::Hidden;
        } else if ((key == "x_scale" || key == "y_scale" || key == "z_scale") &&
                   fields.size() >= 4) {
            ScaleSpan& span = part.scale[static_cast<size_t>(key[0] - 'x')];
            span.from = static_cast<u32>(std::atoi(fields[1].c_str()));
            span.to = static_cast<u32>(std::atoi(fields[2].c_str()));
            span.reference =
                static_cast<f32>(std::atof(fields[3].c_str())) * unitScale;
        }
    });
    if (failed || part.vertices.empty()) {
        return std::nullopt;
    }

    // The mesh: only its UVs and faces are kept, the positions come from
    // the binding.
    vector<Vec2> uvs;
    u32 objVertices = 0;
    std::map<std::pair<u32, u32>, u32> renderVertex;
    forEachLine(obj, [&](std::string_view line) {
        if (line.starts_with("v ")) {
            ++objVertices;
        } else if (line.starts_with("vt ")) {
            const vector<str> fields = words(line);
            if (fields.size() >= 3) {
                // OBJ puts the origin bottom-left, the engine top-left.
                uvs.push_back({ static_cast<f32>(std::atof(fields[1].c_str())),
                                1.0f - static_cast<f32>(
                                           std::atof(fields[2].c_str())) });
            }
        } else if (line.starts_with("f ")) {
            const vector<str> fields = words(line);
            vector<u32> corners;
            for (size_t i = 1; i < fields.size(); ++i) {
                const size_t slash = fields[i].find('/');
                const u32 vertex = static_cast<u32>(
                    std::atoi(fields[i].substr(0, slash).c_str()) - 1);
                const u32 uv =
                    slash != str::npos
                        ? static_cast<u32>(
                              std::atoi(fields[i].c_str() + slash + 1) - 1)
                        : ~0u;
                if (vertex >= part.vertices.size()) {
                    failed = true;
                    return;
                }
                const auto [it, added] = renderVertex.emplace(
                    std::pair { vertex, uv },
                    static_cast<u32>(part.renderVertex.size()));
                if (added) {
                    part.renderVertex.push_back(vertex);
                    part.renderUv.push_back(uv < uvs.size() ? uvs[uv]
                                                            : Vec2 { 0.0f });
                }
                corners.push_back(it->second);
            }
            for (size_t c = 1; c + 1 < corners.size(); ++c) {
                part.indices.push_back(corners[0]);
                part.indices.push_back(corners[c]);
                part.indices.push_back(corners[c + 1]);
            }
        }
    });
    if (failed || objVertices != part.vertices.size() ||
        part.indices.empty()) {
        return std::nullopt;
    }
    return part;
}

void encodeFittedPart(const FittedPart& part, vector<u8>& out) {
    core::ByteWriter writer { out };
    writer.bytes(kMagic, 4);
    writer.u32_(kFittedPartFormatVersion);
    writer.u32_(static_cast<u32>(part.vertices.size()));
    for (const FittedVertex& vertex : part.vertices) {
        for (size_t i = 0; i < 3; ++i) {
            writer.u32_(vertex.base[i]);
        }
        for (size_t i = 0; i < 3; ++i) {
            writer.f32_(vertex.weights[i]);
        }
        writer.f32_(vertex.offset.x);
        writer.f32_(vertex.offset.y);
        writer.f32_(vertex.offset.z);
    }
    for (const ScaleSpan& span : part.scale) {
        writer.u32_(span.from);
        writer.u32_(span.to);
        writer.f32_(span.reference);
    }
    writer.u32_(static_cast<u32>(part.renderVertex.size()));
    for (size_t r = 0; r < part.renderVertex.size(); ++r) {
        writer.u32_(part.renderVertex[r]);
        writer.f32_(part.renderUv[r].x);
        writer.f32_(part.renderUv[r].y);
    }
    writer.u32_(static_cast<u32>(part.indices.size()));
    for (const u32 index : part.indices) {
        writer.u32_(index);
    }
    writer.u32_(static_cast<u32>(part.hidden.size()));
    for (const auto& [first, last] : part.hidden) {
        writer.u32_(first);
        writer.u32_(last);
    }
}

std::optional<FittedPart> decodeFittedPart(std::span<const u8> bytes,
                                           u32 baseVertexCount) {
    core::ByteReader in { bytes };
    char magic[4] = {};
    u32 version = 0;
    u32 count = 0;
    if (!in.bytes_(magic, 4) || std::memcmp(magic, kMagic, 4) != 0 ||
        !in.u32_(version) || version != kFittedPartFormatVersion ||
        !in.u32_(count) || count > kMaxCount ||
        in.remaining() < size_t { count } * 36) {
        return std::nullopt;
    }
    FittedPart part;
    part.vertices.resize(count);
    const auto inBase = [baseVertexCount](u32 vertex) {
        return baseVertexCount == 0 || vertex < baseVertexCount;
    };
    for (FittedVertex& vertex : part.vertices) {
        for (size_t i = 0; i < 3; ++i) {
            in.u32_(vertex.base[i]);
            if (!inBase(vertex.base[i])) {
                return std::nullopt;
            }
        }
        for (size_t i = 0; i < 3; ++i) {
            in.f32_(vertex.weights[i]);
        }
        in.f32_(vertex.offset.x);
        in.f32_(vertex.offset.y);
        in.f32_(vertex.offset.z);
    }
    for (ScaleSpan& span : part.scale) {
        if (!in.u32_(span.from) || !in.u32_(span.to) ||
            !in.f32_(span.reference) || !inBase(span.from) ||
            !inBase(span.to)) {
            return std::nullopt;
        }
    }
    if (!in.u32_(count) || count > kMaxCount ||
        in.remaining() < size_t { count } * 12) {
        return std::nullopt;
    }
    part.renderVertex.resize(count);
    part.renderUv.resize(count);
    for (size_t r = 0; r < count; ++r) {
        in.u32_(part.renderVertex[r]);
        in.f32_(part.renderUv[r].x);
        in.f32_(part.renderUv[r].y);
        if (part.renderVertex[r] >= part.vertices.size()) {
            return std::nullopt;
        }
    }
    if (!in.u32_(count) || count > kMaxCount || count % 3 != 0 ||
        in.remaining() < size_t { count } * 4) {
        return std::nullopt;
    }
    part.indices.resize(count);
    for (u32& index : part.indices) {
        in.u32_(index);
        if (index >= part.renderVertex.size()) {
            return std::nullopt;
        }
    }
    if (!in.u32_(count) || count > kMaxCount ||
        in.remaining() != size_t { count } * 8) {
        return std::nullopt;
    }
    part.hidden.resize(count);
    for (auto& [first, last] : part.hidden) {
        in.u32_(first);
        in.u32_(last);
    }
    return part;
}

bool saveFittedPart(const std::filesystem::path& path,
                    const FittedPart& part) {
    vector<u8> bytes;
    encodeFittedPart(part, bytes);
    std::ofstream file { path, std::ios::binary | std::ios::trunc };
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        LOG_ERROR("saveFittedPart: cannot write {}", path.string());
        return false;
    }
    return true;
}

std::optional<FittedPart> loadFittedPart(const std::filesystem::path& path,
                                         u32 baseVertexCount) {
    std::ifstream file { path, std::ios::binary | std::ios::ate };
    if (!file) {
        LOG_ERROR("loadFittedPart: cannot open {}", path.string());
        return std::nullopt;
    }
    const std::streamsize size = file.tellg();
    file.seekg(0);
    vector<u8> bytes(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    auto part = file ? decodeFittedPart(bytes, baseVertexCount) : std::nullopt;
    if (!part) {
        LOG_ERROR("loadFittedPart: not a MFIT v{} file for this base: {}",
                  kFittedPartFormatVersion, path.string());
    }
    return part;
}

} // namespace character
