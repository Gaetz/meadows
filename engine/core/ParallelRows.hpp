#pragma once

#include <algorithm>
#include <atomic>
#include <thread>

#include "engine/core/Defines.hpp"

// A row-parallel loop for PURE per-row work: the analytic fields of a
// bake (each row a function of its coordinates alone, writing its own
// cells). `fn(row)` runs once per row, on the calling thread and on
// short-lived helper threads; the result is the sequential loop's, bit
// for bit, because no row reads what another writes. Not for the frame
// thread: it holds its caller until every row is done.

namespace core {

// An upper bound on the threads of every parallel loop of a bake
// (parallelRows, the JobSystem's default worker count, the master
// network's cells); 0 = none. A bake's bytes must not depend on it
// (docs/DETERMINISM.md): `cooker --threads 1` is the proof.
inline std::atomic<u32>& parallelLimit() {
    static std::atomic<u32> limit { 0 };
    return limit;
}

// `batch`: rows a thread takes at a time (1 when a row is seconds of
// work, like one route among a handful).
template <typename Fn>
void parallelRows(u32 rows, Fn&& fn, u32 batch = 8) {
    const u32 hardware = std::max(1u, std::thread::hardware_concurrency());
    // Two cores left to the frame and the audio of a game that bakes in
    // the background.
    const u32 limit = parallelLimit().load(std::memory_order_relaxed);
    const u32 threads =
        std::min({ hardware > 2 ? hardware - 2 : 1u, 16u, rows,
                   limit > 0 ? limit : 16u });
    if (threads <= 1) {
        for (u32 row = 0; row < rows; ++row) {
            fn(row);
        }
        return;
    }
    batch = std::max(batch, 1u);
    std::atomic<u32> next { 0 };
    const auto work = [&] {
        for (;;) {
            const u32 begin = next.fetch_add(batch);
            if (begin >= rows) {
                return;
            }
            const u32 end = std::min(begin + batch, rows);
            for (u32 row = begin; row < end; ++row) {
                fn(row);
            }
        }
    };
    vector<std::thread> helpers;
    helpers.reserve(threads - 1);
    for (u32 t = 0; t + 1 < threads; ++t) {
        helpers.emplace_back(work);
    }
    work();
    for (std::thread& helper : helpers) {
        helper.join();
    }
}

} // namespace core
