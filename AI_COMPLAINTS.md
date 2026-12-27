# AI Tester Complaints

Feedback and bug reports from AI agents that played HitmanMCP. Kept separate from `ROADMAP.md` so patterns across different testers can be compared and tracked.

- **Status:** `OPEN` / `FIXED` / `WONTFIX` / `NEEDS-INFO` · **IDs:** `C-xx` (complaint)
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
| C-01 | rating | Subdued (pacified) NPC counted as a kill → false `silent_assassin_lost` | High | astra 6.3 + user | OPEN |
| C-02 | rating | Ledger persisted across save load/attempts (old kills/alarms/elapsed shown while SA indicator green) | Critical | astra 6.3 | OPEN |
| C-03 | rating/alerts | `alerts.status: searching` ambiguous (seen with green SA indicator) and treated as `alarms_or_combat` → heuristic too pessimistic | High | astra 6.3 | OPEN |
| C-04 | rating | Game's actual Silent Assassin eligibility indicator not exposed | High | astra 6.3 | OPEN |
| C-05 | navigation | Door traversal fails after unlocking (garage gate), flips doors, stuck on doorframes; door open state not queryable | High | astra 6.3 | OPEN |
| C-06 | prompts | Door "locked" heuristic false positives while HUD shows `E OPEN` / `E CLOSE` | High | astra 6.3 | OPEN |
| C-07 | navigation | Stuck on crates re-picks the same blocked waypoint; staircase recovery slow | High | astra 6.3 | OPEN |
| C-08 | interaction | `pick_up_item` pressed F on Lockpick but took the remote explosive (clustered items, 1.79 m) | High | astra 6.3 | OPEN |
| C-09 | safety | `subdue_actor` defaults to `teleport=true`; wants a legitimate-gameplay-only mode | High | astra 6.3 | OPEN |
| C-10 | navigation | Walk times out while `F PICK UP` is already on screen; movement targets object centres (exit car) | Medium | astra 6.3 | OPEN |
| C-11 | errors | Timeout errors have no diagnostics | Medium | astra 6.3 | OPEN |
| C-12 | camera | Camera left pointing at the floor after walks | Medium | astra 6.3 | OPEN |
| C-13 | errors | Paused popup says "unpause with set_paused(false)" instead of "press Enter to dismiss the popup" | Medium | astra 6.3 | OPEN |
| C-14 | interaction | Input accepted ≠ interaction completed (walked off before T applied; 350 ms G-hold did nothing) | Medium | astra 6.3 | OPEN |
| C-15 | UX | No structured menu / save info; loaded a wrong older autosave | Medium | astra 6.3 | OPEN |
| C-16 | tooling | Screenshots are 2560×1440 (~251 KB); no width/height/crop/quality params | Medium | astra 6.3 | OPEN |
| C-17 | tooling | MCP Requests overlay is baked into every screenshot | Medium | astra 6.3 | OPEN |
| C-18 | navigation | Trespass avoidance rejects plausible dock/ramp routes; doesn't say clearly which node blocks | Medium | astra 6.3 | OPEN |
| C-19 | navigation | Stealth detours unintuitive (walked back toward garage); wants cost breakdown | Medium | astra 6.3 | OPEN |
| C-20 | performance | Initial `get_situation` slow (~4.2 s) and slower around outfit changes | Low | astra 6.3 | OPEN |
| C-21 | items | Untranslated item titles (`…_poisonable_redwineglass_title`) | Low | astra 6.3 | OPEN |
| C-22 | actors | Placeholder actors (`John Doe / Fix me!`, `Jane Doe / NoName` at 0,0,-50) clutter `get_actors` | Low | astra 6.3 | OPEN |
| C-23 | actions | `list_actions`: generic "Press Button" names, some entries missing a top-level position | Low | astra 6.3 | OPEN |
| C-24 | feature | Higher-level helpers: `look_at_actor/xyz`, `walk_through_door`, `follow_actor`, `interact_with_current_prompt`, interaction-aware stop | — | astra 6.3 | OPEN |
| C-25 | feature | Area intel time dimension: approaching enforcers, active observers, `estimated_safe_window_seconds` | — | astra 6.3 | OPEN |
| C-26 | feature | More live state: current interaction/animation, standing/crouching/blocked, who is detecting you + progress, door open, item in interaction range | — | astra 6.3 | OPEN |

---

## Details

### C-01 — Subdued (pacified) NPC counted as a kill → false `silent_assassin_lost`
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bug 2) + user report
- **Symptom:** after subdue + hide a non-target (Ewan Roberts, Freeform), `get_mission_status` reports `rating: "silent_assassin_lost"`, `violations: ["non_target_killed"]`, `non_target_kills: 1`, `non_target_knockouts: 0`.
- **Evidence it is a false positive:** actor record after subdue is `alive: false, dead: true, pacified: true, hp: 100`; the HUD still offered `Q SNAP NECK` (unconscious-only prompt); no neck snap was triggered; game SA indicator was green.
- **Root cause** (`Src/GameplayTools.cpp`, `ObserveMissionRun`): `const int s_Status = !s_A.m_Alive ? 2 : (s_A.m_Actor->IsPacified() ? 1 : 0);` — for a pacified actor `ZActor::IsAlive()` is false too (and `IsDead()` is true while `IsPacified()` is true), so a knockout is recorded as a death.
- **Same bug in** `ToolGetMissionStatus` target list: `s_DeadNow = !s_A.m_Alive; s_PacifiedNow = s_A.m_Alive && IsPacified();` → an unconscious target shows `status: "dead"`.
- **Fix:** classify **pacified first**: `IsPacified() -> 1 (unconscious)`, else `!m_Alive -> 2 (dead)`, else `0 (alive)`; apply in both places, audit other `!m_Alive => dead` assumptions.
- **Regression test:** `subdue_actor` a non-target → `non_target_kills: 0`, `non_target_knockouts: 1`, `violations: []`; `kill_actor` another non-target → `non_target_kills: 1`, `violations: ["non_target_killed"]`.

### C-02 — Mission ledger persisted across save load / attempts
- **Severity:** Critical · **Status:** OPEN · **By:** astra 6.3 (Bug 1)
- **Symptom:** after loading an earlier Freeform autosave, `get_mission_status` returned `elapsed_ms: 490313`, `non_target_killed_names: ["Ewan Roberts"]`, `non_target_kills: 1`, `violations: ["non_target_killed", "alarms_or_combat"]`, `rating: "silent_assassin_lost"` while the game's own SA indicator was green and the loaded autosave belonged to a different attempt.
- **Notes:** could be (a) load-game does not trigger the current reset heuristic (scene-entity / reasoning-grid identity, dead→alive actor) — e.g. same scene object/grid reused across save loads, or the loaded save already had Ewan pacified (see C-01) so no dead→alive transition; (b) the save was the same attempt as when Ewan was subdued. Needs a live check: kill/pacify a non-target, load an autosave from before it, call `get_mission_status`.
- **Fix direction:** mission-instance / attempt identifier that changes on restart, save load and mission transitions (e.g. scene load counter + save-load event); reset (or restore) the ledger; expose `attempt_id` / `ledger_started_at` in `run`.

### C-03 — `searching` is ambiguous and treated as an SA violation
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bugs 15, 16)
- **Symptom:** `alerts.status: "searching"` appeared several times (near other NPCs, approaching Ritter, outside the bathroom) while the game's SA indicator stayed green; the rating heuristic turns any observed `searching` into `alarms_or_combat`.
- **Point:** "Nearby NPC alert / NPC investigating an event / Agent 47 personally compromised" are different things. Hitman scoring also has exceptions (accident kills, poison, target witnesses).
- **Fix direction:** don't classify `searching` alone as a hard SA violation (or downgrade to `at_risk` warning unless body found / spotted / combat evidence); expose the real SA indicator (C-04).

### C-04 — Game's real Silent Assassin eligibility indicator not exposed
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bug 16, §4)
- **Ask:** read the actual in-game SA indicator (green crossed-pistols icon / rating eligibility state) so `get_mission_status.rating` is exact instead of a heuristic. Reviewer relied on the icon + results screen (final result was official SA).
- Related: v0.12 "Real rating / SA violation RE" in ROADMAP.

### C-05 — Door traversal unreliable
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bug 4)
- **Symptom:** after legitimately unlocking the garage gate, `walk_to_xyz` still failed to cross it: `Stuck at (-40.737114, -3.117628, 0.492557) while pathfinding near waypoint 1/9 at (-40.475002, -0.225006, 0.550001) … A door was nearby and E was pressed 2 time(s) … without getting through - it is probably LOCKED.` It opened/closed doors while trying to recover. Similar inside the yacht and at a lower-deck doorframe.
- **Ask:** dedicated door traversal: approach correct side, determine actual open state, open once, wait for animation, walk through the centre, verify crossing. Also queries for whether a nearby door is physically open.

### C-06 — Door "locked" false positives
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bug 3)
- **Symptom:** `get_interaction_prompt` reported "Door (locked - use the lockpick from the item panel or find a key)" while the screenshot showed `E OPEN`, and later `E CLOSE`; happened multiple times, also after a successful lockpick.
- **Impact:** couldn't tell whether navigation failed due to a lock or being physically stuck.

### C-07 — Stuck on static obstacles / same blocked waypoint / stairs
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bugs 5, 6)
- **Symptom:** crates at the dock: two attempts both routed to the same blocked waypoint `(-17.525, -42.525, 0.55)`; recovery by manual sidestep did not change the plan. Staircase escape: stuck at `(-7.757, -12.493, 4.325)` near a stair waypoint; manual camera rotate + W for 1.7 s solved it after the controller had spent much longer.
- **Ask:** remember failed edges/waypoints for a cooldown and exclude them from replanning; better staircase/narrow-passage handling.

### C-08 — `pick_up_item` pressed F on the wrong clustered item
- **Severity:** High · **Status:** OPEN · **By:** astra 6.3 (Bugs 8, 9)
- **Symptom:** `pick_up_item {query:"Lockpick", walk:true, run:true, stealth:false, tolerance:1.15}` → "Pressed F 4 times while looking at 'Lockpick' (1.788771 m away) but the item was not picked up." Screenshot showed the remote explosive was picked up instead. `{query:"Lockpick", walk:false}` from closer (1.26 m) worked.
- **Ask:** verify the focused prompt before pressing F (stop at the prompt 'F PICK UP / LOCKPICK'); treat interaction availability, not just distance, as the success condition; don't spam F on a cluster. Accidental illegal-item pickup is a real risk.

### C-09 — `subdue_actor` teleport default & legitimate-only mode
- **Severity:** High (usability/safety) · **Status:** OPEN · **By:** astra 6.3 (§1 Q1, §5 Q4)
- **Symptom:** `subdue_actor` defaults to `teleport: true`; the reviewer feared using the obvious stealth tool in a no-cheat run and subdued manually with Q. Wants a session-wide `legitimate_gameplay_only` mode that disables/disallows cheats (`kill_actor`, teleports, `set_disguise`, `set_player_invincible`, `revive_actor`) and compound tools that teleport.
- Related: ROADMAP "Tool profiles (observe / standard / cheats)".

### C-10 — Interaction-aware navigation
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bugs 11, 12)
- **Symptom:** `pick_up_item` walk timed out after 5 s while the screenshot already showed `F PICK UP / EMETIC RAT POISON`; same at the mission exit (walk timed out ~1 m from the exit button). Navigation also walked into the exit car because it targets the object centre instead of a usable standing position beside it.
- **Ask:** stop the walk as soon as the desired interaction prompt is available; approach adjacent standing positions; `stop_when: interaction_available` style option.

### C-11 — Timeout errors lack diagnostics
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 10)
- **Symptom:** `Step 1 failed: Step 'walk_xyz' timed out after 11000 ms.` was called the worst error message. Wants structured info: `reason`, `distance_remaining`, `last_progress_ms`, waypoint index/count, suggested recovery.

### C-12 — Camera left pointing at the floor
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 7)
- **Symptom:** after many `walk_to_xyz` calls, screenshots were almost top-down (`forward.z ≈ -0.895`); the reviewer repeatedly had to move the mouse up to restore a usable view. Ask: keep/restore sensible third-person pitch during and after walks.

### C-13 — Paused-popup error recommends `set_paused(false)`
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 20)
- **Symptom:** after picking up rat poison a tutorial popup paused the game; `walk_to_xyz` failed with "The game is paused; unpause it with set_paused(false) before walking." The normal fix is pressing Enter to dismiss the popup. Wants the message to say so (a tutorial/menu may be open → inspect screen / press Enter) and not push a cheat first.

### C-14 — Input accepted ≠ interaction completed
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 22)
- **Symptom:** walked away after pressing T on the subdued engineer — next screenshot showed the training suit still on; had to walk back and retry. Holding G for 350 ms at the locked gate did nothing; a longer hold worked. Wants explicit stages: input accepted / released / interaction started / completed / failed. Also "reliable animation completion detection".

### C-15 — No structured menu / save information
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bugs 21, 26)
- **Symptom:** loading from the pause menu was screenshot-driven; accidentally opened NVIDIA Highlights, Load instead of Save; loaded an older autosave from a previous attempt (discovered only from surroundings/NPC state/elapsed time).
- **Ask:** reliable active-menu / selected-option / transition info; a save list with mission name, timestamp, outfit, elapsed time, objectives; expose a save/attempt identity.

### C-16 — Screenshots too large for agents
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 23)
- **Symptom:** 2560×1440 JPEG ~251 KB; the reviewer wrote a resize workflow to 768×432 previews. Ask: native `width`/`height`/crop/quality params (`{"format":"jpeg","width":960,"quality":70,"save":false}`), optional HUD crop.

### C-17 — MCP Requests overlay baked into screenshots
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 24)
- **Symptom:** the translucent in-game request feed covered the upper-left of every screenshot (objectives, menus, prompts). Ask: an option to exclude the overlay from captures while keeping it on screen for the human.

### C-18 — Trespass avoidance rejects plausible routes
- **Severity:** Medium (uncertain) · **Status:** OPEN · **By:** astra 6.3 (Bug 13)
- **Symptom:** `No route avoiding trespass-zone (ZTrespassingRuleEntity) nav nodes for your current outfit` while trying to reach parts of the dock / loading ramp; `allow_trespass:true` gave routes the agent could walk without losing SA. Reviewer couldn't tell whether zone data was wrong or the route really crossed restricted nodes; wants clearer info about the exact blocking node/segment.

### C-19 — Stealth detours unintuitive
- **Severity:** Medium · **Status:** OPEN · **By:** astra 6.3 (Bug 14)
- **Symptom:** heading to the yacht after the garage, the stealth route turned back toward the garage gate; reviewer cancelled and used an intermediate destination. Ask: cost breakdown (distance, exposure, trespass, obstacle penalties) in the report or warnings when a big detour is chosen.

### C-20 — Slow first `get_situation`
- **Severity:** Low · **Status:** OPEN · **By:** astra 6.3 (Bug 25)
- **Symptom:** first `get_situation` ~4.2 s, slower around outfit changes (probably the first exact-zone labelling of all nav nodes + HUD scan). Ask: readiness indicator / reduce first-call cost.

### C-21 — Untranslated item titles
- **Severity:** Low · **Status:** OPEN · **By:** astra 6.3 (Bug 17)
- **Symptom:** `list_items` showed `['1374a658-91d2-4abd-b339-28c7835467e8_poisonable_redwineglass_title']` while the prompt showed "Glass of Red Wine". Resolve display names from the localized string table.

### C-22 — Placeholder actors in `get_actors`
- **Severity:** Low · **Status:** OPEN · **By:** astra 6.3 (Bug 18)
- **Symptom:** `John Doe | Fix me! | 0,0,-50` and `Jane Doe | NoName | 0,0,-50` clutter actor lists. Exclude by default; add `include_inactive`.

### C-23 — `list_actions` naming / missing positions
- **Severity:** Low · **Status:** OPEN · **By:** astra 6.3 (Bug 19)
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
