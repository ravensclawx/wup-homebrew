/* NFC Reader: holds a tag to the reader and shows what it is. NTAG21x tags (amiibo among them) are read whole; an amiibo
 * shows its figure's ID (pages 21-22, which amiibo keep unencrypted). B goes back to the menu. */
#include "wup.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

WUP_APP("NFC Reader");

#define WHITE RGB(255, 255, 255)
#define DIM   RGB(170, 182, 210)

static void logf_(const char *f, ...) {                     /* the log (tools/wuplog.py over Wi-Fi, the UART) */
    char b[160]; va_list ap; va_start(ap, f); vsnprintf(b, sizeof b, f, ap); va_end(ap);
    wup_log(b); wup_log("\n");
}
static void log_hex(const uint8_t *p, int n) {             /* 16 bytes (4 pages) a line */
    for (int i = 0; i < n; i += 16) {
        char b[80]; int k = snprintf(b, sizeof b, "  page %3d:", i / 4);
        for (int j = i; j < i + 16 && j < n; j++) k += snprintf(b + k, sizeof b - k, " %02x", p[j]);
        wup_log(b); wup_log("\n");
    }
}

static void screen(const char *title, const char *l1, const char *l2, const char *l3) {
    logf_("[nfc] %s | %s | %s | %s", title, l1 ? l1 : "", l2 ? l2 : "", l3 ? l3 : "");
    gfx_vgrad24(0, 0, GFX_W, GFX_H, C24(24, 44, 96), C24(6, 10, 30));
    gfx_text_c(&font_big, GFX_W / 2, 170, title, WHITE);
    if (l1) gfx_text_c(&font_body, GFX_W / 2, 240, l1, DIM);
    if (l2) gfx_text_c(&font_body, GFX_W / 2, 280, l2, DIM);
    if (l3) gfx_text_c(&font_body, GFX_W / 2, 320, l3, DIM);
    gfx_text_c(&font_body, GFX_W / 2, 440, "B  Back", DIM);
    gfx_present_all();
}

static const char *type_name(int p) {
    switch (p) {
    case WUP_NFC_T1T: return "Type 1";
    case WUP_NFC_T2T: return "Type 2";
    case WUP_NFC_T3T: return "Type 3";
    case WUP_NFC_ISODEP: return "ISO 14443-4";
    }
    return "Unknown type";
}

static uint8_t mem[231 * 4];

static void show(const wup_nfc_tag_t *t) {
    char uid[40], l2[64], l3[64];
    int k = 0;
    for (int i = 0; i < t->uid_len; i++) k += snprintf(uid + k, sizeof uid - k, i ? ":%02X" : "%02X", t->uid[i]);
    snprintf(l2, sizeof l2, "%s  ATQA %02X%02X  SAK %02X", type_name(t->protocol), t->atqa[0], t->atqa[1], t->sak);
    l3[0] = 0;
    const char *title = "Tag";
    if (t->protocol == WUP_NFC_T2T) {
        int pages = wup_nfc_t2_pages();
        if (pages > 0 && !wup_nfc_t2_read(0, pages, mem)) {
            title = pages == 45 ? "NTAG213" : pages == 135 ? "NTAG215" : pages == 231 ? "NTAG216" : "Type 2 tag";
            const uint8_t *id = mem + 21 * 4;                 /* an amiibo: its figure, pages 21-22 */
            if (pages == 135 && mem[0x0c] == 0xf1 && mem[0x0d] == 0x10 && mem[0x0e] == 0xff && mem[0x0f] == 0xee) {
                title = "amiibo";
                snprintf(l3, sizeof l3, "Figure %02X%02X%02X%02X %02X%02X%02X%02X", id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7]);
            } else snprintf(l3, sizeof l3, "%d bytes read", pages * 4);
            log_hex(mem, pages * 4);
        } else { snprintf(l3, sizeof l3, "Could not read it"); logf_("[nfc] GET_VERSION/read failed (pages %d)", pages); }
    }
    screen(title, uid, l2, l3[0] ? l3 : NULL);
}

int main(void) {
    wup_screen();
    wup_net_init();                                           /* (the log over Wi-Fi, if the menu was connected) */
    screen("NFC Reader", "Starting the reader", NULL, NULL);
    if (wup_nfc_open()) {
        screen("NFC Reader", "The reader did not start", "It needs the Homebrew Menu's latest version", NULL);
        while (!(wup_pressed() & WUP_B)) wup_sleep(16);
        return 0;
    }
    screen("NFC Reader", "Hold a tag to the NFC mark", "Lower left, under the screen", NULL);
    uint8_t last[10]; int last_len = -1;
    for (;;) {
        if (wup_pressed() & WUP_B) break;
        wup_nfc_tag_t t;
        if (wup_nfc_poll(&t) == 1) {
            if (t.uid_len != last_len || memcmp(t.uid, last, t.uid_len)) {
                show(&t);
                memcpy(last, t.uid, t.uid_len); last_len = t.uid_len;
            }
            uint8_t rd[2] = { 0x30, 0x00 }, r[16];            /* still there? (a READ of page 0) */
            if (t.protocol != WUP_NFC_T2T || wup_nfc_transceive(rd, 2, r, sizeof r, 100) < 0) {
                wup_nfc_release();
                if (t.protocol == WUP_NFC_T2T) { last_len = -1; screen("NFC Reader", "Hold a tag to the NFC mark", "Lower left, under the screen", NULL); }
            }
        }
        wup_sleep(50);
    }
    wup_nfc_close();
    return 0;
}
