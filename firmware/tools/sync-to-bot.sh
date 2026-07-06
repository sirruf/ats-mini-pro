#!/usr/bin/env bash
# Sync the ats-mini-pro firmware (canonical on Mac) to bot for building with idf.py.
# Usage: tools/sync-to-bot.sh
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

rsync -az --delete \
  --exclude build \
  --exclude managed_components \
  --exclude 'sdkconfig' \
  --exclude 'sdkconfig.old' \
  --exclude dependencies.lock \
  --exclude '.git' \
  --exclude '.DS_Store' \
  "$ROOT/" bot:'~/esp/ats-mini-pro/'

echo "synced -> bot:~/esp/ats-mini-pro"
echo "build:  ssh bot '. ~/esp/esp-idf-v5.3/export.sh && cd ~/esp/ats-mini-pro && idf.py build'"
echo "flash:  ssh bot '. ~/esp/esp-idf-v5.3/export.sh && cd ~/esp/ats-mini-pro && idf.py -p /dev/ttyACM0 flash'"
