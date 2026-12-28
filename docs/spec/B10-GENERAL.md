# B10-GENERAL: the general execution profile

**Status:** PROPOSED with ADR-0026. Implemented experimentally by the C++ compiler with its C backend, the self-hosted compiler with its native backend, and the independent evaluator. Nothing here is accepted until the owner says so. Sections below cite the rules they change.

Everything not mentioned is B1-CORE, B3-CORE, B3-02-OWNERSHIP and B8-CORE, unchanged. The `bounded` profile is those documents with nothing removed, and stays the default.

## 1. Selecting the profile

A build selects `general` explicitly: `bagc CMD --profile general`, `bageval.py --profile general`, `bagc_native.py build --profile general`, or the native compiler's header line `profile general`. The selection is recorded in the build manifest. Nothing in the source selects it, and nothing selects it at run time.

## 2. Limits removed

In the general profile these rules do not apply. No other number replaces them.

| Rule | Bounded limit |
|---|---|
| B1 §1.4 L009 | source of 1 048 576 bytes |
| B8 §2.2 L008 | string literal of 65 536 bytes |
| B1 §3.8 P004 | expression nesting 256, block nesting 128, 127 parameters and arguments |
| B3 §3.7 P004, B8 §3.7 P004 | 65 536 array list elements, 1 023 fields or variants, 65 536 match patterns |
| B3 §3.7 T018, B8 §4.4 T018 | array length 65 536, array of 524 288 bytes |
| B8 §4.3 T025 (size only) | struct of 65 536 bytes |
| B1 §7.10 STACK_LIMIT | 1 000 active calls |
| B3-02 §6.1 | abstract heap of 16 777 216 bytes |

The codes remain defined, and are still produced in the bounded profile. A struct containing itself is still T025.

## 3. The abstract machine

A program runs on a machine with unbounded storage and an unbounded call stack. A computation may take any finite or infinite number of steps. Finite values, source texts, input and collections have no maximum.

An implementation is a finite approximation of that machine. When it cannot supply what the abstract machine would, the outcome is a **host resource failure** (§6), never a different language result.

## 4. The type `size`

`size` is a scalar whose domain is the natural numbers.

- It is a type only in a type's position in the general profile. It is not a keyword: a variable, parameter or field may be called `size`, and a program that declares a struct, enum or error type named `size` keeps its own. In the bounded profile the name has no meaning (T001).
- A literal has type `size` by context (B3 §4.4). There is no T008 for `size`: every literal is in its domain.
- `+`, `*`, `/` and `%` have their exact results. `-` has its exact result if that is a natural number and otherwise traps `OVERFLOW`. Division by zero traps `DIV_ZERO`. `==`, `!=`, `<`, `<=`, `>` and `>=` compare exactly.
- `&`, `|`, `^`, `~`, `<<`, `>>` and unary `-` are T003: `size` has no bit pattern.
- `x as size` from an integer, error or enum value traps `OVERFLOW` if the value is negative. `s as T` for a fixed-width T traps `OVERFLOW` if the value does not fit, as for every `as` (B3 §7.5).
- There is no implicit conversion: `size` and `i64` do not mix (T003).
- A `size` may be a field, an array or buffer element, a parameter or a result. `main` stays `fn main() -> i64` (T009). A `for` range stays `i64` (T003).
- Its size, for B8 §4.3 layout and allocation accounting, is 8 bytes as implemented. That number is a property of the accounting used for budgets, not of the domain, and it depends on the open representation choice (ADR-0026 D3).

## 5. Extents

- `extent(x)`, for a bare name `x` of array, slice or owned-buffer type, is its length as a `size`. It takes the same operand as `len`. A program that declares a function `extent` keeps its own, and the builtin does not exist in the bounded profile (T001).
- `len(x)` stays `i64`, and traps `OVERFLOW` if the length does not fit in `i64`.
- An index, a slice bound and the count of `alloc [v; n]` may be `i64` or `size`. Any other type is T003. A bare literal is `i64`, as before.
- A `size` index or slice bound past the object traps `BOUNDS`, whatever its value. A `size` count no host can supply is `Alloc.EXHAUSTED`.

## 6. Host resource failure

A host resource failure is not a language outcome, and not a diagnostic. It means that this implementation on this host could not continue. A program ends with exit status 4 and a `bag runtime: …` line on standard error. A compiler ends with exit status 4 and a `bagc: host resource exhausted: …` or `bag native: host resource exhausted: …` line, and writes no diagnostic line.

It is not specified when an implementation reaches one: a machine's available memory and address space are not part of the language, and two hosts may differ.

| What runs out | Where | Outcome |
|---|---|---|
| Address space or memory for an owned buffer | `alloc` | `Alloc.EXHAUSTED`: fallible, no partial effect, every existing owner intact (B3-02) |
| Memory or address space for a call frame | a call | exit 4, before the callee's body starts |
| A `size` value past the implementation's representation | `+`, `*` | exit 4 |
| A `size` literal past the representation | compile time | exit 4 |
| A frame or struct past the implementation's encoding | compile time | exit 4 (the backends address a frame with signed 32-bit displacements; `own []T` has no such limit) |
| The compiler's own stack or memory | compile time | exit 4 |

Where the operating system ends a process that has overcommitted, for example the Linux out-of-memory killer, the implementation has no outcome to report. The harnesses count that as a host event, never as a result.

**What is in the language and what is not.** The language imposes none of these. Each is what one implementation does on one host. Note the third and fifth rows in particular: neither is hardware exhaustion in the strict sense. Whether `size` stays a 64-bit cell or becomes arbitrary precision is an open choice, set out in ADR-0026 D3; the third and fourth rows describe the 64-bit cell, as implemented. A backend with 64-bit frame displacements would allow a larger frame. Both are engineering choices that can change without changing the meaning of any program that fits today. They are listed in the B10 qualification report as limits of these implementations.

## 7. Determinism

Given the same source, input, profile and injected budgets, every implementation produces the same outcome, output bytes and failure category. Tests compare exhaustion by injecting budgets, not by exhausting a machine:

| Option | Meaning |
|---|---|
| `--allocation-budget N` | live abstract element bytes; past it, `Alloc.EXHAUSTED` |
| `--call-budget N` | active calls, `main` included; past it, exit 4 |
| `--size-bits N` (evaluator) | reproduces a backend's `size` representation; past it, exit 4 |
| `--host-stack N` (hosted `bagc0`) | the hosted C++ compiler's own stack (not applicable to packaged native `bagc-general`) |

Without `--size-bits`, the evaluator holds `size` exactly, so a program can have a result in the evaluator and exit 4 in a 64-bit backend. That is a case of the rule above: the backend is the approximation.

## 8. Ownership

Unchanged. Every allocation has one owner, views are call-scoped, and growth is allocate-copy-then-drop, written in the program. No grow primitive, raw pointer or garbage collector is added. ADR-0022 stays open.

## 9. Conformance

[`conformance/b10/general`](../../conformance/b10/general) holds the frozen cases, positive and negative. [`tools/b10/b10_qualify.py`](../../tools/b10/b10_qualify.py) runs them with the growth ladders and the universal machine.
