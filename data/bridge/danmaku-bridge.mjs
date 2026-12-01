#!/usr/bin/env node
/* Livestage danmaku bridge - Copyright (C) 2026 Mishiki (GPL-2.0)
 * 由插件拉起的子进程：连接插件 /bridge 通道（role "danmaku"），
 * 用弹幕姬链接换凭据并常驻 B站开放平台 WSS，规范化事件上行。
 * 配置（ws 地址、令牌、角色、弹幕姬链接）由插件写在标准输入上，一行 JSON。
 * 命令行任何进程都看得到，链接里的签名不能放在那里。
 * 手动运行: echo {"ws":"…","token":"…","role":"danmaku:test","link":"…"} | node danmaku-bridge.mjs
 */
import zlib from "node:zlib";

/* 读完整标准输入直到 EOF（插件写完配置就关掉写端） */
async function readConfig() {
	let text = "";
	process.stdin.setEncoding("utf8");
	for await (const chunk of process.stdin)
		text += chunk;
	try {
		return JSON.parse(text);
	} catch (_) {
		console.error("danmaku-bridge: no config on stdin (the plugin starts it)");
		process.exit(1);
	}
}

const cfg = await readConfig();
/* The plugin checks the Node version before starting this script; this is the
 * second line of defence (it also lands in the plugin's self-check output) */
if (typeof WebSocket === "undefined") {
	console.error("danmaku-bridge: this Node.js is too old (" + process.version + "). The bridges need Node.js 22 or newer");
	process.exit(1);
}
const WS_URL = cfg.ws || "ws://127.0.0.1:17321/bridge";
const LINK = cfg.link;
const TOKEN = cfg.token || ""; /* 插件每次启动随机生成，注册时出示 */
const ROLE = cfg.role || "danmaku"; /* 形如 "danmaku:<频道>"：事件只发给对应的源页面 */
if (!LINK) { console.error("danmaku-bridge: config has no link"); process.exit(1); }

const API_HOST = "https://blc-api.huixinghao.cn";

/* 链接 query 里取四个身份参数 */
const q = new URL(LINK).searchParams;
const params = {
	code: q.get("Code"),
	mid: q.get("Mid"),
	timestamp: q.get("Timestamp"),
	sign: q.get("CodeSign"),
};
for (const [k, v] of Object.entries(params)) {
	if (!v) { console.error("danmaku-bridge: link missing " + k); process.exit(1); }
}

const HEADER_LEN = 16;
const OP_HEARTBEAT = 2, OP_MESSAGE = 5, OP_AUTH = 7, OP_AUTH_REPLY = 8;
const HEARTBEAT_MS = 30_000;
const MAX_RETRY_MS = 60_000;

let up = null;
let closing = false;

function log(...a) { console.log("[danmaku-bridge]", ...a); }

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

function sendUp(obj) {
	try { up && up.readyState === WebSocket.OPEN && up.send(JSON.stringify(obj)); } catch (_) {}
}

/* state: connected | connecting | disconnected；error 说明为什么没连上（链接过期等） */
function setStatus(state, extra) {
	sendUp(Object.assign({ type: "status", state }, extra || {}));
}

/* ---------------- 协议 ---------------- */

function makePacket(body, op) {
	const payload = Buffer.from(JSON.stringify(body), "utf8");
	const header = Buffer.alloc(HEADER_LEN);
	header.writeUInt32BE(HEADER_LEN + payload.length, 0);
	header.writeUInt16BE(HEADER_LEN, 4);
	header.writeUInt16BE(1, 6);
	header.writeUInt32BE(op, 8);
	header.writeUInt32BE(1, 12);
	return Buffer.concat([header, payload]);
}

function parseFrames(buf) {
	const frames = [];
	let offset = 0;
	while (offset + HEADER_LEN <= buf.length) {
		const packetLen = buf.readUInt32BE(offset);
		const headerLen = buf.readUInt16BE(offset + 4);
		const proto = buf.readUInt16BE(offset + 6);
		const op = buf.readUInt32BE(offset + 8);
		frames.push({ op, proto, body: buf.subarray(offset + headerLen, offset + packetLen) });
		offset += packetLen;
		if (packetLen <= 0) break;
	}
	return frames;
}

function decodeBody(proto, body) {
	if (!body.length) return null;
	try {
		if (proto === 0 || proto === 1) return JSON.parse(body.toString("utf8"));
		if (proto === 2) return JSON.parse(zlib.inflateSync(body).toString("utf8"));
		if (proto === 3) return JSON.parse(zlib.brotliDecompressSync(body).toString("utf8"));
	} catch { return null; }
	return null;
}

/* ---------------- 事件规范化 ---------------- */

function normalize(evt, anchorOpenId) {
	const cmd0 = (evt.cmd || "").split(":")[0];
	const d = evt.data || {};
	switch (cmd0) {
		case "LIVE_OPEN_PLATFORM_DM":
			return { cmd: "DM", uname: d.uname, uface: d.uface, msg: d.msg,
				open_id: d.open_id, isAnchor: d.open_id === anchorOpenId,
				guard_level: d.guard_level || 0,
				fans_medal: { name: d.fans_medal_name, level: d.fans_medal_level,
					      wearing: !!d.fans_medal_wearing_status },
				emoji_img_url: d.emoji_img_url || "" };
		case "LIVE_OPEN_PLATFORM_SEND_GIFT":
			return { cmd: "GIFT", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: d.open_id === anchorOpenId,
				gift: { name: d.gift_name, num: d.gift_num, price: d.price, paid: !!d.paid } };
		case "LIVE_OPEN_PLATFORM_SUPER_CHAT":
			return { cmd: "SUPER_CHAT", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: d.open_id === anchorOpenId,
				sc: { rmb: d.rmb, message: d.message, msg_id: String(d.msg_id) } };
		case "LIVE_OPEN_PLATFORM_SUPER_CHAT_DEL":
			return { cmd: "SUPER_CHAT_DEL",
				sc: { msg_ids: (d.message_ids || []).map(String) } };
		case "LIVE_OPEN_PLATFORM_GUARD":
			return { cmd: "GUARD", uname: d.user_info?.uname, uface: d.user_info?.uface,
				open_id: d.user_info?.open_id,
				isAnchor: d.user_info?.open_id === anchorOpenId,
				guard_level: d.guard_level, num: d.num };
		case "LIVE_OPEN_PLATFORM_LIKE":
			return { cmd: "LIKE", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: d.open_id === anchorOpenId, like_count: d.like_count || 1,
				fans_medal: { name: d.fans_medal_name, level: d.fans_medal_level,
					      wearing: !!d.fans_medal_wearing_status } };
		case "LIVE_OPEN_PLATFORM_LIVE_ROOM_ENTER":
			return { cmd: "ENTER", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: d.open_id === anchorOpenId };
		case "LIVE_OPEN_PLATFORM_LIVE_START":
			return { cmd: "LIVE_START", title: d.title, area_name: d.area_name };
		case "LIVE_OPEN_PLATFORM_LIVE_END":
			return { cmd: "LIVE_END" };
		default:
			return { cmd: "UNKNOWN", raw_cmd: evt.cmd, raw: d };
	}
}

/* ---------------- 主循环 ---------------- */

async function startGame() {
	let res;
	try {
		res = await fetch(`${API_HOST}/start`, {
			method: "POST",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify(params),
		});
	} catch (e) {
		/* 插件会把这句话显示在 Dock 上：说清楚是哪一步不通 */
		throw new Error(`连不上弹幕姬服务器 ${API_HOST}（检查网络或代理）：${e.cause?.code || e.message}`);
	}
	const data = await res.json();
	if (data.code !== 0) {
		const hint = data.code === -3 || data.code === -401
			? "  —— 弹幕链接无效或已过期，请重新生成链接" : "";
		throw new Error(`/start code=${data.code} ${data.desc || ""}${hint}`);
	}
	return data;
}

async function closeGame(gameId) {
	try {
		await fetch(`${API_HOST}/close`, {
			method: "POST",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify({ game_id: gameId }),
		});
	} catch { /* 尽力而为 */ }
}

async function runSession() {
	setStatus("connecting");
	const info = await startGame();
	const anchor = info.anchor_info || {};
	const anchorOpenId = anchor.open_id;
	log("room connected:", anchor.uname, "room_id=" + anchor.room_id);

	await new Promise((resolve) => {
		const wsUrl = (info.host_server_url_list || [])[0] ||
			"wss://broadcastlv.chat.bilibili.com:443/sub";
		const ws = new WebSocket(wsUrl);
		ws.binaryType = "arraybuffer";
		let hbTimer = null;

		const shutdown = () => { closing = true; clearInterval(hbTimer); try { ws.close(); } catch (_) {} };

		ws.onopen = () => ws.send(makePacket(info.auth_body, OP_AUTH));

		ws.onmessage = (ev) => {
			const buf = Buffer.from(ev.data);
			for (const f of parseFrames(buf)) {
				if (f.op === OP_AUTH_REPLY) {
					const r = decodeBody(f.proto, f.body);
					if (!r || r.code !== 0) {
						const detail = f.body.toString("utf8").slice(0, 200);
						log("auth failed:", detail);
						/* 说清楚为什么：桥随后退出，由插件按退避重拉 */
						setStatus("disconnected", { error: "bilibili ws auth failed: " + detail });
						shutdown();
						return;
					}
					log("bilibili ws authed");
					setStatus("connected", { anchor: { uname: anchor.uname, room_id: anchor.room_id } });
					hbTimer = setInterval(() => {
						if (ws.readyState === WebSocket.OPEN)
							ws.send(makePacket(info.auth_body, OP_HEARTBEAT));
					}, HEARTBEAT_MS);
				} else if (f.op === OP_MESSAGE) {
					const evt = decodeBody(f.proto, f.body);
					if (evt) sendUp({ type: "danmaku", data: normalize(evt, anchorOpenId), ts: evt.timestamp });
				}
			}
		};

		ws.onclose = () => {
			clearInterval(hbTimer);
			resolve();
		};
		ws.onerror = () => { /* onclose 会跟着触发 */ };
	});

	await closeGame(info.game_id);
}

async function main() {
	up = new WebSocket(WS_URL);
	up.onopen = () => {
		up.send(JSON.stringify({ role: ROLE, token: TOKEN }));
		log("bridge up");
	};
	up.onclose = () => { closing = true; log("bridge down, exit"); process.exit(0); };
	up.onerror = () => { try { up.close(); } catch (_) {} };

	await sleep(500); /* 等 bridge 注册落定 */

	let failures = 0; /* 连续换不到凭据 / 连不上的次数 */
	while (!closing) {
		try {
			await runSession();
			failures = 0;
		} catch (e) {
			failures++;
			log("session error:", e.message);
			setStatus("disconnected", { error: e.message });
		}
		if (closing) break;
		/* 连不上就别一直 5 秒一次硬试：链接过期时每分钟刷十几次接口，
		 * 如果是被限流则越试越连不上。5s → 10s → … 最长 60s */
		const delay = Math.min(5000 * 2 ** (failures - 1), MAX_RETRY_MS);
		await sleep(delay); /* 连上过再断开：failures 为 0，仍是 5 秒重连 */
	}
	process.exit(0);
}

main().catch((e) => { console.error("fatal:", e); process.exit(1); });
