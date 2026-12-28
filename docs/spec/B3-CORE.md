# B3-CORE: fixed-width integers, arrays, slices, loops and checked errors

**Status:** PROPOSED · **Packet:** B3-01 · **Date:** 2026-10-16
**Design and rationale:** ADR-0015 (reviewed; dispositions there). This document is the **normative** text; where they differ, this document wins and the ADR is corrected.
**Base:** [B1-CORE](B1-CORE.md). Every B1 rule holds unless a section below replaces it, and section numbers like "B1 §6.5" refer to that document. A program that is valid B1 and uses none of the new keywords (§2.1) has the same outcome under B3. Some programs that B1 *rejects* are rejected for a different reason, or accepted, under B3; §11 lists the conformance cases this changes.

Owner questions in ADR-0015 are open. This spec implements the **proposed** answers, and the owner may amend them:
- `<<` traps on lost bits.
- Slices are second-class.
- The error-handling form is `else e { }`.
- Bitwise operators work on unsigned types only.
- The only loop is a bounded `for`.

## §1 Source text

Unchanged from B1 §1.

## §2 Tokens

- §2.1 **Keywords.** B1's keywords, plus `u8 u16 u32 u64 error fail try in len for as`. The reserved words become: `while loop break continue struct enum match type effects unsafe module use pub const static extern` (16 words; `for` and `as` are now used). B1 §3.7 (P003 for reserved words) is unchanged.
- §2.2 **Integer literals.** These forms exist:
  - Decimal: as in B1 §2.5.
  - Hexadecimal: `0x` followed by one or more of `0-9 a-f A-F`. Only a lowercase `x` introduces hex. Leading zeros after `0x` are allowed (`0x00FF`). `0x` not followed by a hex digit is **L004**. As in B1, a literal ends at the first character that cannot continue it, so `0xFFg` is `0xFF` followed by the identifier `g`, and `0X1F` is `0` followed by the identifier `X1F`.
  - The lexer does not check ranges (§4.4 does).
- §2.3 **Punctuators.** B1's, plus `[ ] . & | ^ ~` (one character) and `.. << >>` (two characters). Two-character punctuators are matched before one-character ones (B1 §2.6), so `&&` is one token, `a<<b` lexes `a << b`, and `1..2` lexes `1 .. 2`.

## §3 Grammar

Replaces B1 §3's grammar. Notation is B1's.

```
program      = { item } EOF ;
item         = function | error_decl ;
error_decl   = "error" IDENT "{" variant { "," variant } "}" ;
variant      = IDENT "=" INT ;
function     = "fn" IDENT "(" [ param { "," param } ] ")" "->" scalar [ "!" IDENT ] block ;
param        = IDENT ":" ( scalar | IDENT | "[" "]" [ "mut" ] scalar ) ;
scalar       = "i64" | "u8" | "u16" | "u32" | "u64" | "bool" ;
let_type     = scalar | IDENT | "[" INT "]" scalar ;
block        = "{" { statement } "}" ;
statement    = let_stmt | assign_stmt | if_stmt | for_stmt | return_stmt | fail_stmt
             | call_stmt | block ;
let_stmt     = "let" [ "mut" ] IDENT [ ":" let_type ] "=" expr
               ( ";" | "else" IDENT block ) ;
assign_stmt  = IDENT [ "[" expr "]" ] "=" expr ";" ;
if_stmt      = "if" expr block [ "else" ( if_stmt | block ) ] ;
for_stmt     = "for" IDENT "in" expr ".." expr block ;
return_stmt  = "return" expr ";" ;
fail_stmt    = "fail" expr ";" ;
call_stmt    = [ "try" ] call ";" ;
expr         = or_expr ;
or_expr      = and_expr { "||" and_expr } ;
and_expr     = cmp_expr { "&&" cmp_expr } ;
cmp_expr     = bor_expr [ cmp_op bor_expr ] ;
bor_expr     = bxor_expr { "|" bxor_expr } ;
bxor_expr    = band_expr { "^" band_expr } ;
band_expr    = shift_expr { "&" shift_expr } ;
shift_expr   = add_expr { ( "<<" | ">>" ) add_expr } ;
add_expr     = mul_expr { ( "+" | "-" ) mul_expr } ;
mul_expr     = cast_expr { ( "*" | "/" | "%" ) cast_expr } ;
cast_expr    = unary { "as" scalar } ;
unary        = ( "-" | "!" | "~" ) unary | postfix ;
postfix      = primary { "[" index "]" } ;
index        = ".." | expr [ ".." expr ] ;
primary      = INT | "true" | "false" | IDENT | IDENT "." IDENT | call | "try" call
             | "len" "(" expr ")" | array_lit | "(" expr ")" ;
array_lit    = "[" expr ( ";" INT | { "," expr } ) "]" ;
call         = IDENT "(" [ arg { "," arg } ] ")" ;
arg          = [ "mut" ] expr ;
```

- §3.1 Precedence and associativity follow from the grammar. Loosest to tightest:

  | Operators | Associativity |
  |---|---|
  | `\|\|` | left |
  | `&&` | left |
  | comparisons | non-associative (B1 §3.2, P002) |
  | `\|` | left |
  | `^` | left |
  | `&` | left |
  | `<< >>` | left |
  | `+ -` | left |
  | `* / %` | left |
  | `as` | left |
  | unary `- ! ~` | prefix |
  | postfix `[ ]` | — |

  So `x & 1 == 0` is `(x & 1) == 0`, `-x as u8` is `(-x) as u8`, and `x as u16 as u8` is `(x as u16) as u8`.
- §3.2 **`let … else`.** The `else IDENT block` form is the only `let` without a final `;`. Its initialiser must be **a call and nothing else**: not `try` a call, not a parenthesised call, and not a call inside a larger expression. Anything else before `else` is **P001**.
- §3.3 A postfix `[ index ]` with `..` is a *slice expression*; without `..` it is an *index expression*. `a[..]` is the whole range. One-sided forms (`a[1..]`, `a[..2]`) are **P001**.
- §3.3a The source of an index or slice expression, and the operand of `len`, must be written as a **bare name**. `(a)[0]`, `len((a))` and `f()[0]` parse, but are **T003** (§4.3).
- §3.4 `mut` in an `arg` must be followed by a slice expression (`mut a[..]`, `mut a[1..3]`); anything else, including a parenthesised slice, is **P001**. Whether the slice's source is a bare name is the static rule of §3.3a (**T003**), so `mut (a)[..]` is T003. (Clarified after Codex SPEC-QUESTIONS Q2: the earlier wording contradicted §3.3a.) Slice expressions are *parsed* anywhere a postfix may appear, but §5.3 restricts where they are *allowed*.
- §3.5 `array_lit`: `[v; N]` repeats; `[a, b, …]` lists. `N` is an `INT` token (decimal or hex). A trailing comma is **P001** (B1 §3.6), as it also is in error declarations.
- §3.6 `try` applies to a call only: `try (f(x))` and `try x` are **P001**.
- §3.7 **Nesting limits** (B1 §3.8) extend as follows:
  - Each `for` body and each `let … else` block is one block level deeper than the statement containing it.
  - Expression depth: `E(a[i]) = 1 + max(E(a), E(i))`; `E(a[lo..hi]) = 1 + max(E(a), E(lo), E(hi))`, with `E(a[..]) = 1 + E(a)`; `E(e as T) = E(~e) = 1 + E(e)`; `E(try c) = 1 + E(c)`; `E(len(e)) = 1 + E(e)`; `E(E.NAME) = 1`; `E([v; N]) = 1 + E(v)`; `E([a1, …, an]) = 1 + max(E(ai))`. The `mut` prefix of an argument adds nothing.
  - An array **list** literal `[a, b, …]` has at most 65 536 elements (§4.5); beyond that is **P004**. A repeat literal `[v; N]` with N > 65 536 is the static error **T018** (§4.5), not P004 (clarified after Codex Q1).

## §4 Types

- §4.1 **Types.**
  - Scalars: `i64` (B1), `u8`, `u16`, `u32`, `u64` (unsigned, ranges 0 … 2ⁿ−1), and `bool`.
  - Error types: one per `error` declaration.
  - Arrays: `[N]T`, with T a scalar.
  - Slices: `[]T` and `[]mut T`, with T a scalar.

  "Integer type" means `i64` or an unsigned type.
- §4.2 **Where each type may appear.**

  | | `let` annotation / local | parameter | return | array element | argument value |
  |---|---|---|---|---|---|
  | scalar | yes | yes | yes | yes | yes |
  | error type | yes | yes | no | no | yes |
  | array | yes (local only) | no | no | no | no (pass a slice) |
  | slice | no | yes | no | no | only as a slice expression |

  The grammar enforces most of this. A violation the grammar does not catch is **T003**: for example an array passed as an argument, an array returned, an array assigned as a whole, or arrays compared.
- §4.3 **Operator typing.** No implicit conversions anywhere.

  | Operator | Operands | Result |
  |---|---|---|
  | `+ - * / %` | same integer type T | T |
  | unary `-` | `i64` | `i64` |
  | `& \| ^` | same unsigned type T | T |
  | unary `~` | unsigned T | T |
  | `<< >>` | left: unsigned T; right: `u32` | T |
  | `< <= > >=` | same integer type | `bool` |
  | `== !=` | same scalar type, or same error type | `bool` |
  | `&& \|\| !` | `bool` | `bool` |
  | `e as T` | e: integer type or error type; T: integer type | T |
  | `len(e)` | e: a name of array or slice type | `i64` |
  | `a[i]` | a: a name of array or slice type, element T; i: `i64` | T |

  Any other combination is **T003**: for example unary `-` on an unsigned type, `&` on `i64` or `bool`, `as bool`, a `bool` operand of `as`, `len` of a non-name, or indexing a non-name.
- §4.4 **Literal typing.** An expression is **flexible** if it is an integer literal; or `(e)`, `-e`, `~e`, or `e1 OP e2` with OP in `+ - * / % & | ^`, where every operand is flexible; or a shift `e1 << c` or `e1 >> c` whose **left** operand e1 is flexible (the count c does not matter, because it always expects `u32`). Every other expression is **rigid**: its type follows from its form, by §4.3.
  1. **Expected type.** A flexible expression in a position with an expected type T takes type T, and so do all its literals. Expected types come from:

     | Position | Expected type |
     |---|---|
     | `let` with an annotation | the annotation; for `[N]T`, each element expects T |
     | assignment `x = e` | x's type |
     | element assignment `a[i] = e` | a's element type |
     | call argument | the parameter's scalar type |
     | `return e` | the declared result type T (of `T ! E`) |
     | index `a[i]`; slice bounds `lo`, `hi`; `for` bounds | `i64` |
     | shift count, the right operand of `<<` or `>>` | `u32` |
     | the left operand of `<<` or `>>` | the shift's own expected type |

  2. **Unification.** In a binary operator other than a shift, if one operand is flexible and the other rigid, the flexible operand takes the rigid operand's type. This includes comparisons, `==` and `!=`.
  3. **Default.** A flexible expression with neither is `i64`.

  The operand of `as` has no expected type, so `300 as u8` converts an `i64` value at run time and traps. A literal is then range-checked against its final type: outside it is **T008** (replacing B1 §6.6's bound for non-`i64` types). B1 §6.6's rule for `i64`, including its treatment of unary minus, is unchanged. If T is `bool`, an error type or unknown, an integer literal is **T003**. Certain traps are still not static errors (B1 §6.9): `let x: u8 = 200 + 100;` is valid and traps `OVERFLOW`.
- §4.5 **Arrays.** `[N]T` with 0 ≤ N ≤ 65 536 (**T018** otherwise). An array is created **only** by an array literal initialising a `let` (ADR-0015 D4). Any other initialiser of array type, such as `let b = a;` where `a` is an array, is **T003**, and so is a slice-typed one. (This rule was in the ADR but missing from this text until the B3-01 differential run found it.) An array's element type comes from its annotation, or, without one, from §4.4 applied to the elements: the first rigid element's type, else `i64`. Every element must have that type (**T003**). An annotated length must equal the literal's element count, or the repeat count N (**T003**). Without an annotation, the length is that count.

## §5 Names and scopes

B1 §5 applies, with these additions.

- §5.1 **Error declarations** share the function namespace. Two items with the same name are **T002**. Variant names are unique within their declaration (**T002**). Each variant value is an integer literal from 1 to 255, and values are distinct within a declaration (**T017**). `E.NAME` with an unknown E or NAME is **T001**. An error type name used as a value, or called, is **T003**. A function name used as a type is **T001**.
- §5.2 **`for i in lo..hi { B }`**: `i` is an immutable `i64`, visible in B only. Assigning to it is **T004**. The no-shadowing rule applies to it.
- §5.3 **Slice expressions** may appear **only** as a direct argument of a call to a user function. This includes the `mut` form; the argument may not be parenthesised or part of a larger expression. Anywhere else, including `len(a[1..2])`, a `let`, a `return` or an operand, is **T011**. The source of a slice expression is a name of array or slice type (**T003** otherwise).
- §5.4 **Slice mutability.**
  - A parameter of type `[]mut T` requires a `mut` slice argument, and a parameter of type `[]T` requires a slice argument without `mut`. Either mismatch is **T003**.
  - A `mut` slice requires its source to be a `let mut` array or a `[]mut` parameter (**T004**).
  - Element assignment `a[i] = v` requires a `let mut` array or a `[]mut` parameter (**T004**).
  - A slice-typed parameter is itself never assignable as a whole (**T003**).
- §5.5 **Exclusive mutable slices.** For each call, take its slice arguments with their **roots**: the name each was sliced from. If an argument is a `mut` slice with root R, every other slice argument with root R is **T013**. The only exception is when both slices have the form `R[L1..H1]` and `R[L2..H2]`, with every bound an integer literal written directly (a bare `INT` token: `(0)` does not qualify; clarified after Codex Q4), and `H1 ≤ L2` or `H2 ≤ L1`. In that case the call is allowed, and the bounds are still checked at run time.

## §6 Static rules

B1 §6 applies, with these changes.

- §6.1 **Fallible functions.**
  - `fn f(…) -> T ! E` is fallible with error type E. E must name an error declaration (**T001**). `main` must not be fallible (**T009**).
  - `return e` requires type T (**T003**).
  - `fail e` requires a fallible enclosing function (**T015**), and e must have its error type E (**T003**).
- §6.2 **Consuming fallible calls.** A call to a fallible function may appear **only** as:
  1. the operand of `try`, in an expression or a `call_stmt`; or
  2. the whole initialiser of a `let … else`.

  Anywhere else it is **T014**: for example bare in a `call_stmt`, as an operand, as an argument, or after `return`.
  - `try c` requires c to call a fallible function (**T015**), inside a fallible function with the **same** error type (**T015**). Its type is c's result type T.
  - `let x = c else e { B }` requires c to call a fallible function (**T015**). `x` gets c's result type T, subject to the annotation (**T003**), and is visible after the statement only. `e` has c's error type and is visible in B only. Both follow the no-shadowing rule. Because their scopes never overlap, x and e may have the same spelling (`let x = f() else x { … }` is valid; clarified after Codex Q3).
- §6.3 **Termination** (replaces B1 §6.5's definition of *terminates*). A statement terminates if it is:
  - a `return` or a `fail`;
  - a block whose last statement terminates;
  - an `if` with an `else` where both branches terminate.

  A `for` never terminates by itself. A `try` never terminates. A `let … else` never terminates by itself.
  - B1's T006 and T007 rules use this definition.
  - The block of a `let … else` must terminate (**T016**). Statements after a terminating statement inside it are **T007**.
- §6.4 Conditions of `if` are `bool` (B1 §6.4, **T010**). The bounds of a `for` are `i64` (**T003**).
- §6.5 Checking order across phases is as in B1 §6.8.

## §7 Dynamic semantics

B1 §7 applies, with these changes.

- §7.1 **Outcomes.** `return v` (`main`'s `i64`) or `trap K`, where K is `OVERFLOW`, `DIV_ZERO`, `STACK_LIMIT` or **`BOUNDS`**.
- §7.2 **Evaluation order** is left to right, and the first trap wins. Precisely:
  - **Index read `a[i]`:** evaluate i, then check `0 ≤ i < len(a)` (`BOUNDS`).
  - **Element assignment `a[i] = v`:** evaluate i, then v, then check bounds, then store.
  - **Slice `a[lo..hi]`:** evaluate lo, then hi, then check `0 ≤ lo ≤ hi ≤ len(a)` (`BOUNDS`). `a[..]` never traps.
  - **Call arguments,** slice arguments included, are evaluated in order before the call.
  - **Array literal `[a1, …, an]`:** elements left to right. `[v; N]` evaluates v exactly once, even when N = 0.
  - **`x << c` and `x >> c`:** evaluate x, then c, then check.
  - **`for i in lo..hi`:** evaluate lo, then hi, once. Then run the body for i = lo, lo+1, …, hi−1, or not at all if lo ≥ hi.
- §7.3 **Arithmetic** on every integer type T computes the exact result and traps `OVERFLOW` if it lies outside T. `/` and `%` follow B1 §7.5–§7.6 (truncation; `DIV_ZERO`). For unsigned T, `/` and `%` cannot overflow, and `a - b` with `b > a` traps `OVERFLOW`.
- §7.4 **Bitwise.**
  - `& | ^` operate bit by bit.
  - `~x` is `(2ⁿ − 1) − x` for an n-bit type.
  - **`x << c`:** if c ≥ n, it traps `OVERFLOW`. Otherwise, if `x · 2^c > 2ⁿ − 1` (a 1 bit would be shifted out), it traps `OVERFLOW`. Otherwise the result is `x · 2^c`.
  - **`x >> c`:** if c ≥ n, it traps `OVERFLOW`. Otherwise the result is `⌊x / 2^c⌋`.
- §7.5 **Conversion `e as T`:** if e's value (for an error value, its declared number) is representable in T, the result has that value; otherwise it traps `OVERFLOW`.
- §7.6 **Arrays and slices.**
  - An array is a local value with a fixed length. A slice is a **view** `(root, lo, hi)`, with length `hi − lo`; element k of the slice is element `lo + k` of the root.
  - Reads and writes through a view see, and change, the root's current contents.
  - Forming a view reads no elements.
  - Element assignment through a `[]mut` parameter changes the caller's array.
  - `len` of an array is N; `len` of a slice is `hi − lo`.
- §7.7 **Errors.**
  - `fail e` ends the current function call with error value e.
  - `try c`: if c succeeds, its value; if c fails with e, the enclosing call fails with e at once.
  - `let x = c else e { B }`: if c succeeds, bind x and continue; if c fails, bind e and run B, which cannot complete normally (§6.3).
  - Writes made through slices before a failure are **not** undone.
- §7.8 **Termination.** Every B3 program terminates in principle: every loop bound is fixed on entry, and recursion is limited (B1 §7.10). This is not a time bound. Conformance cases keep loop bounds small, and runners use wall-clock timeouts.

## §8 Diagnostics

B1's codes, plus:

| Code | Meaning | § |
|---|---|---|
| L004 | (extended) `0x` with no hex digit | 2.2 |
| T008 | (extended) integer literal outside its final type | 4.4 |
| T011 | slice expression outside a direct call argument | 5.3 |
| T013 | `mut` slice argument shares its root with another slice argument | 5.5 |
| T014 | fallible call not consumed by `try` or `let … else` | 6.2 |
| T015 | `try`, `fail` or `let … else` misused (not fallible, or error types differ) | 6.1, 6.2 |
| T016 | `let … else` block can complete normally | 6.3 |
| T017 | error variant value out of 1 … 255, or duplicated | 5.1 |
| T018 | array length out of 0 … 65 536 | 4.5 |

T004 now also covers a `mut` slice of an immutable source, element assignment to an immutable array or a `[]T` parameter, and assignment to a `for` variable. T003 covers every type combination §4 rules out.

## §9 Output formats (for conformance)

The run output is as in B1 (`return V`, `trap K`, `reject CODE line:col`). Lex dumps are as in B1: the new keywords are `KW` tokens, and hex literals are `INT` tokens with their source text. The canonical parse dump extends B1's (conformance/b1/parse/README.md):

| Construct | Dump |
|---|---|
| error declaration (own line, in source order with functions) | `(error E (A 1) (B 2))`; values printed in decimal |
| fallible return type | `(u8 ! E)` in the return-type position |
| parameter types | `u8`, `E`, `(slice u8)`, `(slice-mut u8)` |
| `let` annotation types | `u8`, `E`, `(array 4 u8)` |
| index | `(index a i)` |
| slice | `(slice a lo hi)`, `(slice a _ _)` for `a[..]` |
| `mut` argument | `(mut (slice a lo hi))` |
| conversion | `(as e u8)` |
| `~` | `(bitnot e)` |
| binary bitwise | `(& a b)`, `(\| a b)`, `(^ a b)`, `(<< a b)`, `(>> a b)` |
| `try c` | `(try (call …))` |
| `len(e)` | `(len e)` |
| `E.NAME` | `(variant E NAME)` |
| `[v; N]` | `(array-rep v N)`, N as written |
| `[a, b]` | `(array a b)` |
| element assignment | `(set-index a i v)` |
| `for` | `(for i lo hi (block …))` |
| `fail e` | `(fail e)` |
| `let … else` | `(let-else x T (call …) e (block …))`, or `(let-else-mut …)`; T is `_` without an annotation |
| `try` call statement | `(do (try (call …)))` |

Integer literals, and the count N of `[v; N]`, are dumped as written (`0xFC` stays `0xFC`). An array **annotation's** length is dumped in decimal (`[0x10]u8` dumps as `(array 16 u8)`), because it is a type, not an expression.

## §10 Out of B3-01

Structs, returned or stored slices, heap allocation, `while`, `break`/`continue`, `match` and exhaustiveness, generics, error-type conversion. Native code for every construct in this spec is generated since B3-01b (ADR-0016). Before that, B3-01a gated `bagc ir`, `emit-c` and `build` with **B3XX** (exit 6); that gate is gone.

## §11 Changes to B1 conformance expectations

B3 makes `& | ^ ~ . [ ]` valid characters, and adds the two-character tokens `<< >> ..`. Four B1 cases change. Three expected **L001** and now have B3 outcomes; one expected `<` `<` and now gets a single `<<`. Each file keeps its B1 history in git and carries a note:

| Case | B1 | B3 | Why |
|---|---|---|---|
| `conformance/b1/cases/041-lex-single-ampersand.case` (`true & false`) | reject L001 | reject T003 | `&` lexes; `&` on `bool` is a type error (§4.3) |
| `conformance/b1/lex/012-err-third-ampersand` (`a &&& b`) | L001 1:5 | tokens `a`, `&&`, `&`, `b` | §2.3 longest match |
| `conformance/b1/lex/013-err-single-pipe` (`x \| y`) | L001 1:3 | tokens `x`, `\|`, `y` | §2.3 |
| `conformance/b1/lex/002-longest-match-comparisons` (ends `<<`) | `PUNCT <`, `PUNCT <` | `PUNCT <<` | §2.3 longest match (found by the harness; a scan for new single characters missed it) |

No *valid* B1 case changes outcome.
