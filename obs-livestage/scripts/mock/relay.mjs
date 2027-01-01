#!/usr/bin/env node
// Local pipe only. No upstream URL, login, credentials or file input.
import { createHmac, randomBytes } from "node:crypto";
import { open } from "node:fs/promises";
import { setTimeout as sleep } from "node:timers/promises";
import { pathToFileURL } from "node:url";
import { parseArgs } from "node:util";
import { makeEvent } from "./events.mjs";
import { startMock } from "./server.mjs";

const salt = randomBytes(32);
const mapping = new Map(Object.entries({
	DANMU_MSG: "DM", DM: "DM", SEND_GIFT: "GIFT", GIFT: "GIFT", GUARD_BUY: "GUARD", GUARD: "GUARD",
	SUPER_CHAT_MESSAGE: "SUPER_CHAT", SUPER_CHAT: "SUPER_CHAT", SUPER_CHAT_MESSAGE_DELETE: "SUPER_CHAT_DEL",
	SUPER_CHAT_DEL: "SUPER_CHAT_DEL", LIKE_INFO_V3_CLICK: "LIKE", LIKE: "LIKE", LIVE_ROOM_ENTER: "ENTER",
	INTERACT_WORD: "ENTER", ENTER: "ENTER", LIVE_START: "LIVE_START", LIVE: "LIVE_START",
	LIVE_END: "LIVE_END", PREPARING: "LIVE_END",
}));

function text(input) {
	if (typeof input !== "string") return "";
	return input.slice(0, 1024).replace(/(?:[a-z]{1,16}:)?\/\/\S+|www\.\S+/gi, "[链接]")
		.replace(/\b(?:codesign|token|authorization|api[_-]?key|sign)\s*[:=]\s*\S+/gi, "[已隐藏]")
		.replace(/[\u0000-\u001f]/g, " ").trim().slice(0, 300);
}

function scalar(value) {
	return typeof value === "string" || typeof value === "number" ? String(value).slice(0, 128) : "";
}

function finite(value) {
	return Number.isFinite(value) && value >= 0 && value <= Number.MAX_SAFE_INTEGER;
}

// Message numbers are pseudonyms scoped to this process and source room.
// A deletion still targets its matching SC, including across separate lines.
function messageId(room, value) {
	const id = scalar(value);
	if (!id) return "";
	return createHmac("sha256", salt).update(JSON.stringify([scalar(room), id])).digest("hex").slice(0, 24);
}

export function sanitize(raw) {
	if (typeof raw?.cmd !== "string") return null;
	const key = raw.cmd.split(":", 1)[0].replace(/^LIVE_OPEN_PLATFORM_/, "");
	const cmd = mapping.get(key);
	if (!cmd) return null;
	const d = raw.data ?? raw;
	if (typeof d !== "object" || Array.isArray(d)) return null;
	if (key === "INTERACT_WORD" && d.msg_type !== 1) return null;
	const owner = d.room_id ?? d.roomid ?? raw.roomId ?? raw.providerId;
	const row = { cmd, nickname: "模拟观众", content: "", quantity: 1, ts: finite(raw.ts) ? raw.ts : Date.now() };
	if (finite(raw.elapsedMs)) row.elapsedMs = raw.elapsedMs;
	const quantity = d.quantity ?? d.gift_num ?? d.num ?? d.like_count;
	if (Number.isInteger(quantity) && quantity > 0 && quantity <= 1000000) row.quantity = quantity;
	switch (cmd) {
	case "DM":
		row.content = text(key === "DANMU_MSG" ? raw.info?.[1] : d.msg ?? d.content);
		if (!row.content) return null;
		break;
	case "GIFT":
		row.giftName = text(d.giftName ?? d.gift_name);
		if (!row.giftName) return null;
		if (finite(d.amountCny)) row.amountCny = d.amountCny;
		else if (d.paid || d.coin_type === "gold")
			row.amountCny = finite(d.price) ? d.price * row.quantity / 1000 : null;
		else row.amountCny = 0;
		break;
	case "SUPER_CHAT":
		row.content = text(d.message ?? d.content);
		if (!row.content) return null;
		row.scId = messageId(owner, d.msg_id ?? d.id ?? d.scId);
		row.amountCny = finite(d.amountCny ?? d.rmb ?? d.price) ? d.amountCny ?? d.rmb ?? d.price : null;
		break;
	case "SUPER_CHAT_DEL": {
		const ids = d.message_ids ?? d.ids ?? d.scIds;
		if (!Array.isArray(ids)) return null;
		row.scIds = ids.slice(0, 100).map(id => messageId(owner, id)).filter(Boolean);
		if (!row.scIds.length) return null;
		break;
	}
	case "GUARD":
		row.guardLevel = d.guard_level ?? d.guardLevel;
		if (![1, 2, 3].includes(row.guardLevel)) return null;
		break;
	case "LIVE_START":
		row.content = text(d.title ?? d.content);
		break;
	}
	return row;
}

export function intervalMs(previous, next, speed) {
	if (!previous) return 0;
	const field = finite(previous.elapsedMs) && finite(next.elapsedMs) ? "elapsedMs" : "ts";
	if (!finite(previous[field]) || !finite(next[field])) return 0;
	return Math.max(0, Math.round((next[field] - previous[field]) / speed));
}

export class Recorder {
	constructor(limit) {
		if (!Number.isInteger(limit) || limit < 1 || limit > 5000) throw new Error("录制条数须为 1–5000");
		this.buffer = new Array(limit);
		this.count = 0;
	}
	add(item) {
		this.buffer[this.count++ % this.buffer.length] = item;
	}
	rows() {
		const n = this.buffer.length;
		if (this.count <= n) return this.buffer.slice(0, this.count);
		const head = this.count % n;
		return [...this.buffer.slice(head), ...this.buffer.slice(0, head)];
	}
}

// Limit the unfinished line too, so a broken exporter cannot grow RAM forever.
async function* inputLines(stream) {
	stream.setEncoding("utf8");
	let pending = "", overflow = false;
	for await (const chunk of stream) {
		let start = 0;
		while (start < chunk.length) {
			const end = chunk.indexOf("\n", start);
			if (!overflow) {
				pending += chunk.slice(start, end < 0 ? undefined : end);
				if (Buffer.byteLength(pending) > 65536) { overflow = true; pending = ""; }
			}
			if (end < 0) break;
			yield pending.trim();
			pending = "";
			overflow = false;
			start = end + 1;
		}
	}
	if (pending || overflow) yield pending.trim();
}

function wire(room, row) {
	const event = makeEvent(room, row.cmd, row.content, {
		level: row.guardLevel, amount: row.amountCny, gift: row.giftName, quantity: row.quantity,
		paid: row.amountCny > 0, price: Math.round(row.amountCny * 1000 / row.quantity), ids: row.scIds,
	});
	if (row.cmd === "SUPER_CHAT" && row.scId) event.data.msg_id = row.scId;
	// makeEvent only generates local avatars and demo identities. Do not
	// invent metadata about the sender's admin, reply or fan status.
	const user = event.data.user_info || event.data;
	for (const field of ["open_id", "is_admin", "reply_uname", "fans_medal_name", "fans_medal_level", "fans_medal_wearing_status"])
		delete user[field];
	return event;
}

async function main() {
	const { values } = parseArgs({ options: {
		mode: { type: "string", default: "live" }, room: { type: "string", default: "101" },
		port: { type: "string", default: "18081" }, wait: { type: "string" }, speed: { type: "string", default: "1" },
		record: { type: "string" }, limit: { type: "string", default: "500" }, help: { type: "boolean", short: "h" },
	} });
	if (values.help) {
		console.log("stdin JSONL | node scripts/mock/relay.mjs [--mode live|replay] [--room 101|202] [--port 18081] " +
			"[--speed 1] [--wait 秒数] [--record 新文件.jsonl --limit 500]");
		return;
	}
	const replay = values.mode === "replay";
	const speed = Number(values.speed), wait = Number(values.wait ?? (replay ? 60 : 0));
	if (!["live", "replay"].includes(values.mode) || !["101", "202"].includes(values.room) ||
	    !(speed >= 0.1 && speed <= 100) || !(wait >= 0 && wait <= 3600) || !/^\d+$/.test(values.port))
		throw new Error("参数无效，请查看 --help");
	const recorder = new Recorder(Number(values.limit));
	const room = { id: values.room, sequence: 0 };
	const key = values.room === "101" ? "A" : "B";
	const mock = await startMock({ port: Number(values.port) });
	const abort = new AbortController();
	const stop = () => { abort.abort(); process.stdin.destroy(); };
	process.once("SIGINT", stop);
	process.once("SIGTERM", stop);
	let output, previous, accepted = 0, dropped = 0, sent = 0;
	try {
		if (values.record) {
			if (!/^[^\\/:*?"<>|\u0000-\u001f]+\.jsonl$/i.test(values.record))
				throw new Error("请指定当前目录下的新 JSONL 文件名");
			output = await open(values.record, "wx", 0o600);
		}
		console.error("本机控制台（勿分享）\n" + mock.url + "\n转入房间 " + room.id + "，请只连接支持模拟链接的新版 Livestage。");
		const delay = ms => sleep(ms, undefined, { signal: abort.signal });
		if (wait) {
			const deadline = Date.now() + wait * 1000;
			while (!mock.stats[key].online) {
				if (Date.now() >= deadline) throw new Error("等待本地接收端超时");
				await delay(100);
			}
		}
		for await (const line of inputLines(process.stdin)) {
			let row, clock;
			try {
				const raw = JSON.parse(line);
				row = sanitize(raw);
				// Never mix a generated reception time with a historical journal timestamp.
				clock = { elapsedMs: raw.elapsedMs, ts: raw.ts };
			} catch { /* Do not echo input. */ }
			if (!row) { dropped++; continue; }
			if (replay) {
				let ms = intervalMs(previous, clock, speed);
				while (ms > 0) {
					const step = Math.min(ms, 60000);
					await delay(step);
					ms -= step;
				}
			}
			previous = clock;
			accepted++;
			if (output) recorder.add(row);
			if (mock.stats[key].online && mock.send(key, wire(room, row))) sent++;
		}
		if (sent) await delay(200);
	} catch (error) {
		if (!abort.signal.aborted) throw error;
	} finally {
		await mock.close();
		if (output) {
			try { await output.writeFile(recorder.rows().map(row => JSON.stringify(row) + "\n").join("")); }
			finally { await output.close(); }
		}
		console.error("有效 " + accepted + " 条，已转发 " + sent + " 条，跳过 " + dropped + " 条。");
	}
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href)
	main().catch(error => {
		console.error(error.code === "EEXIST" ? "录制文件已存在，拒绝覆盖。" : error.message);
		process.exitCode = 1;
	});
