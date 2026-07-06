// LVGL UI for ats-mini-pro. Native esp_lcd i80 (8-bit parallel) ST7789 + esp_lvgl_port.
// Replaces the TFT_eSPI draw layer. Pins mirror tft_setup.h (Setup206).

#include "Ui.h"
#include "Common.h"
#include "Menu.h"
#include "Utils.h"
#include "Themes.h"
#include "EIBI.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lvgl_port.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include <string.h>

// Backlight (PIN_LCD_BL) stays under the firmware's Arduino LEDC control (setup()/menu).

// Custom Orbitron fonts for the frequency (generated: main/lv_font_orbitron_*.c).
// 54px in the full-width VFO; the smaller 34px when a menu shrinks the main area.
extern "C" const lv_font_t lv_font_orbitron_54;
extern "C" const lv_font_t lv_font_orbitron_34;

static const char *TAG = "ui";

// --- Panel geometry ---
#define PANEL_W       320   // landscape width
#define PANEL_H       170   // landscape height
// ST7789 170-wide panel sits in a 240-wide controller RAM -> 35px column offset.
#define ST7789_GAP_X  0
#define ST7789_GAP_Y  35

// --- Pins (from tft_setup.h / Common.h) ---
#define LCD_DC   7
#define LCD_WR   8
#define LCD_CS   6
#define LCD_RST  5
static const int LCD_DATA[8] = {39, 40, 41, 42, 45, 46, 47, 48};

static esp_lcd_panel_io_handle_t s_io = nullptr;
static esp_lcd_panel_handle_t    s_panel = nullptr;
static lv_display_t             *s_disp = nullptr;

// Layout: top status bar (full width) + left sidebar + right main area.
#define TOP_H    24
#define SIDE_W   108
#define MAIN_X   (SIDE_W + 4)

// Top status bar
static lv_obj_t *s_topbar   = nullptr;
static lv_obj_t *s_lblBand  = nullptr;   // band name (status bar, left)
static lv_obj_t *s_lblClock = nullptr;   // clock (status bar, center)
static lv_obj_t *s_lblStat  = nullptr;   // wifi/ble/batt glyphs (status bar, right)

// Right main area (frequency etc. — always visible)
static lv_obj_t *s_main     = nullptr;
static lv_obj_t *s_lblMode  = nullptr;   // mode badge (AM/FM/LSB/USB)
static lv_obj_t *s_lblFreq  = nullptr;   // big frequency
static lv_obj_t *s_lblUnit  = nullptr;   // MHz/kHz
static lv_obj_t *s_lblStn   = nullptr;   // RDS station
static lv_obj_t *s_lblSig   = nullptr;   // S-value + SNR (above the meter)
static lv_obj_t *s_meter    = nullptr;   // S-meter bar

// Left sidebar: shows the info panel (VFO mode) or the menu/setting (menu mode)
#define MENU_ROWS UI_MENU_ROWS
static lv_obj_t *s_side      = nullptr;   // sidebar container
static lv_obj_t *s_sideTitle = nullptr;   // menu/info title
static lv_obj_t *s_sideRow[MENU_ROWS] = {nullptr}; // list / info rows
static lv_obj_t *s_sideValue = nullptr;   // big value for an adjustable setting

// Bandscope (CMD_SCAN): full-area spectrum canvas + overlaid frequency labels
#define SCOPE_W  PANEL_W
#define SCOPE_H  (PANEL_H - TOP_H)
static lv_obj_t   *s_scope   = nullptr;   // spectrum canvas
static lv_obj_t   *s_scopeCur = nullptr;  // tuning cursor (current frequency position)
static lv_obj_t   *s_scopeC  = nullptr;   // center (current) frequency
static lv_obj_t   *s_scopeL  = nullptr;   // left edge frequency
static lv_obj_t   *s_scopeR  = nullptr;   // right edge frequency
static lv_obj_t   *s_scopeBusy = nullptr; // "Scanning…" indicator during a sweep
static lv_color_t *s_scopeBuf = nullptr;  // canvas pixel buffer (PSRAM)
static int         s_scopeGen = -1;       // -1 = scope inactive; 1 = active
static bool        s_scopeDirty = false;  // a new sweep arrived → repaint the canvas

// Boot splash (shown over everything until the radio is ready)
static lv_obj_t   *s_splash = nullptr;
static uint32_t    s_splashUntil = 0;     // millis() deadline to hide the splash

// Clock screensaver (big clock shown after the device is left idle)
extern long elapsedCommand;               // last user interaction (ats-mini.cpp), reset on enc/btn
#define CLOCK_IDLE_MS 30000
static lv_obj_t   *s_clock = nullptr;
static lv_obj_t   *s_clockTime = nullptr;
static lv_obj_t   *s_clockSub = nullptr;

// Waterfall: a ring buffer of normalised sweep rows drawn below the spectrum.
#define WF_ROWS   48
static uint8_t    *s_wf = nullptr;        // WF_ROWS × SCOPE_W normalised (0..255), PSRAM ring
static int         s_wfHead = 0;          // index of the newest row
static int         s_wfCount = 0;         // rows filled so far
// Vertical split of the scope area (canvas coordinates, 0..SCOPE_H):
#define SPEC_TOP   20                     // spectrum starts below the centre-freq label
#define SPEC_BASE  80                     // spectrum baseline
#define WF_TOP     84                     // waterfall starts here
#define WF_BOT     (WF_TOP + WF_ROWS)     // ...ends here (labels sit below)

// Theme colours — filled from the firmware's active ColorTheme (theme[themeIdx]).
static lv_color_t g_bg, g_accent, g_text, g_muted, g_panel, g_meter;

static inline lv_color_t rgb565_to_lv(uint16_t c)
{
  uint8_t r = (c >> 11) & 0x1F, g = (c >> 5) & 0x3F, b = c & 0x1F;
  return lv_color_make((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2));
}

static void uiLoadThemeColors()
{
  const ColorTheme &t = theme[themeIdx];
  g_bg     = rgb565_to_lv(t.bg);
  g_text   = rgb565_to_lv(t.freq_text);
  g_accent = rgb565_to_lv(t.menu_hl_bg);
  g_muted  = rgb565_to_lv(t.text_muted);
  g_panel  = rgb565_to_lv(t.menu_bg);
  g_meter  = rgb565_to_lv(t.smeter_bar);
}

// Re-apply the active theme's colours to the already-built widgets.
static void uiApplyTheme()
{
  uiLoadThemeColors();
  if(!s_topbar) return;   // not built yet
  lvgl_port_lock(0);
  lv_obj_set_style_bg_color(lv_screen_active(), g_bg, 0);
  lv_obj_set_style_bg_color(s_topbar, g_panel, 0);
  lv_obj_set_style_bg_color(s_side, g_panel, 0);
  lv_obj_set_style_border_color(s_side, g_accent, 0);
  lv_obj_set_style_text_color(s_lblBand, g_accent, 0);
  lv_obj_set_style_text_color(s_lblClock, g_text, 0);
  lv_obj_set_style_text_color(s_lblStat, g_muted, 0);
  lv_obj_set_style_text_color(s_lblMode, g_bg, 0);
  lv_obj_set_style_bg_color(s_lblMode, g_accent, 0);
  lv_obj_set_style_text_color(s_lblFreq, g_text, 0);
  lv_obj_set_style_text_color(s_lblUnit, g_muted, 0);
  lv_obj_set_style_text_color(s_lblStn, g_accent, 0);
  lv_obj_set_style_text_color(s_lblSig, g_muted, 0);
  lv_obj_set_style_text_color(s_sideTitle, g_accent, 0);
  lv_obj_set_style_text_color(s_sideValue, g_text, 0);
  lv_obj_set_style_bg_color(s_meter, g_panel, LV_PART_MAIN);
  lv_obj_set_style_bg_color(s_meter, g_meter, LV_PART_INDICATOR);
  lvgl_port_unlock();
}

static const char *modeName(uint8_t m)
{
  switch(m) { case FM: return "FM"; case LSB: return "LSB"; case USB: return "USB"; default: return "AM"; }
}

#define LCD_RD   9   // 8080 read strobe — must be held HIGH during writes

static bool panelInit()
{
  // esp_lcd i80 is write-only and never drives RD. On this 8-bit 8080 panel RD must be
  // held HIGH or the ST7789 won't latch writes. Park it high before any bus activity.
  gpio_config_t rd = {};
  rd.pin_bit_mask = 1ULL << LCD_RD;
  rd.mode = GPIO_MODE_OUTPUT;
  gpio_config(&rd);
  gpio_set_level((gpio_num_t)LCD_RD, 1);

  // i80 bus
  esp_lcd_i80_bus_handle_t i80 = nullptr;
  esp_lcd_i80_bus_config_t bus = {};
  bus.dc_gpio_num = LCD_DC;
  bus.wr_gpio_num = LCD_WR;
  bus.clk_src = LCD_CLK_SRC_DEFAULT;
  for(int i = 0; i < 8; i++) bus.data_gpio_nums[i] = LCD_DATA[i];
  bus.bus_width = 8;
  bus.max_transfer_bytes = PANEL_W * PANEL_H * sizeof(uint16_t); // allow a full-frame flush
  bus.psram_trans_align = 64;
  bus.sram_trans_align = 4;
  if(esp_lcd_new_i80_bus(&bus, &i80) != ESP_OK) { ESP_LOGE(TAG, "i80 bus fail"); return false; }

  esp_lcd_panel_io_i80_config_t io = {};
  io.cs_gpio_num = LCD_CS;
  io.pclk_hz = 10 * 1000 * 1000;
  io.trans_queue_depth = 10;
  io.dc_levels.dc_idle_level = 0;
  io.dc_levels.dc_cmd_level = 0;
  io.dc_levels.dc_dummy_level = 0;
  io.dc_levels.dc_data_level = 1;
  io.lcd_cmd_bits = 8;
  io.lcd_param_bits = 8;
  if(esp_lcd_new_panel_io_i80(i80, &io, &s_io) != ESP_OK) { ESP_LOGE(TAG, "panel io fail"); return false; }

  esp_lcd_panel_dev_config_t pc = {};
  pc.reset_gpio_num = LCD_RST;
  pc.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  pc.bits_per_pixel = 16;
  if(esp_lcd_new_panel_st7789(s_io, &pc, &s_panel) != ESP_OK) { ESP_LOGE(TAG, "st7789 fail"); return false; }

  esp_lcd_panel_reset(s_panel);
  esp_lcd_panel_init(s_panel);
  esp_lcd_panel_invert_color(s_panel, true);      // tft_setup: TFT_INVERSION_ON
  // Leave the panel NATIVE here. Rotation to landscape 320x170 is done by esp_lvgl_port
  // via disp_cfg.rotation (in uiInit) so the flush buffer LAYOUT and the coordinate
  // transform stay consistent — setting swap_xy on the panel alone transposes real image
  // data (90deg-rotated text). The 170-wide window sits at column offset 35.
  // 170-wide ST7789 window sits at row offset 35 in the 240-col controller. With the
  // esp_lvgl_port landscape rotation, that offset lands on gap_y. (Verified on hardware.)
  esp_lcd_panel_set_gap(s_panel, 0, 35);
  esp_lcd_panel_disp_on_off(s_panel, true);
  return true;
}

static lv_obj_t *mkLabel(lv_obj_t *par, const lv_font_t *font, lv_color_t col)
{
  lv_obj_t *l = lv_label_create(par);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, col, 0);
  return l;
}

static void buildScreen()
{
  lvgl_port_lock(0);
  lv_obj_t *scr = lv_screen_active();
  lv_obj_set_style_bg_color(scr, g_bg, 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_all(scr, 0, 0);

  // --- Top status bar (full width) ---
  s_topbar = lv_obj_create(scr);
  lv_obj_remove_style_all(s_topbar);
  lv_obj_set_size(s_topbar, PANEL_W, TOP_H);
  lv_obj_align(s_topbar, LV_ALIGN_TOP_MID, 0, 0);
  lv_obj_set_style_bg_color(s_topbar, g_panel, 0);
  lv_obj_set_style_bg_opa(s_topbar, LV_OPA_COVER, 0);

  s_lblBand = mkLabel(s_topbar, &lv_font_montserrat_16, g_accent);
  lv_obj_align(s_lblBand, LV_ALIGN_LEFT_MID, 6, 0);
  s_lblClock = mkLabel(s_topbar, &lv_font_montserrat_16, g_text);
  lv_obj_align(s_lblClock, LV_ALIGN_CENTER, 0, 0);
  s_lblStat = mkLabel(s_topbar, &lv_font_montserrat_16, g_muted);
  lv_obj_align(s_lblStat, LV_ALIGN_RIGHT_MID, -6, 0);

  // --- Left sidebar (appears only while a menu/setting is active) ---
  s_side = lv_obj_create(scr);
  lv_obj_remove_style_all(s_side);
  lv_obj_set_size(s_side, SIDE_W, PANEL_H - TOP_H);
  lv_obj_align(s_side, LV_ALIGN_TOP_LEFT, 0, TOP_H);
  lv_obj_set_style_bg_color(s_side, g_panel, 0);
  lv_obj_set_style_bg_opa(s_side, LV_OPA_COVER, 0);
  lv_obj_set_style_border_side(s_side, LV_BORDER_SIDE_RIGHT, 0);
  lv_obj_set_style_border_width(s_side, 2, 0);
  lv_obj_set_style_border_color(s_side, g_accent, 0);
  lv_obj_add_flag(s_side, LV_OBJ_FLAG_HIDDEN);   // hidden in VFO mode

  s_sideTitle = mkLabel(s_side, &lv_font_montserrat_16, g_accent);
  lv_obj_set_width(s_sideTitle, SIDE_W - 6);
  lv_obj_set_style_text_align(s_sideTitle, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(s_sideTitle, LV_ALIGN_TOP_MID, 0, 4);

  for(int i = 0; i < MENU_ROWS; i++) {
    s_sideRow[i] = mkLabel(s_side, &lv_font_montserrat_14, g_muted);
    lv_label_set_long_mode(s_sideRow[i], LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_sideRow[i], SIDE_W - 8);
    lv_obj_set_style_text_align(s_sideRow[i], LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_radius(s_sideRow[i], 3, 0);
    lv_obj_align(s_sideRow[i], LV_ALIGN_TOP_MID, 0, 26 + i * 21);
  }

  s_sideValue = mkLabel(s_side, &lv_font_montserrat_20, g_text);
  lv_label_set_long_mode(s_sideValue, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(s_sideValue, SIDE_W - 10);
  lv_obj_set_style_text_align(s_sideValue, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(s_sideValue, LV_ALIGN_CENTER, 0, 8);
  lv_obj_add_flag(s_sideValue, LV_OBJ_FLAG_HIDDEN);

  // --- Main area (full width in VFO mode; shrinks to the right when a menu is open) ---
  s_main = lv_obj_create(scr);
  lv_obj_remove_style_all(s_main);
  lv_obj_set_size(s_main, PANEL_W, PANEL_H - TOP_H);
  lv_obj_align(s_main, LV_ALIGN_TOP_LEFT, 0, TOP_H);

  s_lblMode = mkLabel(s_main, &lv_font_montserrat_20, g_bg);
  lv_obj_set_style_bg_color(s_lblMode, g_accent, 0);
  lv_obj_set_style_bg_opa(s_lblMode, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(s_lblMode, 4, 0);
  lv_obj_set_style_pad_hor(s_lblMode, 6, 0);
  lv_obj_set_style_pad_ver(s_lblMode, 1, 0);
  lv_label_set_text(s_lblMode, "FM");
  lv_obj_align(s_lblMode, LV_ALIGN_TOP_LEFT, 2, 2);

  s_lblFreq = mkLabel(s_main, &lv_font_orbitron_54, g_text);
  lv_label_set_text(s_lblFreq, "----");
  lv_obj_align(s_lblFreq, LV_ALIGN_CENTER, -16, -8);   // shifted left to leave room for unit

  s_lblUnit = mkLabel(s_main, &lv_font_montserrat_16, g_muted);
  lv_label_set_text(s_lblUnit, "MHz");
  lv_obj_align_to(s_lblUnit, s_lblFreq, LV_ALIGN_OUT_BOTTOM_RIGHT, 0, 1);

  s_lblStn = mkLabel(s_main, &lv_font_montserrat_16, g_accent);
  lv_label_set_long_mode(s_lblStn, LV_LABEL_LONG_DOT);
  lv_obj_set_width(s_lblStn, PANEL_W - MAIN_X - 6);
  lv_obj_set_style_text_align(s_lblStn, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(s_lblStn, LV_ALIGN_CENTER, 0, 30);

  // Signal readout (S-units + SNR), just above the meter.
  s_lblSig = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
  lv_label_set_text(s_lblSig, "");
  lv_obj_align(s_lblSig, LV_ALIGN_BOTTOM_LEFT, 2, -16);

  s_meter = lv_bar_create(s_main);
  lv_obj_set_size(s_meter, PANEL_W - MAIN_X - 8, 9);
  lv_obj_align(s_meter, LV_ALIGN_BOTTOM_MID, 0, -3);
  lv_bar_set_range(s_meter, 0, 16);   // getStrength() 1..17 (10=S9, 17=>S9+60)
  lv_bar_set_value(s_meter, 0, LV_ANIM_OFF);
  lv_obj_set_style_radius(s_meter, 5, LV_PART_MAIN);
  lv_obj_set_style_bg_color(s_meter, g_panel, LV_PART_MAIN);
  lv_obj_set_style_radius(s_meter, 5, LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(s_meter, lv_color_hex(0x2fe36a), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_color(s_meter, lv_color_hex(0xffc23d), LV_PART_INDICATOR);
  lv_obj_set_style_bg_grad_dir(s_meter, LV_GRAD_DIR_HOR, LV_PART_INDICATOR);

  // --- Bandscope: full-area spectrum canvas (hidden until CMD_SCAN) ---
  s_wf = (uint8_t *)heap_caps_malloc(WF_ROWS * SCOPE_W, MALLOC_CAP_SPIRAM);
  if(s_wf) memset(s_wf, 0, WF_ROWS * SCOPE_W);
  s_scopeBuf = (lv_color_t *)heap_caps_malloc(SCOPE_W * SCOPE_H * 2, MALLOC_CAP_SPIRAM);
  if(s_scopeBuf) {
    s_scope = lv_canvas_create(scr);
    lv_canvas_set_buffer(s_scope, s_scopeBuf, SCOPE_W, SCOPE_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_align(s_scope, LV_ALIGN_TOP_LEFT, 0, TOP_H);
    lv_canvas_fill_bg(s_scope, g_bg, LV_OPA_COVER);
    lv_obj_add_flag(s_scope, LV_OBJ_FLAG_HIDDEN);

    s_scopeC = mkLabel(scr, &lv_font_montserrat_20, g_text);
    lv_label_set_text(s_scopeC, "");   // mkLabel defaults to "Text" — start blank
    lv_obj_set_style_bg_color(s_scopeC, g_panel, 0);   // chip for readability over the spectrum
    lv_obj_set_style_bg_opa(s_scopeC, LV_OPA_80, 0);
    lv_obj_set_style_radius(s_scopeC, 4, 0);
    lv_obj_set_style_pad_hor(s_scopeC, 5, 0);
    lv_obj_align(s_scopeC, LV_ALIGN_TOP_MID, 0, TOP_H + 1);
    lv_obj_add_flag(s_scopeC, LV_OBJ_FLAG_HIDDEN);
    s_scopeL = mkLabel(scr, &lv_font_montserrat_14, g_muted);
    lv_label_set_text(s_scopeL, "");
    lv_obj_align(s_scopeL, LV_ALIGN_BOTTOM_LEFT, 3, -2);
    lv_obj_add_flag(s_scopeL, LV_OBJ_FLAG_HIDDEN);
    s_scopeR = mkLabel(scr, &lv_font_montserrat_14, g_muted);
    lv_label_set_text(s_scopeR, "");
    lv_obj_align(s_scopeR, LV_ALIGN_BOTTOM_RIGHT, -3, -2);
    lv_obj_add_flag(s_scopeR, LV_OBJ_FLAG_HIDDEN);

    // Tuning cursor: a thin vertical bar marking the current frequency in the sweep.
    s_scopeCur = lv_obj_create(scr);
    lv_obj_remove_style_all(s_scopeCur);
    lv_obj_set_size(s_scopeCur, 2, SCOPE_H);
    lv_obj_set_style_bg_color(s_scopeCur, g_text, 0);
    lv_obj_set_style_bg_opa(s_scopeCur, LV_OPA_70, 0);
    lv_obj_set_pos(s_scopeCur, SCOPE_W / 2, TOP_H);
    lv_obj_add_flag(s_scopeCur, LV_OBJ_FLAG_HIDDEN);

    s_scopeBusy = mkLabel(scr, &lv_font_montserrat_20, g_bg);
    lv_obj_set_style_bg_color(s_scopeBusy, g_accent, 0);
    lv_obj_set_style_bg_opa(s_scopeBusy, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_scopeBusy, 6, 0);
    lv_obj_set_style_pad_all(s_scopeBusy, 6, 0);
    lv_label_set_text(s_scopeBusy, "Scanning...");
    lv_obj_align(s_scopeBusy, LV_ALIGN_CENTER, 0, TOP_H / 2);
    lv_obj_add_flag(s_scopeBusy, LV_OBJ_FLAG_HIDDEN);
  }

  lvgl_port_unlock();
}

// ---- Bandscope (CMD_SCAN) ----

#define SCAN_STATUS_DONE 2   // mirrors SCAN_DONE in Scan.cpp

// Waterfall colour ramp: 0..255 → dark-blue → blue → green → amber → red.
static lv_color_t wfColor(uint8_t v)
{
  if(v <  64) return lv_color_mix(lv_color_hex(0x123a6b), lv_color_hex(0x00040c), v * 4);
  if(v < 128) return lv_color_mix(lv_color_hex(0x2fe36a), lv_color_hex(0x123a6b), (v - 64) * 4);
  if(v < 192) return lv_color_mix(lv_color_hex(0xffc23d), lv_color_hex(0x2fe36a), (v - 128) * 4);
  return              lv_color_mix(lv_color_hex(0xff4d4d), lv_color_hex(0xffc23d), (v - 192) * 4);
}

// Store the current sweep as the newest waterfall row (normalised per-column 0..255).
void uiScopePush()
{
  if(!s_wf) return;
  int count = scanGetCount();
  if(scanGetStatus() != SCAN_STATUS_DONE || count < 2) return;
  int mn = scanRawMinRSSI(), mx = scanRawMaxRSSI();
  int range = mx - mn; if(range < 1) range = 1;
  s_wfHead = (s_wfHead + 1) % WF_ROWS;
  uint8_t *row = &s_wf[s_wfHead * SCOPE_W];
  for(int x = 0; x < SCOPE_W; x++) {
    int idx = x * (count - 1) / (SCOPE_W - 1);
    int nv = (scanGetRSSIRaw(idx) - mn) * 255 / range;
    row[x] = nv < 0 ? 0 : nv > 255 ? 255 : nv;
  }
  if(s_wfCount < WF_ROWS) s_wfCount++;
  s_scopeDirty = true;   // canvas needs a repaint
}

// Draw the spectrum (top) and the waterfall (bottom) onto the canvas.
static void uiScopeDraw()
{
  if(!s_scope) return;
  const int W = SCOPE_W;

  lv_canvas_fill_bg(s_scope, g_bg, LV_OPA_COVER);
  for(int x = 0; x < W; x++) lv_canvas_set_px(s_scope, x, SPEC_BASE, g_panel, LV_OPA_COVER);

  int count = scanGetCount();
  if(scanGetStatus() == SCAN_STATUS_DONE && count >= 2) {
    int mn = scanRawMinRSSI(), mx = scanRawMaxRSSI();
    int range = mx - mn; if(range < 1) range = 1;
    const int plotH = SPEC_BASE - SPEC_TOP;
    const lv_color_t cLo = lv_color_hex(0x2fe36a), cHi = lv_color_hex(0xffc23d);
    for(int x = 0; x < W; x++) {
      int idx = x * (count - 1) / (W - 1);
      int h = (scanGetRSSIRaw(idx) - mn) * plotH / range;
      if(h < 0) h = 0; else if(h > plotH) h = plotH;
      for(int y = 0; y < h; y++) {
        lv_color_t c = lv_color_mix(cHi, cLo, plotH ? y * 255 / plotH : 0);
        lv_canvas_set_px(s_scope, x, SPEC_BASE - 1 - y, c, LV_OPA_COVER);
      }
    }
  }
  // waterfall: newest row at WF_TOP, scrolling downward
  for(int r = 0; r < WF_ROWS; r++) {
    int src = s_wfHead - r; while(src < 0) src += WF_ROWS;
    const uint8_t *row = &s_wf[src * W];
    int yy = WF_TOP + r;
    for(int x = 0; x < W; x++) lv_canvas_set_px(s_scope, x, yy, wfColor(row[x]), LV_OPA_COVER);
  }
}

static void uiScopeShow(bool on)
{
  if(!s_scope) return;
  lv_obj_t *w[] = { s_scope, s_scopeCur, s_scopeC, s_scopeL, s_scopeR };
  for(auto o : w) {
    if(on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else   lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  }
}

// Show a "Scanning..." indicator and paint it NOW — called right before the blocking
// scanRun() so the user sees that a sweep is in progress (the loop freezes during it).
void uiScanBusy()
{
  if(!s_scope) return;
  lvgl_port_lock(0);
  lv_obj_add_flag(s_main, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_flag(s_side, LV_OBJ_FLAG_HIDDEN);
  uiScopeShow(true);
  lv_obj_clear_flag(s_scopeBusy, LV_OBJ_FLAG_HIDDEN);
  lv_refr_now(NULL);   // force a synchronous flush before the sweep blocks the loop
  lvgl_port_unlock();
}

// Boot splash: branded logo shown on top until the radio is ready. Created last so it is the
// top-most layer; hidden by uiTick() after a short minimum time.
static void buildSplash(lv_obj_t *scr)
{
  s_splash = lv_obj_create(scr);
  lv_obj_remove_style_all(s_splash);
  lv_obj_set_size(s_splash, PANEL_W, PANEL_H);
  lv_obj_align(s_splash, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_bg_color(s_splash, g_bg, 0);
  lv_obj_set_style_bg_opa(s_splash, LV_OPA_COVER, 0);

  lv_obj_t *logo = mkLabel(s_splash, &lv_font_montserrat_28, g_accent);
  lv_label_set_text(logo, "ATS-MINI");
  lv_obj_align(logo, LV_ALIGN_CENTER, -16, -20);

  lv_obj_t *pro = mkLabel(s_splash, &lv_font_montserrat_20, g_bg);
  lv_obj_set_style_bg_color(pro, g_accent, 0);
  lv_obj_set_style_bg_opa(pro, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(pro, 4, 0);
  lv_obj_set_style_pad_hor(pro, 6, 0);
  lv_obj_set_style_pad_ver(pro, 1, 0);
  lv_label_set_text(pro, "PRO");
  lv_obj_align_to(pro, logo, LV_ALIGN_OUT_RIGHT_MID, 8, 1);

  lv_obj_t *bar = lv_obj_create(s_splash);
  lv_obj_remove_style_all(bar);
  lv_obj_set_size(bar, 160, 2);
  lv_obj_set_style_bg_color(bar, g_accent, 0);
  lv_obj_set_style_bg_opa(bar, LV_OPA_60, 0);
  lv_obj_align(bar, LV_ALIGN_CENTER, 0, 8);

  lv_obj_t *sub = mkLabel(s_splash, &lv_font_montserrat_16, g_muted);
  lv_label_set_text(sub, "SI4732  Receiver");
  lv_obj_align(sub, LV_ALIGN_CENTER, 0, 26);

  char ver[20];
  snprintf(ver, sizeof(ver), "v%d.%02d  LVGL", VER_APP / 100, VER_APP % 100);
  lv_obj_t *v = mkLabel(s_splash, &lv_font_montserrat_14, g_muted);
  lv_label_set_text(v, ver);
  lv_obj_align(v, LV_ALIGN_BOTTOM_MID, 0, -8);
}

// Clock screensaver: a big clock + current frequency, shown full-screen when idle.
static void buildClock(lv_obj_t *scr)
{
  s_clock = lv_obj_create(scr);
  lv_obj_remove_style_all(s_clock);
  lv_obj_set_size(s_clock, PANEL_W, PANEL_H);
  lv_obj_align(s_clock, LV_ALIGN_TOP_LEFT, 0, 0);
  lv_obj_set_style_bg_color(s_clock, g_bg, 0);
  lv_obj_set_style_bg_opa(s_clock, LV_OPA_COVER, 0);

  s_clockTime = mkLabel(s_clock, &lv_font_montserrat_48, g_text);
  lv_label_set_text(s_clockTime, "--:--");
  lv_obj_align(s_clockTime, LV_ALIGN_CENTER, 0, -6);

  s_clockSub = mkLabel(s_clock, &lv_font_montserrat_20, g_accent);
  lv_label_set_text(s_clockSub, "");
  lv_obj_align(s_clockSub, LV_ALIGN_CENTER, 0, 34);

  lv_obj_add_flag(s_clock, LV_OBJ_FLAG_HIDDEN);
}

// ---- Sidebar API (called from Menu.cpp's uiRenderMenu, and locally for the info panel) ----

void uiMenuHide() {}   // sidebar is always visible; nothing to hide

void uiMenuRows(const char *title, const char *const *rows, int nrows, int highlight)
{
  if(!s_side) return;
  if(nrows > MENU_ROWS) nrows = MENU_ROWS;
  lvgl_port_lock(0);
  lv_obj_add_flag(s_sideValue, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(s_sideTitle, title ? title : "");
  for(int i = 0; i < MENU_ROWS; i++) {
    if(i < nrows) {
      lv_obj_clear_flag(s_sideRow[i], LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text(s_sideRow[i], rows[i] ? rows[i] : "");
      bool sel = (i == highlight);
      lv_obj_set_style_bg_opa(s_sideRow[i], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
      lv_obj_set_style_bg_color(s_sideRow[i], g_accent, 0);
      lv_obj_set_style_text_color(s_sideRow[i], sel ? g_bg : g_muted, 0);
    } else {
      lv_obj_add_flag(s_sideRow[i], LV_OBJ_FLAG_HIDDEN);
    }
  }
  lvgl_port_unlock();
}

void uiMenuValue(const char *title, const char *value)
{
  if(!s_side) return;
  lvgl_port_lock(0);
  for(int i = 0; i < MENU_ROWS; i++) lv_obj_add_flag(s_sideRow[i], LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(s_sideTitle, title ? title : "");
  lv_obj_clear_flag(s_sideValue, LV_OBJ_FLAG_HIDDEN);
  lv_label_set_text(s_sideValue, value ? value : "");
  lvgl_port_unlock();
}

// VFO-mode sidebar: show current Step / Bandwidth / AGC / Volume + signal.
static void uiSideInfo()
{
  static char r[MENU_ROWS][18];
  const Step *st = getCurrentStep();
  const Bandwidth *bw = getCurrentBandwidth();
  snprintf(r[0], 18, "Step %.10s", st ? st->desc : "");
  snprintf(r[1], 18, "BW %.11s", bw ? bw->desc : "");
  if(!agcNdx && !agcIdx) snprintf(r[2], 18, "AGC On");
  else                   snprintf(r[2], 18, "Att %d", agcNdx);
  snprintf(r[3], 18, "Vol %d", volume);
  snprintf(r[4], 18, "S %u  N %u", (unsigned)rssi, (unsigned)snr);
  const char *rows[MENU_ROWS] = { r[0], r[1], r[2], r[3], r[4] };
  uiMenuRows("Info", rows, MENU_ROWS, -1);
}

bool uiInit()
{
  if(!panelInit()) return false;

  const lvgl_port_cfg_t pcfg = ESP_LVGL_PORT_INIT_CONFIG();
  if(lvgl_port_init(&pcfg) != ESP_OK) { ESP_LOGE(TAG, "lvgl_port_init fail"); return false; }

  lvgl_port_display_cfg_t dc = {};
  dc.io_handle = s_io;
  dc.panel_handle = s_panel;
  dc.buffer_size = PANEL_W * PANEL_H;     // full-frame buffer (needed for full_refresh)
  dc.double_buffer = true;
  dc.hres = PANEL_W;
  dc.vres = PANEL_H;
  dc.monochrome = false;
  dc.color_format = LV_COLOR_FORMAT_RGB565;
  // Rotate to landscape here (not on the panel) so buffer layout + coords stay consistent.
  dc.rotation.swap_xy = true;
  dc.rotation.mirror_x = false;
  dc.rotation.mirror_y = true;    // undo the left-right mirror (with swap_xy, y is horizontal)
  // Internal DMA RAM is scarce here (radio + WiFi + BLE + arduino); put the LVGL draw
  // buffers in PSRAM. The ESP32-S3 i80 peripheral can DMA straight from PSRAM.
  dc.flags.buff_dma = false;
  dc.flags.buff_spiram = true;
  dc.flags.swap_bytes = true;             // i80 byte order for RGB565
  s_disp = lvgl_port_add_disp(&dc);
  if(!s_disp) { ESP_LOGE(TAG, "add_disp fail"); return false; }

  uiLoadThemeColors();   // colours ready before the widgets are created
  buildScreen();
  lvgl_port_lock(0);
  buildClock(lv_screen_active());
  buildSplash(lv_screen_active());   // last → top-most layer at boot
  lvgl_port_unlock();
  s_splashUntil = millis() + 2200;   // keep the splash up while the radio comes online
  ESP_LOGI(TAG, "LVGL UI ready");
  return true;
}

// Force a full LVGL redraw — used on wake from display sleep. The port task may have paused
// while idle (and after light-sleep the PSRAM draw buffers can be stale), so re-render the
// whole screen synchronously and make sure the panel output is enabled.
void uiWake()
{
  if(!s_disp) return;
  lvgl_port_lock(0);   // pause the port task so we own the i80 bus during the re-init
  // The RD strobe (GPIO9) must stay HIGH for the ST7789 to latch writes — a sleep (esp.
  // light-sleep) can disturb the GPIO, so re-park it, re-init the panel, then repaint.
  gpio_set_level((gpio_num_t)LCD_RD, 1);
  if(s_panel) {
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    esp_lcd_panel_set_gap(s_panel, 0, ST7789_GAP_Y);
    esp_lcd_panel_disp_on_off(s_panel, true);
  }
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(NULL);       // synchronous full render + flush (don't wait for the port task)
  lvgl_port_unlock();
}

static const char *battSymbol(float v)
{
  if(v > 4.3f)  return LV_SYMBOL_CHARGE;   // USB powered
  if(v >= 3.88f) return LV_SYMBOL_BATTERY_FULL;
  if(v >= 3.78f) return LV_SYMBOL_BATTERY_3;
  if(v >= 3.68f) return LV_SYMBOL_BATTERY_2;
  if(v >= 3.55f) return LV_SYMBOL_BATTERY_1;
  return LV_SYMBOL_BATTERY_EMPTY;
}

static void uiFmtFreq(char *buf, size_t n, uint32_t f)
{
  if(currentMode == FM) snprintf(buf, n, "%.2f", f / 100.0);
  else                  snprintf(buf, n, "%u", (unsigned)f);
}

void uiTick(bool redraw)
{
  if(!s_disp) return;

  // Drop the boot splash once its minimum time has elapsed (radio is up by then).
  if(s_splash && (int32_t)(millis() - s_splashUntil) >= 0) {
    lvgl_port_lock(0);
    lv_obj_del(s_splash);
    s_splash = nullptr;
    lvgl_port_unlock();
  }

  // Clock screensaver: a big clock appears when the device is left idle (no enc/button use).
  if(!s_splash && s_clock) {
    long idle = (long)millis() - elapsedCommand;
    bool show = clockAvailable() && idle > CLOCK_IDLE_MS && currentCmd == CMD_NONE && !uiScanMode();
    bool hidden = lv_obj_has_flag(s_clock, LV_OBJ_FLAG_HIDDEN);
    if(show) {
      char sub[32];
      char fb[16]; uiFmtFreq(fb, sizeof(fb), currentFrequency);
      snprintf(sub, sizeof(sub), "%s %s", fb, currentMode == FM ? "MHz" : "kHz");
      lvgl_port_lock(0);
      if(hidden) lv_obj_clear_flag(s_clock, LV_OBJ_FLAG_HIDDEN);
      lv_label_set_text(s_clockTime, clockGet());
      lv_label_set_text(s_clockSub, sub);
      lvgl_port_unlock();
    } else if(!hidden) {
      lvgl_port_lock(0);
      lv_obj_add_flag(s_clock, LV_OBJ_FLAG_HIDDEN);
      lvgl_port_unlock();
    }
  }

  if(!redraw) return;   // esp_lvgl_port task handles rendering; only push new values

  // Re-theme the whole UI when the user changes the Theme setting.
  static uint8_t lastTheme = 0xFF;
  if(themeIdx != lastTheme) { lastTheme = themeIdx; uiApplyTheme(); }

  // ---- Bandscope (CMD_SCAN): spectrum + waterfall, VFO hidden ----
  // Sweep only on entry / pan-off-window (NOT continuously): scanRun()'s stop callback eats
  // the encoder button (to swallow the abort press), so a non-stop sweep would make the long
  // press that exits Scan impossible. Tuning just moves the cursor; each sweep adds a
  // waterfall row. Short-press re-scans (clickScan); long-press exits.
  if(uiScanMode()) {
    uint16_t sf = scanGetStartFreq();
    int cnt = scanGetCount();
    uint32_t endF = sf + (uint32_t)scanGetStep() * (cnt > 0 ? cnt - 1 : 0);
    if(scanGetStatus() != SCAN_STATUS_DONE || currentFrequency < sf || currentFrequency > endF) {
      uiScanBusy();
      scanRun(currentFrequency, 10);
      if(!seekStop) uiScopePush();   // seekStop ⇒ aborted mid-sweep → keep the old data
    }

    lvgl_port_lock(0);
    lv_obj_add_flag(s_main, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_side, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_scopeBusy, LV_OBJ_FLAG_HIDDEN);
    uiScopeShow(true);
    if(s_scopeDirty) { uiScopeDraw(); s_scopeDirty = false; }

    cnt = scanGetCount(); if(cnt < 2) cnt = 2;
    sf = scanGetStartFreq();
    uint16_t stp = scanGetStep();
    int32_t span = (int32_t)stp * (cnt - 1); if(span < 1) span = 1;
    char fl[16], fc[16], fr[16];
    uiFmtFreq(fl, sizeof(fl), sf);
    uiFmtFreq(fr, sizeof(fr), sf + (uint32_t)span);
    uiFmtFreq(fc, sizeof(fc), currentFrequency);
    lv_label_set_text(s_scopeL, fl);
    lv_label_set_text(s_scopeR, fr);
    lv_label_set_text(s_scopeC, fc);
    int cx = (int)(((int32_t)currentFrequency - (int32_t)sf) * (SCOPE_W - 1) / span);
    if(cx < 0) cx = 0; else if(cx > SCOPE_W - 1) cx = SCOPE_W - 1;
    lv_obj_set_pos(s_scopeCur, cx, TOP_H);
    s_scopeGen = 1;
    lvgl_port_unlock();
    return;
  }
  // Leaving scan mode → restore the VFO, clear the waterfall history.
  if(s_scopeGen != -1) {
    lvgl_port_lock(0);
    uiScopeShow(false);
    lv_obj_clear_flag(s_main, LV_OBJ_FLAG_HIDDEN);
    lvgl_port_unlock();
    s_scopeGen = -1;
    s_wfHead = 0; s_wfCount = 0;
    if(s_wf) memset(s_wf, 0, WF_ROWS * SCOPE_W);
  }

  // ---- Top bar + main area: always visible, always updated ----
  char freqbuf[16];
  const char *unit;
  if(currentMode == FM) {
    snprintf(freqbuf, sizeof(freqbuf), "%.2f", currentFrequency / 100.0);
    unit = "MHz";
  } else if(currentMode == LSB || currentMode == USB) {
    snprintf(freqbuf, sizeof(freqbuf), "%.2f", currentFrequency + currentBFO / 1000.0);
    unit = "kHz";
  } else {
    snprintf(freqbuf, sizeof(freqbuf), "%u", (unsigned)currentFrequency);
    unit = "kHz";
  }

  Band *band = getCurrentBand();
  const char *bandName = band ? band->bandName : "";
  const char *station = getStationName();
  if(!station) station = "";

  // Signal strength as S-units (getStrength: 1..17, 10=S9).
  int strength = getStrength(rssi);
  char sval[24];
  if(strength <= 10) snprintf(sval, sizeof(sval), "S%d   SNR %u", strength - 1, (unsigned)snr);
  else               snprintf(sval, sizeof(sval), "S9+%d   SNR %u", (strength - 10) * 10, (unsigned)snr);

  float vbat = batteryMonitor();
  char stat[80];
  snprintf(stat, sizeof(stat), "%s%s%s%.2fV %s",
           eibiIsDownloading() ? LV_SYMBOL_DOWNLOAD " " : "",   // EiBi download in progress
           wifiModeIdx ? LV_SYMBOL_WIFI " " : "",
           bleModeIdx  ? LV_SYMBOL_BLUETOOTH " " : "",
           vbat, battSymbol(vbat));
  const char *clk = clockAvailable() ? clockGet() : "";

  lvgl_port_lock(0);
  lv_label_set_text(s_lblFreq, freqbuf);
  lv_label_set_text(s_lblUnit, unit);
  lv_label_set_text(s_lblMode, modeName(currentMode));
  lv_label_set_text(s_lblBand, bandName);
  lv_label_set_text(s_lblStn, station);
  lv_label_set_text(s_lblStat, stat);
  lv_label_set_text(s_lblClock, clk ? clk : "");
  lv_label_set_text(s_lblSig, sval);
  lv_bar_set_value(s_meter, strength - 1, LV_ANIM_ON);
  lv_obj_align(s_lblMode, LV_ALIGN_TOP_LEFT, 2, 2);
  lv_obj_align(s_lblStat, LV_ALIGN_RIGHT_MID, -6, 0);
  lvgl_port_unlock();

  // ---- Sidebar appears only while a menu/setting is active ----
  bool menuActive = uiRenderMenu();   // paints the sidebar if active

  lvgl_port_lock(0);
  if(menuActive) {
    lv_obj_clear_flag(s_side, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_main, LV_ALIGN_TOP_LEFT, MAIN_X, TOP_H);
    lv_obj_set_size(s_main, PANEL_W - MAIN_X, PANEL_H - TOP_H);
    lv_obj_set_style_text_font(s_lblFreq, &lv_font_orbitron_34, 0);  // smaller: fits narrow main
  } else {
    lv_obj_add_flag(s_side, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_main, LV_ALIGN_TOP_LEFT, 0, TOP_H);
    lv_obj_set_size(s_main, PANEL_W, PANEL_H - TOP_H);
    lv_obj_set_style_text_font(s_lblFreq, &lv_font_orbitron_54, 0);  // full-size in the VFO
  }
  // Re-center the frequency block within the (possibly resized) main area.
  lv_obj_align(s_lblFreq, LV_ALIGN_CENTER, 0, -6);
  lv_obj_align(s_lblStn, LV_ALIGN_CENTER, 0, 32);
  lv_obj_align(s_meter, LV_ALIGN_BOTTOM_MID, 0, -3);
  lv_obj_align_to(s_lblUnit, s_lblFreq, LV_ALIGN_OUT_BOTTOM_RIGHT, 0, 1);
  lvgl_port_unlock();
}
