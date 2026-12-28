// Lexer for B1 plus B3 (B3-CORE §2) plus B8 (B8-CORE §2). Each rule cites the section it implements.
#include "lexer.hpp"

#include <array>
#include <string>

namespace bag {
namespace {

// B1 §2.4 plus B3-CORE §2.1 plus B3-02 §2.1.
constexpr std::array<std::string_view, 24> kKeywords = {
    "fn", "let", "mut", "if", "else", "return", "true", "false", "i64", "bool",            // B1
    "u8", "u16", "u32", "u64", "error", "fail", "try", "in", "len", "for", "as",            // B3
    "own", "alloc", "drop"};                                                                // B3-02
constexpr std::array<std::string_view, 16> kReserved = {
    "while", "loop", "break", "continue", "struct", "enum", "match", "type",
    "effects", "unsafe", "module", "use", "pub", "const", "static", "extern"};
// B1 §2.6, B3-CORE §2.3: two-character punctuators are tried before one-character ones.
// B8-CORE §2.5 adds "=>".
constexpr std::array<std::string_view, 11> kTwoChar = {"->", "==", "!=", "<=", ">=", "&&", "||", "..", "<<", ">>", "=>"};
constexpr std::string_view kOneChar = "(){},;:=+-*/%<>![].&|^~";

bool is_ident_start(unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
bool is_hex_digit(unsigned char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

class Lexer {
public:
    explicit Lexer(const SourceFile &src, bool general = false, bool keep_partial = false)
        : src_(src.bytes), general_(general), keep_partial_(keep_partial) {}

    LexResult run() {
        LexResult out;
        if (!general_ && src_.size() > kMaxSourceBytes) {
            out.error = Diagnostic{"L009", span_here(0), "source exceeds the 1 MiB implementation limit"};
            if (keep_partial_) out.tokens.push_back(Token{TokenKind::Eof, std::string_view{}, span_here(0)});
            return out;
        }
        while (pos_ < src_.size()) {
            const unsigned char c = at(0);
            if (c == 0x00) return fail(out, "L001", "NUL byte");
            if (c == '\r') {
                if (!has(1) || at(1) != '\n') return fail(out, "L002", "CR not followed by LF");
                advance(2);
                continue;
            }
            if (c == ' ' || c == '\t' || c == '\n') {
                advance(1);
                continue;
            }
            if (c == '/' && has(1) && at(1) == '/') {  // §2.2
                advance(2);
                while (pos_ < src_.size() && at(0) != '\n') {
                    if (at(0) == 0x00) return fail(out, "L001", "NUL byte in comment");
                    if (at(0) == '\r') {
                        if (!has(1) || at(1) != '\n') return fail(out, "L002", "CR not followed by LF");
                        break;  // CR LF ends the comment; the main loop consumes it.
                    }
                    advance(1);
                }
                continue;
            }
            if (c < 0x20 || c > 0x7E) return fail(out, "L001", "byte outside printable ASCII");  // §1.1
            if (c == '"' || c == '\'') {  // B8-CORE §2.2, §2.3
                if (!quoted(out, c)) return out;
                continue;
            }
            if (is_ident_start(c)) {
                std::size_t n = 1;
                while (has(n) && (is_ident_start(at(n)) || is_digit(at(n)))) n++;
                const std::string_view word = src_.substr(pos_, n);
                if (word == "_") return fail(out, "L003", "'_' is reserved");  // §2.3
                const TokenKind kind =
                    (is_b1_keyword(word) || is_reserved_keyword(word)) ? TokenKind::Keyword : TokenKind::Ident;
                push(out, kind, n);
                continue;
            }
            if (c == '0' && has(1) && at(1) == 'x') {  // B3-CORE §2.2: hexadecimal
                std::size_t n = 2;
                while (has(n) && is_hex_digit(at(n))) n++;
                if (n == 2) return fail(out, "L004", "'0x' must be followed by a hexadecimal digit");
                push(out, TokenKind::Int, n);
                continue;
            }
            if (is_digit(c)) {  // B1 §2.5
                std::size_t n = 1;
                while (has(n) && is_digit(at(n))) n++;
                if (c == '0' && n > 1) return fail(out, "L004", "integer literal with a leading zero");
                push(out, TokenKind::Int, n);
                continue;
            }
            if (has(1)) {
                const std::string_view two = src_.substr(pos_, 2);
                bool matched = false;
                for (const auto t : kTwoChar) {
                    if (t == two) {
                        matched = true;
                        break;
                    }
                }
                if (matched) {
                    push(out, TokenKind::Punct, 2);
                    continue;
                }
            }
            if (kOneChar.find(static_cast<char>(c)) != std::string_view::npos) {
                push(out, TokenKind::Punct, 1);
                continue;
            }
            return fail(out, "L001", std::string("unexpected character '") + static_cast<char>(c) + "'");  // §2.6
        }
        out.tokens.push_back(Token{TokenKind::Eof, std::string_view{}, span_here(0)});
        return out;
    }

private:
    std::string_view src_;
    bool general_ = false;
    bool keep_partial_ = false;
    std::size_t pos_ = 0;
    Pos here_;

    [[nodiscard]] bool has(std::size_t off) const { return pos_ + off < src_.size(); }
    [[nodiscard]] unsigned char at(std::size_t off) const { return static_cast<unsigned char>(src_[pos_ + off]); }
    [[nodiscard]] Span span_here(std::size_t len) const { return Span{pos_, pos_ + len, here_}; }

    void advance(std::size_t n) {
        for (std::size_t i = 0; i < n; i++, pos_++) {
            if (src_[pos_] == '\n') {  // §2.8: only LF starts a new line
                here_.line++;
                here_.col = 1;
            } else {
                here_.col++;
            }
        }
    }
    void push(LexResult &out, TokenKind kind, std::size_t len) {
        out.tokens.push_back(Token{kind, src_.substr(pos_, len), span_here(len)});
        advance(len);
    }
    LexResult &fail(LexResult &out, const char *code, std::string message) {
        if (keep_partial_) {
            out.tokens.push_back(Token{TokenKind::Eof, std::string_view{}, span_here(0)});
        } else {
            out.tokens.clear();
        }
        out.error = Diagnostic{code, span_here(1), std::move(message)};
        return out;
    }
    // Reports an error at byte offset `off` from the current position.
    bool fail_at(LexResult &out, std::size_t off, const char *code, std::string message) {
        const std::size_t start = pos_;
        const Pos start_pos = here_;
        advance(off);  // literals never contain LF, so this only moves the column
        fail(out, code, std::move(message));
        pos_ = start;
        here_ = start_pos;
        return false;
    }

    // One string or character literal starting at the current quote byte. On
    // success pushes the token; otherwise records the error and returns false.
    bool quoted(LexResult &out, unsigned char quote) {
        std::size_t n = 1;     // bytes consumed, including the opening quote
        std::size_t elems = 0; // elements (decoded bytes) seen
        const bool is_char = quote == '\'';
        for (;;) {
            if (!has(n) || at(n) == '\n' || at(n) == '\r')
                return fail_at(out, 0, "L005", is_char ? "unterminated character literal" : "unterminated string literal");
            const unsigned char b = at(n);
            if (b == quote) {
                if (is_char && elems == 0) return fail_at(out, 0, "L007", "empty character literal");
                n++;
                break;
            }
            // B8 §2.3: an invalid byte is L001 even where the closing quote should be.
            if (b < 0x20 || b > 0x7E) return fail_at(out, n, "L001", "byte outside printable ASCII in a literal");
            if (is_char && elems == 1) return fail_at(out, 0, "L007", "character literal with more than one element");
            if (b == '\\') {
                // B8 §2.2: an escape cut short by LF, CR or the end of the file is L005.
                auto ends = [&](std::size_t k) { return !has(k) || at(k) == '\n' || at(k) == '\r'; };
                if (ends(n + 1)) return fail_at(out, 0, "L005", "unterminated literal inside an escape");
                const unsigned char e = at(n + 1);
                if (e == 'n' || e == 'r' || e == 't' || e == '0' || e == '\\' || e == '"' || e == '\'') {
                    n += 2;
                } else if (e == 'x') {
                    if (ends(n + 2) || (is_hex_digit(at(n + 2)) && ends(n + 3)))
                        return fail_at(out, 0, "L005", "unterminated literal inside an escape");
                    if (!is_hex_digit(at(n + 2)) || !is_hex_digit(at(n + 3)))
                        return fail_at(out, n, "L006", "invalid escape sequence");
                    n += 4;
                } else {
                    return fail_at(out, n, "L006", "invalid escape sequence");
                }
            } else {
                n++;
            }
            elems++;
        }
        if (!general_ && !is_char && elems > kMaxStringBytes) return fail_at(out, 0, "L008", "string literal longer than 65 536 bytes");
        push(out, is_char ? TokenKind::Char : TokenKind::Str, n);
        return true;
    }
};

}  // namespace

bool is_b1_keyword(std::string_view word) {
    for (const auto k : kKeywords)
        if (k == word) return true;
    return false;
}

bool is_reserved_keyword(std::string_view word) {
    for (const auto k : kReserved)
        if (k == word) return true;
    return false;
}

LexResult lex(const SourceFile &src, bool general) { return Lexer(src, general).run(); }

LexResult lex_for_analysis(const SourceFile &src, bool general) { return Lexer(src, general, true).run(); }

std::string literal_bytes(std::string_view text) {
    std::string out;
    auto hex = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
    for (std::size_t i = 1; i + 1 < text.size(); i++) {
        char c = text[i];
        if (c == '\\') {
            const char e = text[++i];
            switch (e) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case '0': c = '\0'; break;
            case 'x':
                c = static_cast<char>(hex(text[i + 1]) * 16 + hex(text[i + 2]));
                i += 2;
                break;
            default: c = e; break;  // \\ \" \'
            }
        }
        out.push_back(c);
    }
    return out;
}

}  // namespace bag
