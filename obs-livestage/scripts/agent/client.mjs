import { request } from 'node:http';
import { lstat, readFile, realpath } from 'node:fs/promises';
import path from 'node:path';
import { AgentError, object, validate } from './tools.mjs';

const LOCAL = '127.0.0.1';
const MAX_RESULT = 16 * 1024 * 1024;

function tokenPath(file) {
	return typeof file === 'string' && path.isAbsolute(file) && !/^[\\/]{2}/.test(file)
		&& path.basename(file).toLowerCase() === 'agent.token'
		&& path.basename(path.dirname(file)).toLowerCase() === 'obs-livestage';
}

// Reading on each call permits rotation in the OBS dock without restarting MCP.
async function target(env) {
	const { LIVESTAGE_PORT: port, LIVESTAGE_TOKEN_FILE: file } = env;
	if (!/^[1-9]\d{3,4}$/.test(port || '') || Number(port) < 1024 || Number(port) > 65535 || !tokenPath(file))
		throw new AgentError('请明确设置 LIVESTAGE_PORT 和插件配置目录下 agent.token 的绝对路径 LIVESTAGE_TOKEN_FILE。');
	try {
		const st = await lstat(file);
		if (!st.isFile() || st.size > 128) throw new Error();
		const actual = await realpath(file);
		if (!tokenPath(actual)) throw new Error();
		const token = (await readFile(actual, 'utf8')).trim();
		if (/^[a-f0-9]{64}$/i.test(token)) return { port: Number(port), token };
	} catch { /* Local paths and OS errors do not belong in protocol output. */ }
	throw new AgentError('无法读取有效的 agent.token，请确认目标插件已启用智能体接口。');
}

function post({ port, token }, route, args) {
	const body = Buffer.from(JSON.stringify(args));
	return new Promise((resolve, reject) => {
		// node:http with a literal address and no Agent never follows redirects,
		// resolves hostnames, or sends the token through an environment proxy.
		const req = request({
			hostname: LOCAL, port, method: 'POST', path: route, agent: false,
			headers: {
				'Content-Type': 'application/json', 'Content-Length': body.length,
				Authorization: 'Bearer ' + token
			}
		}, res => {
			const chunks = [];
			let size = 0;
			res.on('error', () => reject(new AgentError('本机服务没有完整返回结果。')));
			res.on('data', chunk => {
				size += chunk.length;
				if (size > MAX_RESULT) {
					reject(new AgentError('本机服务的响应过大。'));
					res.destroy();
				} else chunks.push(chunk);
			});
			res.on('end', () => {
				const code = res.statusCode;
				if (code === 401) return reject(new AgentError('授权失败，请确认端口与令牌文件属于同一实例。'));
				if (code >= 300 && code < 400) return reject(new AgentError('本机接口不允许重定向。'));
				try {
					const reply = JSON.parse(Buffer.concat(chunks).toString('utf8'));
					if (object(reply) && (reply.ok === false || (code >= 200 && code < 300 && reply.ok === true)))
						return resolve(reply);
				} catch { /* Never surface untrusted raw responses. */ }
				reject(new AgentError('本机接口返回异常，HTTP ' + code));
			});
		});
		const timeout = setTimeout(() => req.destroy(), 15000);
		req.on('close', () => clearTimeout(timeout));
		req.on('error', () => reject(new AgentError('本机请求失败或超时。若为写操作，请先核对状态再决定是否重试。')));
		req.end(body);
	});
}

// Both CLI and MCP share the same output boundary. The server is expected to
// return safe data already; guard against accidental echoes on error paths.
const privateField = /^(?:token|agent_token|authorization|key|api_key|apikey|link|danmaku_link|url|codesign)$/i;
function clean(value, secrets) {
	if (typeof value === 'string') {
		for (const secret of secrets) {
			if (secret && value.includes(secret)) value = value.replaceAll(secret, '[已隐藏]');
		}
		return value.replace(/\bBearer\s+[^\s"']+|\bsk-[\w.-]{8,}|(?:https?|wss?):\/\/[^\s"'<>]*(?:CodeSign|token)=\S+/gi, '[已隐藏]');
	}
	if (Array.isArray(value)) return value.map(x => clean(x, secrets));
	if (!object(value)) return value;
	return Object.fromEntries(Object.entries(value).filter(([key]) => !privateField.test(key))
		.map(([key, item]) => [key, clean(item, secrets)]));
}

export function message(error) {
	return error instanceof AgentError ? error.message : '操作失败，未返回内部错误详情。';
}

export function createAgent(env = process.env) {
	let mock;
	async function close() {
		if (!mock) return;
		const active = mock;
		mock = null;
		await active.close();
	}

	async function plugin(action, args) {
		const instance = await target(env);
		if (instance.port === mock?.port) throw new AgentError('模拟服务与插件必须使用不同端口。');
		const result = await post(instance, '/api/v1/' + action, args);
		const secrets = [instance.token, args.key, args.link];
		if (!result.ok) throw new AgentError(clean(String(result.error || '插件拒绝此操作。'), secrets));
		if (!Object.hasOwn(result, 'result')) throw new AgentError('插件未返回 result。');
		return clean(result.result, secrets);
	}

	async function call(action, args = {}) {
		validate(action, args);
		if (!action.startsWith('mock_')) return plugin(action, args);
		if (action === 'mock_close') {
			await close();
			return { running: false };
		}
		if (action === 'mock_start') {
			if (mock) throw new AgentError('已启动模拟服务，请先关闭。');
			if (args.port && args.port === Number(env.LIVESTAGE_PORT)) throw new AgentError('请选择不同于插件的端口。');
			const { startMock } = await import('../mock/server.mjs');
			mock = await startMock({ port: args.port ?? 0 });
			if (mock.port === Number(env.LIVESTAGE_PORT)) {
				await close();
				throw new AgentError('模拟端口冲突，请重新选择端口。');
			}
		}
		if (!mock) throw new AgentError('请先在同一会话调用 mock_start。');
		const state = action === 'mock_start' || action === 'mock_attach';
		const reply = await post(mock, '/api/' + (state ? 'state' : action.slice(5)), state ? {} : args);
		const secrets = [mock.token, ...(reply.rooms || []).map(r => r.link)];
		if (!reply.ok) throw new AgentError(clean(String(reply.error || '模拟服务拒绝此操作。'), secrets));
		if (action === 'mock_attach') {
			const room = reply.rooms.find(r => String(r.id) === args.id);
			if (!room) throw new AgentError('不存在此模拟房间。');
			const url = new URL(room.link);
			if (url.origin !== 'http://' + LOCAL + ':' + mock.port || !url.pathname.startsWith('/livestage-mock/room/'))
				throw new AgentError('已拒绝非本机模拟链接。');
			return plugin('rooms.save', { name: args.name || '模拟 ' + room.name, link: room.link });
		}
		const { ok, ...data } = reply;
		return clean({ ...data, running: true, port: mock.port }, secrets);
	}
	return { call, close };
}
