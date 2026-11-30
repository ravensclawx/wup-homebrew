/* NFC (wup.h): the kernel's reader (wupk.h, version 6), and Type 2 tags on it */
#include <string.h>
#include "wup.h"
#include "wupk.h"

static int have(void) { return WUPK->version >= 6; }
_Static_assert(sizeof(wup_nfc_tag_t) == sizeof(wupk_nfc_tag_t), "wup_nfc_tag_t is the kernel's");

int wup_nfc_open(void) { return have() ? WUPK->nfc_open() : -1; }
int wup_nfc_poll(wup_nfc_tag_t *t) { return have() ? WUPK->nfc_poll((wupk_nfc_tag_t *)t) : -1; }
int wup_nfc_transceive(const void *c, int n, void *r, int max, int ms) {
    return have() ? WUPK->nfc_transceive((const uint8_t *)c, n, (uint8_t *)r, max, ms) : -1;
}
void wup_nfc_release(void) { if (have()) WUPK->nfc_release(); }
void wup_nfc_close(void) { if (have()) WUPK->nfc_close(); }

int wup_nfc_t2_version(uint8_t out[8]) {
    uint8_t c = 0x60;
    return wup_nfc_transceive(&c, 1, out, 8, 100) == 8 ? 0 : -1;
}
int wup_nfc_t2_pages(void) {
    uint8_t v[8];
    if (wup_nfc_t2_version(v) || v[1] != 0x04) return -1;       /* (NXP) */
    switch (v[6]) {                                            /* storage size */
    case 0x0f: return 45;                                      /* NTAG213 */
    case 0x11: return 135;                                     /* NTAG215: amiibo */
    case 0x13: return 231;                                     /* NTAG216 */
    case 0x0b: return 20;                                      /* Ultralight EV1 (MF0UL11) */
    case 0x0e: return 41;                                      /* Ultralight EV1 (MF0UL21) */
    }
    return -1;
}
/* FAST_READ (3A) in pieces that fit one NCI packet (60 pages: 240 bytes); READ (30, four pages a time) where it fails */
int wup_nfc_t2_read(int page, int count, void *out) {
    uint8_t *o = out, b[256];
    int fast = 1;
    while (count > 0) {
        int k = count < 60 ? count : 60;
        if (fast) {
            uint8_t c[3] = { 0x3a, (uint8_t)page, (uint8_t)(page + k - 1) };
            int r = wup_nfc_transceive(c, 3, b, sizeof b, 200);
            if (r == k * 4) { memcpy(o, b, (size_t)k * 4); o += k * 4; page += k; count -= k; continue; }
            if (r == -2) return -2;
            fast = 0;                                          /* (a tag without FAST_READ: answered with a NAK) */
        }
        uint8_t c[2] = { 0x30, (uint8_t)page };
        int r = wup_nfc_transceive(c, 2, b, sizeof b, 100);
        if (r != 16) return r < 0 ? r : -4;
        k = count < 4 ? count : 4;
        memcpy(o, b, (size_t)k * 4); o += k * 4; page += k; count -= k;
    }
    return 0;
}
int wup_nfc_t2_write(int page, const void *data4) {
    uint8_t c[6] = { 0xa2, (uint8_t)page }, r[4];
    memcpy(c + 2, data4, 4);
    int n = wup_nfc_transceive(c, 6, r, sizeof r, 100);
    if (n < 0) return n;
    return n >= 1 && (r[0] & 0x0f) == 0x0a ? 0 : -5;            /* (a 4-bit ACK) */
}
