#include "world/spirit/SpiritFire.hpp"

#include <cstdio>

#include <chrono>
#include <cmath>

#include <glm/glm.hpp>

namespace world {

render::terraingen::GridSpec FireWindow::specFor(f32 focusX, f32 focusZ) {
    render::terraingen::GridSpec spec;
    spec.texelSize = kTexel;
    spec.n = static_cast<u32>(kSpan / kTexel) + 1;
    spec.originX = std::floor((focusX - kSpan * 0.5f) / kTexel) * kTexel;
    spec.originZ = std::floor((focusZ - kSpan * 0.5f) / kTexel) * kTexel;
    return spec;
}

void FireWindow::scrollFor(const render::terraingen::GridSpec& spec,
                           f32 focusX, f32 focusZ, i32* dCol, i32* dRow) {
    *dCol = 0;
    *dRow = 0;
    const f32 span = static_cast<f32>(spec.n - 1) * spec.texelSize;
    const f32 centerX = spec.originX + span * 0.5f;
    const f32 centerZ = spec.originZ + span * 0.5f;
    if (std::abs(focusX - centerX) <= kRecenter &&
        std::abs(focusZ - centerZ) <= kRecenter) {
        return;
    }
    const render::terraingen::GridSpec target = specFor(focusX, focusZ);
    *dCol = static_cast<i32>(
        std::lround((target.originX - spec.originX) / spec.texelSize));
    *dRow = static_cast<i32>(
        std::lround((target.originZ - spec.originZ) / spec.texelSize));
}

GroundProps groundPropsFrom(const SpiritRuleTable& rules) {
    // SplatFamily order.
    static const char* const kNames[kSplatFamilies] = { "grass", "rock", "cliff",
                                                        "snow", "sand" };
    GroundProps out;
    out.classes = rules.props;
    for (size_t i = 0; i < kSplatFamilies; ++i) {
        const i32 index = rules.classIndex(kNames[i]);
        out.classOf[i] =
            index >= 0 && static_cast<size_t>(index) < out.classes.size() ? index
                                                                           : -1;
    }
    return out;
}

render::terrain::FireCellFuel fuelFromWeights(const GroundProps& props,
                                              const SplatWeights& weights,
                                              f32 wetness) {
    f32 total = 0.0f;
    for (const f32 w : weights) {
        total += glm::max(w, 0.0f);
    }
    render::terrain::FireCellFuel out;
    if (total <= 1e-6f) {
        return out; // no ground: nothing burns
    }
    for (size_t i = 0; i < kSplatFamilies; ++i) {
        const i32 cls = props.classOf[i];
        if (cls < 0) {
            continue; // an inert family: no record
        }
        const MaterialProps& material = props.classes[static_cast<size_t>(cls)];
        const f32 w = glm::max(weights[i], 0.0f) / total;
        out.fuel += w * material.fuel;
        out.flammability += w * material.flammability;
        out.moisture += w * material.moisture;
    }
    out.moisture = glm::clamp(glm::max(out.moisture, wetness), 0.0f, 1.0f);
    return out;
}

bool advanceTreeFire(TreeFire& tree, f32 exposure, f32 dt,
                     const TreeFireParams& params) {
    exposure = glm::max(exposure, 0.0f);
    switch (tree.phase) {
    case TreeFirePhase::Cold:
        if (exposure > 0.0f) {
            tree.heat += dt * exposure / glm::max(params.ignitionSeconds, 0.01f);
        } else {
            tree.heat = glm::max(0.0f, tree.heat - dt * 0.2f /
                                              glm::max(params.ignitionSeconds, 0.01f));
        }
        // A bare tree regrows its canopy while cold.
        if (tree.burn > 0.0f) {
            tree.burn = glm::max(0.0f, tree.burn - dt / glm::max(params.regrowSeconds, 0.01f));
        }
        if (tree.heat >= 1.0f) {
            tree.heat = 0.0f;
            tree.phase = TreeFirePhase::Burning;
            tree.timer = 0.0f;
            return true;
        }
        return false;
    case TreeFirePhase::Burning:
        tree.timer += dt;
        tree.burn = glm::max(tree.burn, glm::clamp(tree.timer / glm::max(params.burnSeconds, 0.01f), 0.0f, 1.0f));
        if (tree.timer >= params.burnSeconds) {
            tree.phase = TreeFirePhase::Burnt;
            tree.timer = 0.0f;
            tree.burn = 1.0f;
        }
        return false;
    case TreeFirePhase::Burnt:
        tree.timer += dt;
        // The bare tree: it cannot catch again until it has grown some
        // canopy back (nothing left to burn).
        if (tree.timer >= params.regrowSeconds * 0.25f) {
            tree.phase = TreeFirePhase::Cold;
            tree.timer = 0.0f;
        }
        return false;
    }
    return false;
}

bool flameReachesTree(const Vec3& origin, const Vec3& forward, f32 range,
                      f32 halfAngle, const TreeShape& tree) {
    constexpr f32 kStep = 0.5f;
    constexpr f32 kTrunkRadius = 0.5f;
    // A crown is denser within than at the tips of its widest branches.
    constexpr f32 kCrownShare = 0.7f;
    const f32 spread = std::tan(halfAngle);
    for (f32 t = kStep; t <= range; t += kStep) {
        const Vec3 p = origin + forward * t;
        const f32 up = p.y - tree.base.y;
        const f32 wide = t * spread;
        if (up < -wide || up > tree.height + wide) {
            continue;
        }
        const f32 radius = up < tree.crownStart ? kTrunkRadius
                                                : tree.radius * kCrownShare;
        const Vec2 off { p.x - tree.base.x, p.z - tree.base.z };
        const f32 reach = radius + wide;
        if (glm::dot(off, off) <= reach * reach) {
            return true;
        }
    }
    return false;
}

FireJobOutput runFireJob(FireJobInput&& in) {
    using namespace render::terrain;
    const auto start = std::chrono::steady_clock::now();
    FireJobOutput out;
    out.epoch = in.epoch;
    FireGrid& grid = in.grid;
    if (!grid.valid()) {
        fireInitWindow(grid, in.spec);
    } else if (grid.spec.originX != in.spec.originX ||
               grid.spec.originZ != in.spec.originZ) {
        const i32 dCol = static_cast<i32>(std::lround(
            (in.spec.originX - grid.spec.originX) / grid.spec.texelSize));
        const i32 dRow = static_cast<i32>(std::lround(
            (in.spec.originZ - grid.spec.originZ) / grid.spec.texelSize));
        fireScrollWindow(grid, dCol, dRow);
    }
    for (const FireSavedCell& cell : in.restores) {
        fireRestoreCell(grid, cell.x, cell.z, cell.state, cell.fuelFraction,
                        cell.regrow, cell.ember, in.fuel);
    }
    for (const FireDouse& douse : in.douses) {
        fireDouse(grid, douse.x, douse.z, douse.radius);
    }
    for (const FireIgnition& spark : in.ignitions) {
        fireIgnite(grid, spark.x, spark.z, spark.radius, spark.heat, in.fuel);
    }
    FireStats stats;
    const f32 full = glm::max(in.windFullSpeed, 0.1f);
    const render::terrain::WindField& field = in.wind;
    const WindFn windAt = [&field, full](f32 x, f32 z) {
        return field.windAt(x, z) / full;
    };
    for (u32 i = 0; i < glm::max(in.steps, 1u); ++i) {
        fireStep(grid, in.params, in.fuel, in.wet, &stats, windAt);
    }
    out.stats = stats;
    fireScorch(grid, in.params, out.scorch);
    fireGlow(grid, in.params, out.glow);
    out.state = grid.state;
    out.burning = fireBurningCenters(grid, in.maxCenters, in.params,
                                     in.params.emberSeconds);
    out.active = stats.burning > 0;
    fireCollectCells(grid, out.cells);
    out.grid = std::move(grid);
    out.millis = std::chrono::duration<f32, std::milli>(
                     std::chrono::steady_clock::now() - start)
                     .count();
    return out;
}

str packFireCells(const vector<render::terrain::FireSavedCell>& cells,
                  size_t maxCells) {
    using render::terrain::FireState;
    str out;
    out.reserve(cells.size() * 40);
    size_t written = 0;
    char line[128];
    for (const bool burningPass : { true, false }) {
        for (const auto& cell : cells) {
            if ((cell.state == FireState::Burning) != burningPass) {
                continue;
            }
            if (written >= maxCells) {
                return out;
            }
            std::snprintf(line, sizeof(line), "%.2f %.2f %u %.3f %.3f %.3f;",
                          static_cast<double>(cell.x), static_cast<double>(cell.z),
                          static_cast<unsigned>(cell.state),
                          static_cast<double>(cell.fuelFraction),
                          static_cast<double>(cell.regrow),
                          static_cast<double>(cell.ember));
            out += line;
            ++written;
        }
    }
    return out;
}

vector<render::terrain::FireSavedCell> unpackFireCells(const str& text) {
    using render::terrain::FireSavedCell;
    using render::terrain::FireState;
    vector<FireSavedCell> out;
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t end = text.find(';', pos);
        const str item = text.substr(pos, end == str::npos ? str::npos : end - pos);
        pos = end == str::npos ? text.size() : end + 1;
        float x = 0.0f, z = 0.0f, fuel = 1.0f, regrow = 0.0f, ember = 0.0f;
        unsigned state = 0;
        if (std::sscanf(item.c_str(), "%f %f %u %f %f %f", &x, &z, &state, &fuel,
                        &regrow, &ember) != 6) {
            continue;
        }
        if (state != static_cast<unsigned>(FireState::Burning) &&
            state != static_cast<unsigned>(FireState::Burnt)) {
            continue;
        }
        FireSavedCell cell;
        cell.x = x;
        cell.z = z;
        cell.state = static_cast<FireState>(state);
        cell.fuelFraction = fuel;
        cell.regrow = regrow;
        cell.ember = ember;
        out.push_back(cell);
    }
    return out;
}

} // namespace world
