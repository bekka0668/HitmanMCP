# HitmanMCP

An in-game **MCP (Model Context Protocol) server** for [HITMAN 3](https://store.steampowered.com/app/1659040/) (World of Assassination, game build 3.300.1.0), built as a plugin for [ZHMModSDK](https://github.com/OrfeasZ/ZHMModSDK) 4.2.1.

It lets an AI agent observe and play the local single-player game: input injection, screenshots, stealth-aware nav-grid pathfinding (guards/enforcer vision cones occluded by line-of-sight raycasts, exact disguise-zone trespass areas, doors opened on the way), aiming/shooting, ammo/reload, item equipping, throwing throwables and remote-explosive detonation (`throw_item`), picking up items, taking disguises, dragging and hiding bodies (with auto-recovery), crouching/running, a prompt reader, subduing NPCs, live alerts + the exact HUD status line, live objectives, mission status with targets and a Silent Assassin rating (game HUD indicator + heuristic) + run report, richer area intel (trespass risk, witnesses, exposure), mission intel and more (66 tools) - plus built-in agent rules/playbook so it doesn't do dumb stuff.

> **Offline / single-player only.** The server binds to `127.0.0.1`. Do not use it to cheat on official online servers.

---
[Astra 6.3 beating freeroam training with silent assasin](https://youtu.be/kxa-nXvR2ag)
 
[showcase footage](https://www.youtube.com/watch?v=JcLBjqyvldw)
 
also avaible on [nexus mods](https://www.nexusmods.com/hitman3/mods/1768)

## Download & install

1. Install [ZHMModSDK 4.2.1](https://github.com/OrfeasZ/ZHMModSDK/releases) into your HITMAN 3 `Retail` folder (extract the release so `Retail\ZHMModSDK.dll` and `Retail\mods\` exist).
2. Download the [latest HitmanMCP release](https://github.com/bekka0668/HitmanMCP/releases/latest) and copy **`HitmanMCP.dll`** (and optionally `hitmanmcp.ini`) into:

   ```text
   ...\HITMAN 3\Retail\mods\
   ```

3. Make sure `...\HITMAN 3\Retail\mods.ini` contains a `[hitmanmcp]` section (the ZHMModSDK mod selector adds it when enabled; you can also add the line yourself):

   ```ini
   [hitmanmcp]
   ```

4. Start HITMAN 3. The mod loads with the other SDK mods and starts the MCP server automatically.

Optional settings in `Retail\mods\hitmanmcp.ini`:

```ini
[general]
host = 127.0.0.1
port = 8765
enabled = true
request_window = true
request_window_overlay = true
steal_focus = false
auto_holster_illegal = false
```

- `port` — change if `8765` is taken.
- `request_window` — show the in-game **MCP Requests** feed window (default `true`).
- `request_window_overlay` — keep that window as a dimmed overlay after closing the SDK overlay (default `true`).
- `steal_focus` — let input tools bring HITMAN to the front automatically (default `false`; tools return `not_foreground` instead, and the agent can call `focus_game`).
- `auto_holster_illegal` — opt-in (default `false`): when `true`, automatically holsters (taps `H`) an illegal item that is only being carried around while idle/walking. Off by default so your gun never gets put away by itself.

Log file: `Retail\mods\HitmanMCP.log`. A local [Peacock](https://thepeacockproject.org/) server or offline mode both work.

> Avoid hot-reloading the DLL mid-mission from the ModSelector (it can crash the game). Restart the game after replacing `HitmanMCP.dll`.

---

## Verify it works

```powershell
Invoke-WebRequest http://127.0.0.1:8765/health
```

Or use the bundled CLI client ([Node.js](https://nodejs.org/) 18+):

```powershell
node Tools/mcp_client.mjs list
node Tools/mcp_client.mjs call get_state
```

Health check: `GET http://127.0.0.1:8765/health` → `{"status":"ok","version":"0.11.1.1",...}`

---

## Connect an AI client

**Endpoint:** `http://127.0.0.1:8765/mcp` — Streamable HTTP, JSON responses only, stateless, **no authentication**. The game must be running for the server to exist.

> **Don't want to edit configs? Just ask your AI agent:**
>
> ```text
> Add the "hitman" MCP server to this client: http://127.0.0.1:8765/mcp (Streamable HTTP, no auth). Verify it connects.
> ```

### Claude Code ([docs](https://code.claude.com/docs/en/mcp))

```bash
claude mcp add --transport http hitman http://127.0.0.1:8765/mcp
# every project: add --scope user
```

Or `.mcp.json` in your project root:

```json
{
  "mcpServers": {
    "hitman": { "type": "http", "url": "http://127.0.0.1:8765/mcp" }
  }
}
```

### Codex CLI ([docs](https://developers.openai.com/codex/mcp))

```bash
codex mcp add hitman --url http://127.0.0.1:8765/mcp
```

Or `~/.codex/config.toml` (`%USERPROFILE%\.codex\config.toml` on Windows):

```toml
[mcp_servers.hitman]
url = "http://127.0.0.1:8765/mcp"
```

### OpenCode ([docs](https://opencode.ai/docs/mcp-servers/))

```bash
opencode mcp add hitman --url http://127.0.0.1:8765/mcp
```

Or `opencode.json` (OpenCode 2.x):

```json
{
  "$schema": "https://opencode.ai/config.json",
  "mcp": {
    "servers": {
      "hitman": { "type": "remote", "url": "http://127.0.0.1:8765/mcp", "oauth": false }
    }
  }
}
```

OpenCode 1.x: put `"hitman": { "type": "remote", "url": "...", "oauth": false, "enabled": true }` directly under `"mcp"` instead of `"mcp.servers"`.

### Antigravity ([docs](https://antigravity.google/docs/mcp))

```bash
agy mcp add hitman http://127.0.0.1:8765/mcp
```

Or edit `~/.gemini/config/mcp_config.json` (global; `%USERPROFILE%\.gemini\config\mcp_config.json` on Windows) / `.agents/mcp_config.json` (workspace) — Antigravity stores MCP configs under `.gemini`, not an `.agy` folder (`.agy` does not exist):

```json
{
  "mcpServers": {
    "hitman": { "serverUrl": "http://127.0.0.1:8765/mcp" }
  }
}
```

### Other clients

| Client | Config | Entry |
| --- | --- | --- |
| [Claude Desktop](https://www.npmjs.com/package/mcp-remote) | `claude_desktop_config.json` (`%APPDATA%\Claude\` on Windows) → `mcpServers` | `{ "command": "npx", "args": ["-y", "mcp-remote", "http://127.0.0.1:8765/mcp"] }` — cloud connectors cannot reach `localhost`, so bridge it with `mcp-remote` ([Node.js](https://nodejs.org/) 18+); restart Claude Desktop |
| [Cursor](https://docs.cursor.com/) | `~/.cursor/mcp.json` (global) or `.cursor/mcp.json` (project) → `mcpServers` | `{ "url": "http://127.0.0.1:8765/mcp" }` |
| [VS Code / GitHub Copilot](https://code.visualstudio.com/docs/agents/reference/mcp-configuration) | `~/.copilot/mcp-config.json` (or `$COPILOT_HOME/mcp-config.json` / workspace `.mcp.json`) → `mcpServers` | `{ "type": "http", "url": "http://127.0.0.1:8765/mcp", "tools": ["*"] }` — legacy `.vscode/mcp.json` uses root key `"servers"` with the same entry |
| [Windsurf / Devin](https://docs.windsurf.com/) | `mcp_config.json` → `mcpServers` | `{ "url": "http://127.0.0.1:8765/mcp" }` (older builds: `"serverUrl"`) |
| [Cline](https://docs.cline.bot/mcp/mcp-overview) | `cline_mcp_settings.json` → `mcpServers` | `{ "type": "streamableHttp", "url": "http://127.0.0.1:8765/mcp", "disabled": false, "autoApprove": [] }` |
| [Roo Code](https://docs.roocode.com/features/mcp/using-mcp-in-roo) | `mcp_settings.json` or `.roo/mcp.json` | `{ "type": "streamable-http", "url": "http://127.0.0.1:8765/mcp" }` |
| [Kilo Code](https://kilo.ai/docs/features/mcp/using-mcp-in-kilo-code) | `mcp_settings.json` | `{ "type": "streamable-http", "url": "http://127.0.0.1:8765/mcp" }` |
| [Continue](https://docs.continue.dev/customize/deep-dives/mcp) | `~/.continue/config.yaml` | `mcpServers: [{ name: hitman, type: streamable-http, url: http://127.0.0.1:8765/mcp }]` |

**Generic JSON** (most `mcpServers`-style clients):

```json
{
  "mcpServers": {
    "hitman": { "type": "http", "url": "http://127.0.0.1:8765/mcp" }
  }
}
```

If your client ignores it, check its dialect: `type` may need to be `"streamable-http"` / `"streamableHttp"` / `"remote"`, or omitted when the client infers HTTP from `url` (Cursor, Windsurf). Clients that only support stdio (Zed, older tools) can use `"command": "npx", "args": ["-y", "mcp-remote", "http://127.0.0.1:8765/mcp"]`.

**Troubleshooting**

- **Unreachable / offline** — game must be running with `[hitmanmcp]` enabled; check `http://127.0.0.1:8765/health` and `Retail\mods\HitmanMCP.log`.
- **"Game thread did not execute the tool call within 10 seconds"** — the game is loading a scene; wait and retry `get_state`. Long actions (`walk_to_xyz`, `aim_at`, `shoot`, `run_sequence`) return immediately — poll `get_action_status`.
- **OAuth / sign-in prompt** — not needed; disable OAuth for this server (OpenCode: `"oauth": false`).
- **No tools shown** — wrong config key/format for that client (see above) or server not running.

---

## Agent rules / playbook

The server ships rules so an AI agent plays sensibly instead of brute-forcing:

- Short rules are included automatically in the MCP `initialize` instructions.
- Full playbook: tool **`get_agent_guide`** (movement, stuck recovery, doors/popups, trespassing/outfits, witness checks, Silent Assassin do's and don'ts, focus safety).
- Agent Skill: copy [Skills/hitman/SKILL.md](Skills/hitman/SKILL.md) into your agent's skills folder (e.g. `.claude/skills/hitman/` or `~/.config/opencode/skills/hitman/`), or simply ask: "fetch the hitman skill from the HitmanMCP repo and use it".

## What the AI can do (66 tools)

| Group | Tools |
| --- | --- |
| Core | `get_state` (+ `include_saves`, `menu`, `playstyle`, `attempt`), `get_player`, `teleport_player`, `get_camera`, `get_actors`, `get_actor`, `teleport_actor`, `get_time_scale`, `set_time_scale`, `set_paused`, `set_player_invincible`, `set_playstyle` (`legit`/`standard`/`cheats`), `world_to_screen`, `screen_to_world`, `get_agent_guide` |
| Input & screen | `press_key`, `key_down`, `key_up`, `move_mouse`, `mouse_button`, `mouse_wheel`, `type_text`, `release_input`, `focus_game`, `get_input_state`, `screenshot` (resize/crop + `hide_overlay`) |
| Automation | `walk_to_xyz` (pathfinding, no teleport; stealth, doors, crouch, run, `stop_when` interaction-aware stop, avoids recently stuck waypoints), `plan_path`, `nav_grid_info`, `walk_to`, `walk_path`, `aim_at`, `follow_actor`, `shoot`, `throw_item` (equip throwable + aim stance + throw + verify, optional `detonate` for remote explosives), `equip_item`, `run_sequence`, `get_action_status`, `cancel_action` |
| Interaction | `get_interaction_prompt` (prompt reader: what is in reach + suggested key), `interact_with_current_prompt`, `pick_up_item` (walk + aim + `F` + focused-prompt verification), `take_disguise` (walk + `T` + verify outfit), `hide_body` (walk + `B` drag + walk to container + hold `G` dump + verify) |
| Reflection | `list_entities`, `get_entity`, `set_entity_property`, `signal_entity_pin`, `list_types` |
| Gameplay | `get_situation`, `get_mission_status`, `list_outfits`, `set_disguise`, `find_subdue_targets`, `get_area_intel`, `kill_actor`, `subdue_actor`, `revive_actor`, `list_items`, `list_actions`, `get_player_inventory` (held item, illegal flag, ammo), `reload`, `holster_item` |
| Mission | `get_contract_info`, `list_entrances`, `list_stashpoints` |

Quick tips for the agent:

- Call `get_agent_guide` at the start of a session.
- Call `get_state` first; once in a mission, `get_situation` gives one compact snapshot of scene/player, held item + ammo, live **alerts** (clear/trespassing/suspicious/compromised/searching/hunted, plus `alerts.hud_status` = the game's exact HUD status line: `state`, `text`, `text_key`, e.g. Clear / Searching / Hunting / Hostile Area), live **objectives** (in_progress/completed/failed), `trespass_memory`, `prompts.primary`, nearby actors/items and hints. Use `screenshot` / `get_camera` / `get_actors` when you need the scene itself. The HUD status line stays `Clear` while only the separate TRESPASSING banner is shown, so trust `alerts.trespassing` for that.
- **Mission status & Silent Assassin**: `get_mission_status` gives contract targets (`alive`/`unconscious`/`dead`, `targets_summary`, `all_down`), live objectives, alerts, a `rating` block (`clean_so_far` / `at_risk` / `silent_assassin_likely` / `silent_assassin_lost`) and the `run` report (non-target kills/knockouts with names, alerts seen, HUD states seen, elapsed time, `attempt_id`, `ledger_reset_reason`). The rating is authoritative when the game's own HUD Silent Assassin indicator is available (`rating_source: "game_hud_indicator"`, `rating.game_indicator.eligible` read from `ZHUDSilentAssassinOptionController`); otherwise a heuristic from the mod's per-mission ledger (`violations`: `non_target_killed`, `body_found`, `alarms_or_combat`, `spotted_or_compromised`; `warnings`: `searching_or_investigating_seen`, `noise_or_crime_noticed`). Knockouts are counted as knockouts, never kills; `searching` alone is only a warning. The ledger resets on mission start / save load / scene unload (watched every frame), not only when a tool is called. The official score is still shown on the results screen.
- **Area intel v2 + live dynamics**: `get_area_intel` also returns `trespass_risk` (live `trespassing_now`, exact-zone or learned source + node counts, status, `hud_status`), `witnesses` (nearest living actors within `witness_radius`, whether you are currently inside a guard/enforcer vision cone: `in_guard_cone`, `in_enforcer_cone`, `top_observer`; plus `active_observers`, `occluded_observers`, `approaching_enforcers`, `estimated_safe_window_seconds` and `safe_to` heuristic flags), and `suspicion` (live flags: `hitman_in_vision`, `npc_question`, `npc_exclamation`, `disguise_suspicious`, `disguise_compromised`). `get_situation.player.live` adds stance/crouch, movement, `dragging_body`, `current_job`; `alerts.attention` exposes live detection meters; nearby items report `in_reach`.
- Prefer `walk_to_xyz` over teleporting; it plans over the game's nav grid and works across floors/stairs. It is **stealth-aware by default** (`stealth=true`, `avoid_trespass=true`, `wait_if_exposed=true`): A* weights nav nodes inside living actors' vision cones (active enforcers highest, then guards, then civilians), avoids nav nodes restricted for your current outfit (exact disguise-zone rule evaluation when available, else learned), re-plans as actors move, and pauses briefly when the next stretch is watched. `plan_path` previews the route with a `stealth` report (`risk_level`, `exposed_waypoints`, `exposure_score`, `top_observer`, `known_restricted_nodes`, `trespass_source`, `blocked_by_trespass`). If no legal route exists, change disguise or pass `allow_trespass=true`; `stealth=false` gives the old shortest-distance route. Targets that are not on the walkable floor (items on counters/tables/planks) snap to the nearest reachable nav node on your side (`snapped_to_node: true`, then press F to pick up); stuck walks back up + sidestep and re-plan automatically.
- **Enforcers see through disguises**: `get_situation.nearby.living_enforcers_within_radius` / `nearest_enforcer`, `get_actors` (`is_enforcer` / `sees_through_disguise`) and `get_area_intel.enforcers_within_radius` tell you who recognizes you in the current outfit. Avoid them, wait them out, or take them out.
- **Exact trespass zones**: nav nodes are labelled for your current outfit with the game's own `ZTrespassingRuleEntity` / disguise-zone rule evaluation (`get_situation.trespass_memory`: `source: "exact_zones"`, `exact_legal_nodes` / `exact_restricted_nodes`, rebuilt when you change outfit; `plan_path`/`walk_to_xyz` report `stealth.trespass_source` / `trespass_exact`). The map is built with a small worker pool and cached on disk under `Retail\mods\HitmanMCP_cache` (and prefetched by `set_disguise`), so first-call delays are ~1 s once per scene/outfit and instant afterwards. Planning avoids restricted nodes and refuses targets inside them (`blocked_by_trespass`, including the blocking node coordinates and edge count); if the exact query is unavailable it falls back to nodes learned from the live `trespassing` flag. Targets inside a restricted zone need a suitable disguise or `allow_trespass=true`. `plan_path`/`walk_to_xyz` `stealth` reports include detour breakdown (`plain_path_length`, `detour_distance`, `detour_ratio`, `avoided_trespass_edges`, `avoided_stuck_nodes`) and warnings when the chosen route is a big detour; a walk that keeps getting stuck at the same waypoint remembers it and routes around it on re-plan.
- **Playstyle & interaction helpers**: `set_playstyle {mode: "legit"}` blocks cheat tools for the session (`teleport_*`, `kill_actor`, `revive_actor`, `set_disguise`, `set_player_invincible`, `subdue_actor {teleport:true}`, walk teleport fallback). `follow_actor` approaches/follows an NPC in a straight line; `interact_with_current_prompt` presses the suggested key for the current prompt candidate; `screenshot {hide_overlay:true}` hides the in-game Requests feed for the capture; `get_state {include_saves:true}` lists local save slots newest-first.
- **Line of sight**: vision cones are occluded by static world geometry via engine raycasts from each observer's eye to the nav node (`line_of_sight=true` by default, `stealth.los_raycasts` / `los_blocked`); `line_of_sight=false` turns the rays off. Still a planning aid, not a guarantee (crouch/noise/lighting and moving patrols are not modelled).
- **Doors in pathfinding**: `plan_path` lists `doors_on_route` (`door_count`); `walk_to_xyz` (`open_doors=true` default) turns to a blocking door, presses `E` (Open) and re-plans; if the door stays closed the failure explains that it is locked (`G` item panel -> lockpick -> `Enter`, or find the key). `crouch=true` toggles crouch (`C`); `run=true` holds Shift (never while dragging a body).
- **Interaction layer**: `get_interaction_prompt` (and `get_situation.prompts.primary`) tells the agent what it can interact with right now and the key (`e` open/close/use, `f` pick up, `t` disguise, `b` drag body, `g` dump/lockpick, `q` subdue); it is a heuristic, not the exact HUD focus (confirm with a screenshot when a key does nothing), but subactions whose cached usable condition is false are filtered out and stale `Unlock` prompts are suppressed when Open/Close exists. `pick_up_item`, `take_disguise` and `hide_body` are verified async jobs (walk -> aim -> key -> check the game state changed) and the legit no-teleport alternative to `set_disguise` / manual `F`/`T`/`B`/`G` key presses; `pick_up_item` verifies the focused pickup prompt belongs to the requested item before pressing `F` (`verify_prompt`, default true) and its walk stops as soon as the target prompt is in front (`stop_when=pickup_available`). `hide_body` auto-recovers if the body is dropped on the way (`drag_recoveries` in `get_action_status`): it walks back, re-drags and continues (up to 3 times), and dump verification reports `verified: dump_animation_seen` / `m_bBodyHidden` / `drag_ended_after_dump_hold`. `list_actions` exposes top-level `prompt`/`description`, positions for every locatable action, and with `include_subactions=true` the action manager prompts, types, positions and condition entities.
- Automation tools start a job and return immediately - poll `get_action_status` until `done` or `failed`. `equip_item` (equip an inventory item by name, or `firearm: true` for any gun) is also async.
- Before sneaking/subduing, check `get_area_intel` (outfits) and `find_subdue_targets` / `subdue_actor` with `dry_run: true` (witnesses).
- `get_player_inventory` / `get_situation` show the item in hand, whether it is an **illegal item** (red HUD badge) or a **firearm**, and live gun ammo (`in_magazine`, `magazine_capacity`, `in_pocket`). Items are never holstered automatically by default (`auto_holster_illegal = false`); use `holster_item` (H) at any time to put one away, or opt in with `auto_holster_illegal = true`.
- `shoot` gets the gun out automatically when it is holstered, aims and fires, and auto-reloads when the magazine runs empty if reserve ammo exists; if the gun is completely empty it fails before firing or stops early with `ammo_empty: true`. `reload` presses R manually. Right-click alone only zooms while holstered. The agent is told it may draw and shoot on its own judgment, e.g. when caught/compromised or when shooting is faster than subduing someone or killing the target.
- **Throwables & remote explosives**: `throw_item {query?, x/y/z or actor_id|actor_name (+ part)?, detonate?, detonate_delay_ms?}` is an async job that equips the requested throwable (Remote Explosive, Flash Grenade, Coin, ...), holds right mouse to enter HITMAN's throw-aim stance (the trajectory arc; a plain left click does nothing), aims at the optional target, left-clicks to throw, releases RMB and verifies the item left the hand (`thrown`, `verified`, `held_item_after`, `thrown_item_world` position/distance). After throwing a Remote Explosive the game puts an `Explosive Detonator` in hand (`detonator_ready`); with `detonate: true` the job waits `detonate_delay_ms` (default 1200 ms), left-clicks the detonator and verifies it was consumed (`detonated: true`, `detonate_verified: "detonator_consumed"`). Firearms are refused (`shoot` is firearms-only). `held_item.id` now resolves to the real scene entity id, matching `list_items`.

Full tool docs are built into the MCP `tools/list` descriptions and available in the [release notes](https://github.com/bekka0668/HitmanMCP/releases).

---

## In-game windows

Open the ZHMModSDK overlay (default `~`, or `F1`/`F2` depending on your setup) to see the top bar:

- **MCP SERVER** — server status, endpoint, counters, settings.
- **MCP Requests** — a separate live feed of every request the AI sends (time, OK/ERR, tool, duration, arguments, result). Click a row to expand details; controls for Clear, Pause, Auto-scroll, Hide health/CORS and Filter. When you close the SDK overlay, this window stays on screen dimmed/transparent (like FreeCam's controls window) until you reopen the SDK overlay. Disable with `request_window = false` / `request_window_overlay = false` in `hitmanmcp.ini`.

---

## Build from source

Requirements: Visual Studio 2022 (MSVC v143, C++23), CMake, and the bundled ZHMModSDK 4.2.1 DevPkg (already in `DevPkg\`).

```powershell
cd HitmanMCP
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release -- /m
```

Output: `build\Release\HitmanMCP.dll` (also copied to `Dist\HitmanMCP.dll` in releases). Copy it into `...\HITMAN 3\Retail\mods\`.

Source layout: `Src\` (plugin, server, tools, pathfinding, request log), `Tools\` (Node CLI client + tests), `DevPkg\` (ZHMModSDK 4.2.1 headers/libs), `ThirdParty\` (nlohmann/json, directx shim).

---

## License

[GPL-3.0](LICENSE) — this project links against and bundles the [ZHMModSDK](https://github.com/OrfeasZ/ZHMModSDK) development package (GPL-3.0, Copyright (C) Orfeas Zafeiris). `ThirdParty/nlohmann` (nlohmann/json) is MIT-licensed.
