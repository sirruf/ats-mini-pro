# ats-mini-mcp

An **MCP server** that lets an agent (Claude Code, OpenAI Codex, any MCP client) control an
**ATS-Mini Pro** SI4732 receiver over its network HTTP API — tune, seek, change mode / band /
volume / bandwidth, manage 99 memory slots, and adjust every device setting.

It is a thin host-side wrapper over the firmware's `/api/*` endpoints (no firmware changes).
The bundled [`SKILL.md`](./SKILL.md) teaches the agent how to use the tools.

## Requirements

- The receiver running the **ats-mini-pro** firmware with **WiFi enabled** and reachable on the
  network. Find its IP on the device: *Menu → Settings → About*.
- Python 3.10+.

## Install

```bash
cd ats-mini-mcp
python3 -m venv .venv && . .venv/bin/activate
pip install -r requirements.txt
```

## Configure

Point the server at your receiver with env vars:

| Variable | Default | Meaning |
|----------|---------|---------|
| `ATS_MINI_HOST` | `192.168.4.76` | receiver IP / hostname |
| `ATS_MINI_PORT` | `80` | HTTP port |
| `ATS_MINI_TIMEOUT` | `30` | request timeout (s) |
| `ATS_MINI_SEEK_TIMEOUT` | `600` | timeout for `seek` (s) |

Quick check it can reach the radio:

```bash
ATS_MINI_HOST=192.168.4.76 python -c "import server; print(server.get_status())"
```

## Register with an agent

### Claude Code

```bash
claude mcp add ats-mini -- \
  /absolute/path/to/ats-mini-mcp/.venv/bin/python \
  /absolute/path/to/ats-mini-mcp/server.py
# pass the host if not the default:
#   claude mcp add ats-mini --env ATS_MINI_HOST=192.168.4.76 -- <python> <server.py>
```

Then drop `SKILL.md` into your project's `.claude/skills/ats-mini-radio/SKILL.md` (or a
personal skills dir) so Claude knows how to drive it.

### OpenAI Codex / other MCP clients

Add an stdio MCP server to the client config, e.g.:

```toml
# ~/.codex/config.toml
[mcp_servers.ats-mini]
command = "/absolute/path/to/ats-mini-mcp/.venv/bin/python"
args = ["/absolute/path/to/ats-mini-mcp/server.py"]
env = { ATS_MINI_HOST = "192.168.4.76" }
```

## Tools

`get_status`, `tune`, `seek`, `set_mode`, `set_band`, `set_volume`, `set_bandwidth`,
`set_setting`, `memory_list`, `memory_recall`, `memory_save`, `memory_clear`.

See [`SKILL.md`](./SKILL.md) for usage, frequency units, and recipes.
