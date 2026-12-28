# Chapter 09 — Memory and Allocation

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Experimental` | **Owner Status:** `Accepted as experimental only`

## 9.1 Explicit Fallible Allocation

- **`[SPEC-09-001]` (Normative, Proposed):** Heap allocation occurs **only** through explicit `alloc [init_val; count]` expressions, which return `own []T ! Alloc` where built-in `error Alloc { EXHAUSTED = 1 }` represents allocation failure. Every `alloc` MUST be handled via `try alloc [...]` (in a `! Alloc` function) or `let [mut] x = alloc [...] else e { ... }`.
- **`[SPEC-09-002]` (Normative, Proposed):** Failure Atomicity & Negative Count — A negative `count` (`count < 0`) in `alloc [init_val; count]` traps fatally with **`BOUNDS`** (`selfhost/src/54-runtime.bag:L279, L363`; `BAG_E_TRAP_BOUNDS` in embedded mode) and does NOT enter the `else` branch. If a non-negative `alloc` fails due to heap capacity, `--allocation-budget`, byte-size overflow, or host virtual-memory refusal, it returns recoverable `Alloc.EXHAUSTED`, leaks no memory, exposes no partial buffer, and executes the `else` branch or caller error handler with all prior live owners intact.

## 9.2 Heap Capacity and Host Virtual Memory

- **`[SPEC-09-003]` (Normative, Proposed):**
  - **Bounded profile:** Abstract heap capacity is exactly `16,777,216` bytes (16 MiB). Requests exceeding remaining capacity return `Alloc.EXHAUSTED` deterministically.
  - **General profile:** Uses OS virtual memory (`VirtualAlloc`/`VirtualFree` on Windows; `mmap`/`munmap` on Linux), optionally bounded by `--allocation-budget N`. If OS allocation or the configured budget fails, `alloc` returns `Alloc.EXHAUSTED`.
  - **Compiler-internal vs Program allocation:** Program `alloc` failure is a recoverable language error (`Alloc.EXHAUSTED`). Compiler-internal memory exhaustion during compilation exits the compiler with exit code `4` (general) or `2` (bounded) and writes zero output bytes.
  - **Known Linux Limitation (`S5`):** Linux `mmap` with lazy physical commit can trigger OS OOM/SIGBUS under extreme host overcommit; tracked in A2/A9 owner decisions (`OD-ABI-02`).
