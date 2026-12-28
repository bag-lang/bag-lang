# Chapter 02 — Lexical Grammar

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` | **Owner Status:** `Accepted as experimental only`

## 2.1 Source Encoding, Line Endings and Comments

- **`[SPEC-02-001]` (Normative, Proposed):** Source files MUST be valid byte sequences treated as ASCII/UTF-8 text. Line endings MUST accept LF (`\n`, `0x0A`) and CRLF (`\r\n`, `0x0D 0x0A`); a bare CR (`0x0D`) not followed by LF is REJECTED with `L002` (both outside and inside comments). Whitespace consists of space (`0x20`), horizontal tab (`0x09`), and line endings (`\n`, `\r\n`).
- **`[SPEC-02-002]` (Normative, Proposed):** Line comments begin with `//` and extend to the next LF or end-of-file. Block comments are UNSUPPORTED. In the bounded profile, source file size MUST NOT exceed `1,048,576` bytes (`L009`); in the general profile, this fixed ceiling is lifted subject to host memory limits.

## 2.2 Identifiers and Keywords

- **`[SPEC-02-003]` (Normative, Proposed):** Identifiers match `[A-Za-z_][A-Za-z0-9_]*`, MUST NOT be standalone `_` (REJECTED by the lexer with `L003`, `selfhost/src/10-lex.bag:L139-141`), and MUST NOT be any of the **40** lexical keywords (`selfhost/src/10-lex.bag:L103-132`):
  `as`, `alloc`, `bool`, `break`, `continue`, `const`, `drop`, `else`, `error`, `effects`, `enum`, `extern`, `fn`, `false`, `fail`, `for`, `if`, `i64`, `in`, `let`, `len`, `loop`, `mut`, `match`, `module`, `own`, `pub`, `return`, `struct`, `static`, `true`, `try`, `type`, `u8`, `u16`, `u32`, `u64`, `unsafe`, `use`, `while`.
  In the general profile, `size` is a contextual scalar type name and `extent` is a contextual built-in. Reserved-but-unused keywords (`const`, `effects`, `module`, `static`, `type`, `unsafe`) are REJECTED where an identifier is expected (`P003`).

## 2.3 Literals and Escape Sequences

- **`[SPEC-02-004]` (Normative, Proposed):**
  - **Integer literals:** Decimal (`0` or `[1-9][0-9]*`) or hexadecimal (`0x[0-9a-fA-F]+`). Leading zeros on non-zero decimal literals (e.g. `0123`) and malformed hex literals (`0x`) are REJECTED with `L004` (`10-lex.bag:L154-162`). Integer literals out of range for their resolved type are REJECTED during type-checking (`T011`).
  - **String literals:** `"..."` representing fixed-size byte sequences (`[]u8` literal). Raw bytes inside string literals MUST be printable ASCII (`0x20..0x7E`); raw newlines, control bytes (`< 0x20`), DEL (`0x7F`), and non-ASCII bytes (`>= 0x80`) are REJECTED with `L001` (`10-lex.bag:L252`). Permitted escapes: `\n`, `\r`, `\t`, `\0`, `\\`, `\"`, `\'`, `\xHH` (two hex digits). Unterminated strings (`L005`) and invalid escapes (`L006`) are REJECTED. In bounded profile, decoded string length MUST NOT exceed `65,536` bytes (`L008`).
  - **Character literals:** `'...'` representing a single `u8` byte with the same printable-ASCII (`0x20..0x7E`) and escape rules (`L001` on raw non-printable/non-ASCII; `L007` on empty/unterminated/multi-byte char).
  - **Boolean literals:** `true`, `false`.

## 2.4 Punctuators and Lexical Diagnostics

- **`[SPEC-02-005]` (Normative, Proposed):** Multi-character punctuators are `->`, `==`, `=>`, `!=`, `<=`, `<<`, `>=`, `>>`, `&&`, `||`, `..`. Single-character punctuators are `( ) { } [ ] , ; : = + - * / % < > ! & | ^ ~ .`. Module path separator `::` is lexed as two adjacent `:` tokens. Unrecognized bytes produce `L001`.
- **`[SPEC-02-006]` (Normative, Proposed):** Diagnostic codes `L001`–`L009` and 1-based `(line, col)` source positions are contractual. Human-facing diagnostic prose is INFORMATIVE and MAY evolve.

### Lexical EBNF (Informative Summary)
```ebnf
ident   ::= ( 'A'..'Z' | 'a'..'z' | '_' ) { 'A'..'Z' | 'a'..'z' | '0'..'9' | '_' } ;
int_lit ::= '0' | ( '1'..'9' { '0'..'9' } ) | ( "0x" hex_digit { hex_digit } ) ;
escape  ::= '\' ( 'n' | 'r' | 't' | '0' | '\' | '"' | "'" | ( 'x' hex_digit hex_digit ) ) ;
```
