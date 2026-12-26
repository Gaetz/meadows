#include "game/TerrainCacheSweep.hpp"

#include <cstdio>
#include <system_error>

#include "engine/core/DiskCache.hpp"
#include "engine/terrain/generation/TileBake.hpp"

namespace game {

namespace fs = std::filesystem;

namespace {

// Four continent grounds meet at a corner, 134 MB each; as many again for
// the parameters tried last.
constexpr u64 kContinentBytes = u64 { 1100 } * 1000 * 1000;

// The version in "<head><numbers>_v<N>.<extension>", the numbers read by
// `format`, when nothing else is in the name.
bool versionOf(const str& name, const char* format, u32& version) {
    i32 x = 0;
    i32 z = 0;
    int read = 0;
    return std::sscanf(name.c_str(), format, &x, &z, &version, &read) == 3 &&
           read == static_cast<int>(name.size());
}

bool isStale(const str& name) {
    u32 version = 0;
    if (versionOf(name, "tile_%d_%d_v%u.trg%n", version) ||
        versionOf(name, "tile_%d_%d_v%u.twb%n", version)) {
        return version < render::terraingen::kTileBakeVersion;
    }
    return versionOf(name, "s1_%d_%d_v%u.bin%n", version);
}

u64 removeStale(const fs::path& folder) {
    vector<fs::path> stale;
    std::error_code error;
    for (fs::directory_iterator it { folder, error }, end; !error && it != end;
         it.increment(error)) {
        std::error_code gone;
        if (it->is_regular_file(gone) && !it->is_symlink(gone) &&
            isStale(it->path().filename().string())) {
            stale.push_back(it->path());
        }
    }
    u64 removed = 0;
    for (const fs::path& file : stale) {
        std::error_code held;
        const u64 bytes = fs::file_size(file, held);
        if (!held && fs::remove(file, held)) {
            removed += bytes;
        }
    }
    return removed;
}

} // namespace

u64 sweepTerrainCache(const fs::path& seedFolder) {
    u64 removed = removeStale(seedFolder);
    vector<fs::path> maps;
    std::error_code error;
    for (fs::directory_iterator it { seedFolder, error }, end;
         !error && it != end; it.increment(error)) {
        std::error_code gone;
        if (it->is_directory(gone) && !it->is_symlink(gone) &&
            it->path().filename().string().starts_with("map_")) {
            maps.push_back(it->path());
        }
    }
    for (const fs::path& map : maps) {
        removed += removeStale(map);
    }
    return removed + core::trimCache(seedFolder, ".bin", kContinentBytes);
}

} // namespace game
