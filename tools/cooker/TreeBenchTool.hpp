#pragma once

namespace cooker {

// `cooker tree-bench <gameDir> [sheet.bmp] [type,type...] [seeds=6] [detail=2]`
// (detail 0 far .. 3 nearest, 4 = the shadow's caster)
// — every tree type of the data stack over several seeds: what the generator
// made (wood, forks, foliage, triangles, time) and a contact sheet drawn in
// software, one row per type. A tree is judged on many seeds, without the
// game.
int treeBench(char** argv, int argc);

} // namespace cooker
