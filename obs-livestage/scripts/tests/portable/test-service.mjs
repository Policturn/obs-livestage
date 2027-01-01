import assert from "node:assert/strict";
import { once } from "node:events";
import test from "node:test";
import { brotliDecompressSync, inflateSync } from "node:zlib";
import { startFixture } from "./fake-service.mjs";

function packets(buffer, op, proto = 1) {
	const bodies = [];
	while (buffer.length) {
		const length = buffer.readUInt32BE(0);
		assert.ok(length >= 16 && length <= buffer.length);
		assert.equal(buffer.readUInt16BE(4), 16);
		assert.equal(buffer.readUInt16BE(6), proto);
		assert.equal(buffer.readUInt32BE(8), op);
		bodies.push(buffer.subarray(16, length));
		buffer = buffer.subarray(length);
	}
	return bodies;
}

async function receive(socket) {
	const [message] = await once(socket, "message");
	assert.ok(message.data instanceof ArrayBuffer);
	return Buffer.from(message.data);
}

function clientPacket(op, body) {
	const data = Buffer.from(JSON.stringify(body));
	const header = Buffer.alloc(16);
	header.writeUInt32BE(16 + data.length);
	header.writeUInt16BE(16, 4);
	header.writeUInt16BE(1, 6);
	header.writeUInt32BE(op, 8);
	header.writeUInt32BE(1, 12);
	return Buffer.concat([header, data]);
}

async function exchange(socket, op, body) {
	const reply = receive(socket);
	socket.send(clientPacket(op, body));
	const bodies = packets(await reply, op + 1);
	assert.equal(bodies.length, 1);
	return bodies[0];
}

test("loopback service authenticates, frames chat and isolates rooms", { timeout: 10000 }, async t => {
	const fixture = await startFixture();
	let closed = false;
	t.after(() => { if (!closed) return fixture.close(); });
	const host = "127.0.0.1:" + fixture.port;
	async function post(path, body) {
		const res = await fetch("http://" + host + path, {
			method: "POST", redirect: "error",
			headers: { "Content-Type": "application/json" },
			body: JSON.stringify(body),
		});
		assert.equal(res.status, 200);
		return res.json();
	}

	async function connect(room, mid) {
		const info = await post("/start", {
			code: "DEMO_" + room, mid, timestamp: "1", sign: "fixture-" + room,
		});
		assert.equal(info.code, 0);
		assert.equal(String(info.anchor_info.room_id), mid);
		assert.equal(info.anchor_info.open_id, "owner-" + room);
		const endpoint = new URL(info.host_server_url_list[0]);
		assert.equal(endpoint.origin, "ws://" + host);
		const socket = new WebSocket(endpoint.href);
		socket.binaryType = "arraybuffer";
		await once(socket, "open");
		assert.equal(JSON.parse(await exchange(socket, 7, info.auth_body)).code, 0);
		assert.equal((await exchange(socket, 2, info.auth_body)).length, 4);
		const { starts, auth, online, beats } = fixture.stats[room];
		assert.deepEqual([starts, auth, online, beats], [1, 1, 1, 1]);
		return { socket, game: info.game_id, endpoint, auth: info.auth_body };
	}

	const a = await connect("A", "101");
	const b = await connect("B", "202");
	const events = ["测试一", "测试二"].map(msg => ({ cmd: "LIVE_OPEN_PLATFORM_DM", data: { msg } }));
	const bReply = receive(b.socket);
	for (const format of ["plain", "zlib", "brotli", "zlib-packets", "brotli-packets"]) {
		const reply = receive(a.socket);
		assert.equal(fixture.send("A", events, format), 1);
		const [codec, nested] = format.split("-");
		const proto = { plain: 1, zlib: 2, brotli: 3 }[codec];
		const unpack = { plain: x => x, zlib: inflateSync, brotli: brotliDecompressSync }[codec];
		let bodies = packets(await reply, 5, proto).map(body => unpack(body));
		if (nested) {
			assert.equal(bodies.length, 1);
			bodies = packets(bodies[0], 5);
		}
		assert.deepEqual(bodies.map(body => JSON.parse(body)), events, format);
	}

	const marker = { cmd: "LIVE_OPEN_PLATFORM_DM", data: { msg: "B" } };
	assert.equal(fixture.send("B", marker), 1);
	assert.deepEqual(packets(await bReply, 5).map(body => JSON.parse(body)), [marker]);
	const bClosed = once(b.socket, "close");
	assert.equal(fixture.drop("B"), 1);
	await bClosed;
	assert.equal(fixture.send("B", marker), 0);
	const aReply = receive(a.socket);
	assert.equal(fixture.send("A", events[0]), 1);
	assert.deepEqual(JSON.parse(packets(await aReply, 5)[0]), events[0]);
	assert.equal(fixture.stats.B.online, 0);
	assert.equal(fixture.stats.A.online, 1);
	assert.equal((await post("/close", { game_id: b.game })).code, 0);
	assert.equal((await post("/start", {
		code: "DEMO_A", mid: "101", timestamp: "1", sign: "wrong",
	})).code, -3);

	// A valid session URL alone is insufficient, even with another room's auth.
	const invalid = new WebSocket(a.endpoint.href);
	await once(invalid, "open");
	const rejected = once(invalid, "close");
	invalid.send(clientPacket(7, b.auth));
	await rejected;
	assert.equal(fixture.stats.A.auth, 1);
	assert.equal(fixture.stats.A.online, 1);

	const mirror = new WebSocket(a.endpoint.href);
	mirror.binaryType = "arraybuffer";
	await once(mirror, "open");
	assert.equal(JSON.parse(await exchange(mirror, 7, a.auth)).code, 0);
	assert.equal(fixture.stats.A.online, 2);
	const replies = Promise.all([receive(a.socket), receive(mirror)]);
	const batch = Array(1024).fill(events[0]);
	assert.equal(fixture.send("A", batch), 2);
	for (const reply of await replies) {
		assert.ok(reply.length > 65535);
		assert.equal(packets(reply, 5).length, batch.length);
	}
	const aClosed = once(a.socket, "close");
	const mirrorClosed = once(mirror, "close");
	await fixture.close();
	closed = true;
	await Promise.all([aClosed, mirrorClosed]);
	assert.equal(fixture.stats.A.online, 0);
});
