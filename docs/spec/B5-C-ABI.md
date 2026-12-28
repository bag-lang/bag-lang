# B5-C-ABI: native C ABI and FFI contract (experimental `bagffi-0.1-a2`)

**Status: ACCEPTED — experimental scope only** (owner decision of 2026-12-01, recorded in A2-OWNER-ACCEPTANCE.md; reviewed candidate `campaign/v010/a2-integrated-candidate` @ `77cc70e9926dd716320f0b2ddea67180239796b9`, tree `fa545dd828a3521ef3479f78b62f57479d9e6ff8`). Previously PROPOSED (Campaign A2 experimental candidate).

Acceptance covers the experimental ABI `0x000100A2` as written here. It does **not** establish a stable ABI, unconditional production suitability, or approval to publish v0.1.0, and it changes no entry of `release/v0.1.0/DECISIONS.json`. The contract promises host preservation only inside the demonstrated and documented operating envelope (§9, §14); outside it, nothing is promised.

This document reconciles the Campaign A1 proposal (A1 report, ADR-0030, A1 decision packet) with the Campaign A2 contract amendments (A2 contract ledger, A2 native contract reconciliation) and the qualified implementation. Rules marked **[ABI-Dnn]** and **[D-x]** are owner-accepted experimental decisions. Any incompatible change requires a proposed and reviewed ABI version change (§12).

## 1. Scope

- **Targets [ABI-D01]:** `x86_64-windows` with the Microsoft x64 calling convention; `x86_64-linux` with the System V AMD64 psABI user-space convention (not the Linux system-call convention). No other architecture or OS target is in scope.
- **Directions:** C calls exported Bag-Lang functions (exports); Bag-Lang calls C functions (imports); a C function called by Bag-Lang may synchronously call exports on the same thread (callbacks, §9).
- **Artifacts [ABI-D11, ABI-D12]:** relocatable objects (ELF64 `ET_REL` / COFF AMD64) and qualified static archives (`.a` / `.lib`), linked by an explicitly selected platform linker and archiver. Ordinary standalone Bag-Lang executable generation remains C-independent and linker-free. No DLL or shared object is required in `bagffi-0.1-a2`.
- **Back end:** the B9 native back end (`selfhost/native/`). The hosted C back end implements the same observable contract as a secondary reference (§13); generated C never replaces B9 qualification.

## 2. Types at the boundary [ABI-D04]

| Bag-Lang | C | Passing | Bag → C | C → Bag |
|---|---|---|---|---|
| `i64` | `int64_t` | INTEGER, 8 bytes | as is | as is |
| `u64` | `uint64_t` | INTEGER | as is | as is |
| `u32`, `u16`, `u8` | `uint32_t`, `uint16_t`, `uint8_t` | INTEGER | zero-extended to 64 bits | upper bits ignored, zero-extended |
| `bool` | `_Bool` (`bool`) | INTEGER, 1 byte | 0 or 1 | low byte only; 0 → false, 1 → true, 2–255 → `BAG_E_INVALID_ARGUMENT` (exports) or `BAG_E_INVALID_FOREIGN_VALUE` (import return) |
| C-eligible record `R` (§3) | `struct R` (natural layout) | by value per target ABI | copied to caller-staged natural image, padding zero | copied field by field from natural image |
| `[]u8` | `const uint8_t *p, size_t n` (two arguments) | INTEGER, INTEGER | call-scoped borrow (§8) | validated (§8) |
| `[]mut u8` | `uint8_t *p, size_t n` | INTEGER, INTEGER | exclusive call-scoped borrow | validated, overlap-checked (§8) |

Unsupported types are rejected at the **source-type level** in the checker before lowering (not inferred from erased IR types):

- error types as parameters, return values (outside fallible `! E` status mapping), or record fields;
- `enum` types (must be rejected in the checker even though IR lowers enums to `u16`);
- `size` (general-profile extent type, rejected even though IR lowers `size` to `u64`);
- `own []T` owned buffers;
- slices `[]T` / `[]mut T` where `T != u8`;
- fixed arrays `[N]T` as parameters or returns;
- non-`extern "C"` records, or records containing any unsupported field (including nested);
- more than 12 Bag-Lang parameters;
- variadic functions, C++ ABI/exceptions, unions, bit-fields, packed C structs, floating-point/vector types, signed narrow C integers (`int8_t`/`int16_t`/`int32_t`), unrestricted raw pointers, function values.

Narrow C integers in registers: both platform conventions leave bits above the type's width unspecified. Bag-Lang adapters never rely on upper bits and always pass zero-extended values.

Imported aggregate results: staged in properly sized and aligned caller-owned stack storage (lifting A1's 256-byte shared `.bss` limit).

## 3. Records [ABI-D03]

The internal B9 struct layout (packed, abstract sizes, B8-CORE §4.3) is **not** public and does not change.

A record opts in to the C ABI explicitly via `extern "C" struct Name { ... }`. A record is **C-eligible** when:

- it is declared `extern "C" struct`;
- it has at least one field (no zero-size records);
- every field is a C-eligible fixed-width scalar of §2 (`i64`, `u64`, `u32`, `u16`, `u8`, `bool`) or an `extern "C" struct`.

Its public layout is the natural C layout of its fields in declaration order:

- each field at the next offset that is a multiple of its alignment (scalars: alignment = size; records: largest field alignment);
- size rounded up to the record's alignment; array stride = size;
- padding bytes written by Bag-Lang are zero; padding bytes read by Bag-Lang are ignored.

Marshalling copies leaf fields between packed B9 layout and natural C layout at every boundary crossing. Abstract heap accounting and ordinary `struct` layout are unchanged.

Example: `extern "C" struct packet_header { kind: u8, sequence: u32, flags: u16, payload_size: u64 }` is 24 bytes, alignment 8, offsets 0/4/8/16 in C; 15 packed bytes inside B9.

## 4. Calling conventions [ABI-D02]

Adapters are generated per foreign signature. Bag-Lang's private internal calling convention is preserved unchanged (ADR-0025 D4).

- **Windows x64 (Microsoft C ABI):** arguments in `rcx rdx r8 r9`, then 8-byte stack slots above a 32-byte shadow area; `rsp` 16-byte aligned at `call`; records of size 1, 2, 4 or 8 in one slot as an integer, all other sizes (including odd sizes 3, 5, 6, 7 and ≥ 12) as a pointer to a caller-made copy; record results of size 1, 2, 4, 8 in `rax`, all others through a hidden first-argument pointer returned in `rax`; callee preserves `rbx rbp rdi rsi rsp r12–r15 xmm6–xmm15`; DF clear.
- **Linux x86-64 (System V AMD64 psABI):** INTEGER arguments in `rdi rsi rdx rcx r8 r9`, then 8-byte stack eightbytes; records ≤ 16 bytes as one or two INTEGER eightbytes in consecutive registers if both fit, otherwise the whole record on the stack (later INTEGER arguments still use remaining registers); records > 16 bytes in memory on the stack; record results ≤ 8 bytes in `rax`, ≤ 16 in `rax:rdx`, larger through a hidden pointer in `rdi` returned in `rax`; callee preserves `rbx rbp rsp r12–r15`; DF clear. Adapters do not use the red zone.
- **SIMD / x87 / MXCSR:** B9 generated code and adapters emit zero SIMD, x87, or MXCSR instructions (verified by static object disassembly audit on every build), preserving Windows `xmm6–xmm15`, MXCSR control bits, and the x87 control word without extra save/restore overhead.
- **Unwind metadata:** Windows COFF objects emit `.pdata` / `.xdata` `UNWIND_INFO` entries covering every generated adapter, thunk, runtime helper, and B9 function so OS stack walkers and debuggers can unwind frames accurately. Linux ELF objects emit `.eh_frame` (CIE/FDE) and `.note.GNU-stack` (non-executable stack). Cross-language C++/SEH exception unwinding remains explicitly unsupported (§14).

## 5. Export forms [ABI-D08 — amended for A2]

- **Status form (default and sole supported production form in A2):**
  `int32_t <cname>(params..., <R> *out);`
  Returns an `int32_t` status code (§7). On `BAG_OK` (0), writes the result (with zeroed padding for records) to `*out`. On any non-zero status, `*out` is not modified.
  - `out` is validated on entry: a `NULL` `out` pointer returns `BAG_E_INVALID_ARGUMENT` (6) without invoking the Bag-Lang body.
  - All supported Bag-Lang traps and runtime resource failures unwind safely and return their status code without terminating the host process.
- **Direct form (unsupported in production A2):**
  Because a rigorous static trap-free eligibility condition is not established within A2, host-terminating direct exports are **not** part of the experimental production surface. Direct exports remain confined to the A1 research harness only.

## 6. Source declarations [ABI-D05 — provisional A2 syntax]

Campaign A2 uses the smallest coherent syntax over existing Bag-Lang keywords (`extern`, `as`, `struct`, `fn`, `pub`), introducing no new keywords or punctuators:

```bag
// Explicit opt-in C-compatible record layout [ABI-D03]
extern "C" struct PacketHeader {
    kind: u8,
    sequence: u32,
    flags: u16,
    payload_size: u64
}

// Foreign import (no body, ends with ';'); requires --allow foreign and import allowlist [ABI-D07]
extern "C" fn c_checksum(data: []u8) -> u64;
extern "C" fn bag_alias(x: i64) -> i64 as "c_real_symbol";

// Foreign export (has body); always status form in A2 [ABI-D08]
extern "C" fn header_size(h: PacketHeader) -> u64 {
    return h.payload_size;
}

extern "C" fn compute(a: i64, b: i64) -> i64 ! MyErr as "pkt_compute" {
    if b == 0 { fail MyErr.BAD; }
    return a / b;
}
```

Rules:
- Only `"C"` is accepted as the ABI string literal (other strings are rejected with `F001`).
- Optional `as "external_name"` sets the public C symbol name; when omitted, the Bag-Lang function name is used.
- `as "external_name"` must be a valid C identifier `[A-Za-z_][A-Za-z0-9_]*` of at most 512 bytes and must not collide with reserved runtime prefixes (`__bag_`, `bag_rt_`, `bagffi_`, `__imp_`) or library lifecycle symbols (`<lib>_init`, `<lib>_shutdown`, `<lib>_abi_version`, `<lib>_debug_state`, `<lib>_debug_inject_fault`) (`F002`).
- In module programs (`ADR-0023`), `pub extern "C" struct` and `pub extern "C" fn` are permitted; an exported function's external C symbol is still unmangled (explicit `as "name"` or its declared name).
- `main` may not be declared `extern "C"` (`F002`).

## 7. Status values [ABI-D08]

| Value | Name | Meaning | `*out` modified? | Runtime still usable? |
|---|---|---|---|---|
| 0 | `BAG_OK` | success | yes | yes |
| 1 | `BAG_E_RESOURCE` | host/runtime resource failure that the runtime can observe (address-space reservation failure, Windows commit failure, init/lazy-init failure, borrow-table exhaustion [D-B], general size overflow). On Linux, frame and bounded-heap commit failures are **not** observable and do not produce this status (§14, S5) | no | yes (or retry init) |
| 2 | `BAG_E_OVERFLOW` | arithmetic/cast/shift trap `OVERFLOW` | no | yes |
| 3 | `BAG_E_DIV_ZERO` | trap `DIV_ZERO` | no | yes |
| 4 | `BAG_E_BOUNDS` | trap `BOUNDS` | no | yes |
| 5 | `BAG_E_STACK_LIMIT` | call-depth or host-stack budget limit (`STACK_LIMIT`: bounded depth > 1,000, general depth > 16,384, callback depth > 128/1,024, or runtime host-stack floor reached; proposed D-A) | no | yes |
| 6 | `BAG_E_INVALID_ARGUMENT` | invalid C argument (`NULL` `out`, `NULL` buffer with `n > 0`, `n > INT64_MAX`, `ptr + n` wrap, mutable overlap including reentrant overlap, `_Bool` 2..255) | no | yes |
| 7 | `BAG_E_INVALID_FOREIGN_VALUE` | foreign C import returned an invalid value (e.g. `_Bool` 2..255) | no | yes |
| 8 | `BAG_E_LIFECYCLE` | invalid lifecycle transition (e.g. `<lib>_shutdown()` called while an export call is active) | no | yes |
| 9 | `BAG_E_CONCURRENT_ENTRY` | prohibited concurrent call from another OS thread while runtime is active | no | yes |
| 256 + n | language error | fallible export failed with error variant `n` (1..255). A general-profile heap mapping failure surfaces as `Alloc.EXHAUSTED`, a recoverable language error (257), not as 1 | no | yes |

## 8. Ownership and borrowed buffers [ABI-D06]

- No ownership crosses the boundary: `own []T` cannot appear in any foreign signature; nothing is freed across allocators.
- `[]u8` / `[]mut u8` are call-scoped borrows (ADR-0018 D9):
  - **C → Bag (exports):**
    - `n <= INT64_MAX` required, else `BAG_E_INVALID_ARGUMENT`;
    - `p == NULL` allowed iff `n == 0`, else `BAG_E_INVALID_ARGUMENT`;
    - unsigned address-range overflow `p + n < p` rejected with `BAG_E_INVALID_ARGUMENT`;
    - every `[]mut u8` argument is checked against every other buffer argument of the call AND against the runtime's active **reentrant borrow table** (recording all active outer borrows held by live Bag-Lang frames across callbacks) — if a C callback attempts to pass a buffer overlapping an active outer borrow as `[]mut u8` (or a `[]u8` overlapping an active outer `[]mut u8`), the adapter rejects it with `BAG_E_INVALID_ARGUMENT`.
    - **Output pointer `*out` [D-D, stricter rule]:** `[out, out + sizeof(R))` is treated as a mutable borrow and checked for non-overlap against (a) every buffer argument of the same call and (b) **every active entry of the library's borrow table**, including borrows held by outer activations across callbacks. Overlap is rejected with `BAG_E_INVALID_ARGUMENT` before the body runs. A callback therefore cannot write its result into a buffer an outer activation holds. Half-open ranges: adjacency is not overlap, and zero-length ranges never conflict. `*out` does not consume a borrow-table entry.
  - **Bag → C (imports):**
    - The foreign C function must not retain `p` after returning and must not write through `const uint8_t *`.
    - Foreign pointer accessibility/validity for non-null pointers remains a trusted C caller obligation (cannot be verified in x86-64 user space).
    - While an import executes, any byte slices passed to it are registered in the active borrow table so reentrant callbacks into exports are checked against them.
- **Borrow-table capacity [D-B].** Each library has one fixed table of **64 entries** in its own state (`<lib>_BORROW_CAPACITY`). It is an experimental implementation resource limit, not a language restriction.
  - One entry per buffer argument per active boundary crossing: every `[]u8` / `[]mut u8` argument of an import while its C call runs, and every buffer parameter of an export while its body runs, including empty buffers.
  - **Atomic reservation:** a crossing reserves room for all of its buffers with one check before entering any. A crossing that does not fit enters none, leaves the table unchanged and fails: an export returns `BAG_E_RESOURCE` (1) without running its body; an import makes the calling Bag-Lang function take its resource path, so the outermost export returns `BAG_E_RESOURCE`.
  - Entries are released when the import returns or the export body returns, whatever the status.
- **Scope of borrow tracking [S9].** Tracking is **per library** and covers exactly the lent sub-range `[p, p + n)`, not the backing allocation. Only the lent range is protected; other bytes of the same allocation are not. There is **no cross-library alias detection**: a buffer that library A holds as `[]mut u8` is not visible to library B's checks. Not lending a range to one library while another library holds an overlapping mutable borrow is a trusted-C obligation of the host.

## 9. Runtime embedding, lifecycle, traps and callbacks [ABI-D09, ABI-D10]

- **Per-library runtime isolation [ABI-D13]:** Every library is built with an explicit library prefix `<lib>` (default derived from output basename, valid C identifier). All global runtime symbols use `<lib>_`:
  - `int32_t <lib>_init(void);`
  - `int32_t <lib>_shutdown(void);`
  - `uint32_t <lib>_abi_version(void);`
  Internal runtime routines and `.bss` state are local (non-exported) symbols. Two or more independent Bag-Lang libraries coexist in one foreign process with zero symbol or state collisions.
- **Explicit lifecycle and lazy init [D-C].** Both are supported. **Explicit initialization is the documented primary path:** hosts should call `<lib>_init()` before the first export and check its status. Lazy initialization is a supported fallback.
  - `<lib>_init()` is idempotent; reserves frame and (in bounded profile) heap address space and commits initial frame slack. If any OS reservation or commit fails, partial allocations are rolled back cleanly and `<lib>_init()` returns `BAG_E_RESOURCE` (1), leaving the library uninitialized so a later retry can succeed.
  - `<lib>_shutdown()` releases all reserved/committed address space (`VirtualFree(..., MEM_RELEASE)` on Windows, `munmap` on Linux) and resets library state so `<lib>_init()` can reinitialize cleanly. If called while any export call is active (`active > 0`), it rejects with `BAG_E_LIFECYCLE` (8) without disturbing active calls. Calling `<lib>_shutdown()` when uninitialized is an idempotent no-op returning `BAG_OK` (0).
  - Shutdown after a failed init, and repeated init/shutdown cycles, are supported.
  - Any export called while the library is uninitialized performs lazy initialization. Lazy initialization runs after thread confinement is acquired and after argument validation, and before the body. If it fails, the export returns `BAG_E_RESOURCE` (1) without terminating the host and leaves the library uninitialized, so a later explicit or lazy init can retry.
- **Signal preservation (K3):** Embedded library initialization is separate from standalone process startup and NEVER modifies `SIGPIPE`, `SIGXFSZ`, or any other process-wide POSIX signal disposition.
- **Shadow-stack-correct trap recovery (K1) and per-frame owner cleanup (K8/F10):**
  - Embedded libraries use **structured trap-status unwinding**: every `call` returns through its own matching `ret` (1-to-1 on both hardware `rsp` and CET shadow stack `ssp`), with no non-local `rsp` reset.
  - On any trap or host resource failure, each unwinding Bag-Lang activation releases all live `own` slots and `own` temporaries owned by that activation (via `rt_free` — returning bounded blocks to free lists or unmapping general-profile allocations) and restores `ftop`, `depth`, and `rbx` before returning to its caller.
  - Inner callback traps unwind ONLY the inner callback's Bag-Lang activations and return a non-zero status to the immediate C caller; outer Bag-Lang activations and their owned allocations remain intact.
- **Thread confinement and fail-closed concurrency:**
  - A library instance is thread-confined (not thread-safe for concurrent execution). One thread at a time per library; same-thread reentry only. Unrestricted thread safety is not provided.
  - Entry acquires an atomic owner-thread lock keyed by OS thread ID. Same-thread reentrant callbacks increment `active`; a concurrent call from a different OS thread fails closed immediately with `BAG_E_CONCURRENT_ENTRY` (9) without corrupting runtime state.
  - **Ordering [S8]:** every export, `<lib>_init` and `<lib>_shutdown` acquires thread confinement **before** any lifecycle check, argument validation, borrow-table access or lazy initialization. Consequently `<lib>_shutdown()` from a different thread while an export is active returns `BAG_E_CONCURRENT_ENTRY` (9); a same-thread nested `<lib>_shutdown()` inside a callback returns `BAG_E_LIFECYCLE` (8). Both fail closed. `<lib>_abi_version()` is a constant and takes no lock.
  - **Thread identity:** Windows uses the OS thread id. Linux uses `SYS_gettid`, the current fail-closed mechanism; the TCB self pointer (`fs:[0]`) is not used because it is incorrect under raw `clone()` without `CLONE_SETTLS`. `SYS_gettid` costs a system call per outermost entry (measured ≈ 2.15 µs per scalar export on a mitigated physical Celeron N3060). Optimization is deferred to issue #223; no alternative identity mechanism is part of this contract.
- **Host-stack contract [D-A].** These limits bound the stack consumption that Bag-Lang controls (private frames, boundary adapters, import thunks and callback nesting). Exceeding any of them returns `BAG_E_STACK_LIMIT` (5) with full owner cleanup and CET-safe unwind:
  - **Private-call ceiling:** bounded profile depth 1,000; general profile 16,384 active calls per outermost entry (16,384 return addresses use 128 KiB of a 1 MiB CET shadow stack).
  - **Callback-depth caps:** 128 nested callback levels in the bounded profile, 1,024 in the general profile (`<lib>_CALLBACK_CAP_BOUNDED`, `<lib>_CALLBACK_CAP_GENERAL`).
  - **Host-stack budget:** at outermost entry the runtime sets `floor = max(rsp − budget, win_floor)`, where `budget` defaults to 320 KiB (327,680 bytes, `<lib>_DEFAULT_STACK_BUDGET`) and is configurable per library with `--stack-budget BYTES` (4,096..2,147,483,647), and `win_floor` is `TEB.DeallocationStack + 24 KiB` on Windows (no equivalent on Linux). Every nested callback entry and every private function prologue checks `rsp > floor`. The floor is relative to the outermost entry: an outermost entry is not refused because the host already used stack before calling it.
  - **Host obligations and platform limitations:** the bounded profile fits a 64 KiB thread. For the general profile, Windows adapts down to 64 KiB threads through `TEB.DeallocationStack`; on **Linux, threads smaller than about 512 KiB must either be enlarged or the library must be built with a matching `--stack-budget`** (for example `49152` for a 128 KiB thread), because Linux offers no dependency-free way to read a thread's stack bottom. Hosts whose callbacks place large stack objects across deep reentrant chains must enlarge the budget accordingly. The budget counts C callback stack use between Bag-Lang entries.
  - **Not protected:** unbounded stack use inside trusted foreign C code, thread stacks smaller than the configured budget on Linux, and OS-level stack failures outside this envelope. A host-stack overflow there terminates the host (`0xC00000FD` or `SIGSEGV`); it is not a recoverable status.
- **Callbacks [ABI-D10].** Callbacks are synchronous and on the same thread: a C function called by Bag-Lang may call exports of the same or another library before it returns. **Not supported:** retained callbacks (C keeping a way to re-enter after the import returns), asynchronous callbacks, callbacks from another thread (refused with `BAG_E_CONCURRENT_ENTRY`), function values, and exception propagation of any kind across the boundary (§14).
- **Profiles:** Both bounded profile and general profile are supported in embedded library mode, as qualified in Campaign A2 (A2.11, R4, G33 and the supplementary assurance campaign).

## 10. Effects and authorisation [ABI-D07]

- Foreign imports execute arbitrary native code outside Bag-Lang's memory safety, determinism, and capability guarantees.
- Compiling a program containing `extern "C" fn ...;` imports requires explicit build authorization (`--allow foreign`, else `F007`, plus an explicit symbol allowlist `--ffi-allow sym1,sym2,...` or manifest `allowed_imports`, else `F008`).
- Build manifests disclose `foreign_effects: true`, `determinism_preserved: false`, `capability_confinement_preserved: false`, authorized import symbols, foreign library inputs, and linker/archiver provenance.
- Authorization is build-time policy disclosure, NOT a runtime sandbox.
- Exports do not require `--allow foreign` (exporting pure Bag-Lang code does not grant foreign effects).
- Four different things, none of which implies the next:
  1. **Trusted foreign-code obligations** — what foreign C must do for the contract to hold (valid pointers and lengths, no retention of borrowed pointers, no writes through `const`, no cross-library aliasing of mutable borrows, no cross-thread or asynchronous re-entry, adequate thread stack). Bag-Lang cannot verify these in x86-64 user space; when C breaks them, behaviour is undefined.
  2. **Explicit authorization** — `--allow foreign` and the import allowlist decide which foreign symbols a build may reference. They are a build-time decision, not a runtime check on what those symbols do.
  3. **Provenance recording** — the manifest records the authorized symbols, foreign inputs and linker/archiver. It is evidence of how an artifact was built, not a guarantee about its behaviour.
  4. **Actual sandboxing** — **none.** Foreign code runs with the full privileges of the host process and can read or corrupt any Bag-Lang state.

## 11. Diagnostics (proposed F-series)

Authoritative registry: [diagnostics.tsv](../dev/diagnostics.tsv) (reconciled per R3-F03; accepted with this experimental contract).

| Code | Meaning |
|---|---|
| `F001` | Unsupported foreign ABI string (only `extern "C"` is supported) |
| `F002` | Invalid or reserved external C symbol name (`as "..."` empty, > 512 bytes, not `[A-Za-z_][A-Za-z0-9_]*`, `main`, reserved `__bag_`/`bag_rt_`/`bagffi_`/`__imp_` prefix, or library lifecycle collision `<lib>_init`/`<lib>_shutdown`/`<lib>_abi_version`/`<lib>_debug_state`/`<lib>_debug_inject_fault`) |
| `F003` | Duplicate external C symbol name within a program/library |
| `F004` | Type not eligible at C ABI boundary (non-`extern "C"` struct, `enum`, `size`, `own []T`, non-`u8` slice, or unsupported field/return/parameter type) |
| `F005` | Foreign `extern "C"` import cannot declare a Bag-Lang error type (`! E`) |
| `F006` | Foreign `extern "C"` function declares more than 12 parameters |
| `F007` | Foreign `extern "C"` import declaration without explicit `--allow foreign` |
| `F008` | Foreign `extern "C"` import symbol not in declared `--ffi-allow` allowlist |
| `F009` | Embedded library (`--library` / object emission) calls `read_stdin`, `write_stdout`, `write_stderr`, or disallowed host service primitives |

## 12. Symbols, headers and versioning [ABI-D13, ABI-D15]

- Public global symbols are strictly limited to declared `extern "C"` exports and `<lib>_init`, `<lib>_shutdown`, `<lib>_abi_version`. All internal Bag-Lang functions, adapters' internal helpers, and runtime routines are local.
- `<lib>_abi_version()` returns `0x000100A2` for this experimental Campaign A2 contract (`<lib>_ABI_VERSION`). Consumers must reject incompatible versions. The version is experimental and carries no stability promise. Any incompatible change to this contract requires a proposed and owner-reviewed version change.
- Generated C headers (`<lib>.h`) include fixed-width `<stdint.h>`/`<stdbool.h>`/`<stddef.h>`, status macros, `<lib>_ABI_VERSION`, the resource limits `<lib>_BORROW_CAPACITY` (64), `<lib>_CALLBACK_CAP_BOUNDED` (128), `<lib>_CALLBACK_CAP_GENERAL` (1,024) and `<lib>_DEFAULT_STACK_BUDGET` (327,680), lifecycle prototypes, C-eligible `struct` definitions with `_Static_assert` checks on `sizeof`, `_Alignof`, and `offsetof` for every field, export prototypes, target guards (`__x86_64__` / `_M_X64`), and ownership/lifetime/thread-confinement comments. Headers compile cleanly under MSVC (`/W4 /WX`), GCC (`-Wall -Wextra -Werror`), and Clang/Zig (`-Wall -Wextra -Werror`).

## 13. Reference semantics [ABI-D14]

- `bageval` never invokes native foreign code. Programs with `extern "C"` imports evaluate against an independent JSON foreign-call tape (`--ffi-tape FILE`) recording expected symbol, arguments, return value, buffer mutations, and nested callback events; any unexpected call or tape divergence is rejected deterministically. Without a tape, evaluating a program that executes a foreign import is rejected.
- **Reference-backend boundaries [D-F].** The hosted C backend (`compiler/src/emit_c.cpp`, bounded and general) emits library **C source** only (`bagc emit-c --library --lib-prefix P`); `bagc build --library` is rejected. Its output implements the same observable status-form exports, natural-layout structs and lifecycle functions as a secondary reference, and with `evaluator/bageval.py` + `evaluator/ffi_tape.py` forms the dual reference. The self-hosted C emitter (`selfhost/src/53-emit.bag`) remains the frozen B8 bounded standalone-C bootstrap reference and refuses foreign sources (`F007`/`P001`). The native B9 backend (`bagc-native --emit object --library`) is the only producer of FFI objects.

## 14. Operating envelope and documented limitations

The contract promises host preservation — every supported failure becomes a status and the host keeps running — **only** within the envelope demonstrated in Campaign A2 and stated in §§2–13. In particular:

- **Linux lazy memory commitment [S5].** On Linux the runtime reserves with `MAP_NORESERVE`, so frame and bounded-heap pages are committed by the kernel on first touch. A commit failure there is the kernel's (OOM kill or `SIGBUS`) and **cannot be converted into a recoverable Bag-Lang status**; the host may terminate. Reservation failures and general-profile mapping failures are reported (1 and 257 respectively). Host-check rows for commit failure are NOT APPLICABLE on Linux, not passes. On Windows, commit failures are observed and reported as `BAG_E_RESOURCE`.
- **Cross-library borrows [S9].** Not detected (§8).
- **Alignment [S6].** No pointer alignment check exists or is needed in the supported type set: buffers are `uint8_t`, and record arguments are copied with byte loads. Records are validated only for `_Bool` fields.
- **Sizes [S7].** At most 12 parameters per `extern "C"` function (`F006`). Records up to 5,120 bytes are demonstrated for import arguments and results; a record's size counts against the private frame like any local.
- **Exceptions.** Cross-language exception propagation is unsupported in both directions: no C++ or SEH exception may unwind through a Bag-Lang frame, and Bag-Lang traps never propagate as exceptions. Bag-Lang traps become status values (§7).
- **Callbacks.** Retained and asynchronous callbacks are unsupported (§9).
- **Host stack.** Only Bag-Lang-controlled stack use is bounded (§9, D-A).
- **Trusted C.** Everything in §10 item 1 is assumed, not checked.
- **Relocation assurance.** Qualification of FFI objects uses the independent relocation verifier (`tools/b5/reloc_verify/`) within its stated scope (see A2-OWNER-ACCEPTANCE.md §4 and S3-RELOC-VERIFIER.md). A verifier pass does not establish universal semantic or linked-program correctness.
