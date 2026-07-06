# Prebuilt firmware

Ready-to-flash binaries for the **ATS-Mini Pro** firmware (ESP32-S3, 8 MB flash). Flash these
if you don't want to build from source.

| File | Flash offset | What |
|------|--------------|------|
| `bootloader.bin` | `0x0` | bootloader |
| `partition-table.bin` | `0x8000` | partition table |
| `ota_data_initial.bin` | `0xe000` | OTA data |
| `ats-mini-pro.bin` | `0x10000` | application |
| `littlefs.bin` | `0x610000` | on-device web UI (LittleFS) |

## Flash

Install [esptool](https://pypi.org/project/esptool/) (`pip install esptool`), then:

```bash
./flash.sh /dev/ttyACM0        # Linux/macOS; adjust the serial port
```

or manually:

```bash
esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 --before default_reset --after hard_reset \
  write_flash --flash_mode dio --flash_size 8MB --flash_freq 80m \
  0x0 bootloader.bin 0x8000 partition-table.bin 0xe000 ota_data_initial.bin \
  0x10000 ats-mini-pro.bin 0x610000 littlefs.bin
```

Notes:
- The receiver must be **awake** (press the encoder button if the screen is off) so the
  USB-Serial/JTAG port is reachable.
- After flashing, enable WiFi (Menu → Settings → WiFi) to use the web UI / control API; the IP
  shows in Menu → Settings → About.
- To (re)build these yourself, see the top-level [README](../../README.md) — the `littlefs.bin`
  image is produced by `tools/pack_lfs.py`.
