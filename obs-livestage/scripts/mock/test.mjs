import assert from "node:assert/strict";
import { once } from "node:events";
import { request } from "node:http";
import test from "node:test";
import { setTimeout as sleep } from "node:timers/promises";
import { Script } from "node:vm";
import { startMock } from "./server.mjs";

async function setup(t) {
	const mock = await startMock();
	t.after(() => mock.close());
	const base = "http://127.0.0.1:" + mock.port;
	const post = (path, input, headers = {}) => fetch(base + path, {
		method: "POST", redirect: "error", body: JSON.stringify(input),
		headers: { "Content-Type": "application/json", ...headers },
	});
	async function control(action, input = {}, code = 200) {
		const res = await post("/api/" + action, input, { Authorization: "Bearer " + mock.token });
		assert.equal(res.status, code, action);
		const data = await res.json();
		assert.equal(data.ok, code === 200, action);
		return data;
	}
	return { mock, base, post, control };
}

test("local dashboard, access checks and room operations", async t => {
	const { base, mock, post, control } = await setup(t);
	const page = await fetch(base, { redirect: "error" });
	const html = await page.text();
	const script = html.match(/<script nonce="([^"]+)">([\s\S]+?)<\/script>/);
	assert.ok(script && page.headers.get("content-security-policy").includes("'nonce-" + script[1] + "'"));
	assert.doesNotThrow(() => new Script(script[2]));
	assert.ok(!html.includes(mock.token));
	assert.equal((await post("/api/state", {})).status, 403);
	for (const headers of [{ Origin: "http://localhost:1234" }, { "Sec-Fetch-Site": "cross-site" }]) {
		const res = await post("/api/remove", { id: "202" }, { Authorization: "Bearer " + mock.token, ...headers });
		assert.equal(res.status, 403);
		assert.equal(res.headers.get("access-control-allow-origin"), null);
	}
	const spoof = request(base, { headers: { Host: "other.invalid:" + mock.port } });
	spoof.end();
	const [response] = await once(spoof, "response");
	assert.equal(response.statusCode, 403);
	response.resume();
	const { rooms } = await control("state");
	assert.deepEqual(rooms.map(r => r.link), [mock.links.A, mock.links.B]);
	const { rooms: added } = await control("add", { id: "303", name: "测试房间" });
	assert.equal(added[2].link, base + "/livestage-mock/room/303?Code=DEMO_303&Mid=303&Timestamp=1&CodeSign=fixture-303");
	await control("add", { id: "303", name: "重复" }, 400);
	await control("add", { id: "../a", name: "错误" }, 400);
	await control("send", { id: "303", count: 1001 }, 400);
	await control("send", { id: "303", type: "unknown" }, 400);
	await control("run", { id: "303", hz: 51 }, 400);
	assert.equal((await control("send", { id: "303" })).sent, 0);
	assert.ok((await control("run", { id: "303", hz: 5 })).rooms[2].running);
	assert.equal((await control("remove", { id: "303" })).rooms.length, 2);
	await control("drop", { id: "303" }, 400);
	const removed = await post("/livestage-mock/start",
		{ code: "DEMO_303", mid: "303", timestamp: "1", sign: "fixture-303" });
	assert.equal((await removed.json()).code, -3);
	const rejected = await post("/livestage-mock/start",
		{ code: "DEMO_A", mid: "101", timestamp: "1", sign: "wrong" });
	assert.equal((await rejected.json()).code, -3);
});

async function connect(base, link, post) {
	const { searchParams: q } = new URL(link);
	const res = await post("/livestage-mock/start", {
		code: q.get("Code"), mid: q.get("Mid"), timestamp: q.get("Timestamp"), sign: q.get("CodeSign"),
	});
	const info = await res.json();
	assert.equal(info.code, 0);
	const endpoint = new URL(info.host_server_url_list[0]);
	assert.equal(endpoint.origin, base.replace("http:", "ws:"));
	const ws = new WebSocket(endpoint.href);
	ws.binaryType = "arraybuffer";
	await once(ws, "open");
	const data = Buffer.from(JSON.stringify(info.auth_body));
	const head = Buffer.alloc(16);
	head.writeUInt32BE(16 + data.length);
	head.writeUInt16BE(16, 4);
	head.writeUInt16BE(1, 6);
	head.writeUInt32BE(7, 8);
	head.writeUInt32BE(1, 12);
	const authenticated = once(ws, "message");
	ws.send(Buffer.concat([head, data]));
	assert.equal(Buffer.from((await authenticated)[0].data).readUInt32BE(8), 8);
	return { ws, game: info.game_id };
}

async function receive(socket) {
	const [message] = await once(socket, "message");
	let data = Buffer.from(message.data);
	const events = [];
	while (data.length) {
		const end = data.readUInt32BE();
		assert.ok(end > 16 && end <= data.length);
		assert.equal(data.readUInt32BE(8), 5);
		events.push(JSON.parse(data.subarray(16, end)));
		data = data.subarray(end);
	}
	return events;
}

test("control requests deliver upstream wire events over a real loopback socket", { timeout: 10000 }, async t => {
	const { base, mock, post, control } = await setup(t);
	const { ws, game } = await connect(base, mock.links.A, post);
	const id = "101";
	const burst = receive(ws);
	const result = await control("send", { id, type: "DM", text: "第一批", count: 1000 });
	assert.equal(result.sent, 1000);
	assert.equal(result.clients, 1);
	const batch = await burst;
	assert.equal(batch.length, 1000);
	assert.equal(batch[999].data.msg, "第一批");
	assert.equal(batch[999].cmd, "LIVE_OPEN_PLATFORM_DM");
	const jsonl = [
		{ cmd: "LIVE_OPEN_PLATFORM_DM", data: { msg: "问好 https://other.invalid/", open_id: "private",
			uface: "https://other.invalid/avatar", uname: "private" } },
		{ cmd: "MARK", content: "private" },
		{ cmd: "DM", nickname: "private", content: "日志回放", room: "private" },
		{ cmd: "SUPER_CHAT", roomId: "101", content: "醒目", amountCny: 60, scId: "private" },
		{ cmd: "SUPER_CHAT", roomId: "202", content: "同编号", amountCny: 90, scId: "private" },
		{ cmd: "SUPER_CHAT_DEL", roomId: "101", scIds: ["private"] },
		{ cmd: "GIFT", giftName: "星星球", amountCny: 6, quantity: 3 },
		{ cmd: "GUARD", guardLevel: 2, quantity: 1 },
	].map(row => JSON.stringify(row)).join("\n");
	await control("replay", { id, jsonl: jsonl + "\n{" }, 400);
	assert.equal((await control("state")).rooms[0].sent, 1000);
	const replay = receive(ws);
	assert.equal((await control("replay", { id, jsonl })).sent, 7);
	const events = await replay;
	assert.doesNotMatch(JSON.stringify(events), /private|other\.invalid/);
	assert.equal(events[0].data.msg, "问好 [链接]");
	assert.equal(events[1].data.msg, "日志回放");
	assert.notEqual(events[3].data.msg_id, events[2].data.msg_id);
	assert.deepEqual(events[4].data.message_ids, [events[2].data.msg_id]);
	assert.equal(events[5].data.gift_name, "星星球");
	assert.equal(events[5].data.price, 2000);
	assert.equal(events[6].data.guard_level, 2);
	const continuous = receive(ws);
	await control("run", { id, type: "GIFT", hz: 20 });
	assert.equal((await continuous)[0].cmd, "LIVE_OPEN_PLATFORM_SEND_GIFT");
	const stopped = await control("stop", { id });
	assert.equal(stopped.rooms[0].running, false);
	await sleep(125);
	assert.equal((await control("state")).rooms[0].sent, stopped.rooms[0].sent);
	const closed = once(ws, "close");
	assert.equal((await control("drop", { id })).disconnected, 1);
	await closed;
	assert.equal((await post("/livestage-mock/close", { game_id: game }).then(r => r.json())).code, 0);
	assert.equal((await control("state")).rooms[0].online, 0);
});
