// Tokens (B1-CORE §2).
#pragma once

#include <string>
#include <string_view>

#include "source.hpp"

namespace bag {

enum class TokenKind { Keyword, Ident, Int, Punct, Str, Char, Eof };  // Str, Char: B8-CORE §2.2, §2.3

struct Token {
    TokenKind kind;
    std::string_view text;  // view into SourceFile::bytes; empty for Eof
    Span span;
};

// Keywords in use (B1 §2.4 plus B3-CORE §2.1). The name is historical.
bool is_b1_keyword(std::string_view word);
// Keywords reserved for later stages (B3-CORE §2.1); rejected as identifiers (P003).
bool is_reserved_keyword(std::string_view word);

// The bytes a lexed Str or Char token denotes (B8-CORE §2.2), given its text
// including the quotes. The token must have been accepted by the lexer.
std::string literal_bytes(std::string_view text);

}  // namespace bag
