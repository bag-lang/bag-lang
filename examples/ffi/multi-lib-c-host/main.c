/* A2.10 E6 multi-library C consumer: links two independent native Bag-Lang static
 * archives (`ldg` and `scr`) through their generated headers `ldg.h` and `scr.h`.
 * Verifies ABI versions, independent lifecycle init/shutdown, cross-library value flow,
 * language errors (256+n), and trap recovery in one library without affecting the other.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ldg.h"
#include "scr.h"

_Static_assert(ldg_BORROW_CAPACITY == 64u && scr_BORROW_CAPACITY == 64u, "borrow cap");

int main(void) {
    if (ldg_abi_version() != ldg_ABI_VERSION) return 10;
    if (scr_abi_version() != scr_ABI_VERSION) return 11;
    if (ldg_init() != BAG_OK || scr_init() != BAG_OK) return 13;

    /* 1. Compute net amount in ldg, then score in scr with mutable tag buffer.
       amount=10000, tax_bps=1250 -> tax=1250, urgent=true (+50) -> net=8800.
       weight=6 -> raw=52800, capped=true -> score=50000, tags={'S','C'}. */
    struct LedgerEntry e = { 42u, 10000, 1250u, true };
    int64_t net = 0;
    if (ldg_net_amount(e, &net) != BAG_OK || net != 8800) return 20;

    struct ScoreInput si = { net, 6u, true };
    uint8_t tags[2] = { 0, 0 };
    int64_t score = 0;
    if (scr_score(si, tags, 2, &score) != BAG_OK || score != 50000) return 21;
    if (tags[0] != 0x53 || tags[1] != 0x43) return 22;

    /* 2. Language error in ldg (BAD_RATE=3 -> 259, EMPTY=7 -> 263), *out preserved. */
    struct LedgerEntry bad = { 1u, 100, 20000u, false };
    int64_t sentinel = 99999;
    if (ldg_net_amount(bad, &sentinel) != BAG_E_LANGUAGE(3) || sentinel != 99999) return 23;
    uint64_t csum = 777;
    if (ldg_checksum(NULL, 0, &csum) != BAG_E_LANGUAGE(7) || csum != 777) return 24;

    /* 3. Trap (DIV_ZERO = 3) in scr must leave BOTH scr and ldg healthy and usable. */
    int64_t dummy = 12345;
    if (scr_div_trap(10, 0, &dummy) != BAG_E_DIV_ZERO || dummy != 12345) return 25;
    const uint8_t payload[4] = { 'B', 'A', 'G', '!' };
    if (ldg_checksum(payload, 4, &csum) != BAG_OK || csum == 0) return 26;
    if (scr_div_trap(42, 6, &dummy) != BAG_OK || dummy != 7) return 27;

    /* 4. Shut down scr first; ldg remains usable until its own shutdown. */
    if (scr_shutdown() != BAG_OK) return 28;
    if (ldg_net_amount(e, &net) != BAG_OK || net != 8800) return 29;
    if (ldg_shutdown() != BAG_OK) return 30;

    printf("multi-lib ok net=%lld score=%lld csum=%llu\n",
           (long long)net, (long long)score, (unsigned long long)csum);
    return 0;
}
