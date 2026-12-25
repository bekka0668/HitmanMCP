const base = 'http://127.0.0.1:8765/mcp';
let nextId = 1;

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

async function callTool(name, args = {}) {
  const r = await rpc('tools/call', { name, arguments: args });
  if (r.status !== 200 || !r.json?.result) {
    return { raw: r, ok: false, payload: r.json };
  }
  const text = r.json.result.content?.[0]?.text ?? '';
  let payload = text;
  try { payload = JSON.parse(text); } catch {}
  return { ok: !r.json.result.isError, isError: r.json.result.isError, payload, raw: r };
}

async function main() {
  const cmd = process.argv[2] || 'basic';
  if (cmd === 'basic') {
    let r = await rpc('initialize', { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'hitman-mcp-test', version: '0.1.0' } });
    console.log('INIT', r.status, r.json?.result?.protocolVersion, r.json?.result?.serverInfo);
    r = await rpc('notifications/initialized', undefined, true);
    console.log('INITIALIZED', r.status);

    r = await rpc('tools/list');
    console.log('TOOLS', r.json?.result?.tools?.map(t => t.name).join(', '));

    for (const tool of ['get_state', 'get_time_scale', 'get_player', 'get_camera', 'get_actors']) {
      const started = Date.now();
      const c = await callTool(tool, tool === 'get_actors' ? { limit: 5 } : {});
      console.log(`\n=== ${tool} (${Date.now() - started} ms, isError=${c.isError}) ===`);
      console.log(JSON.stringify(c.payload, null, 2)?.slice(0, 4000));
    }
  } else if (cmd === 'watch') {
    for (let i = 0; i < 30; i++) {
      const c = await callTool('get_state', {});
      const s = c.payload?.scene || {};
      console.log(new Date().toISOString().slice(11, 19), `stage=${s.stage}(${s.stage_name}) progress=${s.progress} resource=${s.resource} player=${c.payload?.player_present} actors=${c.payload?.actor_count}`);
      if (s.stage === 8 && s.resource && !s.resource.toLowerCase().includes('mainmenu') && c.payload?.player_present) break;
      await new Promise(r => setTimeout(r, 3000));
    }
  } else if (cmd === 'tool') {
    const name = process.argv[3];
    let args = {};
    if (process.argv[4]) args = JSON.parse(process.argv[4]);
    const c = await callTool(name, args);
    console.log(JSON.stringify(c.payload, null, 2));
    process.exit(c.isError ? 1 : 0);
  }
}

main().catch((e) => { console.error(e); process.exit(2); });
