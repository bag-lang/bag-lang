// IR -> C11 emitter. Each rule cites ADR-0013, ADR-0016 or the B1/B3-CORE
// section it implements.
#include "emit_c.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace bag {
namespace {

using ir::Base;
using ir::Op;
using ir::Ty;

const char *c_scalar(Base b) {
    switch (b) {
    case Base::I64: return "int64_t";
    case Base::U8: return "uint8_t";
    case Base::U16: return "uint16_t";
    case Base::U32: return "uint32_t";
    case Base::U64: return "uint64_t";
    case Base::Bool: return "bool";
    case Base::Err: return "uint8_t";  // ADR-0016 D6: 0 = no error, 1..255 = a variant
    case Base::Struct: return "?";      // see c_value
    }
    return "?";
}

// Suffix naming one C storage class: frame arrays, slice structs, helpers.
const char *tag(Base b) {
    switch (b) {
    case Base::I64: return "i64";
    case Base::U8: return "u8";
    case Base::U16: return "u16";
    case Base::U32: return "u32";
    case Base::U64: return "u64";
    case Base::Bool: return "b";
    case Base::Err: return "e";
    case Base::Struct: return "S";
    }
    return "?";
}

// B8 (ADR-0024 D4): the storage key of a value type: a scalar base's tag, or S<sid>.
std::string key(const Ty &t) { return t.base == Base::Struct ? "S" + std::to_string(t.sid) : tag(t.base); }

// The C type of a value (not a slice or owned buffer) of type t.
std::string c_value(const Ty &t) { return t.base == Base::Struct ? "struct bag_" + key(t) : c_scalar(t.base); }

const char *c_max(Base b) {
    switch (b) {
    case Base::U8: return "UINT8_MAX";
    case Base::U16: return "UINT16_MAX";
    case Base::U32: return "UINT32_MAX";
    case Base::U64: return "UINT64_MAX";
    default: return "INT64_MAX";
    }
}

std::string c_type(const Ty &t) {
    if (t.slice) return "struct bag_slice_" + key(t);
    if (t.own) return "struct bag_own_" + key(t);
    return c_value(t);
}

const std::vector<Base> kValueBases = {Base::I64, Base::U8, Base::U16, Base::U32, Base::U64, Base::Bool, Base::Err};
const std::vector<Base> kElemBases = {Base::I64, Base::U8, Base::U16, Base::U32, Base::U64, Base::Bool};
const std::vector<Base> kUnsigned = {Base::U8, Base::U16, Base::U32, Base::U64};

// ADR-0013 §8, §10 and ADR-0016 D6: traps and checked operations. Every check
// happens before the operation, so no signed overflow, INT64_MIN / -1,
// out-of-range shift or out-of-bounds access ever executes in C.
constexpr const char *kRuntime = R"(#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

@FRAME_DECLS@

@HEAP_DECLS@@IO_DECLS@/* B1-CORE §7.9: a trap ends the program. Observable form per ADR-0013 §10. */
_Noreturn static void bag_trap(const char *kind) {
@FRAME_SWEEP@
@HEAP_SWEEP@@TRAP_OUT@    exit(3);
}

/* B1-CORE §7.3 */
static int64_t bag_add(int64_t a, int64_t b) {
    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) bag_trap("OVERFLOW");
    return a + b;
}

static int64_t bag_sub(int64_t a, int64_t b) {
    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) bag_trap("OVERFLOW");
    return a - b;
}

static int64_t bag_mul(int64_t a, int64_t b) {
    if (a > 0) {
        if (b > 0) {
            if (a > INT64_MAX / b) bag_trap("OVERFLOW");
        } else if (b < INT64_MIN / a) {
            bag_trap("OVERFLOW");
        }
    } else if (b > 0) {
        if (a < INT64_MIN / b) bag_trap("OVERFLOW");
    } else if (a != 0 && b < INT64_MAX / a) {
        bag_trap("OVERFLOW");
    }
    return a * b;
}

/* §7.4 */
static int64_t bag_neg(int64_t a) {
    if (a == INT64_MIN) bag_trap("OVERFLOW");
    return -a;
}

/* §7.5, §7.6: C11 `/` truncates toward zero and `%` takes the dividend's sign. */
static int64_t bag_div(int64_t a, int64_t b) {
    if (b == 0) bag_trap("DIV_ZERO");
    if (a == INT64_MIN && b == -1) bag_trap("OVERFLOW");
    return a / b;
}

static int64_t bag_rem(int64_t a, int64_t b) {
    if (b == 0) bag_trap("DIV_ZERO");
    if (a == INT64_MIN && b == -1) bag_trap("OVERFLOW");
    return a % b;
}

/* B3-CORE §7.3, §7.4: unsigned arithmetic and shifts, one set per width.
 * Products and shifts are computed in uint64_t, so C's promotion of narrow
 * types to int can never overflow; every result is converted back explicitly. */
#define BAG_UNSIGNED(T, N, BITS, MAX)                                                        \
    static T bag_add_##N(T a, T b) {                                                         \
        if (b > (uint64_t)(MAX) - a) bag_trap("OVERFLOW");                                   \
        return (T)((uint64_t)a + b);                                                         \
    }                                                                                        \
    static T bag_sub_##N(T a, T b) {                                                         \
        if (b > a) bag_trap("OVERFLOW");                                                     \
        return (T)((uint64_t)a - b);                                                         \
    }                                                                                        \
    static T bag_mul_##N(T a, T b) {                                                         \
        if (a != 0 && b > (uint64_t)(MAX) / a) bag_trap("OVERFLOW");                         \
        return (T)((uint64_t)a * b);                                                         \
    }                                                                                        \
    static T bag_div_##N(T a, T b) {                                                         \
        if (b == 0) bag_trap("DIV_ZERO");                                                    \
        return (T)(a / b);                                                                   \
    }                                                                                        \
    static T bag_rem_##N(T a, T b) {                                                         \
        if (b == 0) bag_trap("DIV_ZERO");                                                    \
        return (T)(a % b);                                                                   \
    }                                                                                        \
    static T bag_shl_##N(T a, uint32_t c) {                                                  \
        if (c >= (BITS) || a > ((uint64_t)(MAX) >> c)) bag_trap("OVERFLOW");                 \
        return (T)((uint64_t)a << c);                                                        \
    }                                                                                        \
    static T bag_shr_##N(T a, uint32_t c) {                                                  \
        if (c >= (BITS)) bag_trap("OVERFLOW");                                               \
        return (T)((uint64_t)a >> c);                                                        \
    }
BAG_UNSIGNED(uint8_t, u8, 8, UINT8_MAX)
BAG_UNSIGNED(uint16_t, u16, 16, UINT16_MAX)
BAG_UNSIGNED(uint32_t, u32, 32, UINT32_MAX)
BAG_UNSIGNED(uint64_t, u64, 64, UINT64_MAX)

/* B3-CORE §7.5: `as` is checked. Every conversion goes through one of these. */
static uint64_t bag_from_i64(int64_t v, uint64_t max) {
    if (v < 0 || (uint64_t)v > max) bag_trap("OVERFLOW");
    return (uint64_t)v;
}

static uint64_t bag_from_u64(uint64_t v, uint64_t max) {
    if (v > max) bag_trap("OVERFLOW");
    return v;
}

static int64_t bag_to_i64(uint64_t v) {
    if (v > (uint64_t)INT64_MAX) bag_trap("OVERFLOW");
    return (int64_t)v;
}

/* B3-CORE §7.2, §7.6: bounds checks. */
static int64_t bag_index(int64_t i, int64_t n) {
    if (i < 0 || i >= n) bag_trap("BOUNDS");
    return i;
}

static void bag_range(int64_t lo, int64_t hi, int64_t n) {
    if (lo < 0 || lo > hi || hi > n) bag_trap("BOUNDS");
}

/* ADR-0016 D6: slices are (pointer, length) views, passed by value; no restrict. */
struct bag_slice_i64 { int64_t *p; int64_t n; };
struct bag_slice_u8 { uint8_t *p; int64_t n; };
struct bag_slice_u16 { uint16_t *p; int64_t n; };
struct bag_slice_u32 { uint32_t *p; int64_t n; };
struct bag_slice_u64 { uint64_t *p; int64_t n; };
struct bag_slice_b { bool *p; int64_t n; };

@FRAME_ALLOC@
)";

constexpr const char *kBoundedFrameDecls = R"(/* ADR-0013 §9: live frames, indexed by depth - 1, so a trap can release
 * them before exiting (keeps leak checkers quiet; exit would reclaim them anyway). */
static void *bag_live[1000];
static int bag_depth = 0;)";
constexpr const char *kBoundedFrameSweep = R"(    int i;
    for (i = 0; i < 1000; i++) {
        free(bag_live[i]);
        bag_live[i] = NULL;
    })";
constexpr const char *kBoundedFrameAlloc = R"(/* ADR-0013 §9, ADR-0016 D6: each call's slots, arrays and temporaries live in
 * a zeroed heap frame. Large straight-line C blocks are emitted as bounded
 * helpers so an unoptimised C compiler cannot reserve one native stack slot
 * for every Baglang temporary in a function. The exact depth check (§7.10,
 * `++bag_depth > 1000`) is emitted inline at the top of every function, after
 * the caller has evaluated the arguments and before this allocation. Running
 * out of memory is a resource failure, not a Baglang outcome: reported on
 * stderr, exit status 4. */
static void *bag_frame_alloc(size_t size) {
    void *p = calloc(1, size);
    if (p == NULL) {
        fputs("bag runtime: out of memory for a call frame\n", stderr);
        exit(4);
    }
    bag_live[bag_depth - 1] = p; /* bag_depth is 1..1000 here: checked by the caller */
    return p;
})";
constexpr const char *kGeneralFrameDecls = R"(/* ADR-0026 (proposed): dynamically tracked frames; host exhaustion is exit 4. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#else
#include <pthread.h>
#include <sys/mman.h>
#endif
#if defined(__SANITIZE_ADDRESS__)
#define BAG_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define BAG_ASAN 1
#endif
#endif
/* D-17: probe the real machine stack rather than the address of a local variable,
 * which ASan's default FakeStack (detect_stack_use_after_return=1) relocates off
 * the thread stack and causes false stack-floor failures on entry. */
static uintptr_t bag_stack_ptr(void) {
#if defined(__GNUC__) || defined(__clang__)
    return (uintptr_t)__builtin_frame_address(0);
#elif defined(_MSC_VER)
    return (uintptr_t)_AddressOfReturnAddress();
#else
    volatile char here = 0;
    return (uintptr_t)&here;
#endif
}
typedef struct bag_frame_link {
    struct bag_frame_link *previous;
    void *frame;
} bag_frame_link;
static bag_frame_link *bag_frame_top = NULL;
static uintptr_t bag_stack_floor = 0;  /* the lowest address this program's C stack may reach */
static uint64_t bag_active_calls = 0;

_Noreturn static void bag_frame_resource_fail(void) {
    fputs("bag runtime: out of memory for a call frame\n", stderr);
    exit(4);
}

/* ADR-0026 D3: a u64 cell for an unbounded domain. A result the cell cannot hold exists
 * abstractly, so it is a host resource failure, never a language trap or a wrapped value. */
_Noreturn static void bag_size_fail(void) {
    fputs("bag runtime: a size value exceeds this implementation's 64-bit representation\n", stderr);
    exit(4);
}
static uint64_t bag_size_add(uint64_t a, uint64_t b) {
    if (a > UINT64_MAX - b) bag_size_fail();
    return a + b;
}
static uint64_t bag_size_mul(uint64_t a, uint64_t b) {
    if (b != 0 && a > UINT64_MAX / b) bag_size_fail();
    return a * b;
}
static int64_t bag_size_sat(uint64_t v) { return v > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)v; }

static void *bag_frame_alloc_general(size_t size) {
    bag_frame_link *link;
    void *frame;
    if (bag_stack_ptr() < bag_stack_floor || ++bag_active_calls > BAG_CALL_BUDGET) bag_frame_resource_fail();
    frame = calloc(1, size);
    if (frame == NULL) bag_frame_resource_fail();
    link = (bag_frame_link *)malloc(sizeof *link);
    if (link == NULL) {
        free(frame);
        bag_frame_resource_fail();
    }
    link->previous = bag_frame_top;
    link->frame = frame;
    bag_frame_top = link;
    return frame;
}

static void bag_frame_release_general(void *frame) {
    bag_frame_link *link = bag_frame_top;
    if (link == NULL || link->frame != frame) {
        fputs("bag runtime: invalid call-frame release\n", stderr);
        exit(4);
    }
    bag_frame_top = link->previous;
    bag_active_calls--;
    free(link);
    free(frame);
}

static void bag_frame_sweep_general(void) {
    while (bag_frame_top != NULL) {
        bag_frame_link *link = bag_frame_top;
        bag_frame_top = link->previous;
        free(link->frame);
        free(link);
    }
})";
constexpr const char *kGeneralFrameSweep = "    bag_frame_sweep_general();";

// ADR-0026 (proposed): generated functions recurse on the C stack, so main runs on a
// thread whose reserved stack is as large as the host grants. The probe in
// bag_frame_alloc_general reports exit 4 before it runs out.
constexpr const char *kGeneralMain = R"(
#ifndef BAG_STACK_RESERVE
#if defined(BAG_ASAN)
#define BAG_STACK_RESERVE (UINT64_C(1) << 30) /* ASan poisons the whole of a thread's stack */
#else
#define BAG_STACK_RESERVE (UINT64_C(1) << 46)
#endif
#endif
static int bag_program_status = 4;
static uint64_t bag_stack_bytes = 0;
#ifdef _WIN32
static DWORD WINAPI bag_program_thread(LPVOID unused) {
    (void)unused;
    bag_stack_floor = bag_stack_ptr() - (uintptr_t)bag_stack_bytes + (uintptr_t)(bag_stack_bytes / 16);
    bag_program_status = bag_program();
    return 0;
}
int main(void) {
    for (bag_stack_bytes = BAG_STACK_RESERVE; bag_stack_bytes >= (UINT64_C(1) << 24); bag_stack_bytes /= 2) {
        HANDLE t = CreateThread(NULL, (SIZE_T)bag_stack_bytes, bag_program_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (t != NULL) {
            WaitForSingleObject(t, INFINITE);
            CloseHandle(t);
            return bag_program_status;
        }
    }
    bag_frame_resource_fail();
}
#else
static void *bag_program_thread(void *unused) {
    (void)unused;
    bag_program_status = bag_program();
    return NULL;
}
int main(void) {
    for (bag_stack_bytes = BAG_STACK_RESERVE; bag_stack_bytes >= (UINT64_C(1) << 24); bag_stack_bytes /= 2) {
        pthread_attr_t attr;
        pthread_t t;
        void *base = mmap(NULL, (size_t)bag_stack_bytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
        if (base == MAP_FAILED) continue;
        pthread_attr_init(&attr);
        bag_stack_floor = (uintptr_t)base + (uintptr_t)(bag_stack_bytes / 16);
        if (pthread_attr_setstack(&attr, base, (size_t)bag_stack_bytes) == 0 && pthread_create(&t, &attr, bag_program_thread, NULL) == 0) {
            pthread_join(t, NULL);
            return bag_program_status;
        }
        pthread_attr_destroy(&attr);
        munmap(base, (size_t)bag_stack_bytes);
    }
    bag_frame_resource_fail();
}
#endif
)";

// B3-02 (ADR-0019 D4): the heap runtime, emitted only for modules that use
// owned buffers, so the C of every other program is unchanged. It is spliced
// into kRuntime at @HEAP_DECLS@ (before bag_trap, which sweeps the live list at
// @HEAP_SWEEP@) and appended after it (the allocator, which can trap).
constexpr const char *kHeapDecls = R"(#include <stddef.h>

/* B3-02 §6.1, ADR-0019 D4: owned buffers. Each one has a header on the list of
 * live buffers, so a trap can release them all. bag_heap_used counts element
 * bytes only, against the abstract capacity H; headers are runtime overhead. */
#define BAG_HEAP_CAPACITY UINT64_C(16777216)
typedef union bag_buf {
    struct {
        union bag_buf *prev, *next;
        uint64_t bytes;
    } h;
#if defined(_MSC_VER) && !defined(__clang__)
    /* MSVC's UCRT <stddef.h> omits max_align_t in C11 mode (D-42); match 2 * sizeof(void *). */
    _Alignas(sizeof(void *) * 2) unsigned char align[sizeof(void *) * 2];
#else
    max_align_t align;
#endif
} bag_buf;
static bag_buf *bag_heap_live = NULL;
static uint64_t bag_heap_used = 0;

)";
constexpr const char *kHeapSweep = R"(    while (bag_heap_live != NULL) {
        bag_buf *b = bag_heap_live;
        bag_heap_live = b->h.next;
        free(b);
    }
)";
constexpr const char *kHeapRuntime = R"(
/* B3-02 §6.2: room for n elements of `size` bytes, or NULL with *err = 1
 * (Alloc.EXHAUSTED) exactly when the abstract capacity would be exceeded. A
 * negative n traps first. The capacity check divides instead of multiplying,
 * so no size computation can overflow (ADR-0018 D6). A host that cannot supply
 * memory within the capacity is a resource failure, as for frames: exit 4. */
static void *bag_heap_alloc(int64_t n, uint64_t size, uint8_t *err) {
    bag_buf *b;
    uint64_t bytes;
    if (n < 0) bag_trap("BOUNDS");
    if ((uint64_t)n > (BAG_HEAP_CAPACITY - bag_heap_used) / size) {
        *err = 1;
        return NULL;
    }
    bytes = (uint64_t)n * size; /* at most BAG_HEAP_CAPACITY */
    b = (bag_buf *)malloc(sizeof(bag_buf) + (size_t)bytes);
    if (b == NULL) {
        fputs("bag runtime: the host could not supply memory for an owned buffer\n", stderr);
        exit(4);
    }
    b->h.prev = NULL;
    b->h.next = bag_heap_live;
    b->h.bytes = bytes;
    if (bag_heap_live != NULL) bag_heap_live->h.prev = b;
    bag_heap_live = b;
    bag_heap_used += bytes;
    *err = 0;
    return b + 1;
}

/* B3-02 §6.3: a drop. NULL is an empty owner slot (moved, dropped, or a failed alloc). */
static void bag_heap_free(void *p) {
    bag_buf *b;
    if (p == NULL) return;
    b = (bag_buf *)p - 1;
    if (b->h.prev != NULL) {
        b->h.prev->h.next = b->h.next;
    } else {
        bag_heap_live = b->h.next;
    }
    if (b->h.next != NULL) b->h.next->h.prev = b->h.prev;
    bag_heap_used -= b->h.bytes;
    free(b);
}

/* ADR-0019 D4: an owner slot or owned temporary: (pointer, length); p == NULL is empty. */
struct bag_own_i64 { int64_t *p; int64_t n; };
struct bag_own_u8 { uint8_t *p; int64_t n; };
struct bag_own_u16 { uint16_t *p; int64_t n; };
struct bag_own_u32 { uint32_t *p; int64_t n; };
struct bag_own_u64 { uint64_t *p; int64_t n; };
struct bag_own_b { bool *p; int64_t n; };
)";

constexpr const char *kHeapRuntimeGeneral = R"(
/* C-02 experiment: host-addressable allocation with an optional test budget. */
static void *bag_heap_alloc(int64_t n, uint64_t size, uint8_t *err) {
    bag_buf *b;
    uint64_t bytes;
    if (n < 0) bag_trap("BOUNDS");
    if ((uint64_t)n > ((uint64_t)SIZE_MAX - sizeof(bag_buf)) / size) {
        *err = 1;
        return NULL;
    }
    bytes = (uint64_t)n * size;
    if (bag_heap_used > UINT64_MAX - bytes ||
        (BAG_ALLOCATION_BUDGET != UINT64_MAX &&
         (bag_heap_used > BAG_ALLOCATION_BUDGET || bytes > BAG_ALLOCATION_BUDGET - bag_heap_used))) {
        *err = 1;
        return NULL;
    }
    b = (bag_buf *)malloc(sizeof(bag_buf) + (size_t)bytes);
    if (b == NULL) {
        *err = 1;
        return NULL;
    }
    b->h.prev = NULL;
    b->h.next = bag_heap_live;
    b->h.bytes = bytes;
    if (bag_heap_live != NULL) bag_heap_live->h.prev = b;
    bag_heap_live = b;
    bag_heap_used += bytes;
    *err = 0;
    return b + 1;
}

/* A drop releases the live abstract bytes and the host allocation. */
static void bag_heap_free(void *p) {
    bag_buf *b;
    if (p == NULL) return;
    b = (bag_buf *)p - 1;
    if (b->h.prev != NULL) b->h.prev->h.next = b->h.next;
    else bag_heap_live = b->h.next;
    if (b->h.next != NULL) b->h.next->h.prev = b->h.prev;
    bag_heap_used -= b->h.bytes;
    free(b);
}

struct bag_own_i64 { int64_t *p; int64_t n; };
struct bag_own_u8 { uint8_t *p; int64_t n; };
struct bag_own_u16 { uint16_t *p; int64_t n; };
struct bag_own_u32 { uint32_t *p; int64_t n; };
struct bag_own_u64 { uint64_t *p; int64_t n; };
struct bag_own_b { bool *p; int64_t n; };
)";

constexpr const char *kTrapOut = "    if (printf(\"trap %s\\n\", kind) < 0 || fflush(stdout) != 0) bag_io_fail();\n";
// B8-CORE §7.5, §9.1 (W5, D-18): a plain program writes only its outcome line, on standard output.
// A closed pipe or the file-size limit there is a host write failure too: exit 4, not SIGPIPE.
constexpr const char *kNoIoDecls = R"(/* B8-CORE 7.5, 9.1: the outcome line goes to standard output. A write to a closed pipe or
 * past the file-size limit is a host write failure (exit 4), so main ignores SIGPIPE and SIGXFSZ. */
#include <signal.h>

_Noreturn static void bag_io_fail(void) {
    fputs("bag runtime: cannot write output\n", stderr);
    exit(4);
}

)";
// B8-CORE §9.2: an I/O program reports its outcome on standard error.
constexpr const char *kIoDecls = R"(/* B8-CORE §7.5 (B-01): a write to a closed pipe or past the file-size limit is a
 * host write failure (exit 4), so main ignores SIGPIPE and SIGXFSZ where they exist. */
#include <signal.h>

/* B8-CORE §9.2: err is non-empty and does not end in LF. */
static int bag_err_open = 0;

/* B8-CORE §7.5: a host output failure is a resource failure, never an outcome. */
_Noreturn static void bag_io_fail(void) {
    fputs("bag runtime: cannot write output\n", stderr);
    exit(4);
}

/* B8-CORE §9.2: the outcome line, after any program output (Luna B8-01b review #2, #3). */
static void bag_io_outcome(const char *line) {
    if (fflush(stdout) != 0) bag_io_fail();
    if (bag_err_open && fputc('\n', stderr) == EOF) bag_io_fail();
    if (fputs(line, stderr) == EOF || fflush(stderr) != 0) bag_io_fail();
}

)";
constexpr const char *kIoTrapOut = R"(    {
        char line[48];
        snprintf(line, sizeof line, "trap %s\n", kind);
        bag_io_outcome(line);
    }
)";
constexpr const char *kIoRuntime = R"(
/* B8-CORE §7.5: the standard streams. A read fills min(len, remaining) bytes,
 * hiding short host reads; a host failure is a resource failure (exit 4).
 * B8-CORE §7.6: a non-empty read first delivers the buffered standard output. */
static int64_t bag_io_read(struct bag_slice_u8 b) {
    int64_t k = 0;
    if (b.n > 0 && fflush(stdout) != 0) bag_io_fail();
    while (k < b.n) {
        size_t got = fread(b.p + k, 1, (size_t)(b.n - k), stdin);
        if (got == 0) {
            if (ferror(stdin)) {
                fputs("bag runtime: cannot read standard input\n", stderr);
                exit(4);
            }
            break;
        }
        k += (int64_t)got;
    }
    return k;
}

static int64_t bag_io_write(int to_err, struct bag_slice_u8 b) {
    FILE *f = to_err ? stderr : stdout;
    if (b.n > 0 && fwrite(b.p, 1, (size_t)b.n, f) != (size_t)b.n) bag_io_fail();
    if (to_err && b.n > 0) bag_err_open = b.p[b.n - 1] != '\n';
    return b.n;
}
)";

// B8-CORE §4.9 (B-03, ADR-0028): the host-service primitives, one block per
// service, after a common block. ASCII only: selfhost/src/54-runtime.bag holds
// the same text, generated from these strings by tools/io/gen_sys_runtime.py.
constexpr const char *kSysCommon = R"(
/* B8-CORE 4.9 (B-03): host services. A primitive's result >= 0 is its value; -k is
 * Sys category k: 1 NOT_FOUND 2 DENIED 3 EXISTS 4 INVALID 5 LIMIT 6 NO_SPACE
 * 7 BROKEN 8 UNSUPPORTED 9 IO (ADR-0028 4.7). */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static int64_t bag_sys_err(void) {
    switch (GetLastError()) {
    case 2: case 3: case 267: return -1;
    case 5: case 32: return -2;
    case 80: case 183: return -3;
    case 87: case 123: case 161: case 206: return -4;
    case 4: case 8: return -5;
    case 39: case 112: return -6;
    case 109: case 232: return -7;
    case 1: return -8;
    default: return -9;
    }
}
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
static int64_t bag_sys_err(void) {
    switch (errno) {
    case ENOENT: case ENOTDIR: return -1;
    case EACCES: case EPERM: case EROFS: return -2;
    case EEXIST: return -3;
    case EINVAL: case EISDIR: case ENAMETOOLONG: return -4;
    case EMFILE: case ENFILE: case EFBIG: return -5;
    case ENOSPC: return -6;
#ifdef EDQUOT
    case EDQUOT: return -6;
#endif
    case EPIPE: return -7;
    case ENOTTY: return -8;
    default: return -9;
    }
}
#endif
)";

constexpr const char *kSysFiles = R"(
/* files: a path is 1..4096 bytes without byte 0 (UTF-8 on Windows); else INVALID. A path ending in
 * a separator (/, and \ on Windows) names a directory, so it is INVALID too, on every host and for
 * every operation (W5, D-41). */
#ifdef _WIN32
static int64_t bag_sys_path(struct bag_slice_u8 p, wchar_t *out) {
    int64_t k;
    int w;
    if (p.n <= 0 || p.n > 4096) return -4;
    for (k = 0; k < p.n; k++)
        if (p.p[k] == 0) return -4;
    if (p.p[p.n - 1] == '/' || p.p[p.n - 1] == 92) return -4;  /* names a directory (B8-CORE 4.9.1) */
    w = MultiByteToWideChar(65001, 8, (const char *)p.p, (int)p.n, out, 4096);  /* CP_UTF8, MB_ERR_INVALID_CHARS */
    if (w <= 0) return -4;
    out[w] = 0;
    return 0;
}

/* A path whose full form reaches MAX_PATH (260) is used in its \\?\ form, which Windows does not
 * limit to MAX_PATH; a shorter one is used as written, so nothing else changes. A device or
 * already-prefixed path is used as written. */
static wchar_t bag_sys_full[32776];
static const wchar_t *bag_sys_long(const wchar_t *name) {
    static const wchar_t unc[7] = {92, 92, 63, 92, 85, 78, 67}, local[4] = {92, 92, 63, 92};
    wchar_t *f = bag_sys_full + 8;
    DWORD n = GetFullPathNameW(name, 32760, f, NULL);
    int k;
    if (n < 260 || n >= 32760) return name;
    if (f[0] == 92 && f[1] == 92) {
        if (f[2] == 63 || f[2] == 46) return name;
        for (k = 0; k < 7; k++) bag_sys_full[2 + k] = unc[k];  /* \\server\share: \\?\UNC\server\share */
        return bag_sys_full + 2;
    }
    for (k = 0; k < 4; k++) bag_sys_full[4 + k] = local[k];
    return bag_sys_full + 4;
}

static int64_t bag_sys_open_err(const wchar_t *name) {
    int64_t r = bag_sys_err();
    DWORD a = GetFileAttributesW(name);
    if (r == -2 && a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return -4;
    return r;
}

static int64_t bag_sys_file_size(struct bag_slice_u8 path) {
    wchar_t name[4097];
    WIN32_FILE_ATTRIBUTE_DATA d;
    int64_t r = bag_sys_path(path, name);
    if (r < 0) return r;
    if (!GetFileAttributesExW(bag_sys_long(name), GetFileExInfoStandard, &d)) return bag_sys_err();
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return -4;
    return (int64_t)(((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow);
}

static int64_t bag_sys_file_read(struct bag_slice_u8 path, int64_t off, struct bag_slice_u8 b) {
    wchar_t name[4097];
    int64_t r = bag_sys_path(path, name), k = 0;
    HANDLE h;
    LARGE_INTEGER at;
    const wchar_t *w;
    if (r < 0) return r;
    if (off < 0) return -4;
    w = bag_sys_long(name);
    h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return bag_sys_open_err(w);
    /* At or past the end the result is 0, whatever the host would say of seeking there
     * (B8-CORE 4.9.1; W5, D-09). */
    if (!GetFileSizeEx(h, &at)) {
        r = bag_sys_err();
        CloseHandle(h);
        return r;
    }
    if (off >= at.QuadPart) {
        CloseHandle(h);
        return 0;
    }
    at.QuadPart = off;
    if (!SetFilePointerEx(h, at, NULL, FILE_BEGIN)) {
        r = bag_sys_err();
        CloseHandle(h);
        return r;
    }
    while (k < b.n) {
        DWORD got = 0, want = (DWORD)(b.n - k > 1073741824 ? 1073741824 : b.n - k);
        if (!ReadFile(h, b.p + k, want, &got, NULL)) {
            r = bag_sys_err();
            CloseHandle(h);
            return r;
        }
        if (got == 0) break;
        k += got;
    }
    CloseHandle(h);
    return k;
}

static int64_t bag_sys_file_write(struct bag_slice_u8 path, struct bag_slice_u8 b, int64_t mode) {
    wchar_t name[4097];
    int64_t r = bag_sys_path(path, name), k = 0;
    HANDLE h;
    const wchar_t *w;
    if (r < 0) return r;
    if (mode < 0 || mode > 2) return -4;
    w = bag_sys_long(name);
    h = CreateFileW(w, mode == 2 ? FILE_APPEND_DATA : GENERIC_WRITE, 0, NULL,
                    mode == 0 ? CREATE_NEW : mode == 1 ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return bag_sys_open_err(w);
    while (k < b.n) {
        DWORD put = 0, want = (DWORD)(b.n - k > 1073741824 ? 1073741824 : b.n - k);
        if (!WriteFile(h, b.p + k, want, &put, NULL) || put == 0) {
            r = bag_sys_err();
            CloseHandle(h);
            return r;
        }
        k += put;
    }
    if (!CloseHandle(h)) return bag_sys_err();
    return k;
}
#else
static int64_t bag_sys_path(struct bag_slice_u8 p, char *out) {
    int64_t k;
    if (p.n <= 0 || p.n > 4096) return -4;
    if (p.p[p.n - 1] == '/') return -4;  /* names a directory (B8-CORE 4.9.1) */
    for (k = 0; k < p.n; k++) {
        if (p.p[k] == 0) return -4;
        out[k] = (char)p.p[k];
    }
    out[p.n] = 0;
    return 0;
}

static int64_t bag_sys_file_size(struct bag_slice_u8 path) {
    char name[4097];
    struct stat st;
    int64_t r = bag_sys_path(path, name);
    if (r < 0) return r;
    if (stat(name, &st) != 0) return bag_sys_err();
    if (!S_ISREG(st.st_mode)) return -4;
    return (int64_t)st.st_size;
}

static int64_t bag_sys_file_read(struct bag_slice_u8 path, int64_t off, struct bag_slice_u8 b) {
    char name[4097];
    int64_t r = bag_sys_path(path, name), k = 0;
    int fd;
    struct stat st;
    if (r < 0) return r;
    if (off < 0) return -4;
    fd = open(name, O_RDONLY);
    if (fd < 0) return bag_sys_err();
    /* A directory is INVALID however long b is; at or past the end the result is 0, whatever
     * the host would say of seeking there (B8-CORE 4.9.1). */
    if (fstat(fd, &st) != 0) {
        r = bag_sys_err();
        close(fd);
        return r;
    }
    if (!S_ISREG(st.st_mode) || off >= (int64_t)st.st_size) {
        close(fd);
        return S_ISREG(st.st_mode) ? 0 : -4;
    }
    if (lseek(fd, (off_t)off, SEEK_SET) < 0) {
        r = bag_sys_err();
        close(fd);
        return r;
    }
    while (k < b.n) {
        ssize_t got = read(fd, b.p + k, (size_t)(b.n - k));
        if (got < 0 && errno == EINTR) continue;
        if (got < 0) {
            r = bag_sys_err();
            close(fd);
            return r;
        }
        if (got == 0) break;
        k += got;
    }
    close(fd);
    return k;
}

static int64_t bag_sys_file_write(struct bag_slice_u8 path, struct bag_slice_u8 b, int64_t mode) {
    char name[4097];
    int64_t r = bag_sys_path(path, name), k = 0;
    int fd;
    if (r < 0) return r;
    if (mode < 0 || mode > 2) return -4;
    fd = open(name, mode == 0 ? O_WRONLY | O_CREAT | O_EXCL : mode == 1 ? O_WRONLY | O_CREAT | O_TRUNC : O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd < 0) {
        struct stat st;
        r = bag_sys_err();
        if (r == -3 && stat(name, &st) == 0 && S_ISDIR(st.st_mode)) return -4;  /* a directory: INVALID on every host */
        return r;
    }
    while (k < b.n) {
        ssize_t put = write(fd, b.p + k, (size_t)(b.n - k));
        if (put < 0 && errno == EINTR) continue;
        if (put <= 0) {
            r = put < 0 ? bag_sys_err() : -9;
            close(fd);
            return r;
        }
        k += put;
    }
    if (close(fd) != 0) return bag_sys_err();
    return k;
}
#endif
)";

constexpr const char *kSysClock = R"(
/* clock: monotonic nanoseconds from an arbitrary origin; sleep until a clock value. */
#ifdef _WIN32
static int64_t bag_sys_clock_ns(void) {
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (c.QuadPart / f.QuadPart) * 1000000000 + (c.QuadPart % f.QuadPart) * 1000000000 / f.QuadPart;
}

static int64_t bag_sys_sleep_until_ns(int64_t t) {
    int64_t now = bag_sys_clock_ns();
    while (now < t) {
        int64_t ms = (t - now + 999999) / 1000000;
        Sleep(ms > 1000000 ? 1000000 : (DWORD)ms);
        now = bag_sys_clock_ns();
    }
    return now;
}
#else
static int64_t bag_sys_clock_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

static int64_t bag_sys_sleep_until_ns(int64_t t) {
    struct timespec ts;
    if (t > 0) {
        ts.tv_sec = (time_t)(t / 1000000000);
        ts.tv_nsec = (long)(t % 1000000000);
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR) {
        }
    }
    return bag_sys_clock_ns();
}
#endif
)";

constexpr const char *kSysConsole = R"(
/* console: raw mode of a terminal on stdin, restored at every exit (atexit); a poll
 * delivers stdout first (B8-CORE 7.6) and returns the input bytes available now. */
static int bag_console_is_raw = 0;
static int bag_console_hooked = 0;
#ifdef _WIN32
static DWORD bag_console_saved;

static void bag_console_restore(void) {
    if (bag_console_is_raw) SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), bag_console_saved);
    bag_console_is_raw = 0;
}

static int64_t bag_sys_console_raw(int64_t on) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode;
    if (!GetConsoleMode(h, &mode)) return -8;
    if (!on) {
        bag_console_restore();
        return 0;
    }
    if (!bag_console_is_raw) bag_console_saved = mode;
    if (!bag_console_hooked) bag_console_hooked = atexit(bag_console_restore) == 0;
    if (!SetConsoleMode(h, bag_console_saved & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT | ENABLE_PROCESSED_INPUT)))
        return bag_sys_err();
    bag_console_is_raw = 1;
    return 0;
}

static int64_t bag_sys_console_poll(struct bag_slice_u8 b) {
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode, n = 0, got = 0;
    int64_t k = 0;
    if (b.n == 0) return 0;
    if (fflush(stdout) != 0) bag_io_fail();
    if (GetConsoleMode(h, &mode)) {
        INPUT_RECORD e;
        while (k < b.n && GetNumberOfConsoleInputEvents(h, &n) && n > 0) {
            if (!ReadConsoleInputW(h, &e, 1, &n) || n == 0) break;
            if (e.EventType == KEY_EVENT && e.Event.KeyEvent.bKeyDown && e.Event.KeyEvent.uChar.UnicodeChar > 0 &&
                e.Event.KeyEvent.uChar.UnicodeChar < 128)
                b.p[k++] = (uint8_t)e.Event.KeyEvent.uChar.UnicodeChar;
        }
        return k;
    }
    if (GetFileType(h) == FILE_TYPE_PIPE) {
        if (!PeekNamedPipe(h, NULL, 0, NULL, &n, NULL)) return GetLastError() == 109 ? 0 : bag_sys_err();
        if (n == 0) return 0;
    } else {
        n = 1073741824;
    }
    if ((int64_t)n > b.n) n = (DWORD)b.n;
    if (!ReadFile(h, b.p, n, &got, NULL)) return GetLastError() == 109 ? 0 : bag_sys_err();
    return (int64_t)got;
}
#else
static struct termios bag_console_saved;

static void bag_console_restore(void) {
    if (bag_console_is_raw) tcsetattr(0, TCSANOW, &bag_console_saved);
    bag_console_is_raw = 0;
}

static int64_t bag_sys_console_raw(int64_t on) {
    struct termios t;
    if (tcgetattr(0, &t) != 0) return errno == ENOTTY ? -8 : bag_sys_err();
    if (!on) {
        bag_console_restore();
        return 0;
    }
    if (!bag_console_is_raw) bag_console_saved = t;
    if (!bag_console_hooked) bag_console_hooked = atexit(bag_console_restore) == 0;
    t = bag_console_saved;
    t.c_iflag &= ~(tcflag_t)(ICRNL | IXON | BRKINT | INPCK | ISTRIP);
    t.c_lflag &= ~(tcflag_t)(ECHO | ICANON | ISIG | IEXTEN);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(0, TCSANOW, &t) != 0) return bag_sys_err();
    bag_console_is_raw = 1;
    return 0;
}

static int64_t bag_sys_console_poll(struct bag_slice_u8 b) {
    struct pollfd p;
    ssize_t got;
    if (b.n == 0) return 0;
    if (fflush(stdout) != 0) bag_io_fail();
    p.fd = 0;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, 0) < 0) return errno == EINTR ? 0 : bag_sys_err();
    if (!(p.revents & (POLLIN | POLLHUP))) return 0;
    got = read(0, b.p, (size_t)b.n);
    if (got < 0) return errno == EINTR || errno == EAGAIN ? 0 : bag_sys_err();
    return (int64_t)got;
}
#endif
)";

constexpr const char *kSysWindow = R"(
/* window (B-04, B-05): one window of w x h pixels 0x00RRGGBB (rows top-down), on Windows
 * scaled by an integer factor; events in a 256-entry queue of (kind, key): kind 0 KEY_DOWN 1 KEY_UP
 * 2 CLOSE_REQUESTED 3 FOCUS_LOST; key codes as lib/sys/window.bag. */
#ifdef _WIN32
/* linked with user32 and gdi32 (bagc build adds them when the build allows window) */
#include <string.h>
static HWND bag_win = NULL;
static int64_t bag_win_w = 0, bag_win_h = 0;
static int bag_win_class = 0, bag_win_n = 0;
static uint8_t bag_win_ev[512];
static LPVOID bag_win_main_fiber = NULL, bag_win_pump_fiber = NULL;

static uint8_t bag_win_key(WPARAM vk) {
    if (vk >= 0x41 && vk <= 0x5A) return (uint8_t)(vk - 0x41 + 1);
    if (vk >= 0x30 && vk <= 0x39) return (uint8_t)(vk - 0x30 + 27);
    if (vk >= 0x70 && vk <= 0x7B) return (uint8_t)(vk - 0x70 + 49);
    switch (vk) {
    case 0x20: return 37;
    case 0x0D: return 38;
    case 0x1B: return 39;
    case 0x09: return 40;
    case 0x08: return 41;
    case 0x25: return 42;
    case 0x27: return 43;
    case 0x26: return 44;
    case 0x28: return 45;
    case 0x10: return 46;
    case 0x11: return 47;
    case 0x12: return 48;
    default: return 0;
    }
}

static void bag_win_push(uint8_t kind, uint8_t key) {
    if (bag_win_n < 256) {
        bag_win_ev[2 * bag_win_n] = kind;
        bag_win_ev[2 * bag_win_n + 1] = key;
        bag_win_n++;
    }
}

static LRESULT CALLBACK bag_win_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case 0x100: case 0x104:  /* WM_KEYDOWN, WM_SYSKEYDOWN: not auto-repeats */
        if (!(l & 0x40000000)) bag_win_push(0, bag_win_key(w));
        break;
    case 0x101: case 0x105:  /* WM_KEYUP, WM_SYSKEYUP */
        bag_win_push(1, bag_win_key(w));
        break;
    case 0x10:  /* WM_CLOSE: an event; the program decides */
        bag_win_push(2, 0);
        return 0;
    case 0x8:  /* WM_KILLFOCUS */
        bag_win_push(3, 0);
        break;
    case 0x112:  /* WM_SYSCOMMAND: SC_KEYMENU (F10, a lone Alt) would enter the modal menu loop */
        if ((w & 0xFFF0) == 0xF100) return 0;
        break;
    case 0x113:  /* WM_TIMER: the program goes on, and the loop that dispatched it (moving, sizing, a menu) at the next poll */
        SwitchToFiber(bag_win_main_fiber);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* The message loop has its own fiber, so that a modal loop of Windows inside it does not stop the program. */
static VOID CALLBACK bag_win_pump_run(LPVOID unused) {
    MSG msg;
    (void)unused;
    for (;;) {
        if (!PeekMessageW(&msg, NULL, 0, 0, 1)) SwitchToFiber(bag_win_main_fiber);
        else DispatchMessageW(&msg);
    }
}

static void bag_win_pump(void) {
    SwitchToFiber(bag_win_pump_fiber);
}

static void bag_win_cleanup(void) {  /* every exit (ADR-0028 §7) */
    if (bag_win) DestroyWindow(bag_win);
    bag_win = NULL;
}

static int64_t bag_sys_window_open(int64_t w, int64_t h, struct bag_slice_u8 title) {
    wchar_t name[4097];
    int64_t k, s;
    int n = 0;
    RECT r;
    if (w <= 0 || h <= 0) return -4;
    if (w > 4096 || h > 4096 || bag_win) return -5;
    if (title.n > 4096) return -4;
    for (k = 0; k < title.n; k++)
        if (title.p[k] == 0) return -4;
    if (title.n > 0) {
        n = MultiByteToWideChar(65001, 8, (const char *)title.p, (int)title.n, name, 4096);
        if (n <= 0) return -4;
    }
    name[n] = 0;
    if (!bag_win_class) {
        WNDCLASSEXW c;
        if (!bag_win_main_fiber) bag_win_main_fiber = ConvertThreadToFiber(NULL);
        if (!bag_win_main_fiber) return bag_sys_err();
        if (!bag_win_pump_fiber) bag_win_pump_fiber = CreateFiber(0, bag_win_pump_run, NULL);
        if (!bag_win_pump_fiber) return bag_sys_err();
        memset(&c, 0, sizeof c);
        c.cbSize = sizeof c;
        c.lpfnWndProc = bag_win_proc;
        c.hInstance = GetModuleHandleW(NULL);
        c.hCursor = LoadCursorW(NULL, (LPCWSTR)(uintptr_t)32512);
        c.lpszClassName = L"BagLangWindow";
        if (!RegisterClassExW(&c)) return bag_sys_err();
        bag_win_class = 1;
        atexit(bag_win_cleanup);
    }
    s = 1280 / w;
    r.left = 0;
    r.top = 0;
    r.right = 0;
    r.bottom = 0;
    AdjustWindowRect(&r, 0xCF0000, FALSE);  /* the frame alone */
    {
        RECT a;  /* B-04 W8: no larger than the primary monitor's work area holds */
        int64_t fit;
        if (SystemParametersInfoW(0x30, 0, &a, 0)) {  /* SPI_GETWORKAREA */
            fit = ((int64_t)a.right - a.left - (r.right - r.left)) / w;
            if (fit < s) s = fit;
            fit = ((int64_t)a.bottom - a.top - (r.bottom - r.top)) / h;
            if (fit < s) s = fit;
        }
    }
    if (s < 1) s = 1;
    if (s > 4) s = 4;
    r.left = 0;
    r.top = 0;
    r.right = (LONG)(w * s);
    r.bottom = (LONG)(h * s);
    AdjustWindowRect(&r, 0xCF0000, FALSE);  /* WS_OVERLAPPEDWINDOW */
    bag_win = CreateWindowExW(0, L"BagLangWindow", name, 0x10CF0000, (int)0x80000000, (int)0x80000000,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!bag_win) return bag_sys_err();
    if (!SetTimer(bag_win, 1, 10, NULL)) {  /* USER_TIMER_MINIMUM: the bound of a poll in a modal loop */
        int64_t e = bag_sys_err();
        DestroyWindow(bag_win);
        bag_win = NULL;
        return e;
    }
    bag_win_w = w;
    bag_win_h = h;
    bag_win_n = 0;
    bag_win_pump();
    return 0;
}

static int64_t bag_sys_window_present(struct bag_slice_u32 px) {
    BITMAPINFO bi;
    RECT r;
    HDC dc;
    if (!bag_win || px.n != bag_win_w * bag_win_h) return -4;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = (LONG)bag_win_w;
    bi.bmiHeader.biHeight = (LONG)-bag_win_h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    GetClientRect(bag_win, &r);
    dc = GetDC(bag_win);
    StretchDIBits(dc, 0, 0, r.right, r.bottom, 0, 0, (int)bag_win_w, (int)bag_win_h, px.p, &bi, 0, 0xCC0020);
    ReleaseDC(bag_win, dc);
    return 0;
}

static int64_t bag_sys_window_poll(struct bag_slice_u8 b) {
    int64_t k = b.n / 2;
    if (fflush(stdout) != 0) bag_io_fail();  /* delivers out first, as console_poll */
    if (!bag_win) return -4;
    bag_win_pump();
    if (k > bag_win_n) k = bag_win_n;
    memcpy(b.p, bag_win_ev, (size_t)(2 * k));
    memmove(bag_win_ev, bag_win_ev + 2 * k, (size_t)(2 * (bag_win_n - k)));
    bag_win_n -= (int)k;
    return k;
}

static int64_t bag_sys_window_close(void) {
    if (!bag_win) return -4;
    DestroyWindow(bag_win);
    bag_win = NULL;
    bag_win_pump();
    return 0;
}
#else
/* B-05 (ADR-0028 6.3, D6): a raw X11 client, as the native runtime's: local displays only,
 * a frame goes to a pixmap that is the window's background. */
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
static int bag_x_fd = -1, bag_x_open = 0, bag_x_hooked = 0, bag_x_n = 0, bag_x_abstract = 0;
static int64_t bag_x_w = 0, bag_x_h = 0, bag_x_rows = 0;
static uint32_t bag_x_root, bag_x_wid, bag_x_pix, bag_x_gc, bag_x_protocols, bag_x_delete, bag_x_netname, bag_x_utf8;
static uint8_t bag_x_ev[512], bag_x_tab[256], bag_x_held[256];

static void bag_x_put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void bag_x_put32(uint8_t *p, uint32_t v) { bag_x_put16(p, v & 0xFFFF); bag_x_put16(p + 2, v >> 16); }
static uint32_t bag_x_get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static int64_t bag_x_conn_err(void) { return errno == ECONNRESET ? -7 : bag_sys_err(); }

static int64_t bag_x_send(const void *b, size_t n) {
    const char *p = b;
    while (n > 0) {
        ssize_t k = send(bag_x_fd, p, n, MSG_NOSIGNAL);
        if (k < 0) {
            if (errno == EINTR) continue;
            return bag_x_conn_err();
        }
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int64_t bag_x_recv(void *b, size_t n) {
    char *p = b;
    while (n > 0) {
        ssize_t k = read(bag_x_fd, p, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            return bag_x_conn_err();
        }
        if (k == 0) return -7;
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int bag_x_utf8_ok(const uint8_t *p, int64_t n) {
    int64_t k = 0;
    while (k < n) {
        uint8_t c = p[k], lo = 0x80, hi = 0xBF;
        int more;
        if (c == 0) return 0;
        if (c < 0x80) { k++; continue; }
        if (c >= 0xC2 && c <= 0xDF) more = 1;
        else if (c == 0xE0) { more = 2; lo = 0xA0; }
        else if (c == 0xED) { more = 2; hi = 0x9F; }
        else if (c >= 0xE1 && c <= 0xEF) more = 2;
        else if (c == 0xF0) { more = 3; lo = 0x90; }
        else if (c >= 0xF1 && c <= 0xF3) more = 3;
        else if (c == 0xF4) { more = 3; hi = 0x8F; }
        else return 0;
        if (n - k <= more) return 0;
        for (k++; more > 0; more--, k++) {
            if (p[k] < lo || p[k] > hi) return 0;
            lo = 0x80;
            hi = 0xBF;
        }
    }
    return 1;
}

/* Abstract sockets have no filesystem owner. Trust only a peer in this process's
 * effective-UID domain, and fail closed if Linux cannot return peer credentials. */
static int bag_x_peer_trusted(void) {
#ifdef __linux__
    int32_t peer[3] = {0, 0, 0};  /* pid, uid, gid: Linux struct ucred layout */
    socklen_t size = (socklen_t)sizeof peer;
    /* SO_PEERCRED is Linux-specific (17); the UID comes from the kernel. */
    if (getsockopt(bag_x_fd, SOL_SOCKET, 17, peer, &size) != 0 || size != sizeof peer) return 0;
    return peer[0] > 0 && (uid_t)peer[1] == geteuid();
#else
    return 0;
#endif
}

/* DISPLAY `:N` or `:N.S` only: the socket file, then the abstract socket of that name.
 * No DISPLAY, a remote form or no server is UNSUPPORTED. */
static int64_t bag_x_dial(const char **num, size_t *numlen) {
    const char *d = getenv("DISPLAY");
    struct sockaddr_un a;
    size_t k = 0;
    int rc;
    if (!d || d[0] != ':') return -8;
    d++;
    while (d[k] && d[k] != '.') {
        if (d[k] < '0' || d[k] > '9' || k >= 10) return -8;
        k++;
    }
    if (k == 0) return -8;
    if (d[k] == '.') {  /* `:N.S`: S is one or more digits, and nothing follows */
        size_t s = k + 1;
        while (d[s] >= '0' && d[s] <= '9') s++;
        if (s == k + 1 || d[s] != 0) return -8;
    }
    *num = d;
    *numlen = k;
    bag_x_abstract = 0;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, "/tmp/.X11-unix/X", 16);
    memcpy(a.sun_path + 16, d, k);
    bag_x_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bag_x_fd < 0) return bag_sys_err();
    do {
        rc = connect(bag_x_fd, (struct sockaddr *)&a, (socklen_t)(sizeof a.sun_family + 17 + k));
    } while (rc != 0 && errno == EINTR);
    if (rc != 0 && (errno == ENOENT || errno == ECONNREFUSED)) {
        memmove(a.sun_path + 1, a.sun_path, 16 + k);
        a.sun_path[0] = 0;
        bag_x_abstract = 1;
        do {
            rc = connect(bag_x_fd, (struct sockaddr *)&a, (socklen_t)(sizeof a.sun_family + 17 + k));
        } while (rc != 0 && errno == EINTR);
    }
    if (rc != 0) {
        int e = errno;
        int64_t r;
        close(bag_x_fd);
        errno = e;
        if (e == ENOENT || e == ECONNREFUSED) return -8;
        r = bag_sys_err();
        return r;
    }
    /* This check precedes authority-file parsing and the X11 setup write. */
    if (bag_x_abstract && !bag_x_peer_trusted()) {
        close(bag_x_fd);
        bag_x_fd = -1;
        return -2;  /* DENIED */
    }
    return 0;
}

static int bag_x_field(const uint8_t *b, size_t size, size_t *at, const uint8_t **f, size_t *len) {
    if (*at + 2 > size) return 0;
    *len = (size_t)b[*at] * 256 + b[*at + 1];
    *f = b + *at + 2;
    *at += 2 + *len;
    return *at <= size;
}

/* The cookie from $XAUTHORITY or $HOME/.Xauthority (its first 4096 bytes): the first
 * MIT-MAGIC-COOKIE-1 of a local or wild entry for this display. */
static int bag_x_cookie(const char *num, size_t numlen, uint8_t *cookie) {
    static char path[2400];
    static uint8_t b[4096];
    const char *e = getenv("XAUTHORITY");
    size_t size = 0, at = 0;
    int fd;
    if (e) {
        if (strlen(e) > 2300) return 0;
        strcpy(path, e);
    } else {
        e = getenv("HOME");
        if (!e || strlen(e) > 2300) return 0;
        strcpy(path, e);
        strcat(path, "/.Xauthority");
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    while (size < sizeof b) {
        ssize_t k = read(fd, b + size, sizeof b - size);
        if (k <= 0) break;
        size += (size_t)k;
    }
    close(fd);
    while (at + 2 <= size) {
        unsigned family = (unsigned)b[at] * 256 + b[at + 1];
        const uint8_t *f, *number, *name, *data;
        size_t fl, nl, nal, dl;
        at += 2;
        if (!bag_x_field(b, size, &at, &f, &fl) || !bag_x_field(b, size, &at, &number, &nl) ||
            !bag_x_field(b, size, &at, &name, &nal) || !bag_x_field(b, size, &at, &data, &dl)) return 0;
        if ((family == 256 || family == 65535) && (nl == 0 || (nl == numlen && memcmp(number, num, nl) == 0)) &&
            nal == 18 && memcmp(name, "MIT-MAGIC-COOKIE-1", 18) == 0 && dl == 16) {
            memcpy(cookie, data, 16);
            return 1;
        }
    }
    return 0;
}

)";

// The rest of kSysWindow, emitted right after it. MSVC limits one string literal to about
// 16 KiB (C2026), so a runtime piece that long is split here; gen_runtime.py checks the limit.
constexpr const char *kSysWindowRest = R"(static int64_t bag_x_setup(int have_cookie, const uint8_t *cookie, int *kmin, int *kmax) {
    static uint8_t b[4096];
    uint8_t q[48];
    size_t rest, got, screen;
    uint32_t mask, low, base;
    int64_t r;
    unsigned vendor, nf, k, found = 0;
    memset(q, 0, sizeof q);
    q[0] = 'l';
    q[2] = 11;
    if (have_cookie) {
        q[6] = 18;
        q[8] = 16;
        memcpy(q + 12, "MIT-MAGIC-COOKIE-1", 18);
        memcpy(q + 32, cookie, 16);
    }
    if ((r = bag_x_send(q, have_cookie ? 48 : 12)) < 0) return r;
    if ((r = bag_x_recv(q, 8)) < 0) return r;
    if (q[0] != 1) return -2;
    rest = 4 * ((size_t)q[6] + 256 * (size_t)q[7]);
    got = rest < sizeof b ? rest : sizeof b;
    if ((r = bag_x_recv(b, got)) < 0) return r;
    rest -= got;
    while (rest > 0) {
        size_t k2 = rest < 48 ? rest : 48;
        if ((r = bag_x_recv(q, k2)) < 0) return r;
        rest -= k2;
    }
    if (b[22] != 0) return -8;
    vendor = (unsigned)b[16] + 256 * (unsigned)b[17];
    nf = b[21];
    screen = 32 + ((vendor + 3) & ~3u) + 8 * (size_t)nf;
    if (screen + 40 > got) return -8;
    for (k = 0; k < nf; k++) {
        const uint8_t *f = b + screen - 8 * (size_t)nf + 8 * (size_t)k;
        if (f[0] == 24 && f[1] == 32) found = 1;
    }
    if (!found || b[screen + 38] != 24) return -8;
    bag_x_root = bag_x_get32(b + screen);
    *kmin = b[26];
    *kmax = b[27];
    base = bag_x_get32(b + 4);
    mask = bag_x_get32(b + 8);
    low = mask & (~mask + 1);
    bag_x_wid = base + low;
    bag_x_pix = base + 2 * low;
    bag_x_gc = base + 3 * low;
    bag_x_rows = (4 * ((int64_t)b[18] + 256 * (int64_t)b[19]) - 24) / (4 * bag_x_w);
    return bag_x_rows <= 0 ? -5 : 0;
}

static int64_t bag_x_intern(const char *name, uint32_t *atom) {
    uint8_t q[64], a[32];
    size_t n = strlen(name), p = (n + 3) / 4 * 4;
    int64_t r;
    memset(q, 0, sizeof q);
    q[0] = 16;
    bag_x_put16(q + 2, (uint32_t)(2 + p / 4));
    bag_x_put16(q + 4, (uint32_t)n);
    memcpy(q + 8, name, n);
    if ((r = bag_x_send(q, 8 + p)) < 0) return r;
    if ((r = bag_x_recv(a, 32)) < 0) return r;
    if (a[0] != 1) return -9;
    *atom = bag_x_get32(a + 8);
    return 0;
}

static uint8_t bag_x_key(uint32_t s) {
    if (s >= 0x61 && s <= 0x7A) return (uint8_t)(s - 0x61 + 1);
    if (s >= 0x41 && s <= 0x5A) return (uint8_t)(s - 0x41 + 1);
    if (s >= 0x30 && s <= 0x39) return (uint8_t)(s - 0x30 + 27);
    if (s >= 0xFFBE && s <= 0xFFC9) return (uint8_t)(s - 0xFFBE + 49);
    switch (s) {
    case 0x20: return 37;
    case 0xFF0D: return 38;
    case 0xFF1B: return 39;
    case 0xFF09: return 40;
    case 0xFF08: return 41;
    case 0xFF51: return 42;
    case 0xFF53: return 43;
    case 0xFF52: return 44;
    case 0xFF54: return 45;
    case 0xFFE1: case 0xFFE2: return 46;
    case 0xFFE3: case 0xFFE4: return 47;
    case 0xFFE9: case 0xFFEA: return 48;
    default: return 0;
    }
}

static int64_t bag_x_keymap(int kmin, int kmax) {
    uint8_t q[8], a[32], s[1024];
    int count = kmax - kmin + 1, k;
    int64_t r;
    size_t per;
    memset(bag_x_tab, 0, sizeof bag_x_tab);
    memset(bag_x_held, 0, sizeof bag_x_held);
    memset(q, 0, sizeof q);
    q[0] = 101;
    q[2] = 2;
    q[4] = (uint8_t)kmin;
    q[5] = (uint8_t)count;
    if ((r = bag_x_send(q, 8)) < 0) return r;
    if ((r = bag_x_recv(a, 32)) < 0) return r;
    if (a[0] != 1) return -9;
    per = 4 * (size_t)a[1];
    for (k = 0; k < count; k++) {
        if ((r = bag_x_recv(s, per)) < 0) return r;
        bag_x_tab[kmin + k] = per ? bag_x_key(bag_x_get32(s)) : 0;
    }
    return 0;
}

static int64_t bag_x_title(uint32_t property, struct bag_slice_u8 title) {
    uint8_t q[24], zero[4] = {0, 0, 0, 0};
    size_t words = ((size_t)title.n + 3) / 4;
    int64_t r;
    memset(q, 0, sizeof q);
    q[0] = 18;
    bag_x_put16(q + 2, (uint32_t)(6 + words));
    bag_x_put32(q + 4, bag_x_wid);
    bag_x_put32(q + 8, property);
    bag_x_put32(q + 12, bag_x_utf8);
    q[16] = 8;
    bag_x_put32(q + 20, (uint32_t)title.n);
    if ((r = bag_x_send(q, 24)) < 0) return r;
    if (title.n == 0) return 0;
    if ((r = bag_x_send(title.p, (size_t)title.n)) < 0) return r;
    return bag_x_send(zero, 4 * words - (size_t)title.n);
}

static int64_t bag_x_create(struct bag_slice_u8 title) {
    uint8_t q[40], a[32];
    int64_t r;
    memset(q, 0, sizeof q);
    q[0] = 53;
    q[1] = 24;
    q[2] = 4;
    bag_x_put32(q + 4, bag_x_pix);
    bag_x_put32(q + 8, bag_x_root);
    bag_x_put16(q + 12, (uint32_t)bag_x_w);
    bag_x_put16(q + 14, (uint32_t)bag_x_h);
    if ((r = bag_x_send(q, 16)) < 0) return r;
    memset(q, 0, sizeof q);
    q[0] = 55;
    q[2] = 4;
    bag_x_put32(q + 4, bag_x_gc);
    bag_x_put32(q + 8, bag_x_pix);
    if ((r = bag_x_send(q, 16)) < 0) return r;
    memset(q, 0, sizeof q);
    q[0] = 1;
    q[2] = 10;
    bag_x_put32(q + 4, bag_x_wid);
    bag_x_put32(q + 8, bag_x_root);
    bag_x_put16(q + 16, (uint32_t)bag_x_w);
    bag_x_put16(q + 18, (uint32_t)bag_x_h);
    q[22] = 1;
    bag_x_put32(q + 28, 0x801);  /* CWBackPixmap | CWEventMask */
    bag_x_put32(q + 32, bag_x_pix);
    bag_x_put32(q + 36, 0x200003);  /* KeyPress | KeyRelease | FocusChange */
    if ((r = bag_x_send(q, 40)) < 0) return r;
    memset(q, 0, sizeof q);
    q[0] = 18;
    q[2] = 7;
    bag_x_put32(q + 4, bag_x_wid);
    bag_x_put32(q + 8, bag_x_protocols);
    q[12] = 4;
    q[16] = 32;
    q[20] = 1;
    bag_x_put32(q + 24, bag_x_delete);
    if ((r = bag_x_send(q, 28)) < 0) return r;
    if ((r = bag_x_title(bag_x_netname, title)) < 0) return r;
    if ((r = bag_x_title(39, title)) < 0) return r;  /* WM_NAME */
    memset(q, 0, sizeof q);
    q[0] = 8;
    q[2] = 2;
    bag_x_put32(q + 4, bag_x_wid);
    q[8] = 43;  /* GetInputFocus: the round trip that reports a server error here */
    q[10] = 1;
    if ((r = bag_x_send(q, 12)) < 0) return r;
    for (;;) {
        if ((r = bag_x_recv(a, 32)) < 0) return r;
        if (a[0] == 0) return -9;
        if (a[0] == 1) return 0;
    }
}

static void bag_win_cleanup(void) {  /* every exit (ADR-0028 7) */
    if (bag_x_open) close(bag_x_fd);
    bag_x_open = 0;
}

static int64_t bag_sys_window_open(int64_t w, int64_t h, struct bag_slice_u8 title) {
    const char *num;
    size_t numlen;
    uint8_t cookie[16];
    int have, kmin = 0, kmax = 0;
    int64_t r;
    if (w <= 0 || h <= 0) return -4;
    if (w > 4096 || h > 4096 || bag_x_open) return -5;
    if (title.n > 4096 || !bag_x_utf8_ok(title.p, title.n)) return -4;
    bag_x_w = w;
    bag_x_h = h;
    if ((r = bag_x_dial(&num, &numlen)) < 0) return r;
    have = bag_x_cookie(num, numlen, cookie);
    r = bag_x_setup(have, cookie, &kmin, &kmax);
    if (r == 0) r = bag_x_intern("WM_PROTOCOLS", &bag_x_protocols);
    if (r == 0) r = bag_x_intern("WM_DELETE_WINDOW", &bag_x_delete);
    if (r == 0) r = bag_x_intern("_NET_WM_NAME", &bag_x_netname);
    if (r == 0) r = bag_x_intern("UTF8_STRING", &bag_x_utf8);
    if (r == 0) r = bag_x_keymap(kmin, kmax);
    if (r == 0) r = bag_x_create(title);
    if (r < 0) {
        close(bag_x_fd);
        return r;
    }
    bag_x_open = 1;
    bag_x_n = 0;
    if (!bag_x_hooked) bag_x_hooked = atexit(bag_win_cleanup) == 0;
    return 0;
}

static int64_t bag_sys_window_present(struct bag_slice_u32 px) {
    uint8_t q[24];
    int64_t y = 0, r;
    if (!bag_x_open || px.n != bag_x_w * bag_x_h) return -4;
    while (y < bag_x_h) {
        int64_t rows = bag_x_h - y < bag_x_rows ? bag_x_h - y : bag_x_rows;
        memset(q, 0, sizeof q);
        q[0] = 72;
        q[1] = 2;  /* ZPixmap */
        bag_x_put16(q + 2, (uint32_t)(6 + rows * bag_x_w));
        bag_x_put32(q + 4, bag_x_pix);
        bag_x_put32(q + 8, bag_x_gc);
        bag_x_put16(q + 12, (uint32_t)bag_x_w);
        bag_x_put16(q + 14, (uint32_t)rows);
        bag_x_put16(q + 18, (uint32_t)y);
        q[21] = 24;
        if ((r = bag_x_send(q, 24)) < 0) return r;
        if ((r = bag_x_send(px.p + y * bag_x_w, (size_t)(4 * rows * bag_x_w))) < 0) return r;
        y += rows;
    }
    memset(q, 0, sizeof q);
    q[0] = 61;
    q[2] = 4;
    bag_x_put32(q + 4, bag_x_wid);
    return bag_x_send(q, 16);  /* ClearArea: the window from its background */
}

static void bag_x_push(uint8_t kind, uint8_t key) {
    if (bag_x_n < 256) {
        bag_x_ev[2 * bag_x_n] = kind;
        bag_x_ev[2 * bag_x_n + 1] = key;
        bag_x_n++;
    }
}

static int bag_x_ready(void) {
    struct pollfd f;
    int k;
    f.fd = bag_x_fd;
    f.events = POLLIN;
    f.revents = 0;
    do {
        k = poll(&f, 1, 0);
    } while (k < 0 && errno == EINTR);
    return k;
}

/* Every event waiting. A repeat is a release and a press with one time stamp, or a press of a
 * key already down: neither is an event. */
static int64_t bag_x_pump(void) {
    uint8_t e[32], e2[32], skip[1024];
    int64_t r;
    int k;
    int have = 0;
    for (;;) {
        unsigned code;
        if (!have) {
            k = bag_x_ready();
            if (k < 0) return bag_x_conn_err();
            if (k == 0) return 0;
            if ((r = bag_x_recv(e, 32)) < 0) return r;
        }
        have = 0;
        code = e[0] & 127u;
        if (code == 2) {
            if (!bag_x_held[e[1]]) {
                bag_x_held[e[1]] = 1;
                bag_x_push(0, bag_x_tab[e[1]]);
            }
        } else if (code == 3) {
            k = bag_x_ready();
            if (k < 0) return bag_x_conn_err();
            if (k > 0) {
                if ((r = bag_x_recv(e2, 32)) < 0) return r;
                if ((e2[0] & 127u) == 2 && e2[1] == e[1] && memcmp(e2 + 4, e + 4, 4) == 0) continue;
                have = 1;
            }
            bag_x_held[e[1]] = 0;
            bag_x_push(1, bag_x_tab[e[1]]);
            if (have) memcpy(e, e2, 32);
        } else if (code == 10) {
            if (e[8] == 0) {
                memset(bag_x_held, 0, sizeof bag_x_held);
                bag_x_push(3, 0);
            }
        } else if (code == 33) {
            if (bag_x_get32(e + 8) == bag_x_protocols && bag_x_get32(e + 12) == bag_x_delete) bag_x_push(2, 0);
        } else if (code == 1 || code == 35) {
            size_t rest = 4 * (size_t)bag_x_get32(e + 4);
            while (rest > 0) {
                size_t part = rest < sizeof skip ? rest : sizeof skip;
                if ((r = bag_x_recv(skip, part)) < 0) return r;
                rest -= part;
            }
        }
    }
}

static int64_t bag_sys_window_poll(struct bag_slice_u8 b) {
    int64_t k = b.n / 2, r;
    if (fflush(stdout) != 0) bag_io_fail();
    if (!bag_x_open) return -4;
    if ((r = bag_x_pump()) < 0) return r;
    if (k > bag_x_n) k = bag_x_n;
    memcpy(b.p, bag_x_ev, (size_t)(2 * k));
    memmove(bag_x_ev, bag_x_ev + 2 * k, (size_t)(2 * (bag_x_n - k)));
    bag_x_n -= (int)k;
    return k;
}

static int64_t bag_sys_window_close(void) {
    if (!bag_x_open) return -4;
    close(bag_x_fd);
    bag_x_open = 0;
    return 0;
}
#endif
)";

// B8 (ADR-0024 D4): owned buffers of structs account the abstract element size
// (B8-CORE §4.3) but allocate the C size, which may include padding.
constexpr const char *kHeapRecRuntime = R"(
static void *bag_heap_alloc_rec(int64_t n, uint64_t size, uint64_t csize, uint8_t *err) {
    bag_buf *b;
    uint64_t bytes;
    if (n < 0) bag_trap("BOUNDS");
    if ((uint64_t)n > (BAG_HEAP_CAPACITY - bag_heap_used) / size) {
        *err = 1;
        return NULL;
    }
    bytes = (uint64_t)n * size; /* at most BAG_HEAP_CAPACITY */
    b = (bag_buf *)malloc(sizeof(bag_buf) + (size_t)((uint64_t)n * csize));
    if (b == NULL) {
        fputs("bag runtime: the host could not supply memory for an owned buffer\n", stderr);
        exit(4);
    }
    b->h.prev = NULL;
    b->h.next = bag_heap_live;
    b->h.bytes = bytes;
    if (bag_heap_live != NULL) bag_heap_live->h.prev = b;
    bag_heap_live = b;
    bag_heap_used += bytes;
    *err = 0;
    return b + 1;
}
)";

constexpr const char *kHeapRecRuntimeGeneral = R"(
static void *bag_heap_alloc_rec(int64_t n, uint64_t size, uint64_t csize, uint8_t *err) {
    bag_buf *b;
    uint64_t bytes;
    if (n < 0) bag_trap("BOUNDS");
    if ((uint64_t)n > (uint64_t)SIZE_MAX / size ||
        (uint64_t)n > ((uint64_t)SIZE_MAX - sizeof(bag_buf)) / csize) {
        *err = 1;
        return NULL;
    }
    bytes = (uint64_t)n * size;
    if (bag_heap_used > UINT64_MAX - bytes ||
        (BAG_ALLOCATION_BUDGET != UINT64_MAX &&
         (bag_heap_used > BAG_ALLOCATION_BUDGET || bytes > BAG_ALLOCATION_BUDGET - bag_heap_used))) {
        *err = 1;
        return NULL;
    }
    b = (bag_buf *)malloc(sizeof(bag_buf) + (size_t)((uint64_t)n * csize));
    if (b == NULL) {
        *err = 1;
        return NULL;
    }
    b->h.prev = NULL;
    b->h.next = bag_heap_live;
    b->h.bytes = bytes;
    if (bag_heap_live != NULL) bag_heap_live->h.prev = b;
    bag_heap_live = b;
    bag_heap_used += bytes;
    *err = 0;
    return b + 1;
}
)";

bool uses_heap(const ir::Module &m) {
    for (const auto &f : m.functions) {
        for (const auto &s : f.slots)
            if (s.ty.own) return true;
        for (const auto &t : f.temps)
            if (t.own) return true;
    }
    return false;
}

bool uses_struct_heap(const ir::Module &m) {
    for (const auto &f : m.functions)
        for (const auto &b : f.blocks)
            for (const auto &i : b.insts)
                if (i.op == Op::Alloc && i.ty.base == Base::Struct) return true;
    return false;
}

// B8-CORE §4.9: the host services whose primitives the module calls.
unsigned sys_services(const ir::Module &m) {
    unsigned s = 0;
    for (const auto &f : m.functions)
        for (const auto &b : f.blocks)
            for (const auto &i : b.insts)
                if (i.op == Op::Io)
                    if (const HostPrimitive *p = host_primitive(i.callee)) s |= p->service;
    return s;
}

std::string runtime(bool heap, bool io, bool general_profile, std::optional<std::uint64_t> allocation_budget_bytes,
                    std::optional<std::uint64_t> call_budget) {
    std::string r = kRuntime;
    auto put = [&](const std::string &mark, const char *with) { r.replace(r.find(mark), mark.size(), with); };
    const std::string general_decls = "#define BAG_CALL_BUDGET UINT64_C(" + std::to_string(call_budget.value_or(UINT64_MAX)) + ")\n" + kGeneralFrameDecls;
    put("@FRAME_DECLS@", general_profile ? general_decls.c_str() : kBoundedFrameDecls);
    put("@FRAME_SWEEP@", general_profile ? kGeneralFrameSweep : kBoundedFrameSweep);
    put("@FRAME_ALLOC@", general_profile ? "" : kBoundedFrameAlloc);
    std::string heap_decls;
    if (heap) {
        if (general_profile) {
            heap_decls += "#define BAG_ALLOCATION_BUDGET UINT64_C(" +
                          std::to_string(allocation_budget_bytes.value_or(UINT64_MAX)) + ")\n";
        }
        heap_decls += kHeapDecls;
    }
    put("@HEAP_DECLS@", heap_decls.c_str());
    put("@IO_DECLS@", io ? kIoDecls : kNoIoDecls);
    put("@HEAP_SWEEP@", heap ? kHeapSweep : "");
    put("@TRAP_OUT@", io ? kIoTrapOut : kTrapOut);
    if (heap) r += general_profile ? kHeapRuntimeGeneral : kHeapRuntime;
    if (io) r += kIoRuntime;
    return r;
}

// B8 (ADR-0024 D4): struct types in dependency order, with their slice and owner structs.
std::string struct_decls(const ir::Module &m, bool heap) {
    std::string out;
    if (m.structs.empty()) return out;
    out += "\n/* Structs (B8-CORE §4.3; layout unspecified, ADR-0024 D4). */\n";
    for (std::size_t k = 0; k < m.structs.size(); k++) {
        const std::string n = "S" + std::to_string(k);
        out += "struct bag_" + n + " {  /* " + m.structs[k].name + " */\n";
        for (std::size_t j = 0; j < m.structs[k].fields.size(); j++)
            out += "    " + c_value(m.structs[k].fields[j].second) + " f" + std::to_string(j) + ";  /* " +
                   m.structs[k].fields[j].first + " */\n";
        out += "};\n";
        out += "struct bag_slice_" + n + " { struct bag_" + n + " *p; int64_t n; };\n";
        if (heap) out += "struct bag_own_" + n + " { struct bag_" + n + " *p; int64_t n; };\n";
    }
    return out;
}

// Names of every runtime helper, referenced once from main() so that programs
// not using some of them still compile warning-free (-Wunused-function).
std::vector<std::string> helper_names() {
    std::vector<std::string> v = {"bag_add", "bag_sub", "bag_mul", "bag_neg", "bag_div", "bag_rem",
                                  "bag_from_i64", "bag_from_u64", "bag_to_i64", "bag_index", "bag_range"};
    for (const Base b : kUnsigned)
        for (const char *op : {"add", "sub", "mul", "div", "rem", "shl", "shr"})
            v.push_back(std::string("bag_") + op + "_" + tag(b));
    return v;
}

std::string label(const std::string &l) {
    std::string out = "L_";
    for (const char c : l) out += (c == '.' ? '_' : c);
    return out;
}

// C identifiers for source names: C11 guarantees only 63 significant initial
// characters (N1570 §5.2.4.1), so each name is the function's index plus a
// readable prefix of at most 40 characters: unique, and at most 56 characters.
std::string c_fn(std::size_t index, const std::string &name) {
    return "bag_fn_" + std::to_string(index) + "_" + name.substr(0, 40);
}
std::string c_frame(std::size_t index, const std::string &name) {
    return "bag_frame_" + std::to_string(index) + "_" + name.substr(0, 40);
}
struct Names {
    std::map<std::string, std::size_t> index;  // source function name -> position in the module
    [[nodiscard]] std::string fn(const std::string &name) const { return c_fn(index.at(name), name); }
    [[nodiscard]] std::string frame(const std::string &name) const { return c_frame(index.at(name), name); }
};

std::string signature(const ir::Function &f, const Names &names) {
    std::string s = "static " + c_type(f.ret) + " " + names.fn(f.name) + "(";
    for (std::size_t i = 0; i < f.nparams; i++) {
        if (i) s += ", ";
        s += c_type(f.slots[i].ty) + " p" + std::to_string(i);
    }
    if (f.fallible) s += std::string(f.nparams ? ", " : "") + "uint8_t *bag_err";  // ADR-0016 D6
    if (f.nparams == 0 && !f.fallible) s += "void";
    return s + ")";
}

// ADR-0016 D6: one array per C storage class. A scalar slot or temporary is one
// element; an array slot [N]T is N consecutive elements, so its storage is
// contiguous and fixed for the call. Slices have their own arrays.
struct Place {
    std::string key;        // the value storage key (tag, or S<sid> for a struct)
    bool slice = false;
    bool own = false;       // B3-02: an owner slot or owned temporary
    std::size_t index = 0;  // element index (start, for an array)
};

// Storage per key (ADR-0016 D6, extended by ADR-0024 D4 to struct keys).
struct FrameLayout {
    std::vector<Place> slot, temp;
    std::map<std::string, std::size_t> count, slices, owns;
};

FrameLayout layout_of(const ir::Function &f) {
    FrameLayout l;
    auto place = [&](const Ty &t, std::size_t n) {
        Place p{key(t), t.slice, t.own, 0};
        if (t.slice) {
            p.index = l.slices[p.key]++;
        } else if (t.own) {
            p.index = l.owns[p.key]++;
        } else {
            p.index = l.count[p.key];
            l.count[p.key] += n;
        }
        return p;
    };
    for (const auto &s : f.slots) l.slot.push_back(place(s.ty, s.array ? s.len : 1));
    for (const Ty &t : f.temps) l.temp.push_back(place(t, 1));
    return l;
}

std::string lvalue(const Place &p) {
    return std::string("F->") + (p.slice ? "s_" : p.own ? "o_" : "") + p.key + "[" + std::to_string(p.index) + "]";
}

void emit_frame_struct(const ir::Function &f, std::string &out, const Names &names, bool heap, std::size_t nstructs) {
    FrameLayout l = layout_of(f);
    auto n_of = [](std::map<std::string, std::size_t> &m, const std::string &k) { return std::to_string(m[k] ? m[k] : 1); };
    out += "struct " + names.frame(f.name) + " {  /* " + f.name + " */\n";
    for (const Base b : kValueBases) out += std::string("    ") + c_scalar(b) + " " + tag(b) + "[" + n_of(l.count, tag(b)) + "];\n";
    for (const Base b : kElemBases)
        out += std::string("    struct bag_slice_") + tag(b) + " s_" + tag(b) + "[" + n_of(l.slices, tag(b)) + "];\n";
    if (heap)  // zeroed with the frame: every owner slot starts empty
        for (const Base b : kElemBases)
            out += std::string("    struct bag_own_") + tag(b) + " o_" + tag(b) + "[" + n_of(l.owns, tag(b)) + "];\n";
    for (std::size_t k = 0; k < nstructs; k++) {  // B8: only the struct storage this frame uses
        const std::string sk = "S" + std::to_string(k);
        if (l.count.count(sk)) out += "    struct bag_" + sk + " " + sk + "[" + n_of(l.count, sk) + "];\n";
        if (l.slices.count(sk)) out += "    struct bag_slice_" + sk + " s_" + sk + "[" + n_of(l.slices, sk) + "];\n";
        if (l.owns.count(sk)) out += "    struct bag_own_" + sk + " o_" + sk + "[" + n_of(l.owns, sk) + "];\n";
    }
    out += "    /* slots:";
    for (std::size_t k = 0; k < f.slots.size(); k++) {
        const std::string lv = lvalue(l.slot[k]);
        out += " " + f.slots[k].name + "=" + lv.substr(3) + (f.slots[k].array ? "+" + std::to_string(f.slots[k].len) : "");
    }
    out += " */\n};\n\n";
}

std::string arith_helper(Op op, Base b) {
    const char *name = op == Op::Add ? "add" : op == Op::Sub ? "sub" : op == Op::Mul ? "mul" : op == Op::Div ? "div" : "rem";
    if (b == Base::I64) return std::string("bag_") + name;
    return std::string("bag_") + name + "_" + tag(b);
}

const char *cmp_c(Op op) {
    switch (op) {
    case Op::Lt: return "<";
    case Op::Le: return "<=";
    case Op::Gt: return ">";
    case Op::Ge: return ">=";
    case Op::Eq: return "==";
    case Op::Ne: return "!=";
    case Op::And: return "&";
    case Op::Or: return "|";
    case Op::Xor: return "^";
    default: return nullptr;
    }
}

// B3-CORE §7.5: the C expression for `v as to`, where v has type `from`.
std::string cast_c(Base from, Base to, const std::string &v) {
    if (to == Base::I64) {
        if (from == Base::I64) return v;
        return "bag_to_i64((uint64_t)" + v + ")";
    }
    const std::string conv = from == Base::I64 ? "bag_from_i64(" + v + ", " + c_max(to) + ")"
                                               : "bag_from_u64((uint64_t)" + v + ", " + c_max(to) + ")";
    return std::string("(") + c_scalar(to) + ")" + conv;
}

// ---- B5 (proposed; A2.9): the hosted reference foreign boundary -------------------------
//
// Imports become plain C prototypes with natural C types (records are the emitted C structs,
// whose layout is the C compiler's natural layout); buffers are (pointer, size_t) pairs. In
// library mode the module has no main: every extern "C" function with a body gets a
// status-form wrapper, and the runtime returns traps and resource failures to the export's
// caller through setjmp/longjmp instead of ending the host. The B9 native backend is the
// production implementation; this one may use different mechanisms but must keep the same
// observable statuses, buffer effects, ownership accounting and callback order.

// The C prelude of a library: before the runtime, so every helper may fail through it.
constexpr const char *kLibPrelude = R"LIB(/* B5 (proposed) hosted reference library runtime. */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#ifdef _MSC_VER
#pragma warning(disable : 4505)
#endif
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
static uint64_t bag_lib_tid(void) { return (uint64_t)GetCurrentThreadId() + 1; }
static int bag_lib_cas(volatile uint64_t *p, uint64_t want, uint64_t v) {
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, (LONG64)v, (LONG64)want) == want;
}
static void bag_lib_release(volatile uint64_t *p) { InterlockedExchange64((volatile LONG64 *)p, 0); }
#else
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>
static uint64_t bag_lib_tid(void) {
#ifdef SYS_gettid
    return (uint64_t)syscall(SYS_gettid);
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
}
static int bag_lib_cas(volatile uint64_t *p, uint64_t want, uint64_t v) {
    return __atomic_compare_exchange_n(p, &want, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
static void bag_lib_release(volatile uint64_t *p) { __atomic_store_n(p, 0, __ATOMIC_RELEASE); }
#endif

/* One per export activation, innermost first. A failure longjmps to the innermost. */
typedef struct bag_act {
    jmp_buf jb;
    struct bag_act *outer;
    int depth;
    void *frame_mark;
    uint64_t calls_mark;
    void *heap_mark;
    int borrows;
    int nb;
} bag_act;
static bag_act *bag_act_top = NULL;
static int32_t bag_act_status = 0;
_Noreturn static void bag_lib_fail(int32_t status) {
    bag_act_status = status;
    longjmp(bag_act_top->jb, 1);
}
_Noreturn static void bag_lib_exit(int code) {
    (void)code;
    bag_lib_fail(1); /* BAG_E_RESOURCE: the host could not supply memory */
}
static int bag_lib_quiet(const char *s, FILE *f) { (void)s; (void)f; return 0; } /* a library writes nothing */

/* Thread confinement (B5 section 8): one OS thread at a time, same-thread reentry. */
static volatile uint64_t bag_lib_owner = 0;
static int64_t bag_lib_active = 0;
static int bag_lib_inited = 0;
static int bag_lib_enter(void) {
    uint64_t me = bag_lib_tid();
    if (bag_lib_owner != me && !bag_lib_cas(&bag_lib_owner, 0, me)) return 0;
    bag_lib_active++;
    return 1;
}
static void bag_lib_leave(void) {
    if (--bag_lib_active == 0) bag_lib_release(&bag_lib_owner);
}

/* The active borrow table (64 entries; bit 63 of n marks []mut u8), as in the native runtime. */
#define BAG_BORROW_CAP 64
#define BAG_BORROW_MUT (UINT64_C(1) << 63)
static struct { uintptr_t p; uint64_t n; } bag_borrows[BAG_BORROW_CAP];
static int bag_borrow_count = 0;
static int bag_ranges_overlap(uintptr_t a, uint64_t an, uintptr_t b, uint64_t bn) {
    return an != 0 && bn != 0 && a < b + bn && b < a + an;
}
static int bag_borrow_conflict(const void *p, uint64_t n, int mut) {
    int i;
    for (i = 0; i < bag_borrow_count; i++) {
        int em = (bag_borrows[i].n & BAG_BORROW_MUT) != 0;
        if ((mut || em) && bag_ranges_overlap((uintptr_t)p, n, bag_borrows[i].p, bag_borrows[i].n & ~BAG_BORROW_MUT)) return 1;
    }
    return 0;
}
static void bag_borrow_push(const void *p, int64_t n, int mut) {
    bag_borrows[bag_borrow_count].p = (uintptr_t)p;
    bag_borrows[bag_borrow_count].n = (uint64_t)n | (mut ? BAG_BORROW_MUT : 0);
    bag_borrow_count++;
}
/* B5 section 8: n <= INT64_MAX, NULL only when empty, no address wrap. */
static int bag_buf_bad(const void *p, size_t n) {
    return (uint64_t)n > (uint64_t)INT64_MAX || (p == NULL && n != 0) || (uintptr_t)p + n < (uintptr_t)p;
}

)LIB";

// Applies the library prelude to the runtime text: traps and every host exit become statuses.
std::string library_runtime(std::string r, bool general_profile) {
    const std::string head = "_Noreturn static void bag_trap(const char *kind) {";
    const std::size_t at = r.find(head);
    if (at != std::string::npos) {
        const std::size_t end = r.find("\n}\n", at);
        r.replace(at, end + 3 - at,
                  "_Noreturn static void bag_trap(const char *kind) {\n"
                  "    int32_t s = 1;\n"
                  "    if (strcmp(kind, \"OVERFLOW\") == 0) s = 2;\n"
                  "    else if (strcmp(kind, \"DIV_ZERO\") == 0) s = 3;\n"
                  "    else if (strcmp(kind, \"BOUNDS\") == 0) s = 4;\n"
                  "    else if (strcmp(kind, \"STACK_LIMIT\") == 0) s = 5;\n"
                  "    else if (strcmp(kind, \"INVALID_FOREIGN_VALUE\") == 0) s = 7;\n"
                  "    bag_lib_fail(s);\n"
                  "}\n");
    }
    if (general_profile) {
        // In embedded general libraries, exceeding the stack floor or call ceiling is BAG_E_STACK_LIMIT (5),
        // matching B9 (R3-F02 / D-A), while calloc/malloc failure stays BAG_E_RESOURCE (1).
        const std::string stk_chk = "if (bag_stack_ptr() < bag_stack_floor || ++bag_active_calls > BAG_CALL_BUDGET) bag_frame_resource_fail();";
        const std::size_t sp = r.find(stk_chk);
        if (sp != std::string::npos) {
            r.replace(sp, stk_chk.size(),
                      "if (bag_stack_ptr() < bag_stack_floor || ++bag_active_calls > BAG_CALL_BUDGET) bag_lib_fail(5);");
        }
    }
    for (std::size_t p = r.find("exit("); p != std::string::npos; p = r.find("exit(", p + 1)) {
        if (p > 0 && (std::isalnum(static_cast<unsigned char>(r[p - 1])) || r[p - 1] == '_')) continue;
        r.replace(p, 5, "bag_lib_exit(");
    }
    for (std::size_t p = r.find("fputs("); p != std::string::npos; p = r.find("fputs(", p + 1)) {
        if (p > 0 && (std::isalnum(static_cast<unsigned char>(r[p - 1])) || r[p - 1] == '_')) continue;
        r.replace(p, 6, "bag_lib_quiet(");
    }
    return std::string(kLibPrelude) + r;
}

// The C type of a foreign scalar or record value. A bool crossing the boundary is read as its
// byte so that 2..255 can be refused (B5 section 3).
std::string c_foreign_value(const Ty &t, bool raw_bool) {
    if (t.base == Base::Bool && raw_bool) return "uint8_t";
    return c_value(t);
}

// "const uint8_t *pK_p, size_t pK_n" for a buffer, else "T pK".
std::string c_foreign_param(const Ty &t, const std::string &n, bool raw_bool) {
    if (t.slice) return std::string(t.mut ? "uint8_t *" : "const uint8_t *") + n + "_p, size_t " + n + "_n";
    return c_foreign_value(t, raw_bool) + " " + n;
}

// Per extern "C" record: bag_cbad_S<k> (a bool field holds 2..255) and bag_cput_S<k> (a copy
// with zeroed padding, B5 section 5).
std::string foreign_struct_helpers(const ir::Module &m) {
    std::string out = "\n/* B5 (proposed): C-layout record checks and canonical copies. */\n";
    for (std::size_t k = 0; k < m.structs.size(); k++) {
        if (!m.structs[k].is_extern_c) continue;
        const std::string s = "struct bag_S" + std::to_string(k);
        out += "static int bag_cbad_S" + std::to_string(k) + "(const " + s + " *v) {\n    unsigned char b_;\n";
        for (std::size_t j = 0; j < m.structs[k].fields.size(); j++) {
            const Ty &ft = m.structs[k].fields[j].second;
            const std::string off = "offsetof(" + s + ", f" + std::to_string(j) + ")";
            if (ft.base == Base::Bool)
                out += "    memcpy(&b_, (const unsigned char *)v + " + off + ", 1);\n    if (b_ > 1) return 1;\n";
            else if (ft.base == Base::Struct)
                out += "    if (bag_cbad_S" + std::to_string(ft.sid) + "((const struct bag_S" + std::to_string(ft.sid) +
                       " *)((const unsigned char *)v + " + off + "))) return 1;\n";
        }
        out += "    (void)b_;\n    return 0;\n}\n";
        out += "static void bag_cput_S" + std::to_string(k) + "(" + s + " *d, const " + s + " *v) {\n    memset(d, 0, sizeof *d);\n";
        for (std::size_t j = 0; j < m.structs[k].fields.size(); j++) {
            const Ty &ft = m.structs[k].fields[j].second;
            const std::string f = "f" + std::to_string(j);
            if (ft.base == Base::Struct)
                out += "    bag_cput_S" + std::to_string(ft.sid) + "(&d->" + f + ", &v->" + f + ");\n";
            else
                out += "    d->" + f + " = v->" + f + ";\n";
        }
        out += "}\n";
    }
    return out;
}

// The prototype of an imported C function.
std::string import_prototype(const ir::Function &f) {
    std::string s = "extern " + c_foreign_value(f.ret, true) + " " + f.extern_name + "(";
    for (std::size_t i = 0; i < f.nparams; i++)
        s += (i ? ", " : "") + c_foreign_param(f.slots[i].ty, "p" + std::to_string(i), false);
    if (f.nparams == 0) s += "void";
    return s + ");\n";
}

// The C statement for a call.foreign: borrows entered for the call (library mode), the C call,
// then the result checked (bool 2..255, a record's bool fields: INVALID_FOREIGN_VALUE).
std::string foreign_call(const ir::Function &callee, const std::vector<std::string> &args, const std::string &dst,
                         bool library) {
    std::string pre, call = callee.extern_name + "(", post;
    int nbuf = 0;
    for (std::size_t k = 0; k < args.size(); k++) {
        const Ty &t = callee.slots[k].ty;
        call += k ? ", " : "";
        if (t.slice) {
            call += "(" + std::string(t.mut ? "uint8_t *" : "const uint8_t *") + ")" + args[k] + ".p, (size_t)" + args[k] + ".n";
            if (library) pre += " bag_borrow_push(" + args[k] + ".p, " + args[k] + ".n, " + (t.mut ? "1" : "0") + ");";
            nbuf++;
        } else {
            call += args[k];
        }
    }
    call += ")";
    std::string s = "{";
    if (library && nbuf) {
        s += " if (bag_borrow_count > BAG_BORROW_CAP - " + std::to_string(nbuf) + ") bag_lib_fail(1);" + pre;
        post = " bag_borrow_count -= " + std::to_string(nbuf) + ";";
    }
    const Ty &r = callee.ret;
    if (r.base == Base::Bool) {
        s += " uint8_t r_ = " + call + ";" + post + " if (r_ > 1) bag_trap(\"INVALID_FOREIGN_VALUE\"); " + dst + " = r_ != 0; }";
    } else if (r.base == Base::Struct) {
        s += " " + c_value(r) + " r_ = " + call + ";" + post + " if (bag_cbad_S" + std::to_string(r.sid) +
             "(&r_)) bag_trap(\"INVALID_FOREIGN_VALUE\"); " + dst + " = r_; }";
    } else {
        s += " " + dst + " = " + call + ";" + post + " }";
    }
    return s;
}

// The status-form wrapper of one export (B5 section 5): int32_t name(params..., R *out).
// C11 7.13.2.1p3: `st` is volatile and `a` (including `a.nb`) is finalized before `setjmp`.
std::string export_wrapper(const ir::Function &f, const Names &names, bool heap, bool general_profile) {
    const std::string R = c_foreign_value(f.ret, false);
    const std::string cb_cap = general_profile ? "1024" : "128";
    std::string s = "\nint32_t " + f.extern_name + "(";
    for (std::size_t i = 0; i < f.nparams; i++) s += c_foreign_param(f.slots[i].ty, "p" + std::to_string(i), true) + ", ";
    s += R + " *out) {\n    volatile int32_t st = 0;\n    bag_act a;\n    a.nb = 0;\n";
    s += "    if (!bag_lib_enter()) return 9; /* BAG_E_CONCURRENT_ENTRY */\n";
    s += "    if (bag_lib_active > " + cb_cap + ") { st = 5; goto done; } /* BAG_E_STACK_LIMIT */\n";
    if (general_profile) {
        s += "    if (bag_lib_active == 1) {\n"
             "        uintptr_t sp_ = bag_stack_ptr();\n"
             "        uintptr_t fl_ = sp_ > (uintptr_t)327680u ? sp_ - (uintptr_t)327680u : 0;\n"
             "#ifdef _WIN32\n"
             "        MEMORY_BASIC_INFORMATION mbi_;\n"
             "        if (VirtualQuery((const void *)sp_, &mbi_, sizeof mbi_) != 0) {\n"
             "            uintptr_t ab_ = (uintptr_t)mbi_.AllocationBase;\n"
             "            if (ab_ != 0 && ab_ < sp_ && ab_ + (uintptr_t)24576u > fl_) fl_ = ab_ + (uintptr_t)24576u;\n"
             "        }\n"
             "#endif\n"
             "        bag_stack_floor = fl_;\n"
             "    }\n"
             "    if (bag_stack_ptr() <= bag_stack_floor) { st = 5; goto done; }\n";
    }
    // Validation, after the lock and before lazy initialization (as in the native adapters).
    for (std::size_t i = 0; i < f.nparams; i++) {
        const Ty &t = f.slots[i].ty;
        const std::string p = "p" + std::to_string(i);
        if (t.slice) s += "    if (bag_buf_bad(" + p + "_p, " + p + "_n)) { st = 6; goto done; }\n";
        else if (t.base == Base::Bool) s += "    if (" + p + " > 1) { st = 6; goto done; }\n";
        else if (t.base == Base::Struct) s += "    if (bag_cbad_S" + std::to_string(t.sid) + "(&" + p + ")) { st = 6; goto done; }\n";
    }
    s += "    if (out == NULL) { st = 6; goto done; }\n";
    for (std::size_t i = 0; i < f.nparams; i++) {
        const Ty &t = f.slots[i].ty;
        if (!t.slice) continue;
        const std::string p = "p" + std::to_string(i);
        s += "    if (bag_borrow_conflict(" + p + "_p, " + p + "_n, " + (t.mut ? "1" : "0") + ")) { st = 6; goto done; }\n";
    }
    s += "    if (bag_borrow_conflict(out, sizeof *out, 1)) { st = 6; goto done; }\n";
    for (std::size_t i = 0; i < f.nparams; i++) {
        const Ty &t = f.slots[i].ty;
        if (!t.slice || !t.mut) continue;
        const std::string p = "p" + std::to_string(i);
        s += "    if (bag_ranges_overlap((uintptr_t)" + p + "_p, " + p + "_n, (uintptr_t)out, sizeof *out)) { st = 6; goto done; }\n";
        for (std::size_t j = 0; j < f.nparams; j++) {
            const Ty &u = f.slots[j].ty;
            if (j == i || !u.slice || (j < i && u.mut)) continue;
            const std::string q = "p" + std::to_string(j);
            s += "    if (bag_ranges_overlap((uintptr_t)" + p + "_p, " + p + "_n, (uintptr_t)" + q + "_p, " + q + "_n)) { st = 6; goto done; }\n";
        }
    }
    s += "    if (!bag_lib_inited) { bag_borrow_count = 0; bag_lib_inited = 1; }\n";
    std::size_t nbuf = 0;
    for (std::size_t i = 0; i < f.nparams; i++) if (f.slots[i].ty.slice) nbuf++;
    if (nbuf) {
        s += "    if (bag_borrow_count > BAG_BORROW_CAP - " + std::to_string(nbuf) + ") { st = 1; goto done; }\n";
        for (std::size_t i = 0; i < f.nparams; i++) {
            const Ty &t = f.slots[i].ty;
            if (!t.slice) continue;
            const std::string p = "p" + std::to_string(i);
            s += "    bag_borrow_push(" + p + "_p, (int64_t)" + p + "_n, " + (t.mut ? "1" : "0") + ");\n";
        }
        s += "    a.nb = " + std::to_string(nbuf) + ";\n";
    }
    s += "    a.outer = bag_act_top;\n";
    if (general_profile) {
        s += "    a.depth = 0;\n    a.frame_mark = (void *)bag_frame_top;\n    a.calls_mark = bag_active_calls;\n";
    } else {
        s += "    a.depth = bag_depth;\n    a.frame_mark = NULL;\n    a.calls_mark = 0;\n";
    }
    s += "    a.heap_mark = " + std::string(heap ? "bag_heap_live" : "NULL") + ";\n    a.borrows = bag_borrow_count;\n    bag_act_top = &a;\n";
    for (std::size_t i = 0; i < f.nparams; i++) {
        const Ty &t = f.slots[i].ty;
        if (!t.slice) continue;
        const std::string p = "p" + std::to_string(i);
        s += "    " + c_type(t) + " sl_" + std::to_string(i) + " = {(uint8_t *)" + p + "_p, (int64_t)" + p + "_n};\n";
    }
    s += "    if (setjmp(a.jb) == 0) {\n        " + c_type(f.ret) + " r;\n";
    if (f.fallible) s += "        uint8_t e = 0;\n";
    s += "        r = " + names.fn(f.name) + "(";
    for (std::size_t i = 0; i < f.nparams; i++) {
        const Ty &t = f.slots[i].ty;
        const std::string p = "p" + std::to_string(i);
        s += i ? ", " : "";
        if (t.slice) s += "sl_" + std::to_string(i);
        else if (t.base == Base::Bool) s += "(" + p + " != 0)";
        else s += p;
    }
    if (f.fallible) s += std::string(f.nparams ? ", " : "") + "&e";
    s += ");\n        bag_act_top = a.outer;\n";
    const std::string put = f.ret.base == Base::Struct ? "bag_cput_S" + std::to_string(f.ret.sid) + "(out, &r);" : "*out = r;";
    if (f.fallible) s += "        if (e != 0) st = 256 + (int32_t)e; else { " + put + " st = 0; }\n";
    else s += "        " + put + "\n        st = 0;\n";
    s += "    } else {\n        bag_act_top = a.outer;\n";
    if (general_profile) {
        s += "        while (bag_frame_top != NULL && (void *)bag_frame_top != a.frame_mark) {\n"
             "            bag_frame_link *lk_ = bag_frame_top;\n"
             "            bag_frame_top = lk_->previous;\n"
             "            free(lk_->frame);\n"
             "            free(lk_);\n"
             "        }\n"
             "        bag_active_calls = a.calls_mark;\n";
    } else {
        s += "        int i_, top_ = bag_depth < 1000 ? bag_depth : 1000;\n"
             "        for (i_ = a.depth; i_ < top_; i_++) { free(bag_live[i_]); bag_live[i_] = NULL; }\n"
             "        bag_depth = a.depth;\n";
    }
    if (heap) s += "        while (bag_heap_live != NULL && (void *)bag_heap_live != a.heap_mark) bag_heap_free(bag_heap_live + 1);\n";
    s += "        bag_borrow_count = a.borrows;\n        st = bag_act_status;\n    }\n";
    s += "    bag_borrow_count -= a.nb;\ndone:\n    bag_lib_leave();\n    return st;\n}\n";
    return s;
}

std::string library_lifecycle(const std::string &prefix) {
    return "\n/* B5 section 8: explicit lifecycle (the hosted runtime reserves nothing up front). */\n"
           "int32_t " + prefix + "_init(void) {\n"
           "    if (!bag_lib_enter()) return 9;\n"
           "    if (!bag_lib_inited) { bag_borrow_count = 0; bag_lib_inited = 1; }\n"
           "    bag_lib_leave();\n    return 0;\n}\n"
           "int32_t " + prefix + "_shutdown(void) {\n"
           "    if (!bag_lib_enter()) return 9;\n"
           "    if (bag_lib_active > 1) { bag_lib_leave(); return 8; } /* BAG_E_LIFECYCLE */\n"
           "    bag_lib_inited = 0;\n    bag_borrow_count = 0;\n"
           "    bag_lib_leave();\n    return 0;\n}\n"
           "uint32_t " + prefix + "_abi_version(void) { return UINT32_C(0x000100A2); }\n";
}

void emit_function(const ir::Function &f, std::string &out, const Names &names, const ir::Module &m,
                   std::map<std::string, std::size_t> &strings, bool general_profile) {
    struct Chunk {
        std::string name;
        std::vector<std::string> lines;
    };
    struct CLine {
        std::string text;
        bool split_safe;
        std::vector<std::vector<std::string>> struct_parts;
    };
    constexpr std::size_t kChunkInstructions = 128;
    auto split_safe = [](Op op) {
        switch (op) {
        case Op::Call: case Op::CallForeign: case Op::Jmp: case Op::Br: case Op::Match: case Op::Ret: case Op::Fail:
            return false;  // a Baglang call must not retain a helper C frame
        default:
            return true;
        }
    };
    std::set<int> targets;  // only jumped-to blocks get labels (no unused-label warnings)
    for (const auto &b : f.blocks)
        for (const auto &i : b.insts) {
            if (i.op == Op::Jmp) targets.insert(i.target);
            if (i.op == Op::Br) {
                targets.insert(i.target);
                targets.insert(i.target2);
            }
            if (i.op == Op::Match)
                for (int arm = i.target2; arm < i.target2 + i.imm; ++arm) targets.insert(arm);
        }
    std::vector<Chunk> chunks;
    std::string body;
    body += "    struct " + names.frame(f.name) + " *F;\n";
    if (general_profile) {
        body += "    F = (struct " + names.frame(f.name) + " *)bag_frame_alloc_general(sizeof *F);\n";
    } else {
        body += "    if (++bag_depth > 1000) bag_trap(\"STACK_LIMIT\");\n";  // bounded §7.10
        body += "    F = bag_frame_alloc(sizeof *F);\n";
    }
    const FrameLayout lay = layout_of(f);
    for (std::size_t i = 0; i < f.nparams; i++) body += "    " + lvalue(lay.slot[i]) + " = p" + std::to_string(i) + ";\n";
    auto slot_lv = [&](int k) { return lvalue(lay.slot[static_cast<std::size_t>(k)]); };
    auto temp_lv = [&](int k) { return lvalue(lay.temp[static_cast<std::size_t>(k)]); };
    auto slot_info = [&](int k) -> const ir::Slot & { return f.slots[static_cast<std::size_t>(k)]; };
    // An array slot's element k, as a C lvalue: F->u8[start + k].
    auto array_elem = [&](int s, const std::string &k) {
        const Place &p = lay.slot[static_cast<std::size_t>(s)];
        return std::string("F->") + p.key + "[" + std::to_string(p.index) + " + " + k + "]";
    };
    // The checked C lvalue of element `i` of sequence slot s (§7.2).
    auto element = [&](int s, const std::string &i) {
        const ir::Slot &sl = slot_info(s);
        if (sl.array) return array_elem(s, "bag_index(" + i + ", INT64_C(" + std::to_string(sl.len) + "))");
        const std::string v = slot_lv(s);
        return v + ".p[bag_index(" + i + ", " + v + ".n)]";
    };
    const std::string release = general_profile
                                    ? "bag_frame_release_general(F); "
                                    : "free(F); bag_live[bag_depth - 1] = NULL; bag_depth--; ";
    for (std::size_t bix = 0; bix < f.blocks.size(); bix++) {
        const auto &b = f.blocks[bix];
        if (targets.count(static_cast<int>(bix))) body += label(b.label) + ":;\n";
        std::vector<CLine> lines;
        for (const auto &i : b.insts) {
            std::string line = "    ";
            auto a = [&](std::size_t k) { return temp_lv(i.args[k]); };
            auto aty = [&](std::size_t k) { return f.temps[static_cast<std::size_t>(i.args[k])]; };
            const std::string dst = i.dst >= 0 ? temp_lv(i.dst) : "";
            switch (i.op) {
            case Op::ConstI64: line += dst + " = INT64_C(" + std::to_string(i.imm) + ");"; break;
            case Op::ConstBool: line += dst + (i.bimm ? " = true;" : " = false;"); break;
            case Op::ConstU:
                line += dst + " = (" + c_scalar(i.ty.base) + ")UINT64_C(" + std::to_string(i.uimm) + ");";
                break;
            case Op::ConstErr: line += dst + " = (uint8_t)" + std::to_string(i.uimm) + ";"; break;
            case Op::Load: line += dst + " = " + slot_lv(i.slot) + ";"; break;
            case Op::Store: line += slot_lv(i.slot) + " = " + a(0) + ";"; break;
            case Op::SizeAdd: line += dst + " = bag_size_add(" + a(0) + ", " + a(1) + ");"; break;
            case Op::SizeMul: line += dst + " = bag_size_mul(" + a(0) + ", " + a(1) + ");"; break;
            case Op::SizeSat: line += dst + " = bag_size_sat(" + a(0) + ");"; break;
            case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Rem:
                line += dst + " = " + arith_helper(i.op, aty(0).base) + "(" + a(0) + ", " + a(1) + ");";
                break;
            case Op::Neg: line += dst + " = bag_neg(" + a(0) + ");"; break;
            case Op::Not: line += dst + " = !" + a(0) + ";"; break;
            case Op::BitNot:  // B3 §7.4 (2^n - 1) - x, in uint64_t: no promoted signed int (Codex B3 review 1)
                line += dst + " = (" + c_scalar(aty(0).base) + ")((uint64_t)" + c_max(aty(0).base) + " - (uint64_t)" + a(0) + ");";
                break;
            case Op::Lt: case Op::Le: case Op::Gt: case Op::Ge: case Op::Eq: case Op::Ne:
                line += dst + " = (" + a(0) + " " + cmp_c(i.op) + " " + a(1) + ");";
                break;
            case Op::And: case Op::Or: case Op::Xor:  // in uint64_t, as for ~
                line += dst + " = (" + c_scalar(aty(0).base) + ")((uint64_t)" + a(0) + " " + cmp_c(i.op) + " (uint64_t)" + a(1) + ");";
                break;
            case Op::Shl: case Op::Shr:
                line += dst + " = bag_" + (i.op == Op::Shl ? "shl_" : "shr_") + tag(aty(0).base) + "(" + a(0) + ", " + a(1) + ");";
                break;
            case Op::Cast: line += dst + " = " + cast_c(aty(0).base, i.ty.base, a(0)) + ";"; break;
            case Op::IsErr: line += dst + " = (" + a(0) + " != 0);"; break;
            case Op::ArrayFill: {
                const ir::Slot &sl = slot_info(i.slot);
                const std::int64_t count = i.imm > 0 ? i.imm : static_cast<std::int64_t>(sl.len);
                const std::string idx = i.uimm > 0 ? std::to_string(i.uimm) + " + k" : "k";
                line += "{ int64_t k; for (k = 0; k < INT64_C(" + std::to_string(count) + "); k++) " +
                        array_elem(i.slot, idx) + " = " + a(0) + "; }";
                break;
            }
            case Op::ArraySet: line += array_elem(i.slot, std::to_string(i.uimm)) + " = " + a(0) + ";"; break;
            case Op::ArrayData: {
                const ir::Ty elem_ty = slot_info(i.slot).ty;
                line += "{ static const " + c_value(elem_ty) + " values[] = {\n";
                for (auto value : i.array_data) {
                    if (elem_ty == Ty::Bool) {
                        line += std::string("        ") + (value ? "true" : "false") + ",\n";
                    } else if (elem_ty == Ty::I64) {
                        const auto sv = static_cast<std::int64_t>(value);
                        if (sv == (-9223372036854775807ll - 1))
                            line += "        (-INT64_C(9223372036854775807) - 1),\n";
                        else
                            line += "        INT64_C(" + std::to_string(sv) + "),\n";
                    } else {
                        line += "        UINT64_C(" + std::to_string(value) + "),\n";
                    }
                }
                const std::string idx = i.uimm > 0 ? std::to_string(i.uimm) + " + k" : "k";
                line += "    }; for (int64_t k = 0; k < INT64_C(" + std::to_string(i.array_data.size()) +
                        "); ++k) " + array_elem(i.slot, idx) + " = values[k]; }";
                break;
            }
            case Op::Len: {
                const ir::Slot &sl = slot_info(i.slot);
                line += dst + " = " + (sl.array ? "INT64_C(" + std::to_string(sl.len) + ")" : slot_lv(i.slot) + ".n") + ";";
                break;
            }
            case Op::IndexLoad: line += dst + " = " + element(i.slot, a(0)) + ";"; break;
            case Op::IndexStore: line += element(i.slot, a(0)) + " = " + a(1) + ";"; break;
            case Op::Slice: {  // §7.2: bounds were evaluated into temps; check, then form the view
                const ir::Slot &sl = slot_info(i.slot);
                const std::string ctype = c_type(f.temps[static_cast<std::size_t>(i.dst)]);
                const std::string base = sl.array ? "&" + array_elem(i.slot, "0") : slot_lv(i.slot) + ".p";
                const std::string n = sl.array ? "INT64_C(" + std::to_string(sl.len) + ")" : slot_lv(i.slot) + ".n";
                if (i.args.empty()) {
                    line += dst + " = (" + ctype + "){" + base + ", " + n + "};";
                } else {
                    line += "bag_range(" + a(0) + ", " + a(1) + ", " + n + "); " + dst + " = (" + ctype + "){" + base +
                            " + " + a(0) + ", " + a(1) + " - " + a(0) + "};";
                }
                break;
            }
            case Op::CallForeign: {  // B5 (proposed, A2.9): the C symbol, natural C types
                std::vector<std::string> av;
                for (std::size_t k = 0; k < i.args.size(); k++) av.push_back(a(k));
                line += foreign_call(m.functions[names.index.at(i.callee)], av, dst, m.library_mode);
                break;
            }
            case Op::Call: {
                line += dst + " = " + names.fn(i.callee) + "(";
                for (std::size_t k = 0; k < i.args.size(); k++) line += (k ? ", " : "") + a(k);
                if (i.dst2 >= 0) line += std::string(i.args.empty() ? "" : ", ") + "&" + temp_lv(i.dst2);
                line += ");";
                break;
            }
            case Op::Jmp: line += "goto " + label(f.blocks[static_cast<std::size_t>(i.target)].label) + ";"; break;
            case Op::Br:
                line += "if (" + a(0) + ") goto " + label(f.blocks[static_cast<std::size_t>(i.target)].label) +
                        "; else goto " + label(f.blocks[static_cast<std::size_t>(i.target2)].label) + ";";
                break;
            case Op::Match: {
                const auto jump = [&](int block) { return "goto " + label(f.blocks[static_cast<std::size_t>(block)].label) + ";"; };
                if (i.match_ranges.size() <= 1023 && std::all_of(i.match_ranges.begin(), i.match_ranges.end(),
                    [](const ir::MatchRange &r) { return r.low == r.high; })) {
                    line += "switch ((uint64_t)" + a(0) + ") {\n";
                    for (const auto &r : i.match_ranges)
                        line += "    case UINT64_C(" + std::to_string(r.low) + "): " + jump(r.target) + "\n";
                    line += "    default: " + jump(i.target) + "\n    }";
                } else {
                    line += "{\n        static const struct { uint64_t lo, hi; int arm; } cases[] = {\n";
                    for (const auto &r : i.match_ranges)
                        line += "            {UINT64_C(" + std::to_string(r.low) + "), UINT64_C(" +
                                std::to_string(r.high) + "), " + std::to_string(r.target - i.target2) + "},\n";
                    line += "        };\n"
                            "        const uint64_t key = (uint64_t)" + a(0) + ";\n"
                            "        size_t lo = 0, hi = sizeof cases / sizeof cases[0];\n"
                            "        int arm = " + std::to_string(i.target - i.target2) + ";\n"
                            "        while (lo < hi) {\n"
                            "            size_t mid = lo + (hi - lo) / 2;\n"
                            "            if (key < cases[mid].lo) hi = mid;\n"
                            "            else if (key > cases[mid].hi) lo = mid + 1;\n"
                            "            else { arm = cases[mid].arm; break; }\n"
                            "        }\n"
                            "        switch (arm) {\n";
                    for (int arm = i.target2; arm < i.target2 + i.imm; ++arm)
                        if (arm != i.target)
                            line += "        case " + std::to_string(arm - i.target2) + ": " + jump(arm) + "\n";
                    line += "        default: " + jump(i.target) + "\n        }\n    }";
                }
                break;
            }
            case Op::Ret:
                line += "{ const " + c_type(f.ret) + " r = " + a(0) + "; " + (f.fallible ? "*bag_err = 0; " : "") + release +
                        "return r; }";
                break;
            case Op::Fail:  // ADR-0016 D6: the returned value is never read on failure
                if (f.ret.base == Base::Struct && !f.ret.own) {  // B8: a zero struct, never read (ADR-0024 D4)
                    line += "{ static const " + c_type(f.ret) + " z_; const uint8_t e = " + a(0) + "; *bag_err = e; " +
                            release + "return z_; }";
                    break;
                }
                line += "{ const uint8_t e = " + a(0) + "; *bag_err = e; " + release + "return (" + c_type(f.ret) +
                        (f.ret.own ? "){NULL, 0}; }" : ")0; }");
                break;
            case Op::Alloc: {  // B3-02 §6.2: the elements are written only after the allocation succeeded
                const std::string elem = c_value(i.ty.elem());
                const std::string call = i.ty.base == Base::Struct
                    ? "bag_heap_alloc_rec(" + a(1) + ", UINT64_C(" + std::to_string(m.structs[static_cast<std::size_t>(i.ty.sid)].size) +
                          "), sizeof(" + elem + "), &e_)"
                    : "bag_heap_alloc(" + a(1) + ", sizeof(" + elem + "), &e_)";
                line += "{ uint8_t e_; " + elem + " *p_ = (" + elem + " *)" + call +
                        "; if (p_ != NULL) { int64_t k; for (k = 0; k < " + a(1) + "; k++) p_[k] = " + a(0) +
                        "; } " + dst + ".p = p_; " + dst + ".n = p_ != NULL ? " + a(1) + " : 0; " + temp_lv(i.dst2) +
                        " = e_; }";
                break;
            }
            case Op::Take:  // §6.4: a move leaves the slot empty
                line += dst + " = " + slot_lv(i.slot) + "; " + slot_lv(i.slot) + ".p = NULL; " + slot_lv(i.slot) + ".n = 0;";
                break;
            case Op::StructNew: {  // ADR-0024 D2
                if (i.args.size() >= kChunkInstructions) {
                    CLine cl;
                    cl.split_safe = false;
                    const std::string pos = "  /* " + std::to_string(i.span.start.line) + ":" + std::to_string(i.span.start.col) + " */";
                    for (std::size_t base = 0; base < i.args.size(); base += kChunkInstructions) {
                        std::vector<std::string> part;
                        if (base == 0) part.push_back("    " + dst + " = (" + c_value(i.ty) + "){0};" + pos);
                        const std::size_t end_f = std::min(i.args.size(), base + kChunkInstructions);
                        for (std::size_t k = base; k < end_f; k++)
                            part.push_back("    " + dst + ".f" + std::to_string(k) + " = " + a(k) + ";");
                        cl.struct_parts.push_back(std::move(part));
                    }
                    lines.push_back(std::move(cl));
                    continue;
                }
                line += dst + " = (" + c_value(i.ty) + "){";
                for (std::size_t k = 0; k < i.args.size(); k++) line += (k ? ", " : "") + a(k);
                line += "};";
                break;
            }
            case Op::Field: line += dst + " = " + a(0) + ".f" + std::to_string(i.uimm) + ";"; break;
            case Op::StoreField:
            case Op::IndexStoreField: {
                std::string target = i.op == Op::StoreField ? slot_lv(i.slot) : element(i.slot, a(0));
                for (const int k : i.path) target += ".f" + std::to_string(k);
                line += target + " = " + temp_lv(i.args.back()) + ";";
                break;
            }
            case Op::ConstStr: {  // B8-CORE §7.4: a view of a static array that is never written
                auto it = strings.find(i.str);
                if (it == strings.end()) it = strings.emplace(i.str, strings.size()).first;
                line += dst + " = (struct bag_slice_u8){bag_str_" + std::to_string(it->second) + ", INT64_C(" +
                        std::to_string(i.str.size()) + ")};";
                break;
            }
            case Op::Io:
                if (host_primitive(i.callee)) {  // B8-CORE §4.9: bag_sys_NAME(operands...)
                    line += dst + " = bag_" + i.callee + "(";
                    for (std::size_t k = 0; k < i.args.size(); k++) line += (k ? ", " : "") + a(k);
                    line += ");";
                    break;
                }
                line += dst + " = " + (i.callee == "read_stdin" ? "bag_io_read(" + a(0) + ")"
                                       : std::string("bag_io_write(") + (i.callee == "write_stderr" ? "1" : "0") + ", " + a(0) + ")") + ";";
                break;
            case Op::Drop:  // §6.3: releasing an empty slot does nothing
                line += "bag_heap_free(" + slot_lv(i.slot) + ".p); " + slot_lv(i.slot) + ".p = NULL; " + slot_lv(i.slot) +
                        ".n = 0;";
                break;
            }
            line += "  /* " + std::to_string(i.span.start.line) + ":" + std::to_string(i.span.start.col) + " */";
            lines.push_back({line, split_safe(i.op), {}});
        }
        for (std::size_t i = 0; i < lines.size();) {
            if (!lines[i].struct_parts.empty()) {
                for (auto &part : lines[i].struct_parts) {
                    Chunk chunk;
                    chunk.name = names.fn(f.name) + "_part_" + std::to_string(chunks.size());
                    chunk.lines = std::move(part);
                    body += "    " + chunk.name + "(F);\n";
                    chunks.push_back(std::move(chunk));
                }
                i++;
                continue;
            }
            if (!lines[i].split_safe) {
                body += lines[i].text + "\n";
                i++;
                continue;
            }
            std::size_t end = i + 1;
            while (end < lines.size() && lines[end].split_safe) end++;
            const std::size_t run = end - i;
            if (run < kChunkInstructions) {
                for (; i < end; i++) body += lines[i].text + "\n";
                continue;
            }
            while (i < end) {
                Chunk chunk;
                chunk.name = names.fn(f.name) + "_part_" + std::to_string(chunks.size());
                const std::size_t chunk_end = std::min(end, i + kChunkInstructions);
                for (; i < chunk_end; i++) chunk.lines.push_back(std::move(lines[i].text));
                body += "    " + chunk.name + "(F);\n";
                chunks.push_back(std::move(chunk));
            }
        }
    }
    if (!chunks.empty()) {
        out += "#ifndef BAG_NOINLINE\n"
               "#if defined(__GNUC__) || defined(__clang__)\n"
               "#define BAG_NOINLINE __attribute__((noinline))\n"
               "#elif defined(_MSC_VER)\n"
               "#define BAG_NOINLINE __declspec(noinline)\n"
               "#else\n"
               "#define BAG_NOINLINE\n"
               "#endif\n"
               "#endif\n\n";
    }
    for (const auto &chunk : chunks) {
        out += "static BAG_NOINLINE void " + chunk.name + "(struct " + names.frame(f.name) + " *F) {\n";
        for (const auto &line : chunk.lines) out += line + "\n";
        out += "}\n\n";
    }
    out += signature(f, names) + " {  /* " + f.name + " */\n";
    out += body;
    out += "}\n\n";
}

}  // namespace

// A path is arbitrary bytes: keep it from ending the C comment it is put in.
static std::string comment_safe(const std::string &s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); i++) {
        out += s[i];
        if (s[i] == '*' && i + 1 < s.size() && s[i + 1] == '/') out += ' ';
    }
    return out;
}

std::string emit_c(const ir::Module &m, const std::string &source_name, bool general_profile,
                   std::optional<std::uint64_t> allocation_budget_bytes, std::optional<std::uint64_t> call_budget,
                   const std::string &library_prefix) {
    const bool lib = m.library_mode;
    Names names;
    for (std::size_t k = 0; k < m.functions.size(); k++) names.index[m.functions[k].name] = k;
    std::string out = "/* Generated by bagc from " + comment_safe(source_name) +
                      ".\n * Semantics: docs/spec/B1-CORE.md, docs/spec/B3-CORE.md; backend contract: docs/adr/0013, 0016. */\n";
    const bool heap = uses_heap(m);
    const bool rec_heap = heap && uses_struct_heap(m);
    const unsigned sys = sys_services(m);
    if (sys) out += "#ifndef _WIN32\n#define _POSIX_C_SOURCE 200809L\n#endif\n";  // B8-CORE §4.9: POSIX declarations
    if (general_profile) out += "#ifndef _WIN32\n#define _GNU_SOURCE\n#endif\n";  // mmap flags for the program's stack
    if (lib) {
        const std::optional<std::uint64_t> eff_calls =
            general_profile ? std::optional<std::uint64_t>(call_budget.has_value() ? std::min<std::uint64_t>(*call_budget, 16384u) : 16384u)
                            : call_budget;
        out += library_runtime(runtime(heap, m.io, general_profile, allocation_budget_bytes, eff_calls), general_profile);
    } else {
        out += runtime(heap, m.io, general_profile, allocation_budget_bytes, call_budget);
    }
    if (sys) out += kSysCommon;
    if (sys & kServiceFiles) out += kSysFiles;
    if (sys & kServiceClock) out += kSysClock;
    if (sys & kServiceConsole) out += kSysConsole;
    if (sys & kServiceWindow) {
        out += kSysWindow;
        out += kSysWindowRest;
    }
    if (rec_heap) out += general_profile ? kHeapRecRuntimeGeneral : kHeapRecRuntime;
    out += struct_decls(m, heap);
    bool any_extern_struct = false, any_import = false;
    for (const auto &sd : m.structs) any_extern_struct = any_extern_struct || sd.is_extern_c;
    for (const auto &f : m.functions) any_import = any_import || f.extern_kind == ExternKind::Import;
    if (any_extern_struct || any_import || lib) out += "#include <stddef.h>\n#include <string.h>\n";
    if (any_extern_struct) out += foreign_struct_helpers(m);
    if (any_import) {
        out += "\n/* B5 (proposed): imported C functions. */\n";
        for (const auto &f : m.functions)
            if (f.extern_kind == ExternKind::Import) out += import_prototype(f);
    }
    std::map<std::string, std::size_t> strings;  // B8: string constants, numbered as first used
    std::string fns;
    for (const auto &f : m.functions)
        if (f.extern_kind != ExternKind::Import) emit_function(f, fns, names, m, strings, general_profile);
    if (!strings.empty()) {
        std::vector<const std::string *> by_index(strings.size());
        for (const auto &[bytes, k] : strings) by_index[k] = &bytes;
        out += "\n/* String literals (B8-CORE §4.6): never written. */\n";
        for (std::size_t k = 0; k < by_index.size(); k++) {
            const std::string &b = *by_index[k];
            out += "static uint8_t bag_str_" + std::to_string(k) + "[" + std::to_string(b.empty() ? 1 : b.size()) + "] = {";
            if (b.empty()) out += "0";
            for (std::size_t j = 0; j < b.size(); j++)
                out += (j ? "," : "") + std::to_string(static_cast<unsigned>(static_cast<unsigned char>(b[j])));
            out += "};\n";
        }
    }
    out += "\n/* Prototypes (functions may be mutually recursive). */\n";
    for (const auto &f : m.functions)
        if (f.extern_kind != ExternKind::Import) out += signature(f, names) + ";\n";
    out += "\n/* Frames: one struct per function (ADR-0016 D6). */\n";
    for (const auto &f : m.functions)
        if (f.extern_kind != ExternKind::Import) emit_frame_struct(f, out, names, heap, m.structs.size());
    out += fns;
    if (lib) {  // B5 (proposed, A2.9): no main; status-form wrappers and the lifecycle entries
        out += "\n/* B5 section 5: status-form exports. */";
        for (const auto &f : m.functions)
            if (f.extern_kind == ExternKind::Export) out += export_wrapper(f, names, heap, general_profile);
        out += library_lifecycle(library_prefix.empty() ? std::string("bag") : library_prefix);
        return out;
    }
    out += general_profile ? "static int bag_program(void) {\n   " : "int main(void) {\n   ";
    if (general_profile) out += " (void)bag_size_add; (void)bag_size_mul; (void)bag_size_sat;";
    for (const auto &h : helper_names()) out += " (void)" + h + ";";
    if (heap) out += " (void)bag_heap_alloc; (void)bag_heap_free;";
    if (rec_heap) out += " (void)bag_heap_alloc_rec;";
    if (m.io) out += " (void)bag_io_read; (void)bag_io_write;";
    if (sys) out += " (void)bag_sys_err;";
    // Functions that are never called are allowed; keep them warning-free too.
    out += "\n   ";
    for (const auto &f : m.functions)
        if (f.extern_kind != ExternKind::Import) out += " (void)" + names.fn(f.name) + ";";
    // ADR-0017 D4: the outcome line ends in one "\n" byte on every host
    // (Windows text mode would write "\r\n").
    if (m.io) {  // B8-CORE §9.2: stdout carries only the program's bytes
        out += "\n"
               "#ifdef _WIN32\n"
               "    _setmode(_fileno(stdin), _O_BINARY);\n"
               "    _setmode(_fileno(stdout), _O_BINARY);\n"
               "    _setmode(_fileno(stderr), _O_BINARY);\n"
               "#endif\n" +
               std::string(sys & kServiceConsole ? "    setvbuf(stdin, NULL, _IONBF, 0);\n" : "") +  // console_poll reads the host
               "#ifdef SIGPIPE\n"
               "    signal(SIGPIPE, SIG_IGN);\n"
               "#endif\n"
               "#ifdef SIGXFSZ\n"
               "    signal(SIGXFSZ, SIG_IGN);\n"
               "#endif\n"
               "    int64_t r = " + names.fn("main") + "();\n"
               "    char line[40];\n"
               "    snprintf(line, sizeof line, \"return %\" PRId64 \"\\n\", r);\n"
               "    bag_io_outcome(line);\n"
               "    return r == 0 ? 0 : 1;\n}\n";
        if (general_profile) out += kGeneralMain;
        return out;
    }
    out += "\n"
           "#ifdef _WIN32\n"
           "    _setmode(_fileno(stdout), _O_BINARY);\n"
           "#endif\n"
           "#ifdef SIGPIPE\n"
           "    signal(SIGPIPE, SIG_IGN);\n"
           "#endif\n"
           "#ifdef SIGXFSZ\n"
           "    signal(SIGXFSZ, SIG_IGN);\n"
           "#endif\n"
           "    int64_t r = " + names.fn("main") + "();\n"
           "    if (printf(\"return %\" PRId64 \"\\n\", r) < 0 || fflush(stdout) != 0) bag_io_fail();\n"
           "    return 0;\n}\n";
    if (general_profile) out += kGeneralMain;
    return out;
}

}  // namespace bag
