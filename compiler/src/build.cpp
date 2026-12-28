// bagc build. The compiler is started through the platform boundary
// (platform.hpp, ADR-0017) with an argument vector: no shell ever interprets
// --cc, $CC, flags or paths, on POSIX or on Windows.
#include "build.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "platform.hpp"
#include "sha256.hpp"

#include "bag_revision.h"  // generated at build time by cmake/revision.cmake

namespace bag {
namespace {

using platform::Kind;
using platform::kind_of;
using platform::read_file;
using platform::write_file;

// --cflags is split on whitespace (ADR-0013 §12).
std::vector<std::string> split_words(const std::string &s) {
    std::vector<std::string> out;
    std::string w;
    for (const char c : s) {
        if (std::isspace(static_cast<unsigned char>(c))) {
            if (!w.empty()) out.push_back(w);
            w.clear();
        } else {
            w += c;
        }
    }
    if (!w.empty()) out.push_back(w);
    return out;
}

// --cc is split the same way, except that a double-quoted part keeps its
// spaces, so a compiler under "C:\Program Files" can be named (ADR-0017 D2).
// There are no escapes and no shell. nullopt for an unbalanced quote.
std::optional<std::vector<std::string>> split_command(const std::string &s) {
    std::vector<std::string> out;
    std::string w;
    bool in_word = false, quoted = false;
    for (const char c : s) {
        if (c == '"') {
            quoted = !quoted;
            in_word = true;
        } else if (!quoted && std::isspace(static_cast<unsigned char>(c))) {
            if (in_word) out.push_back(w);
            w.clear();
            in_word = false;
        } else {
            w += c;
            in_word = true;
        }
    }
    if (quoted) return std::nullopt;
    if (in_word) out.push_back(w);
    return out;
}

// Shell-style display only (manifests and messages); never executed.
std::string display(const std::vector<std::string> &argv) {
    std::string out;
    for (const auto &a : argv) {
        if (!out.empty()) out += ' ';
        bool plain = !a.empty();
        for (const char c : a)
            if (!(std::isalnum(static_cast<unsigned char>(c)) || std::strchr("-_./=+,:@", c))) plain = false;
        if (plain) {
            out += a;
        } else {
            out += '\'';
            for (const char c : a) out += (c == '\'') ? std::string("'\\''") : std::string(1, c);
            out += '\'';
        }
    }
    return out;
}

std::string first_line(const std::string &s) {
    std::string line = s.substr(0, s.find('\n'));
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    return line;
}

// RFC 8259 JSON string body. Bytes that are not valid UTF-8 are replaced by
// U+FFFD here; callers record such values exactly in a separate *_hex field.
std::string json_escape(const std::string &s, bool &lossy) {
    std::string out;
    lossy = false;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    std::snprintf(esc, sizeof esc, "\\u%04x", static_cast<unsigned>(c));
                    out += esc;
                } else {
                    out += static_cast<char>(c);
                }
            }
            i++;
            continue;
        }
        // Validate one UTF-8 sequence (no overlongs, no surrogates, <= U+10FFFF).
        std::size_t len = 0;
        unsigned cp = 0;
        if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1Fu; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0Fu; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07u; }
        bool valid = len > 0 && i + len <= s.size();
        for (std::size_t k = 1; valid && k < len; k++) {
            const unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0u) != 0x80u) valid = false;
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        if (valid && ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF))))
            valid = false;
        if (valid) {
            out.append(s, i, len);
            i += len;
        } else {
            out += "\xEF\xBF\xBD";  // U+FFFD
            lossy = true;
            // A whole encoded surrogate (a lone UTF-16 surrogate in a Windows
            // name, held as WTF-8: ADR-0017 D3) is one replacement, not three.
            const bool surrogate = len == 3 && i + 3 <= s.size() && c == 0xED &&
                                   (static_cast<unsigned char>(s[i + 1]) & 0xE0u) == 0xA0u &&
                                   (static_cast<unsigned char>(s[i + 2]) & 0xC0u) == 0x80u;
            i += surrogate ? 3 : 1;
        }
    }
    return out;
}

std::string hex(const std::string &s) {
    static const char *digits = "0123456789abcdef";
    std::string out;
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        out += digits[c >> 4];
        out += digits[c & 0xF];
    }
    return out;
}

// A relative path starting with '-' would be read by the compiler as an option.
std::string not_an_option(const std::string &path) { return (!path.empty() && path[0] == '-') ? "./" + path : path; }

}  // namespace

int build(const BuildOptions &o) {
    const auto cc_words = split_command(o.cc);
    if (!cc_words) {
        std::fprintf(stderr, "bagc: unbalanced '\"' in --cc or $CC\n");
        return 2;
    }
    const std::vector<std::string> &cc = *cc_words;
    if (cc.empty()) {
        std::fprintf(stderr, "bagc: no C compiler given (use --cc or $CC)\n");
        return 2;
    }
    const std::string out = not_an_option(o.output);
    const std::string c_final = out + ".c", m_final = out + ".manifest.json", failed_c = out + ".failed.c";
    for (const auto *f : {&out, &c_final, &m_final})
        if (kind_of(*f) == Kind::other) {
            std::fprintf(stderr, "bagc: %s exists and is not a regular file; refusing to replace it\n", f->c_str());
            return 2;
        }
    // A fresh private directory next to `out` (same filesystem, so the commit is
    // renames), created with an unpredictable name: nothing inside it can have
    // been planted beforehand.
    const std::string stage = platform::make_unique_dir(out + ".bagc-");
    if (stage.empty()) {
        std::fprintf(stderr, "bagc: cannot create a staging directory next to %s\n", out.c_str());
        return 2;
    }
    const std::string c_tmp = stage + "/build.c", exe_tmp = stage + "/build.exe", m_tmp = stage + "/manifest.json";
    auto remove_windows_pdb = [&] {
#ifdef _WIN32
        // Zig/LLD emits build.pdb beside build.exe in the private working
        // directory. It is not part of the installed build and would keep the
        // staging directory from being removed.
        platform::remove_file(stage + "/build.pdb");
#endif
    };
    auto abandon = [&] {  // our staging directory only
        if (kind_of(c_tmp) == Kind::file && !platform::replace_file(c_tmp, failed_c)) platform::remove_file(c_tmp);
        platform::remove_file(exe_tmp);
        platform::remove_file(m_tmp);
        remove_windows_pdb();
        platform::remove_dir(stage);
    };
    if (!write_file(c_tmp, o.c_source)) {
        std::fprintf(stderr, "bagc: cannot write %s\n", c_tmp.c_str());
        abandon();
        return 2;
    }
    std::vector<std::string> argv = cc;
    argv.push_back("-std=c11");  // the manifest's c_dialect is c11 because bagc selects it
    for (const auto &f : split_words(o.cflags)) argv.push_back(f);
    std::string compiler_working_directory = platform::current_dir();
#ifdef _WIN32
    // Zig/LLD on Windows cannot create an absolute output path containing `%`.
    // Run inside our private staging directory and give the driver a simple
    // relative output name; the final transaction still uses the full path.
    compiler_working_directory = stage;
    argv.insert(argv.end(), {"build.c", "-o", "build.exe"});
#else
    argv.insert(argv.end(), {c_tmp, "-o", exe_tmp});
#endif
    for (const auto &l : o.libs) argv.push_back(l);

    auto fail_build = [&](const std::string &why, const std::string &log) {
        std::fprintf(stderr, "bagc: C compiler %s: %s\n%s", why.c_str(), display(argv).c_str(), log.c_str());
        abandon();  // keeps the C as EXE.failed.c for debugging; never poses as a finished build
        std::fprintf(stderr, "bagc: previous %s (if any) left unchanged; this attempt's C is in %s\n", out.c_str(),
                     failed_c.c_str());
        return 5;
    };
    platform::Run compile;
#ifdef _WIN32
    compile = platform::run_in_directory(argv, o.timeout_seconds, compiler_working_directory);
#else
    compile = platform::run(argv, o.timeout_seconds);
#endif
    if (!compile.ok()) return fail_build(compile.describe(), compile.output);
    std::string exe_bytes;
    if (!read_file(exe_tmp, exe_bytes) || exe_bytes.empty())
        return fail_build("reported success but wrote no executable", compile.output);

    std::vector<std::string> version_argv = cc, machine_argv = cc;
    version_argv.push_back("--version");
    machine_argv.push_back("-dumpmachine");
    const platform::Run version = platform::run(version_argv, o.timeout_seconds);
    const platform::Run machine = platform::run(machine_argv, o.timeout_seconds);
    // The manifest's purpose is toolchain identity: without it there is no build.
    if (!version.ok() || first_line(version.output).empty())
        return fail_build("identity probe `--version` " + version.describe(), version.output);
    if (!machine.ok() || first_line(machine.output).empty())
        return fail_build("identity probe `-dumpmachine` " + machine.describe(), machine.output);
    // The manifest must identify the compiler from anywhere: an absolute path.
    const std::string cc_path = platform::resolve_program(cc[0]);
    std::string cc_bytes;
    const bool cc_hashed = !cc_path.empty() && read_file(cc_path, cc_bytes);

    std::string m = "{\n";
    auto put = [&](const char *k, const std::string &v, bool last = false) {
        bool lossy = false;
        m += std::string("  \"") + k + "\": \"" + json_escape(v, lossy) + "\"";
        if (lossy) m += std::string(",\n  \"") + k + "_hex\": \"" + hex(v) + "\"";
        m += last ? "\n" : ",\n";
    };
    put("manifest_version", "2");
    put("bagc_revision", BAG_REVISION);
    put("source", o.source_path);
    put("source_sha256", sha256_hex(o.source_bytes));
    for (std::size_t k = 0; k < o.modules.size(); k++) {
        const std::string key = "module_" + std::to_string(k);
        put((key + "_name").c_str(), o.modules[k].name);
        put((key + "_path").c_str(), o.modules[k].path);
        put((key + "_sha256").c_str(), sha256_hex(o.modules[k].bytes));
    }
    put("c_file", c_final);
    put("c_sha256", sha256_hex(o.c_source));
    put("c_dialect", "c11");
    put("compiler", o.cc);
    put("compiler_path", cc_path.empty() ? "unknown" : cc_path);
    put("compiler_sha256", cc_hashed ? sha256_hex(cc_bytes) : "unknown");
    put("compiler_version", first_line(version.output));
    put("target", first_line(machine.output));
    put("cflags", o.cflags);
    if (o.general_profile) {
        put("execution_profile", "general");
        put("allocation_budget_bytes", o.allocation_budget_bytes ? std::to_string(*o.allocation_budget_bytes) : "unlimited");
        put("call_budget", o.call_budget ? std::to_string(*o.call_budget) : "unlimited");
    }
    // Windows: the exact command line the compiler received (ADR-0017 D1).
    put("compile_command", compile.command_line.empty() ? display(argv) : compile.command_line);
    put("working_directory", platform::current_dir());
    put("compiler_working_directory", compiler_working_directory);
    put("executable", out);
    put("executable_sha256", sha256_hex(exe_bytes), true);
    m += "}\n";
    if (!write_file(m_tmp, m)) {
        std::fprintf(stderr, "bagc: cannot write %s; previous build left unchanged\n", m_tmp.c_str());
        abandon();
        return 2;
    }
    // Commit as a transaction: move any previous set aside into the staging
    // directory, install the new set, and undo everything if a step fails, so
    // the visible files are always the old set or the new set, never a mix.
    struct Item { std::string tmp, final_path, backup; bool backed = false, installed = false; };
    Item items[] = {{exe_tmp, out, stage + "/old.exe"}, {c_tmp, c_final, stage + "/old.c"},
                    {m_tmp, m_final, stage + "/old.manifest.json"}};
    bool ok = true;
    for (auto &it : items)
        if (ok && kind_of(it.final_path) == Kind::file) ok = it.backed = platform::replace_file(it.final_path, it.backup);
    for (auto &it : items)
        if (ok) ok = it.installed = platform::replace_file(it.tmp, it.final_path);
    if (!ok) {
        for (auto &it : items) {
            if (it.installed) platform::replace_file(it.final_path, it.tmp);
            if (it.backed) platform::replace_file(it.backup, it.final_path);
        }
        std::fprintf(stderr, "bagc: could not move the finished build into place at %s; previous build restored\n",
                     out.c_str());
        abandon();
        return 2;
    }
    for (auto &it : items)
        if (it.backed) platform::remove_file(it.backup);
    remove_windows_pdb();
    platform::remove_dir(stage);
    platform::remove_file(failed_c);  // a stale failure record would now be misleading
    return 0;
}

}  // namespace bag
