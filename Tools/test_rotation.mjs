const url = 'http://127.0.0.1:8765/mcp';
let id = 1;
async function call(name, args = {}) {
  const res = await fetch(url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: id++, method: 'tools/call', params: { name, arguments: args } }) });
  const j = await res.json();
  const t = j.result?.content?.[0]?.text ?? '{}';
  return { isError: j.result?.isError, p: JSON.parse(t) };
}
const near = (a, b, e = 0.5) => Math.abs(a - b) <= e;
let fails = 0;
const check = (n, c, x = '') => { console.log((c ? 'PASS ' : 'FAIL ') + n + (c ? '' : ' ' + x)); if (!c) fails++; };
const p0 = (await call('get_player')).p;
const base = p0.position;
const cases = [
  { yaw: 0, pitch: 0, roll: 0, f: [1, 0, 0] },
  { yaw: 90, pitch: 0, roll: 0, f: [0, 1, 0] },
  { yaw: 180, pitch: 0, roll: 0, f: [-1, 0, 0] },
  { yaw: -90, pitch: 0, roll: 0, f: [0, -1, 0] },
  { yaw: 0, pitch: 20, roll: 0, f: [Math.cos(20 * Math.PI / 180), 0, Math.sin(20 * Math.PI / 180)] },
  { yaw: 0, pitch: 0, roll: 15, f: [1, 0, 0] },
  { yaw: 30, pitch: 20, roll: 15 },
];
for (const c of cases) {
  const r = await call('teleport_player', { ...base, ...c });
  if (r.isError) { check('teleport ' + JSON.stringify(c), false, JSON.stringify(r.p)); continue; }
  const rot = r.p.rotation, fwd = r.p.forward;
  console.log('  case', JSON.stringify(c), '=> rot', JSON.stringify(rot), 'fwd', JSON.stringify(fwd));
  check('roundtrip yaw ' + c.yaw, near(rot.yaw, c.yaw, 0.6), String(rot.yaw));
  check('roundtrip pitch ' + c.pitch, near(rot.pitch, c.pitch, 0.6), String(rot.pitch));
  check('roundtrip roll ' + c.roll, near(rot.roll, c.roll, 0.6), String(rot.roll));
  if (c.f) {
    check('forward ' + JSON.stringify(c), c.f.every((v, i) => near([fwd.x, fwd.y, fwd.z][i], v, 0.02)), JSON.stringify(fwd));
  }
}
const rest = await call('teleport_player', { ...base, ...p0.rotation });
check('restore original', !rest.isError && near(rest.p.rotation.yaw, p0.rotation.yaw, 0.2), JSON.stringify(rest.p.rotation));
console.log(fails === 0 ? 'ALL ROTATION TESTS PASSED' : fails + ' ROTATION TEST(S) FAILED');
process.exit(fails ? 1 : 0);
