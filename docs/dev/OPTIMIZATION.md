# Optimization Modes (`-O0` through `-O3`)

**Status:** Experimental, opt-in.

## Default Policy

**`-O0` (historical unoptimized native compilation) is the default.** Optimization is strictly opt-in via `-O1`, `-O2`, or `-O3` (or `-O 1`, `-O 2`, `-O 3`).

## Mode Hierarchy

| Flag | Pass Mask | Passes Included |
|---|---:|---|
| `-O0` (default) | `0` | None (historical unoptimized native codegen). |
| `-O1` | `1` | Whole-program reachability, dead-function and unused-literal elimination. |
| `-O2` | `63` | `-O1` + effect-aware scalar & CFG optimization (`constfold`, `prop`, `cse`, `dce`, `cfg`) with post-transform IR validation. |
| `-O3` | `2047` | `-O2` + dead/register-only temporary frame compaction, 4-register block-local scalar register allocation (`r9, r10, r11, r8`), spill/clobber handling, immediate instruction selection, compare-and-branch fusion, native peepholes, and independent backend-plan verification. |

## Preserved Semantics

All optimization levels preserve `-O0` observable behaviour: checked arithmetic traps, array/slice bounds checks, ownership cleanup, allocation failure (`Alloc.EXHAUSTED`), host effect ordering, trap ordering, logical call budget (`bss_depth`), and experimental native ABI `0x000100A2`.

## Explicitly Deferred (Not Implemented)

- Runtime-unit pruning
- Proof-carrying bounds-check elimination
- Small-function inlining
- General global register allocation (current `-O3` allocator is 4-register block-local only)

## Measured Internal Comparisons (Windows x64, 15 Interleaved Runs)

Against `-O0` on the same source, measured on an earlier version (`0f4d8ceb`):
- `scalar_kernel_200k`: **6.67×** faster (`6.846 ms -> 1.027 ms`).
- `sha256_1024x100` (`std::hash`): **3.05×** faster (`16.805 ms -> 5.513 ms`).
- Deterministic 2D BSP software renderer (240 frames, identical pixels): **2.25×** faster (`112.3 FPS -> 252.5 FPS`).
- Self-hosted compiler binary size: **-39.2%** (`3,341,824 B -> 2,031,104 B`).

These are internal Bag-Lang mode comparisons, not claims of superiority over GCC, LLVM, or Rust.
