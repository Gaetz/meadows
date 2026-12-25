#include "engine/core/DiskCache.hpp"

#include <algorithm>
#include <system_error>

namespace core {

namespace fs = std::filesystem;

void touchCached(const fs::path& file) {
    std::error_code ignored;
    fs::last_write_time(file, fs::file_time_type::clock::now(), ignored);
}

u64 trimCache(const fs::path& folder, std::string_view extension, u64 most) {
    struct File {
        fs::file_time_type used;
        fs::path path;
        u64 bytes;
    };
    vector<File> files;
    u64 total = 0;
    std::error_code error;
    for (fs::directory_iterator it { folder, error }, end; !error && it != end;
         it.increment(error)) {
        std::error_code gone;
        if (!it->is_regular_file(gone) || it->is_symlink(gone) ||
            it->path().extension() != fs::path(extension)) {
            continue;
        }
        const u64 bytes = it->file_size(gone);
        const fs::file_time_type used = it->last_write_time(gone);
        if (gone) {
            continue;
        }
        files.push_back({ used, it->path(), bytes });
        total += bytes;
    }
    if (total <= most) {
        return 0;
    }
    std::sort(files.begin(), files.end(), [](const File& a, const File& b) {
        return a.used != b.used ? a.used < b.used : a.path < b.path;
    });
    const u64 target = most - most / 10;
    u64 removed = 0;
    for (const File& file : files) {
        if (total - removed <= target) {
            break;
        }
        std::error_code held;
        if (fs::remove(file.path, held)) {
            removed += file.bytes;
        }
    }
    return removed;
}

} // namespace core
