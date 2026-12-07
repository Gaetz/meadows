#pragma once

#include <algorithm>
#include <cstring>

#include "engine/core/Defines.hpp"

namespace render::terraingen {

// The open set of a flood or of a route search: a 4-ary min-heap of
// (level, cell) packed in one integer that orders like the pair — the
// level's bits made monotone, the cell index below them. Same pops, in
// the same order, as a priority queue of pairs; a third of its compares
// and no pointer chasing.
inline u64 floodKey(f32 level, u32 cell) {
    u32 bits = 0;
    const f32 value = level == 0.0f ? 0.0f : level; // -0 orders as +0
    std::memcpy(&bits, &value, sizeof(bits));
    bits = (bits & 0x80000000u) ? ~bits : (bits | 0x80000000u);
    return (static_cast<u64>(bits) << 32) | cell;
}

// The level a key was packed with.
inline f32 floodLevel(u64 key) {
    u32 bits = static_cast<u32>(key >> 32);
    bits = (bits & 0x80000000u) ? (bits & 0x7fffffffu) : ~bits;
    f32 level = 0.0f;
    std::memcpy(&level, &bits, sizeof(level));
    return level;
}

class FloodHeap {
public:
    explicit FloodHeap(size_t reserve) { keys.reserve(reserve); }
    bool empty() const { return keys.empty(); }
    void push(u64 key) {
        size_t at = keys.size();
        keys.push_back(key);
        while (at > 0) {
            const size_t parent = (at - 1) / 4;
            if (keys[parent] <= key) {
                break;
            }
            keys[at] = keys[parent];
            at = parent;
        }
        keys[at] = key;
    }
    u64 pop() {
        const u64 top = keys.front();
        const u64 last = keys.back();
        keys.pop_back();
        const size_t count = keys.size();
        if (count > 0) {
            size_t at = 0;
            for (;;) {
                const size_t first = 4 * at + 1;
                if (first >= count) {
                    break;
                }
                size_t least = first;
                const size_t end = std::min(first + 4, count);
                for (size_t child = first + 1; child < end; ++child) {
                    if (keys[child] < keys[least]) {
                        least = child;
                    }
                }
                if (last <= keys[least]) {
                    break;
                }
                keys[at] = keys[least];
                at = least;
            }
            keys[at] = last;
        }
        return top;
    }

private:
    vector<u64> keys;
};

} // namespace render::terraingen
