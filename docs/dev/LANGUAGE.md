# Language reference

Concise and practical. The exact rules are in the specification `0.1.0-experimental`, which is in the source archive (`docs/specification/v0.1.0/`). The project owner has accepted it as experimental only; the revised wording of one rule about modules (SPEC-12-001) still waits for that. Each code block here was compiled by the toolchain; those marked to fail failed with the stated code.

## 1. Programs

A program is one text: top-level `fn`, `struct`, `enum` and `error` items, in any order. It must have `fn main() -> i64`. Comments are `//` to the end of the line. Source is ASCII outside comments, and a comment may hold any UTF-8. Lines end in LF or CRLF.

```bag run outcome="return 7"
fn main() -> i64 {
    return add(3, 4);   // order of items does not matter
}

fn add(a: i64, b: i64) -> i64 {
    return a + b;
}
```

`main`'s value is the program's outcome. In an I/O program, the exit status is 0 for `return 0` and 1 for any other value; a program with no I/O prints `return V` on standard output and exits 0 (see [RESOURCES-ERRORS](RESOURCES-ERRORS.md) §1).

**A function must return a value:** there is no void and no unit type. Return `0` from a procedure, and call it as a statement to discard the value. Every path must end in `return` or `fail` (T006).

## 2. Values and types

| Type | Values |
|---|---|
| `i64` | signed 64-bit |
| `u8 u16 u32 u64` | unsigned |
| `bool` | `true`, `false` |
| `struct S` | one value per field, copied on assignment |
| `enum E` | one of its variants, no payload |
| `error E` | one of its named failure values |
| `[N]T` | fixed array, local to a function |
| `[]T`, `[]mut T` | a view of an array or buffer, only as a parameter |
| `own []T` | heap buffer with exactly one owner |

There are **no** floats, strings, characters, pointers, tuples, generics, function values or globals.

**Conversions are explicit**, and `as` traps if the value does not fit:

```bag body
let a: u8 = 200;
let b: i64 = (a as i64) + 100;
let c: u16 = 300;
if b != 300 || (c as i64) != b { return 1; }
```

```bag body reject=T003
let a: u8 = 1;
let b: i64 = a + 1;
```

**Literals** are decimal or `0x` hexadecimal, with no suffixes or separators. A leading zero is L004. An integer literal takes the type its position expects, else `i64`. A `'x'` literal is a small integer: `let c: u8 = 'a';`. The most negative `i64` must be written `-9223372036854775807 - 1`.

`"text"` is a `[]u8` view and can **only** be a direct call argument (T011 elsewhere). Escapes: `\n \r \t \0 \\ \" \' \xHH`.

## 3. Variables

`let` needs an initialiser. Without `mut` a binding is immutable (T004). Names may not shadow anything visible, including a function (T002), though sibling blocks may reuse a name.

```bag body
let x = 5;              // i64 by default
let mut y: u32 = 1;
y = y + 1;
if y != 2 || x != 5 { return 1; }
```

## 4. Operators

| Loosest to tightest | Types | Notes |
|---|---|---|
| `\|\|`, `&&` | bool | short-circuit |
| `== != < <= > >=` | same type | **cannot chain**: `a < b < c` is P002 |
| `\|`, `^`, `&` | same unsigned | not on `i64` |
| `<< >>` | unsigned, count `u32` | `<<` traps if a 1 bit is lost; a count at or above the width traps |
| `+ -`, `* / %` | same integer type | exact or trap `OVERFLOW` (including `(-2^63) / -1` and `(-2^63) % -1`); `/` truncates; `%` has the dividend's sign; zero divisor traps `DIV_ZERO` |
| `as T` | integer or error to integer | traps if it does not fit |
| `- ! ~` | `-` on `i64` only; `~` on unsigned | |

Unsigned `a - b` with `b > a` traps; it never wraps. **Nothing wraps:** write `% 256` yourself for modular arithmetic. Evaluation is strictly left to right.

## 5. Control flow

```bag body
let mut total: i64 = 0;
for i in 0..5 {             // i: 0,1,2,3,4; i is immutable; bounds evaluated once
    if i == 3 { continue; }
    total = total + i;
}
while total > 5 { total = total - 1; }
loop {
    total = total + 1;
    if total > 6 { break; }
}
if total != 7 { return 1; } else if total == 0 { return 2; } else { total = 0; }
```

Conditions take no parentheses and must be `bool`; braces are required.

`match` works on enums, errors and integers, and must be exhaustive: every variant, or `else`. There is no fall-through, and `|` joins patterns.

```bag run outcome="return 2"
enum Dir { N, E, S, W }

fn quarter(d: Dir) -> i64 {
    match d {
        Dir.N | Dir.S => { return 1; }
        Dir.E => { return 2; }
        else => { return 3; }
    }
}

fn main() -> i64 {
    return quarter(Dir.E);
}
```

A `match` on `i64`, `u32` or `u64` needs an `else` arm (T026). A `match` on `u8` covering all 256 values does not.

## 6. Structs and enums

```bag run
struct Point { x: i64, y: i64 }
struct Line { from: Point, to: Point }

fn length2(l: Line) -> i64 {
    let dx: i64 = l.to.x - l.from.x;
    let dy: i64 = l.to.y - l.from.y;
    return dx * dx + dy * dy;
}

fn main() -> i64 {
    let a: Point = Point { x: 0, y: 0 };
    let mut l: Line = Line { from: a, to: Point { y: 4, x: 3 } };
    if length2(l) != 25 { return 1; }
    l.to.x = 0;
    return length2(l) - 16;
}
```

Every field must be given (T024). A struct cannot hold an array, slice or buffer: a field is a scalar, enum, error or struct (P001 otherwise). No operator applies to a whole struct. `e as i64` gives an enum's ordinal; nothing converts an integer to an enum.

## 7. Arrays and slices

```bag run outcome="return 12"
fn sum(xs: []i64) -> i64 {
    let mut s: i64 = 0;
    for i in 0..len(xs) { s = s + xs[i]; }
    return s;
}

fn double(xs: []mut i64) -> i64 {
    for i in 0..len(xs) { xs[i] = xs[i] * 2; }
    return 0;
}

fn main() -> i64 {
    let mut a: [4]i64 = [1, 2, 3, 0];
    double(mut a[..]);
    return sum(a[..]);
}
```

- `[v; N]` repeats, `[a, b]` lists; N is at most 65 536. There is no `[]`: an empty array is `[0; 0]`.
- `a[lo..hi]` and `a[..]` are the only slice forms, with `lo` included and `hi` not. `a[1..]` is P001.
- **Slices live only as direct call arguments** (T011). They cannot be stored, returned or put in a `let`.
- **A slice parameter is forwarded by re-slicing it**, exactly like an array: `g(x[..])` or `g(mut x[..])`. Plain `g(x)` is T003.
- `mut a[..]` needs a mutable source and a `[]mut` parameter (T004, T003). A `mut` slice may not overlap another argument from the same root (T013), unless both have literal, disjoint bounds.
- The source of an index must be a bare name: `f()[0]` and `p.q[0]` are T003.
- Out-of-range indexing traps `BOUNDS`.

```bag run outcome="return 3"
fn first(xs: []i64) -> i64 {
    return xs[0];
}

fn forward(xs: []i64) -> i64 {
    return first(xs[..]);
}

fn main() -> i64 {
    let a: [2]i64 = [3, 4];
    return forward(a[..]);
}
```

```bag items reject=T003
fn first(xs: []i64) -> i64 {
    return xs[0];
}

fn forward(xs: []i64) -> i64 {
    return first(xs);
}
```

## 8. Errors

```bag run outcome="return 3"
error Limit { TOO_BIG = 1, NEGATIVE = 2 }

fn check(v: i64) -> i64 ! Limit {
    if v < 0 { fail Limit.NEGATIVE; }
    if v > 9 { fail Limit.TOO_BIG; }
    return v;
}

fn twice(v: i64) -> i64 ! Limit {
    let c: i64 = try check(v);     // on failure, this function fails with the same value
    return c * 2;
}

fn main() -> i64 {
    let ok: i64 = twice(4) else e0 { return 90; }
    let bad: i64 = twice(10) else e {
        return (e as i64) + 2;      // e is Limit.TOO_BIG, whose value is 1
    }
    return ok + bad;
}
```

- A call to a fallible function may only be the operand of `try`, or the entire initialiser of `let … else` (T014).
- `try` needs the enclosing function to have the **same** error type (T015). There is no conversion between error types.
- The `else` block must not complete normally (T016): it must return, fail, break or continue. Note that there is no `;` after it.
- `let x = f() else e { … }` is a statement form only: there is no `f() else e { … };`. Bind the result even if you ignore it.
- Variant values are integers from 1 to 255, and distinct (T017).

## 9. Owned buffers

```bag run
fn make(n: i64) -> own []u8 ! Alloc {
    let mut b: own []u8 = try alloc [1; n];
    b[0] = 2;
    return b;
}

fn total(b: []u8) -> i64 {
    let mut s: i64 = 0;
    for i in 0..len(b) { s = s + (b[i] as i64); }
    return s;
}

fn main() -> i64 {
    let a: own []u8 = make(100) else e { return 90; }
    if total(a[..]) != 101 { return 1; }
    let c: own []u8 = a;     // a move; using a afterwards is T020
    drop c;
    return 0;
}
```

- `alloc [v; n]` can fail with `Alloc.EXHAUSTED`, like a fallible call. So it needs `try` or `let … else`.
- A `let`, assignment, argument or `return` of the bare owner **moves** it. There is no copy, no reference and no clone.
- A buffer is dropped automatically at the end of its owner's scope, at `return` and on failure, or explicitly with `drop x;`.
- Borrow it with `x[i]`, `len(x)`, `x[..]`, `mut x[..]`. Writing or `mut` needs `let mut x`.
- All of this is checked at compile time: use after move, double drop, moving a borrowed buffer (T020, T021, T022).
- Owners cannot live inside structs or arrays. A value owning two buffers is two variables.
- To grow a buffer, allocate a new one, copy, and let the old one drop: see example 07.

## 10. Input and output

These three exist in every program, and cannot fail:

```text
fn read_stdin(buf: []mut u8) -> i64     bytes read: blocks until buf is full or the input ends; 0 at the end
fn write_stdout(bytes: []u8) -> i64     buffered
fn write_stderr(bytes: []u8) -> i64     delivered before it returns
```

Output is delivered before any read that asks the host for input and at the end of the run, so prompt-and-answer works with no flush call (example 09). A program that **only** writes gets no delivery guarantee before its end, or until its buffer fills.

Files, clock, console and window are **host services**, opt-in per build: see [RESOURCES-ERRORS](RESOURCES-ERRORS.md) §5.

## 11. Rules that bite

```bag body reject=T002
let main = 1;
```

```bag items reject=T006
fn f(a: i64) -> i64 {
    if a > 0 { return 1; }
}
```

```bag body reject=T011
let a: [2]u8 = [1, 2];
let s = a[..];
```

```bag items reject=T007
fn f() -> i64 {
    return 1;
    return 2;
}
```

```bag body reject=P001
let a: [3]i64 = [1, 2, 3,];
```

- No trailing commas, anywhere.
- `while c { }` can complete normally; `loop { }` without `break` cannot. So `fn f() -> i64 { loop { } }` is valid, but a function ending in `while` needs a `return` after it.
- Reserved, and unusable as names: `type effects unsafe module use pub const static extern`. `use` and `pub` have a meaning at the start of an item: [COMPOSITION](COMPOSITION.md).
- An item name is reserved everywhere: a local cannot share a name with any function, even one from a library you allowed. In a module program this holds per file, for the file's own items and the built-in functions.
