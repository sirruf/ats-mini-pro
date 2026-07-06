#!/usr/bin/env bash
# Build ats-mini-pro on bot (from Mac). Assumes tools/sync-to-bot.sh has run.
# Usage: tools/build.sh [extra idf.py args]
set -euo pipefail
ssh bot "source ~/esp/esp-idf-v5.3/export.sh >/dev/null 2>&1 && cd ~/esp/ats-mini-pro && idf.py build $*"
