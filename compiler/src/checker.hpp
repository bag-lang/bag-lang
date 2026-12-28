// Static checker for B1 (B1-CORE §4–§6) plus B3 (B3-CORE §4–§6): names,
// types, literal typing, mutability, slices, aliasing, errors, termination.
#pragma once

#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ast.hpp"
#include "diag.hpp"

namespace bag {

// Returns the first static error (T001–T022), or nothing if the program is
// well-formed. Conformance cases contain one violation each, so the order in
// which rules are checked within the phase is not specified (B1 §6.8).
// The final type of every checked expression, after literal typing (B3-CORE
// §4.4). Lowering reads types from here and never re-derives one (ADR-0016 D1).
using TypeTable = std::unordered_map<const Expr *, Type>;

std::optional<Diagnostic> check(const Program &program, TypeTable *types = nullptr);

// Additive metadata for developer tools, recorded by the checker at the point it
// resolves each name, so a tool never needs a second resolver. A declaration span
// that is empty names a built-in, which has no source location.
struct AnalysisLocal {
    std::string_view name;
    const char *kind;  // "variable", "loop_variable", "error_binding"
    Span name_span;
    Span full_span;
    Type type;
    bool is_mut;
    const Function *owner;
};

struct AnalysisBinding {
    std::string_view name;
    std::string_view container;  // the enum or error type of a variant
    const char *kind;  // "var_read", "var_write", "var_drop", "call", "type_ref", "error_ref",
                       // "struct_lit", "field_access", "field_init", "variant_ref"
    Span reference;
    Span declaration;
    Type type;
    bool resolved;
};

struct AnalysisData {
    std::vector<AnalysisLocal> locals;
    std::vector<AnalysisBinding> bindings;
};

struct CheckAnalysisOptions {
    bool require_main = true;
    bool continue_across_functions = true;
};

struct CheckAnalysisResult {
    std::optional<Diagnostic> first_error;
    std::vector<Diagnostic> check_diagnostics;
    std::vector<Diagnostic> ownership_diagnostics;
    std::map<std::string_view, std::uint64_t> struct_sizes;
    AnalysisData analysis;
};

// Runs the authoritative static checker and ownership checker for analysis tools,
// optionally continuing across functions and skipping the main() entrypoint check
// when analysing a component/library context.
CheckAnalysisResult check_for_analysis(const Program &program, TypeTable *types = nullptr,
                                       const CheckAnalysisOptions &opts = {});

}  // namespace bag
