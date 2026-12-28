// Windows side of the platform boundary (platform.hpp), ADR-0017.
//
// A compiler is started with CreateProcessW on the exact program
// resolve_program() found: never through cmd.exe, never a batch file, never
// from the current directory by accident. It runs suspended until it is inside
// a job object, so a timeout (or an exit that leaves helpers behind) kills
// every process it started, as the POSIX process group does. Only the output
// pipe and the NUL device are inherited.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "platform.hpp"

#include <windows.h>

#include <bcrypt.h>
#include <fcntl.h>
#include <intrin.h>
#include <io.h>
#include <shellapi.h>

#include <cstdio>
#include <cstdlib>

namespace bag::platform {

namespace {
struct LargeStack {
    int (*fn)(void *);
    void *arg;
    std::uint64_t bytes;
    std::uintptr_t *floor;
    int result;
};
constexpr std::uint64_t kStackMargin = 1u << 20;  // what the deepest guarded call may still use
DWORD WINAPI large_stack_entry(LPVOID p) {
    auto *s = static_cast<LargeStack *>(p);
#if defined(__GNUC__) || defined(__clang__)
    const auto sp = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
#elif defined(_MSC_VER)
    const auto sp = reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#else
    volatile char here = 0;  // the top of this reservation, near enough
    const auto sp = reinterpret_cast<std::uintptr_t>(&here);
#endif
    *s->floor = sp - static_cast<std::uintptr_t>(s->bytes) + kStackMargin;
    s->result = s->fn(s->arg);
    return 0;
}
}  // namespace

int run_on_large_stack(std::uint64_t bytes, std::uintptr_t &floor, int (*fn)(void *), void *arg) {
    for (; bytes >= 8 * kStackMargin; bytes /= 2) {
        LargeStack s{fn, arg, bytes, &floor, -1};
        HANDLE t = CreateThread(nullptr, static_cast<SIZE_T>(bytes), large_stack_entry, &s,
                                STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!t) continue;
        WaitForSingleObject(t, INFINITE);
        CloseHandle(t);
        return s.result;
    }
    return -1;
}
namespace {

// WTF-8 -> UTF-16. Accepts encoded surrogates (WTF-8); nullopt for anything
// else that is not UTF-8, so a malformed path never names a different file.
std::optional<std::wstring> widen(const std::string &s) {
    std::wstring out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::size_t len = 0;
        unsigned cp = 0;
        if (c < 0x80) { len = 1; cp = c; }
        else if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07u; }
        else return std::nullopt;
        if (i + len > s.size()) return std::nullopt;
        for (std::size_t k = 1; k < len; k++) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0u) != 0x80u) return std::nullopt;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return std::nullopt;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += static_cast<wchar_t>(0xD800 + (cp >> 10));
            out += static_cast<wchar_t>(0xDC00 + (cp & 0x3FFu));
        } else {
            out += static_cast<wchar_t>(cp);
        }
        i += len;
    }
    return out;
}

// UTF-16 -> WTF-8: a surrogate pair becomes one 4-byte sequence, a lone
// surrogate its own 3-byte sequence (which a JSON writer will flag as lossy).
std::string narrow(const wchar_t *w, std::size_t n) {
    std::string out;
    for (std::size_t i = 0; i < n; i++) {
        unsigned cp = static_cast<unsigned>(w[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<unsigned>(w[i + 1]) - 0xDC00);
            i++;
        }
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
}
std::string narrow(const std::wstring &w) { return narrow(w.data(), w.size()); }

std::string last_error() {
    const DWORD e = GetLastError();
    wchar_t *msg = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, e, 0, reinterpret_cast<wchar_t *>(&msg), 0, nullptr);
    std::string s = "error " + std::to_string(e);
    if (n && msg) {
        std::string text = narrow(msg, n);
        while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
        s += ": " + text;
    }
    if (msg) LocalFree(msg);
    return s;
}

// The argument quoting that CommandLineToArgvW and the C runtimes undo: a
// backslash is literal unless a run of them precedes '"'.
void append_arg(std::wstring &cmd, const std::wstring &arg) {
    if (!cmd.empty()) cmd += L' ';
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (std::size_t i = 0;; i++) {
        std::size_t backslashes = 0;
        while (i < arg.size() && arg[i] == L'\\') {
            i++;
            backslashes++;
        }
        if (i == arg.size()) {
            cmd.append(backslashes * 2, L'\\');  // they precede the closing quote
            break;
        }
        if (arg[i] == L'"') {
            cmd.append(backslashes * 2 + 1, L'\\');
        } else {
            cmd.append(backslashes, L'\\');
        }
        cmd += arg[i];
    }
    cmd += L'"';
}

std::wstring lower(std::wstring s) {
    for (auto &c : s)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return s;
}

std::size_t base_start(const std::wstring &p) {
    const std::size_t sep = p.find_last_of(L"\\/:");
    return sep == std::wstring::npos ? 0 : sep + 1;
}

// .exe and .com are run as they are; any other name gets ".exe", so "evil.bat"
// can only ever start "evil.bat.exe".
std::wstring program_name(const std::wstring &p) {
    const std::wstring base = lower(p.substr(base_start(p)));
    const bool ends_exe = base.size() > 4 && (base.compare(base.size() - 4, 4, L".exe") == 0 ||
                                              base.compare(base.size() - 4, 4, L".com") == 0);
    return ends_exe ? p : p + L".exe";
}

bool is_device_name(const std::wstring &p) {
    std::wstring base = lower(p.substr(base_start(p)));
    base = base.substr(0, base.find(L'.'));
    while (!base.empty() && base.back() == L' ') base.pop_back();
    if (base == L"con" || base == L"prn" || base == L"aux" || base == L"nul" || base == L"conin$" || base == L"conout$")
        return true;
    return base.size() == 4 && (base.compare(0, 3, L"com") == 0 || base.compare(0, 3, L"lpt") == 0) &&
           ((base[3] >= L'1' && base[3] <= L'9') || base[3] == 0xB9 || base[3] == 0xB2 || base[3] == 0xB3);
}

bool is_regular(const std::wstring &p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) && !is_device_name(p);
}

std::wstring full_path(const std::wstring &p) {
    const DWORD n = GetFullPathNameW(p.c_str(), 0, nullptr, nullptr);
    if (n == 0) return L"";
    std::wstring out(n, L'\0');
    const DWORD m = GetFullPathNameW(p.c_str(), n, out.data(), nullptr);
    if (m == 0 || m >= n) return L"";
    out.resize(m);
    return out;
}

struct Reader {
    HANDLE pipe;
    std::string output;
};

DWORD WINAPI read_all(LPVOID param) {
    auto *r = static_cast<Reader *>(param);
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(r->pipe, buf, sizeof buf, &n, nullptr) && n > 0)
        if (r->output.size() < kOutputCap)
            r->output.append(buf, n < kOutputCap - r->output.size() ? n : kOutputCap - r->output.size());
    return 0;
}

}  // namespace

std::string Run::describe() const {
    if (!started) return "could not be started" + (why_not_started.empty() ? "" : " (" + why_not_started + ")");
    if (timed_out) return "timed out and was killed";
    if (crashed) {
        char code[16];
        std::snprintf(code, sizeof code, "0x%08llX", static_cast<unsigned long long>(exit_code));
        return std::string("crashed with status ") + code;
    }
    return "exit status " + std::to_string(exit_code);
}

std::string resolve_program(const std::string &prog) {
    const auto w = widen(prog);
    if (!w || w->empty()) return "";
    if (w->find_first_of(L"\\/:") != std::wstring::npos) {
        const std::wstring cand = program_name(*w);
        return is_regular(cand) ? narrow(full_path(cand)) : "";
    }
    const auto path = get_env("PATH");
    const auto wpath = path ? widen(*path) : std::nullopt;
    if (!wpath) return "";
    for (std::size_t start = 0; start <= wpath->size();) {
        std::size_t semi = wpath->find(L';', start);
        if (semi == std::wstring::npos) semi = wpath->size();
        std::wstring dir = wpath->substr(start, semi - start);
        start = semi + 1;
        if (dir.size() >= 2 && dir.front() == L'"' && dir.back() == L'"') dir = dir.substr(1, dir.size() - 2);
        // Never the current directory (ADR-0017 D2): an empty or relative entry
        // ("", ".", "bin") would be resolved against it, so only absolute ones count.
        if (!is_absolute(narrow(dir))) continue;
        if (dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
        const std::wstring cand = program_name(dir + *w);
        if (is_regular(cand)) return narrow(full_path(cand));
    }
    return "";
}

Run run(const std::vector<std::string> &argv, int timeout_seconds) {
    return run_in_directory(argv, timeout_seconds, "");
}

Run run_in_directory(const std::vector<std::string> &argv, int timeout_seconds, const std::string &working_directory) {
    Run r;
    if (argv.empty()) return r;
    const std::string exe = resolve_program(argv[0]);
    if (exe.empty()) {
        r.why_not_started = "no .exe or .com program found for it";
        return r;
    }
    const std::wstring wexe = *widen(exe);
    std::wstring wcwd;
    if (!working_directory.empty()) {
        const auto w = widen(working_directory);
        if (!w) {
            r.why_not_started = "working directory is not valid UTF-8";
            return r;
        }
        wcwd = full_path(*w);
        if (wcwd.empty()) {
            r.why_not_started = "working directory could not be made absolute: " + last_error();
            return r;
        }
    }
    std::wstring cmd = L"\"" + wexe + L"\"";  // a Windows path cannot contain '"'
    for (std::size_t i = 1; i < argv.size(); i++) {
        const auto w = widen(argv[i]);
        if (!w || w->find(L'\0') != std::wstring::npos) {
            r.why_not_started = "an argument is not valid UTF-8";
            return r;
        }
        append_arg(cmd, *w);
    }
    r.command_line = narrow(cmd);
    if (cmd.size() >= 32767) {
        r.why_not_started = "command line longer than Windows allows";
        return r;
    }

    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        r.why_not_started = "CreatePipe: " + last_error();
        return r;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    // Only the pipe and NUL are inherited, whatever else this process holds.
    HANDLE inherit[2] = {wr, nul};
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::string attr_buf(attr_size, '\0');
    auto *attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buf.data());
    const bool prepared = nul != INVALID_HANDLE_VALUE && job &&
                          SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits) &&
                          InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size) &&
                          UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, sizeof inherit,
                                                    nullptr, nullptr);
    PROCESS_INFORMATION pi{};
    bool created = false;
    if (prepared) {
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = nul;
        si.StartupInfo.hStdOutput = wr;
        si.StartupInfo.hStdError = wr;
        si.lpAttributeList = attrs;  // without it, every inheritable handle would be inherited
        created = CreateProcessW(wexe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                 wcwd.empty() ? nullptr : wcwd.c_str(),
                                 &si.StartupInfo, &pi);
        if (!created) r.why_not_started = "CreateProcessW: " + last_error();
        DeleteProcThreadAttributeList(attrs);
    } else {
        r.why_not_started = "could not prepare the job object or handles: " + last_error();
    }
    CloseHandle(wr);  // the child holds the only write end now: EOF when it and its helpers are gone
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!created) {
        CloseHandle(rd);
        if (job) CloseHandle(job);
        return r;
    }
    // A process outside the job could outlive a timeout: never run one.
    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        r.why_not_started = "AssignProcessToJobObject: " + last_error();
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(rd);
        CloseHandle(job);
        return r;
    }
    r.started = true;
    Reader reader{rd, {}};
    HANDLE thread = CreateThread(nullptr, 0, read_all, &reader, 0, nullptr);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    const ULONGLONG start = GetTickCount64();
    const DWORD limit_ms = static_cast<DWORD>(timeout_seconds) * 1000u;
    if (WaitForSingleObject(pi.hProcess, limit_ms) == WAIT_TIMEOUT) r.timed_out = true;
    TerminateJobObject(job, 1);  // the compiler on a timeout; stragglers the compiler left behind always
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (thread) {
        // Every holder of the pipe's write end was in the job, so EOF follows.
        // Bounded anyway: a reader that does not finish is cancelled.
        const ULONGLONG spent = GetTickCount64() - start;
        const DWORD grace = spent < limit_ms ? static_cast<DWORD>(limit_ms - spent) + 5000u : 5000u;
        if (WaitForSingleObject(thread, grace) == WAIT_TIMEOUT) {
            CancelSynchronousIo(thread);
            WaitForSingleObject(thread, INFINITE);
        }
        CloseHandle(thread);
    } else {
        read_all(&reader);
    }
    r.output = std::move(reader.output);
    if (!r.timed_out) {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        r.exit_code = static_cast<long long>(code);
        r.crashed = code >= 0xC0000000u;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    CloseHandle(job);
    return r;
}

Kind kind_of(const std::string &path) {
    const auto w = widen(path);
    if (!w) return Kind::other;
    if (is_device_name(*w)) return Kind::other;
    const DWORD a = GetFileAttributesW(w->c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return Kind::absent;
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) {
        // A symbolic link counts as a file even when it points at a directory,
        // as lstat sees it on POSIX: replacing it replaces the link. A junction
        // or any other reparse point is not a link we may replace.
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(w->c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return Kind::other;
        FindClose(h);
        return fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK ? Kind::file : Kind::other;
    }
    return (a & FILE_ATTRIBUTE_DIRECTORY) ? Kind::other : Kind::file;
}

bool read_file(const std::string &path, std::string &out) {
    const auto w = widen(path);
    if (!w) return false;
    std::FILE *f = nullptr;
    if (_wfopen_s(&f, w->c_str(), L"rb") != 0 || !f) return false;
    out.clear();
    char buf[65536];
    std::size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

bool write_file(const std::string &path, const std::string &bytes) {
    const auto w = widen(path);
    if (!w) return false;
    std::FILE *f = nullptr;
    if (_wfopen_s(&f, w->c_str(), L"wb") != 0 || !f) return false;
    const bool wrote = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    return (std::fclose(f) == 0) && wrote;
}

bool replace_file(const std::string &from, const std::string &to) {
    const auto f = widen(from), t = widen(to);
    return f && t && MoveFileExW(f->c_str(), t->c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

bool remove_file(const std::string &path) {
    const auto w = widen(path);
    if (!w) return false;
    const DWORD a = GetFileAttributesW(w->c_str());
    // DeleteFileW refuses directory symlinks. Remove the reparse-point entry
    // itself with RemoveDirectoryW; this does not remove or traverse its target.
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_REPARSE_POINT) && (a & FILE_ATTRIBUTE_DIRECTORY))
        return RemoveDirectoryW(w->c_str());
    return DeleteFileW(w->c_str());
}

bool remove_dir(const std::string &path) {
    const auto w = widen(path);
    return w && RemoveDirectoryW(w->c_str());
}

std::string make_unique_dir(const std::string &prefix) {
    static const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
    for (int attempt = 0; attempt < 100; attempt++) {
        unsigned char rnd[8];
        if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, rnd, sizeof rnd, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return "";
        std::string name = prefix;
        for (const unsigned char b : rnd) name += digits[b % 36];
        const auto w = widen(name);
        if (!w) return "";
        if (CreateDirectoryW(w->c_str(), nullptr)) return name;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return "";
    }
    return "";
}

std::string current_dir() {
    const DWORD n = GetCurrentDirectoryW(0, nullptr);
    if (n == 0) return "";
    std::wstring w(n, L'\0');
    const DWORD m = GetCurrentDirectoryW(n, w.data());
    if (m == 0 || m >= n) return "";
    w.resize(m);
    return narrow(w);
}

bool is_absolute(const std::string &path) {
    if (path.size() >= 2 && (path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/')) return true;
    return path.size() >= 3 && ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '\\' || path[2] == '/');
}

std::optional<std::string> get_env(const char *name) {
    const auto w = widen(name);
    if (!w) return std::nullopt;
    const DWORD n = GetEnvironmentVariableW(w->c_str(), nullptr, 0);
    if (n == 0) return std::nullopt;
    std::wstring v(n, L'\0');
    const DWORD m = GetEnvironmentVariableW(w->c_str(), v.data(), n);
    if (m >= n) return std::nullopt;
    v.resize(m);
    return narrow(v);
}

std::vector<std::string> arguments(int argc, char **argv) {
    int n = 0;
    wchar_t **w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w) return std::vector<std::string>(argv, argv + argc);
    std::vector<std::string> out;
    for (int i = 0; i < n; i++) out.push_back(narrow(std::wstring(w[i])));
    LocalFree(w);
    return out;
}

void binary_stdio() {
    _setmode(_fileno(stdin), _O_BINARY);  // a source or LSP frame on stdin is bytes: CRLF and 0x1A stay as they are
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
}

}  // namespace bag::platform
