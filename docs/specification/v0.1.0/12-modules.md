# Chapter 12 — First-Class Modules

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Experimental` | **Owner Status:** `Pending` (ADR-0023 PROPOSED, #136)

## 12.1 Module Identity, Imports and Visibility

- **`[SPEC-12-001]` (Normative, Proposed):** A module path `a::b::c` resolves to the file `a/b/c.bag` in the first search root that holds a readable regular file of that name. The roots, in order: (1) the entry file's directory (for several files, the first file's); (2) the explicit roots in declaration order: `--module-path` directories (relative to the working directory), or the `module_path` of the selected `bag-project.json` target (relative to the manifest, which native `bag-lsp` may discover in an ancestor directory); (3) for installed `bagc` and native `bag-lsp` only, the `lib/` directory beside the installation's `bin/`. A candidate that exists but cannot be read is skipped. When no root holds the file, the result is M001. Raw elaboration adds no library root. Apart from a selected manifest, neither the working directory nor any ancestor directory adds a root. Symlinks and letter case follow docs/spec/MODULES.md §3.2; open editor buffers follow docs/lsp/CLI-AND-PROJECT-CONTEXT.md. Composing the host-service prelude (`lib/sys`, `--allow`) is a separate step.
- **`[SPEC-12-002]` (Normative, Proposed):** `use path::mod;` binds `mod` as the local qualifier; `use path::mod as alias;` binds `alias`. Imported items are referenced via qualified names `alias::item`.
- **`[SPEC-12-003]` (Normative, Proposed):** Items without `pub` are module-private. Accessing a non-`pub` item across a module boundary is REJECTED (`M005`). Duplicate imports, missing modules, duplicate top-level declarations, invalid entry points, and cyclic imports are REJECTED deterministically (`M001`–`M008`).

## 12.2 Whole-Program Elaboration and Limits

- **`[SPEC-12-004]` (Normative, Proposed):** v0.1.0 implements modules via **whole-program depth-first post-order source elaboration** (`bagc-modules`) producing a single flat program consumed by the compiler backend. **Separate compilation and incremental compilation are NOT implemented.**
- **`[SPEC-12-005]` (Normative, Proposed):** **IMPLEMENTATION-DEFINED LIMIT:** The module elaborator enforces a `4,096`-module cap (`M009`, `selfhost/modules/70-modules.bag:L650`). This is an implementation resource limit, not a permanent abstract-language ceiling.

## 12.3 Internal Mangling vs External Symbol Identity

- **`[SPEC-12-006]` (Normative, Proposed):** Internal module name mangling (`main__x`, `a__b__x`) used during flattening is an **implementation detail** to avoid collisions and is NOT a stable language or ABI contract.
- **`[SPEC-12-007]` (Normative, Proposed):** Externally visible C ABI exports declared with `pub extern "C" fn` / `as "cname"` (Chapter 13) emit their exact unmangled C symbol name rather than internal module mangling.
