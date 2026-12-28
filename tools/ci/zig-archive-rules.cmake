# CMake's Clang/GNU platform defaults invoke CMAKE_AR as a standalone `ar`
# program. Zig provides the equivalent operations as `zig ar` and `zig ranlib`.
# This file is loaded after CMake's platform rules by zig-toolchain.cmake.
foreach(language IN ITEMS C CXX)
    set(CMAKE_${language}_ARCHIVE_CREATE "<CMAKE_AR> ar qc <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_${language}_ARCHIVE_APPEND "<CMAKE_AR> ar q <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_${language}_ARCHIVE_FINISH "<CMAKE_AR> ranlib <TARGET>")
endforeach()
