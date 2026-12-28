// Source-level modules (docs/spec/MODULES.md, ADR-0023): the elaboration of a
// module program into one ordinary B8-CORE program, the flat text. Later phases
// see only the flat text. A file not in module mode elaborates to itself.
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "diag.hpp"
#include "source.hpp"

namespace bag {

struct ModuleFile {
    std::string name;   // "main" for the root, else "a::b"
    std::string path;
    std::string bytes;
};

// From this flat position on (until the next entry), a flat position maps to
// (file, line, col + the distance from flat_col) in an original file.
struct ModuleMapEntry {
    std::size_t flat_line, flat_col;
    std::size_t file;  // index into Elaboration::files
    std::size_t line, col;
    std::size_t flat_offset, offset;  // the same two positions, as byte offsets
};

struct Elaboration {
    bool module_mode = false;
    std::string flat;                    // module_mode only; otherwise use the source as it is
    std::vector<ModuleFile> files;       // in flat order; the root is last
    std::vector<ModuleMapEntry> map;     // sorted by flat position
    std::optional<Diagnostic> error;     // §7.2: the first diagnostic; its span is in error_path
    std::string error_module;            // the module of `error`; "main" for the root
    std::string error_path;
};

// Reads a file for elaboration: false if there is no regular file there. Tools with unsaved
// buffers supply their own; the default reads the disk.
using ModuleReader = std::function<bool(const std::string &path, std::string &bytes)>;

// `search` is the --module-path list; the entry file's directory is searched first.
Elaboration elaborate(const SourceFile &root, const std::vector<std::string> &search, const ModuleReader &reader = {},
                     bool general = false);

struct ModuleLocation {
    std::string module, path;
    std::size_t line, col;
};
// The original position of flat position (line, col); nothing if it lies outside
// the elaborated text, as a host-service library does (§7.3).
std::optional<ModuleLocation> locate(const Elaboration &e, std::size_t line, std::size_t col);

// "main__x" to "x" and "a__b__x" to "a::b::x", in a message for humans.
std::string demangle_message(const std::string &message);

// The map as text, one line per entry after one per file: the form the
// differential compares between implementations.
std::string module_map_text(const Elaboration &e);

}  // namespace bag
