#!/usr/bin/env python3
"""B9-04: the no-C-compiler audit of the native path (ADR-0025 D6).

Log grepping proves nothing, so this checks the executables and the processes:

  audit_no_c.py static IMAGE...
      ELF: a static executable, no PT_INTERP and no PT_DYNAMIC (no dynamic
      loader, no shared library such as libc), and every `syscall`
      instruction in the text is read (0), write (1), mmap (9), munmap (11), rt_sigaction
      (13, B-01: SIG_IGN only) or exit_group (231): no fork, vfork, clone or execve, so the program cannot start
      another program. The text is disassembled with objdump (linear sweep:
      the text holds no data; read-only data starts at the runtime's first
      message).
      PE: the import table names exactly KERNEL32.dll GetStdHandle, WriteFile,
      ReadFile, ExitProcess, VirtualAlloc and GetLastError; a general-profile
      image may additionally import VirtualFree: no CreateProcess,
      no LoadLibrary or GetProcAddress (nothing else can be resolved), and
      the text has no `syscall` instruction (when objdump is available).

  audit_no_c.py dynamic COMPILER INPUT EXPECTED  (Linux)
      1. Kernel tracepoints (perf stat, inherited by children): the compiler
         run on INPUT makes no execve, execveat, fork, vfork, clone or clone3
         call. A positive control (/bin/sh starting /bin/true) must count at
         least one, or the check is NOT RUN, never PASS.
      2. A mount namespace in which /usr (every C compiler, assembler,
         linker, the dynamic loader and libc) is replaced by an empty tmpfs:
         the compiler still writes EXPECTED, byte for byte.

  audit_no_c.py dynamic COMPILER INPUT EXPECTED  (Windows; A-03)
      The compiler runs as the only member of a new job object, under the
      Win32 debug API (DEBUG_ONLY_THIS_PROCESS), detached from any console.
      1. The job's accounting counts every process ever associated with it,
         children included: it must be exactly 1, the compiler. A positive
         control (cmd.exe starting cmd.exe) must count at least 2, or the
         check is NOT RUN, never PASS.
      2. Every module the loader maps (LOAD_DLL debug events) is recorded;
         the set must be exactly ntdll.dll, kernel32.dll and KernelBase.dll
         from the Windows system directory (the image imports only
         KERNEL32.dll): a C runtime (msvcrt, ucrtbase, vcruntime), a toolchain
         or any other module is a FAIL. The compiler's output must equal
         EXPECTED, byte for byte.

Prints PASS / FAIL / NOT RUN per check; exit 0 iff no check failed (NOT RUN is
reported, and the caller decides whether a NOT RUN is acceptable).
"""
import ntpath, os, pathlib, re, shutil, struct, subprocess, sys, tempfile

# B-01: rt_sigaction (13) sets SIGPIPE and SIGXFSZ to SIG_IGN (B8-CORE §7.5: a host write failure
# is exit 4), in every program since W5 (D-18); it installs no handler, so no code runs on a signal.
ALLOWED_SYSCALLS = {0: "read", 1: "write", 9: "mmap", 11: "munmap", 13: "rt_sigaction", 231: "exit_group"}
ALLOWED_IMPORTS = {"KERNEL32.dll": {"GetStdHandle", "WriteFile", "ReadFile", "ExitProcess", "VirtualAlloc", "GetLastError"}}
# B-03 (B8-CORE §4.9, ADR-0028 D7): what each allowed host service adds, and nothing else.
# A program that allows no service must audit exactly against the sets above.
SERVICE_SYSCALLS = {"files": {2: "open", 3: "close", 4: "stat", 5: "fstat", 8: "lseek"},  # fstat: W5, D-09/D-30
                    "clock": {228: "clock_gettime", 230: "clock_nanosleep"},
                    "console": {7: "poll", 16: "ioctl"},
                    "window": {2: "open", 3: "close", 7: "poll", 41: "socket", 42: "connect",
                               55: "getsockopt", 107: "geteuid"}}  # B-05/#117: X11 and abstract-peer check
SERVICE_IMPORTS = {"files": {"CreateFileW", "CloseHandle", "SetFilePointerEx", "GetFileAttributesExW",
                             "GetFileAttributesW", "MultiByteToWideChar", "GetFullPathNameW"},  # GetFullPathNameW: W5, D-40
                   "clock": {"QueryPerformanceCounter", "QueryPerformanceFrequency", "Sleep"},
                   "console": {"GetConsoleMode", "SetConsoleMode", "GetNumberOfConsoleInputEvents",
                               "ReadConsoleInputW", "GetFileType", "PeekNamedPipe"},
                   "window": {"GetModuleHandleW", "MultiByteToWideChar", "ConvertThreadToFiber", "CreateFiber", "SwitchToFiber"}}
# B-04 (ADR-0028 §6.2 option A, D7): the only DLLs besides KERNEL32, each only with window.
WINDOW_DLLS = {"USER32.dll": {"RegisterClassExW", "CreateWindowExW", "DefWindowProcW", "PeekMessageW",
                              "DispatchMessageW", "DestroyWindow", "AdjustWindowRect", "GetDC", "ReleaseDC",
                              "LoadCursorW", "GetClientRect", "SetTimer", "SystemParametersInfoW"},
               "GDI32.dll": {"StretchDIBits"}}
SERVICES = []  # set by `static --allow S`


def allowed_syscalls():
    out = dict(ALLOWED_SYSCALLS)
    for s in SERVICES:
        out.update(SERVICE_SYSCALLS[s])
    return out


def allowed_imports():
    fns = set(ALLOWED_IMPORTS["KERNEL32.dll"])
    for s in SERVICES:
        fns |= SERVICE_IMPORTS[s]
    out = {"KERNEL32.dll": fns}
    if "window" in SERVICES:
        out.update(WINDOW_DLLS)
    return out
RDATA_MARK = b"trap OVERFLOW\ntrap DIV_ZERO\n"
results = []


def report(status, name, detail=""):
    results.append(status)
    print(f"{status:8} {name}" + (f": {detail}" if detail else ""), flush=True)


def disassemble(path, start, stop, vma, fmt):
    objdump = shutil.which("objdump")
    if not objdump:
        return None
    r = subprocess.run([objdump, "-D", "-b", "binary", "-m", "i386:x86-64", f"--start-address={start}",
                        f"--stop-address={stop}", f"--adjust-vma={vma}", str(path)], capture_output=True, text=True)
    return r.stdout.splitlines() if r.returncode == 0 else None


def instructions(lines):
    return sum(1 for line in lines if re.match(r"\s*[0-9a-f]+:[ \t]+\S", line))


def syscall_numbers(lines):
    """For every syscall, the immediate last moved into eax/rax before it (None if not found nearby)."""
    found = []
    for k, line in enumerate(lines):
        if re.search(r"\tsyscall\b", line) or re.search(r"\t(int\s+\$0x80|sysenter)\b", line):
            num = None
            for back in range(k - 1, max(k - 12, -1), -1):
                m = re.search(r"\tmov\s+\$0x([0-9a-f]+),%(eax|rax)", lines[back])
                if m:
                    num = int(m.group(1), 16)
                    break
            found.append((line.strip(), num))
    return found


def static_elf(path, data):
    if data[:4] != b"\x7fELF" or data[4] != 2:
        report("FAIL", f"{path.name}: not an ELF64 file")
        return
    phoff, = struct.unpack_from("<Q", data, 32)
    shnum, = struct.unpack_from("<H", data, 60)
    phnum, = struct.unpack_from("<H", data, 56)
    types = [struct.unpack_from("<I", data, phoff + 56 * k)[0] for k in range(phnum)]
    if 3 in types or 2 in types:
        report("FAIL", f"{path.name}: has PT_INTERP or PT_DYNAMIC", str(types))
    else:
        report("PASS", f"{path.name}: static ELF64, no interpreter, no dynamic section", f"program headers {types}, {shnum} sections")
    text_off = 256
    end = data.find(RDATA_MARK)
    if end < 0:
        report("FAIL", f"{path.name}: cannot find the read-only data")
        return
    lines = disassemble(path, text_off, end, 0, "elf")  # addresses are file offsets
    if lines is None:
        report("NOT RUN", f"{path.name}: syscall audit", "objdump not available")
        return
    if instructions(lines) < 100:
        report("FAIL", f"{path.name}: syscall audit", f"only {instructions(lines)} instructions disassembled")
        return
    calls = syscall_numbers(lines)
    bad = [c for c in calls if c[1] not in allowed_syscalls()]
    if bad or not calls:
        report("FAIL", f"{path.name}: syscall audit", f"{len(calls)} sites, disallowed or unknown: {bad[:5]}")
    else:
        names = sorted({allowed_syscalls()[c[1]] for c in calls})
        report("PASS", f"{path.name}: syscall audit",
               f"{instructions(lines)} instructions, {len(calls)} syscall sites, only {', '.join(names)}")


def rva_to_off(sections, rva):
    for va, vs, raw, ptr in sections:
        if va <= rva < va + max(vs, raw):
            return rva - va + ptr
    return None


def cstr(data, off):
    return data[off:data.index(b"\0", off)].decode()


def static_pe(path, data):
    if data[:2] != b"MZ":
        report("FAIL", f"{path.name}: not a PE file")
        return
    pe, = struct.unpack_from("<I", data, 60)
    nsec, = struct.unpack_from("<H", data, pe + 6)
    optsize, = struct.unpack_from("<H", data, pe + 20)
    opt = pe + 24
    imp_rva, imp_size = struct.unpack_from("<II", data, opt + 112 + 8)
    sections, text = [], None
    for k in range(nsec):
        s = opt + optsize + 40 * k
        name = data[s:s + 8].rstrip(b"\0").decode()
        vs, va, raw, ptr = struct.unpack_from("<IIII", data, s + 8)
        sections.append((va, vs, raw, ptr))
        if name == ".text":
            text = (ptr, ptr + vs)
    imports = {}
    d = rva_to_off(sections, imp_rva)
    while d is not None:
        ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", data, d)
        if not (ilt or name_rva or iat):
            break
        dll = cstr(data, rva_to_off(sections, name_rva))
        fns = set()
        t = rva_to_off(sections, ilt or iat)
        while True:
            entry, = struct.unpack_from("<Q", data, t)
            if entry == 0:
                break
            if entry >> 63:
                fns.add(f"#ordinal{entry & 0xffff}")
            else:
                fns.add(cstr(data, rva_to_off(sections, entry) + 2))
            t += 8
        imports[dll] = fns
        d += 20
    expected = allowed_imports()
    general_expected = {dll: set(fns) for dll, fns in expected.items()}
    general_expected["KERNEL32.dll"].add("VirtualFree")
    if imports in (expected, general_expected):
        report("PASS", f"{path.name}: PE imports", "; ".join(f"{d}: " + ", ".join(sorted(imports[d])) for d in sorted(imports)))
    else:
        report("FAIL", f"{path.name}: PE imports", repr(imports))
    if text is None:
        report("FAIL", f"{path.name}: no .text section")
        return
    end = data.find(RDATA_MARK, text[0])
    lines = disassemble(path, text[0], end if end > 0 else text[1], 0, "pe")
    if lines is None:
        report("NOT RUN", f"{path.name}: syscall-instruction audit", "objdump not available")
        return
    if instructions(lines) < 100:
        report("FAIL", f"{path.name}: syscall-instruction audit", f"only {instructions(lines)} instructions disassembled")
        return
    calls = syscall_numbers(lines)
    if calls:
        report("FAIL", f"{path.name}: the text has system call instructions", str(calls[:5]))
    else:
        report("PASS", f"{path.name}: no syscall/int 0x80/sysenter instruction in the text",
               f"{instructions(lines)} instructions disassembled")


def dynamic(compiler, inp, expected):
    perf = shutil.which("perf")
    events = ",".join(f"syscalls:sys_enter_{e}" for e in ("execve", "execveat", "fork", "vfork", "clone", "clone3"))

    def count(cmd, stdin):
        with open(stdin, "rb") as f:
            r = subprocess.run([perf, "stat", "-x,", "-e", events, "--"] + cmd, stdin=f, capture_output=True)
        total = 0
        for line in r.stderr.decode(errors="replace").splitlines():
            parts = line.split(",")
            if len(parts) > 2 and parts[2].startswith("syscalls:"):
                if not parts[0].strip().isdigit():
                    return None, r.stdout
                total += int(parts[0])
        return total, r.stdout

    if perf is None:
        report("NOT RUN", "process-creation tracepoints", "perf not available")
    else:
        control, _ = count(["/bin/sh", "-c", "/bin/true; /bin/true"], os.devnull)
        if not control:
            report("NOT RUN", "process-creation tracepoints", f"positive control counted {control!r}: tracepoints unusable")
        else:
            n, out = count([compiler], inp)
            if n == 0 and out == pathlib.Path(expected).read_bytes():
                report("PASS", "process-creation tracepoints",
                       f"compiler: 0 execve/execveat/fork/vfork/clone/clone3 (positive control: {control})")
            else:
                report("FAIL", "process-creation tracepoints", f"compiler counted {n}, output {'same' if out == pathlib.Path(expected).read_bytes() else 'different'}")
    unshare = shutil.which("unshare")
    if unshare is None or os.geteuid() != 0:
        report("NOT RUN", "masked-/usr namespace", "needs unshare and root")
        return
    tmp = tempfile.mkdtemp()
    out = os.path.join(tmp, "out")
    script = f"mount -t tmpfs none /usr && exec {compiler} < {inp} > {out}"
    r = subprocess.run([unshare, "-m", "--propagation", "private", "/bin/bash", "-c", script], capture_output=True)
    got = pathlib.Path(out).read_bytes() if os.path.exists(out) else b""
    if r.returncode == 0 and got == pathlib.Path(expected).read_bytes():
        report("PASS", "masked-/usr namespace", "no C compiler, assembler, linker, loader or libc reachable; output identical")
    else:
        report("FAIL", "masked-/usr namespace", f"exit {r.returncode}, {r.stderr[-200:]!r}, output {'same' if got == pathlib.Path(expected).read_bytes() else 'different'}")
    shutil.rmtree(tmp, ignore_errors=True)


ALLOWED_MODULES = {"ntdll.dll", "kernel32.dll", "kernelbase.dll"}


def win_traced_run(cmd, stdin_path, stdout_path, env=None):
    """Run cmd (a list) in a fresh job object under the debug API.

    Returns (total processes in the job, exit code, [loaded module paths]).
    env None inherits this process's environment; a dict is the child's whole environment.
    """
    import ctypes, msvcrt
    from ctypes import wintypes as W
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)

    class STARTUPINFOW(ctypes.Structure):
        _fields_ = [("cb", W.DWORD), ("lpReserved", W.LPWSTR), ("lpDesktop", W.LPWSTR), ("lpTitle", W.LPWSTR),
                    ("dwX", W.DWORD), ("dwY", W.DWORD), ("dwXSize", W.DWORD), ("dwYSize", W.DWORD),
                    ("dwXCountChars", W.DWORD), ("dwYCountChars", W.DWORD), ("dwFillAttribute", W.DWORD),
                    ("dwFlags", W.DWORD), ("wShowWindow", W.WORD), ("cbReserved2", W.WORD),
                    ("lpReserved2", ctypes.c_void_p), ("hStdInput", W.HANDLE), ("hStdOutput", W.HANDLE),
                    ("hStdError", W.HANDLE)]

    class PROCESS_INFORMATION(ctypes.Structure):
        _fields_ = [("hProcess", W.HANDLE), ("hThread", W.HANDLE), ("dwProcessId", W.DWORD), ("dwThreadId", W.DWORD)]

    class DEBUG_EVENT(ctypes.Structure):  # the union is read by offset: 160 bytes at offset 16 on x64
        _fields_ = [("code", W.DWORD), ("pid", W.DWORD), ("tid", W.DWORD), ("u", ctypes.c_ulonglong * 20)]

    class JOBOBJECT_BASIC_ACCOUNTING_INFORMATION(ctypes.Structure):
        _fields_ = [("TotalUserTime", ctypes.c_longlong), ("TotalKernelTime", ctypes.c_longlong),
                    ("ThisPeriodTotalUserTime", ctypes.c_longlong), ("ThisPeriodTotalKernelTime", ctypes.c_longlong),
                    ("TotalPageFaultCount", W.DWORD), ("TotalProcesses", W.DWORD),
                    ("ActiveProcesses", W.DWORD), ("TotalTerminatedProcesses", W.DWORD)]

    k32.CreateJobObjectW.restype = W.HANDLE
    k32.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, W.BOOL, W.DWORD,
                                   ctypes.c_void_p, W.LPCWSTR, ctypes.POINTER(STARTUPINFOW),
                                   ctypes.POINTER(PROCESS_INFORMATION)]
    k32.AssignProcessToJobObject.argtypes = [W.HANDLE, W.HANDLE]
    k32.ResumeThread.argtypes = [W.HANDLE]
    k32.CloseHandle.argtypes = [W.HANDLE]
    k32.GetFinalPathNameByHandleW.argtypes = [W.HANDLE, W.LPWSTR, W.DWORD, W.DWORD]
    k32.QueryInformationJobObject.argtypes = [W.HANDLE, ctypes.c_int, ctypes.c_void_p, W.DWORD, ctypes.c_void_p]
    k32.WaitForDebugEvent.argtypes = [ctypes.POINTER(DEBUG_EVENT), W.DWORD]
    k32.ContinueDebugEvent.argtypes = [W.DWORD, W.DWORD, W.DWORD]
    CREATE_SUSPENDED, DETACHED_PROCESS, DEBUG_ONLY_THIS_PROCESS = 0x4, 0x8, 0x2
    DBG_CONTINUE, DBG_EXCEPTION_NOT_HANDLED = 0x00010002, 0x80010001
    BREAKPOINTS = (0x80000003, 0x4000001F)

    def handle_path(h):
        if not h:
            return None
        buf = ctypes.create_unicode_buffer(1024)
        n = k32.GetFinalPathNameByHandleW(h, buf, 1024, 0)
        return buf.value[4:] if n and buf.value.startswith("\\\\?\\") else (buf.value if n else None)

    job = k32.CreateJobObjectW(None, None)
    if not job:
        raise OSError(ctypes.get_last_error(), "CreateJobObjectW")
    with open(stdin_path, "rb") as fin, open(stdout_path, "wb") as fout, open(os.devnull, "wb") as ferr:
        hs = [msvcrt.get_osfhandle(f.fileno()) for f in (fin, fout, ferr)]
        for h in hs:
            os.set_handle_inheritable(h, True)
        si = STARTUPINFOW(cb=ctypes.sizeof(STARTUPINFOW), dwFlags=0x100, hStdInput=hs[0], hStdOutput=hs[1], hStdError=hs[2])
        pi = PROCESS_INFORMATION()
        line = ctypes.create_unicode_buffer(subprocess.list2cmdline(cmd))
        block = None
        flags = CREATE_SUSPENDED | DETACHED_PROCESS | DEBUG_ONLY_THIS_PROCESS
        if env is not None:
            text = "".join(f"{k}={v}\0" for k, v in sorted(env.items())) + "\0"
            block = ctypes.create_unicode_buffer(text, len(text))
            flags |= 0x400  # CREATE_UNICODE_ENVIRONMENT
        k32.CreateProcessW.argtypes = [W.LPCWSTR, W.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, W.BOOL, W.DWORD, ctypes.c_void_p, W.LPCWSTR,
                                       ctypes.POINTER(STARTUPINFOW), ctypes.POINTER(PROCESS_INFORMATION)]
        if not k32.CreateProcessW(None, line, None, None, True, flags, block, None, ctypes.byref(si), ctypes.byref(pi)):
            raise OSError(ctypes.get_last_error(), "CreateProcessW")
        if not k32.AssignProcessToJobObject(job, pi.hProcess):
            raise OSError(ctypes.get_last_error(), "AssignProcessToJobObject")
        k32.ResumeThread(pi.hThread)
        modules, exit_code, ev = [], None, DEBUG_EVENT()
        while exit_code is None:
            if not k32.WaitForDebugEvent(ctypes.byref(ev), 0xFFFFFFFF):
                raise OSError(ctypes.get_last_error(), "WaitForDebugEvent")
            status = DBG_CONTINUE
            u = bytes(ev.u)
            if ev.code == 1:  # EXCEPTION_DEBUG_EVENT: only the loader's breakpoint is swallowed
                code = struct.unpack_from("<I", u, 0)[0]
                status = DBG_CONTINUE if code in BREAKPOINTS else DBG_EXCEPTION_NOT_HANDLED
            elif ev.code in (3, 6):  # CREATE_PROCESS / LOAD_DLL: hFile is the first member
                h = struct.unpack_from("<Q", u, 0)[0]
                path = handle_path(h)
                if ev.code == 6:
                    modules.append(path or "<unnamed module>")
                if h:
                    k32.CloseHandle(h)
            elif ev.code == 5:  # EXIT_PROCESS_DEBUG_EVENT
                exit_code = struct.unpack_from("<I", u, 0)[0]
            k32.ContinueDebugEvent(ev.pid, ev.tid, status)
    acct = JOBOBJECT_BASIC_ACCOUNTING_INFORMATION()
    if not k32.QueryInformationJobObject(job, 1, ctypes.byref(acct), ctypes.sizeof(acct), None):
        raise OSError(ctypes.get_last_error(), "QueryInformationJobObject")
    for h in (pi.hThread, pi.hProcess, job):
        k32.CloseHandle(h)
    return acct.TotalProcesses, exit_code, modules


def first_launch_modules(modules, sysdir):
    """(modules not permitted on a first launch, whether Windows loaded its own apphelp.dll)."""
    shim = sysdir + "\\apphelp.dll"
    bad = [m for m in modules if m.lower() != shim and (not m.lower().startswith(sysdir + "\\")
           or ntpath.basename(m).lower() not in ALLOWED_MODULES)]
    return bad, any(m.lower() == shim for m in modules)


def dynamic_windows(compiler, inp, expected):
    tmp = tempfile.mkdtemp()
    cmd_exe = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "cmd.exe")
    control, _, _ = win_traced_run([cmd_exe, "/c", "cmd.exe /c exit 0"], os.devnull, os.path.join(tmp, "control"))
    out = os.path.join(tmp, "out")
    # The compiler runs with an empty environment, as tools/b9/bagc_native.py starts it. An inherited
    # __COMPAT_LAYER makes the OS load its shim engine (apphelp.dll) into ANY process, whatever its
    # image: docs/qualification/q1/Q-02-APPHELP.md. That variable says something about the parent,
    # not about the compiler. The module allowlist below is unchanged.
    system_root = os.environ.get("SystemRoot", r"C:\Windows")
    clean = {"SystemRoot": system_root}
    ambient = os.environ.get("__COMPAT_LAYER")
    if ambient is not None:
        print(f"NOTE     this audit's own environment has __COMPAT_LAYER={ambient}; the compiler does not inherit it")
    # Windows itself loads apphelp.dll into the FIRST launch of any non-system program, and again once enough
    # other programs have been launched in between (R4-F20). So two launches are observed, back to back. The
    # first may show that one system file besides the allowlist and nothing else; the second must match the
    # allowlist exactly. A compiler that loads apphelp.dll itself does so in both and still fails.
    sysdir = os.path.join(system_root, "System32").lower()
    n1, code1, first = win_traced_run([os.path.abspath(compiler)], inp, out, env=clean)
    same1 = pathlib.Path(out).read_bytes() == pathlib.Path(expected).read_bytes()
    n, code, modules = win_traced_run([os.path.abspath(compiler)], inp, out, env=clean)
    same = pathlib.Path(out).read_bytes() == pathlib.Path(expected).read_bytes()
    bad_first, os_shim = first_launch_modules(first, sysdir)
    if bad_first or not first or n1 != 1 or code1 != code or not same1:
        report("FAIL", "first launch", f"modules {bad_first or len(first)}, {n1} processes, exit {code1}, output {'same' if same1 else 'different'}")
    else:
        report("PASS", "first launch", "Windows loaded apphelp.dll, as it does for a program it has not seen recently; nothing else beyond the allowlist"
               if os_shim else "nothing beyond the allowlist")
    if control < 2:
        report("NOT RUN", "job-object process accounting", f"positive control counted {control}: accounting unusable")
    elif n == 1 and same:
        report("PASS", "job-object process accounting", f"compiler: 1 process in its job, no child (positive control: {control}); exit {code}; output identical")
    else:
        report("FAIL", "job-object process accounting", f"compiler job counted {n} processes, exit {code}, output {'same' if same else 'different'}")
    bad = [m for m in modules if not m.lower().startswith(sysdir + "\\")
           or os.path.basename(m).lower() not in ALLOWED_MODULES]
    names = ", ".join(sorted({os.path.basename(m) for m in modules}))
    if bad or not modules:
        report("FAIL", "loaded modules", f"not one of {sorted(ALLOWED_MODULES)} in {sysdir}: {bad}" if bad else "no LOAD_DLL event seen")
    else:
        report("PASS", "loaded modules", f"{len(modules)} modules, only {names} from {sysdir}")
    # Positive control: the observer sees a module beyond the allowlist when one is really loaded.
    _, _, shimmed = win_traced_run([os.path.abspath(compiler)], inp, os.path.join(tmp, "out2"), env=dict(clean, __COMPAT_LAYER="Installer"))
    extra = sorted({os.path.basename(m).lower() for m in shimmed} - ALLOWED_MODULES)
    if extra:
        report("PASS", "module observer positive control", f"with __COMPAT_LAYER set it reports {extra}")
    else:
        report("NOT RUN", "module observer positive control", "this Windows loaded nothing extra for __COMPAT_LAYER, so the observer was not exercised by it")
    shutil.rmtree(tmp, ignore_errors=True)


def static_elf_obj(path, data):
    if data[:4] != b"\x7fELF" or data[4] != 2:
        report("FAIL", f"{path.name}: not an ELF64 file")
        return
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    shoff, = struct.unpack_from("<Q", data, 40)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", data, 58)
    if e_type != 1 or e_machine != 62:
        report("FAIL", f"{path.name}: not an ELF64 x86-64 relocatable object", f"e_type={e_type} e_machine={e_machine}")
        return
    shdrs = []
    for k in range(shnum):
        shdrs.append(struct.unpack_from("<IIQQQQIIQQ", data, shoff + k * shentsize))
    shstr_off = shdrs[shstrndx][4]
    by_name = {}
    for s in shdrs:
        name = cstr(data, shstr_off + s[0])
        by_name[name] = s
    required = {".text", ".rodata", ".bss", ".eh_frame", ".note.GNU-stack", ".rela.text", ".rela.eh_frame", ".symtab", ".strtab", ".shstrtab"}
    missing = sorted(required - set(by_name))
    if missing:
        report("FAIL", f"{path.name}: missing ELF object sections", str(missing))
    elif by_name[".note.GNU-stack"][2] & 0x4:
        report("FAIL", f"{path.name}: .note.GNU-stack is executable")
    else:
        report("PASS", f"{path.name}: ELF64 ET_REL structure",
               f"{shnum} sections, .text={by_name['.text'][5]}B .rodata={by_name['.rodata'][5]}B .bss={by_name['.bss'][5]}B .eh_frame={by_name['.eh_frame'][5]}B, non-exec stack")
    t = by_name.get(".text")
    if t is None:
        return
    lines = disassemble(path, t[4], t[4] + t[5], 0, "elf")
    if lines is None:
        report("NOT RUN", f"{path.name}: object syscall audit", "objdump not available")
        return
    calls = syscall_numbers(lines)
    bad = [c for c in calls if c[1] not in allowed_syscalls()]
    if bad:
        report("FAIL", f"{path.name}: object syscall audit", f"{len(calls)} sites, disallowed: {bad[:5]}")
    else:
        names = sorted({allowed_syscalls()[c[1]] for c in calls})
        report("PASS", f"{path.name}: object syscall audit",
               f"{instructions(lines)} instructions, {len(calls)} syscall sites, only {', '.join(names) if names else 'none'}")


def static_coff_obj(path, data):
    machine, nsec, ts, sym_ptr, nsyms, opt_size, _ = struct.unpack_from("<HHIIIHH", data, 0)
    if machine != 0x8664 or opt_size != 0:
        report("FAIL", f"{path.name}: not a COFF AMD64 object", f"machine={machine:#x} opt={opt_size}")
        return
    by_name = {}
    for k in range(nsec):
        off = 20 + 40 * k
        name = data[off:off + 8].rstrip(b"\0").decode()
        vs, va, raw_sz, raw_ptr, rel_ptr, _, nrel, _, flags = struct.unpack_from("<IIIIIIHHI", data, off + 8)
        by_name[name] = (raw_sz, raw_ptr, rel_ptr, nrel, flags)
    required = {".text", ".rdata", ".bss", ".pdata", ".xdata"}
    missing = sorted(required - set(by_name))
    if missing:
        report("FAIL", f"{path.name}: missing COFF sections", str(missing))
    elif ts != 0:
        report("FAIL", f"{path.name}: non-zero COFF timestamp", str(ts))
    else:
        report("PASS", f"{path.name}: COFF AMD64 structure",
               f"{nsec} sections, timestamp=0, .text={by_name['.text'][0]}B .rdata={by_name['.rdata'][0]}B .bss={by_name['.bss'][0]}B .pdata={by_name['.pdata'][0]}B .xdata={by_name['.xdata'][0]}B")
    # Audit __imp_* undefined symbols against allowed Windows imports.
    str_base = sym_ptr + 18 * nsyms
    imp_found = set()
    k = 0
    while k < nsyms:
        s_off = sym_ptr + 18 * k
        raw_name = data[s_off:s_off + 8]
        val, sect, _, cls, naux = struct.unpack_from("<IhHBB", data, s_off + 8)
        if raw_name[:4] == b"\0\0\0\0":
            so, = struct.unpack_from("<I", raw_name, 4)
            name = cstr(data, str_base + so)
        else:
            name = raw_name.rstrip(b"\0").decode()
        if sect == 0 and cls == 2 and name.startswith("__imp_"):
            imp_found.add(name[6:])
        k += 1 + naux
    allowed = set()
    for fns in allowed_imports().values():
        allowed |= fns
    allowed.add("VirtualFree")
    bad_imp = sorted(imp_found - allowed)
    if bad_imp:
        report("FAIL", f"{path.name}: COFF __imp_ audit", f"disallowed Win32 imports: {bad_imp}")
    else:
        report("PASS", f"{path.name}: COFF __imp_ audit", f"{len(imp_found)} allowed Win32 imports: {', '.join(sorted(imp_found)) if imp_found else 'none'}")
    t = by_name.get(".text")
    if t is None:
        return
    lines = disassemble(path, t[1], t[1] + t[0], 0, "pe")
    if lines is None and (llvm_objdump := shutil.which("llvm-objdump")):
        decoded = subprocess.run([llvm_objdump, "-d", "--no-show-raw-insn", "--section=.text", str(path)],
                                 capture_output=True, text=True)
        if decoded.returncode == 0:
            lines = decoded.stdout.splitlines()
    if lines is None:
        report("NOT RUN", f"{path.name}: object syscall-instruction audit", "objdump and llvm-objdump unavailable")
        return
    calls = syscall_numbers(lines)
    count = instructions(lines)
    if count == 0:
        report("FAIL", f"{path.name}: COFF .text disassembly produced no instructions")
    elif calls:
        report("FAIL", f"{path.name}: COFF .text contains syscall instructions", str(calls[:5]))
    else:
        report("PASS", f"{path.name}: COFF .text has no syscall instructions", f"{count} instructions disassembled")


def main():
    if len(sys.argv) >= 3 and sys.argv[1] in ("static", "object") and sys.argv[2] == "--general":
        del sys.argv[2]  # accepted: every static audit already allows a general image's VirtualFree and munmap
    if len(sys.argv) >= 5 and sys.argv[1] in ("static", "object") and sys.argv[2] == "--allow":  # B-03
        SERVICES.extend(x for x in sys.argv[3].split(",") if x and x != "foreign")
        if not set(SERVICES) <= set(SERVICE_SYSCALLS):
            print(f"audit_no_c: unknown service in {SERVICES}", file=sys.stderr)
            return 2
        sys.argv[2:4] = []
    if len(sys.argv) >= 3 and sys.argv[1] == "static":
        for p in map(pathlib.Path, sys.argv[2:]):
            if not p.is_file():
                report("FAIL", f"{p}: no such file")
                continue
            data = p.read_bytes()
            (static_pe if data[:2] == b"MZ" else static_elf)(p, data)
    elif len(sys.argv) >= 3 and sys.argv[1] == "object":
        for p in map(pathlib.Path, sys.argv[2:]):
            if not p.is_file():
                report("FAIL", f"{p}: no such file")
                continue
            data = p.read_bytes()
            (static_elf_obj if data[:4] == b"\x7fELF" else static_coff_obj)(p, data)
    elif len(sys.argv) == 5 and sys.argv[1] == "dynamic":
        missing = [x for x in sys.argv[2:] if not pathlib.Path(x).is_file()]
        if missing:
            report("FAIL", "dynamic audit", f"no such file: {missing}")
        else:
            (dynamic_windows if os.name == "nt" else dynamic)(*sys.argv[2:])
    else:
        print(__doc__)
        return 2
    return 1 if "FAIL" in results else 0


if __name__ == "__main__":
    sys.exit(main())
