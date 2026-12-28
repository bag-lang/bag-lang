// Diagnostics (B1-CORE §8). Conformance compares phase and code only; the
// message is for humans.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "source.hpp"

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace bag {

// Real machine stack address (D-17): avoids ASan FakeStack relocation of &local.
inline std::uintptr_t host_stack_ptr() {
#if defined(__GNUC__) || defined(__clang__)
    return reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
#elif defined(_MSC_VER)
    return reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#else
    volatile char here = 0;
    return reinterpret_cast<std::uintptr_t>(&here);
#endif
}

struct Diagnostic {
    std::string code;  // e.g. "L001", "P002", "T003"
    Span span;
    std::string message;
};

// ADR-0026 (B10, proposed): the general profile has no language limit on source,
// nesting or tables, so what remains is what this host can supply. That is not a
// language diagnostic: no stdout line, a message on stderr, exit status 4, and no
// unwinding (destroying a very deep tree would need the stack that just ran out).
[[noreturn]] inline void host_resource_failure(const std::string &what) {
    std::fflush(stdout);
    std::fprintf(stderr, "bagc: host resource exhausted: %s\n", what.c_str());
    std::fflush(stderr);
    std::_Exit(4);
}

// The lowest stack address recursion may reach; 0 (bounded, or no large stack) never fails.
inline std::uintptr_t host_stack_floor = 0;

// Every recursive compiler function calls this on entry.
inline void check_host_stack() {
    if (host_stack_ptr() < host_stack_floor)
        host_resource_failure("the compiler's call stack (input nesting)");
}

}  // namespace bag
