# Builds bagc with Zig's bundled clang (`zig c++`), natively on Windows or
# Linux (ADR-0008, ADR-0017). One pinned Zig release then gives the same C++
# compiler on both hosts. Usage:
#   cmake -S compiler -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=tools/ci/zig-toolchain.cmake
# Set ZIG_TARGET (e.g. x86_64-windows-gnu) to cross-compile instead; see
# zig-windows-cross.cmake.
find_program(BAG_ZIG zig REQUIRED)
if(ZIG_TARGET)
    set(CMAKE_CXX_COMPILER "${BAG_ZIG}" c++ -target ${ZIG_TARGET})
    set(CMAKE_C_COMPILER "${BAG_ZIG}" cc -target ${ZIG_TARGET})
else()
    # Without -mcpu Zig compiles for the CPU of the machine it runs on. The result then depends on which hosted
    # runner was assigned, may not run on an older CPU, and cannot use a Zig cache saved on another model: each
    # run rebuilt libc++ during configure, 3 to 5 minutes on 2 vCPUs (CI-R4 R4-F17).
    # The C compiler given to the tests (--cc) must name the same CPU, or Zig builds its support libraries twice.
    set(CMAKE_CXX_COMPILER "${BAG_ZIG}" c++ -mcpu=baseline)
    set(CMAKE_C_COMPILER "${BAG_ZIG}" cc -mcpu=baseline)
endif()
# CMake's platform files initialize archive rules after loading a toolchain, so
# install our Zig-specific rules through its post-platform override hook.
set(CMAKE_AR "${BAG_ZIG}")
set(CMAKE_RANLIB "${BAG_ZIG}")
set(CMAKE_USER_MAKE_RULES_OVERRIDE "${CMAKE_CURRENT_LIST_DIR}/zig-archive-rules.cmake")
