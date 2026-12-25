#!/usr/bin/env node
// Tiny dependency-free MCP client for HitmanMCP.
// Usage:
//   node Tools/mcp_client.mjs list
//   node Tools/mcp_client.mjs call get_state
//   node Tools/mcp_client.mjs call teleport_player '{"x":-28.7,"y":-21.6,"z":0.5,"yaw":0}'
//   node Tools/mcp_client.mjs watch
// Set HITMAN_MCP_URL to override the endpoint (default http://127.0.0.1:8765/mcp).

const url = process.env.HITMAN_MCP_URL || 'http://127.0.0.1:8765/mcp';
let nextId = 1;

async function rpc(method, params, notification = false) {
  const body = { jsonrpc: '2.0', method };
  if (!notification) body.id = nextId++;
  if (params !== undefined) body.params = params;
  const res = await fetch(url, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', 'Accept': 'application/json, text/event-stream' },
    body: JSON.stringify(body),
  });
  const text = await res.text();
  let json = null;
  try { json = text ? JSON.parse(text) : null; } catch {}
  return { status: res.status, text, json };
}

async function init() {
  const r = await rpc('initialize', {
    protocolVersion: '2025-03-26',
    capabilities: {},
    clientInfo: { name: 'hitman-mcp-cli', version: '0.1.0' },
  });
  if (r.status !== 200 || !r.json?.result) {
    throw new Error(`initialize failed: HTTP ${r.status} ${r.text}`);
  }
  await rpc('notifications/initialized', undefined, true);
  return r.json.result;
}

async function callTool(name, args = {}) {
  const r = await rpc('tools/call', { name, arguments: args });
  if (r.status !== 200 || !r.json?.result) {
    return { isError: true, text: JSON.stringify(r.json ?? r.text, null, 2), json: r.json };
  }
  const text = r.json.result.content?.[0]?.text ?? '';
  let json = text;
  try { json = JSON.parse(text); } catch {}
  return { isError: !!r.json.result.isError, text, json };
}

function printResult(result) {
  if (typeof result.json === 'object') {
    console.log(JSON.stringify(result.json, null, 2));
  } else {
    console.log(result.text);
  }
}

async function main() {
  const [cmd, ...rest] = process.argv.slice(2);
  if (!cmd || cmd === 'help' || cmd === '--help') {
    console.log('Usage: node Tools/mcp_client.mjs <list|call <tool> [jsonArgs]|watch>');
    console.log(`Endpoint: ${url}`);
    return;
  }

  if (cmd === 'list') {
    const info = await init();
    const r = await rpc('tools/list');
    console.log(`${info.serverInfo.title} ${info.serverInfo.version} (${url})`);
    for (const tool of r.json?.result?.tools ?? []) {
      console.log(`- ${tool.name}: ${tool.description}`);
    }
    return;
  }

  if (cmd === 'call') {
    const name = rest[0];
    if (!name) throw new Error('Missing tool name.');
    const args = rest[1] ? JSON.parse(rest[1]) : {};
    await init();
    const result = await callTool(name, args);
    printResult(result);
    process.exitCode = result.isError ? 1 : 0;
    return;
  }

  if (cmd === 'watch') {
    await init();
    for (let i = 0; i < 40; i++) {
      const state = await callTool('get_state');
      const s = state.json?.scene ?? {};
      console.log(new Date().toISOString().slice(11, 19), `stage=${s.stage_name} resource=${s.resource} player=${state.json?.player_present} actors=${state.json?.actor_count}`);
      if (state.json?.player_present && s.in_gameplay && s.resource && !s.resource.toLowerCase().includes('mainmenu')) break;
      await new Promise((r) => setTimeout(r, 3000));
    }
    return;
  }

  throw new Error(`Unknown command: ${cmd}`);
}

main().catch((e) => {
  console.error(e.message || e);
  process.exit(2);
});
