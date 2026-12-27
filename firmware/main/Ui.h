#ifndef UI_H
#define UI_H

#include <stddef.h>
#include <stdint.h>

// Number of option rows shown in the sidebar menu (also the scroll-window size).
// Shared by Ui.cpp (widget count) and Menu.cpp::uiList (window size) — keep in sync.
#define UI_MENU_ROWS 5

// LVGL-based UI for ats-mini-pro (replaces the TFT_eSPI draw layer).
// Drives the ST7789 320x170 panel over a native esp_lcd i80 (8-bit parallel) bus.

// Initialize esp_lcd + esp_lvgl_port + LVGL and build the main VFO screen.
// Returns true on success. Call once from setup(), instead of tft.begin().
bool uiInit();

// Refresh the UI. `redraw` = radio state changed and widgets should be updated.
// LVGL rendering itself runs in the esp_lvgl_port task; this pushes new widget
// values under the LVGL lock. Call from loop().
void uiTick(bool redraw);

// --- Menu overlay API ---
// Implemented in Ui.cpp; called by uiRenderMenu() (in Menu.cpp) to paint the overlay.
void uiMenuHide();
void uiMenuRows(const char *title, const char *const *rows, int nrows, int highlight);
void uiMenuValue(const char *title, const char *value);

// Implemented in Menu.cpp (needs the static menu arrays). Reads currentCmd and paints
// the menu overlay via the uiMenu* helpers. Returns true if a menu/setting is showing
// (VFO should stay hidden), false for the VFO/no-menu state.
bool uiRenderMenu();

// Implemented in Menu.cpp. True while the Scan (bandscope) command is active, so the
// UI shows the full-area spectrum instead of the VFO/menu.
bool uiScanMode();

// Show a "Scanning..." indicator and paint it immediately, before a blocking scanRun().
void uiScanBusy();

// Remove that indicator after a sweep requested by the web page.
void uiScanDone();

// Append the latest sweep (scanData[]) as a new waterfall row + flag the canvas dirty.
void uiScopePush();

// Force a full LVGL redraw (called on wake from display sleep).
void uiWake();

// Render the current screen as a BMP file into a new PSRAM buffer. The caller frees it
// with free(). Returns NULL on failure.
uint8_t *uiScreenshot(size_t *size);

#endif // UI_H
