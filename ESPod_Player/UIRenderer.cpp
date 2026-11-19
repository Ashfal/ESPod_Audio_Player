#include "UIRenderer.h"
#include "LGFX_Config.h"
#include "Visualizer.h"
#include <lvgl.h>
#include <esp_heap_caps.h>
#include <driver/gpio.h>

#if (LVGL_VERSION_MAJOR != 8)
#error "This UIRenderer.cpp targets LVGL 8.3.x"
#endif

// ============================================================================
//  DESIGN NOTES
//  - UITask is the ONLY task that touches LVGL or the panel.
//  - The UI is a pure "view" of the shared globals in Config.h: every frame
//    updateUI() reads them (under dataMutex where the other tasks write them)
//    and updates widgets only when a value actually changed.
// ============================================================================

LGFX tft;

static const int SCREEN_W = 240;
static const int SCREEN_H = 240;
static const int HEADER_H = 30;
static const int BUF_LINES = 10;          // partial render buffer height (x2 buffers, internal DMA RAM)

// ============================================================================
//  PALETTE (reuses the RGB565 theme colours from Config.h)
// ============================================================================
static lv_color_t c565(uint16_t c) {
    uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
    return lv_color_make((r * 255) / 31, (g * 255) / 63, (b * 255) / 31);
}

static struct {
    lv_color_t bg, surface, accent, accentAlt, text, muted, divider, good, warn;
} pal;

static void initPalette() {
    pal.bg        = c565(COLOR_BG);
    pal.surface   = c565(COLOR_SURFACE);
    pal.accent    = c565(COLOR_ACCENT);
    pal.accentAlt = c565(COLOR_ACCENT_ALT);
    pal.text      = c565(COLOR_TEXT);
    pal.muted     = c565(COLOR_TEXT_MUTED);
    pal.divider   = c565(COLOR_DIVIDER);
    pal.good      = c565(COLOR_GOOD);
    pal.warn      = c565(COLOR_WARN);
}

// ============================================================================
//  DISPLAY DRIVER (LVGL <-> LovyanGFX, DMA, double buffered)
// ============================================================================
static lv_disp_draw_buf_t drawBuf;
static lv_disp_drv_t      dispDrv;

static void flushCb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p) {
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);

    tft.startWrite();
    // lv_color_t is native RGB565 (LV_COLOR_16_SWAP 0); LovyanGFX handles the
    // byte order for the panel. If colours look swapped, change to
    // (lgfx::swap565_t*) here.
    tft.pushImageDMA(area->x1, area->y1, w, h, (lgfx::rgb565_t *)&color_p->full);
    tft.endWrite();
    // Safe with two buffers: LVGL renders into the other one while this DMA
    // runs, and the next startWrite/pushImageDMA waits for it to finish.
    lv_disp_flush_ready(drv);
}

static bool initLvgl() {
    lv_init();

    const size_t bufPx = SCREEN_W * BUF_LINES;
    void *buf1 = heap_caps_malloc(bufPx * sizeof(lv_color_t), MALLOC_CAP_DMA);
    void *buf2 = heap_caps_malloc(bufPx * sizeof(lv_color_t), MALLOC_CAP_DMA);
    if (!buf1 || !buf2) {
        Serial.println("[UI] Failed to allocate LVGL draw buffers");
        return false;
    }

    lv_disp_draw_buf_init(&drawBuf, buf1, buf2, bufPx);
    lv_disp_drv_init(&dispDrv);
    dispDrv.hor_res  = tft.width();
    dispDrv.ver_res  = tft.height();
    dispDrv.flush_cb = flushCb;
    dispDrv.draw_buf = &drawBuf;
    lv_disp_drv_register(&dispDrv);
    return true;
}

// ============================================================================
//  SMALL WIDGET HELPERS
// ============================================================================
static lv_obj_t *newScreen() {
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_remove_style_all(s);
    lv_obj_set_size(s, SCREEN_W, SCREEN_H);
    lv_obj_set_style_bg_color(s, pal.bg, 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t *makeBox(lv_obj_t *parent, int x, int y, int w, int h, lv_color_t bg, int radius) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, bg, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *makeLabel(lv_obj_t *parent, const lv_font_t *font, lv_color_t color,
                           int x, int y, int w, lv_text_align_t align) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, color, 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_set_pos(l, x, y);
    if (w > 0) lv_obj_set_width(l, w);
    lv_label_set_text(l, "");
    return l;
}

static void setText(lv_obj_t *l, const char *s) {
    if (strcmp(lv_label_get_text(l), s) != 0) lv_label_set_text(l, s);
}

static void setHidden(lv_obj_t *o, bool hidden) {
    if (hidden) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else        lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static void animY(lv_obj_t *o, int to, uint32_t ms) {
    lv_anim_del(o, (lv_anim_exec_xcb_t)lv_obj_set_y);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, lv_obj_get_y(o), to);
    lv_anim_set_time(&a, ms);
    lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_y);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static lv_obj_t *makeFlatBar(lv_obj_t *parent, int x, int y, int w, int h, int maxVal,
                             lv_color_t track, lv_color_t fill) {
    lv_obj_t *b = lv_bar_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    lv_bar_set_range(b, 0, maxVal);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, track, LV_PART_MAIN);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(b, fill, LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_anim_time(b, 150, 0);
    return b;
}

// ---- animated equalizer ------------------------------------------------------
struct Equalizer {
    lv_obj_t *root;
    lv_obj_t *bar[5];
    float level[5];
    float phase;
    int h;
};

static void eqCreate(Equalizer &e, lv_obj_t *parent, int x, int y, int w, int h) {
    static const float init[5] = {0.35f, 0.55f, 0.42f, 0.6f, 0.38f};
    const int gap = 4;
    const int bw = (w - gap * 4) / 5;

    e.h = h;
    e.phase = 0;
    e.root = makeBox(parent, x, y, w, h, pal.bg, 0);
    lv_obj_set_style_bg_opa(e.root, LV_OPA_TRANSP, 0);

    for (int i = 0; i < 5; i++) {
        e.level[i] = init[i];
        int bh = max(3, (int)(h * init[i]));
        e.bar[i] = makeBox(e.root, i * (bw + gap), h - bh, bw, bh, pal.accent, 2);
    }
}

// 1 = bars follow the real audio spectrum (Visualizer.cpp); 0 = old fake animation
#define EQ_USE_REAL_AUDIO 1

static void eqUpdate(Equalizer &e, bool active) {
    for (int i = 0; i < 5; i++) {
        float target;
        if (!active) {
            target = 0.14f;
        } else {
#if EQ_USE_REAL_AUDIO
            target = 0.10f + 0.90f * ((float)vizLevel[i] / 255.0f);
#else
            target = 0.25f + 0.75f * fabsf(sinf(e.phase + i * 0.9f));
#endif
        }
        float k = (target > e.level[i]) ? 0.65f : 0.18f;     // fast attack, slower release
        e.level[i] += (target - e.level[i]) * k;
        int bh = max(3, (int)(e.h * e.level[i]));
        lv_obj_set_height(e.bar[i], bh);
        lv_obj_set_y(e.bar[i], e.h - bh);
    }
    e.phase += active ? 0.20f : 0.05f;
}

static void buildVolumeRow(lv_obj_t *scr, lv_obj_t **bar, lv_obj_t **num) {
    lv_obj_t *icon = makeLabel(scr, &lv_font_montserrat_14, pal.muted, 14, 212, 22, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(icon, LV_SYMBOL_VOLUME_MID);
    *bar = makeFlatBar(scr, 40, 220, 156, 6, MAX_VOLUME, pal.divider, pal.accent);
    *num = makeLabel(scr, &lv_font_montserrat_12, pal.muted, 202, 214, 26, LV_TEXT_ALIGN_RIGHT);
}

static void updateVolumeRow(lv_obj_t *bar, lv_obj_t *num) {
    int v = constrain((int)currentVolume, 0, MAX_VOLUME);
    if (lv_bar_get_value(bar) != v) lv_bar_set_value(bar, v, LV_ANIM_ON);
    char b[8];
    snprintf(b, sizeof(b), "%d", v);
    setText(num, b);
}

// ============================================================================
//  SHARED HEADER (lives on the top layer so it stays put during transitions)
// ============================================================================
static struct {
    lv_obj_t *root, *title, *dot, *batt;
} hdr;

static void buildHeader() {
    hdr.root = makeBox(lv_layer_top(), 0, 0, SCREEN_W, HEADER_H, pal.bg, 0);
    makeBox(hdr.root, 0, HEADER_H - 1, SCREEN_W, 1, pal.divider, 0);

    hdr.title = makeLabel(hdr.root, &lv_font_montserrat_16, pal.text, 14, 6, 140, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(hdr.title, LV_LABEL_LONG_DOT);

    hdr.dot  = makeBox(hdr.root, 162, 11, 8, 8, pal.muted, LV_RADIUS_CIRCLE);
    hdr.batt = makeLabel(hdr.root, &lv_font_montserrat_12, pal.good, 172, 8, 58, LV_TEXT_ALIGN_RIGHT);
}

static void updateHeader(const char *title, bool playing) {
    static int lastPct = -1;
    static int8_t lastPlaying = -1;

    setText(hdr.title, title);

    if (lastPlaying != (int8_t)playing) {
        lastPlaying = playing;
        lv_obj_set_style_bg_color(hdr.dot, playing ? pal.accent : pal.muted, 0);
    }

    int pct = batteryPercent;
    if (pct != lastPct) {
        lastPct = pct;
        const char *sym = pct > 75 ? LV_SYMBOL_BATTERY_FULL
                        : pct > 50 ? LV_SYMBOL_BATTERY_3
                        : pct > 25 ? LV_SYMBOL_BATTERY_2
                        : pct > 10 ? LV_SYMBOL_BATTERY_1
                                   : LV_SYMBOL_BATTERY_EMPTY;
        lv_label_set_text_fmt(hdr.batt, "%s %d%%", sym, pct);
        lv_obj_set_style_text_color(hdr.batt, pct <= 20 ? pal.warn : pal.good, 0);
    }
}

// ============================================================================
//  SPLASH
// ============================================================================
static lv_obj_t *scrSplash;

static void splashBarCb(void *o, int32_t v) { lv_bar_set_value((lv_obj_t *)o, v, LV_ANIM_OFF); }

static void buildSplash() {
    scrSplash = newScreen();

    lv_obj_t *logo = makeBox(scrSplash, 88, 46, 64, 64, pal.accent, 20);
    lv_obj_t *note = lv_label_create(logo);
    lv_obj_set_style_text_font(note, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(note, pal.bg, 0);
    lv_label_set_text(note, LV_SYMBOL_AUDIO);
    lv_obj_center(note);

    lv_obj_t *name = makeLabel(scrSplash, &lv_font_montserrat_20, pal.text, 0, 124, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(name, "ESPod Audio");

    lv_obj_t *sub = makeLabel(scrSplash, &lv_font_montserrat_14, pal.muted, 0, 152, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(sub, "Starting up");

    lv_obj_t *bar = makeFlatBar(scrSplash, 40, 180, 160, 6, 100, pal.divider, pal.accent);

    lv_obj_t *credit = makeLabel(scrSplash, &lv_font_montserrat_12, pal.muted, 0, 216, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(credit, "Created by @ashfal_f");

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, bar);
    lv_anim_set_values(&a, 0, 100);
    lv_anim_set_time(&a, 2000);
    lv_anim_set_exec_cb(&a, splashBarCb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

// ============================================================================
//  LIBRARY / FILE BROWSER
// ============================================================================
static const int MENU_ROWS  = 6;
static const int ROW_PITCH  = 34;
static const int ROW_H      = 30;
static const int MENU_TOP   = 34;
static const int TRACK_H    = MENU_ROWS * ROW_PITCH - 4;

static struct {
    lv_obj_t *scr, *highlight;
    lv_obj_t *icon[MENU_ROWS], *text[MENU_ROWS], *chev[MENU_ROWS];
    lv_obj_t *track, *thumb, *empty;
    lv_obj_t *noSdIcon, *noSdTitle, *noSdHint;
} mn;

static char menuTitle[40] = "Library";

static void buildMenu() {
    mn.scr = newScreen();

    mn.highlight = makeBox(mn.scr, 8, MENU_TOP, 224, ROW_H, pal.surface, 10);
    makeBox(mn.highlight, 6, 6, 4, ROW_H - 12, pal.accent, 2);

    for (int i = 0; i < MENU_ROWS; i++) {
        int y = MENU_TOP + i * ROW_PITCH;
        mn.icon[i] = makeLabel(mn.scr, &lv_font_montserrat_16, pal.muted, 18, y + 6, 24, LV_TEXT_ALIGN_CENTER);
        mn.text[i] = makeLabel(mn.scr, &lv_font_montserrat_14, pal.muted, 46, y + 7, 150, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(mn.text[i], LV_LABEL_LONG_DOT);
        mn.chev[i] = makeLabel(mn.scr, &lv_font_montserrat_12, pal.muted, 206, y + 8, 18, LV_TEXT_ALIGN_CENTER);
        lv_label_set_text(mn.chev[i], LV_SYMBOL_RIGHT);
    }

    mn.track = makeBox(mn.scr, 235, MENU_TOP, 3, TRACK_H, pal.divider, 2);
    mn.thumb = makeBox(mn.track, 0, 0, 3, 20, pal.accent, 2);

    mn.empty = makeLabel(mn.scr, &lv_font_montserrat_14, pal.muted, 0, 120, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(mn.empty, "No tracks found");

    mn.noSdIcon = makeLabel(mn.scr, &lv_font_montserrat_28, pal.muted, 0, 66, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(mn.noSdIcon, LV_SYMBOL_SD_CARD);
    mn.noSdTitle = makeLabel(mn.scr, &lv_font_montserrat_20, pal.accent, 0, 108, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(mn.noSdTitle, "NO SD CARD");
    mn.noSdHint = makeLabel(mn.scr, &lv_font_montserrat_14, pal.muted, 0, 142, SCREEN_W, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(mn.noSdHint, "Press CENTER for Bluetooth");
}

struct MenuRow {
    char name[48];
    bool isDir;
    bool isBt;
};

static void updateMenu() {
    static int  lastSel = -2, lastSize = -2;
    static bool lastSd = false, first = true;
    static String lastPath = "\x01";

    const bool sd = isSdAvailable;

    MenuRow rows[MENU_ROWS];
    int count = 0, start = 0, sel = 0, size = 0;
    String path;

    if (xSemaphoreTake(dataMutex, (TickType_t)5) != pdTRUE) return;
    size = (int)fileList.size();
    sel  = constrain(selectedIndex, 0, max(0, size - 1));
    path = currentPath;

    start = max(0, sel - MENU_ROWS / 2);
    int end = min(size, start + MENU_ROWS);
    start = max(0, min(start, end - MENU_ROWS));
    count = end - start;

    for (int i = 0; i < count; i++) {
        const FileItem &f = fileList[start + i];
        strlcpy(rows[i].name, f.name.c_str(), sizeof(rows[i].name));
        rows[i].isDir = f.isDir;
        rows[i].isBt  = (f.name == "[ Bluetooth Mode ]");
    }
    xSemaphoreGive(dataMutex);

    if (!first && sd == lastSd && sel == lastSel && size == lastSize && path == lastPath) return;

    // ---- title ----
    if (!sd) {
        snprintf(menuTitle, sizeof(menuTitle), "ESPod");
    } else if (path == "/") {
        snprintf(menuTitle, sizeof(menuTitle), "Library");
    } else {
        snprintf(menuTitle, sizeof(menuTitle), "%s", path.substring(path.lastIndexOf('/') + 1).c_str());
    }

    // ---- no-SD page ----
    setHidden(mn.noSdIcon, sd);
    setHidden(mn.noSdTitle, sd);
    setHidden(mn.noSdHint, sd);

    const bool showList = sd && count > 0;
    setHidden(mn.highlight, !showList);
    setHidden(mn.empty, !(sd && count == 0));

    // ---- rows ----
    for (int i = 0; i < MENU_ROWS; i++) {
        bool vis = sd && (i < count);
        setHidden(mn.icon[i], !vis);
        setHidden(mn.text[i], !vis);
        setHidden(mn.chev[i], !(vis && rows[i].isDir));
        if (!vis) continue;

        bool isSel = (start + i == sel);
        lv_color_t fg = isSel ? pal.text : pal.muted;
        lv_color_t ic = isSel ? pal.accent : pal.muted;

        lv_label_set_text(mn.icon[i], rows[i].isBt ? LV_SYMBOL_BLUETOOTH
                                       : rows[i].isDir ? LV_SYMBOL_DIRECTORY
                                                       : LV_SYMBOL_AUDIO);
        lv_label_set_text(mn.text[i], rows[i].isBt ? "Bluetooth Mode" : rows[i].name);
        lv_obj_set_style_text_color(mn.icon[i], ic, 0);
        lv_obj_set_style_text_color(mn.text[i], fg, 0);
        lv_obj_set_style_text_color(mn.chev[i], ic, 0);
    }

    // ---- sliding selection highlight ----
    if (showList) {
        int ty = MENU_TOP + (sel - start) * ROW_PITCH;
        if (first) lv_obj_set_y(mn.highlight, ty);
        else if (lv_obj_get_y(mn.highlight) != ty) animY(mn.highlight, ty, 140);
    }

    // ---- scroll indicator ----
    bool needScroll = sd && size > MENU_ROWS;
    setHidden(mn.track, !needScroll);
    if (needScroll) {
        int th = max(14, TRACK_H * MENU_ROWS / size);
        int ty = (size > 1) ? (sel * (TRACK_H - th)) / (size - 1) : 0;
        lv_obj_set_height(mn.thumb, th);
        lv_obj_set_y(mn.thumb, ty);
    }

    lastSd = sd; lastSel = sel; lastSize = size; lastPath = path;
    first = false;
}

// ============================================================================
//  NOW PLAYING / SCRUBBER  (same screen, different accent + title)
// ============================================================================
static struct {
    lv_obj_t *scr, *arc, *glyph, *title, *artist, *time, *volBar, *volNum;
    Equalizer eq;
} pl;

static void buildPlayer() {
    pl.scr = newScreen();

    // progress ring
    pl.arc = lv_arc_create(pl.scr);
    lv_obj_remove_style_all(pl.arc);
    lv_obj_set_size(pl.arc, 112, 112);
    lv_obj_set_pos(pl.arc, 64, 34);
    lv_arc_set_rotation(pl.arc, 270);
    lv_arc_set_bg_angles(pl.arc, 0, 360);
    lv_arc_set_range(pl.arc, 0, 1000);
    lv_arc_set_value(pl.arc, 0);
    lv_obj_clear_flag(pl.arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(pl.arc, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_color(pl.arc, pal.divider, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(pl.arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_width(pl.arc, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(pl.arc, pal.accent, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(pl.arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(pl.arc, pal.accent, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(pl.arc, LV_OPA_TRANSP, LV_PART_KNOB);   // shown only while seeking
    lv_obj_set_style_pad_all(pl.arc, 3, LV_PART_KNOB);
    lv_obj_set_style_radius(pl.arc, LV_RADIUS_CIRCLE, LV_PART_KNOB);

    pl.glyph = makeLabel(pl.scr, &lv_font_montserrat_28, pal.accent, 64, 56, 112, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(pl.glyph, LV_SYMBOL_PLAY);

    eqCreate(pl.eq, pl.scr, 94, 100, 52, 24);

    pl.title = makeLabel(pl.scr, &lv_font_montserrat_16, pal.text, 12, 152, 216, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(pl.title, LV_LABEL_LONG_SCROLL_CIRCULAR);

    pl.artist = makeLabel(pl.scr, &lv_font_montserrat_12, pal.muted, 12, 174, 216, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(pl.artist, LV_LABEL_LONG_DOT);

    pl.time = makeLabel(pl.scr, &lv_font_montserrat_14, pal.text, 0, 190, SCREEN_W, LV_TEXT_ALIGN_CENTER);

    buildVolumeRow(pl.scr, &pl.volBar, &pl.volNum);
}

static void updatePlayer(bool scrub) {
    static int8_t lastScrub = -1;
    if (lastScrub != (int8_t)scrub) {
        lastScrub = scrub;
        lv_color_t c = scrub ? pal.accentAlt : pal.accent;
        lv_obj_set_style_arc_color(pl.arc, c, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(pl.arc, c, LV_PART_KNOB);
        lv_obj_set_style_bg_opa(pl.arc, scrub ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_KNOB);
        lv_obj_set_style_text_color(pl.glyph, c, 0);
        lv_obj_set_style_text_color(pl.time, scrub ? pal.accentAlt : pal.text, 0);
    }

    char title[64], artist[64];
    bool got = false;
    if (xSemaphoreTake(dataMutex, (TickType_t)5) == pdTRUE) {
        strlcpy(title, localTrackTitle, sizeof(title));
        strlcpy(artist, localTrackArtist, sizeof(artist));
        xSemaphoreGive(dataMutex);
        got = true;
    }
    if (got) {
        setText(pl.title, title);
        setText(pl.artist, artist);
    }

    const bool playing = isPlaying;
    setText(pl.glyph, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);   // same convention as the old UI

    uint32_t cur = audioCurrentTime, tot = audioTotalTime;
    int v = (tot > 0) ? (int)((uint64_t)min(cur, tot) * 1000 / tot) : 0;
    if (lv_arc_get_value(pl.arc) != v) lv_arc_set_value(pl.arc, v);

    char t[24];
    snprintf(t, sizeof(t), "%02lu:%02lu / %02lu:%02lu",
             (unsigned long)(cur / 60), (unsigned long)(cur % 60),
             (unsigned long)(tot / 60), (unsigned long)(tot % 60));
    setText(pl.time, t);

    eqUpdate(pl.eq, playing);
    updateVolumeRow(pl.volBar, pl.volNum);
}

// ============================================================================
//  BLUETOOTH MODE
// ============================================================================
static struct {
    lv_obj_t *scr, *ring, *spinner, *glyph, *title, *artist, *time, *volBar, *volNum;
    Equalizer eq;
} bt;

static void buildBluetooth() {
    bt.scr = newScreen();

    bt.ring = makeBox(bt.scr, 64, 34, 112, 112, pal.bg, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(bt.ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bt.ring, 6, 0);
    lv_obj_set_style_border_color(bt.ring, pal.divider, 0);

    bt.spinner = lv_spinner_create(bt.scr, 1400, 90);
    lv_obj_set_size(bt.spinner, 112, 112);
    lv_obj_set_pos(bt.spinner, 64, 34);
    lv_obj_clear_flag(bt.spinner, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(bt.spinner, 6, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(bt.spinner, LV_OPA_TRANSP, LV_PART_MAIN);   // ring is drawn by bt.ring
    lv_obj_set_style_arc_width(bt.spinner, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(bt.spinner, pal.accent, LV_PART_INDICATOR);
    lv_obj_set_style_opa(bt.spinner, LV_OPA_TRANSP, LV_PART_KNOB);

    bt.glyph = makeLabel(bt.scr, &lv_font_montserrat_28, pal.muted, 64, 74, 112, LV_TEXT_ALIGN_CENTER);
    lv_label_set_text(bt.glyph, LV_SYMBOL_BLUETOOTH);

    eqCreate(bt.eq, bt.scr, 94, 100, 52, 24);

    bt.title = makeLabel(bt.scr, &lv_font_montserrat_16, pal.text, 12, 152, 216, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(bt.title, LV_LABEL_LONG_SCROLL_CIRCULAR);

    bt.artist = makeLabel(bt.scr, &lv_font_montserrat_12, pal.muted, 12, 174, 216, LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(bt.artist, LV_LABEL_LONG_DOT);

    bt.time = makeLabel(bt.scr, &lv_font_montserrat_20, pal.text, 0, 188, SCREEN_W, LV_TEXT_ALIGN_CENTER);

    buildVolumeRow(bt.scr, &bt.volBar, &bt.volNum);
}

static void updateBluetooth() {
    static int8_t lastConn = -1;
    const bool conn = isBtConnected;

    if (lastConn != (int8_t)conn) {
        lastConn = conn;
        setHidden(bt.spinner, conn);
        setHidden(bt.eq.root, !conn);
        setHidden(bt.time, !conn);
        lv_obj_set_style_border_color(bt.ring, conn ? pal.accent : pal.divider, 0);
        lv_obj_set_style_text_color(bt.glyph, conn ? pal.accent : pal.muted, 0);
        lv_obj_set_y(bt.glyph, conn ? 52 : 74);
    }

    if (conn) {
        char title[64], artist[64];
        strlcpy(title, btTrackTitle, sizeof(title));
        strlcpy(artist, btTrackArtist, sizeof(artist));
        setText(bt.title, title);
        setText(bt.artist, artist);

        uint32_t s = btPlayPosMs / 1000;
        char t[12];
        snprintf(t, sizeof(t), "%02lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
        setText(bt.time, t);
    } else {
        setText(bt.title, "Waiting for device");
        setText(bt.artist, "Pair with \"ESPod_Audio\"");
    }

    eqUpdate(bt.eq, conn && isBtPlaying);
    updateVolumeRow(bt.volBar, bt.volNum);
}

// ============================================================================
//  STATE -> SCREEN
// ============================================================================
static lv_obj_t *screenFor(PlayerState s) {
    switch (s) {
        case STATE_MENU_VIEW:      return mn.scr;
        case STATE_NOW_PLAYING:
        case STATE_SCRUBBER_MODE:  return pl.scr;
        case STATE_BLUETOOTH_MODE: return bt.scr;
    }
    return mn.scr;
}

static void switchScreen(PlayerState from, PlayerState to, bool first) {
    lv_obj_t *target = screenFor(to);
    if (target == lv_scr_act()) return;

    lv_scr_load_anim_t anim = LV_SCR_LOAD_ANIM_FADE_IN;
    if (!first) {
        bool fromPlayer = (from == STATE_NOW_PLAYING || from == STATE_SCRUBBER_MODE);
        bool toPlayer   = (to   == STATE_NOW_PLAYING || to   == STATE_SCRUBBER_MODE);
        if (from == STATE_MENU_VIEW && toPlayer) anim = LV_SCR_LOAD_ANIM_MOVE_LEFT;
        else if (fromPlayer && to == STATE_MENU_VIEW) anim = LV_SCR_LOAD_ANIM_MOVE_RIGHT;
    }
    lv_scr_load_anim(target, anim, 220, 0, false);
}

static void updateUI(bool firstFrame) {
    static PlayerState lastState = STATE_MENU_VIEW;
    const PlayerState st = currentState;

    if (firstFrame || st != lastState) {
        switchScreen(lastState, st, firstFrame);
        lastState = st;
    }

    switch (st) {
        case STATE_MENU_VIEW:
            updateMenu();
            updateHeader(menuTitle, isPlaying);
            break;
        case STATE_NOW_PLAYING:
            updatePlayer(false);
            updateHeader("Now Playing", isPlaying);
            break;
        case STATE_SCRUBBER_MODE:
            updatePlayer(true);
            updateHeader("Seeking", isPlaying);
            break;
        case STATE_BLUETOOTH_MODE:
            updateBluetooth();
            updateHeader("ESPod Audio", isBtPlaying);
            break;
    }
}

// ============================================================================
//  DISPLAY POWER (request from any task, applied by UITask)
// ============================================================================
static volatile int8_t pendingPower = -1;   // -1 none, 0 off, 1 on
static bool panelOn = true;

void setDisplayPower(bool turnOn) {
    isBacklightOn = turnOn;                 // InputTask reads this immediately
    pendingPower  = turnOn ? 1 : 0;
}

static void applyPower(bool on) {
    if (on) {
        tft.wakeup();
        vTaskDelay(120 / portTICK_PERIOD_MS);
        tft.setBrightness(255);
        lv_obj_invalidate(lv_scr_act());   // repaint everything after wake
    } else {
        tft.waitDMA();
        tft.setBrightness(0);
        tft.sleep();
    }
    panelOn = on;
}

// ============================================================================
//  BATTERY
// ============================================================================
static uint8_t readBatteryPercentage() {
    uint32_t rawADC = analogRead(PIN_BATTERY);
    float pinVoltage = (rawADC / 4095.0) * 3.3;
    float batteryVoltage = pinVoltage * ((R1_VALUE + R2_VALUE) / R2_VALUE);

    if (batteryVoltage >= 4.2) return 100;
    if (batteryVoltage <= 3.3) return 0;

    int percent = (int)((batteryVoltage - 3.3) / (4.2 - 3.3) * 100.0);
    return constrain(percent, 0, 100);
}

// ============================================================================
//  MAIN UI TASK  (needs ~12 KB stack, see ESPod_Player.ino)
// ============================================================================
void UITask(void *pvParameters) {
    // Release the backlight pin if we are waking from deep sleep.
    gpio_hold_dis((gpio_num_t)PIN_TFT_BL);
    gpio_deep_sleep_hold_dis();

    tft.init();
    tft.setRotation(2);
    tft.fillScreen(TFT_BLACK);
    tft.setBrightness(255);

    initPalette();
    if (!initLvgl()) {
        vTaskDelete(NULL);
        return;
    }

    buildSplash();
    buildMenu();
    buildPlayer();
    buildBluetooth();
    buildHeader();
    setHidden(hdr.root, true);          // no header on the splash screen
    lv_scr_load(scrSplash);
    Serial.printf("[UI] Ready. Free internal heap: %u bytes\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));

    pinMode(PIN_BATTERY, INPUT);
    batteryPercent = readBatteryPercentage();

    const uint32_t bootAt = millis();
    uint32_t lastBat = millis();
    uint32_t lastUpdate = 0;
    uint32_t lastTick = millis();
    bool splashDone = false;

    for (;;) {
        const uint32_t now = millis();
        lv_tick_inc(now - lastTick);
        lastTick = now;

        if (pendingPower >= 0) {
            bool on = (pendingPower == 1);
            pendingPower = -1;
            applyPower(on);
        }

        if (now - lastBat > 5000) {
            batteryPercent = readBatteryPercentage();
            lastBat = now;
        }

        if (!panelOn) {                 // panel asleep: nothing to render
            vTaskDelay(50 / portTICK_PERIOD_MS);
            continue;
        }

        if (!splashDone && now - bootAt > 2300) {
            splashDone = true;
            setHidden(hdr.root, false);
            updateUI(true);             // load the real first screen
        } else if (splashDone && now - lastUpdate >= 33) {
            lastUpdate = now;
            updateUI(false);
        }

        uint32_t wait = lv_timer_handler();
        vTaskDelay(constrain(wait, 5, 15) / portTICK_PERIOD_MS);
    }
}
