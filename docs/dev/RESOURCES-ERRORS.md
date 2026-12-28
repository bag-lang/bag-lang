# Resources and errors

## 1. How a run ends

| What happened | Standard error ends with | Exit status | Can the program handle it? |
|---|---|---|---|
| `main` returned 0 | `return 0` | 0 | |
| `main` returned V ≠ 0 | `return V` | 1 | |
| a trap (§2) | `trap K` | 3 | no |
| a resource failure (§4) | `bag runtime: …` | 4 | no |

This holds for an **I/O program**: one that uses any stream function or host service (or is built with `--allow`). Its standard output holds exactly what it wrote. A program with no I/O at all prints its outcome line on **standard output** instead, as `return V` or `trap K`, with exit status 0 for any normal `return V` (including `V ≠ 0`), 3 for a trap, and 4 for a resource failure.

## 2. Traps

| Trap | Cause |
|---|---|
| `OVERFLOW` | arithmetic out of the type's range; `as` that does not fit; `<<` losing a bit; a shift count at or above the width; `-(-2^63)`, `(-2^63) / -1`, and `(-2^63) % -1` |
| `DIV_ZERO` | `/` or `%` by zero |
| `BOUNDS` | index or slice out of range; `alloc` with a negative count |
| `STACK_LIMIT` | a call at depth 1 001 |

A trap ends the program at once. Output written before it is delivered first.

## 3. Memory

```bag run outcome="return 0" stdout="full\n"
fn main() -> i64 {
    let a: own []u64 = alloc [0; 2097152] else e0 { return 1; }   // exactly 16 MiB
    let b: own []u8 = alloc [0; 1] else e1 {
        write_stdout("full\n");
        return len(a) - 2097152;
    }
    return 2 + len(b);
}
```

- **The heap is 16 777 216 bytes** in the default profile, whatever the host has. An `alloc` that would exceed it fails with `Alloc.EXHAUSTED`, exactly and on every host, so a test of it is reproducible.
- Sizes: `bool` and `u8` 1, `u16` 2, `u32` 4, `u64` and `i64` 8, an enum 2, an error 1, a struct the sum of its fields.
- `alloc` with a count of 0 is valid and still has to be owned.
- **`--profile general` (EXPERIMENTAL):** lifts the fixed bounded source, literal, nesting, array/struct, 16 MiB heap, and standalone 1,000-call ceilings, and enables the `size` type (stored in a 64-bit physical cell in v0.1.0) and `extent(x)` built-in. Each heap buffer comes from the host OS and is freed on `drop`, optionally capped by `--allocation-budget N` and `--call-budget N` (see [BUILD](BUILD.md)). Embedded `--library` objects retain a `16,384` call ceiling (`BAG_E_STACK_LIMIT`). The limits in the table below are the bounded profile's. The module elaborator currently caps one program at 4,096 modules (`M009`); this is a documented implementation resource limit, not a semantic limit of the abstract general profile.

| Limit | Value | When exceeded |
|---|---|---|
| Source text, after concatenation and libraries | 1 048 576 bytes | L009 |
| Call depth | 1 000 | trap `STACK_LIMIT` |
| Array length | 65 536 elements | T018 |
| One local array | 524 288 bytes | T018 |
| Struct size | 65 536 bytes | T025 |
| String literal | 65 536 bytes | L008 |
| Expression depth | 256 | P004 |
| Block nesting | 128 | P004 |
| Parameters, arguments | 127 | P004 |
| Struct fields, enum variants | 1 023 | P004 |
| `match` patterns | 65 536 | P004 |

A chain of `else if` nests one block deeper per arm, so it stops at about 127 arms. Use `match`.

A deep call chain with large local arrays uses host memory for frames. Running out of that is a resource failure (§4), not a trap.

## 4. Resource failures

Exit 4, a message on standard error, and **not a program outcome**. The run just stops.

| Message | Cause |
|---|---|
| `bag runtime: cannot write output` | the reader closed the pipe, the disk is full, or a file-size limit was reached |
| `bag runtime: cannot read standard input` | standard input is not readable |
| `bag runtime: the host could not supply memory for an owned buffer` | the host cannot provide what the abstract heap entitles the program to |
| `bag runtime: out of memory for a call frame` | the host cannot provide the frames of a deep call chain with large locals |
| `bag runtime: a size value exceeds this implementation's 64-bit representation` | `--profile general` only: a `size` result past 2^64 - 1. The value exists abstractly; this implementation cannot hold it |

Output not yet delivered may be lost in this case.

## 5. Host services

Each is opt-in at build time: `bagc build a.bag --allow files,clock`. Without it, a call is T028, and without any `--allow` your program's image has none of the service's code. Use them through these functions, which `--allow` appends to your source:

```text
error Sys { NOT_FOUND = 1, DENIED = 2, EXISTS = 3, INVALID = 4, LIMIT = 5, NO_SPACE = 6, BROKEN = 7, UNSUPPORTED = 8, IO = 9 }

--allow files
enum WriteMode { CREATE_NEW, REPLACE, APPEND }
fn file_size(path: []u8) -> i64 ! Sys
fn file_read(path: []u8, offset: i64, buf: []mut u8) -> i64 ! Sys
fn file_write(path: []u8, bytes: []u8, mode: WriteMode) -> i64 ! Sys

--allow clock
fn clock_ns() -> i64
fn sleep_until_ns(t: i64) -> i64

--allow console
fn console_raw(on: bool) -> i64 ! Sys
fn console_poll(buf: []mut u8) -> i64 ! Sys

--allow window
struct Event { kind: EventKind, key: Key }
enum EventKind { KEY_DOWN, KEY_UP, CLOSE_REQUESTED, FOCUS_LOST }
enum Key { NONE, A .. Z, D0 .. D9, SPACE, ENTER, ESCAPE, TAB, BACKSPACE, LEFT, RIGHT, UP, DOWN, SHIFT, CTRL, ALT, F1 .. F12 }
fn window_open(width: i64, height: i64, title: []u8) -> i64 ! Sys
fn window_present(pixels: []u32) -> i64 ! Sys
fn window_poll(events: []mut Event) -> i64 ! Sys
fn window_close() -> i64 ! Sys
```

| Category | Typical cause |
|---|---|
| `NOT_FOUND` | no such file or directory |
| `DENIED` | permissions; an X server refused the connection |
| `EXISTS` | `CREATE_NEW` on an existing file |
| `INVALID` | a bad path (empty, 4 096 bytes or more — maximum accepted is 4 095 bytes, byte 0, a directory, one ending in `/` or, on Windows, `\`; on Windows, not UTF-8); negative offset; bad window size or title; a window call with no window open; a frame of the wrong size |
| `LIMIT` | too many open files; a window over 4 096 pixels wide or high; a second window |
| `NO_SPACE` | disk full |
| `BROKEN` | a closed pipe; the display connection lost |
| `UNSUPPORTED` | not a terminal; no usable display |
| `IO` | anything else |

**Rules worth knowing:**

- `file_read` returns the bytes copied, fewer than asked at the end, 0 past the end. A big file takes several calls with growing offsets, and a buffer of your own: the heap's 16 MiB applies.
- `file_write` writes everything or fails. After a failure the file's contents are unspecified. Paths are relative to the current directory.
- `REPLACE` and `APPEND` both create a file that does not exist. `CREATE_NEW` fails with `EXISTS` if it does. A write of zero bytes is valid: with `REPLACE` it leaves an empty file. Nothing can truncate a file except a `REPLACE`.
- **Window events are delivered only while you poll.** A program that does not call `window_poll` looks hung. Dragging or resizing the window does not stop the program; on Windows a poll can take about 16 ms meanwhile, and the program waits while the mouse button is held on a minimize, maximize or close button.
- `window_poll` also delivers pending standard output.
- A key held down gives one `KEY_DOWN` and one `KEY_UP`: no repeats. On `FOCUS_LOST`, treat every key as released.
- A window has a fixed size. Frames are `width × height` pixels, rows from the top. **Scaling is the host's:** Windows may enlarge it, X11 does not. On X11 a window manager, a tiling one above all, may still give the window another size, and the program is not told: the frame then stays in the top left corner, unscaled; a larger window repeats it and a smaller one cuts it off.
- The window closes and the console mode is restored at every end of a run, including a trap.
- `clock_ns` has an arbitrary origin and never decreases. Sleeping is as precise as the host: on Windows it may wake up to about 15 ms late.

Allowing a service does add host dependencies: window programs on Windows load the system's own DLLs, some of which load C runtimes. On Linux the runtime speaks raw X11 itself, using `DISPLAY`, `XAUTHORITY` and `HOME`, though your program cannot read those.

## 6. Portability

The same source gives the same outcome, standard output and errors on both targets, provided that the host tape is the same: file contents, clock readings, polled events. What legitimately differs: clock values, window scaling, and how a program behaves with no display.
