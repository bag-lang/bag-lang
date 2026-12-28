# tools/b9: the native (C-independent) build path

B9 tooling (ADR-0025, PROPOSED). The compiler itself is Bag-Lang (`selfhost/src` + `selfhost/native` + `selfhost/drivers/native.bag`). These scripts only orchestrate it and check it: none of them compiles anything.

| Tool | What it does |
|---|---|
| `bagc_native.py build SRC -o OUT [--backend native\|c] [--target T] [--compiler EXE] [--profile bounded\|general] [--allocation-budget N] [--call-budget N]` | The build driver. `native` (the default) starts the native compiler alone, with an empty environment, feeding it the target and optional profile header plus source, and writes the executable and `OUT.manifest.json`. `c` runs `bagc build` (the B8 path, for seeding and comparison). Never falls back from one to the other. `bounded` is the default; `general` is experimental C-02. A test allocation budget is available only in general mode. |
| `audit_no_c.py static IMAGE...` | ELF: static, no interpreter or dynamic section, every `syscall` is read/write/mmap/munmap/exit_group. PE: bounded images import the existing six `KERNEL32.dll` functions; general images may also import `VirtualFree`. No process creation, library loading, or system-call instruction is permitted. |
| `audit_no_c.py dynamic COMPILER INPUT EXPECTED` | Linux: kernel tracepoints count zero execve/execveat/fork/vfork/clone/clone3 (with a positive control), and the compiler gives the same output in a mount namespace where `/usr` is an empty tmpfs (no C compiler, assembler, linker, loader or libc exists). Windows (A-03): the compiler runs alone, with an empty environment, in a new job object under the debug API; the job must count exactly 1 process (a `cmd.exe` positive control must count at least 2), the loaded modules must be exactly `ntdll`, `kernel32` and `KernelBase` from System32, and the output must be identical. A positive control sets `__COMPAT_LAYER` and must see `apphelp.dll`; `test_audit_environment.py` keeps this honest. |
| `bootstrap_native.py BAGC0 WORK --cc CC [--vs-c] [--report F]` | The B9-05 bootstrap: a seed by the B8 path, then `bagc-native2..4` each compiled by the previous native compiler; fixed point, cross-target identity, validated-IR identity, per-generation conformance with identical outcome tables, the B8 compiler's drivers built natively against `bagc0`, and the audit. |
| `native_mutants.py BAGC WORK` | Planted defects in `selfhost/native`; each must be killed by the `b9-*` groups; two controls must survive; argued-equivalent mutants are reported separately, never as kills. |
| `compare_hosts.py LINUX.tsv WINDOWS.tsv [--compiler EXE]` | Linux/Windows parity: identical outcome and exit status per input, and (with a compiler) every Windows executable byte-identical to its cross build on Linux. |
| `ir_coverage.py BAGC` | How many corpus programs with frozen outcomes contain each IR operation (docs/design/B9-IR-COVERAGE.md). |

Building the native compiler by hand:

```bash
tools/selfhost/build_selfhost.sh native native.bag            # assemble the source
bagc build native.bag -o bagc-native1 --cc gcc                 # seed (B8 C path, the only C step)
python3 tools/b9/bagc_native.py build native.bag -o bagc-native2 --compiler bagc-native1
python3 tools/b9/bagc_native.py build prog.bag -o prog --compiler bagc-native2 --target x86_64-windows
```

The conformance harness runs every corpus through the native compiler with `tools/b1/conformance.py --native-compiler EXE` (groups `b9-*`).
