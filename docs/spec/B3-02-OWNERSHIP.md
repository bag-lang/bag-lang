# B3-02: owned buffers, moves, drops and borrows

**Status:** PROPOSED · **Packet:** B3-02a (design) · **Date:** 2026-10-17
**Design and rationale:** ADR-0018. This document is the **normative** text of the proposal. Where the two differ, this document wins and the ADR is corrected.
**Base:** [B3-CORE](B3-CORE.md). Every B3-CORE rule holds unless a section below replaces it. "B3 §5.5" refers to that document.

Nothing here is accepted. The owner's open questions are listed in ADR-0018. Where a question is open, this text implements the **proposed** answer, so that B3-02b can test it. **B3-02b implements this text experimentally**, in `bagc` (ADR-0019) and independently in `bageval`. Implementation is not acceptance.

## §1 Summary

B3-02 adds one new kind of value: an **owned buffer**, written `own []T`, which is a heap-allocated, fixed-length sequence of scalars. Every buffer has exactly one **owner**, a variable or parameter. These operations change which variable owns a buffer:

| Operation | Effect |
|---|---|
| `alloc [v; n]` | creates a buffer (may fail with `Alloc.EXHAUSTED`) |
| `let y = x;`, `y = x;`, `f(x)`, `return x;` | **move** it to another owner |
| `drop x;` | **drops** it explicitly |
| scope end, `return`, `fail`, a failing `try` | **drop** it automatically when its owner's scope ends |

A buffer is **borrowed** exactly as an array is: `x[i]`, `x[i] = v`, `len(x)`, and slice arguments `x[..]`, `mut x[lo..hi]` (B3 §5.3–§5.5). Slices stay second-class. A view of a buffer therefore lives for one call and can never be stored, returned or outlive the buffer.

Ownership is checked statically. No use of a moved or dropped buffer, no double drop, no leak at function exit and no move of a borrowed buffer passes the checker (§5). Allocation is explicit and fallible, and is bounded by an abstract heap capacity (§6.1).

## §2 Tokens

- §2.1 **Keywords.** B3's, plus `own alloc drop`. They are no longer available as identifiers. A program that used one as a name now fails at the parser: P001, or P003 where B3 §2.1 already applied. §9 lists the effect on existing material.
- §2.2 No new punctuators.

## §3 Grammar

These changes apply to B3 §3's grammar:

```
param        = IDENT ":" ( scalar | IDENT | "[" "]" [ "mut" ] scalar | owned ) ;
owned        = "own" "[" "]" scalar ;
function     = "fn" IDENT "(" [ param { "," param } ] ")" "->" ( scalar | owned ) [ "!" IDENT ] block ;
let_type     = scalar | IDENT | "[" INT "]" scalar | owned ;
statement    = let_stmt | assign_stmt | if_stmt | for_stmt | return_stmt | fail_stmt
             | call_stmt | drop_stmt | block ;
drop_stmt    = "drop" IDENT ";" ;
let_stmt     = "let" [ "mut" ] IDENT [ ":" let_type ] "=" expr
               ( ";" | "else" IDENT block ) ;
primary      = (B3's alternatives) | alloc | "try" alloc ;
alloc        = "alloc" "[" expr ";" expr "]" ;
```

- §3.1 The initialiser of a `let … else` (B3 §3.2) may be **a call or an `alloc`**, and nothing else.
- §3.2 `try` (B3 §3.6) applies to a call or an `alloc`.
- §3.3 **Nesting.** `E(alloc [v; n]) = 1 + max(E(v), E(n))`. `E(try a) = 1 + E(a)`, as for calls.
- §3.4 **Parse dump** (B3 §9 additions):

  | Construct | Dump |
  |---|---|
  | owned type | `(own u8)` |
  | `alloc [v; n]` | `(alloc v n)` |
  | `try alloc …` | `(try (alloc v n))` |
  | `drop x;` | `(drop x)` |

## §4 Types

- §4.1 **Owned buffer types** `own []T`, with T a scalar (`i64 u8 u16 u32 u64 bool`). An error type is not an element type (B3 §4.1, as for arrays).
- §4.2 **Where it may appear** (extends B3 §4.2's table):

  | | `let` annotation / local | parameter | return | array element | argument value |
  |---|---|---|---|---|---|
  | `own []T` | yes | yes | yes, also `own []T ! E` | no | only as a **move** (§4.4) |

- §4.3 **The built-in error type `Alloc`.** Every program implicitly contains `error Alloc { EXHAUSTED = 1 }`. It behaves like a declared error type in every respect (B3 §5.1, §6.1): it can be used in `-> T ! Alloc`, `fail Alloc.EXHAUSTED;` and `as`. Declaring another item named `Alloc` is **T002**.
- §4.4 **Owned expressions.** An expression has an owned type only if it is one of:
  1. the bare name of an owner variable, a **move**;
  2. `try alloc [v; n]`, or the initialiser `alloc [v; n]` of a `let … else`;
  3. a call to a function returning `own []T`, consumed as B3 §6.2 requires if that function is fallible.

  An owned expression may appear **only** in an **owning position**:
  - the whole initialiser of a `let` or `let … else`;
  - the whole right side of an assignment to an owner variable;
  - a whole argument for an `own []T` parameter, which must be a **bare owner name**. A call or `try alloc` there is T019: bind it with `let` first. Because of this, an argument list never holds an owned temporary.
  - the whole operand of `return`.

  Precedence: an argument's own expression is checked first. So a fallible call that is not consumed is **T014**, and a value of the wrong type is **T003**. **T019** applies only to an argument that is otherwise valid and has exactly the parameter's owned type. (Clarified after Codex review B3-02a #4.)

  A **parenthesised** owner name, such as `(x)`, is not a bare name. As an argument for an `own []T` parameter it is T019. In any other owning position (`let y = (x);`, `y = (x);`, `return (x);`) it is **T003**. (Clarified after Codex's B3-02b evaluator notes, Q1.)

  Two misuses are **T019**:
  - a call statement whose call returns an owned type, which would discard it (`make(3);`, `try make(3);`); a buffer is never created only to be dropped unseen;
  - an argument **of owned type** for an `own []T` parameter that is not a bare owner name. An argument of another type is a type mismatch (**T003**).

  In every other non-owning position, B3's type rules already reject an owned value. Operators, comparisons, `as`, `len` and index sources, and non-owned parameters do not accept the type `own []T`, so those uses are **T003** (§4.7). A condition keeps its own rule: a non-`bool` condition is **T010** (B1 §6.4), whatever its type. (Corrected: an earlier draft listed conditions under T003, contradicting B1; found by the bagc/bageval differential run on Codex case 079, triaged in `conformance/b3-02/independent/TRIAGE.tsv`.) A bare `alloc` outside `try` or `let … else` is **T014** (§4.5).
- §4.5 **`alloc [v; n]`.**
  - `n` must be `i64`; it expects `i64` (B3 §4.4).
  - `v` must be a scalar of the element type. Its expected type is T when the position gives `own []T`: an annotated `let`, an assignment to an owner, an argument, or a `return`. Otherwise T is v's own type by B3 §4.4, defaulting to `i64`. An `own []T` argument gives this expected type even though such an argument is T019 (§4.4): the allocation is typed first, so a type error inside it is reported before the T019. (Clarified after Codex's evaluator notes, Q2.)
  - An `alloc` whose element type is not a scalar is **T003**.
  - `alloc` is **fallible with error type `Alloc`**. B3 §6.2 applies to it as to a call to a fallible function: it must be the operand of `try`, or the whole initialiser of a `let … else`; otherwise **T014**. A `try alloc …` requires the enclosing function to be fallible with error type `Alloc` (**T015**). Any other function handles the failure with `let … else`.
- §4.6 **Borrowing forms.** If x is an owner variable of type `own []T`, then:
  - `x[i]` reads an element of type T;
  - `x[i] = v` writes an element; this requires `let mut x` (**T004**);
  - `len(x)` is `i64`;
  - `x[..]` and `x[lo..hi]` are `[]T` slice arguments;
  - `mut x[..]` and `mut x[lo..hi]` are `[]mut T` slice arguments; these require `let mut x` (**T004**).

  These forms behave exactly as on an array (B3 §4.3, §5.3–§5.5), with x as the slice **root**. An owned **parameter** is not `mut`. To write its elements, move it into a `let mut` local first (`let mut y = p;`).
- §4.7 Owned values cannot be compared, converted with `as`, or used as array elements (**T003**). `[N]T` arrays and `own []T` buffers are different types: neither converts to the other (**T003**).

## §5 Ownership rules (static)

- §5.1 **Owner variables** are the locals and parameters of owned type.
  - Each has a static **state** at every point of its scope: `live`, `dead` or `maybe`.
  - A `let` gives `live` after the statement. A `let … else` gives `live` after the statement, on the success path.
  - A parameter is `live` on entry.
  - Owner names follow the B1 no-shadowing rule, so a name denotes one variable throughout its function.
- §5.2 **Uses.**
  - A **move** of x (§4.4 rule 1), `drop x;`, and every borrowing form (§4.6) require x to be `live`. If x is `dead` or `maybe`, the program is **T020**. This includes use after a move, use after a drop, a double drop, and a conditional move followed by any use.
  - A move or drop makes x `dead`.
  - The state changes at the move's position in B3 §7.2's left-to-right evaluation order. So:
    - `f(x, x[..])`, `x[g(x)]` and `x[i] = g(x)` are T020: the target or source x is used after the move.
    - `let mut y = x; …` leaves x `dead`.
- §5.3 **Assignment `x = e` to an owner** requires:
  - `let mut x` (**T004**);
  - x `dead` after `e` has been evaluated (**T020** otherwise).

  Afterwards x is `live`. An owner is never overwritten while it holds a buffer. The program must drop it or move it away first. `x = x;` is valid when x is `live`: the move kills x, then the assignment revives it.
- §5.4 **Joins.**
  - After `if c { A } else { B }`, each owner's state is the join of its states at the ends of the branches that can complete normally (B3 §6.3). The join of `live` and `dead` is `maybe`, and any join with `maybe` is `maybe`.
  - An `if` without `else` joins the end of its body with the state before it.
  - A `let … else` block cannot complete normally, so it adds no join.
- §5.5 **Loops.**
  - In `for i in lo..hi { B }`, the bounds `lo` and `hi` are evaluated first, once, and may move owners like any other expression. The **loop-entry state** is the state after both bounds. Every owner declared **outside** `B` must be in its loop-entry state at the normal end of `B` and at every `continue` targeting the loop (**T021**). After the loop, each outer owner's state is the join of the loop-entry state and all `break` paths targeting the loop. (Clarified after Codex review B3-02a #1: "before the loop" could have been read as "before the bounds".)
  - In `while c { B }`, the **loop-entry state** is the state before `c`. Evaluating `c` must leave every outer owner in its loop-entry state (**T021**), because `c` is re-evaluated before each iteration. Every outer owner must also be in its loop-entry state at the normal end of `B` and at every `continue` targeting the loop (**T021**). After the loop, each outer owner's state is the join of the loop-entry state (condition false) and all `break` paths targeting the loop.
  - In `loop { B }`, the **loop-entry state** is the state before `loop`. Every outer owner must be in its loop-entry state at the normal end of `B` and at every `continue` targeting the loop (**T021**). After the loop, if no `break` targets the loop, the loop does not complete normally; otherwise each outer owner's state is the join of all `break` paths targeting the loop.
  - **Why:** a loop body can run zero, one or many times, and with this rule every back edge sees the same state. A body may move an outer owner and assign it again before the end or `continue`, or move it and `break` out of the loop.
  - Owners declared inside `B` are local to one iteration (§6.3).
- §5.5a **Short-circuit operators.** In `a && b` and `a || b`, b may not run. After the expression, an owner whose state differs between "b ran" and "b did not run" is `maybe`. This is the join of the two states, as for an `if` without `else`. The checker does not refine states by the boolean outcome, so `if c && take(x) { … }` leaves x `maybe` in both branches. That rejects some safe programs, and accepts no unsafe one. (Clarified after Codex review B3-02a #2.)
- §5.6 **Borrows held by a call.** While a call's arguments are evaluated, every owner that roots one of its earlier slice arguments is **borrowed** until the call returns. Moving or dropping a borrowed owner, anywhere in a later argument of the same call (including inside nested calls), is **T022**. Example: `f(x[..], g(x))`.
  - B3 §5.5's exclusivity rule (T013) applies unchanged, and owner variables are roots, as arrays are.
  - A slice argument and a later `x[i]` read of the same root in the same call are allowed, as for arrays.
- §5.7 **Returns.**
  - `return e` with an owned result type requires e to be an owned expression (§4.4).
  - Every owner other than the one moved by `return` is dropped (§6.3); none needs to be `live` or `dead`.
  - `main` cannot have an owned result type (**T009**, as for a fallible `main`).
- §5.8 **Checking order.** T019 is checked with the other type rules. The state rules T020–T022 are checked **only for a program that passes every other static rule**. A program that violates both a state rule and another rule reports the other one, wherever it appears. This order is deterministic, so two implementations can be compared case by case. (Corrected after Codex's B3-02b review #2: an earlier text said "in source order", which neither implementation, nor ADR-0019 D1, did.)
  - **Why it is decidable:** states depend only on the structure of `if`, `for`, `let … else` and the terminating statements. There are no back edges except `for`, and §5.5 settles those.
  - **Why it is simple:** no type inference is involved. A move is always visible as an owner name in an owning position.

## §6 Dynamic semantics

- §6.1 **The heap.**
  - The abstract machine has a heap of capacity **H = 16 777 216 bytes** (16 MiB).
  - A buffer of n elements of T occupies `n × size(T)` bytes:
    - `bool`, `u8`: 1;
    - `u16`: 2;
    - `u32`: 4;
    - `u64`, `i64`: 8.
  - `used` is the sum over live buffers. It starts at 0.
  - The heap is separate from call frames: ADR-0013's frame memory, out-of-memory exit 4, is not counted and does not change.
- §6.2 **`alloc [v; n]`**, in order:
  1. Evaluate v, then n (left to right, B3 §7.2).
  2. If n < 0, trap **`BOUNDS`**.
  3. If `n × size(T) > H − used`, computed exactly, the `alloc` **fails** with `Alloc.EXHAUSTED`. No buffer is created and nothing changes.
  4. Otherwise a new buffer of n elements, each equal to v, is created, and `used` increases by `n × size(T)`.

  - `n = 0` is valid. It creates an empty buffer that occupies 0 bytes and still has to be owned, moved and dropped like any other.
  - **Host exhaustion is not an outcome.** `EXHAUSTED` happens exactly when step 3 says, so it is deterministic. A host that cannot supply memory the abstract machine is entitled to (`used` ≤ H) has a **resource failure** outside the language, like running out of frame memory (ADR-0013 §9): the program stops with a message on stderr and exit status 4. It is never `EXHAUSTED`, and never a Baglang outcome. A conforming host must be able to hold H bytes of buffers. (Changed after Codex review B3-02a #3: an earlier draft let a host fail with `EXHAUSTED` below H, which made the exact-capacity cases non-deterministic.)
- §6.3 **Drops.** Dropping a buffer destroys it and decreases `used` by its size. Drops happen:
  - at `drop x;`;
  - at the normal end of a block, for every owner declared in it that is `live`, or `maybe` and holding a buffer at run time;
  - at `return`, at `fail`, and when a `try` propagates a failure: for every owner of the current function call still holding a buffer, except the one moved by `return`. This includes owners in enclosing blocks and parameters.

  The order of drops at a single point is not observable. Drops have no effect except on `used`.
- §6.4 **Moves** transfer the buffer without copying its elements. After a move, the source holds nothing.
  - A move into a call argument takes effect **when the call begins**, after every argument has been evaluated. If a later argument propagates a failure (`try`), the buffer is still held by the variable, and it is dropped with the other owners (§6.3).
  - Statically the variable is already `dead` from the argument's position on (§5.2), so the difference is never visible to the program.
- §6.5 **Traps.** A trap ends the program (B1 §7.9). Live buffers are not observable after it.
- §6.6 **Borrowing forms** have B3 §7.2 and §7.6 semantics, with x as root:
  - reads and writes are checked against `len(x) = n`, trapping `BOUNDS`;
  - `x[..]` never traps.
- §6.7 **Termination** (B3 §7.8) is unaffected: allocation never loops.

## §7 Diagnostics

| Code | Meaning | § |
|---|---|---|
| T019 | owned call result discarded, or an owner argument that is not a bare name | 4.4 |

`drop x;` where x is visible but not an owner is **T003**; an unknown x is **T001** (Codex's evaluator notes, Q3).
| T020 | owner used, moved, dropped or overwritten when not definitely in the required state | 5.2, 5.3 |
| T021 | a `for` body leaves an outer owner in a different state | 5.5 |
| T022 | owner moved or dropped while a pending call borrows it | 5.6 |

T002 also covers declaring `Alloc`. T003 covers owned types in positions §4.2 and §4.7 rule out. T004 covers writing through a non-`mut` owner. T009 covers `main` with an owned result. T014 and T015 apply to `alloc` as to fallible calls.

## §8 What this is meant to guarantee

For every program the checker accepts, and every execution that does not trap:

1. **No use after release.** No element of a dropped buffer is read or written.
2. **No double release.** No buffer is dropped twice.
3. **No leak at function exit.** Every buffer created during a call is dropped by the time that call returns or fails, unless it was moved into another owner. In particular, a program that returns from `main` has `used = 0` at that point.
4. **No dangling view.** A slice view of a buffer exists only during the call it was passed to, and its buffer stays alive for that whole time (§5.6).
5. **Exclusive mutation.** A `[]mut` view never coexists with another view of the same buffer in one call, except for literal-disjoint ranges (B3 §5.5).
6. **Bounded, explicit allocation.** Only `alloc` allocates heap buffers, `used ≤ H` always holds, and exhaustion is an error value, never a crash.

These are **claims to falsify**. B3-02b tests them with the conformance corpus (`conformance/b3-02/`), an independent evaluator, sanitizers and planted defects. Passing those tests is evidence, not proof. ADR-0018 gives the informal argument and lists the cases that were tried against it.

## §9 Compatibility with B1 and B3

- Every valid B3 program that uses none of `own`, `alloc`, `drop` as a name, and declares nothing named `Alloc`, is valid under B3-02 with the same outcome. None of the 99 + 45 B1 cases, the 140 + 115 B3 cases, or the B2/B3 real programs uses these names (checked 2026-10-17). One B3 program declares a *function* named `release`, which is why the keyword is `drop`.
- Nothing in B3 changes meaning: slices, arrays, errors and loops are untouched.
- Generated C gains a heap runtime only for programs that use owned buffers (ADR-0018 D7).

## §10 Out of B3-02

- Growable vectors. They can be written in the language: allocate larger, copy, drop, reassign.
- Owned buffers of non-scalars, nested ownership, structs, and owners stored in arrays.
- Returned or stored views.
- Borrows longer than one call; lifetime annotations or inference.
- User destructors.
- Allocators as values; arenas and regions.
- Reference counting or garbage collection.
- `unsafe`, FFI and raw pointers. These stay reserved words; ADR-0018 D9 sketches the boundary.
- A configurable heap capacity.
