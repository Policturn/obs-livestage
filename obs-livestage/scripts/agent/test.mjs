// node --test scripts/agent/test.mjs
// Uses an isolated plugin stand-in and the local simulator. Never inherits a
// user's plugin port, token file, key or live-room link.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { randomBytes } from 'node:crypto';
import { mkdtemp, mkdir, writeFile, unlink, rmdir } from 'node:fs/promises';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { actions } from './tools.mjs';
import { createAgent } from './client.mjs';

const entry = fileURLToPath(new URL('./index.mjs', import.meta.url));
const fileContents = '<main>示例</main>';
const revision = 'a'.repeat(64);
const uuid = '00000000-0000-4000-8000-000000000001';
const png = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=';

async function fixture(t) {
	const root = await mkdtemp(path.join(tmpdir(), 'livestage-agent-test-'));
	const folder = path.join(root, 'obs-livestage'), file = path.join(folder, 'agent.token');
	await mkdir(folder);
	let token;
	const rotate = async () => {
		token = randomBytes(32).toString('hex');
		await writeFile(file, token + '\n');
	};
	await rotate();
	const requests = [];
	const server = createServer(async (req, res) => {
		const ok = req.method === 'POST' && req.headers.authorization === 'Bearer ' + token &&
			req.headers['content-type'] === 'application/json';
		if (!ok) { res.writeHead(401).end('unauthorized'); return; }
		const chunks = [];
		for await (const chunk of req) chunks.push(chunk);
		const args = JSON.parse(Buffer.concat(chunks));
		requests.push({ path: req.url, args });
		const reply = result => res.end(JSON.stringify({ ok: true, result }));
		switch (req.url) {
		case '/api/v1/status': return reply({ permissions: { enabled: true }, token, debug: 'Bearer ' + token });
		case '/api/v1/diagnostics': return res.writeHead(302, { Location: '/api/v1/status' }).end();
		case '/api/v1/rooms.save': return reply({ id: 'r1', name: args.name, link: args.link, debug: args.link });
		case '/api/v1/speech.update':
			return res.writeHead(403).end(JSON.stringify({ ok: false, error: 'disabled ' + args.key + ' ' + token }));
		case '/api/v1/templates.read': return reply({ revision, files: { 'index.html': fileContents } });
		case '/api/v1/sources.capture': return reply({ uuid, mime: 'image/png', data: png, width: 1, height: 1 });
		default: return reply({ accepted: true });
		}
	});
	await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
	t.after(async () => {
		await new Promise(resolve => server.close(resolve));
		await unlink(file);
		await rmdir(folder);
		await rmdir(root);
	});
	return { requests, rotate, env: { LIVESTAGE_PORT: String(server.address().port), LIVESTAGE_TOKEN_FILE: file } };
}

async function run(args, lines = [], env = {}) {
	const child = spawn(process.execPath, [entry, ...args], {
		windowsHide: true, env: { SystemRoot: process.env.SystemRoot, ...env }, timeout: 10000
	});
	let out = '', err = '';
	child.stdout.setEncoding('utf8').on('data', chunk => { out += chunk; });
	child.stderr.setEncoding('utf8').on('data', chunk => { err += chunk; });
	child.stdin.end(lines.map(x => typeof x === 'string' ? x : JSON.stringify(x)).join('\n') + '\n');
	const [code] = await once(child, 'close');
	assert.equal(err.length, 0, 'no logs on stderr');
	assert.ok(!out.includes('CodeSign=') && !out.includes('secret-fixture'), 'private values never returned');
	return { code, messages: out.trim().split('\n').map(line => JSON.parse(line)) };
}

test('CLI requires an explicit target and rejects argv payloads', async () => {
	for (const argv of [['status'], ['speech.update', 'secret-fixture'], ['arbitrary/path']]) {
		const { code, messages } = await run(argv);
		assert.equal(code, 1);
		assert.equal(messages[0].ok, false);
	}
	const { messages } = await run(['--list']);
	assert.equal(messages[0].length, actions.size);
});

test('local token rotation, protected output and no redirects', async t => {
	const f = await fixture(t);
	const agent = createAgent(f.env);
	const expected = { permissions: { enabled: true }, debug: '[已隐藏]' };
	assert.deepEqual(await agent.call('status'), expected);
	await f.rotate();
	assert.deepEqual(await agent.call('status'), expected);
	await assert.rejects(agent.call('diagnostics'), /重定向/);
	await assert.rejects(agent.call('speech.update', { key: 'secret-fixture' }), /^Error: disabled \[已隐藏\] \[已隐藏\]$/);
	await assert.rejects(createAgent({ ...f.env, LIVESTAGE_TOKEN_FILE: 'relative/agent.token' }).call('status'));
	assert.equal(f.requests.length, 4);
});

test('test injection needs one explicit scope and direct tool names are allowlisted', async t => {
	const f = await fixture(t);
	const agent = createAgent(f.env);
	for (const args of [{}, { uuid, all: true }, { all: false }, { uuid: '' }])
		await assert.rejects(agent.call('tests.send', { kind: 'caption', ...args }));
	await assert.rejects(agent.call('tests.clear', { kind: 'danmaku' }));
	await assert.rejects(agent.call('sources.update', { uuid, room_ids: ['a', 'a'] }));
	await assert.rejects(agent.call('speech.update', { key: 'secret-fixture', clear_key: true }));
	await assert.rejects(agent.call('status', { url: 'invalid' }));
	await assert.rejects(agent.call('unknown'));
	assert.equal(f.requests.length, 0);
	const args = { kind: 'caption', uuid, data: { text: '字幕测试' } };
	const { code } = await run(['tests.send'], [args], f.env);
	assert.equal(code, 0);
	assert.deepEqual(f.requests, [{ path: '/api/v1/tests.send', args }]);
	await agent.call('tests.clear', { kind: 'caption', uuid });
	assert.deepEqual(f.requests.at(-1), { path: '/api/v1/tests.clear', args: { kind: 'caption', uuid } });
});

test('MCP line protocol, discovery, notifications, template roundtrip and image block', async t => {
	const f = await fixture(t);
	const rpc = (id, method, params = {}) => ({ jsonrpc: '2.0', id, method, params });
	const call = (id, name, args = {}) => rpc(id, 'tools/call', { name, arguments: args });
	const { code, messages } = await run(['--stdio'], [
		rpc(1, 'initialize', { protocolVersion: '2025-06-18' }), rpc(undefined, 'notifications/initialized'),
		rpc(2, 'tools/list'), 'bad JSON', call(undefined, 'livestage_rooms_remove', { id: 'ignored' }),
		call(3, 'livestage_templates_read', { id: 't' }), call(4, 'livestage_sources_capture', { uuid }),
		call(5, 'livestage_speech_update', { key: 'secret-fixture' }), call(6, 'not_a_tool'), rpc(7, 'ping')
	], f.env);
	assert.equal(code, 0);
	assert.equal(messages[0].result.protocolVersion, '2025-06-18');
	assert.equal(messages[1].result.tools.length, actions.size);
	assert.equal(messages[2].error.code, -32700);
	assert.deepEqual(JSON.parse(messages[3].result.content[0].text), { revision, files: { 'index.html': fileContents } });
	const [meta, image] = messages[4].result.content;
	assert.equal(JSON.parse(meta.text).uuid, uuid);
	assert.deepEqual(image, { type: 'image', mimeType: 'image/png', data: png });
	assert.ok(messages[5].result.isError);
	assert.equal(messages[6].error.code, -32602);
	assert.deepEqual(messages[7].result, {});
	assert.equal(f.requests.length, 3);
});

test('in-process simulated rooms and private attachment use different ports', async t => {
	const f = await fixture(t);
	const { code, messages } = await run(['--batch'], [
		{ action: 'mock_start' }, { action: 'mock_add', args: { id: '303', name: '第三直播间' } },
		{ action: 'mock_attach', args: { id: '303', name: '测试房间' } },
		{ action: 'mock_send', args: { id: '101', type: 'DM', count: 2 } },
		{ action: 'mock_run', args: { id: '202', type: 'GIFT', hz: 1 } },
		{ action: 'mock_stop', args: { id: '202' } }, { action: 'mock_drop', args: { id: '202' } },
		{ action: 'mock_replay', args: { id: '101', jsonl: JSON.stringify({ cmd: 'LIKE' }) } },
		{ action: 'mock_remove', args: { id: '303' } }, { action: 'mock_state' }, { action: 'mock_close' }
	], f.env);
	assert.equal(code, 0);
	assert.ok(messages.every(m => m.ok));
	const initial = messages[0].result;
	assert.equal(initial.rooms.length, 2);
	assert.ok(!initial.token && !initial.url && !initial.rooms[0].link);
	assert.equal(messages[1].result.rooms.length, 3);
	assert.equal(messages[2].result.id, 'r1');
	assert.equal(messages[4].result.rooms[1].running, true);
	assert.equal(messages[5].result.rooms[1].running, false);
	assert.equal(messages[9].result.rooms.length, 2);
	assert.equal(messages[10].result.running, false);
	assert.equal(f.requests.length, 1);
	assert.equal(f.requests[0].path, '/api/v1/rooms.save');
	assert.equal(new URL(f.requests[0].args.link).origin, 'http://127.0.0.1:' + initial.port);
});
