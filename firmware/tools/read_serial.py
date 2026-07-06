#!/usr/bin/env python3
"""Read ATS Mini serial output on bot. Use pyserial, NOT `cat` (cat catches junk).
Usage (run on bot):  python3 tools/read_serial.py [port] [seconds]
Defaults: /dev/ttyACM0, 15s. The firmware console is USB Serial/JTAG @115200.
"""
import sys, time
import serial  # pyserial

port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 15.0

with serial.Serial(port, 115200, timeout=0.2) as s:
    end = time.time() + secs
    while time.time() < end:
        data = s.read(4096)
        if data:
            sys.stdout.write(data.decode("utf-8", "replace"))
            sys.stdout.flush()
