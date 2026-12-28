# Baglang front end and B2 backend (bagc). See docs/adr/0008, 0013 and docs/spec/B1-CORE.md.
cmake_minimum_required(VERSION 3.20)
project(bagc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BAG_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(BAG_BUILD_TESTS "Build unit tests (ir_tests)" ON)

function(bag_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror)
        if(BAG_SANITIZE)
            target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
            target_link_options(${target} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

add_library(bagcore STATIC
    src/ast.cpp
    src/lexer.cpp
    src/modules.cpp
    src/parser.cpp
    src/checker.cpp
    src/check_analysis.cpp
    src/ownership.cpp
    src/lower.cpp
    src/ir.cpp
    src/emit_c.cpp
    src/build.cpp
    src/sha256.cpp
    src/json.cpp
    src/project.cpp
    src/analysis_index.cpp
    src/analysis_json.cpp
    src/lsp.cpp
)
# ADR-0017: the host-platform boundary; one implementation per OS family.
if(WIN32)
    target_sources(bagcore PRIVATE src/platform_win.cpp)
    target_link_libraries(bagcore PUBLIC bcrypt shell32)
else()
    target_sources(bagcore PRIVATE src/platform_posix.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(bagcore PUBLIC Threads::Threads)
endif()
target_include_directories(bagcore PUBLIC src)

# B2-03: stamp bagc's own source revision into build manifests, refreshed on
# every build ("-dirty" for uncommitted changes, "unknown" outside git).
# BAG_GIT_DIR names the git checkout to read; tools/b1/check.sh points copied
# mutant trees at the repo they came from, so build mutants are judged on the
# defect they plant, not on a missing revision.
set(BAG_GIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}" CACHE PATH "git checkout whose revision bagc reports")
add_custom_target(bag_revision ALL
    COMMAND ${CMAKE_COMMAND} -DSRC=${BAG_GIT_DIR} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/bag_revision.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/revision.cmake
    BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/generated/bag_revision.h
    COMMENT "Stamping bagc revision")
add_dependencies(bagcore bag_revision)
target_include_directories(bagcore PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
bag_warnings(bagcore)

add_executable(bagc src/main.cpp)
target_link_libraries(bagc PRIVATE bagcore)
bag_warnings(bagc)
# B1-CORE §3.8 and ADR-0013 §9 size bagc's nesting limits for a 1 MiB stack,
# the Windows default. ADR-0017 D5 pins it, whichever toolchain links bagc.exe.
if(WIN32)
    if(MSVC)
        target_link_options(bagc PRIVATE /STACK:1048576)
    else()
        target_link_options(bagc PRIVATE -Wl,--stack,1048576)
    endif()
endif()

if(BAG_BUILD_TESTS)
    add_executable(ir_tests tests/ir_tests.cpp)
    target_link_libraries(ir_tests PRIVATE bagcore)
    bag_warnings(ir_tests)
    add_executable(build_tests tests/build_tests.cpp)
    target_link_libraries(build_tests PRIVATE bagcore)
    bag_warnings(build_tests)
    add_executable(analysis_tests tests/analysis_tests.cpp)
    target_link_libraries(analysis_tests PRIVATE bagcore)
    bag_warnings(analysis_tests)
endif()
