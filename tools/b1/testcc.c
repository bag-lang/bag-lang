/* Stand-in "C compilers" for the build-negative group on Windows (B3-01c,
 * ADR-0017), where the POSIX shell-script wrappers cannot run. The harness
 * compiles this file once per behaviour with one -D option:
 *
 *   TESTCC_HANG    never finishes (sleeps 60 s)
 *   TESTCC_NOOUT   succeeds and writes nothing
 *   TESTCC_SPAWN   starts a copy of itself that writes ARGV0.survived after
 *                  2 s, and waits for it: a timeout must kill both
 *   TESTCC_FAKE    answers --version and -dumpmachine, writes a stand-in
 *                  executable for "-o FILE"; with TESTCC_FAIL_ARG="x" it exits
 *                  1 when given the argument x (a failing identity probe)
 *
 * It is a test fixture: nothing here is part of bagc. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static void nap(int seconds) { Sleep((DWORD)seconds * 1000u); }
#else
#include <sys/wait.h>
#include <unistd.h>
static void nap(int seconds) { sleep((unsigned)seconds); }
#endif

int main(int argc, char **argv) {
#if defined(TESTCC_HANG)
    (void)argc;
    (void)argv;
    nap(60);
    return 0;
#elif defined(TESTCC_NOOUT)
    (void)argc;
    (void)argv;
    return 0;
#elif defined(TESTCC_SPAWN)
    if (argc > 1 && strcmp(argv[1], "--testcc-child") == 0) {
        char marker[4096];
        FILE *f;
        nap(2);
        snprintf(marker, sizeof marker, "%s.survived", argv[2]);
        f = fopen(marker, "wb");
        if (f) {
            fputs("survived\n", f);
            fclose(f);
        }
        return 0;
    }
    {
#ifdef _WIN32
        char self[4096], cmd[8192];
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        DWORD n = GetModuleFileNameA(NULL, self, sizeof self);
        if (n == 0 || n >= sizeof self) return 2;
        snprintf(cmd, sizeof cmd, "\"%s\" --testcc-child \"%s\"", self, self);
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        if (!CreateProcessA(self, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 2;
        WaitForSingleObject(pi.hProcess, INFINITE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
#else
        pid_t pid = fork();
        if (pid == 0) {
            execl(argv[0], argv[0], "--testcc-child", argv[0], (char *)NULL);
            _exit(2);
        }
        if (pid > 0) waitpid(pid, NULL, 0);
#endif
    }
    return 0;
#elif defined(TESTCC_FAKE)
    int i;
    for (i = 1; i < argc; i++) {
#ifdef TESTCC_FAIL_ARG
        if (strcmp(argv[i], TESTCC_FAIL_ARG) == 0) return 1;
#endif
        if (strcmp(argv[i], "--version") == 0) {
            puts("testcc 1.0 (bag-lang build-negative fixture)");
            return 0;
        }
        if (strcmp(argv[i], "-dumpmachine") == 0) {
            puts("x86_64-testcc");
            return 0;
        }
    }
    for (i = 1; i + 1 < argc; i++)
        if (strcmp(argv[i], "-o") == 0) {
            FILE *f = fopen(argv[i + 1], "wb");
            if (!f) return 2;
            fputs("stand-in executable\n", f);
            fclose(f);
            return 0;
        }
    return 1;
#else
#error "define one TESTCC_ behaviour"
#endif
}
