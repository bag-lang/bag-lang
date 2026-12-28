// B1 parser (B1-CORE §3): recursive descent over the token stream.
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "ast.hpp"
#include "diag.hpp"
#include "token.hpp"

namespace bag {

struct ParseResult {
    Program program;
    std::optional<Diagnostic> error;  // the first parse error; program is unusable if set
};

struct ParseAnalysisResult {
    Program program;                  // completed top-level items recovered by the same parser
    std::optional<Diagnostic> error;  // the authoritative first parse error (matches parse())
    std::vector<Diagnostic> errors;   // all parse diagnostics encountered across items
};

// `tokens` must end with Eof (a successful LexResult).
// ADR-0026: `general` drops the nesting and member-count limits of B1 §3.8, B3 §3.7 and
// B8 §3.7, and adds the contextual type `size` and builtin `extent`.
ParseResult parse(const std::vector<Token> &tokens, bool general = false);

// Like parse(tokens), using the same Parser, but preserves valid top-level
// items before and after a syntax error for analysis/editor tools.
ParseAnalysisResult parse_for_analysis(const std::vector<Token> &tokens, bool general = false);

// Canonical S-expression dump, one line per function (format in
// conformance/b1/parse/README.md).
std::string dump(const Program &program);

}  // namespace bag
