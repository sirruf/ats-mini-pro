# main component — the ATS Mini firmware sources.
# Managed deps (arduino-esp32, espasyncwebserver) come from idf_component.yml.
# Local vendored Arduino libs live in ../components (SI4735, TFT_eSPI, NTPClient).

idf_component_register(
  SRCS
    "ats-mini.cpp"
    "About.cpp"
    "Battery.cpp"
    "Ble.cpp"
    "Button.cpp"
    "Draw.cpp"
    "EIBI.cpp"
    "Layout-Default.cpp"
    "Layout-SMeter.cpp"
    "Menu.cpp"
    "Network.cpp"
    "Remote.cpp"
    "Rotary.cpp"
    "Scan.cpp"
    "Station.cpp"
    "Storage.cpp"
    "Themes.cpp"
    "Utils.cpp"
    "Ui.cpp"
    "lv_font_orbitron_54.c"
    "lv_font_orbitron_34.c"
  INCLUDE_DIRS "."
  REQUIRES
    arduino-esp32
    SI4735
    TFT_eSPI
    NTPClient
    bt                  # NimBLE host headers (host/ble_gap.h) used by Ble.h
    nvs_flash           # nvs.h / nvs_flash.h used by About.cpp / Storage.cpp
    espressif__qrcode   # esp_qrcode_* API used by About.cpp
    esp_lcd             # esp_lcd i80 + ST7789 panel (Ui.cpp)
    esp_driver_gpio     # gpio (Ui.cpp)
    esp_driver_ledc     # ledc backlight (Ui.cpp)
    espressif__esp_lvgl_port  # LVGL port (Ui.cpp)
)

# Upstream firmware carries warnings that arduino-esp32's inherited -Werror would
# otherwise make fatal. Keep warnings visible but non-fatal.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error -Wno-error=format-truncation)
