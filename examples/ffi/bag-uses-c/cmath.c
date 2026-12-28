/* An independent C computational library used by the Bag-Lang program app.bag
 * (EXPERIMENTAL B5 C ABI). Written against the C declarations below only: it knows nothing
 * about Bag-Lang. Built as a static library (cmath.lib / libcmath.a). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Stats { uint64_t count; uint64_t sum; uint32_t min; uint32_t max; };

uint64_t cm_gcd(uint64_t a, uint64_t b) {
    while (b != 0) { uint64_t t = a % b; a = b; b = t; }
    return a;
}

/* Count, sum, minimum and maximum of a byte buffer (min = 255, max = 0 when empty). */
struct Stats cm_stats(const uint8_t *p, size_t n) {
    struct Stats s = { 0, 0, 255, 0 };
    for (size_t i = 0; i < n; i++) {
        s.count++;
        s.sum += p[i];
        if (p[i] < s.min) s.min = p[i];
        if (p[i] > s.max) s.max = p[i];
    }
    return s;
}

/* ROT13 of the ASCII letters in place; returns how many bytes changed. */
uint64_t cm_rot13(uint8_t *p, size_t n) {
    uint64_t changed = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c >= 'a' && c <= 'z') { p[i] = (uint8_t)('a' + (c - 'a' + 13) % 26); changed++; }
        else if (c >= 'A' && c <= 'Z') { p[i] = (uint8_t)('A' + (c - 'A' + 13) % 26); changed++; }
    }
    return changed;
}

bool cm_is_prime(uint64_t n) {
    if (n < 2) return false;
    for (uint64_t d = 2; d * d <= n; d++) if (n % d == 0) return false;
    return true;
}

/* A defective provider: returns a byte that is not a valid C bool (B5: rejected by Bag-Lang). */
uint8_t cm_bad_bool(uint64_t n) { return (uint8_t)(n + 2); }
