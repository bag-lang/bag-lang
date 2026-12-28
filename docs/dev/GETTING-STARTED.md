# Getting Started with Bag-Lang (v0.1.0-experimental)

**Status:** Experimental developer toolchain. No features are declared Stable.

## 1. Check Your Installation

After unpacking the archive (see [INSTALL.md](INSTALL.md)), verify the compiler works without administrator privileges:

```powershell
# Windows (PowerShell or cmd)
.\bin\bagc.cmd version
```

```bash
# Linux (POSIX sh)
./bin/bagc version
```

## 2. Hello World

Create `hello.bag`:

```bag run stdout="hello, bag-lang\n"
fn main() -> i64 {
    write_stdout("hello, bag-lang\n");
    return 0;
}
```

Compile and run:

```powershell
.\bin\bagc.cmd build hello.bag -o hello.exe
.\hello.exe
```

```bash
./bin/bagc build hello.bag -o hello
./hello
```

*(Note: standalone programs that write to stdout/stderr also emit a `return <N>` outcome line on stderr on normal exit, as documented in [RESOURCES-ERRORS.md](RESOURCES-ERRORS.md) §1.)*

## 3. Use the First-Party Standard Library (`lib/std/`)

Create `parse_demo.bag` (`let v = call() else _e { ... }` handles recoverable errors without a trailing semicolon after `}`):

```bag run
use std::bytes;
use std::num;

fn main() -> i64 {
    if !bytes::equal("42", "42") { return 2; }
    let v: i64 = num::parse_i64_dec("42") else _e { return 3; }
    if v == 42 { return 0; }
    return 1;
}
```

Compile (packaged `lib/` is searched automatically):

```bash
./bin/bagc build parse_demo.bag -o parse_demo
./parse_demo
```

## 4. Multi-File Modules

Create `math_util.bag`:
```bag module file=math_util.bag
pub fn triple(x: i64) -> i64 { return x * 3; }
```

Create `app.bag`:
```bag run file=app.bag
use math_util as mu;
fn main() -> i64 {
    if mu::triple(14) == 42 { return 0; }
    return 1;
}
```

Build (the entry file's directory and packaged `lib/` are searched automatically; pass `--module-path <dir>` for modules in another directory):
```bash
./bin/bagc build app.bag -o app
```

## 5. Profiles, Optimization, and Diagnostics

- **General profile** (lifts bounded 1 MiB source / 16 MiB heap / 1,000-call limits):
  `bagc build app.bag -o app --profile general`
- **Opt-in optimization** (`-O0` is default; `-O1`, `-O2`, `-O3` opt-in):
  `bagc build app.bag -o app -O3`
- **Explain a diagnostic code** (e.g. `T020`, `M005`, `P002`):
  `bagc explain T020`
- **Start the native language server** (for editors supporting LSP over stdio):
  `bagc lsp`

## 6. Next Reading

- [INSTALL.md](INSTALL.md) — Unpacking, checksum verification, PATH setup.
- [BUILD.md](BUILD.md) — Full CLI reference (profiles, capabilities, FFI, LSP).
- [LANGUAGE.md](LANGUAGE.md) — Language tour, ownership, errors.
- [STDLIB.md](STDLIB.md) — First-party standard library (13 modules, 209 decls).
- [OPTIMIZATION.md](OPTIMIZATION.md) — Opt-in `-O0..-O3` semantics and limits.
- [FEATURES.md](FEATURES.md) — Feature maturity and unsupported features.
- [TROUBLESHOOTING.md](TROUBLESHOOTING.md) — Common errors and bug reporting.
