// bagc: Baglang B1 front-end driver.
//
//   bagc lex [--spans] FILE   tokens, one per line ("KW fn", "IDENT x", "INT 42",
//                             "PUNCT ->", "EOF"); --spans appends " @line:col+len"
//   bagc parse FILE           canonical AST, one S-expression per function
//   bagc check FILE           "ok" if the program passes all B1 static rules
//   bagc ir FILE              validated typed IR (ADR-0013), canonical text
//   bagc emit-c FILE          ISO C11 for the program (ADR-0013 §7-§11)
//   bagc build FILE -o EXE [--cc CC] [--cflags FLAGS] [--timeout SECONDS]
//                             emit C, compile it with -std=c11 plus FLAGS (default -O2),
//                             write EXE, EXE.c and EXE.manifest.json as one consistent set
//                             (compiler: --cc, else $CC, else cc; GCC-style drivers only)
//   --profile general (any command; ADR-0026, proposed): the general profile. --host-stack N
//                             bounds the compiler's own stack and --call-budget N (emit-c, build)
//                             injects a limit on the program's active calls: test resources,
//                             never part of the language
//   bagc modules [--map] [--module-path D]... FILE
//                             the flat text of a module program (docs/spec/MODULES.md), or
//                             with --map its position map; a file not in module mode is
//                             its own flat text
//   --module-path D (parse, check, ir, emit-c, build, modules): one more directory to
//                             search for modules, after the entry file's own
//   --module-path D (analyze, symbols, definition, hover, lsp): one more directory
//                             to search while analyzing a module project
//   --allow S (check, ir, emit-c, build): host services S, a comma list of files, clock,
//                             console, window (B8-CORE §4.9, B-03, B-04); the services' lib/sys source must
//                             already be part of FILE (tools/b9/bagc_native.py appends it)
//
// On a language diagnostic, stdout carries exactly one machine-readable line
// ("Lnnn line:col", followed by the module's name if it is not in the root) and
// stderr a human-readable message. Exit status: 0 ok,
// 1 diagnostic, 2 usage or I/O error.
#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdio>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "analysis.hpp"
#include "build.hpp"
#include "checker.hpp"
#include "emit_c.hpp"
#include "ir.hpp"
#include "lexer.hpp"
#include "lsp.hpp"
#include "modules.hpp"
#include "parser.hpp"
#include "platform.hpp"
#include "project.hpp"

namespace {

// ADR-0026 (proposed): --profile general on any command.
bool g_general = false;
std::string g_profile_override;
std::optional<std::uint64_t> g_call_budget;

int usage() {
    std::fprintf(stderr, "usage: bagc lex [--spans] FILE | bagc parse [--module-path D] FILE | bagc check [--allow S] [--module-path D] FILE | bagc ir [--allow S] [--module-path D] FILE | bagc emit-c [--allow S] [--module-path D] [--profile bounded|general] [--allocation-budget BYTES] FILE | bagc build FILE -o EXE [--cc CC] [--cflags FLAGS] [--timeout SECONDS] [--allow S] [--module-path D] [--profile bounded|general] [--allocation-budget BYTES] | bagc modules [--map] [--module-path D] FILE | bagc analyze|symbols|context [OPTIONS] FILE | bagc definition|hover FILE --line N --column N [--module-path D] | bagc lsp [--project MANIFEST] [--module-path D]\n"
                         "any command: --profile bounded|general; with general: [--host-stack BYTES] [--call-budget CALLS]\n");
    return 2;
}

std::optional<std::uint64_t> parse_u64(const std::string &s) {
    if (s.empty()) return std::nullopt;
    std::uint64_t value = 0;
    const char *const begin = s.data();
    const char *const end = begin + s.size();
    const auto result = std::from_chars(begin, end, value, 10);
    if (result.ec != std::errc{} || result.ptr != end) return std::nullopt;
    return value;
}

std::optional<bag::SourceFile> read_source(const std::string &path) {
    bag::SourceFile src;
    src.path = path;
    if (!bag::platform::read_file(path, src.bytes)) return std::nullopt;
    return src;
}

const char *kind_name(bag::TokenKind k) {
    switch (k) {
    case bag::TokenKind::Keyword: return "KW";
    case bag::TokenKind::Ident: return "IDENT";
    case bag::TokenKind::Int: return "INT";
    case bag::TokenKind::Punct: return "PUNCT";
    case bag::TokenKind::Str: return "STR";
    case bag::TokenKind::Char: return "CHAR";
    case bag::TokenKind::Eof: return "EOF";
    }
    return "?";
}

// The elaboration of the program being compiled (MODULES §5, §7).
bag::Elaboration g_elaboration;
std::vector<std::string> g_module_path;

int report_in_module(const std::string &module, const std::string &path, std::size_t line, std::size_t col,
                     const bag::Diagnostic &d, bool demangle = true) {
    if (module == "main") std::printf("%s %zu:%zu\n", d.code.c_str(), line, col);
    else std::printf("%s %zu:%zu %s\n", d.code.c_str(), line, col, module.c_str());
    const std::string msg = demangle ? bag::demangle_message(d.message) : d.message;
    std::fprintf(stderr, "%s:%zu:%zu: error[%s]: %s\n", path.c_str(), line, col, d.code.c_str(), msg.c_str());
    return 1;
}

int report(const bag::SourceFile &src, const bag::Diagnostic &d) {
    if (g_elaboration.module_mode) {
        if (const auto at = bag::locate(g_elaboration, d.span.start.line, d.span.start.col))
            return report_in_module(at->module, at->path, at->line, at->col, d);
    }
    std::printf("%s %zu:%zu\n", d.code.c_str(), d.span.start.line, d.span.start.col);
    std::fprintf(stderr, "%s:%zu:%zu: error[%s]: %s\n", src.path.c_str(), d.span.start.line, d.span.start.col,
                 d.code.c_str(), d.message.c_str());
    return 1;
}

// MODULES §5: replaces a module program's text by its flat text. Returns false
// if elaboration reported a diagnostic.
bool elaborate_program(bag::SourceFile &src) {
    g_elaboration = bag::elaborate(src, g_module_path, {}, g_general);
    if (g_elaboration.error) {
        const bag::Diagnostic &d = *g_elaboration.error;
        report_in_module(g_elaboration.error_module, g_elaboration.error_path, d.span.start.line, d.span.start.col, d,
                         false);
        return false;
    }
    if (g_elaboration.module_mode) src.bytes = g_elaboration.flat;
    return true;
}

int cmd_modules(bag::SourceFile src, bool map) {
    if (!elaborate_program(src)) return 1;
    if (map) std::fputs(bag::module_map_text(g_elaboration).c_str(), stdout);
    else std::fwrite(src.bytes.data(), 1, src.bytes.size(), stdout);
    return 0;
}

int cmd_lex(const bag::SourceFile &src, bool spans) {
    const bag::LexResult r = bag::lex(src, g_general);
    if (r.error) return report(src, *r.error);
    for (const bag::Token &t : r.tokens) {
        if (t.kind == bag::TokenKind::Eof) {
            std::printf("EOF");
        } else {
            std::printf("%s %.*s", kind_name(t.kind), static_cast<int>(t.text.size()), t.text.data());
        }
        if (spans) std::printf(" @%zu:%zu+%zu", t.span.start.line, t.span.start.col, t.span.end - t.span.begin);
        std::printf("\n");
    }
    return 0;
}

int cmd_parse(const bag::SourceFile &src) {
    const bag::LexResult lexed = bag::lex(src, g_general);
    if (lexed.error) return report(src, *lexed.error);
    const bag::ParseResult parsed = bag::parse(lexed.tokens, g_general);
    if (parsed.error) return report(src, *parsed.error);
    std::fputs(bag::dump(parsed.program).c_str(), stdout);
    return 0;
}

// B8-CORE §4.9 (B-03): the host services this build allows (--allow files,clock,console,window,foreign).
unsigned g_allowed = 0;
bool g_library_mode = false;
std::string g_lib_prefix;  // B5 (proposed, A2.9): hosted library output
std::vector<std::string> g_ffi_allow;

bool parse_allow(std::string_view list) {
    while (!list.empty()) {
        const std::size_t comma = list.find(',');
        const std::string_view s = list.substr(0, comma);
        if (s == "files") g_allowed |= bag::kServiceFiles;
        else if (s == "clock") g_allowed |= bag::kServiceClock;
        else if (s == "console") g_allowed |= bag::kServiceConsole;
        else if (s == "window") g_allowed |= bag::kServiceWindow;
        else if (s == "foreign") g_allowed |= bag::kServiceForeign;
        else if (s != "none") return false;
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return true;
}

bool parse_ffi_allow(std::string_view list, std::vector<std::string> &out) {
    while (!list.empty()) {
        const std::size_t comma = list.find(',');
        const std::string_view s = list.substr(0, comma);
        if (s.empty()) return false;
        out.emplace_back(s);
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return true;
}

int cmd_check(const bag::SourceFile &src) {
    const bag::LexResult lexed = bag::lex(src, g_general);
    if (lexed.error) return report(src, *lexed.error);
    bag::ParseResult parsed = bag::parse(lexed.tokens, g_general);
    if (parsed.error) return report(src, *parsed.error);
    parsed.program.allowed = g_allowed;
    parsed.program.general = g_general;
    parsed.program.library_mode = g_library_mode;
    parsed.program.lib_prefix = g_lib_prefix;
    parsed.program.ffi_allow = g_ffi_allow;
    if (const auto err = bag::check(parsed.program)) return report(src, *err);
    std::printf("ok\n");
    return 0;
}

// Lex, parse, check, lower and validate. Returns the module, or sets the exit
// status to use (the diagnostic has already been reported).
std::optional<bag::ir::Module> front_to_ir(const bag::SourceFile &src, int &status) {
    const bag::LexResult lexed = bag::lex(src, g_general);
    if (lexed.error) {
        status = report(src, *lexed.error);
        return std::nullopt;
    }
    bag::ParseResult parsed = bag::parse(lexed.tokens, g_general);
    if (parsed.error) {
        status = report(src, *parsed.error);
        return std::nullopt;
    }
    parsed.program.allowed = g_allowed;
    parsed.program.general = g_general;
    parsed.program.library_mode = g_library_mode;
    parsed.program.lib_prefix = g_lib_prefix;
    parsed.program.ffi_allow = g_ffi_allow;
    bag::TypeTable types;
    if (const auto err = bag::check(parsed.program, &types)) {
        status = report(src, *err);
        return std::nullopt;
    }
    bag::ir::LowerResult lowered = bag::ir::lower(parsed.program, types);
    if (lowered.error) {
        report(src, *lowered.error);
        status = 4;  // internal error: a checker guarantee did not hold
        return std::nullopt;
    }
    if (const auto err = bag::ir::validate(lowered.module)) {
        report(src, *err);
        status = 4;  // internal error: lowering produced invalid IR
        return std::nullopt;
    }
    return std::move(lowered.module);
}

int cmd_emit_c(const bag::SourceFile &src, bool general_profile,
               std::optional<std::uint64_t> allocation_budget_bytes) {
    int status = 0;
    const auto m = front_to_ir(src, status);
    if (!m) return status;
    if (g_library_mode && g_lib_prefix.empty()) {
        std::fprintf(stderr, "bagc emit-c: --library requires --lib-prefix P\n");
        return 2;
    }
    std::fputs(bag::emit_c(*m, src.path, general_profile, allocation_budget_bytes, g_call_budget, g_lib_prefix).c_str(), stdout);
    return 0;
}

int cmd_build(const bag::SourceFile &src, const std::string &out, const std::string &cc, const std::string &cflags,
              int timeout, bool general_profile, std::optional<std::uint64_t> allocation_budget_bytes) {
    int status = 0;
    const auto m = front_to_ir(src, status);
    if (!m) return status;
    bag::BuildOptions o;
    o.source_path = src.path;
    o.source_bytes = src.bytes;
    for (const bag::ModuleFile &f : g_elaboration.files) o.modules.push_back(bag::BuildModule{f.name, f.path, f.bytes});
    if (m->library_mode) {
        std::fprintf(stderr, "bagc build: hosted library output is C source only: use bagc emit-c --library\n");
        return 2;
    }
    o.c_source = bag::emit_c(*m, src.path, general_profile, allocation_budget_bytes, g_call_budget);
    o.output = out;
    o.cc = cc;
    o.cflags = cflags;
    o.general_profile = general_profile;
    o.allocation_budget_bytes = allocation_budget_bytes;
    o.call_budget = g_call_budget;
    o.timeout_seconds = timeout;
#ifdef _WIN32
    if (g_allowed & bag::kServiceWindow) o.libs = {"-luser32", "-lgdi32"};  // B-04: the Win32 window service
#else
    if (general_profile) o.libs.push_back("-pthread");  // the program's main runs on a large-stack thread
#endif
    return bag::build(o);
}

int cmd_ir(const bag::SourceFile &src) {
    const bag::LexResult lexed = bag::lex(src, g_general);
    if (lexed.error) return report(src, *lexed.error);
    bag::ParseResult parsed = bag::parse(lexed.tokens, g_general);
    if (parsed.error) return report(src, *parsed.error);
    parsed.program.allowed = g_allowed;
    parsed.program.general = g_general;
    parsed.program.library_mode = g_library_mode;
    parsed.program.lib_prefix = g_lib_prefix;
    parsed.program.ffi_allow = g_ffi_allow;
    bag::TypeTable types;
    if (const auto err = bag::check(parsed.program, &types)) return report(src, *err);
    const bag::ir::LowerResult lowered = bag::ir::lower(parsed.program, types);
    if (lowered.error) {
        report(src, *lowered.error);
        return 4;  // internal error: a checker guarantee did not hold
    }
    const bag::ir::Module &m = lowered.module;
    if (const auto err = bag::ir::validate(m)) {
        report(src, *err);
        return 4;  // internal error: lowering produced invalid IR
    }
    std::fputs(bag::ir::print(m).c_str(), stdout);
    return 0;
}

int run_command(const std::vector<std::string> &args);

// ADR-0026 (proposed). The general profile has no nesting limit, so its compiler runs on the
// largest stack the host grants, and running out of stack or memory is exit 4 (diag.hpp).
int run_general(void *p) {
    try {
        return run_command(*static_cast<const std::vector<std::string> *>(p));
    } catch (const std::bad_alloc &) {
        bag::host_resource_failure("memory");
    } catch (const std::length_error &) {
        bag::host_resource_failure("memory");
    }
}

// Takes `--profile P` for the commands that had no profile before, and the general-only
// test options, out of args.
bool profile_options(std::vector<std::string> &args, std::uint64_t &host_stack) {
    bool budget_given = false;
    for (std::size_t i = 1; i < args.size();) {
        const std::string &a = args[i];
        const bool pair = i + 1 < args.size();
        if (a == "--profile" && pair) {
            g_profile_override = args[i + 1];
            if (g_profile_override == "general") g_general = true;
            else if (g_profile_override == "bounded") g_general = false;
            else return false;
            if (args[1] == "build" || args[1] == "emit-c") {  // parsed again, with its other options
                i += 2;
                continue;
            }
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
        } else if ((a == "--host-stack" || a == "--call-budget") && pair) {
            const auto v = parse_u64(args[i + 1]);
            if (!v) return false;
            if (a == "--host-stack") {
                host_stack = *v;
            } else {
                g_call_budget = *v;
                budget_given = true;
            }
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
        } else {
            i++;
        }
    }
    return !budget_given || g_general;
}

std::string read_stdin_all() {
    std::string out;
    char buf[4096];
    while (const std::size_t n = std::fread(buf, 1, sizeof(buf), stdin)) {
        out.append(buf, n);
    }
    return out;
}

bool parse_size_arg(std::string_view s, std::size_t &out) {
    if (s.empty()) return false;
    std::size_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const std::size_t digit = static_cast<std::size_t>(c - '0');
        if (v > (static_cast<std::size_t>(-1) - digit) / 10) return false;
        v = v * 10 + digit;
    }
    out = v;
    return true;
}

bool parse_allow_vec(std::string_view list, std::vector<std::string> &out) {
    while (!list.empty()) {
        const std::size_t comma = list.find(',');
        const std::string_view s = list.substr(0, comma);
        if (s == "files" || s == "clock" || s == "console" || s == "window" || s == "foreign") {
            out.emplace_back(s);
        } else if (s != "none" && !s.empty()) {
            return false;
        }
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return true;
}

int cmd_intelligence(std::string_view cmd, int argc, const char *const *argv) {
    bag::ContextOptions opts;
    opts.profile_override = g_profile_override;
    bool json_flag = false;
    bool all_files = false;
    bool zero_based = false;
    bool fail_on_error = false;
    std::optional<std::size_t> line_arg;
    std::optional<std::size_t> col_arg;
    std::string stdin_file;

    for (int i = 2; i < argc; i++) {
        const std::string_view a = argv[i];
        if (a == "--json") {
            json_flag = true;
        } else if (a == "--all-files") {
            all_files = true;
        } else if (a == "--zero-based") {
            zero_based = true;
        } else if (a == "--fail-on-error") {
            fail_on_error = true;
        } else if (a == "--mode" && i + 1 < argc) {
            const std::string_view mode = argv[++i];
            if (mode != "syntax" && mode != "program") {
                std::fprintf(stderr, "bagc %.*s: --mode is syntax or program\n", static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
            opts.syntax_only = mode == "syntax";
        } else if (a == "--no-main") {
            opts.require_main_override = false;
        } else if (a == "--require-main") {
            opts.require_main_override = true;
        } else if (a == "--project" && i + 1 < argc) {
            opts.manifest_path = argv[++i];
        } else if (a == "--target" && i + 1 < argc) {
            opts.target_name = argv[++i];
        } else if (a == "--source" && i + 1 < argc) {
            opts.extra_sources.push_back(argv[++i]);
        } else if (a == "--module-path" && i + 1 < argc) {
            opts.module_path.emplace_back(argv[++i]);
        } else if (a == "--allow" && i + 1 < argc) {
            if (!parse_allow_vec(argv[++i], opts.allow_services)) {
                std::fprintf(stderr, "bagc %.*s: invalid --allow value\n", static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
        } else if (a == "--ffi-allow" && i + 1 < argc) {
            if (!parse_ffi_allow(argv[++i], opts.ffi_allow)) {
                std::fprintf(stderr, "bagc %.*s: invalid --ffi-allow value\n", static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
        } else if (a == "--library") {
            opts.library_mode = true;
            opts.require_main_override = false;
        } else if (a == "--override" && i + 1 < argc) {
            const std::string_view spec = argv[++i];
            const std::size_t eq = spec.find('=');
            if (eq == std::string_view::npos || eq == 0 || eq + 1 >= spec.size()) {
                std::fprintf(stderr, "bagc %.*s: --override requires TARGET_FILE=BUFFER_PATH\n",
                             static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
            const std::string target_file(spec.substr(0, eq));
            const std::string buffer_path(spec.substr(eq + 1));
            std::string content;
            if (!bag::platform::read_file(buffer_path, content)) {
                std::fprintf(stderr, "bagc %.*s: cannot read override file %s\n",
                             static_cast<int>(cmd.size()), cmd.data(), buffer_path.c_str());
                return 2;
            }
            opts.buffer_overrides[target_file] = std::move(content);
        } else if (a == "--stdin-file" && i + 1 < argc) {
            stdin_file = argv[++i];
        } else if (a == "--line" && i + 1 < argc) {
            std::size_t v = 0;
            if (!parse_size_arg(argv[++i], v)) {
                std::fprintf(stderr, "bagc %.*s: invalid --line value\n", static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
            line_arg = v;
        } else if ((a == "--column" || a == "--col") && i + 1 < argc) {
            std::size_t v = 0;
            if (!parse_size_arg(argv[++i], v)) {
                std::fprintf(stderr, "bagc %.*s: invalid --column value\n", static_cast<int>(cmd.size()), cmd.data());
                return 2;
            }
            col_arg = v;
        } else if (!a.empty() && a[0] != '-' && opts.focus_file.empty()) {
            opts.focus_file = std::string(a);
        } else {
            std::fprintf(stderr, "bagc %.*s: unknown or misplaced argument '%.*s'\n",
                         static_cast<int>(cmd.size()), cmd.data(), static_cast<int>(a.size()), a.data());
            return 2;
        }
    }

    (void)json_flag;  // JSON is the canonical output format for intelligence subcommands.
    if (!stdin_file.empty()) {
        opts.buffer_overrides[stdin_file] = read_stdin_all();
        if (opts.focus_file.empty()) opts.focus_file = stdin_file;
    }

    if (opts.focus_file.empty() && opts.manifest_path.empty() && opts.extra_sources.empty()) {
        std::fprintf(stderr, "bagc %.*s: requires a FILE, --project MANIFEST, or --source FILE\n",
                     static_cast<int>(cmd.size()), cmd.data());
        return 2;
    }

    if (cmd == "definition" || cmd == "hover") {
        if (opts.focus_file.empty() || !line_arg.has_value() || !col_arg.has_value()) {
            std::fprintf(stderr, "bagc %.*s: requires FILE --line N --column N\n",
                         static_cast<int>(cmd.size()), cmd.data());
            return 2;
        }
        if (!zero_based && (*line_arg == 0 || *col_arg == 0)) {
            std::fprintf(stderr, "bagc %.*s: 1-based --line and --column must be >= 1 (or pass --zero-based)\n",
                         static_cast<int>(cmd.size()), cmd.data());
            return 2;
        }
    }

    const bag::AnalysisResult ar = bag::analyze(opts);
    if (!ar.context.error_message.empty()) {
        std::fprintf(stderr, "bagc %.*s: %s\n", static_cast<int>(cmd.size()), cmd.data(),
                     ar.context.error_message.c_str());
    }

    bool query_ok = true;
    if (cmd == "analyze") {
        std::fputs(bag::format_analyze_json(ar, all_files).c_str(), stdout);
    } else if (cmd == "symbols") {
        std::fputs(bag::format_symbols_json(ar, all_files).c_str(), stdout);
    } else if (cmd == "context") {
        std::fputs(bag::format_context_json(ar.context).c_str(), stdout);
    } else if (cmd == "definition") {
        const bag::DefinitionQueryResult dq = zero_based
            ? bag::query_definition_lsp(ar, opts.focus_file, *line_arg, *col_arg)
            : bag::query_definition(ar, opts.focus_file, *line_arg, *col_arg);
        query_ok = dq.ok;
        if (!dq.ok && ar.context.error_message.empty()) {
            std::fprintf(stderr, "bagc definition: %s\n", dq.error_message.c_str());
        }
        std::fputs(bag::format_definition_json(ar, dq).c_str(), stdout);
    } else if (cmd == "hover") {
        const bag::HoverQueryResult hq = zero_based
            ? bag::query_hover_lsp(ar, opts.focus_file, *line_arg, *col_arg)
            : bag::query_hover(ar, opts.focus_file, *line_arg, *col_arg);
        query_ok = hq.ok;
        if (!hq.ok && ar.context.error_message.empty()) {
            std::fprintf(stderr, "bagc hover: %s\n", hq.error_message.c_str());
        }
        std::fputs(bag::format_hover_json(ar, hq).c_str(), stdout);
    }

    if (!ar.context.error_message.empty() || !query_ok) return 1;
    if (fail_on_error && !ar.diagnostics.empty()) return 1;
    return 0;
}

int cmd_lsp(int argc, const char *const *argv) {
    bag::LspOptions opts;
    opts.profile_override = g_profile_override;
    for (int i = 2; i < argc; i++) {
        const std::string_view a = argv[i];
        if (a == "--project" && i + 1 < argc) {
            opts.manifest_path = argv[++i];
        } else if (a == "--target" && i + 1 < argc) {
            opts.target_name = argv[++i];
        } else if (a == "--module-path" && i + 1 < argc) {
            opts.module_path.emplace_back(argv[++i]);
        } else if (a == "--allow" && i + 1 < argc) {
            if (!parse_allow_vec(argv[++i], opts.allow_services)) return usage();
        } else {
            return usage();
        }
    }
    return bag::run_lsp_server(opts);
}

}  // namespace

int main(int argc_in, char **argv_in) {
    // ADR-0017 D3/D4: arguments as WTF-8 on Windows, and "\n" written as one byte.
    bag::platform::binary_stdio();
    std::vector<std::string> args = bag::platform::arguments(argc_in, argv_in);
#if defined(__SANITIZE_ADDRESS__)
    std::uint64_t host_stack = std::uint64_t{1} << 30;  // ASan poisons the whole of a thread's stack
#else
    std::uint64_t host_stack = std::uint64_t{1} << 46;
#endif
    if (!profile_options(args, host_stack)) return usage();
    if (!g_general) return run_command(args);
    const int status = bag::platform::run_on_large_stack(host_stack, bag::host_stack_floor, run_general, &args);
    if (status < 0) bag::host_resource_failure("no stack could be reserved for the compiler");
    return status;
}

namespace {

int run_command(const std::vector<std::string> &args) {
    const int argc = static_cast<int>(args.size());
    std::vector<const char *> ptrs;
    for (const auto &a : args) ptrs.push_back(a.c_str());
    const char *const *argv = ptrs.data();
    if (argc >= 2) {
        const std::string_view cmd0 = argv[1];
        if (cmd0 == "lsp") return cmd_lsp(argc, argv);
        if (cmd0 == "analyze" || cmd0 == "symbols" || cmd0 == "definition" || cmd0 == "hover" || cmd0 == "context") {
            return cmd_intelligence(cmd0, argc, argv);
        }
    }
    if (argc < 3) return usage();
    const std::string_view cmd = argv[1];
    if (cmd == "lex") {
        bool spans = false;
        int i = 2;
        if (std::string_view(argv[i]) == "--spans") {
            spans = true;
            i++;
        }
        if (i != argc - 1) return usage();
        const auto src = read_source(argv[i]);
        if (!src) {
            std::fprintf(stderr, "bagc: cannot read %s\n", argv[i]);
            return 2;
        }
        return cmd_lex(*src, spans);
    }
    if (cmd == "build") {
        std::string file, out, cflags = "-O2", timeout = "300";
        std::string profile = "bounded";
        std::optional<std::uint64_t> allocation_budget_bytes;
        bool budget_given = false;
        const auto env_cc = bag::platform::get_env("CC");
        std::string cc = env_cc && !env_cc->empty() ? *env_cc : "cc";
        for (int i = 2; i < argc; i++) {
            const std::string_view a = argv[i];
            if ((a == "-o" || a == "--cc" || a == "--cflags" || a == "--timeout" || a == "--profile" ||
                 a == "--allocation-budget") && i + 1 < argc) {
                const std::string value = argv[++i];
                if (a == "-o") out = value;
                else if (a == "--cc") cc = value;
                else if (a == "--cflags") cflags = value;
                else if (a == "--timeout") timeout = value;
                else if (a == "--profile") profile = value;
                else {
                    budget_given = true;
                    allocation_budget_bytes = parse_u64(value);
                }
            } else if (a == "--allow" && i + 1 < argc) {
                if (!parse_allow(argv[++i])) return usage();
            } else if (a == "--ffi-allow" && i + 1 < argc) {
                if (!parse_ffi_allow(argv[++i], g_ffi_allow)) return usage();
            } else if (a == "--library") {
                g_library_mode = true;
            } else if (a == "--lib-prefix" && i + 1 < argc) {
                g_lib_prefix = argv[++i];
                bool ok = !g_lib_prefix.empty() && g_lib_prefix.size() <= 64 &&
                          (std::isalpha(static_cast<unsigned char>(g_lib_prefix[0])) || g_lib_prefix[0] == '_');
                for (const char c : g_lib_prefix) ok = ok && (std::isalnum(static_cast<unsigned char>(c)) || c == '_');
                if (!ok) return usage();
            } else if (a == "--module-path" && i + 1 < argc) {
                g_module_path.emplace_back(argv[++i]);
            } else if (file.empty() && !a.empty() && a[0] != '-') {
                file = argv[i];
            } else {
                return usage();
            }
        }
        if (file.empty() || out.empty() || (profile != "bounded" && profile != "general") ||
            (budget_given && (!allocation_budget_bytes || *allocation_budget_bytes > static_cast<std::uint64_t>(INT64_MAX) ||
                              profile != "general"))) return usage();
        auto src = read_source(file);
        if (!src) {
            std::fprintf(stderr, "bagc: cannot read %s\n", file.c_str());
            return 2;
        }
        if (!elaborate_program(*src)) return 1;
        int secs = 0;
        for (const char c : timeout) {
            if (c < '0' || c > '9' || secs > 86400) return usage();
            secs = secs * 10 + (c - '0');
        }
        if (secs <= 0) return usage();
        return cmd_build(*src, out, cc, cflags, secs, profile == "general", allocation_budget_bytes);
    }
    if (cmd == "emit-c") {
        std::string file, profile = "bounded";
        std::optional<std::uint64_t> allocation_budget_bytes;
        bool budget_given = false;
        for (int i = 2; i < argc; i++) {
            const std::string_view a = argv[i];
            if ((a == "--profile" || a == "--allocation-budget") && i + 1 < argc) {
                const std::string value = argv[++i];
                if (a == "--profile") profile = value;
                else {
                    budget_given = true;
                    allocation_budget_bytes = parse_u64(value);
                }
            } else if (a == "--allow" && i + 1 < argc) {
                if (!parse_allow(argv[++i])) return usage();
            } else if (a == "--ffi-allow" && i + 1 < argc) {
                if (!parse_ffi_allow(argv[++i], g_ffi_allow)) return usage();
            } else if (a == "--library") {
                g_library_mode = true;
            } else if (a == "--lib-prefix" && i + 1 < argc) {
                g_lib_prefix = argv[++i];
                bool ok = !g_lib_prefix.empty() && g_lib_prefix.size() <= 64 &&
                          (std::isalpha(static_cast<unsigned char>(g_lib_prefix[0])) || g_lib_prefix[0] == '_');
                for (const char c : g_lib_prefix) ok = ok && (std::isalnum(static_cast<unsigned char>(c)) || c == '_');
                if (!ok) return usage();
            } else if (a == "--module-path" && i + 1 < argc) {
                g_module_path.emplace_back(argv[++i]);
            } else if (file.empty() && !a.empty() && a[0] != '-') {
                file = argv[i];
            } else {
                return usage();
            }
        }
        if (file.empty() || (profile != "bounded" && profile != "general") ||
            (budget_given && (!allocation_budget_bytes || *allocation_budget_bytes > static_cast<std::uint64_t>(INT64_MAX) ||
                              profile != "general"))) return usage();
        auto src = read_source(file);
        if (!src) {
            std::fprintf(stderr, "bagc: cannot read %s\n", file.c_str());
            return 2;
        }
        if (!elaborate_program(*src)) return 1;
        return cmd_emit_c(*src, profile == "general", allocation_budget_bytes);
    }
    if (cmd == "modules") {
        std::string file;
        bool map = false;
        for (int i = 2; i < argc; i++) {
            const std::string_view a = argv[i];
            if (a == "--map") map = true;
            else if (a == "--module-path" && i + 1 < argc) g_module_path.emplace_back(argv[++i]);
            else if (file.empty() && !a.empty() && a[0] != '-') file = argv[i];
            else return usage();
        }
        if (file.empty()) return usage();
        const auto src = read_source(file);
        if (!src) {
            std::fprintf(stderr, "bagc: cannot read %s\n", file.c_str());
            return 2;
        }
        return cmd_modules(*src, map);
    }
    if (cmd == "parse" || cmd == "check" || cmd == "ir") {
        // Options before or after FILE, as build and emit-c take them (W3, D-12).
        std::string file;
        for (int i = 2; i < argc; i++) {
            const std::string_view a = argv[i];
            if (a == "--allow" && cmd != "parse" && i + 1 < argc) {
                if (!parse_allow(argv[++i])) return usage();
            } else if (a == "--ffi-allow" && cmd != "parse" && i + 1 < argc) {
                if (!parse_ffi_allow(argv[++i], g_ffi_allow)) return usage();
            } else if (a == "--library" && cmd != "parse") {
                g_library_mode = true;
            } else if (a == "--lib-prefix" && cmd != "parse" && i + 1 < argc) {
                g_lib_prefix = argv[++i];
            } else if (a == "--module-path" && i + 1 < argc) {
                g_module_path.emplace_back(argv[++i]);
            } else if (file.empty() && !a.empty() && a[0] != '-') {
                file = argv[i];
            } else {
                return usage();
            }
        }
        if (file.empty()) return usage();
        auto src = read_source(file);
        if (!src) {
            std::fprintf(stderr, "bagc: cannot read %s\n", file.c_str());
            return 2;
        }
        if (!elaborate_program(*src)) return 1;
        if (cmd == "ir") return cmd_ir(*src);
        return cmd == "parse" ? cmd_parse(*src) : cmd_check(*src);
    }
    return usage();
}

}  // namespace
