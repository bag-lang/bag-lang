// Supplement S1 & LSP-01 foundation: compiler-derived semantic analysis,
// symbol indexing, reference resolution, hover/definition queries, and stable
// JSON serialization. Uses the authoritative Lexer, Parser, Checker, and
// Ownership passes without duplicating language rules.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ast.hpp"
#include "checker.hpp"
#include "diag.hpp"
#include "lexer.hpp"
#include "parser.hpp"
#include "project.hpp"

namespace bag {

struct AnalysisDiagnostic {
    std::string code;           // e.g. "L001", "P001", "T003", "T020"
    std::string phase;          // "lex", "parse", "check", "ownership"
    std::string severity = "error";
    std::string message;
    SourceRange range;          // mapped to original source file
    Span composed_span;         // span in composed compilation unit
};

struct SymbolInfo {
    std::size_t id = 0;
    std::string name;
    std::string kind;           // "function", "struct", "enum", "error", "field", "enum_variant",
                                // "error_variant", "parameter", "variable", "error_binding", "loop_variable"
    int lsp_kind = 13;          // LSP SymbolKind (12=Function, 23=Struct, 10=Enum, 8=Field, 22=EnumMember, 13=Variable)
    std::string type;           // source-syntax type string (e.g. "i64", "[]mut u8", "own []u8")
    std::string error_type;     // fallible function error type name, or empty
    std::string signature;      // human/agent-readable declaration signature
    std::string container_name; // enclosing function/struct/enum/error name, or empty
    bool is_mut = false;
    bool is_owner = false;
    bool is_builtin = false;
    std::optional<std::uint64_t> size_bytes;
    std::optional<std::uint64_t> variant_value;
    SourceRange range;          // full declaration span in original file
    SourceRange selection_range;// identifier span in original file
    Span composed_range;
    Span composed_selection_range;
    std::vector<SymbolInfo> children;
};

struct ReferenceInfo {
    std::string name;
    std::string kind;           // "call", "var_read", "var_write", "var_drop", "type_ref",
                                // "struct_lit", "field_init", "field_access", "variant_ref", "error_ref"
    std::string resolved_type;  // expression/binding type from Checker
    SourceRange range;          // reference site in original file
    Span composed_span;
    std::size_t target_symbol_id = 0;
    bool resolved = false;
};

struct DefinitionQueryResult {
    bool ok = true;
    std::string error_message;
    bool found = false;
    SourceLocation query_location;
    std::string queried_name;
    std::string query_role;     // "reference", "declaration", or "none"
    std::optional<ReferenceInfo> reference;
    std::optional<SymbolInfo> target_symbol;
};

struct HoverQueryResult {
    bool ok = true;
    std::string error_message;
    bool found = false;
    SourceLocation query_location;
    std::string name;
    std::string kind;
    std::string type;
    std::string signature;
    std::string markdown;
    SourceRange range;
    std::optional<SymbolInfo> target_symbol;
};

struct AnalysisResult {
    ComposedContext context;
    bool ok = false;            // true if context loaded and analysis ran
    bool clean = false;         // true if zero compiler diagnostics
    std::string phase_reached;  // "context", "lex", "parse", "check", "ownership"
    bool syntax_complete = false;    // lexing and parsing both succeeded for every item
    bool semantic_complete = false;  // and so did the checker and ownership, so the tables are whole
    std::vector<AnalysisDiagnostic> diagnostics;
    std::vector<SymbolInfo> symbols;        // top-level document symbols (with children)
    std::vector<SymbolInfo> declarations;   // flat table indexed by SymbolInfo::id
    std::vector<ReferenceInfo> references;  // resolved symbol references
};

// Runs full compiler intelligence analysis on the given context options.
AnalysisResult analyze(const ContextOptions &opts);

// Runs full compiler intelligence analysis on an already-constructed ComposedContext.
AnalysisResult analyze_context(ComposedContext ctx);

// Queries resolved definition at 1-based (line, byte_column) in `file`.
DefinitionQueryResult query_definition(const AnalysisResult &res, std::string_view file,
                                       std::size_t line_1based, std::size_t col_1based);

// Queries resolved definition at 0-based LSP (line, utf16_character) in `file`.
DefinitionQueryResult query_definition_lsp(const AnalysisResult &res, std::string_view file,
                                           std::size_t lsp_line_0based, std::size_t lsp_char_0based);

// Queries hover/type/signature info at 1-based (line, byte_column) in `file`.
HoverQueryResult query_hover(const AnalysisResult &res, std::string_view file,
                             std::size_t line_1based, std::size_t col_1based);

// Queries hover/type/signature info at 0-based LSP (line, utf16_character) in `file`.
HoverQueryResult query_hover_lsp(const AnalysisResult &res, std::string_view file,
                                 std::size_t lsp_line_0based, std::size_t lsp_char_0based);

// JSON serializers for CLI and agent tools (guaranteed valid RFC 8259 JSON):
std::string json_escape_str(std::string_view s);
std::string format_analyze_json(const AnalysisResult &res, bool all_files = false);
std::string format_symbols_json(const AnalysisResult &res, bool all_files = false);
std::string format_definition_json(const AnalysisResult &res, const DefinitionQueryResult &def);
std::string format_hover_json(const AnalysisResult &res, const HoverQueryResult &hov);
std::string format_context_json(const ComposedContext &ctx, bool utf8_pos = false);
std::string format_error_json(std::string_view command, std::string_view message);

}  // namespace bag
