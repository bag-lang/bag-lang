# Bag-Lang Language Specification — Version `0.1.0-experimental`

**Status:** Accepted by the project owner on 2026-12-09 as an **experimental** specification only. Nothing in it is stable. The label "Proposed" on a clause or chapter means that it is not accepted as stable. The revised wording of clause SPEC-12-001 (modules) still waits for the owner.  
**Authoritative Source Revision:** `0f4d8ceb482fc9b94fe4c141d4c2d737ac52f757` (A8 Phase III dependent candidate, PR `#236`).  
**Experimental Native ABI:** `0x000100A2`  
**Standard-Library API Version:** `0.1.0-a7` (`lib/std/MANIFEST.json`, 13 modules / 209 public declarations)  
**Historical Specs Superseded:** `docs/spec/B1-CORE.md`, `B3-CORE.md`, `B3-02-OWNERSHIP.md`, `B8-CORE.md`, `B10-GENERAL.md`, `MODULES.md`, `B5-C-ABI.md` *(preserved verbatim in `docs/spec/` for historical evidence citation; this directory is the single consolidated experimental specification entry point)*.

> [!IMPORTANT]
> **Implementation is not owner acceptance.** Nothing in this specification is formally accepted as a Stable or 1.0 language standard until the project owner explicitly approves it. Finite conformance tests do not constitute formal mathematical proof of universal semantic correctness.

## Chapters

| # | Chapter | Primary Clause Prefix | Maturity Scope |
|---:|---|---|---|
| 01 | [Introduction, Scope and Authority](01-introduction.md) | `SPEC-01-*` | Proposed |
| 02 | [Lexical Grammar](02-lexical-grammar.md) | `SPEC-02-*` | Stable candidate |
| 03 | [Syntactic Grammar](03-syntactic-grammar.md) | `SPEC-03-*` | Stable candidate |
| 04 | [Types and Representation](04-types-and-representation.md) | `SPEC-04-*` | Stable candidate / Experimental (`size`) |
| 05 | [Expressions and Evaluation Order](05-expressions-and-evaluation.md) | `SPEC-05-*` | Stable candidate |
| 06 | [Statements and Control Flow](06-statements-and-control-flow.md) | `SPEC-06-*` | Stable candidate |
| 07 | [Functions and Calls](07-functions-and-calls.md) | `SPEC-07-*` | Stable candidate |
| 08 | [Ownership, Borrowing and Lifetimes](08-ownership-and-borrowing.md) | `SPEC-08-*` | Experimental |
| 09 | [Memory and Allocation](09-memory-and-allocation.md) | `SPEC-09-*` | Experimental |
| 10 | [Errors, Traps and Cleanup](10-errors-traps-and-cleanup.md) | `SPEC-10-*` | Stable candidate / Experimental (unwind) |
| 11 | [Resource Profiles (Bounded and General)](11-resource-profiles.md) | `SPEC-11-*` | Stable candidate (Bounded) / Experimental (General) |
| 12 | [First-Class Modules](12-modules.md) | `SPEC-12-*` | Experimental |
| 13 | [Experimental Native ABI and FFI (`0x000100A2`)](13-native-abi-and-ffi.md) | `SPEC-13-*` | Experimental |
| 14 | [Host Effects and Capabilities](14-host-effects-and-capabilities.md) | `SPEC-14-*` | Experimental |
| 15 | [Determinism and Observables](15-determinism-and-observables.md) | `SPEC-15-*` | Proposed |
| 16 | [Compilation, Optimization and Native LSP](16-compilation-and-optimization.md) | `SPEC-16-*` | Experimental |
| 17 | [First-Party Standard-Library Contracts](17-standard-library-contracts.md) | `SPEC-17-*` | Preview (9) / Experimental (4) |
| 18 | [Compatibility and Language Evolution](18-compatibility-and-evolution.md) | `SPEC-18-*` | Proposed |
| 19 | [Conformance and Traceability](19-conformance.md) | `SPEC-19-*` | Proposed |
| 20 | [Known Limitations and Open Owner Decisions](20-limitations-and-decisions.md) | `SPEC-20-*` | Proposed |
