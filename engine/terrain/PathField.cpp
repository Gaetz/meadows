#include "engine/terrain/PathField.hpp"

#include <cmath>

#include <glm/glm.hpp>

namespace render {

namespace {

// A sample prefers a present path over the faded end of another one
// lying on the same line (two paths sharing a stretch): an end's missing
// strength counts as this many metres of distance.
constexpr f32 kEndPenalty = 4.0f;

} // namespace

sptr<const PathField> PathField::build(const vector<PathRun>& runs) {
    auto field = std::make_shared<PathField>();
    f32 maxX = 0.0f;
    f32 maxZ = 0.0f;
    bool any = false;
    for (const PathRun& run : runs) {
        if (run.points.size() < 2) {
            continue;
        }
        // Arc length from each end drives the fade.
        vector<f32> along(run.points.size(), 0.0f);
        for (size_t i = 1; i < run.points.size(); ++i) {
            along[i] = along[i - 1] +
                       glm::length(run.points[i] - run.points[i - 1]);
        }
        const f32 total = along.back();
        const auto strengthAt = [&](size_t i) {
            const f32 fromEnd =
                glm::min(run.fadeStart ? along[i] : PathField::kEndLength,
                         run.fadeEnd ? total - along[i] : PathField::kEndLength);
            return run.presence * glm::smoothstep(0.0f, kEndLength, fromEnd);
        };
        for (size_t i = 0; i + 1 < run.points.size(); ++i) {
            const Vec2 a = run.points[i];
            const Vec2 b = run.points[i + 1];
            if (a == b) {
                continue;
            }
            const auto countryAt = [&](size_t k) {
                return k < run.country.size() ? run.country[k] : 0.0f;
            };
            field->segments.push_back({ a, b, strengthAt(i), strengthAt(i + 1),
                                        countryAt(i), countryAt(i + 1) });
            for (const Vec2 p : { a, b }) {
                if (!any) {
                    field->minX = maxX = p.x;
                    field->minZ = maxZ = p.y;
                    any = true;
                }
                field->minX = glm::min(field->minX, p.x);
                field->minZ = glm::min(field->minZ, p.y);
                maxX = glm::max(maxX, p.x);
                maxZ = glm::max(maxZ, p.y);
            }
        }
    }
    if (field->segments.empty()) {
        return nullptr;
    }
    field->minX -= kReach;
    field->minZ -= kReach;
    field->width =
        static_cast<i32>(std::floor((maxX + kReach - field->minX) / kCell)) + 1;
    field->height =
        static_cast<i32>(std::floor((maxZ + kReach - field->minZ) / kCell)) + 1;

    // Each segment joins every cell its bounds grown by kReach touch:
    // a point's own cell then holds every segment within reach of it.
    const auto cellRange = [&](const Segment& s, i32& x0, i32& x1, i32& z0,
                               i32& z1) {
        x0 = static_cast<i32>(std::floor(
            (glm::min(s.a.x, s.b.x) - kReach - field->minX) / kCell));
        x1 = static_cast<i32>(std::floor(
            (glm::max(s.a.x, s.b.x) + kReach - field->minX) / kCell));
        z0 = static_cast<i32>(std::floor(
            (glm::min(s.a.y, s.b.y) - kReach - field->minZ) / kCell));
        z1 = static_cast<i32>(std::floor(
            (glm::max(s.a.y, s.b.y) + kReach - field->minZ) / kCell));
        x0 = glm::clamp(x0, 0, field->width - 1);
        x1 = glm::clamp(x1, 0, field->width - 1);
        z0 = glm::clamp(z0, 0, field->height - 1);
        z1 = glm::clamp(z1, 0, field->height - 1);
    };
    const size_t cells =
        static_cast<size_t>(field->width) * static_cast<size_t>(field->height);
    field->cellFirst.assign(cells + 1, 0);
    for (const Segment& s : field->segments) {
        i32 x0, x1, z0, z1;
        cellRange(s, x0, x1, z0, z1);
        for (i32 cz = z0; cz <= z1; ++cz) {
            for (i32 cx = x0; cx <= x1; ++cx) {
                ++field->cellFirst[static_cast<size_t>(cz) * field->width +
                                   cx + 1];
            }
        }
    }
    for (size_t c = 0; c < cells; ++c) {
        field->cellFirst[c + 1] += field->cellFirst[c];
    }
    field->cellSegments.resize(field->cellFirst[cells]);
    vector<u32> cursor(field->cellFirst.begin(), field->cellFirst.end() - 1);
    for (u32 index = 0; index < field->segments.size(); ++index) {
        i32 x0, x1, z0, z1;
        cellRange(field->segments[index], x0, x1, z0, z1);
        for (i32 cz = z0; cz <= z1; ++cz) {
            for (i32 cx = x0; cx <= x1; ++cx) {
                field->cellSegments[cursor[static_cast<size_t>(cz) *
                                               field->width +
                                           cx]++] = index;
            }
        }
    }
    return field;
}

PathField::Sample PathField::sample(f32 x, f32 z) const {
    Sample best;
    const i32 cx = static_cast<i32>(std::floor((x - minX) / kCell));
    const i32 cz = static_cast<i32>(std::floor((z - minZ) / kCell));
    if (cx < 0 || cz < 0 || cx >= width || cz >= height) {
        return best;
    }
    const size_t cell = static_cast<size_t>(cz) * width + cx;
    const Vec2 p { x, z };
    f32 bestScore = kReach;
    for (u32 at = cellFirst[cell]; at < cellFirst[cell + 1]; ++at) {
        const Segment& s = segments[cellSegments[at]];
        const Vec2 ab = s.b - s.a;
        const f32 t = glm::clamp(glm::dot(p - s.a, ab) / glm::dot(ab, ab),
                                 0.0f, 1.0f);
        const f32 distance = glm::length(p - (s.a + ab * t));
        if (distance >= kReach) {
            continue;
        }
        const f32 strength = glm::mix(s.strengthA, s.strengthB, t);
        const f32 score = distance + (1.0f - strength) * kEndPenalty;
        if (score < bestScore) {
            bestScore = score;
            best.distance = distance;
            best.strength = strength;
            best.country = glm::mix(s.countryA, s.countryB, t);
        }
    }
    return best;
}

} // namespace render
