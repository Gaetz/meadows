#pragma once

namespace cooker {

// `cooker scatter-bench <gameDir> <mapX> <mapZ> <x> <z> [radiusChunks=4]`
// — the vegetation scatter of the (2r+1)² chunks around (x, z) on the
// BAKED map, with the game's terrain params (base slices, water, biome
// table, sea/snow/tree lines from the data stack), timed per rule and
// per phase (ground, water, accept) plus the unit cost of each terrain
// query the rules call. The headless measure behind the vegScatter row
// of the F6 worker table (docs/archive/chantiers/CPU-PERF.md).
int scatterBench(char** argv, int argc);

} // namespace cooker
