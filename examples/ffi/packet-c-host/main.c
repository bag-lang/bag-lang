/* A C application using the Bag-Lang packet library (examples/ffi/packet-c-host/packet.bag)
 * through its generated header pkt.h. Builds packets, validates them, transforms one in
 * place, and shows how invalid input and a trap come back as statuses while the library
 * keeps working. Exit status 0 when every result is the expected one. */
#include <stdio.h>
#include <string.h>
#include "pkt.h"

static int failures;
static void expect(const char *what, long long got, long long want) {
    printf("%-34s %lld%s\n", what, got, got == want ? "" : "   <-- unexpected");
    if (got != want) failures++;
}

/* Writes a packet with the given payload into out; returns its size. */
static size_t make_packet(uint8_t *out, uint8_t kind, uint32_t seq, const char *payload) {
    size_t n = strlen(payload);
    uint32_t sum = 0;
    if (pkt_checksum((const uint8_t *)payload, n, &sum) != BAG_OK) return 0;
    out[0] = 1; out[1] = kind; out[2] = (uint8_t)n; out[3] = (uint8_t)(n >> 8);
    for (int k = 0; k < 4; k++) { out[4 + k] = (uint8_t)(seq >> (8 * k)); out[8 + k] = (uint8_t)(sum >> (8 * k)); }
    memcpy(out + 12, payload, n);
    return 12 + n;
}

int main(void) {
    if (pkt_abi_version() != pkt_ABI_VERSION) {
        printf("refusing a library with ABI 0x%08X (this program expects 0x%08X)\n", (unsigned)pkt_abi_version(), pkt_ABI_VERSION);
        return 2;
    }
    if (pkt_init() != BAG_OK) { puts("library initialization failed"); return 2; }

    uint8_t a[64], b[64], stream[128];
    size_t na = make_packet(a, 7, 1001, "hello, packets");
    size_t nb = make_packet(b, 9, 1002, "second");

    struct PacketHeader h;
    memset(&h, 0, sizeof h);
    expect("parse: status", pkt_parse(a, na, &h), BAG_OK);
    expect("parse: kind", h.kind, 7);
    expect("parse: length", h.length, 14);
    expect("parse: sequence", h.sequence, 1001);

    memcpy(stream, a, na);
    memcpy(stream + na, b, nb);
    uint64_t count = 0;
    expect("count: two valid packets", (pkt_count_valid(stream, na + nb, &count), (long long)count), 2);
    stream[na + 12] ^= 0xFF;  /* corrupt the second packet's payload */
    expect("count: stops at a corrupt one", (pkt_count_valid(stream, na + nb, &count), (long long)count), 1);

    /* Invalid input: language errors are BAG_E_LANGUAGE(n), and *out is left alone. */
    struct PacketHeader keep = h;
    expect("parse: truncated", pkt_parse(a, 5, &h), BAG_E_LANGUAGE(1));
    a[0] = 2;
    expect("parse: bad version", pkt_parse(a, na, &h), BAG_E_LANGUAGE(2));
    a[0] = 1;
    expect("parse: bad length", pkt_parse(a, na - 1, &h), BAG_E_LANGUAGE(3));
    a[20] ^= 1;
    expect("parse: bad checksum", pkt_parse(a, na, &h), BAG_E_LANGUAGE(4));
    a[20] ^= 1;
    expect("parse: output untouched on error", memcmp(&keep, &h, sizeof h), 0);

    /* Invalid calls: rejected before the library runs. */
    expect("parse: NULL with a length", pkt_parse(NULL, 12, &h), BAG_E_INVALID_ARGUMENT);
    expect("parse: NULL out", pkt_parse(a, na, NULL), BAG_E_INVALID_ARGUMENT);
    uint32_t c = 0;
    expect("scramble: out inside the buffer", pkt_scramble(a, na, 0x5A, (uint32_t *)(void *)(a + 16)), BAG_E_INVALID_ARGUMENT);

    /* An in-place transform through a mutable borrow. */
    expect("scramble: status", pkt_scramble(a, na, 0x5A, &c), BAG_OK);
    expect("scramble: still a valid packet", pkt_parse(a, na, &h), BAG_OK);
    expect("scramble: payload changed", a[12], 'h' ^ 0x5A);
    expect("scramble: twice restores it", (pkt_scramble(a, na, 0x5A, &c), a[12]), 'h');

    /* A trap inside the library returns a status; the library keeps working. */
    uint8_t byte = 0;
    expect("byte_at: past the end", pkt_byte_at(a, na, 1000, &byte), BAG_E_BOUNDS);
    expect("byte_at: in range", (pkt_byte_at(a, na, 12, &byte), byte), 'h');
    expect("parse: after the trap", pkt_parse(b, nb, &h), BAG_OK);

    expect("shutdown", pkt_shutdown(), BAG_OK);
    printf("%s\n", failures ? "FAILED" : "all results as expected");
    return failures != 0;
}
