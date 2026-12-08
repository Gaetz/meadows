# CORE-MATH (vendored)

Correctly rounded single-precision math functions, from
<https://gitlab.inria.fr/core-math/core-math> (MIT, see `LICENSE`),
commit `2a0cf1c8ae22c36ac3e6877ecad88447d8b18b1d`, directory
`src/binary32/`: `acosf`, `atan2f`, `atanf`, `cosf`, `expf`, `hypotf`,
`log10f`, `powf`, `sinf`, `tanf`.

The engine reaches them through `engine/core/DetMath.hpp` (namespace
`dmath`) only — see docs/DETERMINISM.md.

## Local edits (each marked `MEADOWS` in the source)

1. `sinf.c`, `cosf.c`, `tanf.c` — `rbig()`: MSVC has no 128-bit integer;
   under MSVC the four 64x64->128 products are done with `_umul128`.
2. `sinf.c`, `cosf.c`, `acosf.c`, `powf.c` — the constant divisions
   `0.0f/0.0f` and `1.0f/0.0f` (a compile error under MSVC) are spelled
   `CORE_MATH_NAN` / `CORE_MATH_INF`, defined in `core_math_port.h` as
   the original expressions on GCC and clang.
3. `core_math_port.h` (ours, force-included): maps the GCC builtins the
   sources use onto the C library and the MSVC intrinsics.

## Updating

Copy the ten files again from upstream, re-apply the edits above, run
the `dmath` tests (the pinned hash must not move: a correctly rounded
result has only one value).
