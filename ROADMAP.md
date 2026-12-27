# HitmanMCP Roadmap

Working notes for what to add or improve next. Current release: **v0.11.0** (62 tools) - mission-aware stealth (targets, Silent Assassin heuristic, run report, richer area intel) on top of the stable v0.8-v0.10.1 scope.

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

## v0.9 - "Stealth-aware navigation" (shipped in 0.9.0)

Shipped in 0.9.0:
- **Enforcer awareness** - `is_enforcer` / `sees_through_disguise` in `get_situation.nearby`, `get_actors` (plus potential/dynamic flags), `get_area_intel`; warning hints and playbook rules.
- **Stealth-aware A*** - risk-weighted nav-grid routing around living actors' horizontal vision cones (enforcers 18 m/120 deg weight 12, guards 16 m/110 deg weight 6, civilians 9 m/90 deg weight 2.5, 1.5 m proximity bubble). `stealth`, `wait_if_exposed` (pause up to 5 s when the next stretch is watched), dynamic re-planning every ~0.8 s with hysteresis.
- **Learned trespass avoidance** - nav nodes are labelled legal/restricted per outfit from the live `trespassing` flag in `get_situation` and while walking; `avoid_trespass=true` (default) blocks entering known restricted nodes and fails with `blocked_by_trespass` when no legal route exists; walking into a new restricted area stops immediately with a `Trespassing detected` error and records the nodes.
- `plan_path` / `walk_to_xyz` return a `stealth` report (`risk_level`, `exposed_waypoints`, `exposure_score`, `top_observer`, `known_restricted_nodes`, `blocked_by_trespass`, `waited_for_clear_ms`, `replans`, warnings).

## v0.10 - "Interaction layer" (shipped in 0.10.0)

Shipped in 0.10.0 (finishes the v0.9 interaction scope; 61 tools):
- **Prompt reader** - `get_interaction_prompt` and `get_situation.prompts.primary`: nearby interaction candidates with the suggested key (`e` open/close/use/closet, `f` pick up, `t` take disguise, `b` drag body, `g` dump body or lockpick, `q` subdue), built from `ZHM5ActionManager` actions/subactions + unowned items + nearby actors. `list_actions` gained `include_subactions` (prompt text, input action name, action-type flags, context/object positions).
- **`pick_up_item`** - async job: stealth-aware walk to the item, aim at it, press `F`, verify the item is owned/in hand.
- **`take_disguise`** - async job: legit no-teleport disguise from a subdued/dead NPC: walk to ~0.85 m, aim, press `T`, verify the outfit key changed; rejects conscious actors / no disguise left.
- **`hide_body`** - async job: walk to the body, aim + `B` drag (verified), walk to the nearest registered dump container (or explicit coordinates), aim at the container, hold `G` (~1 s, `[G] DUMP`) and verify `hidden: true`.
- **Doors in pathfinding** - `plan_path` reports `doors_on_route`; `walk_to_xyz` turns to a blocking door, presses `E` (Open), re-plans (cooldown prevents closing an already-open door); locked doors fail with the lockpick hint (`G` -> lockpick -> `Enter`).
- **Run / crouch** - `walk_to_xyz` accepts `crouch=true` (toggles `C`, result `crouched`) and `run=true` (Shift); never runs while dragging a body.
- **Line-of-sight raycasts** - `ZCollisionManager::RayCastClosestHit` from each observer's eye to the nav node occludes vision cones with static geometry (`line_of_sight=true` default, `stealth.los_raycasts` / `los_blocked`).

## v0.10.1 - "Stable ground" (shipped in 0.10.1)

Finishes the remaining v0.9 / v0.10 items (61 tools, same tool list):
- **Exact `ZTrespassingRuleEntity` zone evaluation** - nav nodes are labelled for the current outfit by the game's own disguise-zone rule query (the same `ZTrespassingRuleEntity` evaluation the HUD trespass warning uses). `get_situation.trespass_memory` reports `source: "exact_zones"`, `exact_legal_nodes` / `exact_restricted_nodes`, `exact_available` / `exact_used`; `plan_path` / `walk_to_xyz` report `stealth.trespass_source` / `trespass_exact`. The map is rebuilt when the outfit changes (verified on Freeform Training: Training Suit 266 legal / 953 restricted, Yacht Crew 1190 / 29, Yacht Security 1219 / 0). Learned nodes from the live flag stay as fallback when the native query is unavailable.
- **Body-drag auto-recovery** - `hide_body` watches the dragged body while walking to the dump container; if the drag is lost (door, bump, stray `B`), it notices within ~0.5 s, increments `drag_recoveries` and splices walk-back-to-body + `drag_body` (+ walk-to-container at the dump step) in front of the current step, up to 3 recoveries, then finishes the dump. Dump verification reports `verified: dump_animation_seen` (the game's being-dumped flag was observed) / `m_bBodyHidden` / `drag_ended_after_dump_hold` (on 3.300.1.0 `m_bBodyHidden` is not raised after a closet dump).
- **Exact HUD alert/status text** - `get_situation.alerts.hud_status` reads the game's live HUD status-line state (`ZAIStateToHUDMessageConverter`, background scan, state int 1-22 -> `EGAME_TEXT_SL_*` key + text: Clear, Spotted, Searching, Hunting, Hostile Area, Body Found, ...). Hints use it for HUNTED/SEARCHING/COMPROMISED/HOSTILE AREA wording. Caveat: the TRESPASSING banner is a separate HUD element; the status line can read `Clear` while `alerts.trespassing` is true, so trespassing still comes from the live flag / exact zones.
- **HUD-exact prompt focus** - still a heuristic: the prompt reader (action manager + items + actors) is not the exact on-screen focus; the HUD prompt display controller's arrays are not the live source (data is pushed straight to Scaleform), and VAULT/CLIMB-like movement prompts are not in the list. Confirm with a screenshot when a key does nothing.

## v0.11 - "Mission-aware stealth" (shipped in 0.11.0)

Shipped in 0.11.0 (62 tools):
- **`get_mission_status`** - sync mission snapshot: `targets` (contract targets: `alive` / `unconscious` / `dead`; "was a target" is sticky because the game clears the target flag on death) + `targets_summary` (`total`, `alive`, `unconscious`, `dead`, `all_down`), live `objectives`, `alerts` (incl. exact `hud_status`), `rating` and `run`.
- **Silent Assassin heuristic** - `rating` = `clean_so_far` / `at_risk` / `silent_assassin_likely` / `silent_assassin_lost` with `violations` (`non_target_killed`, `body_found`, `alarms_or_combat`, `spotted_or_compromised`) and `warnings` (`noise_or_crime_noticed`). Built from a lightweight per-mission ledger (actor alive -> dead/pacified transitions, alert flags, exact HUD states seen), fed by every `get_situation` / `get_area_intel` / `get_mission_status` call and reset when the mission scene (re)loads. The game's own rating / SA violation readout is still not read - the rating is a heuristic.
- **Run report** - `run` in `get_mission_status`: `elapsed_ms`, `observations`, objectives, targets, `non_target_kills` / `non_target_knockouts` (+ names), `targets_killed_names` / `targets_pacified_names`, `bodies_found_seen`, `alerts_seen` (trespassing / spotted / suspicious / compromised / searching / hunted / combat), `max_alert`, `hud_states_seen`, `rating`.
- **Richer `get_area_intel`** - `trespass_risk` (live `trespassing_now`, exact/learned source + node counts, status, `hud_status`), `witnesses` (`witness_radius`, nearest living actors, `you_are_in_vision_cone`, `in_guard_cone`, `in_enforcer_cone`, `top_observer`, `exposure_risk`) and `suspicion` (live flags: `hitman_in_vision`, `npc_question`, `npc_exclamation`, `disguise_suspicious`, `disguise_compromised`; per-actor suspicion is not exposed by the SDK, so "who" is approximated by the witness/enforcer list + exposure).
- **Not done** - the optional **agent journal** (MCP resource) and the real game-side rating / SA violation readout (still heuristic).

## Known bugs (fix first)

### BUG-1 (v0.11.0 regression, high) - subduing an NPC is reported as a kill -> false `silent_assassin_lost`

Reported live on Freeform Training after subduing + hiding Ewan Roberts (non-lethal knockout, no neck snap):
`get_mission_status` returned `rating: "silent_assassin_lost"`, `violations: ["non_target_killed"]`, `non_target_kills: 1` (Ewan Roberts), `non_target_knockouts: 0`.
Evidence it is a false positive:
- Ewan's actor record after the subdue: `alive: false, dead: true, pacified: true, hp: 100`.
- The HUD still offered `Q SNAP NECK` (that prompt only appears on an **unconscious** NPC; a corpse only offers Drag) and no neck snap was triggered.

Root cause (`Src/GameplayTools.cpp`, `ObserveMissionRun` mission ledger):
```cpp
const int s_Status = !s_A.m_Alive ? 2 : (s_A.m_Actor->IsPacified() ? 1 : 0); // pacified actors also have IsAlive() == false!
```
For a subdued/unconscious actor `ZActor::IsAlive()` returns **false** too (and `IsDead()` is true while `IsPacified()` is true), so the ledger records `alive -> dead` instead of `alive -> pacified` and counts a `non_target_killed` violation.
Same misclassification in `ToolGetMissionStatus` target status: `s_DeadNow = !s_A.m_Alive; s_PacifiedNow = s_A.m_Alive && IsPacified();` -> an unconscious target is reported as `status: "dead"`.

Fix:
- Classify **pacified first**: `IsPacified() -> 1 (unconscious/knockout)`, else `!m_Alive -> 2 (dead)`, else `0 (alive)`.
- Apply in `ObserveMissionRun` (actor loop) and in the `ToolGetMissionStatus` targets loop (active actors + ledger fallback); audit any other `!m_Alive => dead` assumption (e.g. target status strings).
- Expected after fix: subdue -> `non_target_knockouts: 1`, `non_target_kills: 0`, no `non_target_killed` violation; hiding the body afterwards (no body found) keeps the rating clean; `kill_actor` still counts as a kill.
- Regression test to add: `subdue_actor` a non-target, call `get_mission_status` -> `non_target_kills: 0`, `non_target_knockouts: 1`, `violations: []`; then `kill_actor` another non-target -> `non_target_kills: 1`, `violations: ["non_target_killed"]`.

## Next up (v0.12 candidates)

- **Real rating / SA violation RE** - locate the game's rating / violation tracking in memory so `get_mission_status.rating` is exact instead of heuristic.
- **Agent journal** (optional MCP resource) - remember discovered items, disguises, routes and landmarks across a session.
- **Prompt focus RE** - exact HUD prompt text (still heuristic; see v0.10.1 notes).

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

1. ~~v0.8~~ (shipped), ~~v0.9 stealth~~ (shipped), ~~v0.10 interaction layer~~ (shipped), ~~v0.10.1 stable ground~~ (shipped), ~~v0.11 mission-aware stealth~~ (shipped).
2. Next: quality work that is cheap and visible - in-repo test scenarios, online guard, diagnostics.
3. Then the v0.12 candidates: real rating/SA violation RE, agent journal, prompt focus RE.
