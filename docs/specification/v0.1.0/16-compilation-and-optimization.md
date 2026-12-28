# Chapter 16 — Compilation, Optimization and Native LSP

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Experimental` | **Owner Status:** `Accepted as experimental only` (ADR-0025, ADR-0029 PROPOSED, #148)

## 16.1 Compiler CLI Contract

- **`[SPEC-16-001]` (Normative, Proposed):** The packaged developer CLI (`bagc` on Linux; `bagc.cmd`/`bagc.ps1` on Windows) provides exact subcommands:
  - `bagc build [-o <out>] [--target x86_64-linux|x86_64-windows] [--profile bounded|general] [--allocation-budget N] [--call-budget N] [--allow S] [--emit exe|object|header] [--library --lib-prefix P [--stack-budget N]] [--ffi-allow NAMES] [--module-path D]... [--manifest] [-O 0|1|2|3 | -O0..-O3] <src.bag>...`
  - `bagc check [same analysis/profile/allow/module-path options] <src.bag>...`
  - `bagc explain <CODE>`
  - `bagc version` / `bagc --version`
  - `bagc lsp` *(takes no CLI arguments; configured via LSP `initializationOptions`)*
- **`[SPEC-16-002]` (Normative, Proposed):** Contractual CLI exit codes are: `0` (success), `1` (source diagnostic), `2` (CLI usage error), `4` (host/compiler resource exhaustion), `5` (internal compiler/optimizer verification failure).

## 16.2 Optimization-Mode Hierarchy

- **`[SPEC-16-003]` (Normative, Proposed):** Historical unoptimized mode **`-O0` is the default**. Optimization is strictly opt-in:
  - `-O0` (default, `optimize none`, mask `0`): Unoptimized historical native compilation.
  - `-O1` (`optimize reach`, mask `1`): Whole-program reachability, dead-function and unused-literal elimination.
  - `-O2` (`optimize scalar`, mask `63`): O1 + effect-aware scalar & CFG optimization (`constfold=2, prop=4, cse=8, dce=16, cfg=32`) with mandatory post-transform IR validation.
  - `-O3` (`optimize backend`, mask `2047`): O2 + dead/register-only temporary frame compaction (`64`), 4-register block-local scalar allocation (`r9, r10, r11, r8`, `128`), spill/reload & clobber handling, immediate instruction selection (`256`), compare-and-branch fusion (`512`), native peepholes (`1024`), and independent backend-plan verification.
- **`[SPEC-16-004]` (Normative, Proposed):** All optimization levels MUST preserve `-O0` observable semantics, checked arithmetic, bounds checks, ownership cleanup, allocation failure, host effects, trap ordering, logical call budget (`bss_depth`), and native ABI `0x000100A2`.
- **`[SPEC-16-005]` (Normative, Proposed — Deferred Passes & Scope):** The `-O3` allocator is a **4-register block-local scalar allocator**, NOT a general global register allocator. Runtime-unit pruning (`A8-P3-G01`), proof-carrying bounds-check elimination (`A8-P3-G02`), and small-function inlining (`A8-P3-G03`) are **DEFERRED** and MUST NOT be advertised as implemented.

## 16.3 Native Language Server (`bag-lsp`) Contract

- **`[SPEC-16-006]` (Normative, Proposed — Experimental):** Packaged `bag-lsp` (`serverInfo: {"name":"bag-lsp-native","version":"0.1.0"}`) communicates via JSON-RPC 2.0 over stdio, negotiates `"utf-16"` (default) or `"utf-8"` position encoding, accepts `initializationOptions` (`profile`, `project`, `target`, `allowFiles`, `qualification`), and advertises:
  - `textDocumentSync` (`openClose`, full change `1`, `save`), `workspace/didChangeWatchedFiles`
  - `textDocument/publishDiagnostics` (`source: "bagc"`, `BAGLSP0001` on analysis failure)
  - `textDocument/documentSymbol`, `textDocument/definition`, `textDocument/hover`
  - Extension `baglang/context` (`bagc-intelligence-v1`)
  - Qualification-only (gated on `qualification: true`): `$/bag/snapshotStats`, `$/bag/semanticRecords`
  Unimplemented methods (completion, references, rename, formatting, code actions, semantic tokens, workspace symbols, signature help, inlay hints, cancellation) are NOT advertised and return `-32601 Method not found`. Warm project snapshot freshness verifies constituent disk files by full-content hashing (a finite fingerprint, NOT a mathematical proof of arbitrary content equality; `OD-TC-07`). Hosted C++ `bagc lsp` remains an active fallback oracle.
