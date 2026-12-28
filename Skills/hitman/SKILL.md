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
   `run_sequence`, `equip_item`, `throw_item` return a job immediately; poll `get_action_status` until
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
  - **Trespass areas - exact zone evaluation**: nav nodes are labelled for your current outfit
    with the game's own `ZTrespassingRuleEntity` / disguise-zone rule query (the same rules as
    the HUD trespass warning). `get_situation.trespass_memory` shows `exact_available`,
    `exact_used`, `exact_legal_nodes` / `exact_restricted_nodes`, `source`
    (`exact_zones` or `learned`); `plan_path`/`walk_to_xyz` report `stealth.trespass_source` /
    `trespass_exact`. The map is rebuilt when you change outfit. Planning refuses to enter
    restricted nodes for the current outfit; if that leaves no route it fails with
    `blocked_by_trespass` telling you to change disguise or pass `allow_trespass=true`. If the
    exact query is unavailable, the mod falls back to nodes learned per outfit from the live
    `trespassing` flag (`known_legal_nodes` / `known_restricted_nodes`; a walk crossing into a
    not-yet-known area stops with `Trespassing detected` and marks nearby nodes).
  - **Dynamic**: while walking the route is replanned every ~0.8 s as actors move (with
    hysteresis), and if the next stretch is watched while your current spot is safe it pauses
    up to 5 s (`stealth.waited_for_clear_ms`, `wait_events`, `replans` in the result). If no
    fully safe route exists the least-exposed route is used and the report says so.
  - **Line of sight**: by default (`line_of_sight=true`) engine raycasts from each observer's
    eye to the nav node let static walls, crates, closed doors, cars and floors occlude the
    cone (`stealth.los_raycasts` / `los_blocked`); `line_of_sight=false` turns the raycasts off.
    Still best-effort, **not a guarantee of never being spotted**: crouch/noise/lighting/gaze
    and moving patrols are not modelled. Use screenshots + `get_situation.alerts` + the
    reports together.
- `plan_path {x, y, z, stealth?, avoid_trespass?, allow_trespass?, line_of_sight?}` previews
  the route and its stealth report (plus `doors_on_route`: opendoor actions within ~1.8 m of
  the path, `door_count`); `nav_grid_info` shows grid status. If the grid is still being located
  after a load, retry shortly.
- **Doors in pathfinding**: `walk_to_xyz` defaults to `open_doors=true`: if the walk is
  blocked near a door it turns to the door, presses `E` (Open) and re-plans. If the door still
  blocks after a couple of tries the failure explains that it is probably LOCKED (`G` item
  panel -> select lockpick -> `Enter`, or find the key, or route around). `open_doors=false`
  disables this. A cooldown stops E being pressed twice on a door that is already open.
- `crouch=true` toggles crouch (`C`) at the start of the walk if standing (result `crouched`);
  `run=true` holds `Shift` - never run while dragging a body.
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

## Interaction layer (pick up, disguise, hide body, prompt reader)

- `get_interaction_prompt {max_distance?, limit?, include_items?}` (sync) lists what you can
  interact with around you right now: `prompts` with `kind` (action/item/actor), `prompt`,
  `description`, `key` (suggested: `e` open/close/use/closet, `f` pick up, `t` take disguise,
  `b` drag body, `q` subdue, `g` dump body or lockpick on Unlock then Enter), `position`,
  `distance`, `angle_deg`, `in_front`; `primary` is the best in-view candidate.
  `get_situation.prompts.primary` gives the top one too. Heuristic (not the exact HUD focus);
  confirm with a screenshot if a key does nothing. In-world prompts look like
  `[F] PICK UP / COIN`, `[E] OPEN`, `[B] DRAG`, `[T] DISGUISE`, `[G] DUMP` (hold), `[X] VAULT`.
- `pick_up_item {item_id? | query?, walk?, max_tries?, reach?, ...walk flags}` (async job):
  walks (stealth-aware) to the item if farther than ~1.4 m, aims at it, presses `F` and verifies
  `picked: true` (result `item`, `held_item`, `tries`). Ids/queries come from `list_items` /
  `get_situation.nearby.items`.
- `take_disguise {actor_id? | actor_name?, walk?, ...walk flags}` (async job): legit
  no-teleport disguise change from a subdued/dead NPC. Walks to ~0.85 m from the body, aims,
  presses `T` and verifies the outfit key changed (`changed: true`, `outfit`,
  `from_outfit_key`, `outfit_key`). Fails early if the actor is still conscious or has no
  disguise left. The `[T] DISGUISE` prompt needs you within ~1.3 m and looking at the body.
- `hide_body {actor_id? | actor_name?, walk?, dump_x/y/z?, dump_tolerance?, dump_reach?,
  ...walk flags}` (async job): walks to the body, aims and presses `B` to drag (verified
  `dragging: true`), walks to the nearest registered dump container (or explicit dump
  coordinates; never runs while dragging), aims at the container face, HOLDS `G` (~1.8 s,
  `[G] DUMP`) and verifies `hidden: true` (`verified`: `dump_animation_seen` when the game's
  being-dumped flag was observed, `m_bBodyHidden`, or `drag_ended_after_dump_hold` - the flag
  is not raised after a closet dump on 3.300.1.0). **Auto-recovery**: if the body is dropped on
  the way (door, bump, stray `B`), the job notices within ~0.5 s (`get_action_status
  .drag_recoveries`), walks back to the body, re-drags it and continues (also walks back to the
  container if it happened at the dump step), up to 3 recoveries; then it fails with a hint to
  drag it manually (`B` near the body) or use `dump_body` near the container.
- `run_sequence` also accepts `pickup`, `take_disguise`, `drag_body`, `dump_body` steps.
- `list_actions {query?, max_distance?, include_subactions?}` lists the scene action manager:
  `opendoor`/`closedoor` (Open/Close/Unlock), `use` (Talk To, Place, Poison, Turn On, Trigger
  Fire Alarm, End Mission...), `clothbundle`, `pickup`, with prompt text, input action name and
  context/object positions. Use it to find doors, dump containers (the `Dump` subaction's
  `object_position`), fuse boxes, etc.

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
  `enemies_alerted_armed`, `enemies_engaged`, `enemies_in_combat`). **`alerts.hud_status` is the
  game's exact HUD status line** (`{available, source, state (1-22), text, text_key}`, e.g. 5
  `Clear`, 13 `Searching`, 8 `Hunting`, 3 `Hostile Area`, 16 `Body Found`; `available:false,
  source:"scanning"` for the first seconds after a load). The TRESPASSING banner is a separate
  HUD element and does not change the status line (it can read `Clear` while `trespassing` is
  true) - trust `alerts.trespassing` for that. `status` remains a heuristic derived from
  flags/counters; use `hud_status`, `counts` and a screenshot for the full picture.
  `TRESPASSING` (yellow) = outfit not allowed here; `SEARCHING`/`COMPROMISED`/`HUNTED`/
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
  restricted areas. Restricted areas are evaluated for your current outfit with the game's own
  `ZTrespassingRuleEntity` / disguise-zone rules (see `get_situation.trespass_memory`:
  `source: "exact_zones"`, `exact_legal_nodes` / `exact_restricted_nodes`, rebuilt when you
  change outfit; learned nodes are the fallback); default `avoid_trespass=true` makes routes
  avoid them.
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

## Mission status, run report and Silent Assassin heuristic (v0.11)

- **`get_mission_status`** (sync, no args): `targets` (contract targets: `status` = `alive` /
  `unconscious` / `dead`, with `alive`/`unconscious`/`dead` flags; the "was a target" flag is
  remembered after death) + `targets_summary` (`total`, `alive`, `unconscious`, `dead`,
  `all_down`); `objectives` (live list); `alerts` (same as `get_situation.alerts`, incl. exact
  `hud_status`); `rating`; `run`.
- **`rating`** (game HUD indicator + fallback heuristic): when available `rating_source` is
  `game_hud_indicator` and `rating.game_indicator.eligible` is the game's own HUD Silent
  Assassin indicator (`ZHUDSilentAssassinOptionController.eligible`, also exposed at
  `get_situation.silent_assassin`). If `eligible` is false SA is lost now; if true it stays
  possible. `rating` still reports `clean_so_far` / `at_risk` / `silent_assassin_likely` /
  `silent_assassin_lost`; while the indicator is still scanning (first ~1-3 s) a heuristic is
  used: `violations` = `non_target_killed`, `body_found`, `alarms_or_combat`,
  `spotted_or_compromised`; `warnings` = `searching_or_investigating_seen`,
  `noise_or_crime_noticed`. Knockouts are recorded as knockouts, never kills;
  `searching` alone is only a warning. The ledger resets on mission start / save load /
  scene unload (watched every frame) and increments `run.attempt_id`. Finish the mission and
  look at the results screen for the official score.
- **`run`** (end-of-mission summary): `elapsed_ms`, `observations`, `objectives`, `targets`,
  `non_target_kills` / `non_target_knockouts` (+ names), `targets_killed_names` /
  `targets_pacified_names`, `bodies_found_seen`, `alerts_seen` (`trespassing`,
  `trespassing_spotted`, `suspicious`, `compromised`, `searching`, `hunted`, `combat`),
  `max_alert`, `hud_states_seen`, `rating`.
- **`get_area_intel` v2**: also returns `trespass_risk` (`trespassing_now` live flag, `status`,
  `hud_status`, `exact_available`, `source` = `exact_zones`/`learned`, `legal_nodes` /
  `restricted_nodes` / `total_nodes`), `witnesses` (`radius`, `count`, `listed` nearest 8
  living actors with `is_guard`/`is_enforcer`/`same_outfit_as_player`, plus whether YOU are in
  a vision cone: `you_are_in_vision_cone`, `in_guard_cone`, `in_enforcer_cone`,
  `top_observer`, `nearest_observer_distance`, `exposure_risk`) and `suspicion` (`status`,
  `hitman_in_vision`, `npc_question`, `npc_exclamation`, `disguise_suspicious`,
  `disguise_compromised` - live flags; per-actor suspicion is not exposed by the SDK). Extra
  arg: `witness_radius` (default 10 m).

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
- **Throwing items & remote explosives**: HITMAN throwables (Remote Explosive, Flash Grenade,
  Coin, brick...) need the throw-aim stance: hold right mouse (`RMB`, the trajectory arc
  appears), aim, then left click to throw - a plain left click does nothing. Use
  `throw_item {query?, x/y/z or actor_id|actor_name (+ part)?, detonate?, detonate_delay_ms?}`
  (async job; poll `get_action_status`): it equips `query` from the inventory first when
  needed, holds RMB, aims at the optional target, left-clicks to throw, releases RMB and
  verifies the item left the hand (`thrown: true`, `verified: held_item_changed` or
  `hand_empty`, `held_item_after`, `thrown_item_world`). After throwing a Remote Explosive you
  hold an `Explosive Detonator` (`detonator_ready: true`): either left-click (`mouse_button
  {button: "left"}`) or pass `detonate: true` so the job waits `detonate_delay_ms` (default
  1200 ms), left-clicks the detonator and verifies it was consumed (`detonated: true`,
  `detonate_verified: detonator_consumed`). Firearms are refused (`shoot` is firearms-only),
  and the detonator itself is not throwable. Example:
  `throw_item {query: "Remote Explosive", x, y, z, detonate: true, detonate_delay_ms: 1500}`.

## Items and interactions

- `list_items` (use `query`/`max_distance`) finds weapons, tools, keys and items; `pick_up_item`
  does the walk/aim/`F`/verify loop for you.
- `list_actions` lists scene interactions (doors, use, containers, dump spots); with
  `include_subactions=true` it adds prompt text (Open/Close/Unlock/Dump/Enter...), action types
  and object positions. `get_interaction_prompt` gives what is in reach right now + the key.
- Context prompts: `F` pick up, `E` open/close/use, `G` hold to dump a dragged body / item use
  panel for the lockpick (then `Enter`), `X` vault, `Q` subdue (mash), `T` take disguise,
  `B` drag/drop body, `C` crouch, `Ctrl` instinct, `Shift` run, `RMB` aim, `LMB` shoot,
  `R` reload, `Tab` inventory.
- While a popup/menu is open the game is paused and gameplay keys do nothing - press
  `Enter`/`Esc` as the prompt says.
- Helpers: `follow_actor {actor_name|actor_id, distance?, run?}` approaches/follows an NPC in
  a straight line (async); `interact_with_current_prompt {max_distance?}` presses the key for
  the current prompt candidate (F/T/B/Q/E, G held for Dump, G then Enter for Unlock);
  `walk_to_xyz {stop_when:"interaction_available"|"pickup_available"}` stops early when the
  prompt is in front; `pick_up_item` verifies the focused prompt belongs to the target
  (`verify_prompt`, default true).
- Playstyle: `set_playstyle {mode:"legit"}` blocks cheat tools for the session
  (`teleport_player`/`teleport_actor`/`kill_actor`/`revive_actor`/`set_disguise`/
  `set_player_invincible`/`subdue_actor{teleport:true}`/`teleport_if_stuck`);
  `get_state.playstyle` shows the mode.
- Screenshots: `screenshot {format:"jpeg", width:960, quality:70}` resizes; `crop:[x,y,w,h]`
  crops; `hide_overlay:true` suppresses the in-game MCP Requests feed for the capture (deferred
  ~2 frames).
- `get_state` adds `menu` (paused/in_gameplay/stage + `open_overlay_guess`), `playstyle`,
  `attempt` (attempt_id / reset reason) and with `include_saves:true` a newest-first list of
  local AutoSave*/QuickSave* slots (timestamps + sizes).
- `get_situation.player.live` reports stance/crouch, movement, dragging body, current job;
  `alerts.attention` exposes live detection meters; nearby items have `in_reach`.
  `get_area_intel.witnesses` adds `active_observers`, `approaching_enforcers`,
  `estimated_safe_window_seconds`, `safe_to` heuristic flags.
- `plan_path`/walk stealth reports include detour breakdown (`plain_path_length`,
  `detour_distance`, `detour_ratio`, `avoided_trespass_edges`, `avoided_stuck_nodes`);
  walks remember stuck waypoints and route around them on re-plan; `blocked_by_trespass`
  includes `blocked_node_position`.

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
