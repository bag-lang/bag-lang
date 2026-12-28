// Trusted synchronous import. No pointer retention or allocation.
#include <stdint.h>
#include <stddef.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
// Match the native Linux runtime: no dynamic loader or libc dependency.
#include <asm/unistd.h>
#if !defined(__linux__) || !defined(__x86_64__)
#error Unsupported package target
#endif
#endif

int64_t rc_install(unsigned char *dst, size_t cap) {
#ifdef _WIN32
    WCHAR path[1024];
    DWORD len = GetModuleFileNameW(NULL, path, 1024);
    if (!len || len >= 1024) return 0;
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, len,
                                (char *)dst, (int)cap, NULL, NULL);
    for (int i = 0; i < n; ++i)
        if (dst[i] == '\\') dst[i] = '/';
#else
    long n;
    __asm__ volatile ("syscall" : "=a"(n)
                      : "a"(__NR_readlink), "D"("/proc/self/exe"), "S"(dst), "d"(cap)
                      : "rcx", "r11", "cc", "memory");
#endif
    if (n <= 0 || (size_t)n >= cap) return 0;
    while (n && dst[n-1] != '/') --n;
    if (n < 5 || dst[n-5] != '/' || dst[n-4] != 'b' ||
        dst[n-3] != 'i' || dst[n-2] != 'n') return 0;
    dst[n-4] = 'l';
    dst[n-3] = 'i';
    dst[n-2] = 'b';
    return n-1;
}
