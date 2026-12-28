// Supplement S2: explicit, reversible source composition and project context
// for developer and analysis tools. Not a normative language module system
// (ADR-0023 remains open).
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "modules.hpp"
#include "source.hpp"

namespace bag {

struct SourceLocation {
    std::size_t segment_index = 0;
    std::string file;                  // display/project path of the original source file
    std::string resolved_path;         // filesystem path of the original source file
    std::size_t byte_offset = 0;       // 0-based byte offset in original file
    std::size_t line = 1;              // 1-based line in original file (B1-CORE §2.8: LF only)
    std::size_t column = 1;            // 1-based byte column in original file
    std::size_t lsp_line = 0;          // 0-based line for LSP
    std::size_t lsp_character = 0;     // 0-based UTF-16 code unit offset for LSP
    std::size_t composed_byte_offset = 0;
    std::size_t composed_line = 1;
    std::size_t composed_column = 1;
};

struct SourceRange {
    std::size_t segment_index = 0;
    std::string file;
    std::string resolved_path;
    std::size_t byte_start = 0;
    std::size_t byte_end = 0;
    Pos start;                         // 1-based line, 1-based byte column
    Pos end;                           // 1-based line, 1-based byte column
    std::size_t lsp_start_line = 0;
    std::size_t lsp_start_character = 0;
    std::size_t lsp_end_line = 0;
    std::size_t lsp_end_character = 0;
    std::size_t composed_byte_start = 0;
    std::size_t composed_byte_end = 0;
};

struct SourceSegment {
    std::size_t index = 0;
    std::string path;                  // path as listed in manifest or CLI
    std::string resolved_path;         // resolved path relative to project root / cwd
    std::string sha256;                // SHA-256 of the effective bytes (disk or unsaved override)
    std::string bytes;                 // effective source bytes for this segment
    bool is_override = false;          // true if supplied by an unsaved buffer substitution
    bool is_sys_library = false;       // true if appended from lib/sys for an allowed host service
    bool exceeds_max_source_bytes = false;  // ADR-0023: L009 1 MiB limit tracked per file
    bool injected_trailing_newline = false;
    std::size_t byte_length = 0;
    std::size_t line_count = 1;
    std::size_t composed_byte_start = 0;
    std::size_t composed_byte_end = 0;
    std::size_t composed_line_start = 1;
    std::size_t composed_line_end = 1;
    std::vector<std::size_t> line_offsets;  // 0-based byte offset of each line start
};

struct ProjectTarget {
    std::string name;
    std::string description;
    std::string profile = "b8-core";
    std::string entrypoint = "main";
    bool entrypoint_required = true;
    bool include_sys_library = true;
    std::vector<std::string> allow;    // host services: files, clock, console, window, foreign
    std::vector<std::string> ffi_allow;  // B5 (proposed): declared foreign import symbol allowlist
    bool library = false;                // B5 (proposed): embedded library target (no main, no stdio)
    std::vector<std::string> sources;  // ordered source files relative to project root (a concatenation)
    std::string entry;                 // or a module program: its entry file, relative to the root
    std::vector<std::string> module_path;  // and its --module-path list, relative to the root
};

struct ProjectManifest {
    std::string schema_version = "bag-project-v1";
    std::string name;
    std::string manifest_path;
    std::string root;                  // resolved root directory
    std::string default_target;
    std::vector<ProjectTarget> targets;
};

struct ContextOptions {
    std::string manifest_path;         // explicit manifest file, "auto", or empty
    std::string target_name;           // explicit target name in manifest, or empty for auto-select
    std::string profile_override;      // optional command-line profile override
    std::string focus_file;            // primary file being queried/edited
    std::vector<std::string> extra_sources;  // explicit ordered files on CLI (--source FILE)
    std::vector<std::string> allow_services; // CLI --allow overrides/additions
    std::vector<std::string> ffi_allow;      // CLI --ffi-allow overrides/additions
    bool library_mode = false;               // CLI --library
    std::vector<std::string> module_path;    // CLI --module-path
    std::optional<bool> require_main_override; // CLI --no-main / --require-main
    bool syntax_only = false;          // CLI --mode syntax: stop after the parser
    std::map<std::string, std::string> buffer_overrides;  // path -> unsaved buffer contents
};

struct ComposedContext {
    bool ok = false;
    std::string error_message;
    bool is_project = false;
    std::string schema_version = "bag-project-v1";
    std::string project_name;
    std::string manifest_path;
    std::string root_dir;
    std::string target_name;
    std::string profile = "b8-core";
    std::string entrypoint = "main";
    bool entrypoint_required = true;
    bool entrypoint_optional = false;  // a lone file, no manifest and no --require-main: `main` only if it has one
    bool syntax_only = false;
    unsigned allowed_mask = 0;
    std::vector<std::string> allowed_services;
    std::vector<std::string> ffi_allow;
    bool library_mode = false;
    std::string focus_file;
    std::size_t focus_segment_index = 0;
    bool has_focus_segment = false;
    std::vector<SourceSegment> segments;
    SourceFile composed_source;        // concatenated source ready for bag::lex / bag::parse
    std::string composed_sha256;
    Elaboration elaboration;           // a module program: composed_source starts with its flat text
    std::optional<Diagnostic> module_error;  // elaboration stopped: its span is in module_error_path
    std::string module_error_path;
    std::string module_error_module;

    // Reversible mapping operations:
    [[nodiscard]] SourceLocation composed_to_original(std::size_t composed_byte_offset) const;
    [[nodiscard]] SourceRange composed_span_to_original(const Span &span) const;
    [[nodiscard]] std::optional<SourceLocation> original_to_composed(
        std::string_view file, std::size_t line_1based, std::size_t col_1based) const;
    [[nodiscard]] std::optional<SourceLocation> lsp_to_original(
        std::string_view file, std::size_t lsp_line_0based, std::size_t lsp_char_0based) const;
    [[nodiscard]] const SourceSegment *find_segment(std::string_view file) const;
    // A byte offset of a segment's original text, in the composed text.
    [[nodiscard]] std::size_t segment_to_composed(const SourceSegment &seg, std::size_t original_byte) const;
    // A span of the segment's original text (an elaboration diagnostic's), as a range.
    [[nodiscard]] SourceRange original_span_to_range(const SourceSegment &seg, const Span &span) const;
};

std::string normalize_path(std::string_view path);
std::string parent_dir(std::string_view path);
std::string join_path(std::string_view base, std::string_view rel);
bool same_source_file(std::string_view a, std::string_view b, std::string_view root = {});

// Loads and validates a JSON project manifest from `manifest_path`.
bool load_project_manifest(const std::string &manifest_path, ProjectManifest &out, std::string &err);

// Searches `file_or_dir` and its ancestor directories for `bag-project.json`.
std::optional<std::string> discover_project_manifest(std::string_view file_or_dir);

// Builds a ComposedContext from options (manifest, ordered sources, or single file).
ComposedContext build_composed_context(const ContextOptions &opts);

}  // namespace bag
