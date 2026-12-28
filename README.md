# Bag-Lang

Bag-Lang is an experimental systems language with explicit ownership, bounded resources and typed errors. It is a language research project and makes no claim of novelty or superiority over existing languages.

**Experimental: do not use it for production work.** The language, its library and its C ABI can change in any version, and nothing here is formally proved. See [NOTICE.txt](NOTICE.txt) for what you may do with this source.

## What is here

| Folder | Contents |
|---|---|
| `selfhost/` | The compiler and the language server, both written in Bag-Lang. The compiler writes x86-64 Windows and Linux programs on its own, without a C compiler or linker. |
| `compiler/` | The C++20 compiler `bagc`, which starts the bootstrap. |
| `evaluator/` | A separate Python implementation used to check the compilers. |
| `lib/` | The standard library (`std/`), host services (`sys/`) and an older text module (`util/`). |
| `docs/` | The [developer guide](docs/dev/README.md), [specification](docs/specification/v0.1.0/INDEX.md), [standard library](docs/stdlib/README.md) and [language server](docs/lsp/README.md). |
| `examples/`, `conformance/`, `tests/` | Programs and test cases together with their expected results. |
| `tools/` | Build and test scripts. |

The project owner has accepted the specification as experimental only. The revised wording of one rule about modules (SPEC-12-001) still waits for that.

## Build and test

To build and test from source, you need Python 3.12 or later, CMake, and a C++20 and C11 compiler. The project is tested with GCC 15 on Ubuntu and with Zig 0.17.0 on Windows. With other compilers, such as Clang on Linux, only the C++ compiler's build and unit tests have been tried. Clang 23 with libstdc++ 16 could not build an earlier revision. The cause is fixed, but the fix has not been tried with that version. On Linux, run this from this folder:

```text
python3 tools/public/check_source.py --work ../bag-work --cc gcc
```

On Windows, `pwsh tools/ci/windows-toolchain.ps1 -Dest FOLDER` fetches the exact Zig, CMake and Ninja, and prints the folders to add to your `PATH`. After adding them, run:

```text
python tools/public/check_source.py --work ..\bag-work --cc "zig cc -mcpu=baseline"
```

This builds the C++ compiler, uses it to build the Bag-Lang compiler, and lets that compiler rebuild itself until the result stops changing. It then compares the result against the SHA-256 values of the released compilers in [PUBLIC-EXPORT.json](PUBLIC-EXPORT.json) before running the tests. Pass `--quick` if you only want the build and the comparison.

## Report a problem or contribute

If you find a bug, please open an issue in the repository where you got this source. Do not describe a security problem in a public issue; instead, use GitHub's private vulnerability reporting if the repository offers it, or ask in an issue for a private way to send the details. Code contributions are by invitation, so please ask first. Help is best effort.

## What is not here

This is a copy of selected files from a private development repository, without its history. `PUBLIC-EXPORT.json` records the exact revision along with the SHA-256 of every file.

- Some documents and code comments refer to records, issues and tools that are not public.
- `docs/spec/` holds the older design texts, one for each stage of the project, kept because the test cases cite them. Their status lines, such as "not implemented", describe the time they were written. The [specification](docs/specification/v0.1.0/INDEX.md) replaces them, except where it refers to them.
- The specification names a source revision and several records that are not public. It takes its keywords from one of them, with these meanings:

| Keyword | Meaning |
|---|---|
| MUST, REQUIRED | a requirement for every conforming implementation and valid program |
| PERMITTED, MAY | allowed behaviour, or an implementation's choice within stated bounds |
| IMPLEMENTATION-DEFINED | an implementation must document its behaviour and keep to it |
| UNSPECIFIED | one of a documented set of valid outcomes, never undefined behaviour |
| UNSUPPORTED | not part of this version; programs that use it must be rejected |
| REJECTED | a conforming compiler must refuse the program with a documented diagnostic |
| PROPOSED | drafted for the owner's review and not accepted by this word alone; [INDEX.md](docs/specification/v0.1.0/INDEX.md) gives the present status |
| INFORMATIVE | explanation that requires nothing |

- Some test cases are left out. `tests_left_out` in `PUBLIC-EXPORT.json` lists their folders, and the test runner reports those groups as `SKIP`, never as passed.
