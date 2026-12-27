---
name: hitman
description: Play HITMAN 3 (offline single-player) through the HitmanMCP MCP server. Use when the user asks you to play, test, demo, or control HITMAN 3 with the hitman MCP tools - covers operating rules, movement/pathfinding, stuck recovery, disguises/trespassing/witnesses, Silent Assassin runs, focus handling and tool usage.
---

# HitmanMCP - Agent Playbook

You are operating HITMAN 3 (offline / single-player only) through the HitmanMCP MCP server.
Never use these tools on official online servers. The server also sends a short version of
these rules in the MCP `initialize` instructions and exposes the full text via `get_agent_guide`.

## Golden rules

1. Call `get_state` first. Only act when `player_present` is true and gameplay is active
   (`stage_name` = `playing`). If the player is missing, wait a few seconds and check again,
   or ask the user - do not blindly press keys in menus or during loading. Once in a mission,
   call `get_situation` at the start and after anything important: it combines scene/player,
   held item + ammo, live `alerts`, live `objectives`, nearby actors/items and short hints in
   one compact call.
2. One async action at a time. `walk_to_xyz`, `walk_to`, `walk_path`, `aim_at`, `shoot`,
   `run_sequence`, `equip_item` return a job immediately; poll `get_action_status` until
   `state` is `done`, `failed` or `cancelled`. Starting a new action cancels the running one.
   Use `cancel_action` to stop. (`reload`, `holster_item`, `press_key`, `list_*`, `get_situation`
   are synchronous.)
3. Read errors and adapt. Do not repeat a failing call unchanged. If a call returns a
   game-thread timeout, the scene is loading or stalled: wait, call `get_state`, retry once.
4. Verify with live data (`get_situation`, `get_player`, `get_camera`, `get_actors`, `screenshot`)
   instead of assuming. Actor/entity ids can change between scenes; re-query them.
5. Prefer normal gameplay over cheats. `teleport_player`, `teleport_actor`, `kill_actor` and
   `set_disguise` are shortcuts - do not use them when the user asks for a legit/no-teleport
   run (e.g. Silent Assassin).

## Moving around

- `walk_to_xyz {x, y, z}` is the preferred movement tool: A* pathfinding on the game nav grid,
  handles obstacles, stairs and floors, never teleports. `z` selects the floor (decks differ by
  ~3 m); take z from `get_actors` / `list_items` / `get_player`. Result reports
  `snapped_to_node` if the spot was not walkable.
  - Items on a counter, table or plank (e.g. the items at the start of Freeform Training) are
    not on the walkable floor: pass the item's x/y/z from `list_items`; the walk stops at the
    nearest reachable grid node on your side (`snapped_to_node: true`, `snap_reason`, `hint`)
    and you are usually in pickup range - press `F`. Do not pass a floor z with the item's x/y
    to climb onto the counter and never keep retrying the same target unchanged.
  - Stuck handling: no movement / no progress for a few seconds -> backs up + sidesteps,
    re-plans from the new position, retries up to 4 times, then fails with position/waypoint.
- **Stealth-aware routing is ON by default** for `walk_to_xyz` / `plan_path` (`stealth=true`,
  `avoid_trespass=true`, `wait_if_exposed=true`; disable with `stealth=false`,
  `avoid_trespass=false`/`allow_trespass=true`, `wait_if_exposed=false`):
  - **Observers**: living actors project horizontal vision cones - active **enforcers** (who
    see through your current disguise) 18 m / 120 deg, guards/security 16 m / 110 deg,
    civilians 9 m / 90 deg. A* multiplies node cost by `1 + risk` (weights 12 / 6 / 2.5, plus a
    1.5 m proximity bubble), so routes detour around cones. `plan_path` returns a `stealth`
    report: `risk_level` (none/low/medium/high), `exposed_waypoints`, `exposure_score`,
    `max_node_risk`, `top_observer`, `known_restricted_nodes`, `blocked_by_trespass`,
    `warnings`.
  - **Enforcers**: `get_situation.nearby.living_enforcers_within_radius` / `nearest_enforcer`
    and each actor's `is_enforcer` / `sees_through_disguise` tell you who can see through the
    current outfit (`get_actors` also has `is_potential_enforcer` / `is_dynamic_enforcer`).
    Avoid them, wait for them to pass, or take them out before relying on the disguise.
  - **Trespass areas are learned per outfit** from the live `trespassing` flag (every
    `get_situation` and every ~0.8 s while walking); `get_situation.trespass_memory` shows
    `known_legal_nodes` / `known_restricted_nodes`. Planning refuses to enter nodes learned as
    restricted for the current outfit; if that leaves no route it fails with
    `blocked_by_trespass` telling you to change disguise or pass `allow_trespass=true`. If a
    walk crosses into a not-yet-known restricted area it stops immediately with a
    `Trespassing detected` error and marks nearby nodes restricted. Unknown areas are still
    explored live - watch `alerts.trespassing`.
  - **Dynamic**: while walking the route is replanned every ~0.8 s as actors move (with
    hysteresis), and if the next stretch is watched while your current spot is safe it pauses
    up to 5 s (`stealth.waited_for_clear_ms`, `wait_events`, `replans` in the result). If no
    fully safe route exists the least-exposed route is used and the report says so.
  - Best-effort geometric model, **not a guarantee of never being spotted**: no wall/cover
    raycasts, no crouch/noise/lighting modelling, patrols move. Use screenshots +
    `get_situation.alerts` + the reports together.
- `plan_path {x, y, z, stealth?, avoid_trespass?, allow_trespass?}` previews the route and its
  stealth report; `nav_grid_info` shows grid status. If the grid is still being located after a
  load, retry shortly.
- `walk_to` is straight-line only (short clear hops, no stealth routing). `walk_path` takes
  manual waypoints.
- Stuck or timed out while walking? Do NOT keep retrying the same target:
  1. `cancel_action`, `screenshot`, `get_player`.
  2. If a closed door/gate blocks you, face it and follow the on-screen prompt: `E` open/close,
     `G` opens the item panel for the lockpick (then `Enter` = Use), `X` vaults low barriers,
     `F` picks up / interacts.
  3. If an NPC, car or gate leaf blocks the nav path, move aside/wait or approach from another
     side; `plan_path` to a nearby intermediate point and continue from there.
- If a tutorial/help popup paused the game ("Escorted Out", tips, etc.), press `Enter` to
  dismiss it.

## Camera, aim and shooting

- `aim_at` turns the camera smoothly toward a point or an actor (`actor_name`/`actor_id`,
  `part` = `head`/`torso`/`center`/`feet`). It only turns the camera; it does not draw a
  weapon. Take a screenshot when precision matters.
- `shoot` aims (holds RMB) and fires `rounds` times - and it gets the gun out for you if
  needed: when no firearm is in hand it opens the inventory (`Tab`), equips the selected slot
  (`Enter`) and, if that is not a gun, cycles through the slots (`Tab` -> `Right` -> `Enter`)
  until a firearm is in hand. Right-click alone only zooms while the gun is holstered, so
  always use `shoot` / a `run_sequence` shoot step instead of tapping `RMB`/`LMB` yourself.
  It reads live ammo from the weapon: when the magazine runs empty during a burst and reserve
  ammo exists it automatically taps `R` and waits for the reload; if the gun is completely
  empty (0 in magazine, 0 in reserve) it fails before firing, or stops early with
  `ammo_empty: true` after firing some. The result reports `rounds_fired`, `rounds_requested`,
  `auto_equipped_weapon`, `reloads`, `ammo_after` and `ammo_empty`. After the job ends the gun
  stays in your hand by default (auto-holster is opt-in and off by default) - call
  `holster_item` or press `H` to put it away.
- **Ammo & reload**: `get_situation` / `get_player_inventory` report `ammo` =
  `{in_magazine, magazine_capacity, in_pocket, ammo_type, ammo_type_name, infinite_ammo}`
  whenever a firearm is in hand. `reload` taps `R`; wait ~2-3 s then confirm `in_magazine`
  increased. It refuses with `magazine_full` / `no_firearm_in_hand` / `no_reserve_ammo`. Do
  not try to shoot an empty gun again and again - reload it, switch guns with `equip_item`, or
  change plan.
- **Equipping**: `equip_item {query: "Baller"}` equips an inventory item by title/item-id
  substring; add `firearm: true` to take out any gun (`equip_item {firearm: true}`). It
  returns immediately; poll `get_action_status`. It stops as soon as the held item matches and
  otherwise fails listing the inventory items it saw. Use it instead of blind Tab/Right/Enter
  cycling when you want a specific item.
- **When to use the gun - your own judgment**: getting the gun out and shooting is a normal
  option, not a last resort. Use it when:
  - you are caught or compromised: HUD shows COMPROMISED / HUNTED / COMBAT, a guard is
    confronting, arresting or attacking you, or an escort is about to end the run - draw and
    shoot the threats (guards first) if shooting is faster or safer than talking/running;
  - shooting is faster than a quiet approach: you need a disguise quickly and the NPC is in
    the open, guards block the route, or the target is right in front of you and a direct kill
    is acceptable (no Silent Assassin requirement, or the run has already gone loud);
  - you need to fight your way out of an alerted group.
- Do NOT go loud when the user asked for Silent Assassin / no-kill / pure stealth and you are
  not caught: prefer accidents, poison, stealth kills or isolated shots. If an SA run is
  already blown, the gun is fine to finish or escape.
- Gunshots are loud: expect COMBAT, guards converging and civilians fleeing. Keep shooting the
  threats until safe, take cover, or leave. `cancel_action` stops a running shoot task.
- Never spray into crowds or near non-targets unless going loud is the plan; one clean shot
  (head for a quick kill, torso for a bigger target) is better. Confirm with `get_actor`
  (hp/alive/dead/pacified).

## Outfits, restricted areas and witnesses

- `get_situation.alerts` gives live AI state without a screenshot: `status` is derived from
  the game's flags/counters - `clear`, `trespassing`, `trespassing_spotted`, `suspicious`,
  `compromised`, `searching`, or `hunted` (guards actively hunting/engaging, possibly open
  combat). It also reports `trespassing`, `trespassing_spotted`, `disguise_compromised`,
  `body_found`, `hitman_in_vision`, `npc_question`/`npc_exclamation`,
  `holding_illegal_weapon`, `disguise_health`, and `counts` (`enemies_alerted`,
  `enemies_alerted_armed`, `enemies_engaged`, `enemies_in_combat`). `status` is a heuristic
  (the HUD text is not read directly); use `counts` + a screenshot when you need the exact HUD
  state. `TRESPASSING` (yellow) = outfit not allowed here; `SEARCHING`/`COMPROMISED`/`HUNTED`/
  `COMBAT` = guards are onto you.
- `get_area_intel` shows your outfit (AI category/flags), people nearby and whether they wear
  the same outfit (a strong hint the disguise is legal here). `list_outfits` lists outfits
  with AI category and access hints: Security/Bodyguard/Cop -> restricted/security zones;
  Crew/Waiter/Mechanic/Chef -> service areas; Suit/guest -> public areas.
- **Enforcers see through disguises**: `get_situation.nearby.living_enforcers_within_radius` /
  `nearest_enforcer`, `get_actors` (`is_enforcer` / `sees_through_disguise`) and
  `get_area_intel.enforcers_within_radius` list actors who recognize you in your current
  outfit. Stay out of their sight, let them pass, route around their vision cone, or take
  them out if isolated. Stealth routing weights enforcers highest.
- If you are trespassing: leave the zone, or change into an outfit appropriate for it
  (matching what people/guards wear there). Do not linger, run or hide behind guards in
  restricted areas. Restricted areas are learned per outfit as you `get_situation`/walk (see
  `trespass_memory`); default `avoid_trespass=true` makes future routes avoid them.
- If a guard catches you trespassing, the game pauses with an "Escorted Out" popup: press
  `Enter`, comply and walk away. Do not fight or shoot.
- Getting a disguise the normal way: knock an NPC out and take their outfit.
  1. Use `find_subdue_targets` (ranks NPCs by isolation; `witness_radius`) or
     `subdue_actor {dry_run: true}` to pick someone with no real actors watching. Only real AI
     actors (from `get_actors`) matter; non-real crowd actors ignore you.
  2. Position directly behind the NPC. For no-teleport runs, use `walk_to_xyz` + `aim_at`, then
     `subdue_actor {teleport: false}` (or `press_key q` repeatedly). Otherwise `subdue_actor`
     places you behind them itself.
  3. Subduing needs Q mashed (default 18 taps). Wait a few seconds, then check `get_actor` for
     `pacified: true`.
  4. Walk to the body and press `T` to take the disguise; verify with `get_player.outfit`.
  5. Unconscious bodies can be found later - knock people out out of sight, or move/hide the
     body (drag with `B`).
- `set_disguise` swaps outfits instantly (also from an actor with `from_actor`); only use it
  when the user is fine with shortcuts.

## Silent Assassin (when the user asks for SA rating)

- Only the target may die. No non-target casualties, no bodies discovered, no alarms / combat.
- Prefer accidents / poison / opportunity kills, or an isolated shot at the target with nobody
  (real actor) in sight, then hide the body before anyone finds it.
- Do not leave knocked-out or dead bodies in open, patrolled areas.
- Avoid `kill_actor` (instant lethal) and public gunfire.
- Verify the target is down with `get_actor`. `get_contract_info` shows the contract
  objectives/targets and loadout; `get_situation.objectives` shows the **live** objective state
  (`total`, `completed`, `failed`, `all_completed`, and per-objective `category` + `state`:
  `in_progress` / `completed` / `failed`). When `all_completed` is true, reach the exit (if the
  mission does not end automatically).

## Holding items, illegal items and holstering

- `get_situation` / `get_player_inventory` report `held_item` (item currently in hand: title,
  item type, `illegal`, `holdable`, `firearm`, `ammo` for guns) or `null`, plus
  `holding_illegal_item`, `holding_firearm`, top-level `ammo` and `auto_holster_illegal`.
  `list_items` reports `illegal`, `holdable` and `firearm` for every item. Use `equip_item` to
  take an inventory item/gun out by name, and `reload` (R) to refill an empty magazine from
  reserve ammo.
- `illegal: true` is the game's red **ILLEGAL ITEM** HUD badge (e.g. ICA Remote Explosive,
  Flash Grenade, pistols). Walking around with an illegal item in hand gets you spotted or
  trespassed quickly.
- If you do not need the item in hand right now, holster it: call `holster_item` (presses H) or
  press `H` yourself. Press `H` again to take it back out.
- Auto-holster is **OFF by default** (`auto_holster_illegal = false` in `hitmanmcp.ini`): the
  mod never puts a gun or illegal item away on its own. If you enable `auto_holster_illegal = true`
  it taps H when an illegal item is in hand while you are only idle or walking (never while a
  `shoot` / `aim_at` / `run_sequence` job is running, a mouse/key input is held, or the game is
  not foreground).
- After a `shoot` job finishes the gun stays in your hand by default - call `holster_item` or
  press `H` to put it away. To use it again just call `shoot` (it auto-draws and auto-reloads)
  or `equip_item {firearm: true}` then `shoot`; `H` also unholsters the last item when the
  hands are empty, but `shoot` / `equip_item` are the reliable ways.

## Items and interactions

- `list_items` (use `query`/`max_distance`) finds weapons, tools, keys and items; walk close
  and press `F` when the pickup prompt appears.
- `list_actions` lists scene interactions.
- Context prompts: `F` interact/pickup, `E` open/close/use, `G` item use (lockpick ->
  `Enter` Use), `X` vault, `Q` subdue (mash), `T` take disguise, `B` drag body, `C` crouch,
  `Ctrl` instinct, `Shift` run, `RMB` aim, `LMB` shoot, `R` reload, `Tab` inventory.
- While a popup/menu is open the game is paused and gameplay keys do nothing - press
  `Enter`/`Esc` as the prompt says.

## Input, focus and safety

- Keyboard/mouse input goes through Windows SendInput and normally needs the HITMAN window in
  the foreground. The mod does NOT steal focus by default (`steal_focus = false`).
- If a tool returns `not_foreground` or "window is not in the foreground": call `focus_game`
  only if the user is okay with the game being brought to the front; otherwise ask the user to
  focus the game (or set `steal_focus = true` in `hitmanmcp.ini`).
- `release_input` / `cancel_action` release anything held. If you used `set_paused` or
  `set_time_scale`, restore normal values when done.
- Do not speed up time with `set_time_scale` when you need precision - the AI keeps acting
  during fast-forward.
- Keep outputs small: use `query`/`limit` on `list_entities`, `list_actions`, `list_outfits`,
  `list_items`; use `include_contract_data: false` or `max_depth` on `get_contract_info`.
- Right after loading a scene the tool queue may briefly time out - wait for `get_state` and
  retry once.

## When you are stuck - checklist

1. `get_state` / `get_situation`: paused? loading? player present? What do `alerts`,
   `objectives`, `held_item`/`ammo` and `hints` say?
2. `screenshot`, `get_player`, `get_camera`: where am I and what am I looking at?
3. `get_action_status`: is a job running or failed, and what is the error?
4. Path blocked: `cancel_action` -> `plan_path` -> intermediate waypoints / `walk_path` /
   door or vault prompt.
5. Popup paused the game: press `Enter` (or `Esc` per prompt).
6. Target or actor moved: re-run `get_actors`, update ids/positions before aiming or acting.
7. Repeated failures: stop and tell the user what is blocking you instead of spamming inputs.
