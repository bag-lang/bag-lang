// POSIX side of the platform boundary (platform.hpp). The compiler is started
// with posix_spawnp and an argument vector: no shell ever interprets --cc,
// $CC, flags or paths.
#include "platform.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char **environ;

namespace bag::platform {

namespace {
struct LargeStack {
    int (*fn)(void *);
    void *arg;
    int result;
};
void *large_stack_entry(void *p) {
    auto *s = static_cast<LargeStack *>(p);
    s->result = s->fn(s->arg);
    return nullptr;
}
}  // namespace

int run_on_large_stack(std::uint64_t bytes, std::uintptr_t &floor, int (*fn)(void *), void *arg) {
    constexpr std::uint64_t kMargin = 1u << 20;  // what the deepest guarded call may still use
    for (; bytes >= 8 * kMargin; bytes /= 2) {
        // Address space only: pages exist when touched, so a large value costs nothing unused.
        void *base = mmap(nullptr, static_cast<std::size_t>(bytes), PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
        if (base == MAP_FAILED) continue;
        pthread_attr_t attr;
        pthread_t thread;
        LargeStack s{fn, arg, -1};
        pthread_attr_init(&attr);
        floor = reinterpret_cast<std::uintptr_t>(base) + static_cast<std::uintptr_t>(kMargin);
        const bool started = pthread_attr_setstack(&attr, base, static_cast<std::size_t>(bytes)) == 0 &&
                             pthread_create(&thread, &attr, large_stack_entry, &s) == 0;
        pthread_attr_destroy(&attr);
        if (!started) {
            munmap(base, static_cast<std::size_t>(bytes));
            continue;
        }
        pthread_join(thread, nullptr);
        munmap(base, static_cast<std::size_t>(bytes));
        return s.result;
    }
    return -1;
}

std::string Run::describe() const {
    if (!started) return "could not be started" + (why_not_started.empty() ? "" : " (" + why_not_started + ")");
    if (timed_out) return "timed out and was killed";
    if (signal) return "killed by signal " + std::to_string(signal);
    return "exit status " + std::to_string(exit_code);
}

Run run(const std::vector<std::string> &argv, int timeout_seconds) {
    Run r;
    int fds[2];
    if (argv.empty() || pipe(fds) != 0) return r;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 1);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 2);
    posix_spawn_file_actions_addclose(&fa, fds[0]);
    std::vector<char *> args;
    for (const auto &a : argv) args.push_back(const_cast<char *>(a.c_str()));
    args.push_back(nullptr);
    // The compiler gets its own process group so a timeout kills everything it
    // started, not only the direct child (wrappers, cc1, as, ld ...).
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);
    pid_t pid = 0;
    const int rc = posix_spawnp(&pid, args[0], &fa, &attr, args.data(), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return r;
    }
    r.started = true;
    timespec start{};
    clock_gettime(CLOCK_MONOTONIC, &start);
    char buf[4096];
    for (;;) {
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        const long elapsed_ms = (now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L;
        const long left_ms = timeout_seconds * 1000L - elapsed_ms;
        if (left_ms <= 0) {
            r.timed_out = true;
            kill(-pid, SIGKILL);
            break;
        }
        pollfd p{fds[0], POLLIN, 0};
        const int ready = poll(&p, 1, static_cast<int>(left_ms < 1000 ? left_ms : 1000));
        if (ready < 0) break;
        if (ready == 0) continue;
        const ssize_t n = read(fds[0], buf, sizeof buf);
        if (n <= 0) break;  // EOF: the child closed its output
        if (r.output.size() < kOutputCap)
            r.output.append(buf, static_cast<std::size_t>(n) < kOutputCap - r.output.size()
                                     ? static_cast<std::size_t>(n)
                                     : kOutputCap - r.output.size());
    }
    close(fds[0]);
    // The child may close its output and keep running: the wait is bounded too.
    int st = 0;
    for (;;) {
        const pid_t w = waitpid(pid, &st, r.timed_out ? 0 : WNOHANG);
        if (w == pid) break;
        if (w < 0) return r;
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - start.tv_sec) >= timeout_seconds) {
            r.timed_out = true;
            kill(-pid, SIGKILL);
            continue;
        }
        timespec nap{0, 10 * 1000 * 1000};
        nanosleep(&nap, nullptr);
    }
    kill(-pid, SIGKILL);  // stragglers the compiler left behind must not outlive the build
    if (WIFEXITED(st)) r.exit_code = WEXITSTATUS(st);
    else if (WIFSIGNALED(st) && !r.timed_out) r.signal = WTERMSIG(st);
    return r;
}

std::string resolve_program(const std::string &prog) {
    std::string found;
    if (prog.find('/') != std::string::npos) {
        found = std::ifstream(prog, std::ios::binary) ? prog : "";
    } else {
        // Every component counts, including empty ones (leading, "::" or a trailing
        // ':'), which POSIX treats as the current directory.
        const char *env = std::getenv("PATH");
        const std::string path = env ? env : "";
        for (std::size_t start = 0;;) {
            const std::size_t colon = path.find(':', start);
            const std::string dir = path.substr(start, colon == std::string::npos ? std::string::npos : colon - start);
            const std::string cand = (dir.empty() ? "." : dir) + "/" + prog;
            if (access(cand.c_str(), X_OK) == 0) {
                found = cand;
                break;
            }
            if (colon == std::string::npos) break;
            start = colon + 1;
        }
    }
    if (!found.empty() && !is_absolute(found)) found = current_dir() + "/" + found;  // identifiable from anywhere
    return found;
}

Kind kind_of(const std::string &path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return Kind::absent;
    return (S_ISREG(st.st_mode) || S_ISLNK(st.st_mode)) ? Kind::file : Kind::other;
}

bool read_file(const std::string &path, std::string &out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return !f.bad();
}

bool write_file(const std::string &path, const std::string &bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    f.close();
    return static_cast<bool>(f);
}

bool replace_file(const std::string &from, const std::string &to) { return std::rename(from.c_str(), to.c_str()) == 0; }
bool remove_file(const std::string &path) { return std::remove(path.c_str()) == 0; }
bool remove_dir(const std::string &path) { return rmdir(path.c_str()) == 0; }

std::string make_unique_dir(const std::string &prefix) {
    std::string name = prefix + "XXXXXX";
    return mkdtemp(&name[0]) ? name : "";
}

std::string current_dir() {
    char buf[4096];
    return getcwd(buf, sizeof buf) ? buf : "";
}

bool is_absolute(const std::string &path) { return !path.empty() && path[0] == '/'; }

std::optional<std::string> get_env(const char *name) {
    const char *v = std::getenv(name);
    if (!v) return std::nullopt;
    return std::string(v);
}

std::vector<std::string> arguments(int argc, char **argv) { return std::vector<std::string>(argv, argv + argc); }
void binary_stdio() {}

}  // namespace bag::platform
