# Chapter 03 — Syntactic Grammar

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Stable candidate` | **Owner Status:** `Accepted as experimental only`

## 3.1 Program and Item Grammar

- **`[SPEC-03-001]` (Normative, Proposed):** A Bag-Lang translation unit consists of zero or more top-level items: imports (`use`, module mode), error declarations, struct declarations (including `extern "C" struct`), enum declarations, and function declarations (including `extern "C" fn` imports and exports).

```ebnf
program     ::= { use_decl } { item } EOF ;
use_decl    ::= "use" mod_path [ "as" ident ] ";" ;
mod_path    ::= ident { "::" ident } ;
item        ::= [ "pub" ] ( error_decl | struct_decl | enum_decl | fn_decl | extern_decl ) ;
error_decl  ::= "error" ident "{" error_variant { "," error_variant } "}" ;
error_variant ::= ident "=" int_lit ;
struct_decl ::= "struct" ident "{" field_decl { "," field_decl } "}" ;
field_decl  ::= ident ":" value_type ;
enum_decl   ::= "enum" ident "{" ident { "," ident } "}" ;
fn_decl     ::= "fn" ident "(" [ param_list ] ")" "->" return_type [ "!" ident ] block ;
extern_decl ::= "extern" "\"C\"" ( struct_decl
                                 | "fn" ident "(" [ param_list ] ")" "->" return_type [ "!" ident ] [ "as" str_lit ] ( ";" | block ) ) ;
param_list  ::= param { "," param } ;
param       ::= ident ":" param_type ;
```
*(Trailing commas in `error_decl`, `struct_decl`, `enum_decl`, and `param_list` are REJECTED with `P001`; leading `mut` on `param` is REJECTED with `P001`, `selfhost/src/21-parse.bag`.)*

## 3.2 Types, Statements and Expressions

- **`[SPEC-03-002]` (Normative, Proposed):** Context-sensitive type syntax (`21-parse.bag`):
```ebnf
scalar_type ::= "i64" | "u8" | "u16" | "u32" | "u64" | "bool" | "size" ;
value_type  ::= scalar_type | "[" int_lit "]" value_type | qident ;
param_type  ::= scalar_type | "[" "]" [ "mut" ] value_type | "own" "[" "]" value_type | qident ;
let_type    ::= value_type | "own" "[" "]" value_type ;
return_type ::= value_type | "own" "[" "]" value_type ;
qident      ::= ident [ "::" ident ] ;
```
- **`[SPEC-03-003]` (Normative, Proposed):** Statement syntax:
```ebnf
block       ::= "{" { stmt } "}" ;
stmt        ::= let_stmt | assign_stmt | if_stmt | for_stmt | while_stmt
              | loop_stmt | match_stmt | break_stmt | continue_stmt
              | return_stmt | fail_stmt | drop_stmt | call_stmt | block ;
let_stmt    ::= "let" [ "mut" ] ident [ ":" type ] "=" ( expr ";"
              | ( call_expr | alloc_expr ) "else" ident block ) ;
assign_stmt ::= place "=" expr ";" ;
if_stmt     ::= "if" expr block [ "else" ( if_stmt | block ) ] ;
for_stmt    ::= "for" ident "in" expr ".." expr block ;
while_stmt  ::= "while" expr block ;
loop_stmt   ::= "loop" block ;
match_stmt  ::= "match" expr "{" { match_arm } "}" ;
match_arm   ::= ( pattern { "|" pattern } | "else" ) "=>" block ;
return_stmt ::= "return" expr ";" ;
fail_stmt   ::= "fail" expr ";" ;
drop_stmt   ::= "drop" ident ";" ;
call_stmt   ::= [ "try" ] call_expr ";" ;
```
- **`[SPEC-03-004]` (Normative, Proposed):** Operator precedence (lowest to highest, left-associative except comparisons which are non-associative and rejected with `P002` when chained):
  1. `||`
  2. `&&`
  3. `==`, `!=`, `<`, `<=`, `>`, `>=` *(non-associative, `P002`)*
  4. `|`
  5. `^`
  6. `&`
  7. `<<`, `>>`
  8. `+`, `-`
  9. `*`, `/`, `%`
  10. `as` *type*
  11. Unary `-`, `!`, `~`
  12. Postfix `[i]`, `[lo..hi]`, `[..]`, `.field`

## 3.3 Parser Diagnostics & Bounded Nesting Limits

- **`[SPEC-03-005]` (Normative, Proposed):** Syntax errors produce deterministic parser diagnostics: `P001` (unexpected token / syntax error), `P002` (chained comparison), `P003` (reserved keyword used as identifier), `P004` (bounded parser limit exceeded: expression nesting > `256`, block nesting > `128`, params/args > `127`, struct fields/enum variants > `1,023`, match patterns > `65,536`, array literal elements > `65,536`).
- **`[SPEC-03-006]` (Normative, Proposed):** In CLI compilation, the first syntactic/type error is deterministically reported with exit code `1`. In native LSP mode, parser/checker error recovery is PERMITTED to report multiple diagnostics while preserving the primary diagnostic code.
