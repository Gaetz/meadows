#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <fstream>

#include "engine/core/DiskCache.hpp"

namespace fs = std::filesystem;

TEST_CASE("disk cache: the files unused the longest go first, and no others") {
    const fs::path dir = fs::temp_directory_path() / "meadows-disk-cache-test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto write = [&](const char* name, i32 hoursAgo) {
        std::ofstream(dir / name, std::ios::binary) << str(1000, 'x');
        fs::last_write_time(dir / name, fs::file_time_type::clock::now() -
                                            std::chrono::hours(hoursAgo));
    };
    for (i32 i = 0; i < 10; ++i) {
        write((std::to_string(i) + ".fcl").c_str(), 100 - i);
    }
    write("notes.txt", 1000); // not of this cache
    // Under its size: nothing moves.
    CHECK(core::trimCache(dir, ".fcl", 10000) == 0);
    // The oldest is read again: it is the newest now.
    core::touchCached(dir / "0.fcl");
    // Over it: down to nine tenths, so to 4 files of 1000 under 5000.
    CHECK(core::trimCache(dir, ".fcl", 5000) == 6000);
    CHECK(fs::exists(dir / "notes.txt"));
    CHECK(fs::exists(dir / "0.fcl"));
    for (i32 i = 1; i < 10; ++i) {
        CHECK(fs::exists(dir / (std::to_string(i) + ".fcl")) == (i >= 7));
    }
    // A folder that is not there, a file that is gone: nothing to do.
    CHECK(core::trimCache(dir / "none", ".fcl", 0) == 0);
    core::touchCached(dir / "1.fcl");
    CHECK_FALSE(fs::exists(dir / "1.fcl"));
    fs::remove_all(dir);
}
