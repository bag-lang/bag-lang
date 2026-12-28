# Bag-Lang Compiler Intelligence CLI and Project Context (`LSP-S1`)

**Status:** Experimental developer-tooling infrastructure (Supplements S1 & S2).  
**Scope:** Non-normative tooling interface built on top of `bagc`'s authoritative C++20 front end (`Lexer`, `Parser`, `Checker`, `Ownership`). It does not alter Bag-Lang language semantics or replace ADR-0023's open module-system design.

---

## 1. Design Principles

1. **Single Authoritative Front End:** Both the CLI intelligence subcommands (`bagc analyze`, `bagc symbols`, `bagc definition`, `bagc hover`, `bagc context`) and the stdio Language Server (`bagc lsp`) call the same in-process C++20 analysis library (`compiler/src/analysis.cpp` and `compiler/src/project.cpp`). No second parser, lexer, type checker, or name resolver is introduced: the checker records each binding where it resolves the name. (Until the mesh, this sentence was wrong about name resolution: `analysis.cpp` walked the AST with its own scopes.)
2. **Reversible Source Composition:** Legacy project targets compose ordered `.bag` source files plus any enabled `lib/sys/*.bag` host-service libraries. Module targets elaborate their `use` graph into the same flat Bag-Lang program representation used by the ordinary compiler backends. `bag::ComposedContext` and the elaborator's source map retain original-file locations, SHA-256 digests, and unsaved buffer overrides, mapping analysis results back to 1-based `(line, byte_column)` and 0-based LSP `(line, utf16_character)` coordinates.
3. **Machine-Readable JSON Output:** Every CLI intelligence subcommand writes strictly valid RFC 8259 JSON to `stdout` and never writes non-JSON text to `stdout`. Human-readable errors are written only to `stderr`.

---

## 2. CLI Commands (`Supplement S1`)

### 2.1 `bagc analyze`

```text
bagc analyze [--json] [CONTEXT_FLAGS] [FILE]
```

Runs lexical analysis, recovery-capable parsing, type checking, and B3-02 ownership checking on `FILE` (or the selected project target), outputting:
- `schema_version`: `"bagc-intelligence-v1"`
- `command`: `"analyze"`
- `ok`: `true` if the compilation context was loaded and analyzed
- `status`: `"ok"` if zero compiler diagnostics were emitted, `"diagnostics"` otherwise
- `phase_reached`: `"context" | "lex" | "parse" | "check" | "ownership"`
- `syntax_complete`: `true` if lexing and parsing succeeded for every item
- `semantic_complete`: `true` if the checker and ownership succeeded too, so the tables below are whole
- `context`: full `ComposedContext` metadata (project root, target, profile, entrypoint, `sources` segments, SHA-256 digests)
- `diagnostics`: array of compiler diagnostics mapped to their original source files
- `symbols`: hierarchical document symbols (`function`, `struct`, `enum`, `error`, plus nested `field`, `enum_variant`, `error_variant`, `parameter`, `variable`, `loop_variable`, `error_binding`)
- `declarations`: flat table of resolved declarations in scope
- `references`: resolved symbol references (`call`, `var_read`, `var_write`, `var_drop`, `type_ref`, `struct_lit`, `field_init`, `field_access`, `variant_ref`, `error_ref`) with inline `target` declaration metadata and expression `resolved_type`

By default, when `FILE` is provided, `symbols`, `declarations`, and `references` are filtered to `FILE` while inline `target` objects on references always include cross-file provenance. Pass `--all-files` to emit symbols, declarations, and references for all segments in the composed context.

### 2.2 `bagc symbols`

```text
bagc symbols [--json] [CONTEXT_FLAGS] [FILE]
```

Outputs the hierarchical `symbols` table and `diagnostics` for `FILE` (or all segments with `--all-files`).

### 2.3 `bagc definition`

```text
bagc definition [--json] [CONTEXT_FLAGS] FILE --line N --column N [--zero-based]
```

Resolves the symbol reference or declaration at `(line, column)` in `FILE` and returns:
- `found`: boolean
- `query`: query coordinates (`file`, `line`, `column`, `lsp_position`, `role`: `"reference" | "declaration" | "none"`, `symbol`)
- `definition`: full `SymbolInfo` of the resolved declaration, including its original file path, signature, type, and exact `range` / `selection_range`
- `definitions`: array form of non-builtin resolved declaration(s)

### 2.4 `bagc hover`

```text
bagc hover [--json] [CONTEXT_FLAGS] FILE --line N --column N [--zero-based]
```

Returns `found`, `query`, and `hover` (`name`, `kind`, `type`, `signature`, `markdown`, `range`) for the symbol or expression at `(line, column)` in `FILE`.

### 2.5 `bagc context`

```text
bagc context [--json] [CONTEXT_FLAGS] [FILE]
```

Outputs the resolved `ComposedContext` descriptor without running semantic analysis, allowing external tools to inspect target selection, ordered source segments, SHA-256 digests, and byte/line mappings.

### 2.6 `bagc lsp`

```text
bagc lsp [--project MANIFEST|auto] [--target NAME] [--allow S]
```

Starts the JSON-RPC 2.0 Language Server over `stdin`/`stdout` (`Content-Length` framing), supporting:
- `initialize`, `initialized`, `shutdown`, `exit`
- `textDocument/didOpen`, `textDocument/didChange` (full sync is advertised; a ranged edit is applied if a client sends one; an older version is ignored), `textDocument/didSave`, `textDocument/didClose`
- `textDocument/publishDiagnostics`
- `textDocument/documentSymbol`
- `textDocument/definition`
- `textDocument/hover`
- `baglang/context`

---

## 3. Position Encoding & Error Behaviour

### 3.1 Position Encodings

Every serialized location and range includes both Bag-Lang native coordinates and LSP coordinates:
1. **CLI / Compiler Native (`start`, `end`):**
   - `line`: **1-based** line number (lines separated by LF `0x0A`, per B1-CORE §2.8).
   - `column`: **1-based** byte column offset within the line.
   - `byte_start` / `byte_end`: **0-based** byte offsets within the original file.
2. **LSP (`lsp_range.start`, `lsp_range.end`):**
   - `line`: **0-based** line number.
   - `character`: **0-based** UTF-16 code unit offset within the line (matching `"positionEncoding": "utf-16"`).
   - Pass `--zero-based` to `bagc definition` or `bagc hover` to query using 0-based `(line, utf16_character)` coordinates directly from the CLI.

### 3.2 Exit Codes and Error Reporting

| Exit Code | Meaning | `stdout` | `stderr` |
|---|---|---|---|
| `0` | Query executed cleanly (check `.status` or `.diagnostics` for source errors) | Valid JSON response | Empty |
| `1` | Context/file load error, or `--fail-on-error` with compiler diagnostics | Valid JSON response with `.error` or `.diagnostics` | Human-readable error |
| `2` | Invalid CLI flag syntax | Empty | Usage / flag diagnostic |

---

## 4. Project Context Manifest (`Supplement S2` — `bag-project.json`)

Multi-file composed programs are described by an optional `bag-project.json` manifest (schema `"bag-project-v1"`). When `bagc analyze`, `bagc symbols`, `bagc definition`, `bagc hover`, `bagc context`, or `bagc lsp` is invoked on a `.bag` file without `--project`, it searches the file's directory and ancestor directories for `bag-project.json` and automatically selects the target containing that file.

### 4.1 Schema Example (`selfhost/bag-project.json`)

```json
{
  "schema": "bag-project-v1",
  "name": "bagc-selfhost",
  "profile": "b8-core",
  "default_target": "native",
  "targets": [
    {
      "name": "native",
      "entrypoint": "drivers/native.bag",
      "require_main": true,
      "allow": [],
      "sources": [
        "src/10-lex.bag",
        "src/20-ast.bag",
        "...": "...",
        "drivers/native.bag"
      ]
    }
  ]
}
```

### 4.2 Context & Unsaved-Buffer Flags

- `--project MANIFEST|auto|none`: Explicitly specify a `bag-project.json` path, auto-discover (`auto`, the default), or disable manifest lookup (`none`).
- `--target NAME`: Select a named target from `bag-project.json`.
- `--source FILE` (repeatable): Compose explicit ordered source files without a manifest.
- `--allow S`: Enable comma-separated host services (`files`, `clock`, `console`, `window`) and automatically append `lib/sys/00-sys.bag` plus each service's `lib/sys/<service>.bag` segment.
- `--override TARGET_FILE=BUFFER_PATH` (repeatable): Substitute the contents of `BUFFER_PATH` for `TARGET_FILE` in the composed program without modifying `TARGET_FILE` on disk.
- `--stdin-file TARGET_FILE`: Substitute `stdin` bytes for `TARGET_FILE` in the composed program.
- `--no-main` / `--require-main`: Explicitly disable or enable the `T009` (`missing main function`) requirement. Without either, a lone file with no manifest and no `main` is a component and gets every check except `T009`.
- `--mode syntax|program`: `syntax` stops after the parser (no checker diagnostics, references or locals); `program`, the default, runs everything.

A manifest's sources may not leave its root, by `..` or by a link: that is reported as a context error. A manifest found by searching upward only speaks for the files it lists; any other file is analysed alone.

### 4.3 Module Targets and Search Paths

A target may use `"entry"` and `"module_path"` instead of `"sources"`. The entry is the root source file; each module path is searched in order after the entry file's directory. These paths are relative to the manifest root and must stay inside it. The module elaborator resolves and loads the module graph, then lowers it to the ordinary flat source representation. C++, hosted C, and native compilation therefore share the same elaborated program rather than implementing module semantics separately.

```json
{
  "name": "application",
  "entry": "main.bag",
  "module_path": ["platform", "src"],
  "require_main": true,
  "allow": ["files", "clock", "window"]
}
```

For ad hoc analysis, `--module-path DIR` is repeatable on `analyze`, `symbols`, `definition`, `hover`, and `lsp`; paths are interpreted from the process working directory. The hosted `bagc lsp` uses the same manifest, elaborator, source map, and unsaved-document buffers as the CLI analysis commands. It supports diagnostics, document symbols, definition, and hover on module programs. If an incomplete edit makes module elaboration fail, the hosted server publishes mapped diagnostics but currently suppresses navigation until the module graph elaborates again. The historical native Bag-Lang N1 server did not elaborate modules; the current packaged native `bag-lsp` (RA-03) does elaborate modules using the installed search rules below, while full hosted-LSP navigation parity remains tracked separately.

## Installed module search (RA-03)

Installed bagc and native bag-lsp search the entry directory, then explicit roots in declaration order, then the installation's lib/ directory. The first readable candidate wins. Exhaustion gives M001. Raw elaboration has no implicit library. Neither working directory nor repository ancestry supplies a default.

Use a module target in bag-project.json to configure native editor roots (module_path, relative to the manifest). For the packaged command, pass the same entry and repeat --module-path with the corresponding directories. Standalone editor sessions have no extra roots. The command's --manifest writes build metadata. It does not load bag-project.json. Keep bin/ and lib/ together when moving an installation. The packaged server reads its image location using GetModuleFileNameW or /proc/self/exe through a single trusted native import. Raw builds omit that import. Host-service prelude composition is separate.
