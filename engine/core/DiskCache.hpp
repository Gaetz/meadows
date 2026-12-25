#pragma once

#include <filesystem>
#include <string_view>

#include "engine/core/Defines.hpp"

namespace core {

// A folder of files that can all be made again, held under a size. Its last
// use is a file's own write time: whoever reads one says so (touchCached).
// Both may run on a worker, beside readers and writers of the folder: a file
// that is gone is a file to make again.

void touchCached(const std::filesystem::path& file);

// Over `most` bytes, removes the files of that extension (".fcl") that were
// used the longest ago, down to nine tenths of `most`. Nothing else in the
// folder is counted or touched. Returns the bytes removed.
u64 trimCache(const std::filesystem::path& folder, std::string_view extension,
              u64 most);

} // namespace core
