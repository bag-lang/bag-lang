// B1 lexer (B1-CORE §1–§2).
#pragma once

#include <optional>
#include <vector>

#include "diag.hpp"
#include "token.hpp"

namespace bag {

// Implementation limit (§1.4).
inline constexpr std::size_t kMaxSourceBytes = 1048576;
// B8-CORE §2.2 (L008).
inline constexpr std::size_t kMaxStringBytes = 65536;

struct LexResult {
    std::vector<Token> tokens;         // ends with Eof when error is empty
    std::optional<Diagnostic> error;   // the first lexical error (§2.8)
};

// Tokens hold views into `src.bytes`, so `src` must outlive the result.
// ADR-0026: `general` drops the L009 and L008 byte limits; every other rule is the same.
LexResult lex(const SourceFile &src, bool general = false);

// Like lex(src), but when a lexical error occurs, preserves any tokens already
// lexed before the error (terminated by Eof) alongside `error` for analysis tools.
LexResult lex_for_analysis(const SourceFile &src, bool general = false);

}  // namespace bag
