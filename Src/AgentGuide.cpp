#include "AgentGuide.h"

#include <string>

namespace {
    const char* c_Instructions = R"TEXT(HitmanMCP lets you observe and play HITMAN 3 (offline single-player only). Start with get_state; if player_present is false, wait or ask the user. Once in a mission call get_situation for a compact snapshot: live alerts (clear/trespassing/searching/hunted... plus alerts.hud_status = the game's exact HUD status line text, e.g. Clear/Searching/Hunting/Hostile Area), live objectives (completed/failed/in_progress), held item + ammo, nearby actors/items and hints; take a screenshot when you need to see the scene. get_mission_status adds contract targets (alive/unconscious/dead), a Silent Assassin rating heuristic (violations: non_target_killed, body_found, alarms_or_combat, spotted_or_compromised) and the run report (non-target kills/knockouts, alerts seen, HUD states, elapsed time); get_area_intel adds trespass_risk, witnesses (within witness_radius, whether you are in a vision cone) and suspicion flags. Call get_agent_guide for the full playbook. To look at something use aim_at {x,y,z} or aim_at {actor_name|actor_id, part} instead of computing mouse deltas yourself. subdue_actor does not teleport by default (stand behind the NPC first; teleport=true is an explicit cheat). Prefer walk_to_xyz (pathfinding, no teleport) over teleporting; it is stealth-aware by default (stealth=true): it routes around actor vision cones, avoids nav nodes restricted for your current outfit (avoid_trespass=true; labelled with the game's own disguise-zone/trespassing-rule evaluation - trespass_source exact_zones - when available, else learned from the live trespassing flag), replans as actors move, and waits briefly if the next stretch is watched. Use plan_path first to preview risk_level/exposed_waypoints/known_restricted_nodes/trespass_source (it also lists doors_on_route); vision cones are occluded by walls/crates via raycasts by default (line_of_sight=true). Set allow_trespass=true only if you accept crossing a restricted area. walk_to_xyz also accepts crouch=true, run=true and open_doors=true (default: turns to a blocking door, presses E, re-plans; reports locked doors with the unlock hint). Interaction tools (async job: poll get_action_status): pick_up_item {item_id|query} walks, aims, presses F and verifies the pickup; take_disguise {actor_id|actor_name} walks to a subdued/dead NPC, presses T and verifies the outfit change; hide_body {actor_id|actor_name} drags the body (B) to the nearest dump container, HOLDS G (dump) and verifies it is hidden (if the body gets dropped on the way it auto-recovers: walk back, drag again, continue - watch drag_recoveries in get_action_status). get_interaction_prompt (sync) lists nearby interactions and suggested keys (e=open/close/use, f=pick up, t=disguise, b=drag, g=dump/lockpick); get_situation.prompts.primary gives the top one. If walk_to_xyz fails with a trespassing or blocked_by_trespass error: change into an outfit legal there (get_area_intel / list_outfits), or allow_trespass=true if the user is fine with it. Active enforcers (get_situation nearby is_enforcer / nearest_enforcer) can see through your current disguise: keep out of their sight, wait them out, or take them out. walk_to_xyz/walk_to/walk_path/aim_at/shoot/run_sequence/equip_item start an async job, so poll get_action_status until it is done or failed and never start another action while one runs. If you get stuck: cancel_action, take a screenshot, replan (doors: E opens, G then Enter uses the lockpick, X vaults; press Enter to dismiss paused popups). Leave restricted areas or change into a matching disguise; never fire into crowds or kill non-targets unless you decide to go loud; check witnesses with find_subdue_targets or subdue_actor dry_run before knocking anyone out. Holster illegal items (holster_item or H) yourself when not needed - don't walk around holding them; auto-holster is OFF by default, so the mod will NOT put the gun away for you. Use equip_item to take out a specific item/gun by name. shoot automatically draws a holstered gun, aims and fires, and auto-reloads when the magazine runs empty; check ammo from get_situation/get_player_inventory, call reload (R) when needed, and remember a completely empty gun cannot fire. You may decide on your own to get the gun and shoot when it is the better/faster option: if you are caught/compromised/attacked (alerts.status searching/hunted) or when shooting is faster than subduing someone for a disguise or killing the target (when no Silent Assassin rule forbids it). If a tool returns not_foreground, the mod will not steal focus by default: call focus_game only when the user is okay with the game coming to the front. All tools run on the game thread and can time out while a scene is loading; wait and retry. Keep list/contract output small with filters and limits.)TEXT";

    const char* c_FullGuidePart1 = R"TEXT(# HitmanMCP - Agent Playbook

You are operating HITMAN 3 (offline / single-player only) through the HitmanMCP MCP server.
Never use these tools on official online servers.

## Golden rules

1. Call `get_state` first. Only act when `player_present` is true and gameplay is active (`stage_name` = `playing`). If the player is missing, wait a few seconds and check again, or ask the user - do not blindly press keys in menus or during loading. Once in a mission, call `get_situation` at the start and after anything important: it combines scene/player/held item + ammo, live `alerts`, live `objectives`, nearby actors/items and short hints in one compact call.
2. One async action at a time. `walk_to_xyz`, `walk_to`, `walk_path`, `aim_at`, `shoot`, `run_sequence`, `equip_item` return a job immediately; poll `get_action_status` until `state` is `done`, `failed` or `cancelled`. Starting a new action cancels the running one. Use `cancel_action` to stop. (`reload`, `holster_item`, `press_key`, `list_*`, `get_situation` are synchronous.)
3. Read errors and adapt. Do not repeat a failing call unchanged. If a call returns a game-thread timeout, the scene is loading or stalled: wait, call `get_state`, retry once.
4. Verify with live data (`get_situation`, `get_player`, `get_camera`, `get_actors`, `screenshot`) instead of assuming. Actor/entity ids can change between scenes; re-query them.
5. Prefer normal gameplay over cheats. `teleport_player`, `teleport_actor`, `kill_actor` and `set_disguise` are shortcuts - do not use them when the user asks for a legit/no-teleport run (e.g. Silent Assassin).

## Moving around

- `walk_to_xyz {x, y, z}` is the preferred movement tool: A* pathfinding on the game nav grid, handles obstacles, stairs and floors, never teleports. `z` selects the floor (decks differ by ~3 m); take z from `get_actors` / `list_items` / `get_player`. Result reports `snapped_to_node` if the spot was not walkable.
  - Items lying on a counter, table or plank (e.g. the items at the start of Freeform Training) are NOT on the walkable floor: pass the item's x/y/z from `list_items` and the walk stops at the nearest reachable grid node on your side (result `snapped_to_node: true`, `snap_reason`, `distance_to_requested_xy`, `hint`) - you are then usually in pickup range, so just press `F` (or check `screenshot` for the prompt). Do NOT pass a floor z with the item's x/y hoping to climb onto the counter; and never keep retrying the same target unchanged.
  - If the walk gets stuck it detects no movement / no progress, backs up + sidesteps once, re-plans the path from the new position and retries up to 4 times; then it fails with your position and the blocking waypoint.
- **Stealth-aware routing is ON by default** for `walk_to_xyz` / `plan_path` (`stealth=true`, `avoid_trespass=true`, `wait_if_exposed=true`; disable with `stealth=false`, `avoid_trespass=false` or `allow_trespass=true`, `wait_if_exposed=false`):
  - **Observer model**: living actors project horizontal vision cones - active **enforcers** (who see through your current disguise) 18 m / 120 deg, guards/security 16 m / 110 deg, civilians 9 m / 90 deg; A* multiplies node cost by `1 + risk` (weights 12 / 6 / 2.5, plus a 1.5 m proximity bubble). Routes detour through cover and edges of rooms instead of walking through cones. `plan_path` returns a `stealth` report: `risk_level` (none/low/medium/high), `exposed_waypoints`, `exposure_score`, `max_node_risk`, `top_observer`, `known_restricted_nodes`, `blocked_by_trespass`, `warnings`.
  - **Enforcers**: `get_situation.nearby.living_enforcers_within_radius` / `nearest_enforcer` and each actor's `is_enforcer` / `sees_through_disguise` tell you who can see through the current outfit. `get_actors` also reports `is_enforcer`/`sees_through_disguise`, `is_potential_enforcer`, `is_dynamic_enforcer`. Avoid them, wait until they look away/pass, or take them out before relying on the disguise.
  - **Trespassing areas (exact zone evaluation)**: on HITMAN 3 3.300.1.0 the mod labels every nav node for your **current outfit** with the game's own `ZTrespassingRuleEntity` / disguise-zone rule query (`sub_140605C50(ctx, pos)` against the live profession set, the same rules the HUD trespass warning uses). `get_situation.trespass_memory` reports `exact_available`, `exact_used`, `exact_legal_nodes` / `exact_restricted_nodes` and `source` (`exact_zones` or `learned`); `plan_path`/`walk_to_xyz` results report `stealth.trespass_source` / `trespass_exact` and the same node counts. The map is rebuilt automatically when your outfit changes (e.g. Yacht Crew unlocks crew areas a Training Suit cannot enter). `plan_path`/`walk_to_xyz` refuse to enter restricted nodes for the current outfit; if that leaves no route they fail with `blocked_by_trespass` and tell you to change disguise or pass `allow_trespass=true`. If the exact query is unavailable (different game build), the mod falls back to **learned** nodes from the live `trespassing` flag (every `get_situation` call and every ~0.8 s while walking; `known_legal_nodes` / `known_restricted_nodes`), and a walk crossing into a not-yet-known restricted area stops immediately with a `Trespassing detected` error and remembers the nearby nodes. Preview with `plan_path` and watch `get_situation.alerts.trespassing`.
  - **Dynamic behaviour**: while walking, the route is re-planned every ~0.8 s as actors move (with hysteresis so it does not oscillate), and if the next stretch is inside a guard/enforcer cone while your current spot is safe it pauses up to 5 s for the patrol to pass (`stealth.waited_for_clear_ms`, `wait_events`, `replans` in the result). If no fully safe route exists the least-exposed route is used and the report says so (`risk_level` high, `top_observer`).
  - **Line of sight**: by default (`line_of_sight=true`) the vision cones are occluded by static world geometry: an engine raycast goes from the observer's eye to the nav node and walls, crates, closed doors, cars or floors in between block the sight. `stealth.los_raycasts` / `los_blocked` report how many rays were fired/blocked. `line_of_sight=false` disables the raycasts (cones see through walls).
  - This is a best-effort model, **not a guarantee of never being spotted**: it does not model crouch/noise/lighting/gaze and actors move. Use screenshots, `get_situation.alerts`, and the run results together.
- `plan_path {x, y, z, stealth?, avoid_trespass?, allow_trespass?, line_of_sight?}` previews the route and its stealth/exposure report; it also returns `doors_on_route` (opendoor actions within ~1.8 m of the path, with `position`, `distance_to_path_m`, `has_unlock_prompt`) and `door_count`. `nav_grid_info` shows grid status. If the grid is still being located after a load, retry shortly.
- **Doors in pathfinding**: `walk_to_xyz` has `open_doors=true` by default. When the walk gets blocked near a door action it turns to the door, presses `E` (Open) and re-plans from there. If the door still blocks after a couple of tries the walk fails with a LOCKED-door hint naming the door position: if the prompt shows `Unlock`, press `G` (item panel), select the lockpick and press `Enter` (or find the key), or route around the door. `open_doors=false` disables this. A short cooldown stops it pressing E twice on a door that is already open.
- `crouch=true` on `walk_to_xyz` toggles crouch (`C`) at the start if you are standing (quieter / smaller profile); the result reports `crouched`. `run=true` holds `Shift` to run - never run while dragging a body.
- `walk_to` is straight-line only (short clear hops, no stealth routing). `walk_path` takes manual waypoints.
- Stuck or timed out while walking? Do NOT keep retrying the same target:
  1. `cancel_action`, `screenshot`, `get_player`.
  2. If a closed door/gate blocks you, face it and follow the on-screen prompt: `E` open/close, `G` opens the item panel for the lockpick (then `Enter` = Use), `X` vaults low barriers, `F` picks up / interacts.
  3. If an NPC, car or gate leaf blocks the nav path, move aside/wait or approach from another side; `plan_path` to a nearby intermediate point and continue from there.
- If a tutorial/help popup paused the game ("Escorted Out", tips, etc.), press `Enter` to dismiss it. Do NOT call `set_paused(false)` for a popup - it only undoes a pause you set with `set_paused(true)`.
- Looking at something? Use `aim_at {x,y,z}` or `aim_at {actor_name|actor_id, part}` - it smoothly turns the camera, no manual mouse math. `get_area_intel` adds witnesses, vision-cone exposure and suspicion flags around you.

## Interaction layer (pick up, disguise, hide body, prompt reader)

- **`get_interaction_prompt {max_distance?, limit?, include_items?}`** (sync) lists what you can interact with around you right now. Each entry has `kind` (action/item/actor), `prompt`, `description`, `key` (suggested key: `e` = open/close/use/closet, `f` = pick up, `t` = take disguise, `b` = drag body, `q` = subdue, `g` = dump body or lockpick on Unlock then Enter), `position`, `distance`, `angle_deg`, `in_front`; `primary` is the best in-view candidate. `get_situation.prompts.primary` gives the top one too. It is a heuristic built from the action manager, unowned world items and nearby actors (not the exact HUD focus) - confirm with a screenshot if a key does nothing. In-world HUD prompts look like `[F] PICK UP / COIN`, `[E] OPEN`, `[B] DRAG`, `[T] DISGUISE`, `[G] DUMP` (hold), `[X] VAULT`. The exact HUD **status line** text is available separately as `get_situation.alerts.hud_status` (see alerts below), not through the prompt reader.
- **`pick_up_item {item_id? | query?, walk?, max_tries?, reach?, verify_prompt?, ...walk flags}`** (async job): walks (stealth-aware) to the item when it is more than ~1.4 m away, aims the camera at it, checks that the focused pickup prompt belongs to the requested item (refuses instead of grabbing a different item in a cluster when `verify_prompt=true`, the default), presses `F` and verifies `picked: true` (the item is owned and in hand). Result: `item`, `held_item`, `tries`, `prompt_verified`. Get ids/queries from `list_items` or `get_situation.nearby.items`.
- **`take_disguise {actor_id? | actor_name?, walk?, ...walk flags}`** (async job): the legit no-teleport way to change outfit. The NPC must be subdued or dead. It walks to ~0.85 m from the body, aims at it, presses `T` and verifies the outfit key changed (`changed: true`, `outfit`, `from_outfit_key`, `outfit_key`). Fails early if the actor is still conscious (subdue/shoot first) or has no disguise left. Stand within ~1.3 m and look at the body for the `[T] DISGUISE` prompt.
- **`hide_body {actor_id? | actor_name?, walk?, dump_x/y/z?, dump_tolerance?, dump_reach?, ...walk flags}`** (async job): walks to the body, aims and presses `B` to drag (verified `dragging: true`), walks to the nearest registered body container (or explicit dump coordinates; it never runs while dragging), aims at the container face, HOLDS `G` for about 1.8 s (`[G] DUMP`) and verifies `hidden: true`. Dump results report `verified`: `dump_animation_seen` (the game's being-dumped flag was observed during the hold), `m_bBodyHidden` (flag raised), or `drag_ended_after_dump_hold` (the body is gone from the world; on 3.300.1.0 `m_bBodyHidden` is not raised after a closet dump, so the being-dumped/consumed signal is used). **Auto-recovery**: if the drag is lost on the way (the body drops after a door, a bump or a stray `B` press), the job notices within ~0.5 s, increments `drag_recoveries` in `get_action_status`, and splices `walk_xyz` back to the body + `drag_body` (+ `walk_xyz` to the container if it happened at the dump step) in front of the current step, up to 3 recoveries; the job then carries on to `done`. If all 3 recoveries fail it stops with a hint to check `get_interaction_prompt`/screenshot and drag manually (`B` near the body) or call `dump_body` near the container. `get_action_status.drag_recoveries` shows how many recoveries were used.
- `run_sequence` also accepts `pickup`, `take_disguise`, `drag_body` and `dump_body` steps if you want to script the pieces yourself.
- `list_actions {query?, max_distance?, include_subactions?}` lists the scene action manager: `opendoor`/`closedoor` (prompts Open/Close/Unlock), `use` (Talk To, Place, Poison, Turn On, Trigger Fire Alarm, End Mission...), `clothbundle`, `pickup`, with subaction prompt text, input action name and context/object positions. Use it to find doors, dump containers (the `Dump` subaction's `object_position`), fuse boxes, etc.
- While dragging a body the HUD shows `[B] DROP`; doors still open with `E`.
)TEXT";

    const char* c_FullGuidePart2 = R"TEXT(
## Camera, aim and shooting

- `aim_at` turns the camera smoothly toward a point or an actor (`actor_name`/`actor_id`, `part` = `head`/`torso`/`center`/`feet`). It only turns the camera; it does not draw a weapon. Take a screenshot when precision matters.
- `shoot` aims (holds RMB) and fires `rounds` times - and it gets the gun out for you if needed: when no firearm is in hand it opens the inventory (`Tab`), equips the selected slot (`Enter`) and, if that is not a gun, cycles through the slots (`Tab` -> `Right` -> `Enter`) until a firearm is in hand. Right-click alone only zooms while the gun is holstered, so always use `shoot`/`run_sequence` with a shoot step instead of tapping `RMB`/`LMB` yourself. It reads live ammo from the weapon: when the magazine runs empty during a burst and reserve ammo exists it automatically taps `R` and waits for the reload; if the gun is completely empty (0 in magazine, 0 in reserve) it fails before firing, or stops early with `ammo_empty: true` after firing some. The result reports `rounds_fired`, `rounds_requested`, `auto_equipped_weapon`, `reloads`, `ammo_after` and `ammo_empty`. After the job ends the gun stays in your hand (auto-holster is OFF by default / opt-in) - call `holster_item` or press `H` if you want it put away.
- **Ammo & reload**: `get_situation` / `get_player_inventory` report `ammo` = `{in_magazine, magazine_capacity, in_pocket, ammo_type, ammo_type_name, infinite_ammo}` whenever a firearm is in hand. `reload` taps `R`; wait ~2-3 s then confirm `in_magazine` increased. It refuses with `magazine_full` / `no_firearm_in_hand` / `no_reserve_ammo`. Do not try to shoot an empty gun again and again - reload it, switch guns with `equip_item`, or change plan.
- **Equipping**: `equip_item {query: "Baller"}` equips an inventory item by title/item-id substring; add `firearm: true` to take out any gun (`equip_item {firearm: true}`). It returns immediately; poll `get_action_status`. It stops as soon as the held item matches and otherwise fails listing the inventory items it saw (so you learn what you actually carry). Use it instead of blind Tab/Right/Enter cycling when you want a specific item.
- **When to use the gun - your own judgment**: getting the gun out and shooting is a normal option, not a last resort. Use it when:
  - you are caught or compromised: HUD shows COMPROMISED / HUNTED / COMBAT, a guard is confronting, arresting or attacking you, or an escort is about to end the run - draw and shoot the threats (guards first) instead of trying to talk or run, if shooting is faster or safer;
  - shooting is faster than a quiet approach: you need a disguise quickly and the NPC is in the open, guards block the route, or the target is right in front of you and a direct kill is acceptable (no Silent Assassin requirement, or the run has already gone loud);
  - you need to fight your way out of an alerted group.
- Do NOT go loud when the user asked for Silent Assassin / no-kill / pure stealth and you are not caught: prefer accidents, poison, stealth kills or isolated shots. If an SA run is already blown, the gun is fine to finish or escape.
- Gunshots are loud: expect COMBAT, guards converging and civilians fleeing. Keep shooting the threats until safe, take cover, or leave. `cancel_action` stops a running shoot task.
- Never spray into crowds or near non-targets unless going loud is the plan; one clean shot (head for a quick kill, torso for a bigger target) is better. Confirm with `get_actor` (hp/alive/dead/pacified).

## Outfits, restricted areas and witnesses

- `get_situation.alerts` gives live AI state without a screenshot: `status` is derived from the game's flags/counters - `clear`, `trespassing`, `trespassing_spotted`, `suspicious`, `compromised`, `searching`, or `hunted` (guards actively hunting/engaging, possibly open combat). It also reports `trespassing`, `trespassing_spotted`, `disguise_compromised`, `body_found`, `hitman_in_vision`, `npc_question`/`npc_exclamation`, `holding_illegal_weapon`, `disguise_health`, and `counts` (`enemies_alerted`, `enemies_alerted_armed`, `enemies_engaged`, `enemies_in_combat`). **`alerts.hud_status` is the game's exact HUD status line** read from the live `ZAIStateToHUDMessageConverter`: `{available, source, state (1-22), text, text_key}` - e.g. state 5 `Clear` (`EGAME_TEXT_SL_CLEAR`), 13 `Searching`, 8 `Hunting`, 3 `Hostile Area`, 16 `Body Found`; `available:false, source:"scanning"` right after a load (a background scan finds it within a few seconds). Use `hud_status.text` as the exact status line; the hints use it for HUNTED/SEARCHING/COMPROMISED/HOSTILE AREA wording. Caveat: the **TRESPASSING** banner is a separate HUD element and does not change the status line (it can read `Clear` while `alerts.trespassing` is true), so trust `alerts.trespassing` / `trespass_memory` for trespassing. `status` remains a heuristic derived from flags/counters; use `hud_status`, `counts` and a screenshot for the full picture. `TRESPASSING` (yellow) = outfit not allowed here; `SEARCHING`/`COMPROMISED`/`HUNTED`/`COMBAT` = guards are onto you.
- `get_area_intel` shows your outfit (AI category/flags), people nearby and whether they wear the same outfit (a strong hint the disguise is legal here). `list_outfits` lists outfits with AI category and access hints: Security/Bodyguard/Cop -> restricted/security zones; Crew/Waiter/Mechanic/Chef -> service areas; Suit/guest -> public areas.
- **Enforcers see through disguises**: `get_situation.nearby.living_enforcers_within_radius` / `nearest_enforcer`, `get_actors` (`is_enforcer` / `sees_through_disguise`) and `get_area_intel.enforcers_within_radius` list actors who can recognize you in your current outfit. When disguised, assume an active enforcer who can see you will compromise the disguise: stay out of their sight, let them pass, route around their vision cone, or subdue/take them out if isolated. Stealth routing already weights enforcers highest.
- If you are trespassing: leave the zone, or change into an outfit appropriate for it (matching what people/guards wear there). Do not linger, run or hide behind guards in restricted areas. Restricted areas are evaluated for your current outfit with the game's own `ZTrespassingRuleEntity` / disguise-zone rules (see `get_situation.trespass_memory`: `source: "exact_zones"`, `exact_legal_nodes` / `exact_restricted_nodes`, rebuilt when you change outfit; falls back to learned nodes if the exact query is unavailable); with default `avoid_trespass=true` route planning avoids those nodes and refuses targets inside them.
- If a guard catches you trespassing, the game pauses with an "Escorted Out" popup: press `Enter`, comply and walk away. Do not fight or shoot.
- Getting a disguise the normal way: knock an NPC out and take their outfit.
  1. Use `find_subdue_targets` (ranks NPCs by isolation; `witness_radius`) or `subdue_actor {dry_run: true}` to pick someone with no real actors watching. Only real AI actors (from `get_actors`) matter; non-real crowd actors ignore you.
  2. Position directly behind the NPC with `walk_to_xyz` + `aim_at`, then `subdue_actor` (legit by default: it does not move you). Pass `teleport: true` only on a cheat/no-legit run - it jumps you behind the NPC.
  3. Subduing needs Q mashed (default 18 taps). Wait a few seconds, then check `get_actor` for `pacified: true` / `status: "unconscious"` (a knockout is NOT a kill; `get_mission_status` counts it under `non_target_knockouts`).
  4. Walk to the body and press `T` to take the disguise; verify with `get_player.outfit`.
  5. Unconscious bodies can be found later - knock people out out of sight, or move/hide the body (`hide_body`, or drag with `B`).
- `set_disguise` swaps outfits instantly (also from an actor with `from_actor`); only use it when the user is fine with shortcuts.

## Silent Assassin (when the user asks for SA rating)

- Only the target may die. No non-target casualties, no bodies discovered, no alarms / combat.
- Prefer accidents / poison / opportunity kills, or an isolated shot at the target with nobody (real actor) in sight, then hide the body before anyone finds it.
- Do not leave knocked-out or dead bodies in open, patrolled areas.
- Avoid `kill_actor` (instant lethal) and public gunfire.
- Verify the target is down with `get_actor`. `get_contract_info` shows the contract objectives/targets and loadout; `get_situation.objectives` shows the **live** objective state (`total`, `completed`, `failed`, `all_completed`, and per-objective `category` + `state`: `in_progress` / `completed` / `failed`). When `all_completed` is true, reach the exit (if the mission does not end automatically).

## Mission status, run report and Silent Assassin heuristic

- `get_mission_status` (sync) is the mission-aware snapshot: `targets` (contract targets with `status`: `alive` / `unconscious` / `dead`, plus `alive`/`unconscious`/`dead` flags; "was a target" is remembered after death because the game clears the target flag) and `targets_summary` (`total`, `alive`, `unconscious`, `dead`, `all_down`), `objectives` (same live list as `get_situation.objectives`), `alerts` (incl. the exact `hud_status`), `rating` and `run`.
- `rating` = Silent Assassin heuristic: `rating` is `clean_so_far`, `at_risk` (only noise/crime noticed warnings), `silent_assassin_likely` (all objectives done, no violations observed) or `silent_assassin_lost`; `violations` lists `non_target_killed`, `body_found`, `alarms_or_combat`, `spotted_or_compromised`; `warnings` lists `searching_or_investigating_seen` (NPCs/guards investigating is not by itself an SA violation; `alerts.status: searching` alone stays a warning) and `noise_or_crime_noticed`. Unconscious/pacified actors are recorded as knockouts, never as kills. It is computed from the mod's own observations during the current mission attempt (actor alive -> dead/pacified transitions, alert flags, exact HUD status states seen) - the game's own rating/SA readout is not read on this build; finish the mission and read the results screen (or a screenshot) for the official rating.
- `run` = end-of-mission summary: `attempt_id`, `ledger_reset_reason`, `elapsed_ms`, `observations`, `objectives`, `targets`, `non_target_kills` / `non_target_knockouts` (+ names), `targets_killed_names` / `targets_pacified_names`, `bodies_found_seen`, `alerts_seen` (`trespassing`, `trespassing_spotted`, `suspicious`, `compromised`, `searching`, `hunted`, `combat`), `max_alert`, `hud_states_seen`, `rating`. The ledger resets on mission (re)start, save load and scene unload (detected every frame, not only while a tool is called; `attempt_id` increments) and is updated by every `get_situation` / `get_area_intel` / `get_mission_status` call - call `get_situation` or `get_mission_status` regularly if you want accurate "seen" flags (alerts that come and go between calls are not recorded).
- `get_area_intel` also returns `trespass_risk` (live `trespassing_now`, `status`, `hud_status`, exact/learned `source`, legal/restricted/total node counts for the current outfit), `witnesses` (`radius`, `count`, nearest 8 living actors with `is_guard` / `is_enforcer` / `same_outfit_as_player`, and whether YOU are currently in a vision cone: `you_are_in_vision_cone`, `in_guard_cone`, `in_enforcer_cone`, `top_observer`, `nearest_observer_distance`, `exposure_risk`) and `suspicion` (`status`, `hitman_in_vision`, `npc_question`, `npc_exclamation`, `disguise_suspicious`, `disguise_compromised` - live game flags; per-actor suspicion is not exposed by the SDK).

## Holding items, illegal items and holstering

- `get_situation` / `get_player_inventory` report `held_item` (the item currently in your hand: title, item type, `illegal`, `holdable`, `firearm`, `ammo` for guns) or `null`, plus `holding_illegal_item`, `holding_firearm`, top-level `ammo` and `auto_holster_illegal`. `list_items` also reports `illegal`, `holdable` and `firearm` for every item. Use `equip_item` to take an inventory item/gun out by name, and `reload` (R) to refill an empty magazine from reserve ammo.
- `illegal: true` is the game's red **ILLEGAL ITEM** HUD badge (e.g. ICA Remote Explosive, Flash Grenade, pistols). Walking around with an illegal item in hand gets you spotted/trespassed quickly.
- If you do not need the item in hand right now, holster it: call `holster_item` (presses H) or press `H` yourself. Press `H` again to take it back out.
- Auto-holster is **OFF by default** (`auto_holster_illegal = false` in `hitmanmcp.ini`): the mod never puts away a gun or illegal item on its own. If you enable `auto_holster_illegal = true` it taps H when an illegal item is in hand while you are only idle or walking (never while a `shoot` / `aim_at` / `run_sequence` job is running, a mouse/key input is held, or the game is not in the foreground).
- After a `shoot` job finishes the gun stays in your hand by default (auto-holster is OFF / opt-in) - call `holster_item` or press `H` to put it away. To use it again just call `shoot` (it auto-draws and auto-reloads) or `equip_item {firearm: true}` then `shoot`; `H` also unholsters the last item when the hands are empty, but `shoot` / `equip_item` are the reliable ways.

## Items and interactions

- `list_items` (use `query`/`max_distance`) finds weapons, tools, keys and items; walk close and press `F` when the pickup prompt appears.
- `list_actions` lists scene interactions.
- Context prompts: `F` interact/pickup, `E` open/close/use, `G` item use (lockpick -> `Enter` Use), `X` vault, `Q` subdue (mash), `T` take disguise, `B` drag body, `C` crouch, `Ctrl` instinct, `Shift` run, `RMB` aim, `LMB` shoot, `R` reload, `Tab` inventory.
- While a popup/menu is open the game is paused and gameplay keys do nothing - press `Enter`/`Esc` as the prompt says.

## Input, focus and safety

- Keyboard/mouse input goes through Windows SendInput and normally needs the HITMAN window in the foreground. The mod does NOT steal focus by default.
- If a tool returns `not_foreground` or "window is not in the foreground": call `focus_game` only if the user is okay with the game being brought to the front; otherwise ask the user to focus the game (or set `steal_focus = true` in `hitmanmcp.ini`).
- `release_input` / `cancel_action` release anything held. If you used `set_paused` or `set_time_scale`, restore normal values when done.
- Do not speed up time with `set_time_scale` when you need precision - the AI keeps acting during fast-forward.
- Keep outputs small: use `query`/`limit` on `list_entities`, `list_actions`, `list_outfits`, `list_items`; use `include_contract_data: false` or `max_depth` on `get_contract_info`.
- Right after loading a scene the tool queue may briefly time out - wait for `get_state` and retry once.

## When you are stuck - checklist

1. `get_state` / `get_situation`: paused? loading? player present? What do `alerts`, `objectives`, `held_item`/`ammo` and `hints` say?
2. `screenshot`, `get_player`, `get_camera`: where am I and what am I looking at?
3. `get_action_status`: is a job running or failed, and what is the error?
4. Path blocked: `cancel_action` -> `plan_path` -> intermediate waypoints / `walk_path` / door or vault prompt.
5. Popup paused the game: press `Enter` (or `Esc` per prompt).
6. Target or actor moved: re-run `get_actors`, update ids/positions before aiming or acting.
7. Repeated failures: stop and tell the user what is blocking you instead of spamming inputs.
)TEXT";

    // MSVC truncates a single raw string literal at 16380 chars, so the guide is assembled
    // from two literals (keep each part under the limit when editing).
    const std::string c_FullGuide = std::string(c_FullGuidePart1) + c_FullGuidePart2;
}

namespace AgentGuide {
    const char* Instructions() {
        return c_Instructions;
    }

    const char* FullGuide() {
        return c_FullGuide.c_str();
    }

    nlohmann::json ListTools() {
        return nlohmann::json::parse(R"JSON([
            {
                "name": "get_agent_guide",
                "description": "Get the HitmanMCP agent playbook: operating rules for AI agents (start/goal discipline, async job polling, stuck recovery, door/vault/popup handling, trespassing and disguise rules, witness checks before subduing, Silent Assassin do's and don'ts, focus/input safety, tool-output hygiene). Call this at the start of a session or when unsure how to proceed.",
                "inputSchema": {
                    "type": "object",
                    "properties": {},
                    "additionalProperties": false
                }
            }
        ])JSON");
    }

    bool TryCall(const std::string& p_Name, const nlohmann::json&, nlohmann::json& p_Result) {
        if (p_Name == "get_agent_guide") {
            p_Result = {
                { "ok", true },
                { "guide", c_FullGuide }
            };
            return true;
        }
        return false;
    }
}
