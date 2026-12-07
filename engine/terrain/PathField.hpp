#pragma once

#include <glm/glm.hpp>

#include "engine/core/Defines.hpp"

namespace render {

// How far from a path's centre line the scatter rules keep their props
// (each rule adds its own footprint margin): the trodden strip and most
// of its verge.
inline constexpr f32 kPathClearance = 2.4f;

// One painted stretch of a path: its centre line in world (x, z), dense
// enough to read as a curve. An end is a real end — the path fades in
// over PathField::kEndLength from it — unless it joins another run
// (fadeStart / fadeEnd false): a junction is trodden whole. `presence`
// caps the run's strength: under 1 for a way few feet take (a sentier),
// which the ground then paints narrower and broken.
struct PathRun {
    vector<Vec2> points;
    bool fadeStart { true };
    bool fadeEnd { true };
    f32 presence { 1.0f };
    // Per point, the slope (1 - normal.y) of the ground the path's bench
    // was cut in; empty = unknown (read as flat).
    vector<f32> country;
};

// The trodden paths of the active map as a distance field: how far a
// point lies from the nearest centre line and how present the path is
// there (1 along a run, falling to 0 at its ends). The ground shader's
// path map (TerrainPathMap) is baked from it and the scatter rules read
// it, so the painted path and the cleared ground are one truth.
// Immutable once built — published through TerrainParams like the water
// set, shared by every worker copy.
class PathField {
public:
    // The farthest distance a sample reports; beyond it a point is
    // simply "off every path".
    static constexpr f32 kReach = 16.0f;
    // The length over which a run's end fades in.
    static constexpr f32 kEndLength = 22.0f;
    // A path's bench is flat on any hillside: within kBenchIn of the
    // centre line (fading out to kBenchOut) the ground's rule reads the
    // hillside's slope, not the bench's. pathmap.glsl mirrors the two.
    static constexpr f32 kBenchIn = 4.5f;
    static constexpr f32 kBenchOut = 8.0f;
    // TerrainPathMap B quantization of that slope.
    static constexpr f32 kCountrySlopeMax = 0.6f;

    struct Sample {
        f32 distance { kReach }; // metres to the centre line, <= kReach
        f32 strength { 0.0f };   // 0 off / at an end .. 1 along a run
        f32 country { 0.0f };    // the slope the path was cut in there
        // The slope the ground's rule reads at that distance from the
        // line: the hillside's on the bench, none past it.
        f32 benchSlope() const {
            const f32 t = glm::clamp((distance - kBenchIn) / (kBenchOut - kBenchIn),
                                     0.0f, 1.0f);
            return country * (1.0f - t * t * (3.0f - 2.0f * t));
        }
    };

    // Null when no run holds a segment.
    static sptr<const PathField> build(const vector<PathRun>& runs);

    Sample sample(f32 x, f32 z) const;
    size_t segmentCount() const { return segments.size(); }

private:
    struct Segment {
        Vec2 a;
        Vec2 b;
        f32 strengthA { 1.0f };
        f32 strengthB { 1.0f };
        f32 countryA { 0.0f };
        f32 countryB { 0.0f };
    };

    static constexpr f32 kCell = 32.0f;

    vector<Segment> segments;
    // Uniform grid over the runs' bounds grown by kReach: cell c lists
    // cellSegments[cellFirst[c] .. cellFirst[c + 1]).
    f32 minX { 0.0f };
    f32 minZ { 0.0f };
    i32 width { 0 };
    i32 height { 0 };
    vector<u32> cellFirst;
    vector<u32> cellSegments;
};

} // namespace render
