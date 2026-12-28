# Examples

Each is in `examples/`, with its exact command in `examples/EXPECTED.tsv` and its exact expected output in `examples/expected/`. `tests/verify` builds and runs all of them. They were written against this documentation; expected results were worked out by hand, then confirmed on the native compiler, the C back end and an independent evaluator.

| Example | Shows | Build flags | Ends with |
|---|---|---|---|
| `01-hello` | the smallest program | | `return 0` |
| `02-integers` | fixed widths, `as`, checked arithmetic | | `trap OVERFLOW` |
| `03-loops` | `for`, `while`, `loop`, `break`, `continue` | | `return 0` |
| `04-arrays-slices` | arrays, slices, a bounds trap | | `trap BOUNDS` |
| `05-structs-enums` | value structs, enums, exhaustive `match` | | `return 0` |
| `06-errors` | error types, `fail`, `try`, `let … else` | | `return 0` |
| `07-ownership` | owned buffers, growing by copy, moves | | `return 0` |
| `08-wc` | reading all of standard input, printing numbers | | `return 0` |
| `09-respond` | prompt and answer, no flush | | `return 0` |
| `10-files` | files and their error categories | `--allow files` | `return 0` |
| `11-clock` | clock and sleep | `--allow clock` | `return 0` |
| `12-window` | a window, frames, keys, close | `--allow window,clock` | `return 0` |
| `13-rpn` | a small program using most of the above | | `return 2` |
| `14-heap-limit` | exact heap exhaustion, recovery by `drop` | | `return 0` |
| `15-general-profile` | EXPERIMENTAL heap beyond 16 MiB | `--profile general` | `return 0` |
| `16-two-files` | two sources concatenated | two files | `return 0` |
| `17-utilities` | `lib/util/text.bag` | with the library | `return 0` |
| `18-modules` | a module of `lib/`: `use`, `alias::name` | | `return 0` |

Run one:

```bash
bagc build examples/13-rpn.bag -o rpn
./rpn < examples/13-rpn.stdin
```

```text
7
14
23
error 2
error 1
error 3
error 4
```

`12-window` opens a window for about two seconds on a machine with a display, and stops by itself. Move the square with the arrow keys; Esc stops it. With no display it prints `no display: nothing to show` and returns 0.
