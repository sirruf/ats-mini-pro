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

// Instruments: band scale, segmented S-meter and signal history share one canvas
#define INS_Y    62                       // canvas top inside the main area
#define INS_H    50
#define SEGS     16                       // getStrength() 1..17 (10=S9, 17=S9+60)
#define HIST_N   44                       // signal history samples, 2px each
#define HIST_MS  500                      // sampling period (~22 s on screen)
#define CELLS    4                        // STEP / BW / AGC / VOL
static lv_obj_t *s_ins       = nullptr;
static uint16_t *s_insBuf    = nullptr;   // RGB565 canvas pixels (PSRAM)
static lv_obj_t *s_lblMin    = nullptr;   // band edges
static lv_obj_t *s_lblMax    = nullptr;
static lv_obj_t *s_lblScale[8] = {nullptr};
static lv_obj_t *s_cellCap[CELLS] = {nullptr};
static lv_obj_t *s_cellVal[CELLS] = {nullptr};
static uint8_t   s_hist[HIST_N] = {0};
static uint32_t  s_histAt    = 0;
static int       s_mainW     = PANEL_W;   // current main area width
static const char *const SCALE_TXT[8] = {"1", "3", "5", "7", "9", "+20", "+40", "+60"};
static const uint8_t     SCALE_SEG[8] = { 1,   3,   5,   7,   9,   11,    13,    15  };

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

// Some themes have a highlight too dark for text on the background (deep blue on black).
// Blend it towards the text colour until the brightness difference is comfortable.
static int luma(lv_color_t c) { return (c.red * 77 + c.green * 151 + c.blue * 28) >> 8; }

static lv_color_t readableOnBg(lv_color_t c)
{
  lv_color_t out = c;
  for(int k = 32; k < 256 && abs(luma(out) - luma(g_bg)) < 135; k += 32)
    out = lv_color_mix(g_text, c, k);
  return out;
}

static void uiLoadThemeColors()
{
  const ColorTheme &t = theme[themeIdx];
  g_bg     = rgb565_to_lv(t.bg);
  g_text   = rgb565_to_lv(t.freq_text);
  g_accent = readableOnBg(rgb565_to_lv(t.menu_hl_bg));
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
  lv_obj_set_style_text_color(s_lblMin, g_muted, 0);
  lv_obj_set_style_text_color(s_lblMax, g_muted, 0);
  for(auto o : s_lblScale) lv_obj_set_style_text_color(o, g_muted, 0);
  for(int i = 0; i < CELLS; i++) {
    lv_obj_set_style_bg_color(s_cellCap[i], g_panel, 0);
    lv_obj_set_style_bg_color(s_cellVal[i], g_panel, 0);
    lv_obj_set_style_text_color(s_cellCap[i], g_muted, 0);
    lv_obj_set_style_text_color(s_cellVal[i], g_text, 0);
  }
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
  lv_obj_clear_flag(s_main, LV_OBJ_FLAG_SCROLLABLE);   // the canvas is wider than the narrow main

  // Instrument canvas first, so that all labels are drawn above it.
  s_insBuf = (uint16_t *)heap_caps_malloc(PANEL_W * INS_H * 2, MALLOC_CAP_SPIRAM);
  if(s_insBuf) {
    s_ins = lv_canvas_create(s_main);
    lv_canvas_set_buffer(s_ins, s_insBuf, PANEL_W, INS_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(s_ins, 0, INS_Y);
    lv_canvas_fill_bg(s_ins, g_bg, LV_OPA_COVER);
  }

  s_lblMode = mkLabel(s_main, &lv_font_montserrat_16, g_bg);
  lv_obj_set_style_bg_color(s_lblMode, g_accent, 0);
  lv_obj_set_style_bg_opa(s_lblMode, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(s_lblMode, 4, 0);
  lv_obj_set_style_pad_hor(s_lblMode, 5, 0);
  lv_label_set_text(s_lblMode, "FM");
  lv_obj_set_pos(s_lblMode, 2, 1);

  s_lblStn = mkLabel(s_main, &lv_font_montserrat_16, g_accent);
  lv_label_set_long_mode(s_lblStn, LV_LABEL_LONG_DOT);
  lv_label_set_text(s_lblStn, "");

  // Signal readout (S-units, RSSI, SNR), top right.
  s_lblSig = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
  lv_label_set_text(s_lblSig, "");

  s_lblFreq = mkLabel(s_main, &lv_font_orbitron_54, g_text);
  lv_label_set_text(s_lblFreq, "----");

  s_lblUnit = mkLabel(s_main, &lv_font_montserrat_16, g_muted);
  lv_label_set_text(s_lblUnit, "MHz");

  s_lblMin = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
  lv_label_set_text(s_lblMin, "");
  s_lblMax = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
  lv_label_set_text(s_lblMax, "");
  for(int i = 0; i < 8; i++) {
    s_lblScale[i] = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
    lv_label_set_text(s_lblScale[i], SCALE_TXT[i]);
  }

  static const char *const caps[CELLS] = {"STEP", "BW", "AGC", "VOL"};
  for(int i = 0; i < CELLS; i++) {
    s_cellCap[i] = mkLabel(s_main, &lv_font_montserrat_14, g_muted);
    s_cellVal[i] = mkLabel(s_main, &lv_font_montserrat_14, g_text);
    lv_obj_t *pair[2] = { s_cellCap[i], s_cellVal[i] };
    for(auto o : pair) {
      lv_label_set_long_mode(o, LV_LABEL_LONG_CLIP);
      lv_obj_set_height(o, 16);
      lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
      lv_obj_set_style_bg_color(o, g_panel, 0);
      lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    lv_label_set_text(s_cellCap[i], caps[i]);
    lv_label_set_text(s_cellVal[i], "");
  }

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

// Put the screen back after a sweep that did not come from the device's Scan mode
// (web page). In Scan mode the next uiTick() repaints the bandscope itself.
void uiScanDone()
{
  if(!s_scope) return;
  lvgl_port_lock(0);
  lv_obj_add_flag(s_scopeBusy, LV_OBJ_FLAG_HIDDEN);
  if(s_scopeGen == -1) {
    uiScopeShow(false);
    lv_obj_clear_flag(s_main, LV_OBJ_FLAG_HIDDEN);
  }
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

// ---- Main screen instruments ----

static void insRect(int x, int y, int w, int h, lv_color_t c)
{
  const uint16_t px = lv_color_to_u16(c);
  for(int j = y < 0 ? 0 : y; j < y + h && j < INS_H; j++)
    for(int i = x < 0 ? 0 : x; i < x + w && i < PANEL_W; i++)
      s_insBuf[j * PANEL_W + i] = px;
}

// Width of the S-meter: the history graph takes the right side only in the full-width VFO.
static int meterWidth() { return s_mainW == PANEL_W ? s_mainW - HIST_N * 2 - 20 : s_mainW - 16; }

// Redraw band scale, S-meter and history. Caller holds the LVGL lock.
static void drawInstruments()
{
  if(!s_ins) return;
  insRect(0, 0, PANEL_W, INS_H, g_bg);

  // Band scale with the tuning position
  const Band *band = getCurrentBand();
  const int x0 = 56, len = s_mainW - 2 * x0;
  insRect(x0, 9, len, 1, g_muted);
  for(int i = 0; i <= 20; i++) {
    int h = i % 5 ? 3 : 7;
    insRect(x0 + i * (len - 1) / 20, 9 - h, 1, h, g_muted);
  }
  int span = (int)band->maximumFreq - (int)band->minimumFreq;
  int pos = span > 0 ? ((int)currentFrequency - (int)band->minimumFreq) * (len - 1) / span : 0;
  if(pos < 0) pos = 0; else if(pos > len - 1) pos = len - 1;
  insRect(x0 + pos - 1, 0, 3, 14, g_accent);

  // Segmented S-meter: theme colour up to S9, amber then red above it
  const int lit = getStrength(rssi) - 1;
  const int mw = meterWidth();
  const lv_color_t off = lv_color_mix(g_muted, g_bg, 60);
  for(int i = 0; i < SEGS; i++) {
    lv_color_t on = i < 9 ? g_meter : lv_color_hex(i < 13 ? 0xffc23d : 0xff4d4d);
    int a = i * mw / SEGS, b = (i + 1) * mw / SEGS;
    insRect(4 + a, 21, b - a - 2, 13, i < lit ? on : off);
  }

  // Signal history, newest on the right
  if(s_mainW != PANEL_W) return;
  const int hx = s_mainW - HIST_N * 2 - 4, hh = 28;
  int mx = 30;
  for(int i = 0; i < HIST_N; i++) if(s_hist[i] > mx) mx = s_hist[i];
  insRect(hx, 21, HIST_N * 2, hh, lv_color_mix(g_panel, g_bg, 160));
  for(int i = 0; i < HIST_N; i++) {
    int h = s_hist[i] * hh / mx;
    insRect(hx + i * 2, 21 + hh - h, 2, h, g_meter);
  }
}

static void sampleSignal()
{
  if(millis() - s_histAt < HIST_MS) return;
  s_histAt = millis();
  memmove(s_hist, s_hist + 1, HIST_N - 1);
  s_hist[HIST_N - 1] = rssi;
  lvgl_port_lock(0);
  drawInstruments();
  if(s_ins) lv_obj_invalidate(s_ins);
  lvgl_port_unlock();
}

// Place everything for the current main area width. Caller holds the LVGL lock.
static void layoutMain()
{
  const bool full = s_mainW == PANEL_W;

  // Signal readout on the right, station name fills the space up to it
  lv_obj_update_layout(s_main);
  const int sigW = lv_obj_get_width(s_lblSig);
  lv_obj_set_pos(s_lblSig, s_mainW - sigW - 4, 3);
  lv_obj_set_pos(s_lblStn, 50, 1);
  lv_obj_set_size(s_lblStn, s_mainW - 50 - sigW - 10, 19);

  // Frequency: the big font unless it does not fit (menu open, or long SSB readouts)
  lv_obj_set_style_text_font(s_lblFreq, &lv_font_orbitron_54, 0);
  lv_obj_update_layout(s_main);
  const int unitW = lv_obj_get_width(s_lblUnit) + 6;
  const bool big = lv_obj_get_width(s_lblFreq) + unitW <= s_mainW - 4;
  if(!big) {
    lv_obj_set_style_text_font(s_lblFreq, &lv_font_orbitron_34, 0);
    lv_obj_update_layout(s_main);
  }
  lv_obj_set_pos(s_lblFreq, (s_mainW - lv_obj_get_width(s_lblFreq) - unitW) / 2, big ? 21 : 28);
  lv_obj_align_to(s_lblUnit, s_lblFreq, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, 2);

  lv_obj_set_pos(s_lblMin, 2, INS_Y + 1);
  lv_obj_align(s_lblMax, LV_ALIGN_TOP_RIGHT, -2, INS_Y + 1);

  const int mw = meterWidth();
  for(int i = 0; i < 8; i++) {
    int cx = 4 + SCALE_SEG[i] * mw / SEGS - mw / SEGS / 2;
    lv_obj_set_pos(s_lblScale[i], cx - lv_obj_get_width(s_lblScale[i]) / 2, INS_Y + 34);
    // "+20 +40 +60" run together: full width keeps +20 and +60, the narrow meter only +40
    if(full ? i == 6 : (i >= 5 && i != 6)) lv_obj_add_flag(s_lblScale[i], LV_OBJ_FLAG_HIDDEN);
    else lv_obj_clear_flag(s_lblScale[i], LV_OBJ_FLAG_HIDDEN);
  }

  const int cw = s_mainW / CELLS;
  for(int i = 0; i < CELLS; i++) {
    lv_obj_set_pos(s_cellCap[i], i * cw + 1, 114);
    lv_obj_set_pos(s_cellVal[i], i * cw + 1, 130);
    lv_obj_set_width(s_cellCap[i], cw - 2);
    lv_obj_set_width(s_cellVal[i], cw - 2);
  }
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

// The panel is write-only, so the picture is rendered again by LVGL instead of read back.
uint8_t *uiScreenshot(size_t *size)
{
  const uint32_t head = 66;                                   // BMP headers + RGB565 masks
  const uint32_t stride = PANEL_W * 2, data = stride * PANEL_H; // a multiple of 4, as BMP needs
  if(!s_disp) return nullptr;
  uint8_t *px  = (uint8_t *)heap_caps_aligned_alloc(64, data, MALLOC_CAP_SPIRAM);
  uint8_t *bmp = (uint8_t *)heap_caps_malloc(head + data, MALLOC_CAP_SPIRAM);
  bool ok = false;

  if(px && bmp && lvgl_port_lock(2000)) {
    lv_draw_buf_t db;
    ok = lv_draw_buf_init(&db, PANEL_W, PANEL_H, LV_COLOR_FORMAT_RGB565, stride, px, data) == LV_RESULT_OK
      && lv_snapshot_take_to_draw_buf(lv_screen_active(), LV_COLOR_FORMAT_RGB565, &db) == LV_RESULT_OK
      && db.header.w == PANEL_W && db.header.h == PANEL_H && db.header.stride == stride;
    lvgl_port_unlock();
  }
  if(ok) {
    auto put32 = [&](int at, uint32_t v) { for(int i = 0; i < 4; i++) bmp[at + i] = v >> (8 * i); };
    memset(bmp, 0, head);
    bmp[0] = 'B'; bmp[1] = 'M';
    put32(2, head + data);
    put32(10, head);
    put32(14, 40);
    put32(18, PANEL_W);
    put32(22, (uint32_t)-PANEL_H);   // negative height: rows go from the top
    bmp[26] = 1; bmp[28] = 16;       // planes, bits per pixel
    put32(30, 3);                    // BI_BITFIELDS
    put32(34, data);
    put32(54, 0xF800); put32(58, 0x07E0); put32(62, 0x001F);
    memcpy(bmp + head, px, data);
    *size = head + data;
  }
  free(px);
  ESP_LOGI(TAG, "screenshot %s, free stack %u", ok ? "ok" : "failed", (unsigned)uxTaskGetStackHighWaterMark(NULL));
  if(!ok) { free(bmp); return nullptr; }
  return bmp;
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

  if(!uiScanMode()) sampleSignal();   // history moves even when nothing else changes

  if(!redraw) return;   //esp_lvgl_port task handles rendering; only push new values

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
  lv_obj_align(s_lblStat, LV_ALIGN_RIGHT_MID, -6, 0);
  lvgl_port_unlock();

  // ---- Sidebar appears only while a menu/setting is active ----
  bool menuActive = uiRenderMenu();   // paints the sidebar if active

  // Signal strength as S-units (getStrength: 1..17, 10=S9).
  int strength = getStrength(rssi);
  char sunit[16];
  if(strength <= 10) snprintf(sunit, sizeof(sunit), "S%d", strength - 1);
  else               snprintf(sunit, sizeof(sunit), "S9+%d", (strength - 10) * 10);
  char sval[56];
  if(menuActive) snprintf(sval, sizeof(sval), "%s N%u", sunit, (unsigned)snr);
  else           snprintf(sval, sizeof(sval), "%s  %udBuV  SNR %u", sunit, (unsigned)rssi, (unsigned)snr);

  char fmin[16] = "", fmax[16] = "";
  if(band) {
    uiFmtFreq(fmin, sizeof(fmin), band->minimumFreq);
    uiFmtFreq(fmax, sizeof(fmax), band->maximumFreq);
  }

  const Step *st = getCurrentStep();
  const Bandwidth *bw = getCurrentBandwidth();
  const bool agcOn = !agcNdx && !agcIdx;
  char att[8], vol[8];
  snprintf(att, sizeof(att), "%d", agcNdx);
  snprintf(vol, sizeof(vol), "%u", (unsigned)volume);

  lvgl_port_lock(0);
  s_mainW = menuActive ? PANEL_W - MAIN_X : PANEL_W;
  if(menuActive) {
    lv_obj_clear_flag(s_side, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_main, LV_ALIGN_TOP_LEFT, MAIN_X, TOP_H);
  } else {
    lv_obj_add_flag(s_side, LV_OBJ_FLAG_HIDDEN);
    lv_obj_align(s_main, LV_ALIGN_TOP_LEFT, 0, TOP_H);
  }
  lv_obj_set_size(s_main, s_mainW, PANEL_H - TOP_H);
  lv_label_set_text(s_lblSig, sval);
  lv_label_set_text(s_lblMin, fmin);
  lv_label_set_text(s_lblMax, fmax);
  lv_label_set_text(s_cellVal[0], st ? st->desc : "");
  lv_label_set_text(s_cellVal[1], bw ? bw->desc : "");
  lv_label_set_text(s_cellCap[2], agcOn ? "AGC" : "ATT");
  lv_label_set_text(s_cellVal[2], agcOn ? "ON" : att);
  lv_label_set_text(s_cellVal[3], vol);
  layoutMain();
  drawInstruments();
  if(s_ins) lv_obj_invalidate(s_ins);
  lvgl_port_unlock();
}
