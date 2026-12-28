// The host-platform boundary (B3-01c, ADR-0017). Everything bagc needs from the
// operating system goes through here: starting a compiler with a timeout,
// finding it on PATH, reading and writing files, and replacing files as one
// step. platform_posix.cpp and platform_win.cpp implement it; nothing else in
// bagc includes an OS header.
//
// Strings are bytes. On POSIX a path is passed to the OS unchanged. On Windows
// a path is UTF-16, and bagc holds it as WTF-8: UTF-8, except that a lone
// surrogate is encoded too, so every Windows file name converts both ways
// unchanged (ADR-0017 D3).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bag::platform {

struct Run {
    bool started = false;
    bool timed_out = false;
    long long exit_code = -1;  // valid when the process exited by itself
    int signal = 0;            // POSIX: nonzero if killed by a signal
    bool crashed = false;      // Windows: ended with an NTSTATUS error code (0xC0000000 and above)
    std::string output;        // stdout+stderr, capped at kOutputCap
    std::string command_line;  // Windows: the exact command line given to CreateProcessW
    std::string why_not_started;
    std::string describe() const;
    bool ok() const { return started && !timed_out && signal == 0 && !crashed && exit_code == 0; }
};

constexpr std::size_t kOutputCap = 1 << 20;  // captured output kept in memory

// Runs argv (no shell, on either platform) with stdout and stderr captured
// together. A run longer than timeout_seconds is killed with every process it
// started; so is anything it leaves running after it exits.
Run run(const std::vector<std::string> &argv, int timeout_seconds);
#ifdef _WIN32
// Starts a compiler in an explicit working directory, with the same process
// containment and timeout guarantees as run().
Run run_in_directory(const std::vector<std::string> &argv, int timeout_seconds, const std::string &working_directory);
#endif

// The file that run() starts for argv[0], made absolute; "" if there is none.
// POSIX: the posix_spawnp rule (a name with '/' is a path; otherwise each PATH
// entry in turn, an empty entry meaning the current directory).
// Windows (ADR-0017 D2): a name with '\', '/' or ':' is a path; otherwise each
// non-empty PATH entry in turn, never the current directory. Only .exe and .com
// files are started: a name without an extension gets ".exe", and batch files
// (.bat, .cmd), which Windows would hand to cmd.exe, are refused.
std::string resolve_program(const std::string &prog);

enum class Kind { absent, file, other };
// What is at `path`, without following a final symlink (a symlink counts as a
// file: replacing it replaces the link, never its target). Windows: a reserved
// device name (NUL, CON, COM1, ...) is `other`.
Kind kind_of(const std::string &path);

bool read_file(const std::string &path, std::string &out);
bool write_file(const std::string &path, const std::string &bytes);  // creates or truncates
// Moves `from` to `to`, replacing a file at `to` in one step.
bool replace_file(const std::string &from, const std::string &to);
// Removes the path entry, including a symbolic link to either a file or directory.
bool remove_file(const std::string &path);
bool remove_dir(const std::string &path);  // an empty directory
// A fresh directory named prefix + random suffix, created atomically (it fails
// rather than reuse anything already there). "" on failure.
std::string make_unique_dir(const std::string &prefix);

std::string current_dir();
bool is_absolute(const std::string &path);
std::optional<std::string> get_env(const char *name);

// Windows: the command line as WTF-8 arguments, and stdout/stderr switched to
// binary so "\n" is written as one byte, as on POSIX (ADR-0017 D4). POSIX:
// argv unchanged; nothing to switch.
std::vector<std::string> arguments(int argc, char **argv);

// ADR-0026 (B10, proposed): runs fn on a new thread whose reserved stack is as large
// as this host grants, starting from `bytes` and halving. `floor` is set to the lowest
// address fn may recurse to. Returns fn's result, or -1 if no thread could be started.
int run_on_large_stack(std::uint64_t bytes, std::uintptr_t &floor, int (*fn)(void *), void *arg);
void binary_stdio();

}  // namespace bag::platform
