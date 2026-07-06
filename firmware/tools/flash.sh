#!/usr/bin/env bash
# Flash ats-mini-pro to the receiver on bot (from Mac). Port defaults to /dev/ttyACM0.
# Usage: tools/flash.sh [port]
set -euo pipefail
PORT="${1:-/dev/ttyACM0}"
ssh bot "source ~/esp/esp-idf-v5.3/export.sh >/dev/null 2>&1 && cd ~/esp/ats-mini-pro && idf.py -p $PORT flash"
