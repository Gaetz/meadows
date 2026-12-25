#pragma once

#include "engine/core/Defines.hpp"
#include "engine/rock/Cliff.hpp"
#include "engine/rock/Solid.hpp"

// The FRACTURED form of a cliff's block, for the eye that stands near it:
// the block split along its beds and across them by joints, each stone set
// back by its own amount. A bed goes back as a whole, so soft beds make the
// hollows and hard ones the cornices. Nothing leaves the block: every stone
// lies inside it, no further back than CliffFracture::depth, so this form
// and the lighter ones stand in the same place. Internal to engine/rock.

namespace rock {

// `toward` is the way the block's front looks and `bedOrigin` the height, in
// bed space, of the world's zero: the beds run on from block to block.
vector<solid::Solid> fractureBlock(const solid::Solid& block,
                                   const CliffFracture& params, u32 seed,
                                   u32 hash, const Vec3& toward,
                                   f32 bedOrigin, bool scalesOnly = false);

} // namespace rock
