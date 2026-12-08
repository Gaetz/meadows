# Determinism — one seed, one world, on every platform

A generated world (terrain, water, paths, settlements, buildings,
dungeons, scatter) is a function of its seed and its parameters. The
same seed must give the same bytes whatever compiler, OS or CPU built
the binary: Windows / MSVC, Linux / GCC or clang, macOS / clang on ARM.

This document is the contract and the list of mechanisms that hold it.
Read it before touching any generator.

## What the C++ standard does NOT fix

| Source | Why it differs | The rule here |
|---|---|---|
| `sin`, `cos`, `tan`, `atan2`, `pow`, `exp`, `log`, `hypot`… | each libm rounds the last bit its own way | call `dmath::` (`engine/core/DetMath.hpp`) |
| `a * b + c` | GCC, and clang on ARM, fuse it into one rounding (FMA) | fused multiply-add is off for every target of ours (root `CMakeLists.txt`) |
| `-ffast-math`, `/fp:fast` | reorder and approximate | never, on any target |
| `std::sort`, `std::priority_queue` on equal keys | equal elements come out in the library's order | a total order (break ties with an index), or `std::stable_sort` over an input whose order is itself determined |
| iterating an `std::unordered_map` / `set` | the library's bucket order | look up only; to walk it, collect the keys, sort, then walk |
| `std::*_distribution`, `std::shuffle`, `std::mt19937` seeding, `rand()` | implementation-defined sequences | `core::Rng` and the hash helpers (`core::hashU32`, `noise::`) |
| `std::hash` | implementation-defined values | `core::fnv1a`, `core::Fnv64` |
| `glm::angleAxis`, `glm::rotate`, `glm::slerp`… | call the libm inside | build the result from `dmath::sin` / `cos` |

Exact on every IEEE platform, free to use: `+ - * /`, `std::sqrt`,
`std::floor`, `std::ceil`, `std::round`, `std::trunc`, `std::lround`,
`std::abs`, `std::fmod`, `std::fma`, `std::copysign`, min / max / clamp
/ mix, `glm::length`, `glm::dot`, `glm::normalize`, `glm::radians`.

**The GPU.** A shader's result is the driver's: only integer arithmetic
is exact on every card; a float division, a square root or any built-in
function may differ in the last bit. So: *an artefact generated from
the seed depends on no float computed on the GPU.* The image and the
runtime simulations (water, fire, wind) are not concerned. A bake stage
moves to a compute shader only written in integers / fixed point, with
a test that pins its bytes to the CPU version, which stays.

Still to keep in mind (no tool sees them):

- a float converted to an integer outside the integer's range, or a
  NaN converted, is undefined — x86 and ARM give different values.
  Clamp before converting;
- a sum gathered by several threads must be added in a fixed order
  (per-row results combined in row order — `core::parallelRows` loops
  that write only their own row are safe). The check: bake with
  `cooker --threads 1 …` and with the default, and diff the two
  `determinism-report`s (`core::parallelLimit` bounds every parallel
  loop of a bake);
- text written to a cache (`settlements.txt`) goes through fixed
  formats; never the locale.

## The mechanisms

1. **`dmath`** — `engine/core/DetMath.hpp`. The only door to the
   transcendental functions. Its contract is *correct rounding*: the
   float nearest the true value, which is unique. The backend is
   CORE-MATH, vendored in `extern/core-math` (see its README for the
   three portability edits); any other correctly rounded implementation
   can replace it behind the header without moving a bit. Single
   precision only — the `double` overloads are deleted so a `double`
   argument cannot be narrowed in silence.
2. **Compile options** — root `CMakeLists.txt`: `/fp:precise` under
   MSVC, `-ffp-contract=off -fno-fast-math` elsewhere, for every target
   of ours (generation code lives in headers too). CORE-MATH is built
   with the same.
3. **Total orders** — every sort and heap of the generation breaks its
   ties explicitly (`FloodHeap` packs the cell index under the level;
   the hydrology queues order by level, row, column).
4. **The audit** — `tools/scripts/determinism_audit.py`, run by CTest
   (`determinism_audit`). It reads the generation sources (its `SCOPE`
   list) and fails on any construct of the table above. A site that is
   right for a reason the script cannot see carries
   `// det-ok: <reason>`. A new generator adds its directory to `SCOPE`.
5. **The goldens** — one value for every platform, no `#if` per
   compiler:
   - `dmath: one fingerprint for every platform` (fast suite): each
     function over a fixed spread of arguments;
   - `map bake: … content hash` (slow suite): the heights of the
     reference map.

## When two platforms disagree

Run on both, from the same commit and the same game data:

```
meadows-tests -tc="dmath*"
cooker bake-map <gameDir> 0 0
cooker determinism-report <gameDir> > report.txt
```

and diff the two reports. They list, in order: the math layer function
by function, the continent, the master networks, then each map's
slices, water and settlements.

- a `dmath` line differs → the backend was built with fused
  multiply-add or fast-math on that platform (check the flags of
  `extern/core-math`);
- the continent differs, `dmath` equal → a construct of the table above
  in the first-stage code (synthesis, erosion, pierce);
- only a map's files differ → the map stages (hydrology, lines,
  finalize, settlements).

## Scope and what is left

In scope (audited): `engine/terrain`, `engine/building`,
`engine/dungeon`, `world/terrain`, `world/building`, `world/dungeon`,
`game/MapBaker.cpp`, and under `engine/render/landscape` the scatter,
the tree generators (`SpaceColonizationTree.cpp`, `TreeGenerator.cpp`)
and the grass (`GrassSystem.cpp`).

Not in scope: per-frame rendering code, anything computed on the GPU
(see above), and the runtime water simulation, which is not a baked
artefact and is frame-rate dependent by nature.

The proof on a second compiler is run by hand (no CI yet): the two
goldens above on Linux / clang.
