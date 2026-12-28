# Bag-Lang developer documentation

For someone writing programs with the toolchain package. You do not need to read the compiler.

**Status of everything here:** an experimental research language. The toolchain is real and self-hosting, and the example programs in these pages are compiled and run by its tests. But **no language rule is accepted as stable**: the specification is accepted as experimental only, there is no compatibility promise, and a later version may change anything. Do not use it for production work.

| Read | For |
|---|---|
| [GETTING-STARTED.md](GETTING-STARTED.md) | **Start here:** first programs, modules, options |
| [INSTALL.md](INSTALL.md) | checking, unpacking and updating the package |
| [BUILD.md](BUILD.md) | the `bagc` command and all its options |
| [LANGUAGE.md](LANGUAGE.md) | the language, concisely |
| [FEATURES.md](FEATURES.md) | what is supported, experimental, proposed or absent |
| [EXAMPLES.md](EXAMPLES.md) | programs to copy from, each with its exact expected result |
| [RESOURCES-ERRORS.md](RESOURCES-ERRORS.md) | limits, traps, memory, host errors, exit statuses |
| [DIAGNOSTICS.md](DIAGNOSTICS.md) | every compiler error code, with a program that triggers it |
| [COMPOSITION.md](COMPOSITION.md) | how sources combine: modules, concatenation, and what libraries exist |
| [STDLIB.md](STDLIB.md) | the standard library, function by function |
| [OPTIMIZATION.md](OPTIMIZATION.md) | `-O0` to `-O3` |
| [TROUBLESHOOTING.md](TROUBLESHOOTING.md) | common problems, and how to report one |
