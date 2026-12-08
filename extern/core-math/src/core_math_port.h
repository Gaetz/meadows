/* Force-included ahead of the CORE-MATH sources when the compiler is
   MSVC: the GCC builtins they are written with, mapped onto the C
   library and the MSVC intrinsics. Every mapped operation is exact
   (IEEE) or a true fused multiply-add, so the results are the same. */
#pragma once
#if !defined(_MSC_VER) || defined(__clang__)
#define CORE_MATH_NAN (0.0f / 0.0f)
#define CORE_MATH_INF (1.0f / 0.0f)
#else
#define CORE_MATH_NAN ((float)NAN)
#define CORE_MATH_INF ((float)INFINITY)
#include <intrin.h>
#include <math.h>
#include <stdint.h>
#pragma warning(disable : 4068 4244 4305 4146 4334 4723 4756)
#define __attribute__(x)
#define __builtin_expect(x, y) (x)
#define __builtin_fabs fabs
#define __builtin_fabsf fabsf
#define __builtin_fma fma
#define __builtin_fmaf fmaf
#define __builtin_sqrt sqrt
#define __builtin_sqrtf sqrtf
#define __builtin_round round
#define __builtin_roundf roundf
#define __builtin_floor floor
#define __builtin_copysign copysign
#define __builtin_copysignf copysignf
#define __builtin_fmax fmax
#define __builtin_fmaxf fmaxf
#define __builtin_fminf fminf
#define __builtin_inff() ((float)INFINITY)
#define __builtin_nanf(s) ((float)NAN)
static __inline int core_math_ctz(uint32_t v) { unsigned long i; _BitScanForward(&i, v); return (int)i; }
static __inline int core_math_clz(uint32_t v) { unsigned long i; _BitScanReverse(&i, v); return 31 - (int)i; }
static __inline int core_math_ctzll(uint64_t v) { unsigned long i; _BitScanForward64(&i, v); return (int)i; }
#define __builtin_ctz core_math_ctz
#define __builtin_clz core_math_clz
#define __builtin_ctzll core_math_ctzll
#endif
