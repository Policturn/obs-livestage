#!/usr/bin/env node
// MCP stdio = one JSON-RPC object per line. stdout is protocol output only.
import { createInterface } from 'node:readline';
import { once } from 'node:events';
import { actions, tools, object, AgentError } from './tools.mjs';
import { createAgent, message } from './client.mjs';

const agent = createAgent();
const versions = ['2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05'];
const limit = 2 * 1024 * 1024;
let initialized = false;

async function write(value) {
	if (!process.stdout.write(JSON.stringify(value) + '\n')) await once(process.stdout, 'drain');
}

function content(action, result) {
	if (action === 'sources.capture') {
		if (result?.mime !== 'image/png' || typeof result.data !== 'string' || !result.data.startsWith('iVBOR'))
			throw new AgentError('未收到 PNG 画面。');
		const { data, ...metadata } = result;
		return [{ type: 'text', text: JSON.stringify(metadata) }, { type: 'image', data, mimeType: 'image/png' }];
	}
	return [{ type: 'text', text: JSON.stringify(result) }];
}

function rpcError(id, code, error) {
	return { jsonrpc: '2.0', id, error: { code, message: error } };
}

async function rpc(req) {
	if (!object(req) || req.jsonrpc !== '2.0' || typeof req.method !== 'string' ||
	    (req.id !== undefined && typeof req.id !== 'string' && !Number.isSafeInteger(req.id)))
		return rpcError(null, -32600, 'Invalid Request');
	const { id, method, params = {} } = req;
	if (id === undefined) return; // Notifications never trigger an operation.
	if (!object(params)) return rpcError(id, -32602, 'Invalid params');
	let result;
	switch (method) {
	case 'initialize':
		result = {
			protocolVersion: versions.includes(params.protocolVersion) ? params.protocolVersion : versions[0],
			capabilities: { tools: {} }, serverInfo: { name: 'obs-livestage', version: '1.0.0' }
		};
		initialized = true;
		break;
	case 'ping':
		result = {};
		break;
	case 'tools/list':
		if (!initialized) return rpcError(id, -32002, 'Initialize first');
		result = { tools: [...actions.values()] };
		break;
	case 'tools/call': {
		if (!initialized) return rpcError(id, -32002, 'Initialize first');
		const action = tools.get(params.name);
		if (!action) return rpcError(id, -32602, 'Unknown tool');
		try {
			result = { content: content(action, await agent.call(action, params.arguments)) };
		} catch (err) {
			result = { isError: true, content: [{ type: 'text', text: message(err) }] };
		}
		break;
	}
	default:
		return rpcError(id, -32601, 'Method not found');
	}
	return { jsonrpc: '2.0', id, result };
}

async function cli(action, args) {
	try {
		await write({ ok: true, result: await agent.call(action, args) });
	} catch (err) {
		process.exitCode = 1;
		await write({ ok: false, error: message(err) });
	}
}

function parse(input) {
	if (Buffer.byteLength(input) > limit) throw new AgentError('输入超过 2 MiB。');
	try { return JSON.parse(input.replace(/^\uFEFF/, '')); }
	catch { throw new AgentError('请输入 UTF-8 JSON 对象。'); }
}

async function main() {
	const [mode = '--stdio', ...extra] = process.argv.slice(2);
	if (extra.length) throw new AgentError('命令行只接受操作名，JSON 参数请用标准输入。');
	if (mode === '--help' || mode === '-h') {
		console.log('node scripts/agent/index.mjs [--stdio | --list | --batch | 操作名]\n' +
			'单次调用从 stdin 读取 JSON，批量调用每行一个 {"action":"status","args":{}}。\n' +
			'插件目标必须显式设置 LIVESTAGE_PORT 与 LIVESTAGE_TOKEN_FILE。');
		return;
	}
	if (mode === '--list') {
		await write([...actions].map(([action, def]) => ({ action, ...def })));
		return;
	}
	if (mode !== '--stdio' && mode !== '--batch') {
		if (!actions.has(mode)) throw new AgentError('未知操作，请用 --list 查看。');
		if (mode.startsWith('mock_')) throw new AgentError('模拟工具须在 --stdio 或 --batch 会话中调用。');
		let body = '';
		if (!process.stdin.isTTY) {
			process.stdin.setEncoding('utf8');
			for await (const chunk of process.stdin) {
				body += chunk;
				if (body.length > limit) throw new AgentError('输入超过 2 MiB。');
			}
		}
		await cli(mode, body.trim() ? parse(body) : {});
		return;
	}
	// Process writes in input order, including mock_start -> mock_attach.
	const reader = createInterface({ input: process.stdin, crlfDelay: Infinity, terminal: false });
	for await (const line of reader) {
		if (!line.trim()) continue;
		let req;
		try { req = parse(line); }
		catch (err) {
			if (mode === '--stdio') await write(rpcError(null, -32700, 'Parse error'));
			else {
				process.exitCode = 1;
				await write({ ok: false, error: message(err) });
			}
			continue;
		}
		if (mode === '--batch') await cli(req?.action, req?.args);
		else {
			const reply = await rpc(req);
			if (reply) await write(reply);
		}
	}
}

try {
	await main();
} catch (err) {
	process.exitCode = 1;
	await write({ ok: false, error: message(err) });
} finally {
	await agent.close();
}
