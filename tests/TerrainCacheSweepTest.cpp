#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

#include "engine/terrain/generation/TileBake.hpp"
#include "game/TerrainCacheSweep.hpp"

namespace fs = std::filesystem;

TEST_CASE("terrain cache: the sweep takes the older bakes, and only them") {
    const fs::path dir = fs::temp_directory_path() / "meadows-sweep-test";
    fs::remove_all(dir);
    fs::create_directories(dir / "map_0_-1");
    fs::create_directories(dir / "notes");
    const u32 now = render::terraingen::kTileBakeVersion;
    const auto write = [&](const str& name) {
        std::ofstream(dir / name, std::ios::binary) << str(100, 'x');
        return dir / name;
    };
    const str current = "_v" + std::to_string(now);
    const str older = "_v" + std::to_string(now - 1);
    const vector<fs::path> dead {
        write("map_0_-1/tile_0_-1" + older + ".trg"),
        write("map_0_-1/tile_0_-1_v9.twb"),
        write("tile_-14_-5_v33.trg"),
        write("s1_-1_4_v30.bin"),
    };
    const vector<fs::path> alive {
        write("map_0_-1/tile_0_-1" + current + ".trg"),
        write("map_0_-1/tile_0_-1" + current + ".twb"),
        // A newer build's, and what is not a slice's name.
        write("map_0_-1/tile_0_-1_v" + std::to_string(now + 1) + ".trg"),
        write("map_0_-1/tile_0_-1" + older + ".trg.keep"),
        write("map_0_-1/overview.bin"),
        write("map_0_-1/manifest.txt"),
        write("continent_0_0_83032644cce9ecc7.bin"),
        write("network_0_0_235503620548d3d3.bin"),
        write("archipel-v4.png"),
        write("notes/tile_0_0_v9.trg"),
    };
    CHECK(game::sweepTerrainCache(dir) == 400);
    for (const fs::path& file : dead) {
        CHECK_FALSE(fs::exists(file));
    }
    for (const fs::path& file : alive) {
        CHECK(fs::exists(file));
    }
    CHECK(game::sweepTerrainCache(dir) == 0);
    CHECK(game::sweepTerrainCache(dir / "none") == 0);
    fs::remove_all(dir);
}
