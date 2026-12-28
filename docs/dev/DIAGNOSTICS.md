# Compiler diagnostics

The compiler reports the **first** error and stops: a code and a position. There are no warnings. Codes are grouped by phase: `L` lexing, `P` parsing, `T` static rules; a program failing an earlier phase never reaches a later one. Within `T`, the ownership rules T020 to T022 run last, after every other rule has passed.

`bagc` prints the file, position and meaning, and `bagc explain CODE` repeats them. Each block below is a complete program that this toolchain rejects with that code.

## Lexical errors

### L001
```bag reject=L001 at=2:15
fn main() -> i64 {
    let x = 1 @ 2;
    return x;
}
```
A byte that cannot start a token, or a non-ASCII byte outside a comment. Inside a string, also a tab or a byte above 0x7E: use an escape.

### L002
A CR not followed by LF, anywhere. Usually a file with old-style line ends or a stray byte: convert it to LF or CRLF. See `tests/reject/L002-*.bag` (a lone CR cannot be shown in this page).

### L003
```bag reject=L003 at=2:9
fn main() -> i64 {
    let _ = 1;
    return 0;
}
```
`_` alone is not a name. There is no way to discard a value by that name; a call statement already discards it.

### L004
```bag reject=L004 at=2:12
fn main() -> i64 {
    return 007;
}
```
A leading zero, or `0x` with no hex digit.

### L005
```bag reject=L005 at=2:18
fn main() -> i64 {
    write_stdout("no end);
    return 0;
}
```
A string or character literal that reaches the end of the line.

### L006
```bag reject=L006 at=2:20
fn main() -> i64 {
    write_stdout("a\qb");
    return 0;
}
```
An unknown escape. Valid: `\n \r \t \0 \\ \" \' \xHH`.

### L007
```bag reject=L007 at=2:17
fn main() -> i64 {
    let c: u8 = 'ab';
    return c as i64;
}
```
A character literal holds exactly one element.

### L008
A string literal longer than 65 536 bytes. Generated in `tests/reject/`: too long to show here.

### L009
The source, after concatenation and libraries, is over 1 048 576 bytes. Generated in `tests/reject/`.

## Parse errors

### P001
```bag reject=P001
fn main() -> i64 {
    let x = 1
    return x;
}
```
The next token cannot continue the program. The position is the token that was unexpected, which is often **after** the real mistake: here, the missing `;` is reported at `return`. Common causes: a missing `;` or `}`, a trailing comma, `a[1..]`, a `;` after a `let … else` block, a struct with an array field, a statement-level `f() else e { }`.

### P002
```bag reject=P002
fn main() -> i64 {
    if 1 < 2 < 3 { return 1; }
    return 0;
}
```
Comparisons do not chain. Write `a < b && b < c`.

### P003
```bag reject=P003
fn main() -> i64 {
    let module = 1;
    return module;
}
```
A reserved word as a name: `type effects unsafe module use pub const static extern`, or a loop or type keyword where a name is expected.

### P004
A nesting or count limit: expression depth over 256, blocks over 128, more than 127 parameters or arguments. Generated in `tests/reject/`. Break the expression up or use a helper function. A long `else if` chain counts as nesting: use `match`.

## Names and types

### T001
```bag reject=T001
fn main() -> i64 {
    return nothing;
}
```
Unknown name, field or variant. A name is visible from the statement **after** its `let`.

### T002
```bag reject=T002
fn main() -> i64 {
    let a = 1;
    let a = 2;
    return a;
}
```
Duplicate or shadowing. Locals may not reuse the name of any visible local, parameter or **any item**. With a library, a name of yours may clash with `lib/sys`, and then the position is in the library file.

### T003
```bag reject=T003
fn main() -> i64 {
    let a: u8 = 1;
    let b: u16 = 2;
    if a == b { return 1; }
    return 0;
}
```
Types differ, or a value of the wrong kind. There are no implicit conversions: use `as` between integers. Also: an array passed without `[..]`, indexing a non-name (`f()[0]`), `==` on structs, `mut` slice to a `[]T` parameter.

### T004
```bag reject=T004
fn main() -> i64 {
    let a = 1;
    a = 2;
    return a;
}
```
Assignment to something immutable. Add `mut` to the `let`. A parameter is never assignable, nor a `for` variable; copy it to a `let mut`. Also `mut x[..]` of an immutable source.

### T005
```bag reject=T005
fn f(a: i64) -> i64 {
    return a;
}

fn main() -> i64 {
    return f(1, 2);
}
```
Wrong number of arguments.

### T006
```bag reject=T006
fn f(a: i64) -> i64 {
    while a > 0 { return 1; }
}

fn main() -> i64 {
    return f(1);
}
```
The function can reach its end. Every function returns a value: add a `return`, even a `return 0;` a procedure does not use. `while` and `for` count as able to finish; `loop` without `break` does not.

### T007
```bag reject=T007
fn main() -> i64 {
    return 1;
    return 2;
}
```
A statement after one that always leaves the block.

### T008
```bag reject=T008
fn main() -> i64 {
    let a: u8 = 256;
    return a as i64;
}
```
A literal out of range for its type. The most negative `i64` is written `-9223372036854775807 - 1`.

### T009
```bag reject=T009
fn main(a: i64) -> i64 {
    return a;
}
```
`main` must be exactly `fn main() -> i64`: not fallible, not owned, no parameters. A program with no `main` at all is T009 too.

### T010
```bag reject=T010
fn main() -> i64 {
    if 1 { return 1; }
    return 0;
}
```
A condition must be `bool`. Write `x != 0`.

### T011
```bag reject=T011
fn main() -> i64 {
    let a: [2]u8 = [1, 2];
    let s = a[..];
    return 0;
}
```
A slice expression, or a string literal, anywhere but as a direct argument of a call. They cannot be stored, returned, or measured with `len("x")`.

*(Note: `T012` is unused / reserved; no compiler phase emits `T012`.)*

### T013
```bag reject=T013
fn f(a: []mut u8, b: []u8) -> i64 {
    return len(a) + len(b);
}

fn main() -> i64 {
    let mut x: [4]u8 = [0; 4];
    let k: i64 = 2;
    return f(mut x[0..k], x[k..4]);
}
```
A `mut` slice shares its array with another slice argument. Only literal, disjoint bounds are exempt: `f(mut x[0..2], x[2..4])`.

## Errors

### T014
```bag reject=T014
error E { A = 1 }

fn f() -> i64 ! E {
    fail E.A;
}

fn main() -> i64 {
    f();
    return 0;
}
```
A fallible call, or `alloc`, not handled. Use `try` or `let … else`.

### T015
```bag reject=T015
error E { A = 1 }

fn f() -> i64 ! E {
    fail E.A;
}

fn main() -> i64 {
    return try f();
}
```
`try` or `fail` in a function that is not fallible with that error type; `main` cannot be fallible, and there is no conversion between error types. Use `let … else` here and `fail` your own error.

### T016
```bag reject=T016
error E { A = 1 }

fn f() -> i64 ! E {
    fail E.A;
}

fn main() -> i64 {
    let x: i64 = f() else e { write_stderr("x"); }
    return x;
}
```
A `let … else` block must leave: `return`, `fail`, `break` or `continue`.

### T017
```bag reject=T017
error E { A = 0 }

fn main() -> i64 {
    return 0;
}
```
An error variant's value must be 1 to 255, distinct within its type.

### T018
```bag reject=T018
fn main() -> i64 {
    let a: [70000]u8 = [0; 70000];
    return a[0] as i64;
}
```
An array longer than 65 536 elements, or a local array over 524 288 bytes. Use an owned buffer.

## Ownership

### T019
```bag reject=T019
fn make() -> own []u8 {
    let b: own []u8 = alloc [0; 4] else e { return make(); }
    return b;
}

fn use_it(b: own []u8) -> i64 {
    return len(b);
}

fn main() -> i64 {
    return use_it(make());
}
```
An owned value not bound to a name first: a call or `try alloc` as an owned argument, or a call statement that would discard one. Bind it with `let`.

### T020
```bag reject=T020
fn main() -> i64 {
    let a: own []u8 = alloc [0; 4] else e { return 1; }
    let b: own []u8 = a;
    return len(a) + len(b);
}
```
Use after move or drop, double drop, or a use after a branch that moved it on only one path. Assignment to an owner needs it empty first.

### T021
```bag reject=T021
fn main() -> i64 {
    let a: own []u8 = alloc [0; 4] else e { return 1; }
    for i in 0..2 {
        drop a;
    }
    return 0;
}
```
A loop body must leave an outer owner as it found it, since the body may run any number of times. Move it in **and** assign it back within one pass, or `break` right after the move.

### T022
```bag reject=T022
fn f(a: []u8, n: i64) -> i64 {
    return len(a) + n;
}

fn take(b: own []u8) -> i64 {
    return len(b);
}

fn main() -> i64 {
    let a: own []u8 = alloc [0; 4] else e { return 1; }
    return f(a[..], take(a));
}
```
Moving or dropping a buffer while an earlier argument of the same call borrows it.

## Structs, enums and loops

### T023
```bag reject=T023
fn main() -> i64 {
    break;
    return 0;
}
```
`break` or `continue` outside a loop.

### T024
```bag reject=T024
struct P { x: i64, y: i64 }

fn main() -> i64 {
    let p: P = P { x: 1 };
    return p.x;
}
```
A struct literal missing or repeating a field.

### T025
```bag reject=T025
struct P { next: P }

fn main() -> i64 {
    return 0;
}
```
A struct containing itself, or a struct over 65 536 bytes. For linked data use indices into an array.

### T026
```bag reject=T026
enum C { R, G }

fn main() -> i64 {
    let c: C = C.R;
    match c {
        C.R => { return 1; }
    }
    return 0;
}
```
A `match` without every value and no `else`. A `match` on `i64`, `u32` or `u64` always needs an `else`.

### T027
```bag reject=T027
fn main() -> i64 {
    let c: u8 = 1;
    match c {
        1 => { return 1; }
        1 => { return 2; }
        else => { return 3; }
    }
}
```
Two patterns with the same value.

### T028
```bag reject=T028
fn main() -> i64 {
    return clock_ns();
}
```
A host-service function in a build that does not allow it. Add `--allow clock`.

## Modules

These are the diagnostics of [COMPOSITION](COMPOSITION.md). A diagnostic in another file names that file, and its own line and column.

### M001
```bag reject=M001 at=1:5
use no_such_module;

fn main() -> i64 {
    return 0;
}
```
No file for this module in the entry file's directory, `--module-path` or `lib/`. `use a::b;` looks for `a/b.bag`.

### M002
```bag reject=M002 at=2:5
use util::text;
use util::text as again;

fn main() -> i64 {
    return 0;
}
```
One module used twice in a file, or two uses with one alias. Give one of them another name with `as`.

### M003
```bag reject=M003 at=2:12
fn main() -> i64 {
    return text::parse_i64("1") else e { return 1; }
}
```
The name before `::` must be an alias this file declares. Add `use util::text;`.

### M004
```bag reject=M004 at=4:11
use util::text;

fn main() -> i64 {
    text::no_such_item(1);
    return 0;
}
```
The module has no item with this name.

### M005
```bag reject=M005 at=4:11
use util::text;

fn main() -> i64 {
    text::is_decimal('1');
    return 0;
}
```
This item is private to its module. Mark it `pub` there, if you own that module.

### M006
```bag reject=M006 at=1:5
use Upper;

fn main() -> i64 {
    return 0;
}
```
A module's name is lower case, `[a-z][a-z0-9_]*`, with no `__` or trailing `_`, and does not start with `main`. Also: no name in a module program may contain `__`.

### M007
Only the entry file may declare `main`. A module declaring it is rejected here; move `main` to the entry file and have it call the module.

### M008
A module has a `use` of itself. Delete it: a module's own items need no alias.

### M009
The current module implementation resource cap is 4 096 modules per program. This is not an abstract language limit in the general profile.

## Foreign C ABI (experimental B5)

These diagnostics guard the experimental native C interoperability surface (`extern "C"`).

### F001
```bag reject=F001 at=1:8
extern "stdcall" fn bad() -> i64 {
    return 0;
}

fn main() -> i64 {
    return 0;
}
```
Only `extern "C"` is supported as a foreign ABI string.

### F002
```bag reject=F002 at=1:35
extern "C" fn f(x: i64) -> i64 as "1bad" {
    return x;
}

fn main() -> i64 {
    return 0;
}
```
An external C symbol name of at most 512 bytes must match `[A-Za-z_][A-Za-z0-9_]*`. The compiler reserves `main`, the prefixes `__bag_`, `bag_rt_`, `bagffi_`, and `__imp_`, and (in library mode with `--lib-prefix <lib>`) the lifecycle symbols `<lib>_init`, `<lib>_shutdown`, `<lib>_abi_version`, `<lib>_debug_state`, and `<lib>_debug_inject_fault`.

### F003
```bag reject=F003 at=5:35
extern "C" fn f(x: i64) -> i64 as "dup_sym" {
    return x;
}

extern "C" fn g(x: i64) -> i64 as "dup_sym" {
    return x;
}

fn main() -> i64 {
    return 0;
}
```
Two `extern "C"` declarations resolved to the same external C symbol name.

### F004
```bag reject=F004 at=3:17
enum Mode { A, B }

extern "C" fn f(m: Mode) -> i64 {
    return 0;
}

fn main() -> i64 {
    return 0;
}
```
The type is not eligible at the `extern "C"` boundary. Eligible types are `i64`, `u64`, `u32`, `u16`, `u8`, `bool`, `extern "C" struct`, and (for parameters only) `[]u8` and `[]mut u8`. Enums, `size`, `own []T`, non-byte slices, and ordinary structs are rejected before lowering.

### F005
```bag reject=F005 at=2:36
error E { FAIL = 1 }
extern "C" fn ext(x: i64) -> i64 ! E;

fn main() -> i64 {
    return 0;
}
```
A foreign `extern "C"` import cannot declare a Bag-Lang error set (`! E`).

### F006
```bag reject=F006 at=1:15
extern "C" fn too_many(a: i64, b: i64, c: i64, d: i64, e: i64, f: i64, g: i64, h: i64, i: i64, j: i64, k: i64, l: i64, m: i64) -> i64 {
    return a;
}

fn main() -> i64 {
    return 0;
}
```
An `extern "C"` function takes at most 12 parameters.

### F007
```bag reject=F007 at=1:15
extern "C" fn c_ext(x: i64) -> i64;

fn main() -> i64 {
    return c_ext(1);
}
```
Foreign `extern "C"` imports require explicit authorization via `--allow foreign`.

### F008
Even when `--allow foreign` is set, every imported external C symbol must be explicitly listed in `--ffi-allow`.

### F009
Embedded library builds (`--library` / `--emit object`) cannot call `read_stdin`, `write_stdout`, `write_stderr`, or host service primitives.

## Language server

These codes are emitted by the language servers ([BUILD](BUILD.md)) rather than by the compiler front end, and can be queried with `bagc explain`.

### BAGLSP0001
The language server could not assemble a compilation context — for example, a malformed `bag-project.json`, a manifest source outside the project root, or an unreadable file. No compiler diagnostics ran for the document.

### BAGLSP0002
The open source or project did not fit the memory of the language server (`bag-lsp`). Use `bagc check` or `bagc build` instead.

### BAGLSP0003
Information: the language server did not analyse this module program (`use`, `pub` or `::`), so nothing in the file was checked. The packaged `bag-lsp` normally analyses modules; earlier versions did not. Use `bagc check` or `bagc build` for this file.

### BAGLSP0004
Warning from the native language server (`bag-lsp`): the document produced more diagnostics than one publication carries (at most 128, or when the serialized publication output reaches its internal byte budget — `n + 512 > len(out) - 640` in `selfhost/drivers/lsp.bag` — so fewer than 128 diagnostics can also trigger truncation), so the list was cut and the remaining diagnostics are not shown. Fix the reported errors, or run `bagc check` for the full list.
