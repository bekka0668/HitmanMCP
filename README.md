# HitmanMCP

An in-game **MCP (Model Context Protocol) server** for *HITMAN: World of Assassination* (HITMAN 3, game version 3.300.1.0), built as a plugin for **ZHMModSDK 4.2.1**.

It runs an HTTP server on `127.0.0.1:8765` inside `HITMAN3.exe` and exposes tools that let an AI agent observe and control the local single-player game: player/actor/entity state, teleporting, camera, time/pause, invincibility, screen/world projection, keyboard/mouse input injection, screenshots, closed-loop movement/aim/shoot automation with reasoning-grid pathfinding and smooth per-frame camera turning, entity reflection, disguises/outfits, NPC kill/revive/subdue, witness/isolation and area/disguise intel, item/action discovery, and contract/mission introspection.

> **Offline / single-player only.** The server binds to localhost by default and is intended for offline play or a local Peacock server. Do not use it to cheat on official IOI online servers.

---

## Download

Grab the latest release from the [Releases page](https://github.com/bekka0668/HitmanMCP/releases/latest):

| Asset | Where it goes |
| --- | --- |
| `HitmanMCP.dll` | `...\HITMAN 3\Retail\mods\HitmanMCP.dll` |
| `hitmanmcp.ini` | `...\HITMAN 3\Retail\mods\hitmanmcp.ini` (optional; the defaults work) |

Requires **ZHMModSDK 4.2.1** installed in `Retail\`, with `[hitmanmcp]` present/enabled in `Retail\mods.ini`. Restart the game after replacing the DLL (avoid hot-reloading it mid-mission from the ModSelector).

### Release notes

- **v0.3.2** — FreeCam-style persistent overlay: the **MCP Requests** window stays on screen (dimmed/non-interactive, game keeps input) after the SDK overlay/top bar is closed; new `request_window_overlay` ini setting (default `true`). 52 tools.
- **v0.3.1** — Request feed polish: removed the extra toolbar button (top bar unchanged), removed the permanent bottom detail pane; the list fills the window and clicking a row toggles an inline detail block.
- **v0.3.0** — Added the optional separate **MCP Requests** overlay window with a live thread-safe feed of all MCP/HTTP requests and responses (`RequestLog`), pathfinding tools (`walk_to_xyz`, `plan_path`, `nav_grid_info`) over the game's reasoning grid with non-blocking grid recovery, smooth per-frame camera turning, witness/isolation (`find_subdue_targets`, `subdue_actor` dry-run + Q-mash) and area/disguise intel (`get_area_intel`).

---

## Installed in your game

| Item | Path |
| --- | --- |
| Mod DLL (v0.3.2) | `C:\Program Files (x86)\Steam\steamapps\common\HITMAN 3\Retail\mods\HitmanMCP.dll` |
| Plugin settings | `C:\Program Files (x86)\Steam\steamapps\common\HITMAN 3\Retail\mods\hitmanmcp.ini` |
| Loader config | `C:\Program Files (x86)\Steam\steamapps\common\HITMAN 3\Retail\mods.ini` (has `[hitmanmcp]`) |
| Backup of original loader config | `Retail\mods.ini.backup-hitmanmcp-20261225-132831` |
| Debug log | `Retail\mods\HitmanMCP.log` |
| PNG/JPEG screenshots | `Retail\mods\screenshots\` |

Your other mods (`CustomMerces`, `MissionCompanion`, `FreeCam`, `NoClip`, etc.) and their config sections were left enabled.

`hitmanmcp.ini`:

```ini
[general]
host = 127.0.0.1
port = 8765
enabled = true
request_window = true
request_window_overlay = true
```

The settings are read when the mod loads. Change them only if port `8765` conflicts with something else, then reload the mod or restart the game. `request_window` (default `true`) controls whether the optional **MCP Requests** overlay window opens automatically; you can also toggle it live from the checkbox in the `Hitman MCP` status window (no extra toolbar button is added; the top bar stays as it was). `request_window_overlay` (default `true`) keeps that window on screen — dimmed to 30% alpha and non-interactive, with the game still receiving input — after the SDK overlay/top bar is closed, like the FreeCam mod's controls window; set it to `false` if you only want the feed while the SDK overlay is focused.

> **Deploy tip:** do not hot-unload/reload the plugin from the ZHMModSDK ModSelector mid-mission; in testing that triggered a HITMAN stack-overflow crash. Restart the game after replacing `HitmanMCP.dll`.

---

## Quick start

1. Start HITMAN 3 normally (with Peacock/local server or in offline mode). The mod loads automatically with the other ZHMModSDK mods.
2. Verify the server is up:

   ```powershell
   Invoke-WebRequest http://127.0.0.1:8765/health
   ```

3. Point an MCP client at the **Streamable HTTP** endpoint:

   ```text
   http://127.0.0.1:8765/mcp
   ```

   It is a plain **Streamable HTTP** MCP server (stateless, `application/json` responses, no SSE stream, no auth, no `Mcp-Session-Id`). See [MCP setup guide](#mcp-setup-guide-connect-your-ai-client) below for copy-paste configs for Claude Code, Codex, OpenCode, Claude Desktop, Cursor, VS Code, Windsurf, Gemini CLI, Cline, Roo, Kilo, Continue and generic JSON clients. `initialize`, `notifications/initialized`, `ping`, `tools/list`, `tools/call` are supported.

4. Try it from the bundled CLI client (Node.js 18+):

   ```powershell
   cd C:\Users\SzSz\Documents\HitmanMCP
   node Tools/mcp_client.mjs list
   node Tools/mcp_client.mjs call get_state
   node Tools/mcp_client.mjs call get_player
   node Tools/mcp_client.mjs call list_outfits '{"query":"engineer"}'
   node Tools/mcp_client.mjs call get_contract_info
   ```

You can also open the SDK overlay in-game (`F1` for focus, `F2` for visibility on this setup) and click **MCP SERVER** in the top bar to see the server status window. The separate **MCP Requests** feed window opens automatically with the overlay (when `request_window = true`) and has its own close button; you can re-open it from the checkbox in the status window.

### MCP Requests overlay window (for demos / streaming)

A separate, optional ImGui window titled **MCP Requests** opens with the SDK overlay (enabled by default via `request_window = true` in `hitmanmcp.ini`). When you close the SDK window (toggle overlay focus off) the top bar disappears and this window **stays on screen as a dimmed transparent overlay** (FreeCam-style; controlled by `request_window_overlay = true`), so it can be captured in OBS or shown on stream without the SDK menu. Re-open the SDK overlay to interact with it again. It is designed as a live "what is the AI doing?" overlay:

- Header: `LIVE`/`OFFLINE` badge, endpoint, running counters (`requests`, `tool calls`, `errors`).
- Live scrolling feed (newest at the bottom, auto-scroll), newest 500 requests kept in a ring buffer:
  `HH:MM:SS.mmm  OK/ERR  POST  tool_name   12.3 ms  [200]  {arguments}  =>  result preview`
  colored by kind — cyan for tool calls, blue for other JSON-RPC methods, gray for plain HTTP (`GET /health`, `OPTIONS`), red for errors.
- Every handled HTTP request is recorded by the server thread (thread-safe), including `initialize`, `ping`, `tools/list`, `tools/call` (tool name, compact arguments preview, compact result/error preview, MCP content-block count) and `GET /health`. The `initialize` entry also shows the connected client's `clientInfo` name/version.
- Controls: `Clear`, `Pause` (freeze the view while recording continues), `Auto-scroll`, `Hide health/CORS`, and a text `Filter` (matches tool, RPC method, HTTP path, arguments, result, client).
- Click any row to toggle an inline detail block right under it (no permanently reserved space): full local timestamp, HTTP status, RPC method, client, tool, content blocks, duration, arguments and result/error. Click again to collapse.

Verified live against HITMAN 3 3.300.1.0: the window rendered in the SDK overlay (top bar unchanged, only the original `MCP SERVER` button) with live counters (`10 requests | 5 tool calls | 3 errors`) and color-coded rows including a red `ERR` row for a failing `get_player` at the title screen and an unknown-tool error; the list fills the window and row details expand inline.

### Playing through the menus

The menu can be driven with the input tools (`mouse_button` with absolute client pixel coordinates, `press_key key=enter`). Verified on a 2560x1440 client in Guided Training:

1. `press_key enter` at the title screen; wait ~7 s for the main menu (CAMPAIGNS selected).
2. `press_key enter` to open the campaign list; `press_key enter` again to open the Prologue tiles.
3. Click the **GUIDED TRAINING** tile near `(1900, 480)`; wait ~2 s; `press_key enter` to open its detail page.
4. Click the **PLAY** tile near `(340, 820)`; wait ~1.5 s; `press_key enter`. If the scene did not change within ~4 s, repeat the click + Enter (the first Enter can be swallowed while the page animates).
5. Poll `get_state` until `player_present=true` **and** the briefing/loading video has ended (the scene reports `playing` slightly before the video overlay disappears). Tutorial videos and help popups can swallow injected input — press `enter` to dismiss them.

---

## MCP setup guide (connect your AI client)

**Endpoint for every client:** `http://127.0.0.1:8765/mcp` — Streamable HTTP, JSON responses only, stateless, no authentication, no headers needed. Start HITMAN 3 with the mod loaded first and confirm `http://127.0.0.1:8765/health` answers `"status":"ok"` before connecting a client.

> **Note:** the game must be running for the MCP server to exist (it lives inside `HITMAN3.exe`). Clients will show the server as offline/unreachable when the game is closed; that is expected.

### Quick reference

| Client | Where the config lives | Remote entry |
| --- | --- | --- |
| Claude Code | `claude mcp add` or project `.mcp.json` | `"type": "http"`, `"url"` |
| Codex CLI | `~/.codex/config.toml` or `.codex/config.toml` | `[mcp_servers.hitman]` + `url` |
| OpenCode 2.x | `opencode.json` (`mcp.servers`) or `opencode mcp add` | `"type": "remote"`, `"url"` |
| OpenCode 1.x | `opencode.json` (`mcp`) | `"type": "remote"`, `"url"`, `"enabled": true` |
| Claude Desktop | `claude_desktop_config.json` via `mcp-remote` bridge | `command` + `args` |
| Cursor / Grok Build | `~/.cursor/mcp.json` or `.cursor/mcp.json` | `"url"` (no type needed) |
| VS Code / Copilot | `~/.copilot/mcp-config.json` or workspace `.mcp.json` | `"type": "http"`, `"url"` |
| VS Code (legacy `.vscode/mcp.json`) | `.vscode/mcp.json` | `servers` + `"type": "http"`, `"url"` |
| Windsurf / Devin Desktop | `mcp_config.json` | `"url"` (or `"serverUrl"`) |
| Gemini CLI | `~/.gemini/settings.json` | `"url"` + `"type": "http"` (or `"httpUrl"`) |
| Cline | `cline_mcp_settings.json` | `"type": "streamableHttp"`, `"url"` |
| Roo Code | `mcp_settings.json` or `.roo/mcp.json` | `"type": "streamable-http"`, `"url"` |
| Kilo Code | `mcp_settings.json` or `kilo.json` | `"type": "streamable-http"` or `"type": "remote"` |
| Continue | `~/.continue/config.yaml` | `type: streamable-http`, `url` |
| Other clients / stdio-only | see [Generic JSON](#generic-json-for-other-clients) | `npx -y mcp-remote http://127.0.0.1:8765/mcp` |

### Claude Code

CLI (recommended):

```bash
claude mcp add --transport http hitman http://127.0.0.1:8765/mcp
# to make it available in every project instead of only this one:
claude mcp add --transport http --scope user hitman http://127.0.0.1:8765/mcp
claude mcp list
```

Or project-scoped `.mcp.json` in the repository root (shared with the team when committed):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

`"type": "http"` is **required** for URL entries in Claude Code (`"streamable-http"` is accepted as an alias). Inside a session, `/mcp` shows the connection and the 52 tools.

### Codex CLI (OpenAI)

```bash
codex mcp add hitman --url http://127.0.0.1:8765/mcp
codex mcp list
```

This writes a table to `~/.codex/config.toml` (`%USERPROFILE%\.codex\config.toml` on Windows). Manual equivalent:

```toml
[mcp_servers.hitman]
url = "http://127.0.0.1:8765/mcp"
```

For one repository only, put the same table in `.codex/config.toml` (loaded for trusted projects). Codex selects Streamable HTTP because `url` is set instead of `command`. No bearer token / OAuth fields are needed.

### OpenCode

OpenCode 2.x (current line, installs as `opencode` / `@opencode/cli`):

```bash
opencode mcp add hitman --url http://127.0.0.1:8765/mcp          # project config
opencode mcp add hitman --global --url http://127.0.0.1:8765/mcp # every project
opencode mcp list
```

Manual `opencode.json` (project root or `~/.config/opencode/opencode.json`), OpenCode 2.x — servers go under `mcp.servers`:

```json
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "servers": {
      "hitman": {
        "type": "remote",
        "url": "http://127.0.0.1:8765/mcp",
        "oauth": false
      }
    }
  }
}
```

OpenCode 1.x — servers go directly under `mcp`:

```json
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "hitman": {
      "type": "remote",
      "url": "http://127.0.0.1:8765/mcp",
      "oauth": false,
      "enabled": true
    }
  }
}
```

`"oauth": false` skips the OAuth discovery step (HitmanMCP needs no authentication). Check with `opencode mcp list` or `/mcps` inside OpenCode.

### Claude Desktop (local server via `mcp-remote`)

Claude Desktop's cloud "custom connectors" cannot reach `127.0.0.1` (connections come from Anthropic's servers), and `claude_desktop_config.json` only accepts local stdio servers. Bridge to the local HTTP endpoint with `mcp-remote` (requires Node.js 18+):

```json
{
  "mcpServers": {
    "hitman": {
      "command": "npx",
      "args": ["-y", "mcp-remote", "http://127.0.0.1:8765/mcp"]
    }
  }
}
```

Config file locations:

- Windows: `%APPDATA%\Claude\claude_desktop_config.json`
- macOS: `~/Library/Application Support/Claude/claude_desktop_config.json`
- Linux: `~/.config/Claude/claude_desktop_config.json`

Fully quit and restart Claude Desktop after editing (the same `mcp-remote` bridge works for any other stdio-only client, including Zed).

### Cursor / Grok Build

Global `~/.cursor/mcp.json` or project `.cursor/mcp.json`:

```json
{
  "mcpServers": {
    "hitman": {
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

Cursor infers Streamable HTTP from `url`; no `type` field is needed (the `.cursor` folder name is kept even in the renamed Grok Build desktop app).

### VS Code / GitHub Copilot

New portable Copilot format (`~/.copilot/mcp-config.json`, or `$COPILOT_HOME/mcp-config.json`, or workspace-root `.mcp.json` shared with the team):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp",
      "tools": ["*"]
    }
  }
}
```

Legacy editor-managed `.vscode/mcp.json` (old Local harness, deprecated and being removed — uses the `servers` root key):

```json
{
  "servers": {
    "hitman": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

Do not mix them up: `.vscode/mcp.json` with `mcpServers` (or the new files with `servers`) is silently ignored.

### Windsurf / Devin Desktop

Edit the file from **Cascade → MCP → Open MCP config file**, or `~/.codeium/windsurf/mcp_config.json` (Windsurf), `%AppData%\devin\mcp_config.json` / `~/.config/devin/mcp_config.json` (Devin Desktop) or project `.devin/mcp_config.json`:

```json
{
  "mcpServers": {
    "hitman": {
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

Older Cascade builds document `"serverUrl"` instead of `"url"` — both are accepted by current Cascade, and `"url"` works in both Cascade and Devin Local.

### Gemini CLI

```bash
gemini mcp add --transport http hitman http://127.0.0.1:8765/mcp -s user
```

Or `~/.gemini/settings.json` (user) / `.gemini/settings.json` (project):

```json
{
  "mcpServers": {
    "hitman": {
      "url": "http://127.0.0.1:8765/mcp",
      "type": "http"
    }
  }
}
```

Current Gemini CLI uses `"url"` + `"type": "http"`; older builds use `"httpUrl": "http://127.0.0.1:8765/mcp"` (still accepted). Avoid plain `"url"` without `type` on old builds — there `url` alone means SSE.

### Cline

MCP Servers → **Configure MCP Servers** (`cline_mcp_settings.json`; CLI: `~/.cline/data/settings/cline_mcp_settings.json`):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "streamableHttp",
      "url": "http://127.0.0.1:8765/mcp",
      "disabled": false,
      "autoApprove": []
    }
  }
}
```

`type` is `"streamableHttp"` (camelCase); omitting it falls back to legacy SSE.

### Roo Code

`mcp_settings.json` (global) or `.roo/mcp.json` (project):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "streamable-http",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

`type` must be `"streamable-http"` (hyphenated).

### Kilo Code

Extension / CLI `mcp_settings.json` (`~/.kilocode/cli/global/settings/mcp_settings.json`):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "streamable-http",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

CLI `kilo.json` / `kilo.jsonc` uses the `mcp` object with `"type": "remote"`:

```json
{
  "mcp": {
    "hitman": {
      "type": "remote",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

### Continue

`~/.continue/config.yaml` (or a block in `.continue/mcpServers/`):

```yaml
mcpServers:
  - name: hitman
    type: streamable-http
    url: http://127.0.0.1:8765/mcp
```

### Generic JSON for other clients

If your client speaks Streamable HTTP and isn't listed above, this is the most common shape (Claude Code, Copilot, Cursor-like `mcpServers` clients):

```json
{
  "mcpServers": {
    "hitman": {
      "type": "http",
      "url": "http://127.0.0.1:8765/mcp"
    }
  }
}
```

Dialect tweaks if the client ignores the entry:

| Client quirk | What to write instead |
| --- | --- |
| Client validates `type` strictly | `"http"` (Claude Code, VS Code, Copilot, Gemini CLI), `"streamable-http"` (Roo, Kilo, Continue), `"streamableHttp"` (Cline), `"remote"` (OpenCode, Kilo CLI) |
| Client infers transport from the URL | drop `type`, keep `"url"` (Cursor, Windsurf/Devin, some LM Studio/Warp setups) |
| Client uses a different URL key | `"serverUrl"` (old Windsurf), `"httpUrl"` (old Gemini CLI) |
| Client uses a different root key | `"servers"` (legacy `.vscode/mcp.json`), `"mcp"` (OpenCode, Kilo CLI), `"mcp"` → `"servers"` (OpenCode 2.x) |
| Client is stdio-only (Claude Desktop, Zed, older tools) | `"command": "npx", "args": ["-y", "mcp-remote", "http://127.0.0.1:8765/mcp"]` |

**Pure JSON manifest** (for custom clients, gateways, or your own integration) — one stateless Streamable HTTP endpoint, no auth:

```json
{
  "name": "hitman",
  "transport": "streamable-http",
  "url": "http://127.0.0.1:8765/mcp",
  "health": "http://127.0.0.1:8765/health",
  "stateless": true,
  "authentication": "none"
}
```

The wire protocol is plain JSON-RPC 2.0 over `POST /mcp` (see [HTTP details](#http-details)): send `initialize` → `tools/list` → `tools/call` with `{"name": "<tool>", "arguments": {...}}`; responses are `application/json` (tool results arrive as `result.content[0].text`, plus an `image` block for `screenshot`).

### Agent prompt to get started

Once connected, give the model a system/agent prompt like:

```text
You are playing HITMAN 3 through the `hitman` MCP server (offline, single-player only).
Always start with get_state. If player_present is false, wait or ask the user — do not assume a mission is loaded.
Use get_player/get_camera/get_actors/screenshot to understand the situation, list_items/list_actions/list_outfits/get_contract_info for mission context.
Prefer walk_to_xyz (pathfinding, no teleporting) over teleport_player; it returns immediately — poll get_action_status until state is done/failed.
aim_at / shoot / run_sequence work the same way (start, then poll get_action_status).
Be careful with actions that can ruin a clean run: check get_area_intel (trespassing/outfits) and find_subdue_targets / subdue_actor dry_run (witnesses) before acting.
The MCP Requests window in-game shows every call you make live.
```

### Troubleshooting

- **Client says server unreachable / failed to connect** — make sure HITMAN 3 is running with `[hitmanmcp]` enabled in `Retail\mods.ini` and `http://127.0.0.1:8765/health` responds in a browser/PowerShell. Check `Retail\mods\HitmanMCP.log` for startup errors or a port conflict (`port` in `hitmanmcp.ini`).
- **"The game thread did not execute the tool call within 10 seconds"** — the game is loading a scene or stalled; wait for the mission to finish loading and retry `get_state`. Long actions (`walk_to_xyz`, `aim_at`, `shoot`, `run_sequence`) never block: they return a job id and are polled with `get_action_status` (a job can run for up to `timeout_ms`, default 30–60 s).
- **Client asks to sign in / OAuth** — HitmanMCP has no auth. Disable OAuth for this entry (OpenCode: `"oauth": false`); do not add headers or tokens.
- **Tool list is empty** — the server answered `tools/list` with 52 tools; if the client shows 0, its `type`/URL field probably doesn't match its dialect (see the table above). Run `node Tools/mcp_client.mjs list` to verify the server itself returns tools.
- **Client requires an `Mcp-Session-Id` or SSE stream** — not offered (stateless, JSON only, `GET /mcp` returns 405). Use a client that supports plain Streamable HTTP JSON responses, or put `mcp-remote` in front of it.
- **`screenshot` shows no image** — the tool returns the image as an inline MCP image content block plus a text metadata block and saves a file under `Retail\mods\screenshots\`; clients that only render text will still show the metadata and saved path.
- **First tool call after launching the game is slow/times out** — mods load while the game boots; wait for the title screen, then retry.

---

## Tools (52)

### Core game tools

| Tool | Arguments | What it does |
| --- | --- | --- |
| `get_state` | none | Engine initialized?, scene resource/type, loading stage/progress, gameplay active?, player present?, actor count, time scale/pause state. Use this first. |
| `get_player` | none | Local player position (m), rotation (`yaw`/`pitch`/`roll` degrees), unit forward vector, raw 4×4 matrix, health, invincibility, velocity, flags, infinite-ammo flag, outfit, entity id. |
| `teleport_player` | `x`, `y`, `z` required; optional `yaw`, `pitch`, `roll` | Teleport the player to absolute world coordinates. With no rotation args, orientation and scale are preserved. With any rotation arg, orientation is replaced (omitted components = 0). Only works while gameplay is active. |
| `get_camera` | none | Active camera position, forward/right/up vectors, matrix, FOV, aspect, near/far, viewport. Uses `Functions::GetCurrentCamera` live. |
| `get_actors` | optional `include_dead` (default true), `limit` (1–500, default 100), `max_distance` (m) | Active NPC actors sorted by distance to the player: id, runtime id, name, position/rotation, distance, HP, alive/dead/pacified and status flags, outfit. |
| `get_actor` | exactly one of `id` or `name` | Detailed info for one active actor. `name` is case-insensitive, exact match preferred, then substring match. |
| `teleport_actor` | `id` **or** `name`, plus `x`, `y`, `z`, optional `yaw`, `pitch`, `roll` | Teleport an active NPC. Only works while gameplay is active. |
| `get_time_scale` | none | Time multipliers, paused flag, game/real seconds, frame count. |
| `set_time_scale` | `scale` (0.001–20, 1 = normal) | Set `m_fGameTimeMultiplier`. 0.5 = slow motion, >1 = fast-forward. |
| `set_paused` | `paused` (bool) | Set the game time manager's paused flag. Tool calls still execute while paused. |
| `set_player_invincible` | `enabled` (bool) | Sets `ZHitman5::m_bIsInvincible`. |
| `world_to_screen` | `x`, `y`, `z` | Project a world point using the live camera. Returns `in_front`, `on_screen`, pixel `x`/`y`, `ndc_x`/`ndc_y`, `depth`. |
| `screen_to_world` | `x`, `y` | Cast a ray from a full-window pixel (top-left origin). Returns `ok`, `in_viewport`, `origin` (camera position), normalized `direction`. |

### Input injection and screen capture

Injected through Windows `SendInput` (with `keybd_event`/`mouse_event` fallback). The plugin brings the HITMAN window to the foreground first when that is safe. Held keys are auto-released by `hold_ms` or `release_input`.

| Tool | Arguments | What it does |
| --- | --- | --- |
| `press_key` | `key` (e.g. `w`, `e`, `f`, `q`, `enter`, `esc`, `space`, `ctrl`, `shift`, `f5`), optional `hold_ms` (default 80) | Tap/hold a keyboard key. |
| `key_down` / `key_up` | `key` | Hold or release a key manually. Use `release_input` to clear everything. |
| `move_mouse` | `dx`, `dy` (relative) or `x`, `y` (absolute client pixels) | Move the mouse. Relative mode is used for camera look (HITMAN default ≈ 0.0688°/count at 2560x1440: `+dx` turns right, `+dy` looks down). |
| `mouse_button` | `button` (`left`/`right`/`middle`), `action` (`click`/`down`/`up`), optional `x`, `y`, `hold_ms` | Click/hold a mouse button, optionally at absolute client pixel coordinates. |
| `mouse_wheel` | `delta` (120 = one notch) | Scroll wheel. |
| `type_text` | `text` | Type Unicode text (key events per character). |
| `release_input` | none | Release every key/button held by this module. |
| `focus_game` | none | Bring the HITMAN window to the foreground. |
| `get_input_state` | none | Game window/foreground state, cursor client/screen coordinates, keys/buttons currently held by this module. |
| `screenshot` | optional `format` (`png`/`jpeg`), `quality` (1–100), `save` (default true), `inline` (default true), `path` | Capture the HITMAN client area via GDI + WIC. Saves under `Retail\mods\screenshots\` and (by default) returns the image inline as an MCP `image` content block plus a text metadata block. |

### Automation (closed-loop, asynchronous, smooth camera)

Long-running actions run on the game thread from a per-frame tick and are polled with `get_action_status`. **Smooth camera turning:** instead of sending one large mouse delta and waiting for the camera to settle, the aim/walk controllers emit small mouse deltas every frame proportional to the remaining angular error (time-based exponential approach, tau = 55 ms, capped at ~400–420 °/s, with fractional-count accumulation and per-frame caps). The camera pans continuously like a human hand, corners on the path are rounded with lookahead, and the player keeps walking while the view turns (movement only pauses for direction reversals sharper than 35–50°). Sensitivity (degrees per mouse count) self-calibrates from the rotation actually produced vs. expected (lazily every 250 ms), so aiming with RMB zoom also adapts.

| Tool | Arguments | What it does |
| --- | --- | --- |
| `walk_to_xyz` | `x`, `y`, `z` (z selects the floor), optional `tolerance` (default 0.55), `run`, `timeout_ms` (default 60000) | **Preferred walking tool (no teleport).** Runs A* over the game's reasoning-grid waypoint graph (the AI nav graph, 1219 nodes / 6388 edges / 4 floor layers in Freeform Training), including stairs between decks, then follows the path with smooth continuous steering and lookahead. Reports `path_waypoints`, `path_waypoint_index`, `path_plan_ms`, `snapped_to_node`, `distance_to_requested_xy`. Fails with a clear message if the target is on a disconnected area/floor or a dynamic obstacle blocks the way. |
| `plan_path` | `x`, `y`, `z` | Synchronously compute (without walking) the reasoning-grid route from the player: waypoint list, `path_length_m`, plan time and whether it ends at the requested XY. |
| `nav_grid_info` | none | Reasoning-grid statistics (node/edge counts, spacing, bounds, layer indices) plus diagnostics (grid source, background scan status). |
| `walk_to` | `x`, `y`, optional `z`, `tolerance` (default 0.6 m), `run` (hold Shift), `timeout_ms`, `teleport_if_stuck` | Straight-line walk (no obstacle avoidance): smooth continuous turn toward the target, hold `w`/`shift` while turning, unstick by strafing, stop within tolerance. Only for short clear hops. |
| `walk_path` | `waypoints` (array of `{x,y,z?}`), `tolerance`, `run`, `timeout_ms` | Walk through manual waypoints in order as one job. |
| `aim_at` | actor target (`actor_name` or `actor_id`, optional `part` = `head`/`torso`/`center`/`feet`) or point `x`,`y`,`z`; optional `tolerance_deg` (default 0.7), `timeout_ms` | Smoothly pan the camera (yaw + pitch) until its forward vector points at the target. Reports yaw/pitch error and final camera vectors. |
| `shoot` | same target options as `aim_at` (or none to fire at the current aim), `rounds`, `hold_ms`, `gap_ms`, `aim_ms`, `use_aim` (RMB, default true), `tolerance_deg`, `timeout_ms` | Smoothly aim, optionally hold right mouse (zooming; fine-tuning continues during the settle window), then click fire `rounds` times. Reports rounds fired. |
| `run_sequence` | `steps` (1–128): `{type:"key"|"mousebutton"|"mousemove"|"mousewheel"|"wait"|"walk_xyz"|"walk_to"|"aim_at"|"shoot", ...}` | Run a multi-step script as one asynchronous job; stops at the first failed step. `walk_xyz` accepts `{x,y,z,tolerance?,run?,timeout_ms?}`. |
| `get_action_status` | none | Current/last job id, state (`idle`/`running`/`done`/`failed`/`cancelled`), step index/count, elapsed time, message, per-step results. |
| `cancel_action` | none | Cancel the running job and release held movement keys/mouse buttons. |

**Reasoning-grid recovery:** in HITMAN 3 3.300.1.0 the SDK's `Globals::ActiveGrid` slot is null in live missions even though the grid is loaded. `nav_grid_info`/`plan_path`/`walk_to_xyz` therefore recover the `SReasoningGrid` header from the local player's grid node (`Globals::HM5GridManager->m_HitmanNode`): a bounded quick scan around the waypoint array normally finds it in ~20 ms; if the header is elsewhere, a background thread scans private memory via `ReadProcessMemory` (never blocking the game thread) and the next call picks it up. Diagnostics report `grid_source` (`sdk_global` or `recovered_from_hitman_node`) and scan progress/bytes.

### Reflection tools

| Tool | Arguments | What it does |
| --- | --- | --- |
| `list_entities` | optional `type_contains`, `name_contains`, `interface_contains`, `limit` (default 100), `offset` | List reflected scene entities from the engine entity manager, sorted by distance to the player: decimal/hex id, name, concrete type (first non-base `Z*` interface, e.g. `ZHM5ItemCCWeapon`, `ZHM5Item`), position, distance. |
| `get_entity` | `id` or `name`, optional `max_properties` (default 256) | One entity's type, interfaces, position, distance and reflected properties (bool/number/string/GUID/resource id/vector/matrix/enum/entity ref; arrays report element type and count). |
| `set_entity_property` | `id`/`name`, `property`, `value` | Set a reflected property (calling getters/setters when available) and return the new value. |
| `signal_entity_pin` | `id`/`name`, `pin`, optional `output` | Send an empty signal to a named input pin (or output pin). |
| `list_types` | optional `query`, `limit` | Search the 5400+ runtime reflection type registry for class/enum/container names (e.g. `Objective`, `Contract`, `Challenge`, `Outfit`). |

### Gameplay tools

| Tool | Arguments | What it does |
| --- | --- | --- |
| `list_outfits` | optional `query`, `limit` (default 60) | List loaded outfit/disguise kits from the content kit manager: GUID, common name, display title, hero-disguise flag, **AI category** (`Security`, `Bodyguard`, `YachtCrew`, `Crew`, `Mechanic`, `Waiter`, …), outfit type, authority/weapons-allowed flags, a coarse `access_hint` (what kind of zones it is usually legal in), charset count and per-charset variation counts. Guided Training had 298 kits loaded. |
| `set_disguise` | `outfit` (name/title/GUID substring) **or** `from_actor`/`from_actor_id`; optional `target` (`player` default, or `actor` + `actor_id`/`actor_name`), `charset`, `variation`, `enable_modifiers` | Change the player's or an NPC's outfit through `Functions::ZHitman5_SetOutfit` / `ZActor_SetOutfit` (loadout-style shortcut). Copying from an actor reuses their outfit kit, charset and variation. Only outfits loaded for the current scene can be applied. |
| `find_subdue_targets` | optional `outfit` substring, `guards_only`, `witness_radius` (default 8 m), `max_player_distance`, `include_targets`, `limit` | Analyze all living NPCs and rank the most isolated knockout candidates: nearest other living actor distance, nearest guard distance, witnesses inside `witness_radius` (with names/distances/outfits) and `isolated: true/false`. Only active AI actors are counted (non-real crowd actors do not react and are ignored). The final witness check must still consider line of sight, doors and NPC patrols. |
| `get_area_intel` | optional `radius` (default 15 m) | Area/disguise intel around the player: current outfit + AI category/flags, living actors within radius with outfits/distances, outfit groups, how many people wear the same outfit as the player (a strong hint the outfit is legal here), guard count and a hint. Watch the HUD (`TRESPASSING`, `FOUND TRESPASSING`, `SEARCHING`, `COMBAT`) in screenshots for the ground truth. |
| `kill_actor` | `actor_id`/`actor_name` (or `id`/`name`), optional `damage_event`, `death_behavior` | Kill an NPC via `Functions::ZActor_KillActor` and return the immediate state. |
| `revive_actor` | `actor_id`/`actor_name` (or `id`/`name`) | Revive/wake an NPC via `Functions::ZActor_ReviveActor`; returns alive/dead/pacified and HP. |
| `subdue_actor` | `actor_id`/`actor_name` (or `id`/`name`), optional `dry_run`, `witness_radius` (8 m), `teleport` (default true), `distance` (0.85 m), `hold_ms` (100), `taps` (18), `tap_interval_ms` (170), `delay_ms` (500) | Non-lethal subdue via real input. Every call reports witness `analysis` (or `dry_run=true` only analyzes, moving/pressing nothing). By default the player is positioned directly behind the NPC (keeping the actor's facing so the player looks at their back) and **Q is mashed `taps` times** because the first press only grabs the NPC into a chokehold and further Q presses complete the knockout. The taps are paced from the frame tick; poll `get_actor` after ~taps × interval + 1.5 s for `pacified: true`. With `teleport=false` it taps Q where you stand (walk up behind the target yourself first). |
| `list_items` | optional `query`, `max_distance` (m), `limit` (default 50) | List `ZHM5Item` entities with display title, repository item id, position, distance, and whether the item currently has an owner (held), nearest first. Guided Training had 43 items (weapons, tools, coins, glasses, extinguishers). |
| `list_actions` | optional `query`, `max_distance`, `limit` (default 50) | List interaction actions from `Globals::HM5ActionManager` (e.g. `opendoor`, `closedoor`, `use`) with default item name, target object entity id, position and distance. |
| `get_player_inventory` | none | Current player outfit (id/common name/title/kit id/charset/variation) and health. |

### Mission and contract tools

| Tool | Arguments | What it does |
| --- | --- | --- |
| `get_contract_info` | optional `include_contract_data` (default true), `max_depth` (default 6) | Read `ZContractsManager::m_contractContext`: scene resource, location id, contract id, enabled entrance id, startup disguise id, outfit token, objective/game-changer/module counts, agency pickup (smuggled items) stashpoint id and item count, flattened `Metadata.*` keys, plus the contract data both as the engine's JSON string (`contract_data_json`) and as parsed JSON (`contract_data`). For Guided Training the JSON contains `Data.Objectives` (e.g. `Kill` event + target `RepositoryId`), `MandatoryLoadout`, `RecommendedLoadout`, `Bricks`, `GameChangers`, `Metadata`. |
| `list_entrances` | optional `all_scenes` (default false), `limit` (default 100) | List mission entrance/start-location entries for the current scene (or all loaded maps) from `Globals::UIMapManager` map metadata: repository `id`, `WorldTransform`, `isDefaultSpawn`, `isPreferredSpawn`, etc. |
| `list_stashpoints` | optional `debug` (default false) | List map trackers whose icon id is `stashpoint` (smuggled-item pickup points / bins / lockers) with stashpoint repository id, entity id, position, lock/flags and content counts. `debug=true` adds a histogram of all tracker icon ids in the scene. Guided Training has no stashpoints (0 of 168 trackers). |

### Conventions and notes

- **Coordinates:** meters, Z is up. `yaw = 0` faces world `+X`; `yaw = 90` faces `+Y`; `pitch > 0` looks up; `roll > 0` tilts the top of the character toward its right.
- HITMAN character entities face along their local **-YAxis**; `get_player.forward` and rotation extraction account for this.
- **64-bit values:** `entity_id`, actor `id`, `movement_flags`, and `custom_flags` are emitted as **decimal strings** so JavaScript/JSON clients do not lose precision beyond 2^53. Actor lookups accept either strings or numbers for ids.
- **Execution model:** every tool call is queued to the game thread and drained in a frame update registered with `EUpdateMode::eUpdateAlways` (so calls work while paused). Each call waits up to 10 seconds; if it times out, the queued action is cancelled and will not run later. Held-key auto-release, automation jobs and the deferred subdue tap are ticked from the same frame update.
- **Menu/loading states:** `get_state` works early. Gameplay tools return structured `tool_error` responses if the player/scene is not available yet. `teleport_player`/`teleport_actor` require the mission loading stage to be `playing`.
- **Guided Training quirk:** the tutorial mission starts with briefing videos, help popups and scripted camera segments that can swallow injected input or freeze the player camera for a while. This is a tutorial-script artifact; use real missions for uninterrupted automation.
- **Cleanup on unload:** if the mod is unloaded from the SDK mod selector, the server thread is stopped, the frame callback is unregistered, pending automation is cancelled, held input is released, and time scale/pause are restored if they still match what the tools last set. An enabled invincibility flag is not automatically reverted.

---

## Build from source

The project is self-contained: it includes the needed ZHMModSDK 4.2.1 DevPkg headers/libraries under `DevPkg\` and `nlohmann/json` under `ThirdParty\`.

Requirements: Visual Studio 2022 (MSVC v143, C++23) and CMake 3.15+.

```powershell
cd C:\Users\SzSz\Documents\HitmanMCP
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release -- /m
```

Output: `build\Release\HitmanMCP.dll`.

Manual install (do **not** use the ZHMModSDK `install` target blindly because the SDK's own `zhmmodsdk_install` copies `ZHMModSDK.dll` too):

```powershell
Copy-Item .\build\Release\HitmanMCP.dll `
  "C:\Program Files (x86)\Steam\steamapps\common\HITMAN 3\Retail\mods\HitmanMCP.dll" -Force
```

The build uses the static MSVC runtime (`/MT`) to match `ZHMModSDK.dll`. `ThirdParty\directx\d3d12.h` forwards `<directx/d3d12.h>` (used by the SDK headers) to the Windows SDK `<d3d12.h>`. Extra system libraries linked: `user32`, `gdi32`, `windowscodecs`, `ole32`.

### Project layout

- `Src\McpServer.h/.cpp` — winsock2 HTTP server + MCP Streamable HTTP / JSON-RPC 2.0 implementation (`POST /mcp`, `GET /health`, `OPTIONS` CORS; stateless, JSON responses only). Appends `ExtraContent` blocks (inline images) after the text block and records every request into `RequestLog`.
- `Src\RequestLog.h/.cpp` — thread-safe ring buffer (500 entries) of handled HTTP/MCP requests (method, tool, arguments/result previews, status, duration, client) + global counters, used by the MCP Requests overlay.
- `Src\HitmanMCP.h/.cpp` — plugin lifecycle, settings (`enabled`, `host`, `port`, `request_window`), game-thread call queue, frame update and the ImGui UI: **MCP SERVER** status window + separate optional **MCP Requests** activity overlay.
- `Src\GameTools.h/.cpp` — core tool schemas/implementations (state, player, actors, camera, time, projection) and the plugin version string.
- `Src\InputTools.h/.cpp` — SendInput keyboard/mouse/wheel/text injection, foreground activation, input state, auto-release tick.
- `Src\ScreenTools.h/.cpp` — GDI client-area capture + WIC PNG/JPEG encoding, file save and inline MCP image content.
- `Src\Automation.h/.cpp` — asynchronous closed-loop `walk_to_xyz`/`walk_to`/`walk_path`/`aim_at`/`shoot`/`run_sequence` controllers: smooth per-frame camera turning (exponential approach + fractional count accumulation + lazy self-calibration), path following with lookahead, stuck handling, job status/cancel.
- `Src\Pathfinding.h/.cpp` — A* over the game's `SReasoningGrid` (reasoning-grid waypoint graph) with floor-aware nearest nodes, exact-target final leg, and grid-header recovery (quick bounded scan + non-blocking background scanner).
- `Src\ReflectionTools.h/.cpp` — entity/type reflection (`list_entities`, `get_entity`, `set_entity_property`, `signal_entity_pin`, `list_types`).
- `Src\GameplayTools.h/.cpp` — `list_outfits`, `set_disguise`, `kill_actor`, `revive_actor`, `subdue_actor`, `list_items`, `list_actions`, `get_player_inventory`.
- `Src\MissionTools.h/.cpp` — `get_contract_info`, `list_entrances`, `list_stashpoints`.
- `Src\ExtraTools.h/.cpp` — aggregates the extra modules' tool lists/calls and per-frame ticks.
- `Src\ToolArgs.h` — shared argument parsing helpers and `ToolArgs::Error`.
- `Src\Log.h/.cpp` — own log file at `Retail\mods\HitmanMCP.log`.
- `Dist\HitmanMCP.dll` — latest built DLL (also installed in the game).
- `Tools\mcp_client.mjs` — small Node CLI client (prints the text block; use a custom client to save inline images).
- `Tools\test_gameplay.mjs`, `Tools\test_rotation.mjs`, `Tools\test_live.mjs` — live in-game regression scripts used while testing.

---

## License

This project is distributed under the **GNU General Public License v3.0** (see `LICENSE`), because it builds against and bundles the ZHMModSDK 4.2.1 development package (`DevPkg/`, GPL-3.0, Copyright (C) Orfeas Zafeiris). `ThirdParty/nlohmann` (nlohmann/json) is MIT-licensed and bundled ImGui/fmt/implot binaries come from the ZHMModSDK DevPkg.

## HTTP details

- `POST /mcp` — JSON-RPC 2.0 MCP requests. Requests without `id` (notifications) return `202 Accepted` with an empty body. Successful calls return `200 application/json`.
- `GET /mcp` — `405 Method Not Allowed` (no SSE stream offered).
- `OPTIONS /mcp` (or any path) — `204` CORS preflight.
- `GET /health` — `200` JSON status.
- Request bodies must use `Content-Length`; chunked request bodies return `501`.

---

## Verification performed

Tested against HITMAN 3 `3.300.1.0` + installed ZHMModSDK `4.2.1` with Peacock running locally:

- Plugin loads at startup; MCP HTTP/JSON-RPC server covered by an automated harness; `/health` reports version `0.3.2`; `tools/list` reports 52 tools.
- Core tools: `get_state`, `get_player`, `get_camera`, `get_actors`, `get_actor`, `get_time_scale`, `set_time_scale`, `set_paused`, `set_player_invincible`, `teleport_player` (position, yaw/pitch/roll round-trip, restore), `teleport_actor`, `world_to_screen`, `screen_to_world`.
- Input/screen: `press_key enter` advanced the title screen and navigated menus; `mouse_button` selected the Guided Training tile and PLAY; `key_down/up w` moved the player (~2.5–2.8 m/s); `move_mouse dx=±50` changed camera yaw by ∓3.44° (≈0.0688°/count, +dx turns right, +dy looks down); `screenshot` returned PNG/JPEG metadata plus an inline `image` block and saved 2560x1440 captures.
- Automation: `walk_to` walked to a target straight ahead and also completed a 145° turn onto a target behind, reaching within ~0.2–0.35 m in ~1.3–1.6 s; `aim_at` aligned to an actor's head within tolerance in ~0.16 s; `shoot` fired a round at a point target with RMB aim; `run_sequence` executed a 7-step walk/wait/aim/key sequence in ~2.8 s; `cancel_action` cancelled a walk, released keys and stopped the player.
- Reflection: `list_types` (5409 types), `list_entities` (531 entities in Guided Training, now reporting concrete types like `ZHM5ItemCCWeapon`/`ZHM5Item`), `get_entity` by id (properties, interfaces, referenced spawner), `set_entity_property`/`signal_entity_pin` implemented.
- Gameplay: `list_outfits` (298 kits loaded); `set_disguise` no-op with the current suit and copying the Engineer outfit from Joseph Harding (player outfit changed, rendered in-game); `list_items` (43 items: Fire Extinguisher, Wrench, Coin, Crowbar, Hammer, Bartoli 75S, ICA19, ...); `list_actions` (156 actions: opendoor/closedoor/use); `kill_actor` killed Jordan Reeves (hp 0, dead) and `revive_actor` revived him; `get_player_inventory` reports outfit/health; `subdue_actor` teleports behind the target (verified) and taps Q after a delay (the Guided Training tutorial popups/camera interrupted full verification; an earlier manual teleport-behind + Q test showed the `[Q] SUBDUE` prompt and animation starting).
- Mission: `get_contract_info` returned the Guided Training contract (contract id, entrance id, objective count 1, metadata keys and the full 2141-char contract JSON including `Data.Objectives` Kill event with target `RepositoryId` and `MandatoryLoadout`); `list_entrances` returned the prologue entrance `d095f91d-...` for `_Scene_Mission_Polarbear_Module_002.entity`; `list_stashpoints` ran safely (0 stashpoints in Guided Training, 168 trackers).

### Pathfinding, smooth camera and stealth-intel verification (latest build)

- `nav_grid_info` reported the recovered Freeform Training grid: 1219 nodes, 6388 directed edges, spacing 2.25 m, 4 floor layers, bounds x[-42.7, 13.5] y[-45.7, 38.0] z[-0.44, 10.45], source `recovered_from_hitman_node` in ~19 ms.
- `plan_path` produced multi-floor routes (e.g. spawn → boarding stairs → main deck → target's upper-deck spot: 35 waypoints, 91.1 m), and `walk_to_xyz` walked spawn → plaza (15.4 m, 6 waypoints) in **3.1 s** with smooth continuous steering (camera yaw 60°→28°→1°→0°→71°) without teleporting. Live runs also climbed the boarding stairs (z 0.5 → 3.1+) and walked through the unlocked maintenance gate.
- Smooth camera: sampling `get_camera` every ~45 ms during `aim_at` showed continuous panning (e.g. yaw 56.9°→67.2°→84.4°→90.9° in ~240 ms; actor aim 71.4°→64.4°→44.2°→36.8°→35.5° in 327 ms) instead of step-and-settle jumps.
- Grid recovery robustness: a naive full-memory scan on the game thread once stalled the tool queue for minutes after mission load; the scanner was moved to a background `ReadProcessMemory` thread with bounded quick-scan and diagnostics, and recovery after restart was instant.
- Gameplay observations in Freeform Training (no teleport): picked up Lockpick + Coins from the spawn table with `[F]`, opened the locked staff gate with `[G]` → `[ENTER] Use` lockpick (gate auto-closes behind you; `[E]` reopens it), subdued Ewan Roberts (Engineer, isolated, nearest other actor 25 m) by walking behind him and mashing Q, and took his disguise with `[T]` (Mechanic/Engineer outfit). The Mechanic outfit is legal on the main party deck but **TRESPASSING on the upper-deck stairs**; the Yacht Crew outfit is the next target for upper-deck access. Non-real crowd actors do not count as witnesses; real AI actors do (knocking out a crew member in view of an 8 m-away crewman triggered body-found/COMBAT within ~25 s).

## Known limitations / next steps

- **Direct mission start / loadout selection is not implemented as a dedicated API yet.** Menus are driven by input injection; `get_contract_info`, `list_entrances` and `list_stashpoints` expose the active mission's context, entrance ids, agency-pickup selection and smuggled-item ids, but writing those fields before `ZLevelManager_StartGame` (to choose entrance/loadout programmatically) is left for future work.
- **Live objective/challenge progress is not exposed yet.** Contract definitions (objectives, targets by RepositoryId, mandatory loadout) come from `get_contract_info`'s contract data; objective state machines (`IContractObjective`) and challenges (`ZChallengesManager`) are not queried. `list_types` can be used to explore their runtime type names.
- **Player inventory is minimal:** `get_player_inventory` reports outfit and health only. Deep `ZCharacterSubcontrollerInventory` traversal crashed the game during testing (the `TCheatProtect` pocket-ammo array and subcontroller graph are not safe to read this way), so item give/equip and ammo readouts are not provided.
- **`subdue_actor` is input-driven and asynchronous.** It relies on the in-game `Q` prompt and repeated Q taps (first tap grabs, further taps knock out). If the NPC is alerted/moving, the prompt is blocked by geometry, or a popup interrupts the animation, it may need a retry. `ZActor_KillActor` with `EDamageEvent::eDE_Subdue` was tested and is lethal in this build (dead=true, pacified=false), so it is not used for non-lethal takedowns.
- **Witness analysis is distance-based**, not line-of-sight/facing aware: a "witness" inside `witness_radius` may be behind a wall, and an NPC just outside the radius or walking past can still spot the takedown or the body afterwards. `isolated: true` is a strong hint, not a guarantee — you may still need to watch patrols or hide the body.
- **Reasoning-grid pointer recovery:** if `Globals::ActiveGrid` is null (as observed on 3.300.1.0) the grid header is located from the player's grid node; the background scan may need a moment right after a scene load. Call `nav_grid_info` to see `available`, `grid_source` and scan diagnostics before relying on `walk_to_xyz`.
- **`list_stashpoints` icon ids:** in Guided Training, tracker icon strings read via the SDK's `ZGenericUIMapTrackerAspect` cast were partially garbled for some tracker types and no `stashpoint` icon existed, so stashpoint listing could not be confirmed in a mission that actually has smuggle points.
- **Hot reload:** do not unload/reload the plugin mid-mission via ModSelector (caused a stack-overflow crash in testing); restart the game to deploy a new DLL.
- Guided Training's tutorial videos/popups/scripted camera can swallow input and stall `walk_to`/`subdue` until dismissed (`enter`).
- `world_to_screen` does not account for UI overlays/vignettes; it uses the camera viewport and FOV.
- The server is single-connection-at-a-time (each client connection is handled synchronously on the server thread); concurrent clients queue behind each other.
