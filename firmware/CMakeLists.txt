# ATS Mini Pro — ESP-IDF project (Arduino-esp32 as a component)
# Build on bot:  . ~/esp/esp-idf-v5.3/export.sh && idf.py build
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# The build enables -Werror=all globally (via arduino-esp32 / IDF). This upstream Arduino
# firmware and the vendored libraries carry benign warnings; keep them visible but not
# fatal by appending -Wno-error last on the command line so it wins over -Werror=all.
idf_build_set_property(COMPILE_OPTIONS "-Wno-error" APPEND)

# TODO(serial-on-usb): routing Arduino `Serial` to HWCDC (USB Serial/JTAG) via
# -DARDUINO_USB_CDC_ON_BOOT=1 -DARDUINO_USB_MODE=1 silences ALL USB output (HWCDC fights
# the IDF USB-Serial/JTAG console for the peripheral). Left off so the IDF console keeps
# working on USB for boot/panic logs. Revisit when building the control API (P3): either
# move IDF console off USB, or drive the Remote protocol over WiFi/BLE instead of USB.

project(ats-mini-pro)
