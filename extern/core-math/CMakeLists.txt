# CORE-MATH (https://core-math.gitlabpages.inria.fr, MIT): correctly
# rounded binary32 math functions — the result is the float nearest the
# true value, hence the same on every compiler and platform. VENDORED:
# ten functions, three small portability edits, see README.md.
# Only engine/core/DetMath.cpp calls these (namespace dmath).
add_library(core-math STATIC
    src/acosf.c
    src/atan2f.c
    src/atanf.c
    src/cosf.c
    src/expf.c
    src/hypotf.c
    src/log10f.c
    src/powf.c
    src/sinf.c
    src/tanf.c
)
# The correct rounding holds only on unfused IEEE double arithmetic.
if(MSVC)
    target_compile_options(core-math PRIVATE
        /fp:precise /FI${CMAKE_CURRENT_SOURCE_DIR}/src/core_math_port.h /W0)
else()
    target_compile_options(core-math PRIVATE
        -ffp-contract=off -fno-fast-math -frounding-math
        -include ${CMAKE_CURRENT_SOURCE_DIR}/src/core_math_port.h -w)
endif()
