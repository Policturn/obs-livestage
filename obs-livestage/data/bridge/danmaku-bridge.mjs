#!/usr/bin/env node
/* Livestage danmaku bridge - Copyright (C) 2026 Mishiki (GPL-2.0)
 * 由插件拉起的子进程：连接插件 /bridge 通道（role "danmaku:<独立连接编号>"），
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
const ROLE = cfg.role || "danmaku"; /* 插件根据连接编号路由到所有订阅页面 */
if (!LINK) { console.error("danmaku-bridge: config has no link"); process.exit(1); }

/* 链接 query 里取四个身份参数 */
let link;
try { link = new URL(LINK); } catch {
	console.error("danmaku-bridge: invalid link");
	process.exit(1);
}
const q = link.searchParams;
const params = {
	code: q.get("Code"),
	mid: q.get("Mid"),
	timestamp: q.get("Timestamp"),
	sign: q.get("CodeSign"),
};
for (const [k, v] of Object.entries(params)) {
	if (!v) { console.error("danmaku-bridge: link missing " + k); process.exit(1); }
}

// 先识别模拟入口，再严格匹配原文。错误的本机链接不能退回正式 API。
const mock = /livestage-mock/i.test(LINK.split("?")[0]) ||
	/^(127\.|localhost$|\[::1\]$)/i.test(link.hostname) ||
	(link.protocol === "http:" && link.hostname !== "blc.huixinghao.cn");
if (mock) {
	const match = /^http:\/\/127\.0\.0\.1:([1-9]\d{3,4})\/livestage-mock\/room\/(\d+)\?/.exec(LINK);
	if (!match || Number(match[1]) < 1024 || Number(match[1]) > 65535 ||
	    match[2] !== params.mid || LINK.includes("#") ||
	    ["Code", "Mid", "Timestamp", "CodeSign"].some(key => q.getAll(key).length !== 1)) {
		console.error("danmaku-bridge: invalid local mock link");
		process.exit(1);
	}
}
const API_HOST = mock ? link.origin + "/livestage-mock" : "https://blc-api.huixinghao.cn";

function upstreamUrl(info) {
	const url = info.host_server_url_list?.[0];
	if (!mock) return url || "wss://broadcastlv.chat.bilibili.com:443/sub";
	const prefix = "ws://" + link.host + "/ws/";
	if (typeof url !== "string" || !url.startsWith(prefix) || !/^[A-Za-z0-9_-]+$/.test(url.slice(prefix.length)))
		throw new Error("模拟弹幕连接地址无效");
	return url;
}

const HEADER_LEN = 16;
const OP_HEARTBEAT = 2, OP_MESSAGE = 5, OP_AUTH = 7, OP_AUTH_REPLY = 8;
const HEARTBEAT_MS = 30_000;
const MAX_RETRY_MS = 60_000;

let up = null;
let closing = false;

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

function* parseFrames(buf) {
	let offset = 0;
	while (offset + HEADER_LEN <= buf.length) {
		const packetLen = buf.readUInt32BE(offset);
		if (packetLen < HEADER_LEN || packetLen > buf.length - offset) break;
		const headerLen = buf.readUInt16BE(offset + 4);
		const proto = buf.readUInt16BE(offset + 6);
		const op = buf.readUInt32BE(offset + 8);
		if (headerLen >= HEADER_LEN && headerLen <= packetLen)
			yield { op, proto, body: buf.subarray(offset + headerLen, offset + packetLen) };
		offset += packetLen;
	}
}

function unpack(proto, body) {
	if (!body.length) return null;
	try {
		if (proto === 0 || proto === 1) return body;
		const options = { maxOutputLength: 8 * 1024 * 1024 };
		if (proto === 2) return zlib.inflateSync(body, options);
		if (proto === 3) return zlib.brotliDecompressSync(body, options);
	} catch { return null; }
	return null;
}

function readJson(body) {
	try { return body && JSON.parse(body.toString("utf8")); } catch { return null; }
}

function* decodeMessages({ proto, body }) {
	const bytes = unpack(proto, body);
	if (!bytes) return;
	// 压缩内容可能是单条 JSON 或一层完整协议包。限长内的包长高字节必为 0。
	if ((proto === 2 || proto === 3) && bytes[0] === 0) {
		for (const inner of parseFrames(bytes)) {
			if (inner.op === OP_MESSAGE && (inner.proto === 0 || inner.proto === 1))
				yield readJson(inner.body);
		}
	} else {
		yield readJson(bytes);
	}
}

/* ---------------- 事件规范化 ---------------- */

function sentAtMs(value) {
	if (typeof value === "string" && /^\d+$/.test(value)) value = Number(value);
	if (!Number.isSafeInteger(value)) return;
	if (value >= 1e9 && value < 1e10) return value * 1000;
	if (value >= 1e12 && value < 1e13) return value;
}

function normalize(evt, anchorOpenId) {
	const cmd0 = (evt.cmd || "").split(":")[0];
	const d = evt.data || {};
	const isAnchor = openId => !!anchorOpenId && openId === anchorOpenId;
	switch (cmd0) {
		case "LIVE_OPEN_PLATFORM_DM":
			return { cmd: "DM", uname: d.uname, uface: d.uface, msg: d.msg,
				open_id: d.open_id, isAnchor: isAnchor(d.open_id),
				is_admin: typeof d.is_admin === "boolean" || d.is_admin === 0 || d.is_admin === 1 ? d.is_admin : undefined,
				reply_uname: typeof d.reply_uname === "string" ? d.reply_uname : undefined,
				sent_at_ms: sentAtMs(d.timestamp) ?? sentAtMs(evt.timestamp),
				guard_level: d.guard_level || 0,
				fans_medal: { name: d.fans_medal_name, level: d.fans_medal_level,
					      wearing: !!d.fans_medal_wearing_status },
				emoji_img_url: d.emoji_img_url || "" };
		case "LIVE_OPEN_PLATFORM_SEND_GIFT":
			return { cmd: "GIFT", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: isAnchor(d.open_id),
				gift: { name: d.gift_name, num: d.gift_num, price: d.price, paid: !!d.paid } };
		case "LIVE_OPEN_PLATFORM_SUPER_CHAT":
			return { cmd: "SUPER_CHAT", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: isAnchor(d.open_id),
				sc: { rmb: d.rmb, message: d.message, msg_id: String(d.msg_id) } };
		case "LIVE_OPEN_PLATFORM_SUPER_CHAT_DEL":
			return { cmd: "SUPER_CHAT_DEL",
				sc: { msg_ids: (d.message_ids || []).map(String) } };
		case "LIVE_OPEN_PLATFORM_GUARD":
			return { cmd: "GUARD", uname: d.user_info?.uname, uface: d.user_info?.uface,
				open_id: d.user_info?.open_id,
				isAnchor: isAnchor(d.user_info?.open_id),
				guard_level: d.guard_level, num: d.num };
		case "LIVE_OPEN_PLATFORM_LIKE":
			return { cmd: "LIKE", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: isAnchor(d.open_id), like_count: d.like_count || 1,
				fans_medal: { name: d.fans_medal_name, level: d.fans_medal_level,
					      wearing: !!d.fans_medal_wearing_status } };
		case "LIVE_OPEN_PLATFORM_LIVE_ROOM_ENTER":
			return { cmd: "ENTER", uname: d.uname, uface: d.uface, open_id: d.open_id,
				isAnchor: isAnchor(d.open_id) };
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
			redirect: mock ? "error" : "follow",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify(params),
			signal: AbortSignal.timeout(15000),
		});
		if (mock && (res.redirected || (res.status >= 300 && res.status < 400)))
			throw new Error("模拟弹幕服务不允许重定向");
	} catch (e) {
		/* 插件会把这句话显示在 Dock 上：说清楚是哪一步不通 */
		throw new Error("连不上弹幕姬服务器，请检查网络后重试");
	}
	const data = await res.json().catch(() => null);
	if (data?.code !== 0) {
		// Do not pass raw upstream errors, signed URLs or response bodies to HTML.
		throw new Error(data?.code === -3 || data?.code === -401
			? "弹幕链接无效或已过期，请重新生成链接" : "弹幕姬暂时无法建立连接");
	}
	return data;
}

async function closeGame(gameId) {
	try {
		await fetch(`${API_HOST}/close`, {
			method: "POST",
			redirect: mock ? "error" : "follow",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify({ game_id: gameId }),
			signal: AbortSignal.timeout(5000),
		});
	} catch { /* 尽力而为 */ }
}

async function runSession() {
	setStatus("connecting");
	const info = await startGame();
	const anchor = info.anchor_info || {};
	const anchorOpenId = anchor.open_id;
	let authenticated = false;
	try {
		await new Promise((resolve) => {
			const ws = new WebSocket(upstreamUrl(info));
			ws.binaryType = "arraybuffer";
			let done = false, heartbeat, deadline;
			const finish = (error) => {
				if (done) return;
				done = true;
				clearInterval(heartbeat);
				clearTimeout(deadline);
				setStatus("disconnected", { error });
				try { ws.close(); } catch (_) {}
				resolve();
			};
			const watch = (ms) => {
				clearTimeout(deadline);
				deadline = setTimeout(() => finish("直播间连接超时，正在重试"), ms);
			};
			watch(20000);
			ws.onopen = () => {
				if (!done) ws.send(makePacket(info.auth_body, OP_AUTH));
			};
			ws.onmessage = (ev) => {
				if (done) return;
				for (const f of parseFrames(Buffer.from(ev.data))) {
					if (f.op === OP_AUTH_REPLY && !authenticated) {
						if (readJson(unpack(f.proto, f.body))?.code !== 0) {
							finish("bilibili ws auth failed");
							return;
						}
						authenticated = true;
						const room = String(anchor.room_id || "");
						setStatus("connected", { anchor: {
							uname: typeof anchor.uname === "string" ? anchor.uname : "",
							room_id: /^[0-9]+$/.test(room) ? room : ""
						} });
						heartbeat = setInterval(() => {
							if (ws.readyState === WebSocket.OPEN)
								ws.send(makePacket(info.auth_body, OP_HEARTBEAT));
						}, HEARTBEAT_MS);
					} else if (authenticated && f.op === OP_MESSAGE) {
						for (const evt of decodeMessages(f)) {
							if (typeof evt?.cmd !== "string") continue;
							try {
								sendUp({ type: "danmaku", data: normalize(evt, anchorOpenId), ts: evt.timestamp });
							} catch (_) { /* A malformed event cannot take down the room. */ }
						}
					}
				}
				if (authenticated) watch(HEARTBEAT_MS * 3);
			};
			ws.onclose = () => finish("直播间连接已断开，正在重试");
			ws.onerror = () => finish("直播间连接失败，正在重试");
		});
	} finally {
		await closeGame(info.game_id);
	}
	return authenticated;
}

async function main() {
	up = new WebSocket(WS_URL);
	up.onclose = () => { closing = true; process.exit(0); };
	up.onerror = () => { try { up.close(); } catch (_) {} };
	await new Promise(resolve => {
		up.onopen = () => {
			up.send(JSON.stringify({ role: ROLE, token: TOKEN }));
			resolve();
		};
	});
	let failures = 0;
	while (!closing) {
		try {
			failures = (await runSession()) ? 0 : failures + 1;
		} catch (e) {
			failures++;
			const reason = /^(连不上弹幕姬服务器|弹幕链接无效或已过期|弹幕姬暂时无法建立连接)/.test(e.message)
				? e.message : "直播间连接失败，正在重试";
			setStatus("disconnected", { error: reason });
		}
		if (!closing) await sleep(Math.min(5000 * 2 ** Math.max(0, failures - 1), MAX_RETRY_MS));
	}
}

main().catch(() => process.exit(1));
