/* NFC: the reader under the screen's lower left, a Broadcom BCM20791B2 NFC controller on the SPI bus, driven the way the
 * stock firmware's HAL drives it (LVC rev 7677; found 2026-11-29, proven on the pad with a probe app):
 *
 *   chip select 0xF0005104 (drvspi device 2, beside the flash 0xF00050F8 and the UIC 0xF00050FC: spi.c)
 *   power       0xF0005110 (LVC GPIO index 3, an output: 0xF200 low, 0xF300 high; LVC 0x523d2, 0x509de)
 *   ready       0xF000510C (LVC GPIO index 2, an input, 0xD800, bit 10 its level): low = the chip is ready to be
 *               written after a select, or has a frame for us (LVC's 1 ms cyclic handler 0x5264a watches it)
 *   write  CS low, the ready line low, 01 00 <length, big-endian> <payload>, the line high again (<= 4 ms), CS high
 *          (LVC 0x52ab0)
 *   read   CS low, 02 00, <length, big-endian>, <length bytes> (<= 660), CS high (LVC 0x52bde)
 *   payload type in its first byte: 0x10 NCI, 0x01 HCI command / 0x04 HCI event (Broadcom's vendor commands, the
 *   patch), 0xF0 the SPI layer's own (configuration: 0xF0 n ... answered with 0xF0 n|0x80 ...)
 *
 * Start (LVC 0x5088c, 0x50394, 0x8f468, 0x50316, 0x4fbba): power on, 150 ms, the SPI layer's configuration, NCI
 * CORE_RESET + CORE_INIT; vendor command 0xFC0C; the patchram (the .hcd in LVC_: "download mini-driver" 0xFC2E, its
 * Write_RAM records, Launch_RAM, 250 ms); CORE_RESET + CORE_INIT on the patched firmware; the SPI layer's 0xF0 01 03 EF;
 * sleep mode off (0xFC27); Nintendo's four CORE_SET_CONFIGs (ADPLL 0xCE, power level 0xA9, total duration 0x00,
 * retransmission 0xBC). Then RF discovery: NFC-A, Type 2 tags through the Frame interface, ISO-DEP through its own.
 *
 * The patch is Nintendo's (Broadcom's, for Nintendo): read from the running bank at every start, never stored again or
 * shipped, as radio.c does with the Wi-Fi firmware. */
#include "os.h"
#include "../../libwup/include/wupk.h"

#define CS     0xf0005104u
#define PWR    0xf0005110u
#define RDY    0xf000510cu
#define MAXF   660
#define LVC_PATCH_NAME 0xb47bfu                   /* (LVC rev 7677: the .hcd's name, then its records; LVC 0x52374) */
#define LVC_PATCH      0xb47f7u
#define PATCH_LEN      0xad8u
static const char patch_name[] = "BCM20791B2_002.003.022.0023.0000_Customers_Nintendo.hcd";

enum { OFF, IDLE, DISCOVERING, ACTIVE };
static int st;
static int lk = -1;
static void lock(void) { if (sched_current() >= 0) { if (lk < 0) lk = sem_new(1, 1); sem_wait(lk, -1); } }
static void unlock(void) { if (sched_current() >= 0 && lk >= 0) sem_signal(lk); }

/* ---- what has come in (dispatch) ---- */
static u8 rx[MAXF + 4];
static volatile int rsp_seen, hci_seen, f0_seen, data_done;
static u16 rsp_id, hci_op;
static u8 rsp[64], rsp_len, hci_status;
static u8 data[1024]; static u32 data_len;
static int gen_err, if_err, credits;
static volatile int deactivated;
static u8 disc_id = 0xff, disc_proto, disc_select;
static u8 rf_id, rf_iface, max_payload;
static wupk_nfc_tag_t tag;

static void dispatch(const u8 *p, u32 n) {
    if (n >= 7 && p[0] == 0x04 && p[1] == 0x0e) { hci_op = p[4] | p[5] << 8; hci_status = p[6]; hci_seen = 1; return; }
    if (n >= 2 && p[0] == 0xf0) { f0_seen = 1; return; }
    if (n < 4 || p[0] != 0x10) { klog("nfc: frame %02x... (%u) ignored\n", p[0], n); return; }
    const u8 *q = p + 1; u32 len = q[2] < n - 4 ? q[2] : n - 4;
    const u8 *pl = q + 3;
    int mt = q[0] >> 5, gid = q[0] & 0x0f, oid = q[1] & 0x3f;
    if (mt == 0) {                                     /* data (connection 0: the tag); pbf set: more follows */
        u32 k = len < sizeof data - data_len ? len : sizeof data - data_len;
        memcpy(data + data_len, pl, k); data_len += k;
        if (!(q[0] & 0x10)) data_done = 1;
    } else if (mt == 2) {                              /* a response */
        rsp_id = (u16)(gid << 8 | oid); rsp_len = len < sizeof rsp ? len : sizeof rsp; memcpy(rsp, pl, rsp_len); rsp_seen = 1;
    } else if (mt == 3 && gid == 1 && oid == 5 && len >= 7) {   /* RF_INTF_ACTIVATED_NTF */
        rf_id = pl[0]; rf_iface = pl[1]; max_payload = pl[4] ? pl[4] : 0xff; credits = pl[5];
        memset(&tag, 0, sizeof tag);
        tag.protocol = pl[2]; tag.tech = pl[3];
        if (pl[3] == 0x00 && len >= 7 + (u32)pl[6] && pl[6] >= 3) {   /* NFC-A poll: SENS_RES, NFCID1, SEL_RES */
            const u8 *t = pl + 7;
            tag.atqa[0] = t[0]; tag.atqa[1] = t[1];
            tag.uid_len = t[2] <= 10 ? t[2] : 10; memcpy(tag.uid, t + 3, tag.uid_len);
            if (t[3 + t[2]]) tag.sak = t[4 + t[2]];
        }
        st = ACTIVE; deactivated = 0;
    } else if (mt == 3 && gid == 1 && oid == 3 && len >= 3) {   /* RF_DISCOVER_NTF: several tags; the first is taken */
        if (disc_id == 0xff) { disc_id = pl[0]; disc_proto = pl[1]; }
        if (pl[len - 1] != 2) disc_select = 1;          /* (the last one: 0, or 1 the controller's limit) */
    } else if (mt == 3 && gid == 1 && oid == 6) {      /* RF_DEACTIVATE_NTF: the tag gone, or our deactivate done */
        st = len && pl[0] == 0 ? IDLE : DISCOVERING; deactivated = 1;
    } else if (mt == 3 && gid == 0 && oid == 6) {      /* CORE_CONN_CREDITS_NTF */
        for (u32 i = 1; i + 1 < len; i += 2) if (pl[i] == 0) credits += pl[i + 1];
    } else if (mt == 3 && gid == 0 && oid == 7 && len) gen_err = pl[0];       /* CORE_GENERIC_ERROR_NTF */
    else if (mt == 3 && gid == 0 && oid == 8 && len) if_err = pl[0];          /* CORE_INTERFACE_ERROR_NTF */
}

/* ---- frames ---- */
static int rdy_low(void) { return !(REG(RDY) & 0x400); }

static int frame_read(void) {
    static const u8 cmd[2] = { 2, 0 };
    u8 len[2] = { 0, 0 };
    spi_begin(CS);
    int err = spi_send(cmd, 2);
    if (!err) err = spi_recv(len, 2);
    u32 n = (u32)len[0] << 8 | len[1];
    if (!err && n && n <= MAXF) err = spi_recv(rx, n);
    spi_end(CS);
    if (err || !n || n > MAXF) { klog("nfc: read %d, length %02x %02x\n", err, len[0], len[1]); return -1; }
    dispatch(rx, n);
    return (int)n;
}
static void drain(void) { for (int i = 0; i < 16 && rdy_low(); i++) if (frame_read() < 0) break; }

static int frame_write(const u8 *pl, u32 n, int wait_ready) {
    static u8 f[4 + 260];
    if (n > sizeof f - 4) return -1;
    drain();                                           /* (the chip's frames first: never write over a pending one) */
    f[0] = 1; f[1] = 0; f[2] = (u8)(n >> 8); f[3] = (u8)n; memcpy(f + 4, pl, n);
    spi_begin(CS);
    int err = 0;
    if (wait_ready) for (u32 t = time_us(); !rdy_low(); ) if (time_us() - t > 20000) { err = -2; break; }
    if (!err) err = spi_send(f, n + 4);
    for (u32 t = time_us(); rdy_low() && time_us() - t < 5000; ) continue;
    spi_end(CS);
    if (err) klog("nfc: write %02x %02x...: %d\n", pl[0], n > 1 ? pl[1] : 0, err);
    return err;
}

/* frames until *flag (or ms pass): 0, or -1 */
static int wait_for(volatile int *flag, int ms) {
    for (u32 t = ticks_ms; !*flag; ) {
        if ((int)(ticks_ms - t) > ms) return -1;
        if (rdy_low()) frame_read(); else sched_sleep(1);
    }
    return 0;
}

/* an NCI command: its status (0 = OK), or < 0 no answer */
static int nci(const u8 *c, u32 n, int ms) {
    u8 b[260]; b[0] = 0x10; memcpy(b + 1, c, n);
    u16 id = (u16)((c[0] & 0x0f) << 8 | (c[1] & 0x3f));
    rsp_seen = 0;
    if (frame_write(b, n + 1, 1)) return -2;
    for (u32 t = ticks_ms; (int)(ticks_ms - t) <= ms; ) {
        if (wait_for(&rsp_seen, ms)) break;
        if (rsp_id == id) return rsp_len ? rsp[0] : 0;
        rsp_seen = 0;
    }
    klog("nfc: no answer to %02x %02x\n", c[0], c[1]);
    return -1;
}
/* a Broadcom vendor command (HCI): its status, or < 0 */
static int hci(u16 op, const u8 *p, u32 n, int ms) {
    u8 b[260]; b[0] = 0x01; b[1] = (u8)op; b[2] = (u8)(op >> 8); b[3] = (u8)n; memcpy(b + 4, p, n);
    hci_seen = 0;
    if (frame_write(b, n + 4, 1)) return -2;
    for (u32 t = ticks_ms; (int)(ticks_ms - t) <= ms; ) {
        if (wait_for(&hci_seen, ms)) break;
        if (hci_op == op) return hci_status;
        hci_seen = 0;
    }
    klog("nfc: no answer to vendor command %04x\n", op);
    return -1;
}

/* ---- start ---- */
static u8 patch[PATCH_LEN];
static int load_patch(void) {
    u8 sel = 0; u32 idx[64];
    flash_read(0xf000, &sel, 1);
    u32 bank = sel == 1 ? 0x500000u : 0x100000u;               /* (radio.c: the bank the selector boots) */
    if (flash_read(bank, idx, sizeof idx) || memcmp((u8 *)idx + 8, "INDX", 4)) return -1;
    u32 lvc = 0;
    for (int i = 8; i + 3 < 64; i += 4) if (!memcmp(&idx[i + 2], "LVC_", 4)) { lvc = bank + idx[i]; break; }
    char name[sizeof patch_name];
    if (!lvc || flash_read(lvc + LVC_PATCH_NAME, name, sizeof name) || memcmp(name, patch_name, sizeof name)) return -2;
    if (flash_read(lvc + LVC_PATCH, patch, sizeof patch)) return -3;
    u32 i = 0;                                                  /* whole Write_RAM / Launch_RAM records, nothing else */
    while (i + 3 <= sizeof patch) {
        u16 op = patch[i] | patch[i + 1] << 8;
        if (op != 0xfc4c && op != 0xfc4e) return -4;
        i += 3 + patch[i + 2];
    }
    return i == sizeof patch ? 0 : -5;
}

static int core_up(void) {
    static const u8 reset[4] = { 0x20, 0x00, 0x01, 0x01 }, init[3] = { 0x20, 0x01, 0x00 };
    if (nci(reset, sizeof reset, 800)) return -1;
    if (nci(init, sizeof init, 800)) return -1;
    return 0;
}

static int start(void) {
    u32 t0 = ticks_ms;
    REG(CS) = 0xc300;
    REG(RDY) = 0xd800;
    REG(PWR) = 0xf200;
    sched_sleep(20);
    REG(PWR) = 0xf300;                                          /* power on (LVC 0x523d2) */
    sched_sleep(150);
    static const u8 spi_cfg[10] = { 0xf0, 0x00, 0x01, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00 };   /* LVC 0x52d3c */
    f0_seen = 0;
    if (frame_write(spi_cfg, sizeof spi_cfg, 0) || wait_for(&f0_seen, 300)) return -1;
    if (core_up()) return -2;
    int e = load_patch();
    if (e) { klog("nfc: the patch is not in the firmware bank (%d)\n", e); return -3; }
    static const u8 poke[10] = { 0x08, 0x4c, 0x78, 0x06, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00 };   /* LVC 0x50728 */
    if (hci(0xfc0c, poke, sizeof poke, 1000)) return -4;
    u32 t1 = ticks_ms;
    if (hci(0xfc2e, NULL, 0, 1000)) return -5;                  /* download mini-driver */
    sched_sleep(50);
    for (u32 i = 0; i < sizeof patch; i += 3 + patch[i + 2])
        if (hci(patch[i] | patch[i + 1] << 8, patch + i + 3, patch[i + 2], 1000)) return -6;
    u32 t2 = ticks_ms;
    sched_sleep(250);                                           /* the patched firmware starting (LVC 0x8f3f8) */
    if (core_up()) return -7;
    static const u8 spi_cfg2[4] = { 0xf0, 0x01, 0x03, 0xef };   /* LVC 0x50334 */
    f0_seen = 0;
    if (frame_write(spi_cfg2, sizeof spi_cfg2, 1) || wait_for(&f0_seen, 300)) return -8;
    static const u8 sleep_off[12] = { 0 };                      /* 0xFC27: sleep mode, all off (LVC 0x50360) */
    if (hci(0xfc27, sleep_off, sizeof sleep_off, 1000)) return -9;
    static const u8 cfg[4][9] = {                               /* Nintendo's: ADPLL, power level, total duration, */
        { 0x20, 0x02, 0x04, 0x01, 0xce, 0x01, 0x01 },           /* retransmission (LVC 0x4fbba, 0x4fb68, 0xb434c, */
        { 0x20, 0x02, 0x06, 0x01, 0xa9, 0x03, 0x00, 0x00, 0x00 },   /* 0x522c4) */
        { 0x20, 0x02, 0x05, 0x01, 0x00, 0x02, 0x4d, 0x01 },
        { 0x20, 0x02, 0x06, 0x01, 0xbc, 0x03, 0x00, 0x00, 0x01 } };
    for (int i = 0; i < 4; i++) if (nci(cfg[i], cfg[i][2] + 3u, 800)) return -10;
    static const u8 map[] = { 0x21, 0x00, 0x07, 0x02,           /* RF_DISCOVER_MAP: Type 2 -> Frame, ISO-DEP -> ISO-DEP */
                              0x02, 0x01, 0x01, 0x04, 0x01, 0x02 };
    if (nci(map, sizeof map, 800)) return -11;
    klog("nfc: up in %u ms (the patch %u ms)\n", ticks_ms - t0, t2 - t1);
    return 0;
}

static void power_down(void) { REG(PWR) = 0xf200; st = OFF; }

/* ---- the services (kapi.c) ---- */
int nfc_open(void) {
    lock();
    int r = 0;
    if (st == OFF) {
        r = start();
        if (r) { klog("nfc: start failed (%d)\n", r); power_down(); }
        else st = IDLE;
    }
    unlock();
    return r;
}

int nfc_poll(void *tag_out) {
    wupk_nfc_tag_t *out = tag_out;
    lock();
    int r = 0;
    if (st == OFF) { unlock(); return -1; }
    drain();
    if (disc_select && st == DISCOVERING) {                     /* several tags: the first one */
        u8 sel[6] = { 0x21, 0x04, 0x03, disc_id, disc_proto, (u8)(disc_proto == 0x04 ? 0x02 : 0x01) };
        disc_select = 0;
        nci(sel, sizeof sel, 500);
    }
    if (st == IDLE) {
        static const u8 disc[6] = { 0x21, 0x03, 0x03, 0x01, 0x00, 0x01 };   /* NFC-A passive poll */
        disc_id = 0xff; disc_select = 0;
        if (!nci(disc, sizeof disc, 800)) st = DISCOVERING;
    }
    if (st == ACTIVE) { if (out) *out = tag; r = 1; }
    unlock();
    return r;
}

int nfc_transceive(const u8 *out, int n, u8 *in, int max, int ms) {
    lock();
    if (st != ACTIVE) { unlock(); return -2; }
    drain();
    data_len = 0; data_done = 0; gen_err = if_err = 0;
    u32 mp = max_payload ? max_payload : 0xff;
    if (mp > 255) mp = 255;
    int r = 0;
    for (int off = 0; off < n || (n == 0 && off == 0); ) {      /* data packets, connection 0 (segmented: pbf) */
        u32 k = (u32)(n - off) < mp ? (u32)(n - off) : mp;
        if (!credits) { for (u32 t = ticks_ms; !credits && st == ACTIVE && ticks_ms - t < 200; ) { if (rdy_low()) frame_read(); else sched_sleep(1); } }
        u8 b[4 + 255]; b[0] = 0x10; b[1] = (u8)((off + (int)k < n) ? 0x10 : 0x00); b[2] = 0; b[3] = (u8)k;
        memcpy(b + 4, out + off, k);
        if (frame_write(b, k + 4, 1)) { r = -4; break; }
        if (credits) credits--;
        off += (int)k;
        if (n == 0) break;
    }
    for (u32 t = ticks_ms; !r && !data_done; ) {
        if (st != ACTIVE) r = -2;
        else if (gen_err || if_err) r = (gen_err == 0xb2 || if_err == 0xb2) ? -3 : -4;   /* (0xB2: the tag's timeout) */
        else if ((int)(ticks_ms - t) > ms) r = -3;
        else if (rdy_low()) frame_read(); else sched_sleep(1);
    }
    if (!r) {
        u32 len = data_len;
        if (rf_iface == 0x01) {                                 /* Frame interface: a status byte last */
            if (!len || data[len - 1]) r = (len && data[len - 1] == 0xb2) ? -3 : -4;
            else len--;
        }
        if (!r) { if ((int)len > max) len = (u32)max; memcpy(in, data, len); r = (int)len; }
    }
    unlock();
    return r;
}

void nfc_release(void) {
    lock();
    if (st == ACTIVE || st == DISCOVERING) {
        static const u8 deact[4] = { 0x21, 0x06, 0x01, 0x00 };    /* RF_DEACTIVATE to idle */
        int was_active = st == ACTIVE;
        deactivated = 0;
        nci(deact, sizeof deact, 500);
        if (was_active) wait_for(&deactivated, 200);
        st = IDLE;
    }
    unlock();
}

void nfc_close(void) {
    if (st == OFF) return;
    nfc_release();
    lock();
    power_down();
    unlock();
}
