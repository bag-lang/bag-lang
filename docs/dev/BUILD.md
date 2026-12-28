# Bag-Lang Compiler CLI Reference (`bagc`)

**Status:** Experimental (`0.1.0-experimental`).

## Subcommands

```text
bagc build [OPTIONS] FILE...
bagc check [OPTIONS] FILE...
bagc explain CODE
bagc version
bagc lsp
```

- `bagc build`: Compile a single file (which may `use` modules) or concatenated files to a native executable, relocatable object, or C header.
- `bagc check`: Lex, parse, elaborate, and type-check without emitting an output image.
- `bagc explain CODE`: Print the diagnostic description for `CODE` (e.g., `T020`, `M005`, `P002`, `F001`).
- `bagc version` (or `bagc --version`): Print package version, source revision, and compiler SHA-256.
- `bagc lsp`: Start the native language server (`bag-lsp`) over JSON-RPC stdio. Takes **no CLI arguments**; configure options (`profile`, `project`, `target`, `allowFiles`) via LSP `initialize.params.initializationOptions`.

## Options (`build` / `check`)

| Flag | Applies To | Description |
|---|---|---|
| `-o OUT` | `build` | Output executable, object, or header path. |
| `--target x86_64-windows\|x86_64-linux` | `build`, `check` | Target triple (default: current host). |
| `--profile bounded\|general` | `build`, `check` | Target resource profile (default: `bounded`). |
| `--allocation-budget N` | `build`, `check` | General profile only: live heap byte budget (`0..INT64_MAX`). |
| `--call-budget N` | `build`, `check` | General profile only: active call limit (`0..2147483647`). |
| `--allow S` | `build`, `check` | Comma-separated capabilities: `none`, `files`, `clock`, `console`, `window`, `foreign`. |
| `--module-path D` | `build`, `check` | Repeatable module search directory (`lib/` searched last automatically). |
| `--manifest` | `build` | Write `OUT.manifest.json` alongside output. |
| `-O 0\|1\|2\|3` or `-O0..-O3` | `build` | Opt-in optimization level (default: `0`). See [OPTIMIZATION.md](OPTIMIZATION.md). |
| `--emit exe\|object\|header` | `build` | Output format (default: `exe`; experimental C ABI `0x000100A2`). |
| `--library` | `build` | Emit an embeddable C library (`--emit object\|header`, requires `--lib-prefix`). |
| `--lib-prefix P` | `build` | C symbol prefix for `--library` (C ident <= 64 bytes, not `__imp_*`). |
| `--ffi-allow NAMES` | `build`, `check` | Allow-listed imported C symbol names (requires `--allow foreign`). |
| `--stack-budget N` | `build` | Embedded library host-stack byte budget (`4096..2147483647`, default `327680`). |

## Exit Statuses

- `0`: Success.
- `1`: Source rejected (diagnostic printed).
- `2`: Invalid CLI usage or unsupported flag.
- `4`: Host or compiler resource exhausted.
- `5`: Internal compiler or optimizer verification failure.

## Prerequisites

- **Normal compilation & LSP:** None (standalone native x86-64 binaries; PowerShell 5.1+ on Windows, POSIX `sh` on Linux).
- **Optional C ABI linking (`bin/bag-ffi-link.py`):** Python 3.12+ and platform C compiler/linker.
- **Building Bag-Lang itself from source:** Git, CMake, C++20 compiler (Zig/GCC), Python 3.12+.

## Installed module search

Installed bagc and native bag-lsp search the entry directory, then explicit roots in declaration order, then the installation's lib/ directory. The first readable candidate wins. Exhaustion gives M001. Raw elaboration has no implicit library. Neither working directory nor repository ancestry supplies a default.

Use a module target in bag-project.json to configure native editor roots (module_path, relative to the manifest). For the packaged command, pass the same entry and repeat --module-path with the corresponding directories. Standalone editor sessions have no extra roots. The command's --manifest writes build metadata. It does not load bag-project.json. Keep bin/ and lib/ together when moving an installation. The packaged server reads its image location using GetModuleFileNameW or /proc/self/exe through a single trusted native import. Raw builds omit that import. Host-service prelude composition is separate.

The Linux launcher requires readlink -f. The x86-64 Linux server reads the executable symlink directly via the kernel and needs procfs for the fallback. A module target can configure at most 62 explicit roots within the manifest storage limits. Two slots are reserved for entry and installation.
