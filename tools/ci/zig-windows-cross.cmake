# Cross-compiles bagc for x86_64 Windows from Linux with Zig (ADR-0008). This
# shows the Windows code COMPILES and links; it runs nothing. Windows execution
# evidence comes only from a Windows host (tools/ci/run_matrix.py there).
#   cmake -S compiler -B build-win -DCMAKE_TOOLCHAIN_FILE=tools/ci/zig-windows-cross.cmake
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(ZIG_TARGET x86_64-windows-gnu)
include(${CMAKE_CURRENT_LIST_DIR}/zig-toolchain.cmake)
