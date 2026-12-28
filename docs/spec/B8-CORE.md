# B8-CORE: the self-hosting expressiveness substrate

**Status:** PROPOSED · **Packet:** B8-01 · **Date:** 2026-10-19
**Authority:** owner decision ADR-0020 (start B8 substrate). **Design and rationale:** ADR-0021. This document is the **normative** text; where they differ, this document wins and the ADR is corrected.
**Base:** [B3-CORE](B3-CORE.md) as amended by [B3-02-OWNERSHIP](B3-02-OWNERSHIP.md). Every rule there holds unless a section below replaces it. "B3 §5.5" refers to B3-CORE, "B3-02 §5.5" to B3-02-OWNERSHIP, "B1 §6.5" to B1-CORE.

Nothing here is accepted. Where an owner question in ADR-0021 is open, this text implements the **proposed** answer so that it can be tested.

B8-01 adds, and nothing else:

| Feature | Sections |
|---|---|
| unbounded loops: `while`, `loop`, `break`, `continue` | §3, §6.1, §6.2, §7.1 |
| structs: named product types with value semantics | §3, §4.1–§4.4, §5.1, §7.2 |
| enums: named variant sets without payloads | §3, §4.1, §4.5, §5.1 |
| `match` on enums, error types and integers | §3, §6.3, §7.3 |
| byte-string and character literals | §2.2–§2.4, §4.6, §7.4 |
| three standard-stream functions | §4.7, §7.5, §9 |

## §1 Source text

B1 §1 applies. Inside a string or character literal (§2.2, §2.3) only printable ASCII is allowed; every other byte is written with an escape.

## §2 Tokens

- §2.1 **Keywords.** B3-02's keywords, plus `while loop break continue struct enum match`. The reserved words (B1 §3.7, **P003**) become: `type effects unsafe module use pub const static extern` (9 words). The seven new keywords were reserved before, so a program that used one of them as a name was already rejected. To keep those rejections stable, **P003** still applies to these seven words in any position where the grammar accepts an `IDENT` (B1 §3.7); other keywords there stay P001. The exception is the start of a statement: there, `while`, `loop`, `break`, `continue` and `match` begin their own statements (§3), and a malformed one is **P001** (so `loop();` is now P001, §11).
- §2.2 **String literals.** `"` starts a string literal. It continues, element by element, up to the next unescaped `"`:
  - an **element** is either one printable ASCII byte (0x20–0x7E) other than `"` and `\`, or an **escape**;
  - an escape is `\n` (0x0A), `\r` (0x0D), `\t` (0x09), `\0` (0x00), `\\`, `\"`, `\'`, or `\x` followed by exactly two hexadecimal digits (`0-9 a-f A-F`), the byte with that value;
  - reaching LF, CR or the end of the file before the closing `"` is **L005**, reported at the opening `"` (this takes precedence over B1 §1.2's L002). This includes an escape cut short by them: `"\` or `"\x4` followed by LF, CR or the end of the file is L005 (clarified after review finding 5);
  - otherwise, a `\` that does not begin one of these escapes is **L006**, reported at the `\` (`"\q"`, `"\x4g"`);
  - any other byte (tab, 0x7F, a byte ≥ 0x80) is **L001**, reported at that byte.

  The literal's **value** is the sequence of bytes its elements denote. A value longer than 65 536 bytes is **L008**, reported at the opening `"`. The empty string `""` is valid.
- §2.3 **Character literals.** `'` starts a character literal: one element (as in §2.2, with `'` in place of `"`, so `"` needs no escape and `'` is written `\'`), followed by `'`.
  - `''` is **L007**.
  - If LF, CR or the end of the file comes where the element or the closing `'` should be, it is **L005**.
  - If a byte that is not L001 (by §2.2) comes where the closing `'` should be, it is **L007** (so `'ab'` and `'a\n'` are L007).
  - Both are reported at the opening `'`. Invalid escapes and bytes are L006 and L001, as in §2.2, and **L001 takes precedence**: `'a` followed by a tab is L001 at the tab (clarified after review finding 4).

  A character literal denotes an integer from 0 to 255: its byte.
- §2.4 Lexing order and greed are as in B1 §2.7: a literal is one token. Comments may contain `"` and `'` freely; a `//` inside a string literal is part of the string.
- §2.5 **Punctuators.** B3's, plus `=>` (two characters, longest match first, B1 §2.6). `a=>b` lexes `a => b`; `<=>` still lexes `<=` `>`.

## §3 Grammar

These changes apply to B3-02's grammar:

```
item         = function | error_decl | struct_decl | enum_decl ;
struct_decl  = "struct" IDENT "{" field { "," field } "}" ;
field        = IDENT ":" value_type ;
enum_decl    = "enum" IDENT "{" IDENT { "," IDENT } "}" ;
value_type   = scalar | IDENT ;                       (* IDENT: an error, enum or struct name *)
elem_type    = scalar | IDENT ;
function     = "fn" IDENT "(" [ param { "," param } ] ")" "->" ( value_type | owned ) [ "!" IDENT ] block ;
param        = IDENT ":" ( value_type | "[" "]" [ "mut" ] elem_type | owned ) ;
owned        = "own" "[" "]" elem_type ;
let_type     = value_type | "[" INT "]" elem_type | owned ;
statement    = let_stmt | assign_stmt | if_stmt | for_stmt | while_stmt | loop_stmt
             | break_stmt | continue_stmt | match_stmt | return_stmt | fail_stmt
             | call_stmt | drop_stmt | block ;
assign_stmt  = place "=" expr ";" ;
place        = IDENT [ "[" expr "]" ] { "." IDENT } ;
while_stmt   = "while" expr block ;
loop_stmt    = "loop" block ;
break_stmt   = "break" ";" ;
continue_stmt= "continue" ";" ;
match_stmt   = "match" expr "{" { arm } [ "else" "=>" block ] "}" ;
arm          = pattern { "|" pattern } "=>" block ;
pattern      = IDENT "." IDENT | INT | CHAR | "-" INT ;
postfix      = primary { "[" index "]" | "." IDENT } ;
primary      = (B3-02's alternatives) | CHAR | STRING | struct_lit ;
struct_lit   = IDENT "{" [ field_init { "," field_init } ] "}" ;
field_init   = IDENT ":" expr ;
```

- §3.1 **Declared type names.** Before parsing, an implementation collects the **type names**: every IDENT token that immediately follows a `struct`, `enum` or `error` keyword token anywhere in the token stream, plus the built-in `Alloc`. This set decides two otherwise ambiguous forms **in expressions** (it does not apply to `match` patterns, which are always variant-shaped, §3.4):
  - `IDENT "." IDENT` is the B3 variant form `E.NAME` when the first IDENT is a type name. Otherwise it is a **field access** (a `postfix` `"." IDENT` applied to the name).
  - `IDENT "{"` begins a `struct_lit` exactly when IDENT is a type name. Otherwise the IDENT is a name and the `{` belongs to whatever follows. So `if a == b { … }` is unaffected, and `while p.x < n { … }` needs no parentheses.

  A type name that is an `error` or `enum` followed by `{` is still parsed as `struct_lit`, and is rejected statically (**T003**).
- §3.2 **Places.** The assignment target is a `place`. `x = e;` and `a[i] = e;` keep B1 and B3 meaning. A place with one or more `.IDENT` assigns one field (§7.2). The index, if any, comes first: only a name can be indexed (B3 §3.3a), and fields are never arrays.
- §3.3 **Field access on any expression.** In `postfix`, `"." IDENT` may follow any primary, call, index or parenthesised expression: `f().x`, `a[i].x`, `(p).x` and `p.q.x` all parse. An index still needs a bare-name source (B3 §3.3a, **T003**), so `p.q[0]` and `f()[0]` stay T003.
- §3.4 **`match`.** The `else` arm, if present, is last and appears at most once; anything else is **P001**. Arms are not separated by commas. A pattern is a variant `E.NAME`, an integer or character literal, or `-` followed by an integer literal; any other form is **P001**. `IDENT "." IDENT` in a pattern is always a variant pattern, whether or not IDENT is a type name (§3.1 does not apply): an unknown name is then **T001**, and a struct or other non-enum, non-error name **T003**, statically (clarified after review finding 3). A `match` with no arms at all parses (it is rejected statically, §6.3).
- §3.5 A trailing comma in a struct declaration, enum declaration or struct literal is **P001**, as everywhere else (B1 §3.6). A struct needs at least one field and an enum at least one variant (**P001**).
- §3.6 **String literals** are `primary` expressions syntactically. Where they are *allowed* is the static rule of §4.6. `mut "x"` is **P001**: `mut` must be followed by a slice expression (B3 §3.4).
- §3.7 **Nesting limits** (B1 §3.8, B3 §3.7) extend:
  - The body of a `while` or `loop`, and each arm block of a `match`, is one block level deeper than the statement containing it.
  - Expression depth: `E(e.f) = 1 + E(e)`; `E(P { f1: e1, …, fn: en }) = 1 + max(E(ei))`; a string or character literal has depth 1. A `match` scrutinee is an expression like an `if` condition.
  - At most 1 023 fields per struct and 1 023 variants per enum (the C11 minimum, N1570 §5.2.4.1), and at most 65 536 patterns in one `match`. Beyond these is **P004**.

### §3.8 Canonical dump additions

| Construct | Dump |
|---|---|
| struct declaration (own line, in source order with other items) | `(struct P (x i64) (q Q))` |
| enum declaration | `(enum K A B C)` |
| named types | the name (`P`, `K`), as for error types; `(array 4 P)`, `(slice P)`, `(slice-mut P)`, `(own P)` |
| `while` | `(while COND BLOCK)` |
| `loop` | `(loop BLOCK)` |
| `break;`, `continue;` | `(break)`, `(continue)` |
| `match` | `(match E ARM …)`; an arm is `(arm (P1 P2 …) BLOCK)`, the else arm `(arm else BLOCK)` |
| patterns | `(variant K A)`; literals as written; `-5` as `(neg 5)` |
| field access | `(field E f)` |
| struct literal | `(struct-lit P (x E1) (y E2))`, fields in written order |
| string, character literal | as written, with quotes and escapes (`"a\n"`, `'\x41'`) |
| field assignment | `(set-field PLACE V)`, where PLACE is the place's dump as an expression, e.g. `(field (index a i) x)`; `x = v` and `a[i] = v` keep `(set x v)` and `(set-index a i v)` |

Lex dumps: a string literal is `STR` followed by its source text, a character literal `CHAR` followed by its source text.

## §4 Types

- §4.1 **New types.**
  - **Struct types**, one per `struct` declaration. A struct value has one value for each field.
  - **Enum types**, one per `enum` declaration. An enum value is one of its variants. Variant k (counting from 0 in declaration order) has **ordinal** k.

  **Value types** are scalars, error types, enum types and struct types. **Element types** (of arrays, slices and owned buffers) are scalars, enum types and struct types; an error type is still not an element type (B3 §4.1).
- §4.2 **Where each type may appear** (extends B3 §4.2 and B3-02 §4.2):

  | | `let` / local | parameter | return | element | field | argument |
  |---|---|---|---|---|---|---|
  | struct | yes | yes | yes | yes | yes | yes (a copy) |
  | enum | yes | yes | yes | yes | yes | yes |
  | error type | yes | yes | no | no | **yes** | yes |
  | `[]T`, `[N]T`, `own []T` | as B3 / B3-02, with T any element type | | | | **no** | |

  An array, slice or owned buffer is never a struct field: a field type is a `value_type` (§3), so `struct P { a: [4]u8 }` is **P001**. A function return type is likewise a `value_type` or `owned` (clarified after luna2 NOTES).
- §4.3 **Struct declarations.**
  - Field names are unique within one struct (**T002**). A field name may equal any other name; fields have their own namespace per struct.
  - A struct must not contain itself, directly or through other struct fields (**T025**).
  - The **size** of a type, used for heap accounting (B3-02 §6.1) and the limits below, is: scalars as in B3-02 §6.1; an error type 1; an enum 2; a struct the sum of its fields' sizes. Size is an abstract measure, not a layout promise (§10).
  - A struct whose size exceeds 65 536 bytes is **T025**.
- §4.4 **Struct operations.**
  - `P { f1: e1, …, fn: en }` builds a value of struct P. Each field of P appears exactly once (**T024** if one is missing or repeated), in any order. A name that is not a field of P is **T001**. The initialisers are checked in written order: an unknown name (T001) or a repeat (T024) is reported where it is written, and a missing field (T024) only after all of them (clarified after luna2 NOTES). Each ei expects the field's type (B3 §4.4) and must have it (**T003**).
  - `e.f`, with e of struct type, has the type of field f. If e's struct has no field f, it is **T001**. If e is not of struct type, it is **T003**.
  - Struct values are copied by `let`, assignment, argument passing, `return`, element reads and field reads. There is no aliasing between two struct variables.
  - Assignment of a whole struct, `p = q;`, requires the same struct type (**T003**) and `let mut p` (**T004**).
  - **Field assignment** `place = e;` with fields requires the place's root to be assignable as B3 §5.4 and B3-02 §4.6 already require for element assignment: a `let mut` local (struct, array or owner) or, for an indexed place, a `[]mut` parameter. Otherwise **T004**. A struct parameter is not assignable, field by field or whole (**T004**).
  - No operator applies to a struct: `==`, `!=`, arithmetic and `as` are **T003**.
  - Array, slice and owned-buffer rules (B3, B3-02) apply unchanged to struct and enum elements. `[v; N]` copies v N times. This **replaces** B3-02 §4.5's "v must be a scalar" and "an `alloc` whose element type is not a scalar is T003": `alloc [v; n]` accepts any element type, and charges `n × size(T)` (§4.3). An error-typed v is still T003 (clarified after independent authors' questions, Gemini Q1 and luna2 NOTES). A local array additionally needs N × size(T) ≤ 524 288 bytes (**T018**), which for scalar elements is already implied by N ≤ 65 536.
- §4.5 **Enum operations.**
  - Variant names are unique within one enum (**T002**). `K.NAME` with an unknown NAME is **T001**.
  - `==` and `!=` compare two values of the same enum type. `<`, arithmetic and bitwise operators are **T003**.
  - `e as T`, with e of enum type and T an integer type, gives e's ordinal, trapping `OVERFLOW` if T cannot represent it (B3 §7.5). No conversion goes from an integer to an enum (**T003**).
  - An enum or struct name used as a value, or called, is **T003**; as for error names (B3 §5.1).
- §4.6 **String literals.** A string literal is a `[]u8` view of an immutable static array holding its value.
  - It is allowed **only** as a direct argument of a call (user function or §4.7 function) whose parameter has type `[]u8`. Anywhere else, including `len("ab")`, a `let`, a `return`, an operand or a `[]mut u8` parameter, it is **T011**, as for slice expressions (B3 §5.3). A `[]u16` parameter is **T003**.
  - A string literal has no root, so B3 §5.5 (T013) and B3-02 §5.6 (T022) never apply to it.
- §4.7 **Standard-stream functions.** Every program implicitly contains three functions, called like user functions:

  ```
  fn read_stdin(buf: []mut u8) -> i64
  fn write_stdout(bytes: []u8) -> i64
  fn write_stderr(bytes: []u8) -> i64
  ```

  They are not fallible. B3 §5.3 ("a direct argument of a call to a user function") includes them, so slice expressions (`mut buf[..]`, `buf[0..n]`) and string literals are their arguments (clarified after Gemini Q2). Their names are item names: declaring an item with one of them is **T002**, and so is a local or parameter with one of them (B1 §5.3). A program that calls any of them, anywhere in its text, is an **I/O program** (§9).
- §4.8 **Literal typing** (B3 §4.4) extends: a character literal is **flexible**, exactly like an integer literal, so `let c: u8 = 'a';` and `if b == 'x'` work, and `'a' as u8` is an `i64` converted at run time. In a struct literal, each field initialiser expects the field's type. Each `match` pattern literal expects the scrutinee's type (§6.3).

- §4.9 **Host services** (added by B-03, ADR-0028, PROPOSED; owner decisions D1–D5, D7 recorded there).
  - A build may **allow** host services: any of `files`, `clock`, `console`, `window` (`bagc … --allow S`, `tools/b9/bagc_native.py build … --allow S`, `bageval --allow S`; recorded in the build manifest). The allowed set is not part of the source text. With nothing allowed, §4.9 adds nothing to the language.
  - Each service has **primitives**, built-in functions that exist only when the service is allowed. All return `i64`: a value ≥ 0, or −k for Sys category k. They take only `[]u8`, `[]mut u8`, `[]u32` and `i64` arguments and are not fallible.

    | Service | Primitive |
    |---|---|
    | files | `sys_file_size(path: []u8)`, `sys_file_read(path: []u8, offset: i64, buf: []mut u8)`, `sys_file_write(path: []u8, bytes: []u8, mode: i64)` |
    | clock | `sys_clock_ns()`, `sys_sleep_until_ns(t: i64)` |
    | console | `sys_console_raw(on: i64)`, `sys_console_poll(buf: []mut u8)` |
    | window | `sys_window_open(width: i64, height: i64, title: []u8)`, `sys_window_present(pixels: []u32)`, `sys_window_poll(buf: []mut u8)`, `sys_window_close()` |

  - The **surface** of a service is the Bag-Lang source `lib/sys/00-sys.bag` (the error type `Sys { NOT_FOUND = 1, DENIED = 2, EXISTS = 3, INVALID = 4, LIMIT = 5, NO_SPACE = 6, BROKEN = 7, UNSUPPORTED = 8, IO = 9 }` and `sys_result`) and `lib/sys/<service>.bag` (`file_size`, `file_read`, `file_write` with `enum WriteMode { CREATE_NEW, REPLACE, APPEND }`; `clock_ns`, `sleep_until_ns`; `console_raw`, `console_poll`; `window_open`, `window_present`, `window_poll`, `window_close` with `struct Event { kind: EventKind, key: Key }` and the enums `EventKind`, `Key`). The build appends these files **after** the program, so the program's diagnostic positions are unchanged. They are checked by the ordinary rules; their names are item names (§5.1), so a program that also declares one is T002, reported at the later declaration, the library's.
  - **T028**: a call to a primitive or surface name of a service the build does not allow (when the program does not itself declare that name). A primitive's name is an ordinary name when its service is not allowed.
  - A program that calls a primitive is an **I/O program** (§9.2). Since the surface calls the primitives, so is every program that allows a service.
  - §4.9.1 **files** (variant H0: no file is open between two calls). A path is 1 to 4 096 bytes without byte 0, and on Windows valid UTF-8; anything else is INVALID. A path that names a directory where a file is needed is INVALID on every host (whatever the host reports). A path ending in a separator (`/`, and on Windows also `\`) names a directory, so it is INVALID for every file operation, whether or not anything exists there (clarified by W5, D-41, for host parity: before, `file_size("f/")` of a regular file `f` was NOT_FOUND on Linux and IO on Windows). `file_size` is the size in bytes of a regular file. `file_read(p, o, b)` copies min(len(b), size − o) bytes from offset o (0 if o ≥ size) into b[0 .. k) and returns k; o < 0 is INVALID. `file_write(p, b, m)` writes all of b: CREATE_NEW fails with EXISTS if the file exists, REPLACE creates or truncates, APPEND creates or appends; it returns len(b). After a failed `file_write` the file's content is unspecified (a prefix of b may have been written). A failed `file_size` or `file_read` changes nothing the program can observe.
  - §4.9.2 **clock**. `clock_ns()` is a count of nanoseconds from an arbitrary origin that never decreases during a run. `sleep_until_ns(t)` returns once `clock_ns()` ≥ t (at once if t has passed) and returns `clock_ns()`. Precision is the host's.
  - §4.9.3 **console**. `console_raw(true)` puts the terminal (Linux) or console (Windows) on standard input into raw input: no line editing, no echo, no signal keys; UNSUPPORTED if standard input is not one. `console_raw(false)` restores the mode from before the first `console_raw(true)`. The implementation restores it at **every** end of the run (return, trap, resource failure) before the process exits; an external kill cannot be cleaned up. `console_poll(b)` first delivers out (§7.6, as a non-empty read), then copies into b the input bytes available now without waiting (0 if none, or at the end of the input) and returns their count; on a Windows console, one byte per key press with an ASCII character.
  - §4.9.4 **window** (added by B-04, Linux by B-05; variant H0: the runtime holds the one window). `window_open(w, h, title)`: INVALID for w ≤ 0 or h ≤ 0, or a title over 4 096 bytes, with byte 0 or not valid UTF-8; LIMIT for a size over 4 096 or a window already open. These are checked first on every host; then, on Linux, the display: UNSUPPORTED with no display (`DISPLAY` unset, not `:N` or `:N.S`, no server there) or a server the implementation cannot draw on, DENIED if the server refuses the connection, LIMIT if one row does not fit in a request. Only local displays and screen 0 are used; the runtime reads `DISPLAY`, `XAUTHORITY` and `HOME` itself, and the program still has no access to the environment. `window_present(p)` shows p, `len(p)` = w × h pixels `0x00RRGGBB`, rows top-down; INVALID otherwise or with no window open. How the host scales the frame is not semantics. `window_poll(ev)` first delivers out (§7.6), then copies the oldest events waiting into ev without blocking and returns their count; INVALID with no window open, BROKEN if the display connection is lost (as `window_present`). The implementation queues at most 256 events and drops later ones until the program polls; a `window_poll` returns at most 256. A held key's auto-repeat is not an event. A key outside the `Key` set is `Key.NONE`. `CLOSE_REQUESTED` is only an event: the window stays until the program calls `window_close()`. `window_close()`: INVALID with no window open; afterwards `window_open` may be called again, and events not yet polled are gone. The implementation closes a window still open at **every** end of the run, after the console restore; an external kill is the host's to clean up. Events are delivered only while the program polls (on Windows the program's thread runs the message loop inside `window_poll`), so a program that does not poll is unresponsive. While the user moves or sizes the window, or a window menu is open, `window_poll` still returns and events are still delivered; on Windows one poll may then wait for about one system timer tick, plus once about 500 ms when the title bar is pressed and held still, and the program waits for as long as a caption button (minimize, maximize, close) is held down. A presented frame stays on the window; on Linux the server repaints it unaided, and the client area is the frame's own size.

    On Linux, if the pathname socket is unavailable and the runtime connects to the abstract X11 socket, it must read `SO_PEERCRED` before reading the authority file or sending X11 setup bytes. The peer's effective UID must equal the runtime's effective UID; missing, malformed, or mismatched credentials close the connection and return DENIED. The pathname-socket path retains its existing trust assumptions. The policy trusts same-UID peers and cannot protect against root; it does not authenticate a particular X server executable.
  - Category per host condition (informative; ADR-0028 §4.7): NOT_FOUND missing file or directory; DENIED permissions; EXISTS; INVALID (above); LIMIT too many open files, file-size limit; NO_SPACE disk full; BROKEN closed pipe; UNSUPPORTED not a terminal; IO anything else.

## §5 Names and scopes

- §5.1 **Item names.** Functions, error types, struct types, enum types, the built-in `Alloc` and the §4.7 functions share one namespace (**T002** on a repeat). B1 §5.3 extends: a local or parameter named like **any** item is **T002**. A struct or enum name used where a function is called, or a function name used as a type, is **T003** or **T001** as in B3 §5.1.
- §5.2 Field names and variant names do not conflict with anything outside their declaration.

## §6 Static rules

- §6.1 **Loops and jumps.**
  - `while c { B }`: c must be `bool` (**T010**).
  - `break;` and `continue;` belong to the innermost enclosing `for`, `while` or `loop` of the same function. Outside any loop they are **T023**. A `let … else` block inside a loop may end with `break;` or `continue;`.
- §6.2 **Normal completion** (replaces B3 §6.3). A statement **cannot complete normally** if it is:
  - a `return`, `fail`, `break` or `continue`;
  - a block whose last statement cannot complete normally;
  - an `if` with an `else` where neither branch can complete normally;
  - a `match` none of whose arm blocks can complete normally;
  - a `loop` with no `break` that belongs to it.

  A `for` or `while` can always complete normally. A `try` and a `let … else` can complete normally.
  - **T006**: a function body must not be able to complete normally. **T007**: a statement after one that cannot complete normally, in the same block. **T016**: a `let … else` block must not be able to complete normally. These are B1's and B3's rules with the new definition. So `fn f() -> i64 { loop { } }` is valid, and `fn f() -> i64 { while true { } }` is T006.
- §6.3 **`match e { … }`.**
  - e must have an enum type, an error type or an integer type (**T003** otherwise, including `bool`).
  - Each pattern must denote a value of e's type: `E.NAME` of e's own enum or error type; an integer or character literal for an integer type, range-checked against it (**T008**); `-INT` only for `i64` (**T003** otherwise, as unary `-`, B3 §4.3). Any other pattern is **T003**.
  - Two patterns in one `match` that denote the same value are **T027**.
  - A `match` is **exhaustive** if it has an `else` arm, or its patterns denote every value of e's type: every variant of an enum or error type, or all 2ⁿ values of an n-bit unsigned type. Because of the 65 536-pattern limit (§3.7), a `match` on `i64`, `u32` or `u64` is exhaustive only with an `else` arm (clarified after review finding 7). A `match` that is not exhaustive is **T026**. An `else` arm is allowed even when the patterns are already exhaustive.
- §6.4 **Ownership with loops** (extends B3-02 §5.4–§5.5). For a loop L, an **outer owner** is an owner declared outside L's body. Its **loop-entry state** is its state just before L's body first runs (for `for`, after both bounds; for `while`, before the condition is first evaluated).
  - At the end of L's body, if it can complete normally, and at every `continue` belonging to L, each outer owner must be in its loop-entry state (**T021**).
  - For `while`, each outer owner must be in its loop-entry state after the condition is evaluated (**T021**): a condition may borrow, but not move or drop.
  - At every `break` belonging to L, the owners' states are recorded. After L, each owner's state is the join (B3-02 §5.4) of the states recorded at its `break`s and, for `for` and `while`, its loop-entry state. A `loop` without a `break` cannot complete normally, so no state follows it.
  - Owners declared inside the body are dropped when a `break` or `continue` leaves their block (§7.1).
- §6.4a **Ownership with `match`** (added after review finding 1). The scrutinee is evaluated first. Each arm block starts in the state after the scrutinee. After the `match`, each owner's state is the join (B3-02 §5.4) of its states at the ends of the arm blocks that can complete normally. Arms that leave by `return` or `fail` contribute nothing; arms that leave by `break` or `continue` contribute to their loop as in §6.4. If no arm can complete normally, nothing follows the `match` (T007). For example, `match k { K.A => { drop x; } K.B => { } }` leaves x `maybe`, so a later `drop x;` is T020.
- §6.5 Checking order (B1 §6.8, B3-02 §5.8) is unchanged: T020–T022 are reported only for programs that pass every other static rule; T021's extension here is one of those state rules.

## §7 Dynamic semantics

- §7.1 **Loops.**
  - `while c { B }`: evaluate c; if `false`, the statement completes; otherwise run B and repeat.
  - `loop { B }`: run B, repeatedly.
  - `break;` ends the loop it belongs to; execution continues after that loop statement. `continue;` ends the current run of the body: a `while` re-evaluates its condition, a `loop` runs its body again, a `for` moves on to the next value of its variable (B3 §7.2).
  - Leaving blocks by `break` or `continue` drops owners declared in those blocks exactly as the normal end of the blocks would (B3-02 §6.3).
  - **No termination guarantee** (replaces B3 §7.8). A program with a `while` or `loop` may run forever. The language imposes no limit on the number of loop iterations. Runners use wall-clock timeouts; a timeout is **no outcome**, never a pass or a trap.
- §7.2 **Structs.**
  - `P { f1: e1, … }` evaluates its initialisers left to right **in written order**, then builds the value.
  - **Field read** `e.f` evaluates e, then selects f. For a read of `a[i].f` the index is evaluated and bounds-checked (`BOUNDS`) before the field is selected. This rule is for reads only; an assignment target follows the next rule (clarified after review finding 6).
  - Field assignment `x.f1.….fk = v;` evaluates v and then stores it into that field of x. `a[i].f1.….fk = v;` evaluates i, then v, then checks bounds (`BOUNDS`), then stores, as B3 §7.2 does for element assignment. No other field changes.
- §7.3 **`match e { … }`** evaluates e once, then runs the block of the arm with a pattern equal to e's value, or else the `else` arm's block. Exactly one block runs. There is no fall-through.
- §7.4 **String literals.** Each evaluation of a string-literal argument produces a view of length equal to the value's length (§2.2), whose elements are the value's bytes. The program can never write through it (§4.6).
- §7.5 **Standard streams.** The abstract machine has an **input** byte sequence, fixed before the run, with a read position starting at 0, and two output byte sequences, **out** and **err**, initially empty.
  - `read_stdin(buf)` copies the next k = min(len(buf), remaining input) bytes into buf[0 .. k), advances the read position by k and returns k. It returns 0 exactly when len(buf) is 0 or the input is exhausted. Elements of buf from k on are unchanged.
  - `write_stdout(b)` appends the elements of b to **out** and returns len(b). `write_stderr(b)` does the same for **err**.
  - These calls never trap and never fail. Their argument is evaluated like any slice argument (B3 §7.2). They do not count towards the call-depth limit (B1 §7.10).
  - If the host cannot read input or write output, this is a **resource failure** outside the language (as B3-02 §6.2): the run stops with a message on the host's standard error and exit status 4. It is never a Baglang outcome.
  - A short read or write by the host is not visible: an implementation repeats host reads until k bytes have arrived or the host signals end of input, and repeats host writes until every byte is written.
  - A host write refused because the reader has gone (a closed pipe) or because a host size limit is reached is a host write failure like any other: exit status 4, never a death by a host signal (clarified by B-01, ADR-0027; before it, Linux executables were killed by `SIGPIPE`/`SIGXFSZ`).
- §7.6 **Delivery to the host** (added by B-01, ADR-0027, PROPOSED). §7.5 fixes the byte sequences; this section fixes the points by which bytes must have been **delivered**, that is, handed to the host so that another process reading the stream can receive them. It is what makes request/response (interactive) programs possible. Between these points an implementation may hold bytes back (buffer them) or deliver them earlier, in any chunks.
  - **D1, err.** Each `write_stderr(b)` delivers all of b before it returns.
  - **D2, out before input.** When `read_stdin(buf)` is called with len(buf) > 0, every byte appended to **out** before the call is delivered before the implementation asks the host for any input byte. A call with len(buf) = 0 asks the host for nothing and delivers nothing.
  - **D3, end of run.** At the end of a run (§9.2: `return` or a trap) **out** is delivered before the outcome line, as before.
  - A delivery that fails at D2 is the host write failure of §7.5 (exit status 4), reported before any input byte is requested.
  - A resource failure (exit 4) may lose bytes of **out** not yet delivered; it is not an outcome (§7.5).
  - Nothing else is promised: not the chunk sizes of host writes, not the order of bytes between **out** and **err** beyond D1–D3, not timing, and nothing about how a host (terminal, pipe, file) further buffers what it was given. A program that writes **out** without ever reading gets its bytes at the latest at D3 (or when an implementation's buffer fills).
  - §7.6 changes no byte sequence, outcome or exit status of any program (§9 is unchanged); a batch run, whose input is complete before it starts, cannot observe it.

- §7.7 **The host tape** (added by B-03, ADR-0028 §3, owner decision D2). Every value a host service returns (§4.9: file contents and sizes, error categories, clock readings, polled bytes, window events) is part of the run's input, after standard input. A run is a function of its source, its standard input and this host tape: given the same tape, every implementation produces the same outcome, out and err bytes, and categories. Conformance either prepares the host state (files) or checks properties that hold for every tape (a non-decreasing clock).

## §8 Diagnostics

B3 and B3-02 codes, plus:

| Code | Meaning | § |
|---|---|---|
| L005 | unterminated string or character literal | 2.2, 2.3 |
| L006 | invalid escape sequence | 2.2 |
| L007 | character literal not exactly one element | 2.3 |
| L008 | string literal value longer than 65 536 bytes | 2.2 |
| T023 | `break` or `continue` outside a loop | 6.1 |
| T024 | struct literal misses or repeats a field | 4.4 |
| T025 | recursive struct, or struct size over 65 536 bytes | 4.3 |
| T026 | `match` not exhaustive | 6.3 |
| T027 | two `match` patterns with the same value | 6.3 |
| T028 | a host service the build does not allow (B-03) | 4.9 |

Extended codes: T001 also covers an unknown field or variant. T002 covers duplicate fields and variants, and items or locals named like a §4.7 function. T003 covers every type combination §4 rules out. T004 covers field assignment through an immutable root. T011 covers string literals outside a `[]u8` argument. T018 covers a local array over 524 288 bytes. T021 covers the loop rules of §6.4. P004 covers the §3.7 counts.

## §9 Observable behaviour (for conformance)

- §9.1 A program that is not an I/O program (§4.7) behaves exactly as in B3-02: its run output is `return V` or `trap K` (B1 §9, ADR-0013's process contract), on standard output.
- §9.2 An **I/O program** run, by the native executable or by the reference evaluator:
  - reads its **input** (§7.5) from standard input;
  - writes **out** to standard output, byte for byte, and nothing else there;
  - writes **err** to standard error, then the outcome line `return V` or `trap K` followed by LF. If err is non-empty and does not end with LF, an LF is written before the outcome line;
  - exits with status 0 for `return 0`, 1 for `return V` with V ≠ 0, 3 for a trap and 4 for a resource failure.
- §9.3 **Conformance case headers.** Whether a program is an I/O program is decided by its source alone (§4.7), never by the case. A case for an I/O program may carry `// stdin: "…"` and `// stdout: "…"` header lines, with the escapes of §2.2; several lines of one kind are concatenated in order. For an I/O program the harness supplies the stdin bytes (empty when absent), compares standard output exactly with the stdout bytes (empty when absent), and compares the outcome line on standard error with `expect:`. Standard error before the outcome line is not compared. A case whose program is not an I/O program must not carry these headers; a harness treats such a case as malformed, not as a result (clarified after review finding 2).

## §10 Not in B8-01

- **Owned values inside structs**, owned buffers of owned values, and owners stored in arrays: ADR-0022 (OPEN).
- **Modules and multiple source files**: ADR-0023 (OPEN).
- **Files, command-line arguments, the environment and other capabilities.** Only the three ambient streams of §4.7 exist (ADR-0021 D6); B4 owns the capability model.
- Enum payloads (tagged unions), struct methods, generics, `const` items, global variables, function values, struct equality.
- A memory layout or C ABI for structs and enums. Field order, padding and representation are unspecified; B5 owns layout.
- Returned or stored slices (B3 §10 and B3-02 §10 still apply).
- A configurable heap capacity or call depth (ADR-0021 Q8).

## §11 Changes to earlier conformance expectations

Every program valid under B3-02 that uses none of `while loop break continue struct enum match read_stdin write_stdout write_stderr` as a name has the same outcome under B8-01. Changed expectations:

| Case | Before | B8-01 | Why |
|---|---|---|---|
| `conformance/b1/lex/020-err-string-quote` (`"s"`) | L001 1:1 | tokens `STR "s"` | §2.2 |
| `conformance/b1/parse/019-reserved-at-statement-start` (`loop();`) | P003 | P001 | §2.1: `loop` now begins a statement |
| any B3 case using `E.NAME` with an **undeclared** E | parse dump `(variant E NAME)`, reject T001 | parse dump `(field E NAME)`, reject T001 | §3.1; the outcome does not change |

Programs that B3-02 already rejected may be rejected with a different code. For example, a return type written as a name (`fn f() -> E`) was P001, because B3 return types were scalars only; under B8 it is T003 for an error type and T001 for an unknown name. No existing case relies on such a code (checked 2026-10-20).

The B8-01 implementation packet re-checks this table against the whole corpus and records any case it misses. Result: both implementations, run over every B1–B3-02 corpus, show exactly the changes listed above (`tools/b1/conformance.py` legacy groups; `tools/b8/emit_identity.sh`: no emitted-C change for any pre-B8 input).
