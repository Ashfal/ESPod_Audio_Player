/**
 * Minimal lv_conf.h for ESPod (LVGL 8.3.x).
 * Everything not listed here falls back to LVGL's defaults (lv_conf_internal.h).
 *
 * Install location (Arduino IDE): put this file in
 *   <Arduino>/libraries/lv_conf.h      (next to the "lvgl" folder, NOT inside it)
 */
#if 1 /* Set it to "1" to enable content */

#ifndef LV_CONF_H
#define LV_CONF_H

#define LV_COLOR_DEPTH     16
#define LV_COLOR_16_SWAP   0      /* LovyanGFX does the byte swap */

/* LVGL allocates through the ESP-IDF heap, in PSRAM. This keeps internal DRAM
 * free for the Bluetooth (Bluedroid) stack, which fails to start when
 * internal heap is low. Requires PSRAM (psramInit() in setup()). */
#define LV_MEM_CUSTOM          1
#define LV_MEM_CUSTOM_INCLUDE  <esp_heap_caps.h>
#define LV_MEM_CUSTOM_ALLOC(size)          heap_caps_malloc((size), MALLOC_CAP_SPIRAM)
#define LV_MEM_CUSTOM_FREE(p)              heap_caps_free((p))
#define LV_MEM_CUSTOM_REALLOC(p, size)     heap_caps_realloc((p), (size), MALLOC_CAP_SPIRAM)

/* Time base is fed manually with lv_tick_inc() from UITask */
#define LV_TICK_CUSTOM     0

#define LV_DISP_DEF_REFR_PERIOD  33

#define LV_USE_LOG         0
#define LV_USE_PERF_MONITOR 0
#define LV_USE_MEM_MONITOR  0

/* Widgets used (all default to 1 in 8.3, listed here for clarity) */
#define LV_USE_ARC         1
#define LV_USE_BAR         1
#define LV_USE_LABEL       1
#define LV_USE_SPINNER     1

/* Fonts used by UIRenderer.cpp (these also contain the LV_SYMBOL_* icons) */
#define LV_FONT_MONTSERRAT_12  1
#define LV_FONT_MONTSERRAT_14  1
#define LV_FONT_MONTSERRAT_16  1
#define LV_FONT_MONTSERRAT_20  1
#define LV_FONT_MONTSERRAT_28  1
#define LV_FONT_DEFAULT        &lv_font_montserrat_14

#endif /* LV_CONF_H */
#endif