const base = 'http://127.0.0.1:8765/mcp';
let nextId = 1;
let failures = 0;

function check(name, cond, extra = '') {
  if (cond) {
    console.log(`PASS ${name}`);
  } else {
    failures++;
    console.log(`FAIL ${name} ${extra}`);
  }
}

async function rpc(method, params, notification = false) {
  const body = { jsonrpc: '2.0', method };
  if (!notification) body.id = nextId++;
  if (params !== undefined) body.params = params;
  const res = await fetch(base, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream' },
    body: JSON.stringify(body),
  });
  const text = await res.text();
  let json = null;
  try { json = text ? JSON.parse(text) : null; } catch {}
  return { status: res.status, text, json };
}

async function call(name, args = {}) {
  const r = await rpc('tools/call', { name, arguments: args });
  if (r.status !== 200 || !r.json?.result) {
    return { isError: true, payload: r.json, raw: r };
  }
  const text = r.json.result.content?.[0]?.text ?? '';
  let payload = text;
  try { payload = JSON.parse(text); } catch {}
  return { isError: !!r.json.result.isError, payload, raw: r };
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const near = (a, b, eps = 1e-2) => Math.abs(a - b) <= eps;

async function main() {
  await rpc('initialize', { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'test-gameplay', version: '1' } });
  await rpc('notifications/initialized', undefined, true);

  // ---- state / player ----
  let c = await call('get_state');
  check('get_state ok', !c.isError && c.payload.scene?.in_gameplay, c.payload?.error?.message || JSON.stringify(c.payload?.scene));
  check('player present', c.payload.player_present === true, JSON.stringify(c.payload));

  c = await call('get_player');
  check('get_player ok', !c.isError, c.payload?.error?.message);
  const p0 = c.payload;
  console.log('  player:', JSON.stringify({ pos: p0.position, rot: p0.rotation, forward: p0.forward, id: p0.entity_id, idType: typeof p0.entity_id, hp: p0.health, outfit: p0.outfit?.title }));
  check('player position numbers', ['x', 'y', 'z'].every(k => typeof p0.position?.[k] === 'number'));
  check('player rotation numbers', ['yaw', 'pitch', 'roll'].every(k => typeof p0.rotation?.[k] === 'number'));
  check('player health', p0.health?.max === 100 && p0.health?.current > 0, JSON.stringify(p0.health));
  check('entity_id string (after rebuild) or number', typeof p0.entity_id === 'string' || typeof p0.entity_id === 'number');
  check('forward unit vector', near(Math.hypot(p0.forward.x, p0.forward.y, p0.forward.z), 1, 1e-3));

  // ---- camera ----
  const cam = await call('get_camera');
  check('get_camera ok', !cam.isError && typeof cam.payload.fov_y_degrees === 'number', cam.payload?.error?.message);
  check('camera forward unit', near(Math.hypot(cam.payload.forward.x, cam.payload.forward.y, cam.payload.forward.z), 1, 1e-3));

  // ---- world_to_screen / screen_to_world ----
  const vp = cam.payload.viewport;
  let w2s = await call('world_to_screen', {
    x: cam.payload.position.x + cam.payload.forward.x * 5,
    y: cam.payload.position.y + cam.payload.forward.y * 5,
    z: cam.payload.position.z + cam.payload.forward.z * 5,
  });
  console.log('  world_to_screen(5m ahead):', JSON.stringify(w2s.payload));
  check('world_to_screen ahead in front', !w2s.isError && w2s.payload.in_front === true, JSON.stringify(w2s.payload));
  check('world_to_screen ahead on screen', w2s.payload.on_screen === true, JSON.stringify(w2s.payload));
  check('world_to_screen ahead near center', near(w2s.payload.x, vp.x + vp.width / 2, 1) && near(w2s.payload.y, vp.y + vp.height / 2, 1), JSON.stringify(w2s.payload));

  w2s = await call('world_to_screen', { x: p0.position.x, y: p0.position.y, z: p0.position.z + 1.0 });
  console.log('  world_to_screen(player+1m up):', JSON.stringify(w2s.payload));
  check('world_to_screen player body projects', !w2s.isError && w2s.payload.in_front === true && w2s.payload.x > vp.x && w2s.payload.x < vp.x + vp.width, JSON.stringify(w2s.payload));

  w2s = await call('world_to_screen', {
    x: cam.payload.position.x - cam.payload.forward.x * 10,
    y: cam.payload.position.y - cam.payload.forward.y * 10,
    z: cam.payload.position.z - cam.payload.forward.z * 10,
  });
  check('world_to_screen behind camera false', !w2s.isError && w2s.payload.in_front === false && w2s.payload.on_screen === false, JSON.stringify(w2s.payload));

  let s2w = await call('screen_to_world', { x: vp.x + vp.width / 2, y: vp.y + vp.height / 2 });
  console.log('  screen_to_world(center):', JSON.stringify(s2w.payload));
  check('screen_to_world ok', !s2w.isError && s2w.payload.ok === true && s2w.payload.in_viewport === true, JSON.stringify(s2w.payload));
  check('screen_to_world center direction == camera forward',
    near(s2w.payload.direction.x, cam.payload.forward.x, 0.01) && near(s2w.payload.direction.y, cam.payload.forward.y, 0.01) && near(s2w.payload.direction.z, cam.payload.forward.z, 0.01),
    JSON.stringify({ dir: s2w.payload.direction, fwd: cam.payload.forward }));
  check('screen_to_world origin == camera position',
    near(s2w.payload.origin.x, cam.payload.position.x, 0.01) && near(s2w.payload.origin.y, cam.payload.position.y, 0.01) && near(s2w.payload.origin.z, cam.payload.position.z, 0.01),
    JSON.stringify({ origin: s2w.payload.origin, cam: cam.payload.position }));
  check('screen_to_world direction unit', near(Math.hypot(s2w.payload.direction.x, s2w.payload.direction.y, s2w.payload.direction.z), 1, 1e-3));

  // roundtrip: project a point 5m ahead and right/up of the camera, then cast that pixel back
  const testPoint = {
    x: cam.payload.position.x + cam.payload.forward.x * 6 + cam.payload.right.x * 1.5 + cam.payload.up.x * 0.7,
    y: cam.payload.position.y + cam.payload.forward.y * 6 + cam.payload.right.y * 1.5 + cam.payload.up.y * 0.7,
    z: cam.payload.position.z + cam.payload.forward.z * 6 + cam.payload.right.z * 1.5 + cam.payload.up.z * 0.7,
  };
  w2s = await call('world_to_screen', testPoint);
  s2w = await call('screen_to_world', { x: w2s.payload.x, y: w2s.payload.y });
  const rayEnd = { x: s2w.payload.origin.x + s2w.payload.direction.x * 6, y: s2w.payload.origin.y + s2w.payload.direction.y * 6, z: s2w.payload.origin.z + s2w.payload.direction.z * 6 };
  console.log('  roundtrip test:', JSON.stringify({ w2s: w2s.payload, rayEnd, testPoint }));
  check('world_to_screen point on screen', w2s.payload.on_screen === true, JSON.stringify(w2s.payload));
  // ray at this pixel should pass through the test point direction
  const expDir = { x: testPoint.x - cam.payload.position.x, y: testPoint.y - cam.payload.position.y, z: testPoint.z - cam.payload.position.z };
  const expLen = Math.hypot(expDir.x, expDir.y, expDir.z);
  check('screen_to_world inverse direction', near(s2w.payload.direction.x, expDir.x / expLen, 0.01) && near(s2w.payload.direction.y, expDir.y / expLen, 0.01) && near(s2w.payload.direction.z, expDir.z / expLen, 0.01), JSON.stringify({ dir: s2w.payload.direction, exp: expDir }));

  // ---- actors ----
  let actors = await call('get_actors', { limit: 3 });
  check('get_actors ok', !actors.isError && actors.payload.actors?.length === 3 && actors.payload.total_matching >= 3, actors.payload?.error?.message || JSON.stringify({ count: actors.payload.count, total: actors.payload.total_matching }));
  const a0 = actors.payload.actors[0];
  console.log('  nearest actor:', JSON.stringify({ id: a0.id, idType: typeof a0.id, name: a0.name, distance: a0.distance, pos: a0.position, outfit: a0.outfit?.title }));
  check('actor has fields', typeof a0.id === 'string' || typeof a0.name === 'string', JSON.stringify(a0));
  check('actors sorted by distance', actors.payload.actors.every((a, i, arr) => i === 0 || a.distance >= arr[i - 1].distance));

  let byName = await call('get_actor', { name: a0.name });
  check('get_actor by name', !byName.isError && byName.payload.actor?.name === a0.name, byName.payload?.error?.message);
  let byId = await call('get_actor', { id: a0.id });
  check('get_actor by id', !byId.isError && String(byId.payload.actor?.id) === String(a0.id), byId.payload?.error?.message);

  let filtered = await call('get_actors', { limit: 5, max_distance: 20, include_dead: false });
  check('get_actors filter', !filtered.isError && filtered.payload.actors.every(a => a.distance <= 20), filtered.payload?.error?.message);

  let bad = await call('get_actor', {});
  check('get_actor no args error', bad.isError === true && bad.payload.error?.code === 'tool_error', JSON.stringify(bad.payload));
  bad = await call('get_actor', { id: a0.id, name: a0.name });
  check('get_actor both args error', bad.isError === true, JSON.stringify(bad.payload));
  bad = await call('get_actor', { id: '0' });
  check('get_actor unknown id error', bad.isError === true, JSON.stringify(bad.payload));

  // ---- time scale ----
  let ts = await call('set_time_scale', { scale: 2 });
  check('set_time_scale 2', !ts.isError && near(ts.payload.scale, 2, 1e-6), JSON.stringify(ts.payload));
  await sleep(600);
  let gts = await call('get_time_scale');
  check('time scale persisted', !gts.isError && near(gts.payload.scale, 2, 1e-6), JSON.stringify(gts.payload));
  ts = await call('set_time_scale', { scale: 1 });
  check('set_time_scale 1', !ts.isError && near(ts.payload.scale, 1, 1e-6), JSON.stringify(ts.payload));

  bad = await call('set_time_scale', { scale: 0 });
  check('set_time_scale 0 rejected', bad.isError === true, JSON.stringify(bad.payload));
  bad = await call('set_time_scale', { scale: 999 });
  check('set_time_scale 999 rejected', bad.isError === true, JSON.stringify(bad.payload));
  bad = await call('set_time_scale', {});
  check('set_time_scale missing arg rejected', bad.isError === true, JSON.stringify(bad.payload));

  // ---- pause ----
  let paused = await call('set_paused', { paused: true });
  check('set_paused true', !paused.isError && paused.payload.paused === true, JSON.stringify(paused.payload));
  await sleep(300);
  const s1 = (await call('get_time_scale')).payload;
  await sleep(700);
  const s2 = (await call('get_time_scale')).payload;
  console.log('  paused frames:', s1.frames, s2.frames, 'game_seconds:', s1.game_seconds, s2.game_seconds);
  check('game time stops while paused', near(s1.game_seconds, s2.game_seconds, 1e-6), `${s1.game_seconds} vs ${s2.game_seconds}`);
  paused = await call('set_paused', { paused: false });
  check('set_paused false', !paused.isError && paused.payload.paused === false, JSON.stringify(paused.payload));
  await sleep(600);
  const s3 = (await call('get_time_scale')).payload;
  check('game time resumes after unpause', s3.game_seconds > s2.game_seconds + 0.1, `${s2.game_seconds} -> ${s3.game_seconds}`);

  // ---- invincibility ----
  let inv = await call('set_player_invincible', { enabled: true });
  check('set_player_invincible true', !inv.isError && inv.payload.invincible === true, JSON.stringify(inv.payload));
  let pl = await call('get_player');
  check('player reports invincible', pl.payload.invincible === true, JSON.stringify(pl.payload.invincible));
  inv = await call('set_player_invincible', { enabled: false });
  check('set_player_invincible false', !inv.isError && inv.payload.invincible === false, JSON.stringify(inv.payload));
  pl = await call('get_player');
  check('player reports not invincible', pl.payload.invincible === false);

  // ---- teleport player (preserve orientation) ----
  const target = { x: p0.position.x + 2.0, y: p0.position.y + 0.5, z: p0.position.z };
  let tp = await call('teleport_player', target);
  check('teleport_player ok', !tp.isError && tp.payload.teleported === true, tp.payload?.error?.message);
  check('teleport_player position', near(tp.payload.position.x, target.x, 0.05) && near(tp.payload.position.y, target.y, 0.05) && near(tp.payload.position.z, target.z, 0.05), JSON.stringify(tp.payload.position));
  check('teleport_player rotation preserved', near(tp.payload.rotation.yaw, p0.rotation.yaw, 0.5), `${tp.payload.rotation.yaw} vs ${p0.rotation.yaw}`);

  await sleep(300);
  pl = await call('get_player');
  console.log('  after teleport:', JSON.stringify({ pos: pl.payload.position, rot: pl.payload.rotation, forward: pl.payload.forward }));
  check('player stayed at new position', near(pl.payload.position.x, target.x, 0.1) && near(pl.payload.position.y, target.y, 0.1), JSON.stringify(pl.payload.position));

  // orientation test: yaw 0 should face +X (after fix)
  tp = await call('teleport_player', { x: target.x, y: target.y, z: target.z, yaw: 0, pitch: 0, roll: 0 });
  check('teleport_player yaw 0 ok', !tp.isError, tp.payload?.error?.message);
  console.log('  after yaw 0:', JSON.stringify({ rot: tp.payload.rotation, forward: tp.payload.forward, pos: tp.payload.position }));
  check('yaw 0 => yaw ~0', near(tp.payload.rotation.yaw, 0, 0.5), String(tp.payload.rotation.yaw));
  check('yaw 0 => forward +X', near(tp.payload.forward.x, 1, 0.02) && near(tp.payload.forward.y, 0, 0.02) && near(tp.payload.forward.z, 0, 0.02), JSON.stringify(tp.payload.forward));

  tp = await call('teleport_player', { x: target.x, y: target.y, z: target.z, yaw: 90 });
  console.log('  after yaw 90:', JSON.stringify({ rot: tp.payload.rotation, forward: tp.payload.forward }));
  check('yaw 90 => yaw ~90', near(tp.payload.rotation.yaw, 90, 0.5), String(tp.payload.rotation.yaw));
  check('yaw 90 => forward +Y', near(tp.payload.forward.x, 0, 0.02) && near(tp.payload.forward.y, 1, 0.02), JSON.stringify(tp.payload.forward));

  // restore original position/orientation
  tp = await call('teleport_player', {
    x: p0.position.x, y: p0.position.y, z: p0.position.z,
    yaw: p0.rotation.yaw, pitch: p0.rotation.pitch, roll: p0.rotation.roll,
  });
  check('teleport_player restore ok', !tp.isError && near(tp.payload.position.x, p0.position.x, 0.05) && near(tp.payload.rotation.yaw, p0.rotation.yaw, 0.5), JSON.stringify({ pos: tp.payload.position, rot: tp.payload.rotation }));
  console.log('  restored:', JSON.stringify({ pos: tp.payload.position, rot: tp.payload.rotation, forward: tp.payload.forward }));

  bad = await call('teleport_player', { x: 1, y: 2 });
  check('teleport_player missing z rejected', bad.isError === true, JSON.stringify(bad.payload));
  bad = await call('teleport_player', { x: 'a', y: 2, z: 3 });
  check('teleport_player bad type rejected', bad.isError === true, JSON.stringify(bad.payload));

  // ---- teleport actor (small move, then restore) ----
  if (typeof a0.id === 'string') {
    const actorTarget = { x: a0.position.x + 0.5, y: a0.position.y, z: a0.position.z };
    let ta = await call('teleport_actor', { id: a0.id, ...actorTarget });
    check('teleport_actor ok', !ta.isError && ta.payload.teleported === true, ta.payload?.error?.message);
    if (ta.isError) {
      console.log('  teleport_actor payload:', JSON.stringify(ta.payload));
    } else {
      check('teleport_actor position', near(ta.payload.actor.position.x, actorTarget.x, 0.05) && near(ta.payload.actor.position.y, actorTarget.y, 0.05), JSON.stringify(ta.payload.actor?.position));
      let ga = await call('get_actor', { id: a0.id });
      check('teleport_actor persisted', !ga.isError && near(ga.payload.actor.position.x, actorTarget.x, 0.1), JSON.stringify(ga.payload.actor?.position));
      ta = await call('teleport_actor', { name: a0.name, x: a0.position.x, y: a0.position.y, z: a0.position.z });
      check('teleport_actor restore ok', !ta.isError && near(ta.payload.actor.position.x, a0.position.x, 0.05), ta.payload?.error?.message || JSON.stringify(ta.payload.actor?.position));
    }

    bad = await call('teleport_actor', { id: a0.id, x: 1, y: 2 });
    check('teleport_actor missing z rejected', bad.isError === true, JSON.stringify(bad.payload));
  } else {
    console.log('SKIP teleport_actor tests until mod is rebuilt/reloaded (ids are strings after rebuild)');
  }

  // ---- unknown tool ----
  bad = await call('no_such_tool', {});
  check('unknown tool isError', bad.isError === true && bad.payload.error?.code === 'unknown_tool', JSON.stringify(bad.payload));

  console.log(failures === 0 ? 'ALL GAMEPLAY TESTS PASSED' : `${failures} GAMEPLAY TEST(S) FAILED`);
  process.exit(failures === 0 ? 0 : 1);
}

main().catch((e) => { console.error(e); process.exit(2); });
