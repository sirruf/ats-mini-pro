#!/usr/bin/env python3
"""
ATS Mini Pro — MCP server.

Exposes the receiver's HTTP control API (see ats-mini-pro firmware, Network.cpp) as MCP
tools so an agent (Claude Code, OpenAI Codex, ...) can drive the radio.

The receiver must have WiFi enabled and be reachable on the network. Point this server at
it with the ATS_MINI_HOST env var (default 192.168.4.76); optionally ATS_MINI_PORT (80).

Run (stdio transport):  python server.py
"""

import os
import requests
from mcp.server.fastmcp import FastMCP

HOST = os.getenv("ATS_MINI_HOST", "192.168.4.76")
PORT = os.getenv("ATS_MINI_PORT", "80")
BASE = f"http://{HOST}:{PORT}"
TIMEOUT = float(os.getenv("ATS_MINI_TIMEOUT", "30"))
SEEK_TIMEOUT = float(os.getenv("ATS_MINI_SEEK_TIMEOUT", "600"))  # seek can block for minutes

mcp = FastMCP("ats-mini")


def _get(path: str, params: dict | None = None, timeout: float = TIMEOUT):
    """GET an API endpoint and return the parsed JSON (or an error dict)."""
    try:
        r = requests.get(f"{BASE}{path}", params=params or {}, timeout=timeout)
        try:
            return r.json()
        except ValueError:
            return {"error": "non-JSON response from receiver", "status": r.status_code}
    except requests.exceptions.RequestException as e:
        return {"error": f"cannot reach receiver at {BASE}", "detail": str(e)}


@mcp.tool()
def get_status() -> dict:
    """Full receiver status: frequency (+ display string), mode, band, volume, rssi, snr,
    battery, station name, and current settings (step, bandwidth, squelch, brightness, agc,
    theme). Call this first to see the current state and the valid band range."""
    return _get("/api/status")


@mcp.tool()
def tune(freq: int) -> dict:
    """Tune to an absolute frequency in the band's units: FM uses 10 kHz units (e.g. 9600 =
    96.00 MHz), AM/SSB use kHz (e.g. 7150 = 7150 kHz). The value must be inside the current
    band range (bandMin..bandMax from get_status), else an error is returned."""
    return _get("/api/tune", {"freq": freq})


@mcp.tool()
def seek(direction: str) -> dict:
    """Seek to the next or previous station. direction: 'next' or 'prev'. Not available in
    SSB mode. Can block for a while while it searches."""
    return _get("/api/seek", {"dir": direction}, timeout=SEEK_TIMEOUT)


@mcp.tool()
def set_mode(direction: str) -> dict:
    """Cycle the demodulation mode. direction: 'up' or 'down' (FM / AM / LSB / USB, subject to
    the current band)."""
    return _get("/api/mode", {"dir": direction})


@mcp.tool()
def set_band(direction: str = "", index: int = -1) -> dict:
    """Change band. Pass an absolute band index (0-based, see getTotalBands), or a direction
    'up'/'down'. If index >= 0 it takes precedence."""
    if index >= 0:
        return _get("/api/band", {"index": index})
    return _get("/api/band", {"dir": direction})


@mcp.tool()
def set_volume(direction: str = "", level: int = -1) -> dict:
    """Set the volume. Pass an absolute level 0-63, or a direction 'up'/'down'. If level >= 0
    it takes precedence."""
    if level >= 0:
        return _get("/api/volume", {"level": level})
    return _get("/api/volume", {"dir": direction})


@mcp.tool()
def set_bandwidth(direction: str) -> dict:
    """Change the IF/audio filter bandwidth. direction: 'up' or 'down'."""
    return _get("/api/bandwidth", {"dir": direction})


@mcp.tool()
def set_setting(name: str, direction: str) -> dict:
    """Adjust any device setting by one step. direction: 'up' or 'down'.
    name is one of: step, squelch, agc, avc, softmute, brightness, calibration, rds, utc,
    fmregion, theme, ui, sleep, sleepmode, zoom, scroll, bandwidth, volume, mode, band.
    (WiFi/BLE/USB connection modes are intentionally not adjustable here.)"""
    return _get("/api/set", {"name": name, "dir": direction})


@mcp.tool()
def autoscan(clear: bool = False) -> dict:
    """Sweep the current band with the chip's seek and store every station found into free
    memory slots. clear=True empties all slots first. Returns {"found": N}. Not available in
    SSB; blocks while it scans (can take a while)."""
    return _get("/api/autoscan", {"clear": "1" if clear else "0"}, timeout=SEEK_TIMEOUT)


@mcp.tool()
def memory_list() -> list | dict:
    """List the non-empty memory slots. Each entry: slot (0-98), freq (Hz), band, mode, name."""
    return _get("/api/memory")


@mcp.tool()
def memory_recall(slot: int) -> dict:
    """Recall (tune to) memory slot N (0-98). Errors if the slot is empty."""
    return _get("/api/memory", {"slot": slot, "action": "recall"})


@mcp.tool()
def memory_save(slot: int, name: str = "") -> dict:
    """Store the current frequency/mode/band into memory slot N (0-98). Optional name (<=9 chars)."""
    return _get("/api/memory", {"slot": slot, "action": "save", "name": name})


@mcp.tool()
def memory_clear(slot: int) -> dict:
    """Erase memory slot N (0-98)."""
    return _get("/api/memory", {"slot": slot, "action": "clear"})


if __name__ == "__main__":
    mcp.run()
