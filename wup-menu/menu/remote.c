/* The TV remote: the TV button on the home screen opens it, TV (or B) closes it; everything in it is touch. It sends
 * with the IR port on the top edge (libwup: wup_ir_send_*, the kernel's ir.c), as one of the popular US TV brands'
 * remotes. Their codes: IRDB (github.com/probonopd/irdb, codes/<brand>/TV) and Flipper-IRDB (github.com/Lucaslhm/
 * Flipper-IRDB, TVs/<brand>), as noted on each. The remote chosen (Remotes: a tile each) is kept in /config/remote, by name.
 * Sending takes up to a quarter second: it runs from the menu's loop (ui_defer), never inside an LVGL event. */
#include <stdio.h>
#include <string.h>
#include "menu.h"
#include "fs.h"
#include "remote_icons.h"

enum { K_POWER, K_INPUT, K_MUTE, K_MENU, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_OK, K_BACK, K_HOME, K_VOLU, K_VOLD, K_CHU, K_CHD,
       K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9, K_DASH, K_ENTER, NKEYS, K_NUM = NKEYS };   /* (K_NUM: the 123 key, no code) */

/* ---- the remotes, in alphabetical order (-1: the source has no code for that key; it is shown off) */
enum { P_SAMSUNG, P_NEC, P_SONY12 };
typedef struct { const char *name; int proto, addr; short code[NKEYS]; } brand_t;
#define N -1
#define ROKU { 0x97, N, 0x20, N, 0x19, 0x33, 0x1e, 0x2d, 0x2a, 0x66, 0x03, 0x0f, 0x10, N, N, N, N, N, N, N, N, N, N, N, N, N, N }
static const brand_t brands[] = {
    /*                              power input mute menu  up  down left right  ok  back home vol+ vol- ch+ ch-   0 .. 9                     dash enter */
    { "Hisense TV",  P_NEC, 4,      {  8, 0x0b,  9, 0x43, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x04, 0x4a, 2, 3, 0, 1,   N, N, N, N, N, N, N, N, N, N,  N, N } },   /* Flipper-IRDB Hisense_55U6K */
    { "Insignia TV", P_NEC, 0x0586, { 15,  29, 14,  20,  66,  67,  22,  21,  24,  27,   N, 12, 13, 10, 11,   9, 0, 1, 2, 3, 4, 5, 6, 7, 8,  N, 24 } },   /* IRDB Insignia/TV/134,5 */
    { "LG TV",       P_NEC, 4,      {  8,  11,  9,  67,  64,  65,   7,   6,  68,  40,   N,  2,  3,  0,  1,  16, 17, 18, 19, 20, 21, 22, 23, 24, 25, N, 68 } },  /* IRDB LG/TV/4,-1 */
    { "Roku TV",     P_NEC, 0xc7ea, ROKU },                                                                                      /* Flipper-IRDB TCL_Roku_TV (every Roku TV) */
    { "Samsung TV",  P_SAMSUNG, 7,  {  2,   1, 15,  26,  96,  97, 101,  98, 104,  88, 121,  7, 11, 18, 16,  17, 4, 5, 6, 8, 9, 10, 12, 13, 14, N, 104 } }, /* IRDB Samsung/TV/7,7 */
    { "Sony TV",     P_SONY12, 1,   { 21,  37, 20,  96, 116, 117,  52,  51, 101,  99,   N, 18, 19, 16, 17,   9, 0, 1, 2, 3, 4, 5, 6, 7, 8,  N, 11 } },   /* IRDB Sony/TV/1,-1 */
    { "TCL TV",      P_NEC, 0xc7ea, ROKU },                                                                                      /* (US TCL sets: Roku TVs) */
    { "Toshiba TV",  P_NEC, 64,     { 18,  15, 16, 128,   N,   N,   N,   N,   N,  88,   N, 26, 30, 27, 31,   0, 1, 2, 3, 4, 5, 6, 7, 8, 9,  N, 23 } },   /* IRDB Toshiba/TV/64,-1 */
    { "Vizio TV",    P_NEC, 4,      {  8, 0x2f,  9, 0x4f, 0x45, 0x46, 0x47, 0x48, 0x44, 0x4a, 0x2d, 2, 3, 0, 1,
                                       0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, N, 0x44 } },                    /* Flipper-IRDB Vizio */
};
#undef ROKU
#undef N
#define NBRANDS ((int)(sizeof brands / sizeof brands[0]))
static int current = -1;                           /* the remote in use */

#define CUR_MAGIC 0x31525543u                      /* "CUR1" */
static struct { uint32_t magic; char name[28]; } saved;
static void load_current(void) {
    if (current >= 0) return;
    current = 0;
    for (int i = 0; i < NBRANDS; i++) if (!strcmp(brands[i].name, "Samsung TV")) current = i;   /* (the default) */
    if (fs_read("/config/remote", 0, &saved, sizeof saved) == (int)sizeof saved && saved.magic == CUR_MAGIC)
        for (int i = 0; i < NBRANDS; i++) if (!strncmp(brands[i].name, saved.name, sizeof saved.name)) current = i;
}
static void save_current(void) {
    if (!fs_ok()) return;
    memset(&saved, 0, sizeof saved); saved.magic = CUR_MAGIC; snprintf(saved.name, sizeof saved.name, "%s", brands[current].name);
    lfs_mkdir(&fs_lfs, "/config"); fs_write("/config/remote", &saved, sizeof saved);
}
static int has_code(int k) { return k == K_NUM || brands[current].code[k] >= 0; }

/* ---- sending (from the loop: ui_defer) */
static int pending = -1;
static void send_now(void) {
    int k = pending; pending = -1;
    if (k < 0 || k >= NKEYS) return;
    const brand_t *b = &brands[current]; int c = b->code[k];
    if (c < 0) return;
    switch (b->proto) {
    case P_SAMSUNG: wup_ir_send_samsung((uint8_t)b->addr, (uint8_t)c); break;
    case P_NEC: wup_ir_send_nec((uint16_t)b->addr, (uint8_t)c); break;
    case P_SONY12: wup_ir_send_sony(12, (uint16_t)b->addr, (uint8_t)c, 0); break;
    }
}

/* ---- the look: the menu's colours, keys a step lighter, wells a step darker */
typedef struct { lv_color_t key, key2, well, edge, ink, sub, power, card; } pal_t;
/* a grey the 16-bit screen shows neutral: level 0..31 in red and blue, its match of 0..63 in green (a plain #F1F3F5
   comes out pink: its green lands a step below its red and blue) */
static lv_color_t grey(int l) {                    /* (as the screen expands them back: r5 << 3 | r5 >> 2, g6 << 2 | g6 >> 4) */
    int g6 = (l * 63 + 15) / 31;
    return lv_color_make((uint8_t)(l << 3 | l >> 2), (uint8_t)(g6 << 2 | g6 >> 4), (uint8_t)(l << 3 | l >> 2));
}
static pal_t pal(void) {
    pal_t p;
    if (M.cfg.light) {
        p.card = lv_color_hex(0xffffff); p.key = grey(29); p.key2 = grey(28); p.well = grey(30);
        p.edge = grey(27); p.ink = lv_color_hex(0x202124); p.sub = lv_color_hex(0x5f6368); p.power = lv_color_hex(0xd93025);
    } else {
        p.card = lv_color_hex(0x282b30); p.key = lv_color_hex(0x343840); p.key2 = lv_color_hex(0x3d424a); p.well = lv_color_hex(0x23262b);
        p.edge = lv_color_hex(0x464b54); p.ink = lv_color_hex(0xf2f2f2); p.sub = lv_color_hex(0xa0a6ad); p.power = lv_color_hex(0xe5484d);
    }
    return p;
}
#define BLUE lv_palette_main(LV_PALETTE_BLUE)

/* ---- keys: buttons outside the focus group (touch only), their icon and label recoloured with their state */
typedef struct { int k; lv_obj_t *icon, *label; lv_color_t icon_ink, label_ink; } keyinfo_t;
static void tint(const keyinfo_t *ki, int white) {          /* pressed: white; else the key's own colours */
    if (ki->icon) { lv_obj_set_style_image_recolor(ki->icon, white ? lv_color_white() : ki->icon_ink, 0); lv_obj_set_style_image_recolor_opa(ki->icon, LV_OPA_COVER, 0); }
    if (ki->label) lv_obj_set_style_text_color(ki->label, white ? lv_color_white() : ki->label_ink, 0);
}
static int repeats(int k) { return k == K_VOLU || k == K_VOLD || k == K_CHU || k == K_CHD || k == K_UP || k == K_DOWN || k == K_LEFT || k == K_RIGHT; }
static void numpad_open(void);
static void key_event(lv_event_t *e) {
    keyinfo_t *ki = lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_DELETE) { lv_free(ki); return; }
    if (!has_code(ki->k)) return;                       /* (a key the remote lacks: nothing, no sound) */
    if (code == LV_EVENT_PRESSED) {
        tint(ki, 1); sound_click();
        if (ki->k == K_NUM) return;
        pending = ki->k; ui_defer(send_now);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) tint(ki, 0);
    else if (code == LV_EVENT_LONG_PRESSED_REPEAT && repeats(ki->k)) { pending = ki->k; ui_defer(send_now); }   /* (held: again, as a remote repeats) */
    else if (code == LV_EVENT_CLICKED && ki->k == K_NUM) numpad_open();
}
static lv_obj_t *key(lv_obj_t *parent, int x, int y, int w, int h, int r, int k, const lv_image_dsc_t *icon, const char *label,
                     const lv_font_t *font, int row) {
    pal_t p = pal();
    int live = has_code(k), power = k == K_POWER;
    lv_obj_t *b = lv_button_create(parent);
    lv_group_remove_obj(b);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, x, y); lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, r, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(b, !live ? p.well : power ? p.power : p.key, 0);
    lv_obj_set_style_border_width(b, power && live ? 0 : 1, 0); lv_obj_set_style_border_color(b, p.edge, 0);
    if (live) { lv_obj_set_style_bg_color(b, BLUE, LV_STATE_PRESSED); lv_obj_set_style_border_width(b, 0, LV_STATE_PRESSED); }
    lv_obj_set_flex_flow(b, row ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(b, 4, 0); lv_obj_set_style_pad_column(b, 8, 0);
    keyinfo_t *ki = lv_malloc(sizeof *ki); memset(ki, 0, sizeof *ki); ki->k = k;
    ki->icon_ink = ki->label_ink = !live ? p.sub : power ? lv_color_white() : p.ink;
    if (icon && label && !row && live) ki->label_ink = p.sub;   /* (a label under an icon: quieter) */
    if (icon) { ki->icon = lv_image_create(b); lv_image_set_src(ki->icon, icon); }
    if (label) {
        ki->label = lv_label_create(b); lv_label_set_text(ki->label, label);
        lv_obj_set_style_text_font(ki->label, font ? font : &inter_16, 0);
    }
    if (!live) lv_obj_set_style_opa(b, LV_OPA_60, 0);
    tint(ki, 0);
    lv_obj_add_event_cb(b, key_event, LV_EVENT_ALL, ki);
    return b;
}

/* ---- the number pad, over the remote */
static lv_obj_t *pad;
static void pad_close(lv_event_t *e) { (void)e; if (pad) { sound_click(); lv_obj_delete_async(pad); pad = 0; } }
static void pad_scrim(lv_event_t *e) { if (lv_event_get_target(e) == lv_event_get_current_target(e)) pad_close(e); }
static void numpad_open(void) {
    pal_t p = pal();
    pad = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(pad); lv_obj_set_size(pad, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(pad, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_FLOATING); lv_obj_set_pos(pad, 0, 0);   /* (over the screen's column, not in it) */
    lv_obj_set_style_bg_color(pad, lv_color_black(), 0); lv_obj_set_style_bg_opa(pad, 120, 0);
    lv_obj_add_flag(pad, LV_OBJ_FLAG_CLICKABLE); lv_obj_add_event_cb(pad, pad_scrim, LV_EVENT_CLICKED, NULL);
    lv_obj_t *box = lv_obj_create(pad);
    lv_obj_remove_style_all(box); lv_obj_set_size(box, 340, 352); lv_obj_align(box, LV_ALIGN_TOP_MID, 5, 102);
    lv_obj_set_style_radius(box, 24, 0); lv_obj_set_style_bg_color(box, p.card, 0); lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(box, 1, 0); lv_obj_set_style_border_color(box, p.edge, 0);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE); lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *h = lv_label_create(box); lv_label_set_text(h, "Numbers"); lv_obj_set_style_text_color(h, p.sub, 0);
    lv_obj_set_pos(h, 22, 14);
    lv_obj_t *x = lv_button_create(box); lv_group_remove_obj(x); lv_obj_remove_style_all(x);
    lv_obj_set_size(x, 32, 32); lv_obj_set_pos(x, 340 - 26 - 16, 10); lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(x, p.key2, 0); lv_obj_set_style_bg_opa(x, LV_OPA_COVER, 0); lv_obj_set_style_bg_opa(x, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_t *xi = lv_image_create(x); lv_image_set_src(xi, &ri_close); lv_obj_center(xi);
    lv_obj_set_style_image_recolor(xi, p.ink, 0); lv_obj_set_style_image_recolor_opa(xi, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(x, pad_close, LV_EVENT_CLICKED, NULL);
    static const int ks[12] = { K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9, K_DASH, K_0, K_ENTER };
    static const char *const ls[12] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "-", "0", "OK" };   /* (ASCII: the menu's fonts) */
    for (int i = 0; i < 12; i++)
        key(box, 20 + (i % 3) * 102, 52 + (i / 3) * 74, 94, 64, 16, ks[i], NULL, ls[i], i == 11 ? &inter_20 : &inter_24, 0);
}

/* ---- the remote */
static void remotes_screen(lv_obj_t *scr);
static void on_close(lv_event_t *e) { (void)e; ui_home(); }
static void on_chip(lv_event_t *e) { (void)e; ui_push(remotes_screen); }
static lv_obj_t *round_button(lv_obj_t *parent, int d, const lv_image_dsc_t *icon, lv_color_t bg, lv_color_t ink, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent); lv_group_remove_obj(b); lv_obj_remove_style_all(b);
    lv_obj_set_size(b, d, d); lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, bg, 0); lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0); lv_obj_set_style_bg_opa(b, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_t *im = lv_image_create(b); lv_image_set_src(im, icon); lv_obj_center(im);
    lv_obj_set_style_image_recolor(im, ink, 0); lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}
void remote_screen(lv_obj_t *scr) {
    load_current();
    pad = 0;
    pal_t p = pal();
    lv_obj_t *after = 0, *right = 0;
    lv_obj_t *a = ui_bar(scr, "TV Remote", NULL, &after, &right);
    lv_obj_t *chip = lv_button_create(after); lv_group_remove_obj(chip); lv_obj_remove_style_all(chip);
    lv_obj_set_size(chip, LV_SIZE_CONTENT, 34); lv_obj_set_style_radius(chip, 17, 0); lv_obj_set_style_pad_hor(chip, 14, 0);
    lv_obj_set_style_bg_color(chip, p.key2, 0); lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0); lv_obj_set_style_bg_opa(chip, LV_OPA_70, LV_STATE_PRESSED);
    lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW); lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip, 8, 0);
    lv_obj_t *ti = lv_image_create(chip); lv_image_set_src(ti, &ri_tv);
    lv_obj_set_style_image_recolor(ti, p.sub, 0); lv_obj_set_style_image_recolor_opa(ti, LV_OPA_COVER, 0);
    lv_obj_t *tl = lv_label_create(chip); lv_label_set_text(tl, brands[current].name); lv_obj_set_style_text_font(tl, &inter_16, 0);
    lv_obj_set_style_text_color(tl, p.ink, 0);
    lv_obj_t *dn = lv_image_create(chip); lv_image_set_src(dn, &ri_small_down);
    lv_obj_set_style_image_recolor(dn, p.sub, 0); lv_obj_set_style_image_recolor_opa(dn, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(chip, on_chip, LV_EVENT_CLICKED, NULL);
    round_button(right, 44, &ri_close, p.key2, p.ink, on_close);
    /* the face, in the 416 px below the bar (the mockups' layout) */
    key(a, 40, 66, 84, 84, 42, K_POWER, &ri_power, NULL, NULL, 0);
    key(a, 140, 66, 84, 84, 22, K_INPUT, &ri_input, "Input", NULL, 0);
    key(a, 40, 166, 84, 84, 22, K_MUTE, &ri_mute, "Mute", NULL, 0);
    key(a, 140, 166, 84, 84, 22, K_NUM, NULL, "123", &inter_24, 0);
    key(a, 40, 266, 184, 84, 22, K_MENU, &ri_menu, "Menu", NULL, 0);
    /* the D-pad: a well, four arrows, OK */
    int cx = 432, cy = 176, R = 122;
    lv_obj_t *well = lv_obj_create(a);
    lv_obj_remove_style_all(well); lv_obj_set_size(well, 2 * R, 2 * R); lv_obj_set_pos(well, cx - R, cy - R);
    lv_obj_set_style_radius(well, LV_RADIUS_CIRCLE, 0); lv_obj_set_style_bg_color(well, p.well, 0); lv_obj_set_style_bg_opa(well, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(well, 1, 0); lv_obj_set_style_border_color(well, p.edge, 0);
    lv_obj_remove_flag(well, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    static const struct { int k, dx, dy; const lv_image_dsc_t *ic; } arrows[4] = {
        { K_UP, 0, -84, &ri_chev_up }, { K_DOWN, 0, 84, &ri_chev_down }, { K_LEFT, -84, 0, &ri_chev_left }, { K_RIGHT, 84, 0, &ri_chev_right } };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = key(a, cx + arrows[i].dx - 34, cy + arrows[i].dy - 34, 68, 68, LV_RADIUS_CIRCLE, arrows[i].k, arrows[i].ic, NULL, NULL, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(b, 0, 0);   /* (in the well: no key of their own until pressed) */
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_STATE_PRESSED);
    }
    lv_obj_t *ok = key(a, cx - 48, cy - 48, 96, 96, LV_RADIUS_CIRCLE, K_OK, NULL, "OK", &inter_24, 0);
    lv_obj_set_style_bg_color(ok, has_code(K_OK) ? p.key2 : p.well, 0);
    lv_obj_set_style_border_width(ok, 6, 0); lv_obj_set_style_border_color(ok, p.well, 0);
    key(a, cx - 122, cy + R + 16, 116, 48, 24, K_BACK, &ri_back, "Back", NULL, 1);
    key(a, cx + 6, cy + R + 16, 116, 48, 24, K_HOME, &ri_home, "Home", NULL, 1);
    /* volume and channel: a pill holding two round keys, each centred on the pill's end (an even 9 px around) */
    for (int i = 0; i < 2; i++) {
        int x = 640 + i * 102, y = 58, w = 80, h = 300;
        lv_obj_t *pl = lv_obj_create(a);
        lv_obj_remove_style_all(pl); lv_obj_set_size(pl, w, h); lv_obj_set_pos(pl, x, y);
        lv_obj_set_style_radius(pl, 40, 0); lv_obj_set_style_bg_color(pl, p.well, 0); lv_obj_set_style_bg_opa(pl, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(pl, 1, 0); lv_obj_set_style_border_color(pl, p.edge, 0);
        lv_obj_remove_flag(pl, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *l = lv_label_create(pl); lv_label_set_text(l, i ? "CH" : "VOL"); lv_obj_set_style_text_font(l, &inter_16, 0);
        lv_obj_set_style_text_color(l, p.sub, 0); lv_obj_center(l);
        key(a, x + 9, y + 9, 62, 62, LV_RADIUS_CIRCLE, i ? K_CHU : K_VOLU, i ? &ri_chev_up : &ri_plus, NULL, NULL, 0);
        key(a, x + 9, y + h - 71, 62, 62, LV_RADIUS_CIRCLE, i ? K_CHD : K_VOLD, i ? &ri_chev_down : &ri_minus, NULL, NULL, 0);
    }
}

/* ---- remotes: every one as a tile, 3 x 3, in alphabetical order (the table is); the one in use outlined and checked */
static void on_pick(lv_event_t *e) {
    current = (int)(intptr_t)lv_event_get_user_data(e); save_current(); ui_pop();
}
static void on_tile_down(lv_event_t *e) { (void)e; sound_click(); }
static void on_back(lv_event_t *e) { (void)e; ui_pop(); }
static void remotes_screen(lv_obj_t *scr) {
    load_current();
    pal_t p = pal();
    lv_obj_t *left = 0;
    lv_obj_t *a = ui_bar(scr, "Remotes", &left, NULL, NULL);
    round_button(left, 44, &ri_back_title, p.key2, p.ink, on_back);
    const int cols = 3, gap = 16, x0 = 32, y0 = 24, tw = (854 - 2 * x0 - (cols - 1) * gap) / cols, th = (416 - 2 * y0 - 2 * gap) / 3;
    for (int i = 0; i < NBRANDS; i++) {
        int cur = i == current;
        lv_obj_t *b = lv_button_create(a); lv_group_remove_obj(b); lv_obj_remove_style_all(b);
        lv_obj_set_pos(b, x0 + (i % cols) * (tw + gap), y0 + (i / cols) * (th + gap)); lv_obj_set_size(b, tw, th);
        lv_obj_set_style_radius(b, 20, 0);
        lv_obj_set_style_bg_color(b, p.key, 0); lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(b, p.key2, LV_STATE_PRESSED);
        lv_obj_set_style_border_width(b, cur ? 3 : 1, 0); lv_obj_set_style_border_color(b, cur ? BLUE : p.edge, 0);
        lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN); lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(b, 8, 0);
        lv_obj_t *im = lv_image_create(b); lv_image_set_src(im, &ri_tv_tile);
        lv_obj_set_style_image_recolor(im, cur ? BLUE : p.ink, 0); lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
        char name[24]; snprintf(name, sizeof name, "%s", brands[i].name);
        char *tv = strstr(name, " TV"); if (tv) *tv = 0;   /* (the tiles: the brand alone; the remote's chip says "Samsung TV") */
        lv_obj_t *n = lv_label_create(b); lv_label_set_text(n, name); lv_obj_set_style_text_font(n, &inter_24, 0); lv_obj_set_style_text_color(n, p.ink, 0);
        if (cur) {                                       /* the check, in the top right corner */
            lv_obj_t *c = lv_obj_create(b); lv_obj_remove_style_all(c);
            lv_obj_add_flag(c, LV_OBJ_FLAG_IGNORE_LAYOUT); lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(c, 26, 26); lv_obj_align(c, LV_ALIGN_TOP_RIGHT, -9, 9); lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(c, BLUE, 0); lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
            lv_obj_t *ck = lv_image_create(c); lv_image_set_src(ck, &ri_check_small); lv_obj_center(ck);
            lv_obj_set_style_image_recolor(ck, lv_color_white(), 0); lv_obj_set_style_image_recolor_opa(ck, LV_OPA_COVER, 0);
        }
        lv_obj_add_event_cb(b, on_tile_down, LV_EVENT_PRESSED, NULL);
        lv_obj_add_event_cb(b, on_pick, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}
int remote_owns(ui_screen_fn f) { return f == remote_screen || f == remotes_screen; }
