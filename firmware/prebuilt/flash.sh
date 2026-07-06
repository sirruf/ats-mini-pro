#!/usr/bin/env bash
# Flash the prebuilt ATS-Mini Pro firmware to an ESP32-S3 (SI4732 receiver).
#
#   ./flash.sh [PORT]          # default port: /dev/ttyACM0
#
# Requires esptool  (pip install esptool).  The receiver must be awake — if it is in
# display-sleep, press the encoder button so the USB-Serial/JTAG port is reachable.
set -euo pipefail
PORT="${1:-/dev/ttyACM0}"
DIR="$(cd "$(dirname "$0")" && pwd)"

esptool --chip esp32s3 -p "$PORT" -b 460800 --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_size 8MB --flash_freq 80m \
  0x0      "$DIR/bootloader.bin" \
  0x8000   "$DIR/partition-table.bin" \
  0xe000   "$DIR/ota_data_initial.bin" \
  0x10000  "$DIR/ats-mini-pro.bin" \
  0x610000 "$DIR/littlefs.bin"
