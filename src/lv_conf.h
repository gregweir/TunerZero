// LVGL build configuration, following Cardputer Zero app practice: the device
// build renders straight to the 32-bit framebuffer, the desktop simulator to a
// 16-bit SDL texture, no OS layer and a flat heap (LV_OS_NONE, 128K pool).
#ifndef LV_CONF_H
#define LV_CONF_H
#if TZ_CARDPUTER_ZERO
#define LV_COLOR_DEPTH 32
#else
#define LV_COLOR_DEPTH 16
#endif
#define LV_USE_LOG 0
#define LV_USE_LINUX_FBDEV TZ_CARDPUTER_ZERO
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_USE_THEME_DEFAULT 1
#define LV_USE_OS LV_OS_NONE
#define LV_MEM_SIZE (128U * 1024U)

#endif /* LV_CONF_H */
