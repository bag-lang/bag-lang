# Chapter 14 — Host Effects and Capabilities

**Specification Version:** `0.1.0-experimental` | **Maturity:** `Experimental` | **Owner Status:** `Accepted as experimental only` (ADR-0027 PROPOSED; ADR-0028 adopted as experimental)

## 14.1 Capability Authorization Model

- **`[SPEC-14-001]` (Normative, Proposed):** Standalone executables have ambient access to `read_stdin`, `write_stdout`, and `write_stderr` (disallowed in `--library` mode with `F009`). All other host services are denied by default (`--allow none`) and MUST be explicitly enabled at compile time via `--allow <list>`:
  - `files` (bit `1`): `sys_file_size`, `sys_file_read`, `sys_file_write` (`lib/sys/files.bag`, `std::fs`).
  - `clock` (bit `2`): `sys_clock_ns`, `sys_sleep_until_ns` (`lib/sys/clock.bag`, `std::time`).
  - `console` (bit `4`): `sys_console_raw`, `sys_console_poll` (`lib/sys/console.bag`).
  - `window` (bit `8`): `sys_window_open`, `sys_window_present`, `sys_window_poll`, `sys_window_close` (`lib/sys/window.bag`).
  - `foreign` (bit `16`): `extern "C" fn` imports (requires `--emit object|header` and `--ffi-allow`).
  Calling a primitive whose capability was not granted is REJECTED at compile time with `T028`.

## 14.2 No-C Native Boundary and Typed Results

- **`[SPEC-14-002]` (Normative, Proposed):** Standalone native executables communicate directly with OS kernel/system APIs (Linux x86-64 syscalls; Windows `KERNEL32.dll`, plus `USER32.dll`/`GDI32.dll` only when `window` is enabled) without requiring a C compiler, libc, or external linker. Only `--emit object` C ABI interop invokes an external linker.
- **`[SPEC-14-003]` (Normative, Proposed):** Host service wrappers in `lib/sys/` return typed `error Sys { NOT_FOUND=1 .. IO=9 }` results. In the independent evaluator (`bageval.py`), host service calls execute deterministically against a recorded host tape.

## 14.3 Security Boundary Disclosure (Non-Sandbox)

- **`[SPEC-14-004]` (Normative, Proposed):** **Capability authorization is NOT an operating-system security sandbox.**
  - Granting `--allow files` confers **coarse process-level filesystem authority** under the OS user's permissions.
  - Project manifest path containment in `bagc-modules` and `bag-lsp` is **lexical only** under trusted-workspace assumptions; symlinks, NTFS junctions, and hard links are NOT sandboxed (`A6-P3-FILESYSTEM-SECURITY.md`).
  - Smaller binaries or fewer emitted imports/syscalls do NOT imply stronger OS isolation guarantees.
- **`[SPEC-14-005]` (Normative, Proposed):** General raw pointers, arbitrary syscalls, dynamic library loading (`dlopen`/`LoadLibrary`), networking, and subprocess execution are UNSUPPORTED in v0.1.0.
