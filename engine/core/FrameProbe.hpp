#pragma once

#include <cstring>
#include <string>

#include "engine/core/Clock.hpp"
#include "engine/core/Defines.hpp"

namespace core {

// Per-frame CPU block breakdown (dev tool). Wrap the frame's suspect
// blocks in Scopes; the perf HUD reads currentEntries() for its CPU
// column and rows() for the windowed table. Overhead: a few dozen
// steady_clock reads per frame, no allocation after warm-up.
//
// Scopes may nest: a row is the time spent inside ITS scope, children
// included, so rows do not sum to the frame. The frame period (one
// beginFrame to the next: update + render + UI + present) is the row
// named kFramePeriod.
class FrameProbe {
public:
    static constexpr u32 kWindowFrames = 120;
    static constexpr const char* kFramePeriod = "frame";

    void beginFrame() {
        const TimePoint now = clockNow();
        if (started) {
            entries.push_back(
                { kFramePeriod,
                  std::chrono::duration<f64, std::milli>(now - frameStart)
                      .count() });
            foldFrame();
        }
        started = true;
        frameStart = now;
        entries.clear();
    }

    class Scope {
    public:
        Scope(FrameProbe& probe, const char* name)
            : probe { probe }, name { name }, start { clockNow() } {}
        ~Scope() {
            probe.entries.push_back({ name, millisecondsSince(start) });
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        FrameProbe& probe;
        const char* name;
        TimePoint start;
    };

    struct Entry {
        const char* name;
        f64 ms;
    };
    // The current frame's scopes so far — the perf HUD reads this for
    // its CPU column (valid between the scopes and beginFrame; names are
    // static literals).
    const vector<Entry>& currentEntries() const { return entries; }

    // One scope name over the last COMPLETED window of kWindowFrames
    // frames. A frame in which the scope never opened counts as zero.
    struct Row {
        const char* name { nullptr };
        f64 averageMs { 0.0 };
        f64 maxMs { 0.0 };
    };
    // Empty until the first window closes. Order = first appearance.
    const vector<Row>& rows() const { return published; }

private:
    struct Accum {
        const char* name;
        f64 sumMs;
        f64 maxMs;
        f64 frameMs; // this frame's total (a scope may open several times)
    };

    void foldFrame() {
        for (Accum& accum : window) {
            accum.frameMs = 0.0;
        }
        for (const Entry& entry : entries) {
            Accum* slot = nullptr;
            for (Accum& accum : window) {
                if (accum.name == entry.name ||
                    std::strcmp(accum.name, entry.name) == 0) {
                    slot = &accum;
                    break;
                }
            }
            if (!slot) {
                window.push_back({ entry.name, 0.0, 0.0, 0.0 });
                slot = &window.back();
            }
            slot->frameMs += entry.ms;
        }
        for (Accum& accum : window) {
            accum.sumMs += accum.frameMs;
            accum.maxMs = accum.frameMs > accum.maxMs ? accum.frameMs
                                                       : accum.maxMs;
        }
        if (++windowFrames < kWindowFrames) {
            return;
        }
        published.clear();
        for (Accum& accum : window) {
            published.push_back(
                { accum.name, accum.sumMs / windowFrames, accum.maxMs });
            accum.sumMs = 0.0;
            accum.maxMs = 0.0;
        }
        windowFrames = 0;
    }

    vector<Entry> entries;
    vector<Accum> window;
    vector<Row> published;
    TimePoint frameStart {};
    u32 windowFrames { 0 };
    bool started { false };
};

} // namespace core
