# HitmanMCP Roadmap

Working notes for what to add or improve next. Current release: **v0.8.0** (57 tools) - ships the v0.8 scope below.

Focus for the next versions is **reliability and awareness**, not adding more raw tools.

## Effort labels

- **Small** - contained change, existing code paths and data are enough.
- **Medium** - a few focused work sessions; some new plumbing or in-game UI automation.
- **Large** - multi-session feature with meaningful design or testing work.
- **+ RE** - includes a reverse-engineering spike first. The SDK headers do not expose the needed field/state, so the value has to be located in game memory (IDA/x64dbg + runtime inspection) and verified across restarts and scenes. RE work is more likely to break on game updates. If RE turns out too brittle, fall back to a screenshot-derived or partial readout.

## v0.8 - "The agent stops guessing" (shipped in 0.8.0)

| Feature | What it solves | Effort |
| --- | --- | --- |
| **Ammo & reload** - ammo in `get_player_inventory`/`get_weapon`, `reload` tool, `shoot` auto-reloads and reports empty | Known limitation: the gun can be empty and the agent only finds out from the HUD or failed shots | Small-Medium |
| **`equip_item`** - equip an item by name/type instead of `Tab` -> `Right` -> `Enter`; `shoot` uses it when possible | Inventory cycling is slow and can end on the wrong slot | Medium |
| **`get_situation`** - one compact call: player, outfit, health, held item, ammo, alert state, objectives, nearby real actors/items, optional screenshot | The agent currently needs several calls (`get_state`, `get_player`, `get_player_inventory`, `get_actors`, `screenshot`) for every decision | Medium |
| **Live HUD state** - trespassing, searching, compromised, hunted, combat; objective completion; mission rating / SA violations | The agent currently reads the HUD from screenshots; there is no live objective-state readout yet | Medium + RE |
| **Better job results** - failures include position, step, reason and hint; verify pickup/holster/draw after acting | Makes failures recoverable instead of leaving the agent confused | Small |

Shipped in 0.8.0: `get_situation` (live `alerts` derived from AI flags/counters, live `objectives` via `ZContractObjective` vtable, nearby actors/items, hints), ammo in inventory + `reload` + `shoot` auto-reload and verified rounds fired, `equip_item` by name/firearm, and firearm detection fixed to `IFirearm` only (Fiber Wire is not a gun). Still not done: exact HUD alert text (the SDK tension/attention floats are stale on 3.300.1.0; `alerts.status` is a heuristic) and mission rating / SA violation tracking.

## v0.9 - "Interactions without key-sequence gymnastics"

- **Doors in pathfinding** - detect doors on the route, open unlocked ones automatically, report locked/blocked doors with the prompt to use.
- **`pick_up_item`** - walk to a reachable spot, face the item, press `F`, verify it was picked up.
- **`take_disguise` / `hide_body`** - proper context actions for `T` and body dragging instead of manual key presses.
- **Smarter walking** - dynamic replanning around NPCs/cars, optional run/crouch, smoother entry into the final approach point.
- **Prompt reader** - expose the current on-screen interaction prompt so the agent knows whether to press `E`, `F`, `G`, `X`, etc.

Targets the failure loops seen in demos: getting stuck, counter pickups, closed doors, and interacting with the right thing.

## v0.10 - "Mission-aware stealth"

- **`get_mission_status`** - live objectives, target alive/pacified/dead, bodies found, alarms, rating status (depends on the HUD-state RE above).
- **Richer `get_area_intel`** - live trespass risk, nearby witnesses, who is currently suspicious of you.
- **Run report** - end-of-mission summary: objectives, time, alerts, kills/non-target kills.
- **Agent journal** (optional MCP resource) - remember discovered items, disguises, routes and landmarks across a session.

## Quality / release work (can run alongside)

- **Test scenarios** - scripted regression runs on Freeform Training: spawn, snapshot, walk to counter item, pick up, equip, shoot, reload, holster. Run before each release.
- **Tool profiles** - e.g. `observe` (read-only), `standard`, `cheats`; makes "no teleport / no `kill_actor`" runs enforceable rather than just advice.
- **Online guard** - disable the server or refuse control when the game is in an official online session; keep offline/Peacock working. Good for Nexus trust.
- **Diagnostics** - `/diagnostics` or `get_diagnostics`: mod version, game build, grid status, settings, loaded scene, last error.
- **Installer / health checks** - verify ZHMModSDK version, `mods.ini` entry and DLL placement for users.
- **Request window polish** - save/export the request feed as JSONL so demos and transcripts are easy to share.

## Not doing (for now)

- More raw tools for their own sake - it increases agent context and confusion.
- Map-specific hardcoded routes or scripted bots - goes against the "agent decides through MCP" idea.
- Anything that touches online play.

## Recommended order

1. **v0.8 first**: ammo/reload, `equip_item`, `get_situation`, live alert/objective state, better action verification.
2. Then **v0.9** interaction and door handling.
3. Then **v0.10** mission-aware stealth.

Most contained starting points: **ammo/reload** and **`equip_item`**.
