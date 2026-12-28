// Unit tests for Bag-Lang compiler intelligence (S1) and project composition (S2).
#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

#include "analysis.hpp"
#include "check_observer.hpp"
#include "json.hpp"
#include "lsp.hpp"
#include "project.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char *label) {
    if (!cond) {
        std::printf("FAIL  %s\n", label);
        g_failures++;
    }
}

void test_reversible_source_mapping() {
    bag::ContextOptions opts;
    opts.focus_file = "part2.bag";
    opts.extra_sources = {"part1.bag", "part2.bag"};
    opts.require_main_override = false;
    opts.buffer_overrides["part1.bag"] =
        "struct Vec2 {\n"
        "    x: i64,\n"
        "    y: i64\n"
        "}\n"
        "fn make_vec(a: i64, b: i64) -> Vec2 {\n"
        "    return Vec2 { x: a, y: b };\n"
        "}\n";
    opts.buffer_overrides["part2.bag"] =
        "fn compute(v: i64) -> i64 {\n"
        "    let p: Vec2 = make_vec(v, 10);\n"
        "    return p.x + p.y;\n"
        "}\n";

    const bag::AnalysisResult ar = bag::analyze(opts);
    check(ar.ok && ar.clean, "multi-file partial context without main has 0 diagnostics");
    check(ar.diagnostics.empty(), "no fabricated T009 missing-main diagnostic");
    check(ar.context.segments.size() == 2, "two source segments in composed context");

    // Verify forward and backward position mapping across the segment boundary.
    const auto loc = ar.context.original_to_composed("part2.bag", 2, 19);
    check(loc.has_value(), "original_to_composed finds part2.bag:2:19");
    if (loc) {
        bag::Span sp{loc->composed_byte_offset, loc->composed_byte_offset + 8, {0, 0}};
        const bag::SourceRange rr = ar.context.composed_span_to_original(sp);
        check(rr.file == "part2.bag", "composed_span_to_original maps back to part2.bag");
        check(rr.start.line == 2 && rr.start.col == 19, "composed_span_to_original preserves original 1-based line and column");
        check(rr.lsp_start_line == 1 && rr.lsp_start_character == 18, "composed_span_to_original computes 0-based UTF-16 position");
    }

    // Cross-file definition lookup: `make_vec` on line 2 col 19 of part2.bag -> part1.bag line 5 col 4.
    const bag::DefinitionQueryResult dq = bag::query_definition(ar, "part2.bag", 2, 19);
    check(dq.found && dq.target_symbol.has_value(), "cross-file definition of make_vec found");
    if (dq.target_symbol) {
        check(dq.target_symbol->name == "make_vec", "definition name is make_vec");
        check(dq.target_symbol->selection_range.file == "part1.bag", "definition resolves to part1.bag");
        check(dq.target_symbol->selection_range.start.line == 5 && dq.target_symbol->selection_range.start.col == 4,
              "definition range points to make_vec declaration in part1.bag");
    }

    // Cross-file struct field definition lookup: `p.y` on line 3 col 20 of part2.bag -> part1.bag line 3 col 5.
    const bag::DefinitionQueryResult fq = bag::query_definition(ar, "part2.bag", 3, 20);
    check(fq.found && fq.target_symbol.has_value(), "struct field definition of Vec2.y found");
    if (fq.target_symbol) {
        check(fq.target_symbol->kind == "field", "resolved symbol kind is field");
        check(fq.target_symbol->selection_range.file == "part1.bag" && fq.target_symbol->selection_range.start.line == 3,
              "struct field resolves to part1.bag line 3");
    }

    // Hover on `p` on line 3 col 12 of part2.bag.
    const bag::HoverQueryResult hq = bag::query_hover(ar, "part2.bag", 3, 12);
    check(hq.found, "hover on local variable p found");
    check(hq.type == "Vec2", "hover reports type Vec2");
}

void test_utf16_position_encoding() {
    // Line 2 has a 4-byte UTF-8 emoji in a comment? No, comments end the line, so test UTF-8 in a comment on line 1
    // AND test UTF-16 offset conversion on a line with a 4-byte UTF-8 character before an identifier (even if lexical error L001,
    // or in a comment where lsp_to_original maps positions!).
    // Wait: let's test `lsp_to_original` and `composed_to_original` directly on a line containing a 4-byte UTF-8 character
    // followed by a token, and verify both 1-based byte column and 0-based UTF-16 character!
    bag::ContextOptions opts;
    opts.focus_file = "utf16.bag";
    opts.buffer_overrides["utf16.bag"] =
        "// \xF0\x9F\x98\x80 header comment\n"
        "fn main() -> i64 {\n"
        "    let z: i64 = 7;\n"
        "    return z;\n"
        "}\n";

    const bag::AnalysisResult ar = bag::analyze(opts);
    check(ar.ok && ar.clean, "utf16.bag with emoji in comment analyzes cleanly");

    // In line 1: `// 😀 header comment`
    // `// ` is 3 bytes (cols 1..3, UTF-16 chars 0..2).
    // `😀` is 4 bytes (cols 4..7, UTF-16 chars 3..4).
    // ` header` starts at byte offset 7 (1-based col 8), which is 0-based UTF-16 character 5!
    const auto from_lsp = ar.context.lsp_to_original("utf16.bag", 0, 5);
    check(from_lsp.has_value(), "lsp_to_original maps UTF-16 character after surrogate pair");
    if (from_lsp) {
        check(from_lsp->byte_offset == 7 && from_lsp->column == 8,
              "UTF-16 character 5 maps to byte offset 7 (1-based byte column 8)");
        const bag::SourceLocation roundtrip = ar.context.composed_to_original(from_lsp->composed_byte_offset);
        check(roundtrip.lsp_line == 0 && roundtrip.lsp_character == 5,
              "composed_to_original maps byte offset 7 back to UTF-16 character 5");
    }

    // Also verify CLI and LSP definition queries on `z` (line 4 col 12 / LSP line 3 char 11) agree.
    const bag::DefinitionQueryResult dq_cli = bag::query_definition(ar, "utf16.bag", 4, 12);
    const bag::DefinitionQueryResult dq_lsp = bag::query_definition_lsp(ar, "utf16.bag", 3, 11);
    check(dq_cli.found && dq_lsp.found, "both CLI and LSP resolve z");
    if (dq_cli.target_symbol && dq_lsp.target_symbol) {
        check(dq_cli.target_symbol->selection_range.byte_start == dq_lsp.target_symbol->selection_range.byte_start,
              "CLI and LSP definition queries agree on exact byte_start");
    }
}

void test_recovery_and_multiple_diagnostics() {
    bag::ContextOptions opts;
    opts.focus_file = "broken.bag";
    opts.require_main_override = false;
    opts.buffer_overrides["broken.bag"] =
        "fn good_before(x: i64) -> i64 {\n"
        "    return x + 1;\n"
        "}\n"
        "fn broken_type(a: i64) -> i64 {\n"
        "    return true;\n"
        "}\n"
        "fn good_after(y: i64) -> i64 {\n"
        "    return good_before(y);\n"
        "}\n";

    const bag::AnalysisResult ar = bag::analyze(opts);
    check(ar.ok && !ar.clean && ar.diagnostics.size() == 1, "broken_type produces 1 type diagnostic");
    if (!ar.diagnostics.empty()) {
        check(ar.diagnostics[0].code == "T003", "diagnostic code is T003");
        check(ar.diagnostics[0].range.start.line == 5, "diagnostic is on line 5");
    }
    check(ar.symbols.size() == 3, "all three functions appear in symbols despite error in middle function");

    // Definition lookup in `good_after` (line 8 col 12 -> `good_before`) still works!
    const bag::DefinitionQueryResult dq = bag::query_definition(ar, "broken.bag", 8, 12);
    check(dq.found && dq.target_symbol.has_value() && dq.target_symbol->name == "good_before" &&
              dq.target_symbol->selection_range.start.line == 1,
          "definition lookup in later function succeeds after earlier function error");

    // Verify recovery when a struct declaration has a syntax error (trailing comma) and is referenced below.
    bag::ContextOptions sopts;
    sopts.focus_file = "broken_struct.bag";
    sopts.require_main_override = false;
    sopts.buffer_overrides["broken_struct.bag"] =
        "struct BadStruct {\n"
        "    x: i64,\n"
        "}\n"
        "fn use_bad(b: BadStruct) -> i64 {\n"
        "    return b.x;\n"
        "}\n";
    const bag::AnalysisResult sar = bag::analyze(sopts);
    check(sar.ok && !sar.clean && !sar.diagnostics.empty() && sar.diagnostics[0].code == "P001",
          "broken struct declaration reports P001 without throwing out_of_range");
}

void test_general_profile_analysis() {
    bag::ContextOptions opts;
    opts.focus_file = "general.bag";
    opts.require_main_override = false;
    opts.profile_override = "general";
    opts.buffer_overrides[opts.focus_file] =
        "fn set(a: []mut u8, i: size) -> i64 {\n"
        "    a[i] = 9;\n"
        "    return 0;\n"
        "}\n";
    const bag::AnalysisResult general = bag::analyze(opts);
    check(general.ok && general.clean, "general-profile analysis accepts size-typed indexes");
    check(general.context.profile == "general", "analysis context preserves explicit general profile");

    opts.profile_override = "bounded";
    const bag::AnalysisResult bounded = bag::analyze(opts);
    check(bounded.ok && !bounded.clean, "bounded-profile analysis rejects general-only size syntax");

    std::string large = "//";
    large.append(bag::kMaxSourceBytes, 'x');
    large += "\nfn main() -> i64 { return 0; }\n";
    opts.focus_file = "large.bag";
    opts.profile_override = "general";
    opts.buffer_overrides.clear();
    opts.buffer_overrides[opts.focus_file] = large;
    const bag::AnalysisResult large_general = bag::analyze(opts);
    check(large_general.ok && large_general.clean, "general-profile analysis has no 1 MiB source ceiling");

    opts.profile_override = "bounded";
    const bag::AnalysisResult large_bounded = bag::analyze(opts);
    check(large_bounded.ok && !large_bounded.diagnostics.empty() && large_bounded.diagnostics[0].code == "L009",
          "bounded-profile analysis retains the 1 MiB source limit");
}

void test_uri_roundtrip() {
    const std::string p = "c:/Users/test/my project/src/10-lex.bag";
    const std::string uri = bag::path_to_file_uri(p);
    const std::string back = bag::file_uri_to_path(uri);
    check(back == p, "Windows path with space roundtrips through file:// URI");

    // D-44: case-insensitive localhost authority and UNC //server/share preservation.
    check(bag::file_uri_to_path("file://LOCALHOST/C:/Users/a/main.bag") == "c:/Users/a/main.bag",
          "file://LOCALHOST/C:/... strips case-insensitive localhost authority");
    check(bag::file_uri_to_path("file://LocalHost/tmp/main.bag") == "/tmp/main.bag",
          "file://LocalHost/tmp/... strips mixed-case localhost authority");
    check(bag::file_uri_to_path("file://server/share/dir%20one/main.bag") == "//server/share/dir one/main.bag",
          "UNC file://server/share/... preserves leading // prefix");
    check(bag::path_to_file_uri("//server/share/dir one/main.bag") == "file://server/share/dir%20one/main.bag",
          "UNC path //server/share/... encodes back to file://server/share/...");
    check(bag::file_uri_to_path(bag::path_to_file_uri("//server/share/dir one/main.bag")) ==
              "//server/share/dir one/main.bag",
          "UNC path roundtrips through path_to_file_uri/file_uri_to_path");

    // D-33: valid UTF-8 sequences pass through json_escape_str without Latin-1 mojibake.
    const std::string utf8_in = "file:///tmp/caf\xC3\xA9_\xF0\x9F\x9A\x80.bag";
    check(bag::json_escape_str(utf8_in) == utf8_in,
          "json_escape_str preserves valid UTF-8 multi-byte sequences verbatim");
    check(bag::json_escape_str("a\x80z") == "a\\ufffdz",
          "json_escape_str replaces ill-formed UTF-8 bytes with \\ufffd");
}

void test_module_eof_source_mapping() {
    auto path_ends_with = [](const std::string &path, const std::string &suffix) {
        return path == suffix ||
               (path.size() > suffix.size() && path[path.size() - suffix.size() - 1] == '/' &&
                path.compare(path.size() - suffix.size(), suffix.size(), suffix) == 0);
    };
    const std::string lib_src = "pub fn one() -> i64 { return 1; }\n";

    // 1. Root module without trailing LF (p001-eof-root-no-newline pattern).
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["main.bag"] = "use lib;\nfn main() -> i64 { return 0";
        opts.buffer_overrides["lib.bag"] = lib_src;
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty(), "module EOF without trailing LF produces diagnostic");
        if (!ar.diagnostics.empty()) {
            const auto &d = ar.diagnostics[0];
            check(d.code == "P001", "module EOF without trailing LF code is P001");
            check(path_ends_with(d.range.file, "main.bag"), "module EOF without trailing LF maps to main.bag");
            check(d.range.start.line == 2 && d.range.start.col == 28,
                  "module EOF without trailing LF maps to 2:28");
            check(d.range.lsp_start_line == 1 && d.range.lsp_start_character == 27,
                  "module EOF without trailing LF LSP position is 1:27");
        }
    }

    // 2. Root module with trailing LF and unclosed construct (p001-eof-root-unclosed pattern).
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["main.bag"] = "use lib;\nfn main() -> i64 {\n";
        opts.buffer_overrides["lib.bag"] = lib_src;
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty(), "module EOF with trailing LF produces diagnostic");
        if (!ar.diagnostics.empty()) {
            const auto &d = ar.diagnostics[0];
            check(d.code == "P001", "module EOF with trailing LF code is P001");
            check(path_ends_with(d.range.file, "main.bag"), "module EOF with trailing LF maps to main.bag");
            check(d.range.start.line == 3 && d.range.start.col == 1,
                  "module EOF with trailing LF maps to 3:1");
            check(d.range.lsp_start_line == 2 && d.range.lsp_start_character == 0,
                  "module EOF with trailing LF LSP position is 2:0");
        }
    }

    // 3. CRLF root module with and without trailing LF.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["main.bag"] = "use lib;\r\nfn main() -> i64 {\r\n";
        opts.buffer_overrides["lib.bag"] = lib_src;
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "P001" &&
                  ar.diagnostics[0].range.start.line == 3 && ar.diagnostics[0].range.start.col == 1,
              "module EOF with CRLF trailing newline maps to 3:1");
    }

    // 4. Minimal root module (`use lib;\nfn`) without trailing LF.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["main.bag"] = "use lib;\nfn";
        opts.buffer_overrides["lib.bag"] = lib_src;
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "P001" &&
                  path_ends_with(ar.diagnostics[0].range.file, "main.bag") &&
                  ar.diagnostics[0].range.start.line == 2 && ar.diagnostics[0].range.start.col == 3,
              "minimal module EOF maps to 2:3");
    }

    // 5. Unicode (4-byte UTF-8 astral char in comment) on final line without trailing LF.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        // Line 2: "fn main() -> i64 { // \xF0\x9F\x98\x80" -> 22 ASCII bytes + 4 UTF-8 bytes = 26 bytes, 24 UTF-16 units.
        opts.buffer_overrides["main.bag"] = "use lib;\nfn main() -> i64 { // \xF0\x9F\x98\x80";
        opts.buffer_overrides["lib.bag"] = lib_src;
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty(), "module EOF after Unicode comment produces diagnostic");
        if (!ar.diagnostics.empty()) {
            const auto &d = ar.diagnostics[0];
            check(d.code == "P001" && path_ends_with(d.range.file, "main.bag"), "module EOF after Unicode maps to main.bag P001");
            check(d.range.start.line == 2 && d.range.start.col == 27,
                  "module EOF after Unicode has byte column 27");
            check(d.range.lsp_start_line == 1 && d.range.lsp_start_character == 24,
                  "module EOF after Unicode has UTF-16 character 24");
        }
    }

    // 6. Ordinary non-EOF diagnostic in imported module still maps accurately.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "main.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["main.bag"] = "use lib;\nfn main() -> i64 { return lib::one(); }\n";
        opts.buffer_overrides["lib.bag"] = "pub fn one() -> i64 {\n    return true;\n}\n";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "T003" &&
                  path_ends_with(ar.diagnostics[0].range.file, "lib.bag") &&
                  ar.diagnostics[0].range.start.line == 2 && ar.diagnostics[0].range.start.col == 12,
              "non-EOF diagnostic in imported module maps to lib.bag:2:12");
    }

    // 7. Non-module multi-file composition EOF without trailing LF.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "b.bag";
        opts.extra_sources = {"a.bag", "b.bag"};
        opts.require_main_override = true;
        opts.buffer_overrides["a.bag"] = "fn helper() -> i64 { return 1; }";
        opts.buffer_overrides["b.bag"] = "fn main() -> i64 { return helper()";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "P001" &&
                  ar.diagnostics[0].range.file == "b.bag" &&
                  ar.diagnostics[0].range.start.line == 1 && ar.diagnostics[0].range.start.col == 35,
              "non-module multi-file EOF maps to b.bag:1:35");
    }

    // 8. Empty single file with require_main.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "empty.bag";
        opts.require_main_override = true;
        opts.buffer_overrides["empty.bag"] = "";
        const bag::AnalysisResult ar = bag::analyze(opts);
        const bool empty_file_match =
            !ar.diagnostics.empty() &&
            (ar.diagnostics[0].range.file == "empty.bag" ||
             (ar.diagnostics[0].range.file.size() >= 10 &&
              ar.diagnostics[0].range.file.substr(ar.diagnostics[0].range.file.size() - 10) == "/empty.bag"));
        check(ar.ok && empty_file_match &&
                  ar.diagnostics[0].range.start.line == 1 && ar.diagnostics[0].range.start.col == 1,
              "empty file diagnostic maps to empty.bag:1:1");
    }
}

void test_extern_c_analysis() {
    // 1. Valid extern "C" struct, import (authorized), and export: symbols, hover, definition.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "ffi.bag";
        opts.allow_services = {"foreign"};
        opts.ffi_allow = {"c_add"};
        opts.library_mode = true;
        opts.require_main_override = false;
        opts.buffer_overrides["ffi.bag"] =
            "extern \"C\" struct Pair {\n"
            "    a: i64,\n"
            "    b: u32\n"
            "}\n"
            "extern \"C\" fn imp_add(x: i64, y: i64) -> i64 as \"c_add\";\n"
            "extern \"C\" fn exp_pair(p: Pair) -> i64 as \"b5_pair\" {\n"
            "    return imp_add(p.a, p.b as i64);\n"
            "}\n";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && ar.clean, "valid extern C library analyzes cleanly");
        check(ar.diagnostics.empty(), "zero diagnostics on valid extern C library");
        const bag::DefinitionQueryResult dq = bag::query_definition(ar, "ffi.bag", 7, 13);
        check(dq.found && dq.target_symbol && dq.target_symbol->name == "imp_add",
              "go-to-definition resolves extern C import imp_add");
        const bag::HoverQueryResult hq = bag::query_hover(ar, "ffi.bag", 6, 15);
        check(hq.found && hq.signature.find("extern \"C\" fn exp_pair") != std::string::npos,
              "hover shows extern C fn signature");
    }

    // 2. Source-level type eligibility (F004): enum rejected BEFORE lowering.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "bad_enum.bag";
        opts.require_main_override = false;
        opts.buffer_overrides["bad_enum.bag"] =
            "enum Mode { A, B }\n"
            "extern \"C\" fn bad(m: Mode) -> i64 { return 0; }\n";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "F004",
              "enum parameter in extern C fn reports F004");
    }

    // 3. Unauthorized import (F007) and unallowlisted import (F008).
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "no_auth.bag";
        opts.require_main_override = false;
        opts.buffer_overrides["no_auth.bag"] = "extern \"C\" fn c_fn(x: i64) -> i64;\n";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "F007",
              "extern C import without --allow foreign reports F007");

        opts.allow_services = {"foreign"};
        const bag::AnalysisResult ar2 = bag::analyze(opts);
        check(ar2.ok && !ar2.diagnostics.empty() && ar2.diagnostics[0].code == "F008",
              "extern C import missing from --ffi-allow reports F008");
    }

    // 4. Library mode rejects host stdio (F009).
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "lib_io.bag";
        opts.library_mode = true;
        opts.require_main_override = false;
        opts.buffer_overrides["lib_io.bag"] =
            "extern \"C\" fn f() -> i64 {\n"
            "    write_stdout(\"hi\");\n"
            "    return 0;\n"
            "}\n";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && !ar.diagnostics.empty() && ar.diagnostics[0].code == "F009",
              "library mode rejects write_stdout with F009");
    }
}

void test_shared_bounded_json() {
    // 1. Valid types, escapes, Unicode BMP + astral surrogate pair, numbers, duplicate keys.
    {
        bag::JsonValue v;
        std::string err;
        const std::string src =
            "{"
            "\"s\":\"hi\\n\\t\\\"\\\\\\/\\u0041\\uD83D\\uDE00\","
            "\"bad_surr\":\"\\uD800\\u0041\","
            "\"z\":0,\"nz\":-0,"
            "\"imax\":9223372036854775807,\"imin\":-9223372036854775808,"
            "\"ovf\":9223372036854775808,\"flt\":1.5e-2,"
            "\"dup\":1,\"dup\":2,"
            "\"b\":true,\"nb\":false,\"n\":null,\"a\":[1,\"x\",{}]"
            "}";
        check(bag::parse_json(src, v, &err), "shared JSON parses comprehensive valid document");
        check(v.kind == bag::JsonValue::Kind::Object, "root is Object");
        check(v.get_str("s") == "hi\n\t\"\\/A\xF0\x9F\x98\x80", "surrogate pair decodes to 4-byte UTF-8");
        check(v.get_str("bad_surr") == "\xEF\xBF\xBD" "A",
              "unpaired high surrogate replaced with U+FFFD and preserves following \\u0041");
        check(v.get_int("z", -1) == 0 && v.get_int("nz", -1) == 0, "0 and -0 parse as Int 0");
        check(v.get_int("imax") == std::numeric_limits<long long>::max(), "INT64_MAX exact");
        check(v.get_int("imin") == std::numeric_limits<long long>::min(), "INT64_MIN exact");
        check(v.get("ovf") && v.get("ovf")->kind == bag::JsonValue::Kind::Float, "int64 overflow promotes to Float");
        check(v.get("flt") && v.get("flt")->kind == bag::JsonValue::Kind::Float, "scientific notation parses as Float");
        check(v.get_int("dup") == 1, "duplicate object member preserves first-match semantics");
        check(v.get("b") && v.get("b")->kind == bag::JsonValue::Kind::Bool && v.get("b")->bool_val, "true parses as Bool");
        check(v.get("nb") && v.get("nb")->kind == bag::JsonValue::Kind::Bool && !v.get("nb")->bool_val, "false parses as Bool");
        check(v.get("n") && v.get("n")->kind == bag::JsonValue::Kind::Null, "null parses as Null");
        check(v.get("a") && v.get("a")->kind == bag::JsonValue::Kind::Array && v.get("a")->arr_val.size() == 3, "array length 3");
    }

    // 2. Depth boundary: 128 succeeds, 129 fails deterministically.
    {
        std::string d128(128, '[');
        d128.append(128, ']');
        bag::JsonValue v;
        std::string err;
        check(bag::parse_json(d128, v, &err), "nesting depth 128 accepted");

        std::string d129(129, '[');
        d129.append(129, ']');
        err.clear();
        check(!bag::parse_json(d129, v, &err) && err.find("depth") != std::string::npos,
              "nesting depth 129 rejected with depth error");
    }

    // 3. Size boundary: exact max_bytes accepted, max_bytes + 1 rejected.
    {
        bag::JsonValue v;
        std::string err;
        const std::string small = "{\"a\":1}";
        check(bag::parse_json(small, v, &err, bag::JsonLimits{small.size(), bag::kMaxJsonDepth}),
              "exact size limit accepted");
        err.clear();
        check(!bag::parse_json(small, v, &err, bag::JsonLimits{small.size() - 1, bag::kMaxJsonDepth}) &&
                  err.find("size") != std::string::npos,
              "input exceeding size limit rejected");
    }

    // 4. Negative controls: leading zero, trailing dot, bad exponent, trailing input, truncated, bad escape.
    const char *bad_inputs[] = {
        "01",
        "-01",
        "1.",
        "1e",
        "1e+",
        "{\"a\":1} trailing",
        "{\"a\":",
        "\"unterminated",
        "\"\\x41\"",
        "\"\\u123\"",
        "\"raw\nnewline\"",
        "\"raw\ttab\"",
        "[1,]",
        "{\"a\":1,}",
        "",
    };
    for (const char *bad : bad_inputs) {
        bag::JsonValue v;
        std::string err;
        check(!bag::parse_json(bad, v, &err) && !err.empty(), "malformed JSON rejected with error message");
    }

    // 5. Project manifest enforces bounded JSON depth limit (newly bounded boundary in A3.1).
    {
        const auto tmp = std::filesystem::temp_directory_path() / "bag_a3_deep_manifest.json";
        {
            std::ofstream ofs(tmp, std::ios::binary);
            ofs << "{\"x\":";
            for (int i = 0; i < 130; i++) ofs << "[";
            for (int i = 0; i < 130; i++) ofs << "]";
            ofs << "}";
        }
        bag::ProjectManifest pm;
        std::string err;
        check(!bag::load_project_manifest(tmp.string(), pm, err) && err.find("depth") != std::string::npos,
              "load_project_manifest rejects >128-deep JSON with depth limit error");
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
}

void test_analysis_index_and_json_determinism() {
    // 1. Empty program: ok, clean (when component), empty tables, deterministic JSON.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "empty_comp.bag";
        opts.require_main_override = false;
        opts.buffer_overrides["empty_comp.bag"] = "";
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && ar.clean && ar.symbols.empty() && ar.references.empty(),
              "empty component produces empty symbols and references");
        const std::string j1 = bag::format_analyze_json(ar, true);
        const std::string j2 = bag::format_analyze_json(ar, true);
        check(j1 == j2 && !j1.empty(), "empty program analyze JSON is deterministic");
        bag::JsonValue parsed;
        check(bag::parse_json(j1, parsed), "empty program analyze JSON parses as valid JSON");
    }

    // 2. Duplicate items, shadowing, invalid references, nested declarations, non-ASCII comment.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "none";
        opts.focus_file = "edge_cases.bag";
        opts.require_main_override = false;
        opts.buffer_overrides["edge_cases.bag"] =
            "// caf\xC3\xA9 \xF0\x9F\x9A\x80\n"
            "struct S { a: i64, b: u32 }\n"
            "enum E { One, Two }\n"
            "fn dup(x: i64) -> i64 {\n"
            "    let x: i64 = 1;\n"
            "    return missing_fn(x);\n"
            "}\n"
            "fn dup(y: i64) -> i64 { return y; }\n";
        const bag::AnalysisResult ar1 = bag::analyze(opts);
        const bag::AnalysisResult ar2 = bag::analyze(opts);
        check(ar1.ok && !ar1.clean && !ar1.diagnostics.empty(), "duplicate/shadowing/unresolved produces diagnostics");
        bool saw_unresolved = false;
        for (const auto &r : ar1.references) {
            if (r.name == "missing_fn" && !r.resolved) saw_unresolved = true;
        }
        check(saw_unresolved, "unresolved reference recorded with resolved=false");
        const std::string a1 = bag::format_analyze_json(ar1, true);
        const std::string a2 = bag::format_analyze_json(ar2, true);
        check(a1 == a2, "repeated analyze + JSON serialization is byte-identical");
        const std::string s1 = bag::format_symbols_json(ar1, true);
        const std::string s2 = bag::format_symbols_json(ar2, true);
        check(s1 == s2, "repeated symbols JSON serialization is byte-identical");
        bag::JsonValue parsed;
        check(bag::parse_json(a1, parsed), "edge-case analyze JSON is valid RFC 8259 JSON");
    }
}

void test_checker_observer_contract() {
    // 1. Direct AnalysisDataObserver unit test: order, resolved/unresolved, local recording.
    {
        bag::AnalysisData data;
        bag::AnalysisDataObserver obs(data);
        bag::CheckObserver &iface = obs;
        const bag::Span ref_sp{10, 13, {1, 11}};
        const bag::Span decl_sp{0, 3, {1, 1}};
        iface.on_local("foo", "variable", decl_sp, decl_sp, bag::Type::I64, false, nullptr);
        iface.on_binding("foo", "", "var_read", ref_sp, decl_sp, bag::Type::I64);
        iface.on_unresolved("bar", "call", ref_sp, bag::Type::I64);
        check(data.locals.size() == 1 && data.locals[0].name == "foo" && data.locals[0].name_span.begin == 0,
              "observer records local in order");
        check(data.bindings.size() == 2 && data.bindings[0].resolved && data.bindings[0].name == "foo" &&
                  !data.bindings[1].resolved && data.bindings[1].name == "bar",
              "observer records binding and unresolved in order");
    }

    // 2. Absent observer (ordinary bag::check) vs analysis observer on same valid & invalid programs.
    {
        bag::SourceFile sf;
        sf.bytes =
            "fn helper(a: i64) -> i64 { return a + 1; }\n"
            "fn main() -> i64 {\n"
            "    let x: i64 = helper(41);\n"
            "    return x;\n"
            "}\n";
        const auto lexed = bag::lex_for_analysis(sf, false);
        const auto parsed = bag::parse_for_analysis(lexed.tokens, false);
        bag::TypeTable types;
        const auto err = bag::check(parsed.program, &types);
        check(!err.has_value(), "ordinary check without observer succeeds on valid program");
        bag::TypeTable atypes;
        const auto ares = bag::check_for_analysis(parsed.program, &atypes);
        check(!ares.first_error.has_value() && ares.analysis.locals.size() == 1 && ares.analysis.bindings.size() >= 2,
              "analysis observer records local and bindings without altering valid check");
    }
}

void test_recovery_isolation_adversarial() {
    // 1. Direct CheckRecovery unit contract: keeps first error only, take() clears.
    {
        bag::CheckRecovery rec;
        check(!rec.has_pending() && !rec.take().has_value(), "fresh CheckRecovery has no pending error");
        rec.record(bag::Diagnostic{"T001", bag::Span{1, 2, {1, 2}}, "first"});
        rec.record(bag::Diagnostic{"T003", bag::Span{5, 6, {2, 1}}, "second cascade"});
        check(rec.has_pending(), "CheckRecovery reports pending after record");
        const auto d = rec.take();
        check(d.has_value() && d->code == "T001" && d->message == "first",
              "CheckRecovery returns first recorded error and drops later cascade");
        check(!rec.has_pending() && !rec.take().has_value(), "CheckRecovery clears after take()");
    }

    // 2. Adversarial multi-error program: dependent errors within one fn, independent error in another,
    //    valid fn after broken fns, and exact first-error match with ordinary bag::check().
    {
        const std::string src =
            "fn ok_helper(v: i64) -> i64 { return v + 1; }\n"
            "fn broken_one(a: i64) -> i64 {\n"
            "    let bad: i64 = true;\n"
            "    let after: i64 = ok_helper(a);\n"
            "    return unknown_sym + after;\n"
            "}\n"
            "fn broken_two(b: i64) -> i64 {\n"
            "    return missing_other(b);\n"
            "}\n"
            "fn main() -> i64 {\n"
            "    return ok_helper(41);\n"
            "}\n";
        bag::SourceFile sf;
        sf.bytes = src;
        const auto lexed = bag::lex_for_analysis(sf, false);
        const auto parsed = bag::parse_for_analysis(lexed.tokens, false);

        bag::TypeTable c_types;
        const auto compile_err = bag::check(parsed.program, &c_types);
        bag::TypeTable a_types;
        const auto analysis_res = bag::check_for_analysis(parsed.program, &a_types);
        const auto analysis_res2 = bag::check_for_analysis(parsed.program, &a_types);

        check(compile_err.has_value() && analysis_res.first_error.has_value(),
              "both compile and analysis report error on adversarial program");
        if (compile_err && analysis_res.first_error) {
            check(compile_err->code == analysis_res.first_error->code &&
                      compile_err->span.begin == analysis_res.first_error->span.begin,
                  "first-error code and span match ordinary bag::check exactly");
        }
        check(analysis_res.check_diagnostics.size() == 2,
              "one diagnostic per broken function (cascade inside broken_one suppressed, broken_two still reported)");
        check(analysis_res.check_diagnostics.size() == analysis_res2.check_diagnostics.size() &&
                  analysis_res.analysis.bindings.size() == analysis_res2.analysis.bindings.size(),
              "repeated analysis runs are deterministic");

        // Verify `ok_helper` inside broken_one (after the T003 error) and inside main still resolved to ok_helper.
        int ok_helper_calls = 0;
        for (const auto &b : analysis_res.analysis.bindings) {
            if (b.name == "ok_helper" && b.resolved) ok_helper_calls++;
        }
        check(ok_helper_calls >= 2, "recovery resolves references after an error without retargeting");
    }
}

// CI-R2 WP-B4 (LSP-D2): automatic target selection must search the same module list as the
// chosen target (manifest module_path, then --module-path). Before the fix, a member file whose
// target imports a module found only through --module-path was not recognised as a member, and
// fell back to lone-file analysis (M001). Also: resolved_path of a module found through a
// cwd-relative --module-path is the file that was read, not a path under the project root.
void write_text(const std::filesystem::path &p, const std::string &text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

void test_target_membership_uses_effective_search() {
    namespace fs = std::filesystem;
    // A per-run directory, so concurrent runs cannot collide (CI-R2 review A-06).
    const fs::path base = fs::temp_directory_path() /
                          ("bag_cir2_lspd2_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(base);
    const fs::path proj = base / "proj";
    const fs::path ext = base / "ext";
    write_text(proj / "bag-project.json",
               "{\"schema\":\"bag-project-v1\",\"name\":\"p\",\"default_target\":\"app\","
               "\"targets\":[{\"name\":\"other\",\"entry\":\"other/main.bag\"},{\"name\":\"app\",\"entry\":\"src/main.bag\"}]}\n");
    write_text(proj / "src" / "main.bag", "use engine;\nfn main() -> i64 { return engine::run(); }\n");
    write_text(proj / "src" / "engine.bag", "use num;\npub fn run() -> i64 { return num::one(); }\n");
    write_text(proj / "other" / "main.bag", "fn main() -> i64 { return 0; }\n");
    write_text(ext / "num.bag", "pub fn one() -> i64 { return 1; }\n");
    const std::string engine = (proj / "src" / "engine.bag").string();

    // 1. Membership through --module-path (absolute): the member resolves inside its target.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "auto";
        opts.focus_file = engine;
        opts.module_path.push_back(ext.string());
        const bag::AnalysisResult ar = bag::analyze(opts);
        check(ar.ok && ar.diagnostics.empty(), "LSP-D2: member reached through --module-path analyses clean");
        const bag::ComposedContext ctx = bag::build_composed_context(opts);
        check(ctx.ok && ctx.is_project && ctx.target_name == "app",
              "LSP-D2: auto-selection picks the target whose graph reaches the member (not lone-file)");
    }
    // 2. Negative control: without the search root the module is genuinely missing (M001), so
    //    the fix does not hide a real resolution failure.
    {
        bag::ContextOptions opts;
        opts.manifest_path = "auto";
        opts.focus_file = engine;
        const bag::AnalysisResult ar = bag::analyze(opts);
        bool m001 = false;
        for (const auto &d : ar.diagnostics) m001 = m001 || d.code == "M001";
        check(m001, "LSP-D2 control: without --module-path the missing module is still M001");
    }
    // 3. Membership is decided by the target's graph: a file outside every graph is not a member.
    {
        write_text(proj / "src" / "stray.bag", "pub fn x() -> i64 { return 2; }\n");
        bag::ContextOptions opts;
        opts.manifest_path = "auto";
        opts.focus_file = (proj / "src" / "stray.bag").string();
        opts.module_path.push_back(ext.string());
        const bag::ComposedContext ctx = bag::build_composed_context(opts);
        check(ctx.ok && !ctx.is_project, "LSP-D2 control: a file no target reaches is analysed alone");
    }
    // 4. resolved_path of a module found through a cwd-relative --module-path.
    {
        const fs::path saved = fs::current_path();
        fs::current_path(base);
        bag::ContextOptions opts;
        opts.manifest_path = "auto";
        opts.focus_file = engine;
        opts.module_path.push_back("ext");
        const bag::ComposedContext ctx = bag::build_composed_context(opts);
        fs::current_path(saved);
        // Judged after the working directory is restored (review A-06): a relative resolved_path names the file
        // only as seen from the directory the analysis ran in, so it is resolved against `base` explicitly, and
        // it must be that very file, not merely some file that exists.
        bool found = false, same = false;
        for (const auto &seg : ctx.segments) {
            if (seg.path.size() >= 7 && seg.path.compare(seg.path.size() - 7, 7, "num.bag") == 0) {
                found = true;
                const fs::path rp(seg.resolved_path);
                const fs::path abs = rp.is_absolute() ? rp : base / rp;
                std::error_code ec;
                same = fs::equivalent(abs, ext / "num.bag", ec) && !ec;
            }
        }
        check(ctx.ok && ctx.target_name == "app" && found && same,
              "resolved_path of a cwd-relative --module-path module names the file that was read");
    }
    fs::remove_all(base);
}

}  // namespace

int main() {
    test_reversible_source_mapping();
    test_utf16_position_encoding();
    test_recovery_and_multiple_diagnostics();
    test_general_profile_analysis();
    test_uri_roundtrip();
    test_module_eof_source_mapping();
    test_extern_c_analysis();
    test_shared_bounded_json();
    test_analysis_index_and_json_determinism();
    test_checker_observer_contract();
    test_recovery_isolation_adversarial();
    test_target_membership_uses_effective_search();
    std::printf("analysis_tests: %d failures\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
