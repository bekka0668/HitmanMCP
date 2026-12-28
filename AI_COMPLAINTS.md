# AI Tester Complaints

Feedback and bug reports from AI agents that played HitmanMCP. Kept separate from `ROADMAP.md` so patterns across different testers can be compared and tracked.

- **Status:** `OPEN` / `PARTIAL` / `FIXED` / `WONTFIX` / `NEEDS-INFO` · **IDs:** `C-xx` (complaint)
- Source reviews live in the local, git-ignored `reviews/` folder (debrief template: `reviews/template.md`).

## Source reviews

| Review | Agent / model | Version | Result | Fun | Reliability | Onboarding | Trust | Again |
|---|---|---|---|---:|---:|---:|---:|---:|
| `reviews/astra 6.3/HitmanMCP-v0.11.0-Debrief.md` | Codex (GPT-6) | 0.11.0 | Official 5★ Silent Assassin, 168,595 pts, 06:24 | 9 | 6 | 8 | 6 | 10 |

Astra 6.3 headline quotes: "70% playing Hitman, 30% debugging a navigation controller"; "an incredibly intelligent ICA handler ... with the motor coordination of a shopping trolley with one broken wheel"; "Agent 47 ... loses a fight against an open door." Trust table: screenshots 10/10, hud_status 8/10, alerts.status 5/10, prompts 5/10, rating heuristic 3/10.

---

## Summary

| ID | Area | Complaint | Severity | By | Status |
|---|---|---|---|---|---|
| C-01 | rating | Subdued (pacified) NPC counted as a kill → false `silent_assassin_lost` | High | astra 6.3 + user | FIXED |
| C-02 | rating | Ledger persisted across save load/attempts (old kills/alarms/elapsed shown while SA indicator green) | Critical | astra 6.3 | FIXED |
| C-03 | rating/alerts | `alerts.status: searching` ambiguous (seen with green SA indicator) and treated as `alarms_or_combat` → heuristic too pessimistic | High | astra 6.3 | FIXED |
| C-04 | rating | Game's actual Silent Assassin eligibility indicator not exposed | High | astra 6.3 | FIXED |
| C-05 | navigation | Door traversal fails after unlocking (garage gate), flips doors, stuck on doorframes; door open state not queryable | High | astra 6.3 | PARTIAL |
| C-06 | prompts | Door "locked" heuristic false positives while HUD shows `E OPEN` / `E CLOSE` | High | astra 6.3 | FIXED |
| C-07 | navigation | Stuck on crates re-picks the same blocked waypoint; staircase recovery slow | High | astra 6.3 | FIXED |
| C-08 | interaction | `pick_up_item` pressed F on Lockpick but took the remote explosive (clustered items, 1.79 m) | High | astra 6.3 | FIXED |
| C-09 | safety | `subdue_actor` defaults to `teleport=true`; wants a legitimate-gameplay-only mode | High | astra 6.3 | FIXED |
| C-10 | navigation | Walk times out while `F PICK UP` is already on screen; movement targets object centres (exit car) | Medium | astra 6.3 | PARTIAL |
| C-11 | errors | Timeout errors have no diagnostics | Medium | astra 6.3 | FIXED |
| C-12 | camera | Camera left pointing at the floor after walks | Medium | astra 6.3 | FIXED |
| C-13 | errors | Paused popup says "unpause with set_paused(false)" instead of "press Enter to dismiss the popup" | Medium | astra 6.3 | FIXED |
| C-14 | interaction | Input accepted ≠ interaction completed (walked off before T applied; 350 ms G-hold did nothing) | Medium | astra 6.3 | FIXED |
| C-15 | UX | No structured menu / save info; loaded a wrong older autosave | Medium | astra 6.3 | PARTIAL |
| C-16 | tooling | Screenshots are 2560×1440 (~251 KB); no width/height/crop/quality params | Medium | astra 6.3 | FIXED |
| C-17 | tooling | MCP Requests overlay is baked into every screenshot | Medium | astra 6.3 | FIXED |
| C-18 | navigation | Trespass avoidance rejects plausible dock/ramp routes; doesn't say clearly which node blocks | Medium | astra 6.3 | FIXED |
| C-19 | navigation | Stealth detours unintuitive (walked back toward garage); wants cost breakdown | Medium | astra 6.3 | FIXED |
| C-20 | performance | Initial `get_situation` slow (~4.2 s) and slower around outfit changes | Low | astra 6.3 | FIXED |
| C-21 | items | Untranslated item titles (`…_poisonable_redwineglass_title`) | Low | astra 6.3 | PARTIAL |
| C-22 | actors | Placeholder actors (`John Doe / Fix me!`, `Jane Doe / NoName` at 0,0,-50) clutter `get_actors` | Low | astra 6.3 | FIXED |
| C-23 | actions | `list_actions`: generic "Press Button" names, some entries missing a top-level position | Low | astra 6.3 | FIXED |
| C-24 | feature | Higher-level helpers: `look_at_actor/xyz`, `walk_through_door`, `follow_actor`, `interact_with_current_prompt`, interaction-aware stop | — | astra 6.3 | FIXED |
| C-25 | feature | Area intel time dimension: approaching enforcers, active observers, `estimated_safe_window_seconds` | — | astra 6.3 | FIXED |
| C-26 | feature | More live state: current interaction/animation, standing/crouching/blocked, who is detecting you + progress, door open, item in interaction range | — | astra 6.3 | PARTIAL |

## Fix status (dev passes, shipped in v0.11.1)

Verified live on Freeform Training (test_fixes 17/17, test_v010 21/21, test_v09 28/28, test_v08 27/27):
- **C-01 FIXED** - `ActorLifeStatus()` checks `IsPacified()` before `IsAlive()`; subdue -> `status: "unconscious", dead: false, pacified: true`, `non_target_knockouts: 1`, `non_target_kills: 0`, rating stays clean. `get_actors`/`get_actor` also report `status` and no longer say `dead: true` for unconscious actors. Hiding an unconscious body keeps kills=0.
- **C-02 FIXED** - frame tick watches `ESceneLoadingStage`; any loading screen/scene unload (save load, autosave load, restart, exit to menu) marks the ledger stale even if no tool was called during it. Next observation resets the ledger, increments `run.attempt_id`, records `run.ledger_reset_reason`. Actor alive-again detection now covers pacified->alive too. Verified mission restart: attempt 1->2, knockouts 1->0, reset reason `scene_reloaded_or_loading_screen`.
- **C-03 FIXED** - `searching` (AI status or HUD 4/6/13) is now only a warning `searching_or_investigating_seen`; hard violations require hunted/combat/HUD 7-11 (alarms) or compromised/spotted/identity-known (spotted). `alarms_or_combat` no longer fires on Searching alone.
- **C-06 PARTIAL** - prompt reader skips a stale `Unlock` subaction when the same action also has Open/Close and ranks Unlock below Open/Close; walk failure message now inspects the prompt reader and distinguishes Unlock / Open-Close (already open or wrong side) / no prompt instead of always saying LOCKED.
- **C-08 FIXED** - `pick_up_item` verifies the focused pickup candidate belongs to the requested item before pressing F (`verify_prompt`, default true) and refuses with the focused item's name/id instead of grabbing a clustered neighbour. Verified Lockpick still picked cleanly.
- **C-09 PARTIAL** - `subdue_actor` now defaults to `teleport: false` (legit/no-move default); teleport is an explicit opt-in cheat. Full session-wide legitimate-only profile still open.
- **C-10 PARTIAL** - new `stop_when` on walk_to_xyz (`interaction_available` / `pickup_available`, optional `stop_when_target_id`); `pick_up_item` walk now stops when the target's Pick up prompt is in front (~1.55 m) instead of walking into the item/table.
- **C-11 FIXED** - timeout error now includes player position, distance_remaining_xy, waypoint i/n, stuck/door attempts, last_progress_ms and recovery hint. Verified via 100 ms walk timeout.
- **C-12 FIXED** - after non-aim steps (walk/pickup/disguise/drag/dump) the camera pitch is nudged up if it is steeper than -25 deg (skipped while dragging so the drag is not disturbed). Verified aim-down forward.z -0.86 -> -0.14 after a walk.
- **C-13 FIXED** - paused error now says a tutorial popup/pause menu/dialog is probably open, press Enter to dismiss (Esc for menus), and only use set_paused(false) if you paused with set_paused(true).
- **C-16 FIXED** - screenshot accepts width/height (bilinear resize, aspect kept when one omitted) and crop ([x,y,w,h] or {x,y,width,height}, or crop_x/y/w/h); result reports source_width/height, cropped, scaled. Verified 640-wide JPEG ~20 KB and 200x150 crop.
- **C-21 PARTIAL** - localization keys like `<guid>_poisonable_redwineglass_title` are prettified to "Poisonable Redwineglass" in list_items/get_situation/prompts (title_raw kept); real localized strings still need a string-table source.
- **C-22 FIXED** - placeholder actors (John Doe / Jane Doe / Fix me!/NoName outfits) are filtered out of get_actors, get_situation, get_area_intel, find_subdue_targets and the mission ledger by default; get_actors has include_placeholders=true to see them. Verified 83 real actors vs 16 hidden placeholders.
- **C-23 PARTIAL** - list_actions now falls back to the 3D prompt position / subaction context position when the action object has no spatial position, so every entry with a locatable prompt has a top-level position. Semantic action names still open.
- **C-24 PARTIAL** - embedded instructions and playbook now point at `aim_at {x,y,z}|{actor_name,part}` and `get_area_intel`, `subdue_actor` legit default, and the rating/ledger details. Dedicated helpers (walk_through_door/follow_actor) still open.


### Second dev pass (all remaining complaints, shipped in v0.11.1)

Verified live on Freeform Training: tool count 65, SA HUD indicator flips on non-target kill, saves list 32 slots, screenshot hide_overlay visually clean, follow_actor reached Ewan, interact_with_current_prompt pressed F, legit mode blocks kill_actor/subdue teleport, plan_path detour fields, pick_up_item still picks Lockpick with prompt verification, exact map disk cache hit (get_situation 67 ms).

- **C-04 FIXED** - reverse-engineered the game's own HUD Silent Assassin indicator: `ZHUDSilentAssassinOptionController` (vtable RVA 0x1EBEF78, subobject vtable 0x1EBEF40; +0x58 = live eligible bool, +0x40..+0x43 component flags). NativeState scans for the object in the background (validated), exposes `get_situation.silent_assassin` and `get_mission_status.rating.game_indicator`; when available `rating.rating_source = "game_hud_indicator"` and `rating`/`silent_assassin_possible` follow the game flag instead of the heuristic. Verified eligible=true at clean start, flips to false with `violation_flag=true` after killing non-target Ewan.
- **C-05 PARTIAL** - door assist now waits 1.4 s after pressing E for the door/gate animation, never re-presses the same door for 20 s (prevents toggling an already-open door closed), and the failure message inspects the prompt reader (Unlock vs Open/Close vs none) instead of always saying LOCKED. Full reliable traversal of every gate/doorframe not exhaustively verified.
- **C-06 FIXED** - prompt reader now evaluates each subaction's `usable_condition` entity (`ZValueBool_Operation_Signal.m_bValue` via new ReflectionTools::TryReadBoolProperty) and skips unusable subactions, plus suppresses stale Unlock when Open/Close exists and ranks Unlock lower. On the closed gate only 'Open' is listed (stale Unlock filtered out).
- **C-07 FIXED** - walk controller records the waypoint where it got stuck and passes it as avoid point (radius 1 m) on the next re-plan; A* skips nodes near avoid points (goal nodes allowed) and reports `avoided_stuck_nodes`. If avoiding leaves no route it retries without the avoid list.
- **C-09 FIXED** - `set_playstyle {mode:"legit"|"standard"|"cheats"}` (session-wide, `get_state.playstyle`): legit rejects teleport_player, teleport_actor, kill_actor, revive_actor, set_disguise, set_player_invincible, subdue_actor teleport=true and teleport_if_stuck with `blocked_by_playstyle`. subdue_actor default remains teleport=false.
- **C-10 PARTIAL** - stop_when on walk_to_xyz (`interaction_available` / `pickup_available` + `stop_when_target_id`); pick_up_item walk stops as soon as the target's Pick up prompt is in front (~1.55 m). Navigation still targets given coordinates (agents choose adjacent floor spots; list_actions/get_interaction_prompt provide positions).
- **C-14 FIXED** - interaction results now carry explicit verification: take_disguise {changed, verified:"outfit_key_changed", input_accepted}, drag_body {dragging, verified:"is_being_dragged"}, pick_up {picked, prompt_verified, verified}, dump {hidden, verified}; jobs wait for the live state change rather than just the key press.
- **C-15 PARTIAL** - get_state adds `menu` {paused, in_gameplay, stage_name, open_overlay_guess}, `playstyle`, `attempt` {attempt_id, ledger_reset_reason} and `include_saves:true` lists AutoSave*/QuickSave* slots newest-first with modified time/size/path/steam_user (verified 32 slots). Exact active-menu/selected-option text and save metadata inside the encrypted save are still not read.
- **C-17 FIXED** - screenshot {hide_overlay:true} suppresses the in-game MCP Requests overlay for ~450 ms and defers the capture by ~140 ms (2-frame promise deferral in HitmanMCP, no game-thread block); verified the saved image has the overlay gone while normal screenshots keep it.
- **C-18 FIXED** - blocked_by_trespass responses already name the first blocked node coordinates and skipped edge count; now also expose structured `blocked_node_position` and `avoided_trespass_edges` in plan_path/walk stealth reports.
- **C-19 FIXED** - stealth report adds `plain_path_length`, `detour_distance`, `detour_ratio`, `avoided_trespass_edges`, `avoided_stuck_nodes`, and a warning when detour ratio > 1.25 and > 2 m explaining stealth/trespass/stuck reasons + exposure score. Verified plan_path: 52.9 m vs 39.7 m shortest (x1.33) with warning.
- **C-20 FIXED** - exact zone map now built with a worker pool (up to 8 threads; native tree warmed up on game thread), cached in memory and on disk under Retail\\mods\\HitmanMCP_cache keyed by grid geometry hash + outfit, and prefetched by set_disguise (`trespass_map_prefetched`, `trespass_map_build_ms`). First build 8.2 s -> ~1.7-1.9 s; cached load then get_situation ~40-67 ms.
- **C-21 PARTIAL** - raw localization keys are prettified in list_items/get_situation/prompts (title_raw preserved); real string-table lookup still not available.
- **C-23 FIXED** - list_actions adds top-level `prompt` and `description` from its subactions (Open/Close/Unlock/etc instead of generic names), positions fall back to prompt position / subaction context, and include_subactions adds condition entities.
- **C-24 FIXED** - aim_at already covered look_at_actor/xyz (now front-loaded in instructions/playbook); added follow_actor (async straight-line approach/follow with stuck recovery), interact_with_current_prompt (presses current prompt key, holds G for Dump, G+Enter for Unlock), walk_to_xyz stop_when interaction-aware stop; door traversal is integrated in walk_to_xyz open_doors.
- **C-25 FIXED** - frame-tick actor motion tracker (velocity/closing speed); get_area_intel.witnesses adds active_observers, occluded_observers, approaching_enforcers (closing speed/ETA), estimated_safe_window_seconds (linear motion + fixed facing, 0 if in cone now, null if none predicted within 12 s) and safe_to {subdue, change_disguise, poison, heuristic}; actors_within_radius adds approaching/closing_speed_mps/speed_mps.
- **C-26 PARTIAL** - get_situation.player.live adds stance/crouched heuristic, velocity/moving, movement flags, dragging_body(+name), current_job; alerts adds counts.unconscious_witnesses/alertable_* and attention meters (raw scale); nearby items add in_reach (~1.6 m) and prompt entries in_interaction_reach; get_area_intel adds per-observer active list. Exact HUD prompt focus, current animation name and physical door-open state remain unexposed (door state needs another engine RE).

---

## Details

### C-01 — Subdued (pacified) NPC counted as a kill → false `silent_assassin_lost`
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bug 2) + user report
- **Symptom:** after subdue + hide a non-target (Ewan Roberts, Freeform), `get_mission_status` reports `rating: "silent_assassin_lost"`, `violations: ["non_target_killed"]`, `non_target_kills: 1`, `non_target_knockouts: 0`.
- **Evidence it is a false positive:** actor record after subdue is `alive: false, dead: true, pacified: true, hp: 100`; the HUD still offered `Q SNAP NECK` (unconscious-only prompt); no neck snap was triggered; game SA indicator was green.
- **Root cause** (`Src/GameplayTools.cpp`, `ObserveMissionRun`): `const int s_Status = !s_A.m_Alive ? 2 : (s_A.m_Actor->IsPacified() ? 1 : 0);` — for a pacified actor `ZActor::IsAlive()` is false too (and `IsDead()` is true while `IsPacified()` is true), so a knockout is recorded as a death.
- **Same bug in** `ToolGetMissionStatus` target list: `s_DeadNow = !s_A.m_Alive; s_PacifiedNow = s_A.m_Alive && IsPacified();` → an unconscious target shows `status: "dead"`.
- **Fix:** classify **pacified first**: `IsPacified() -> 1 (unconscious)`, else `!m_Alive -> 2 (dead)`, else `0 (alive)`; apply in both places, audit other `!m_Alive => dead` assumptions.
- **Regression test:** `subdue_actor` a non-target → `non_target_kills: 0`, `non_target_knockouts: 1`, `violations: []`; `kill_actor` another non-target → `non_target_kills: 1`, `violations: ["non_target_killed"]`.

### C-02 — Mission ledger persisted across save load / attempts
- **Severity:** Critical · **Status:** FIXED · **By:** astra 6.3 (Bug 1)
- **Symptom:** after loading an earlier Freeform autosave, `get_mission_status` returned `elapsed_ms: 490313`, `non_target_killed_names: ["Ewan Roberts"]`, `non_target_kills: 1`, `violations: ["non_target_killed", "alarms_or_combat"]`, `rating: "silent_assassin_lost"` while the game's own SA indicator was green and the loaded autosave belonged to a different attempt.
- **Notes:** could be (a) load-game does not trigger the current reset heuristic (scene-entity / reasoning-grid identity, dead→alive actor) — e.g. same scene object/grid reused across save loads, or the loaded save already had Ewan pacified (see C-01) so no dead→alive transition; (b) the save was the same attempt as when Ewan was subdued. Needs a live check: kill/pacify a non-target, load an autosave from before it, call `get_mission_status`.
- **Fix direction:** mission-instance / attempt identifier that changes on restart, save load and mission transitions (e.g. scene load counter + save-load event); reset (or restore) the ledger; expose `attempt_id` / `ledger_started_at` in `run`.

### C-03 — `searching` is ambiguous and treated as an SA violation
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bugs 15, 16)
- **Symptom:** `alerts.status: "searching"` appeared several times (near other NPCs, approaching Ritter, outside the bathroom) while the game's SA indicator stayed green; the rating heuristic turns any observed `searching` into `alarms_or_combat`.
- **Point:** "Nearby NPC alert / NPC investigating an event / Agent 47 personally compromised" are different things. Hitman scoring also has exceptions (accident kills, poison, target witnesses).
- **Fix direction:** don't classify `searching` alone as a hard SA violation (or downgrade to `at_risk` warning unless body found / spotted / combat evidence); expose the real SA indicator (C-04).

### C-04 — Game's real Silent Assassin eligibility indicator not exposed
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bug 16, §4)
- **Ask:** read the actual in-game SA indicator (green crossed-pistols icon / rating eligibility state) so `get_mission_status.rating` is exact instead of a heuristic. Reviewer relied on the icon + results screen (final result was official SA).
- Related: v0.12 "Real rating / SA violation RE" in ROADMAP.

### C-05 — Door traversal unreliable
- **Severity:** High · **Status:** PARTIAL · **By:** astra 6.3 (Bug 4)
- **Symptom:** after legitimately unlocking the garage gate, `walk_to_xyz` still failed to cross it: `Stuck at (-40.737114, -3.117628, 0.492557) while pathfinding near waypoint 1/9 at (-40.475002, -0.225006, 0.550001) … A door was nearby and E was pressed 2 time(s) … without getting through - it is probably LOCKED.` It opened/closed doors while trying to recover. Similar inside the yacht and at a lower-deck doorframe.
- **Ask:** dedicated door traversal: approach correct side, determine actual open state, open once, wait for animation, walk through the centre, verify crossing. Also queries for whether a nearby door is physically open.

### C-06 — Door "locked" false positives
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bug 3)
- **Symptom:** `get_interaction_prompt` reported "Door (locked - use the lockpick from the item panel or find a key)" while the screenshot showed `E OPEN`, and later `E CLOSE`; happened multiple times, also after a successful lockpick.
- **Impact:** couldn't tell whether navigation failed due to a lock or being physically stuck.

### C-07 — Stuck on static obstacles / same blocked waypoint / stairs
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bugs 5, 6)
- **Symptom:** crates at the dock: two attempts both routed to the same blocked waypoint `(-17.525, -42.525, 0.55)`; recovery by manual sidestep did not change the plan. Staircase escape: stuck at `(-7.757, -12.493, 4.325)` near a stair waypoint; manual camera rotate + W for 1.7 s solved it after the controller had spent much longer.
- **Ask:** remember failed edges/waypoints for a cooldown and exclude them from replanning; better staircase/narrow-passage handling.

### C-08 — `pick_up_item` pressed F on the wrong clustered item
- **Severity:** High · **Status:** FIXED · **By:** astra 6.3 (Bugs 8, 9)
- **Symptom:** `pick_up_item {query:"Lockpick", walk:true, run:true, stealth:false, tolerance:1.15}` → "Pressed F 4 times while looking at 'Lockpick' (1.788771 m away) but the item was not picked up." Screenshot showed the remote explosive was picked up instead. `{query:"Lockpick", walk:false}` from closer (1.26 m) worked.
- **Ask:** verify the focused prompt before pressing F (stop at the prompt 'F PICK UP / LOCKPICK'); treat interaction availability, not just distance, as the success condition; don't spam F on a cluster. Accidental illegal-item pickup is a real risk.

### C-09 — `subdue_actor` teleport default & legitimate-only mode
- **Severity:** High (usability/safety) · **Status:** FIXED · **By:** astra 6.3 (§1 Q1, §5 Q4)
- **Symptom:** `subdue_actor` defaults to `teleport: true`; the reviewer feared using the obvious stealth tool in a no-cheat run and subdued manually with Q. Wants a session-wide `legitimate_gameplay_only` mode that disables/disallows cheats (`kill_actor`, teleports, `set_disguise`, `set_player_invincible`, `revive_actor`) and compound tools that teleport.
- Related: ROADMAP "Tool profiles (observe / standard / cheats)".

### C-10 — Interaction-aware navigation
- **Severity:** Medium · **Status:** PARTIAL · **By:** astra 6.3 (Bugs 11, 12)
- **Symptom:** `pick_up_item` walk timed out after 5 s while the screenshot already showed `F PICK UP / EMETIC RAT POISON`; same at the mission exit (walk timed out ~1 m from the exit button). Navigation also walked into the exit car because it targets the object centre instead of a usable standing position beside it.
- **Ask:** stop the walk as soon as the desired interaction prompt is available; approach adjacent standing positions; `stop_when: interaction_available` style option.

### C-11 — Timeout errors lack diagnostics
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 10)
- **Symptom:** `Step 1 failed: Step 'walk_xyz' timed out after 11000 ms.` was called the worst error message. Wants structured info: `reason`, `distance_remaining`, `last_progress_ms`, waypoint index/count, suggested recovery.

### C-12 — Camera left pointing at the floor
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 7)
- **Symptom:** after many `walk_to_xyz` calls, screenshots were almost top-down (`forward.z ≈ -0.895`); the reviewer repeatedly had to move the mouse up to restore a usable view. Ask: keep/restore sensible third-person pitch during and after walks.

### C-13 — Paused-popup error recommends `set_paused(false)`
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 20)
- **Symptom:** after picking up rat poison a tutorial popup paused the game; `walk_to_xyz` failed with "The game is paused; unpause it with set_paused(false) before walking." The normal fix is pressing Enter to dismiss the popup. Wants the message to say so (a tutorial/menu may be open → inspect screen / press Enter) and not push a cheat first.

### C-14 — Input accepted ≠ interaction completed
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 22)
- **Symptom:** walked away after pressing T on the subdued engineer — next screenshot showed the training suit still on; had to walk back and retry. Holding G for 350 ms at the locked gate did nothing; a longer hold worked. Wants explicit stages: input accepted / released / interaction started / completed / failed. Also "reliable animation completion detection".

### C-15 — No structured menu / save information
- **Severity:** Medium · **Status:** PARTIAL · **By:** astra 6.3 (Bugs 21, 26)
- **Symptom:** loading from the pause menu was screenshot-driven; accidentally opened NVIDIA Highlights, Load instead of Save; loaded an older autosave from a previous attempt (discovered only from surroundings/NPC state/elapsed time).
- **Ask:** reliable active-menu / selected-option / transition info; a save list with mission name, timestamp, outfit, elapsed time, objectives; expose a save/attempt identity.

### C-16 — Screenshots too large for agents
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 23)
- **Symptom:** 2560×1440 JPEG ~251 KB; the reviewer wrote a resize workflow to 768×432 previews. Ask: native `width`/`height`/crop/quality params (`{"format":"jpeg","width":960,"quality":70,"save":false}`), optional HUD crop.

### C-17 — MCP Requests overlay baked into screenshots
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 24)
- **Symptom:** the translucent in-game request feed covered the upper-left of every screenshot (objectives, menus, prompts). Ask: an option to exclude the overlay from captures while keeping it on screen for the human.

### C-18 — Trespass avoidance rejects plausible routes
- **Severity:** Medium (uncertain) · **Status:** FIXED · **By:** astra 6.3 (Bug 13)
- **Symptom:** `No route avoiding trespass-zone (ZTrespassingRuleEntity) nav nodes for your current outfit` while trying to reach parts of the dock / loading ramp; `allow_trespass:true` gave routes the agent could walk without losing SA. Reviewer couldn't tell whether zone data was wrong or the route really crossed restricted nodes; wants clearer info about the exact blocking node/segment.

### C-19 — Stealth detours unintuitive
- **Severity:** Medium · **Status:** FIXED · **By:** astra 6.3 (Bug 14)
- **Symptom:** heading to the yacht after the garage, the stealth route turned back toward the garage gate; reviewer cancelled and used an intermediate destination. Ask: cost breakdown (distance, exposure, trespass, obstacle penalties) in the report or warnings when a big detour is chosen.

### C-20 — Slow first `get_situation`
- **Severity:** Low · **Status:** FIXED · **By:** astra 6.3 (Bug 25)
- **Symptom:** first `get_situation` ~4.2 s, slower around outfit changes (probably the first exact-zone labelling of all nav nodes + HUD scan). Ask: readiness indicator / reduce first-call cost.

### C-21 — Untranslated item titles
- **Severity:** Low · **Status:** PARTIAL · **By:** astra 6.3 (Bug 17)
- **Symptom:** `list_items` showed `['1374a658-91d2-4abd-b339-28c7835467e8_poisonable_redwineglass_title']` while the prompt showed "Glass of Red Wine". Resolve display names from the localized string table.

### C-22 — Placeholder actors in `get_actors`
- **Severity:** Low · **Status:** FIXED · **By:** astra 6.3 (Bug 18)
- **Symptom:** `John Doe | Fix me! | 0,0,-50` and `Jane Doe | NoName | 0,0,-50` clutter actor lists. Exclude by default; add `include_inactive`.

### C-23 — `list_actions` naming / missing positions
- **Severity:** Low · **Status:** FIXED · **By:** astra 6.3 (Bug 19)
- **Symptom:** many entries named just `closedoor Press Button`, `opendoor Press Button`, `use Press Button`, `pickup Press Button`, `clothbundle`; some entries had no top-level position (broke the agent's helper). Wanted semantic names (e.g. "Crew disguise" instead of `clothbundle`).

### C-24 — Higher-level helper requests (feature)
- **By:** astra 6.3 (§2 Q3, §4 Q4)
- `look_at_actor(name)` / `look_at_xyz(x,y,z)` (camera aiming helper, the agent built its own with `get_camera` + trig + mouse deltas), `walk_through_door`, `follow_actor(actor_id, distance=5)`, `interact_with_current_prompt()`, and a goal-style navigation call: `{destination:{type:"item", name:"…"}, movement:"legitimate", stealth:true, avoid_enforcers:true, stop_when:"interaction_available", automatic_recovery:true}`.

### C-25 — Area intel time dimension (feature)
- **By:** astra 6.3 (§4 Q2)
- Wants to know not just who sees you now but what is coming: `active_observers`, `approaching_enforcers`, `estimated_safe_window_seconds`, `safe_to_subdue/change_disguise/poison`. "Knowing nobody sees me right now is useful. Knowing somebody will turn around in two seconds is much better."

### C-26 — More live state in `get_situation` (feature)
- **By:** astra 6.3 (§4 Q2)
- Actual current HUD interaction; actual SA indicator colour; current animation/interaction; standing/crouching/blocked; which NPC is actively detecting you + detection progress; whether a nearby door is physically open; whether an item is in legitimate interaction range; concise list of available contextual actions.

---

## Cross-tester patterns

- *(empty — fill in as more reviews come in)*
