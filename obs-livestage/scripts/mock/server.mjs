#!/usr/bin/env node
import { randomBytes } from "node:crypto";
import { readFile } from "node:fs/promises";
import { pathToFileURL } from "node:url";
import { parseArgs } from "node:util";
import { credentials, startUpstream } from "./upstream.mjs";
import { makeEvent, parseReplay, types } from "./events.mjs";

const prefix = "/livestage-mock";
const formats = ["plain", "zlib", "brotli", "zlib-packets", "brotli-packets"];

function newRoom(id, name) {
	const key = id === "101" ? "A" : id === "202" ? "B" : id;
	return { id, key, name, sent: 0, sequence: 0, type: "DM", hz: 1, timer: null };
}

function stop(room) {
	clearInterval(room.timer);
	room.timer = null;
}

async function readInput(req) {
	let size = 0;
	const chunks = [];
	for await (const chunk of req) {
		// Allow JSON escaping when a 512 KiB replay is sent inside a JSON string.
		if ((size += chunk.length) > 2 * 1024 * 1024) throw new Error("请求过大");
		chunks.push(chunk);
	}
	let input;
	try { input = JSON.parse(Buffer.concat(chunks).toString("utf8")); }
	catch { throw new Error("需要 JSON 请求体"); }
	if (!input || typeof input !== "object" || Array.isArray(input)) throw new Error("需要 JSON 对象");
	return input;
}

export async function startMock({ port = 0 } = {}) {
	if (!Number.isInteger(port) || (port !== 0 && (port < 1024 || port > 65535)))
		throw new Error("端口须为 1024–65535 或 0");
	const token = randomBytes(32).toString("hex");
	const rooms = new Map([["101", newRoom("101", "Room A")], ["202", newRoom("202", "Room B")]]);
	const transport = await startUpstream({ listenPort: port, prefix, handle });
	const base = "http://127.0.0.1:" + transport.port;

	function link(room) {
		const { code, mid, timestamp, sign } = credentials(room.key, room.id);
		const params = new URLSearchParams({ Code: code, Mid: mid, Timestamp: timestamp, CodeSign: sign });
		return base + prefix + "/room/" + mid + "?" + params;
	}

	function state() {
		return [...rooms.values()].map(room => ({
			id: room.id, name: room.name, link: link(room), ...transport.stats[room.key],
			sent: room.sent, running: Boolean(room.timer), hz: room.hz, type: room.type,
		}));
	}

	function publish(room, items, format) {
		const clients = transport.stats[room.key].online ? transport.send(room.key, items, format) : 0;
		const sent = clients ? items.length : 0;
		room.sent += sent;
		return { sent, clients };
	}

	function action(name, input) {
		if (name === "state") return;
		const { id, type = "DM", format = "plain", text = "", count = 1, hz = 1 } = input;
		if (typeof id !== "string" || !/^[1-9]\d{0,11}$/.test(id)) throw new Error("房间号须为 1–12 位正整数文本");
		if (name === "add") {
			if (rooms.has(id)) throw new Error("房间号已存在");
			if (rooms.size >= 32) throw new Error("最多创建 32 个房间");
			if (typeof input.name !== "string" || !input.name.trim() || input.name.trim().length > 32)
				throw new Error("房间名称须为 1–32 个字符");
			const room = newRoom(id, input.name.trim());
			transport.add(room.key, id);
			rooms.set(id, room);
			return;
		}
		const room = rooms.get(id);
		if (!room) throw new Error("房间不存在");
		switch (name) {
		case "remove":
			stop(room);
			transport.remove(room.key);
			rooms.delete(id);
			return;
		case "stop":
			return stop(room);
		case "drop":
			return { disconnected: transport.drop(room.key) };
		}
		if (!formats.includes(format)) throw new Error("不支持的封包格式");
		if (name === "replay") return publish(room, parseReplay(room, input.jsonl), format);
		if (!types.includes(type)) throw new Error("不支持的事件类型");
		if (typeof text !== "string" || text.length > 300) throw new Error("文本不能超过 300 字");
		if (name === "send") {
			if (!Number.isInteger(count) || count < 1 || count > 1000) throw new Error("一次发送 1–1000 条");
			return publish(room, Array.from({ length: count }, () => makeEvent(room, type, text)), format);
		}
		if (name === "run") {
			if (!Number.isFinite(hz) || hz < 0.1 || hz > 50) throw new Error("每秒可发送 0.1–50 条");
			stop(room);
			room.hz = hz;
			room.type = type;
			room.timer = setInterval(() => {
				if (transport.stats[room.key].online) publish(room, [makeEvent(room, type, text)], format);
			}, 1000 / hz);
			return;
		}
		throw new Error("未知控制操作");
	}

	async function handle(req, res, reply) {
		if (req.method === "GET" && req.url === "/") {
			const html = await readFile(new URL("./index.html", import.meta.url), "utf8");
			const nonce = randomBytes(18).toString("base64");
			res.writeHead(200, {
				"Content-Type": "text/html; charset=utf-8",
				"Content-Security-Policy": "default-src 'none'; connect-src 'self'; script-src 'nonce-" + nonce +
					"'; style-src 'unsafe-inline'; img-src data:; base-uri 'none'; frame-ancestors 'none'; form-action 'none'",
			});
			return res.end(html.replaceAll("<script>", '<script nonce="' + nonce + '">'));
		}
		const match = /^\/api\/(state|add|remove|send|run|stop|drop|replay)$/.exec(req.url);
		if (req.method !== "POST" || !match) return reply({ ok: false, error: "路径不存在" }, 404);
		if (req.headers.authorization !== "Bearer " + token)
			return reply({ ok: false, error: "请重新打开终端显示的完整控制台地址" }, 403);
		if (!/^application\/json(?:;|$)/i.test(req.headers["content-type"] || ""))
			return reply({ ok: false, error: "需要 application/json" }, 415);
		try {
			const result = action(match[1], await readInput(req));
			reply({ ok: true, rooms: state(), ...result });
		} catch (error) {
			reply({ ok: false, error: error.message }, 400);
		}
	}

	async function close() {
		for (const room of rooms.values()) stop(room);
		await transport.close();
	}

	return {
		port: transport.port, token, url: base + "/#" + token,
		links: { A: link(rooms.get("101")), B: link(rooms.get("202")) },
		stats: transport.stats, send: transport.send, drop: transport.drop, close,
	};
}

async function main() {
	const { values } = parseArgs({ options: {
		port: { type: "string", default: "18081" },
		json: { type: "boolean" }, help: { type: "boolean", short: "h" },
	} });
	if (values.help) {
		console.log("node scripts/mock/server.mjs [--port 18081] [--json]\n使用 --port 0 自动分配本机端口。");
		return;
	}
	if (!/^\d+$/.test(values.port)) throw new Error("需要数字端口");
	const mock = await startMock({ port: Number(values.port) });
	const { port, token, url, links } = mock;
	if (values.json) console.log(JSON.stringify({ port, token, url, links }));
	else console.log("请在本机打开模拟弹幕姬控制台\n" + url + "\n此地址仅限本人使用。按 Ctrl+C 退出。");
	process.once("SIGINT", mock.close);
	process.once("SIGTERM", mock.close);
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
	main().catch(error => {
		console.error(error.code === "EADDRINUSE" ? "端口已占用，请更换 --port 或使用 --port 0。" : error.message);
		process.exitCode = 1;
	});
}
