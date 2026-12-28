# Baglang B1 core — draft specification

**Status:** PROPOSED (B0-04). Not accepted, not implemented. There is no lexer, parser, checker, evaluator or compiler. Nothing here may be described as working Baglang.
**Decisions recorded in:** ADR-0005 (lexical and grammar), ADR-0006 (integers, booleans, traps, evaluation order), ADR-0007 (names, types, mutability, returns).
**Conformance seed:** [conformance/b1/](../../conformance/b1/README.md). Each case cites the section below that fixes its expected outcome.
**Context:** prepared at the owner's direction after B0-03 found no capability gap on packet v0. The owner accepted that result and authorised continuing as a language-engineering research project, without novelty or superiority claims (ADR-0010). This draft defines the smallest executable core the roadmap names for B1 (integers, booleans, locals, explicit mutation, functions, branches, return). It deliberately includes nothing that would test Baglang's differentiating ideas: no effects, capabilities, ownership, slices or allocation.

Section numbers (§) are stable identifiers for conformance cases.

## §1 Source text

- §1.1 A source file is a sequence of bytes. Outside comments, every byte must be printable ASCII (0x20–0x7E), horizontal tab (0x09) or a line terminator; any other byte is error **L001** (invalid character). Inside a comment any UTF-8 is allowed; comment bytes are not validated as UTF-8 in B1.
- §1.2 A line terminator is LF (0x0A) or CR LF (0x0D 0x0A). A CR not followed by LF, anywhere (including inside comments), is error **L002**.
- §1.3 The byte 0x00 is error **L001** everywhere, including inside comments.
- §1.4 Implementation limit: a source file larger than 1 048 576 bytes may be rejected with **L009**. Conformance cases stay below 64 KiB, apart from the §3.8 limit cases.

## §2 Tokens

- §2.1 Whitespace (space, tab, line terminators) and comments separate tokens and are otherwise ignored.
- §2.2 Comments: `//` up to, not including, the next line terminator or end of file. There are no block comments.
- §2.3 Identifiers: `[A-Za-z_][A-Za-z0-9_]*` that are not keywords. The single character `_` is reserved: error **L003**.
- §2.4 Keywords. Used in B1: `fn let mut if else return true false i64 bool`. Reserved for later stages (18 words), and rejected as identifiers with **P003**: `while loop for break continue struct enum match type effects unsafe module use pub as const static extern`.
- §2.5 Integer literals: `0`, or a non-zero digit followed by digits (`[1-9][0-9]*`). A leading zero followed by more digits (`007`) is error **L004**. There are no signs, suffixes, separators, or hexadecimal, octal or binary forms in B1. The literal's *value* is range-checked by §6.6, not by the lexer.
- §2.6 Punctuators, longest match first: `-> == != <= >= && || ( ) { } , ; : = + - * / % < > !`. Any other printable character outside a comment (for example `@`, `&` alone, `|` alone, `$`, `"`) is error **L001**.
- §2.7 Tokenisation is greedy and context-free: `a--b` is `a - - b`, and `a=-1` is `a = - 1`.
- §2.8 **Error position.** A lexical error is reported at the first offending byte: the byte itself for L001, the CR for L002, the `_` for L003, and the first digit of the literal for L004. The position is `line:column`, both counted from 1. Columns count **bytes**, so a tab or each byte of a UTF-8 sequence counts 1. Only LF starts a new line, so a CR LF pair ends one line. Lexing stops at the first error. (Lexical positions are fixed so token-stream fixtures can compare them. Positions for parse and static errors stay unspecified in B1, per §8.)

## §3 Grammar

EBNF with `{ x }` meaning zero or more and `[ x ]` meaning optional. Terminals are quoted. A sequence of tokens that matches no production is error **P001** (unexpected token), unless a more specific code below applies.

```
program      = { function } EOF ;
function     = "fn" IDENT "(" [ param { "," param } ] ")" "->" type block ;
param        = IDENT ":" type ;
type         = "i64" | "bool" ;
block        = "{" { statement } "}" ;
statement    = let_stmt | assign_stmt | if_stmt | return_stmt | call_stmt | block ;
let_stmt     = "let" [ "mut" ] IDENT [ ":" type ] "=" expr ";" ;
assign_stmt  = IDENT "=" expr ";" ;
if_stmt      = "if" expr block [ "else" ( if_stmt | block ) ] ;
return_stmt  = "return" expr ";" ;
call_stmt    = call ";" ;
expr         = or_expr ;
or_expr      = and_expr { "||" and_expr } ;
and_expr     = cmp_expr { "&&" cmp_expr } ;
cmp_expr     = add_expr [ cmp_op add_expr ] ;
cmp_op       = "==" | "!=" | "<" | "<=" | ">" | ">=" ;
add_expr     = mul_expr { ( "+" | "-" ) mul_expr } ;
mul_expr     = unary { ( "*" | "/" | "%" ) unary } ;
unary        = ( "-" | "!" ) unary | primary ;
primary      = INT | "true" | "false" | IDENT | call | "(" expr ")" ;
call         = IDENT "(" [ expr { "," expr } ] ")" ;
```

- §3.1 Precedence, lowest to highest: `||`, `&&`, comparisons, `+ -`, `* / %`, unary `- !`. Binary operators are left-associative, except comparisons.
- §3.2 Comparisons are **non-associative**: `a < b < c` and `a == b == c` are error **P002**. Parentheses make the intent explicit: `(a < b) == c`.
- §3.3 Assignment is a statement, not an expression. `x = y = 1;` and `if x = 1 { }` are **P001**.
- §3.4 `if` takes no parentheses of its own and always requires a block, so there is no dangling `else`. `else if` chains are written `else if cond { … }`.
- §3.5 Only calls may stand alone as expression statements: `x + 1;` is **P001**.
- §3.6 Trailing commas in parameter and argument lists are **P001**.
- §3.7 A reserved keyword (§2.4) in any position where the grammar accepts an `IDENT` is **P003**. That includes expression positions, where `IDENT` is one of the alternatives (`return while;`). A B1 keyword in such a position (`let fn = 1;`) is **P001**.
- §3.8 **Nesting limits.** Programs nested deeper than these limits are rejected with **P004**. Every implementation must accept everything up to the limits and reject everything beyond them, so results agree across implementations. Rejection must never take the form of a crash.
  - **Expression depth ≤ 256.** The depth `E` of an expression is: `E(literal) = E(name) = 1`; `E((e)) = 1 + E(e)` (parentheses count); `E(-e) = E(!e) = 1 + E(e)`; `E(a OP b) = 1 + max(E(a), E(b))`; `E(f(a1, …, an)) = 1 + max(E(a1), …, E(an))`, or 1 with no arguments. So a chain `t && t && … && t` of *k* terms has depth *k*.
  - **Parameters ≤ 127** per function, and **arguments ≤ 127** per call. This is the minimum every conforming C11 compiler must accept (N1570 §5.2.4.1), so generated C stays portable.
  - **Block nesting ≤ 128.** A function body is at level 1. A nested block statement, and each block of an `if`, is one level deeper than the block containing the `if` or the nested block. The `if` of an `else if` counts as nested in the `else` branch, so each `else if` in a chain adds one level. A chain's final `else` block is the `else` block of the last `if`, at that `if`'s level plus one.
  - The parentheses of a call belong to the call (`E(f()) = 1`); only a parenthesised expression `(e)` adds a level.

## §4 Types

- §4.1 B1 has exactly two types: `i64` (64-bit two's-complement signed integer, range −2⁶³ … 2⁶³−1) and `bool` (`true`, `false`). There is no unit, void or string type, and there are no user-defined types.
- §4.2 There are no implicit conversions and no conversion operators. `i64` and `bool` never mix.
- §4.3 Operator typing:

| Operator | Operands | Result |
|---|---|---|
| `+ - * / %` (binary) | `i64`, `i64` | `i64` |
| `-` (unary) | `i64` | `i64` |
| `< <= > >=` | `i64`, `i64` | `bool` |
| `== !=` | both `i64` or both `bool` | `bool` |
| `&& \|\|` | `bool`, `bool` | `bool` |
| `!` | `bool` | `bool` |

Any other combination is error **T003** (type mismatch).

## §5 Names and scopes

- §5.1 Functions are declared at top level, in any order, and are visible in every function body; direct and mutual recursion are allowed. Two functions with the same name are error **T002**.
- §5.2 Parameters are visible throughout their function body. A `let` binding is visible from the statement *after* the `let` to the end of its enclosing block. Its initialiser cannot refer to the name being bound: `let x = x;` with no outer `x` is **T001**.
- §5.3 **No shadowing.** A parameter or `let` name equal to any visible parameter, local, or function name is error **T002**. Names in sibling blocks that are not visible to each other may repeat.
- §5.4 A use of a name that is not visible is error **T001**.
- §5.5 A function name used as a value, or a local called as a function, is error **T003**.

## §6 Static rules

- §6.1 `let` requires an initialiser; there are no uninitialised variables. With an annotation, the initialiser must have the annotated type (**T003**). Without one, the variable takes the initialiser's type (local inference only).
- §6.2 Parameters and bindings without `mut` are immutable. Assigning to them is error **T004**. Assigning to a function name is **T003**. Assignment requires the value's type to equal the variable's type (**T003**).
- §6.3 Calls must match the callee's arity (**T005**) and parameter types (**T003**). A call's value may be discarded in a `call_stmt`.
- §6.4 `if` conditions must be `bool` (**T010**).
- §6.5 Returns. A statement *terminates* if it is a `return`; or a block whose last statement terminates; or an `if` with an `else` where both branches terminate. This applies recursively: in an `else if` chain the `else` branch is itself an `if` statement, so the chain terminates only if every branch, including a final `else`, terminates. Rules:
  - every function body must terminate (**T006**);
  - any statement that follows a terminating statement in the same block is error **T007** (unreachable);
  - a `return` expression must have the function's declared return type (**T003**).
- §6.6 Integer literals must be ≤ 9 223 372 036 854 775 807 (2⁶³−1); larger values are error **T008**. This applies even under unary minus: `-9223372036854775808` is T008. The minimum value is written `-9223372036854775807 - 1`. This is a known ergonomic wart; see ADR-0006.
- §6.7 Entry point: the program must contain `fn main() -> i64` exactly, with no parameters (**T009**).
- §6.8 Checking order for diagnostics: the lexer, then the parser, then static rules. A program is rejected with the first failing phase's code. Within a phase, conformance cases contain exactly one violation, so no ordering between codes of the same phase is specified.
- §6.9 **Certain traps are not static errors.** An implementation must not reject a program because evaluation is certain to trap (for example `return 1 / 0;` or `9223372036854775807 + 1`). Constant folding or other optimisation must preserve the trap outcome of §7, and its position in evaluation order. The only value checks done statically are literal ranges (§6.6).

## §7 Dynamic semantics

- §7.1 Running a program evaluates `main()`. Its outcome is either **`return v`** (the `i64` returned by `main`) or **`trap K`**, where K is one of `OVERFLOW`, `DIV_ZERO`, `STACK_LIMIT`. There is no I/O, no global state and no other observable behaviour in B1.
- §7.2 Evaluation order is strictly left to right: binary operands left then right; call arguments in order, all before the call. `&&` and `||` short-circuit: the right operand is evaluated only if the left is `true` (for `&&`) or `false` (for `||`).
- §7.3 `+`, binary `-` and `*` compute the exact mathematical result; if it lies outside the `i64` range the program traps `OVERFLOW`.
- §7.4 Unary `-` traps `OVERFLOW` on −2⁶³.
- §7.5 `/` truncates toward zero. A divisor of 0 traps `DIV_ZERO`. −2⁶³ / −1 traps `OVERFLOW`.
- §7.6 `%` gives the remainder with the sign of the dividend, so `a == (a / b) * b + a % b` whenever `a / b` does not trap. A divisor of 0 traps `DIV_ZERO`, and −2⁶³ % −1 traps `OVERFLOW`. That is, `%` traps exactly when `/` would.
- §7.7 Comparisons and `==`/`!=` on `bool` have their usual meaning; `!` negates.
- §7.8 `let` evaluates its initialiser and then binds. Assignment evaluates the right-hand side and then updates. `if` evaluates its condition, then exactly one branch or none.
- §7.9 A trap ends the program immediately; nothing after it is evaluated. There is no recovery in B1.
- §7.10 Call depth is **exactly limited**. `main` runs at depth 1, and each call runs at one more than its caller. Calls up to depth **1 000** behave normally. A call that would run at depth 1 001 traps `STACK_LIMIT` instead of running. The trap happens after that call's arguments have been evaluated (§7.2), so an argument trap takes precedence. Every implementation must give the same outcome at every depth, and must never crash or hang from recursion. Implementations must therefore count depth themselves, not rely on host stack overflow.
- §7.11 Every B1 program terminates: there are no loops, and recursion deeper than 1 000 traps under §7.10. Run time may still be exponential (for example, naive Fibonacci); conformance cases keep it small.

## §8 Diagnostics

Conformance compares **phase and code only**, never message text. Codes:

| Code | Meaning | § |
|---|---|---|
| L001 | invalid character / byte | 1.1, 1.3, 2.6 |
| L002 | CR not followed by LF | 1.2 |
| L003 | `_` used as an identifier | 2.3 |
| L004 | integer literal with leading zero | 2.5 |
| L009 | source exceeds implementation size limit | 1.4 |
| P001 | unexpected token | 3, 3.3–3.6 |
| P002 | chained comparison | 3.2 |
| P003 | reserved word used as identifier | 2.4, 3.7 |
| P004 | nesting exceeds an implementation limit | 3.8 |
| T001 | unknown name | 5.2, 5.4 |
| T002 | duplicate or shadowing name | 5.1, 5.3 |
| T003 | type mismatch / wrong kind of name | 4.3, 5.5, 6.1–6.3, 6.5 |
| T004 | assignment to immutable | 6.2 |
| T005 | wrong number of arguments | 6.3 |
| T006 | function body does not terminate with return | 6.5 |
| T007 | unreachable statement | 6.5 |
| T008 | integer literal out of range | 6.6 |
| T009 | missing or ill-formed `main` | 6.7 |
| T010 | non-bool condition | 6.4 |

Implementations should report a source span for every diagnostic and trap. Spans are not compared by conformance in B1.

## §9 Explicitly out of B1

Loops, unsigned or other integer widths, bitwise operators and shifts, conversions, strings, I/O, structs, enums, arrays, slices, references, allocation, `Result`/`Option`, pattern matching, modules, generics, effects, capabilities, unsafe and FFI. Each needs its own ADR and conformance cases. Reserved keywords (§2.4) keep room for them without breaking B1 programs.
