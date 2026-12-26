#include "game/WorldAhead.hpp"

#include <utility>

#include "engine/core/Log.hpp"
#include "game/TerrainBakeStreamer.hpp"

namespace game {

void WorldAhead::begin(const render::terraingen::TileBakeParams& params,
                       std::filesystem::path cacheDir) {
    wanted_ = Wanted { params, std::move(cacheDir), false };
}

void WorldAhead::update(core::JobSystem& jobs) {
    if (!wanted_ || wanted_->started) {
        return;
    }
    // Map (0, 0): where every new game starts.
    wanted_->started = TerrainBakeStreamer::bakeAhead(
        wanted_->params, wanted_->cacheDir, jobs, MapStreamConfig {});
    if (wanted_->started) {
        LOG_INFO("World ahead: seed {} is being made in the background",
                 wanted_->params.worldSeed);
    }
}

} // namespace game
