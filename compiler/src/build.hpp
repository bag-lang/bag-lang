// bagc build (B2-03, ADR-0013 §12): emit C, invoke an external C compiler,
// and record toolchain identity in a manifest next to the executable.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bag {

// One file of a module program, for the manifest (MODULES §6).
struct BuildModule {
    std::string name, path, bytes;
};

struct BuildOptions {
    std::vector<BuildModule> modules;  // empty unless a module program
    std::string source_path;
    std::string source_bytes;
    std::string c_source;      // emitted C (already produced from validated IR)
    std::string output;        // executable path
    std::string cc;            // compiler command, split on whitespace (e.g. "zig cc"), "double quotes" keep spaces; never run through a shell
    std::string cflags;        // extra flags, whitespace-separated, added after -std=c11
    bool general_profile = false; // experimental B10 C-02 allocator semantics; bounded remains the default
    std::optional<std::uint64_t> call_budget;  // injected test budget of active calls, general only
    std::optional<std::uint64_t> allocation_budget_bytes; // deterministic resource budget for conformance runs
    int timeout_seconds = 300; // a compiler (or identity probe) running longer is killed (POSIX)
    std::vector<std::string> libs;  // B-04: link inputs after the output (the window service on Windows)
};

// Stages everything under fresh temporary names and renames into place only
// after a successful compile, so OUTPUT, OUTPUT.c and OUTPUT.manifest.json are
// always one consistent build. On failure the previous set is left untouched
// and the new C is kept as OUTPUT.failed.c.
// Returns 0 on success; 5 if the compiler could not be run, failed, timed out
// or produced no fresh output (details on stderr); 2 on an I/O error or an
// unsupported path.
int build(const BuildOptions &opts);

}  // namespace bag
