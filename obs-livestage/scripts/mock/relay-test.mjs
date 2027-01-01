import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomUUID } from "node:crypto";
import { once } from "node:events";
import { readFile, rm } from "node:fs/promises";
import test from "node:test";
import { sanitize, intervalMs, Recorder } from "./relay.mjs";

const viewer = { uid: 98432101, uname: "原始昵称", face: "私有头像地址", extra: "隐藏字段" };

function check(raw, expected) {
	const row = sanitize({ ...raw, extra: "隐藏字段" });
	assert.ok(row);
	for (const [key, value] of Object.entries(expected)) assert.equal(row[key], value, key);
	assert.doesNotMatch(JSON.stringify(row), /原始昵称|98432101|私有头像地址|隐藏字段/);
	for (const key of ["uid", "uname", "face", "open_id", "extra", "info", "data", "raw"]) {
		assert.ok(!Object.hasOwn(row, key), "不得回传 " + key);
	}
	return row;
}

test("DANMU_MSG、开放平台弹幕和扁平日志统一为匿名弹幕", () => {
	for (const raw of [
		{ cmd: "DANMU_MSG", info: [[], "你好", [viewer.uid, viewer.uname]] },
		{ cmd: "LIVE_OPEN_PLATFORM_DM", data: { ...viewer, open_id: "隐藏字段", msg: "你好" } },
		{ cmd: "DM", nickname: viewer.uname, content: "你好", ts: 1700000000000 },
	]) {
		const row = check(raw, { cmd: "DM", content: "你好" });
		assert.match(row.nickname, /^模拟观众/);
		assert.ok(Number.isFinite(row.ts));
	}
});

test("礼物数量和价格、醒目留言金额、上舰等级保留在日志中", () => {
	check({
		cmd: "SEND_GIFT",
		data: { ...viewer, giftName: "星星", num: 3, price: 2000, coin_type: "gold" },
	}, { cmd: "GIFT", giftName: "星星", quantity: 3, amountCny: 6 });
	check({
		cmd: "SEND_GIFT",
		data: { ...viewer, giftName: "免费礼物", num: 2, price: 1000, coin_type: "silver" },
	}, { cmd: "GIFT", quantity: 2, amountCny: 0 });
	check({
		cmd: "SUPER_CHAT_MESSAGE",
		data: { message: "感谢主播", price: 30, user_info: viewer },
	}, { cmd: "SUPER_CHAT", content: "感谢主播", amountCny: 30 });
	check({
		cmd: "GUARD_BUY",
		data: { ...viewer, guard_level: 2, num: 1 },
	}, { cmd: "GUARD", guardLevel: 2 });
});

test("未知事件不透传", () => {
	assert.equal(sanitize({ cmd: "UNSUPPORTED", data: viewer }), null);
});

test("回放优先使用相对时间，其次使用时间戳，倍速只应用一次", () => {
	const start = { ts: 1000, elapsedMs: 200 };
	const next = { ts: 1600, elapsedMs: 600 };
	assert.equal(intervalMs(null, start, 1), 0);
	assert.equal(intervalMs(start, next, 1), 400);
	assert.equal(intervalMs(start, next, 2), 200);
	assert.equal(intervalMs({ ts: 1000 }, { ts: 1600 }, 2), 300);
	assert.equal(intervalMs(next, start, 1), 0);
	assert.equal(intervalMs({ ts: 1600 }, { ts: 1000 }, 1), 0);
});

test("录制超过上限后按时间顺序保留最新记录", () => {
	const recorder = new Recorder(3);
	assert.deepEqual(recorder.rows(), []);
	for (let i = 0; i < 8; i++) recorder.add({ cmd: "DM", content: String(i), ts: 1000 + i });
	assert.deepEqual(recorder.rows().map(row => row.content), ["5", "6", "7"]);
});

test("stdin 经本机认证和 WS 发送，按时间回放，录制只保留脱敏末条", { timeout: 10000 }, async t => {
	const filename = "relay-test-" + randomUUID() + ".jsonl";
	const output = new URL(filename, import.meta.url);
	const child = spawn(process.execPath, ["relay.mjs", "--mode", "replay", "--port", "0", "--speed", "2",
		"--record", filename, "--limit", "1", "--wait", "5"], { cwd: new URL(".", import.meta.url), windowsHide: true });
	const closed = once(child, "close");
	t.after(async () => {
		if (child.exitCode === null) child.kill();
		await closed;
		await rm(output, { force: true });
	});
	const [log] = await once(child.stderr, "data");
	const base = log.toString().match(/http:\/\/127\.0\.0\.1:\d+/)?.[0];
	assert.ok(base);
	const res = await fetch(base + "/livestage-mock/start", {
		method: "POST", redirect: "error", headers: { "Content-Type": "application/json" },
		body: JSON.stringify({ code: "DEMO_A", mid: "101", timestamp: "1", sign: "fixture-A" }),
	});
	const info = await res.json();
	const endpoint = new URL(info.host_server_url_list[0]);
	assert.equal(endpoint.origin, base.replace("http:", "ws:"));
	const socket = new WebSocket(endpoint.href);
	socket.binaryType = "arraybuffer";
	await once(socket, "open");
	const auth = Buffer.from(JSON.stringify(info.auth_body));
	const header = Buffer.alloc(16);
	header.writeUInt32BE(16 + auth.length);
	header.writeUInt16BE(16, 4);
	header.writeUInt16BE(1, 6);
	header.writeUInt32BE(7, 8);
	header.writeUInt32BE(1, 12);
	const packets = [];
	socket.onmessage = message => {
		const data = Buffer.from(message.data);
		if (data.readUInt32BE(8) === 5) packets.push({ at: Date.now(), event: JSON.parse(data.subarray(16)) });
	};
	socket.send(Buffer.concat([header, auth]));
	child.stdin.end([
		{ cmd: "DM", content: "第一条", ts: 1000, ...viewer },
		{ cmd: "UNKNOWN", content: "跳过", ts: 1050 },
		{ cmd: "DM", content: "第二条", ts: 1500, ...viewer },
	].map(e => JSON.stringify(e)).join("\n"));
	assert.equal((await closed)[0], 0);
	assert.deepEqual(packets.map(p => p.event.data.msg), ["第一条", "第二条"]);
	assert.ok(packets.every(p => !Object.hasOwn(p.event.data, "open_id")));
	assert.ok(packets[1].at - packets[0].at >= 125);
	assert.doesNotMatch(JSON.stringify(packets), /原始昵称|98432101|私有头像地址|隐藏字段/);
	const recorded = await readFile(output, "utf8");
	assert.equal(JSON.parse(recorded).content, "第二条");
	assert.doesNotMatch(recorded, /原始昵称|98432101|私有头像地址|隐藏字段/);
});
