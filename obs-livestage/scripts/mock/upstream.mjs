// Simulated external service. No OBS, plugin code, real credentials or external sockets.
import { createHash, randomUUID } from "node:crypto";
import { createServer } from "node:http";
import { isDeepStrictEqual } from "node:util";
import { brotliCompressSync, constants, deflateSync } from "node:zlib";

function initialStats() {
	return { starts: 0, auth: 0, online: 0, beats: 0 };
}

function localRequest(req, port) {
	const host = "127.0.0.1:" + port;
	const { origin, "sec-fetch-site": site } = req.headers;
	return req.headers.host === host &&
		(origin === undefined || origin === "http://" + host) &&
		(site === undefined || site === "none" || site === "same-origin");
}

export function credentials(key, id) {
	return { code: "DEMO_" + key, mid: String(id), timestamp: "1", sign: "fixture-" + key };
}

const maxInput = 64 * 1024;

function packet(op, data, version = 1) {
	const body = Buffer.isBuffer(data) ? data : Buffer.from(JSON.stringify(data));
	const header = Buffer.alloc(16);
	header.writeUInt32BE(16 + body.length);
	header.writeUInt16BE(16, 4);
	header.writeUInt16BE(version, 6);
	header.writeUInt32BE(op, 8);
	header.writeUInt32BE(1, 12);
	return Buffer.concat([header, body]);
}

function eventsFrame(events, format) {
	const list = Array.isArray(events) ? events : [events];
	if (!list.length) throw new Error("Expected at least one event");
	const plain = () => Buffer.concat(list.map(event => packet(5, event)));
	if (format === "plain") return plain();
	if (!/^(zlib|brotli)(-packets)?$/.test(format)) throw new Error("Unknown event format");
	const zlib = format.startsWith("zlib");
	const options = { params: { [constants.BROTLI_PARAM_QUALITY]: 3 } };
	const encode = bytes => packet(5, zlib ? deflateSync(bytes) : brotliCompressSync(bytes, options), zlib ? 2 : 3);
	if (format.endsWith("-packets")) return encode(plain());
	return Buffer.concat(list.map(event => encode(Buffer.from(JSON.stringify(event)))));
}

function frame(bytes, opcode = 2) {
	const n = bytes.length;
	const header = Buffer.alloc(n < 126 ? 2 : n <= 0xffff ? 4 : 10);
	header[0] = 0x80 | opcode;
	header[1] = n < 126 ? n : n <= 0xffff ? 126 : 127;
	if (n >= 126 && n <= 0xffff) header.writeUInt16BE(n, 2);
	if (n > 0xffff) header.writeBigUInt64BE(BigInt(n), 2);
	return Buffer.concat([header, bytes]);
}

// The bridge only sends short, unfragmented binary WS messages (auth and heartbeat).
// TCP can split or coalesce them, including in the initial HTTP upgrade read.
function readClient(socket, head, onBinary) {
	let pending = Buffer.alloc(0);
	function consume(chunk) {
		pending = Buffer.concat([pending, chunk]);
		while (pending.length >= 2 && !socket.destroyed) {
			const opcode = pending[0] & 15;
			if ((pending[0] & 0xf0) !== 0x80 || !(pending[1] & 0x80)) return socket.destroy();
			const size = pending[1] & 127;
			const offset = size < 126 ? 2 : size === 126 ? 4 : 10;
			if (pending.length < offset + 4) return;
			const n = size < 126 ? size : size === 126 ? pending.readUInt16BE(2) : Number(pending.readBigUInt64BE(2));
			if (n > maxInput || (opcode >= 8 && n > 125)) return socket.destroy();
			if (pending.length < offset + 4 + n) return;
			const body = pending.subarray(offset + 4, offset + 4 + n);
			for (let i = 0; i < n; i++) body[i] ^= pending[offset + (i % 4)];
			pending = pending.subarray(offset + 4 + n);
			if (opcode === 8) return socket.end(frame(body, 8));
			if (opcode === 9) socket.write(frame(body, 10));
			else if (opcode === 2) onBinary(body);
			else if (opcode !== 10) return socket.destroy();
		}
	}
	socket.on("data", consume);
	consume(head);
}

export async function startUpstream({ listenPort = 0, prefix = "", handle } = {}) {
	const rooms = { A: 101, B: 202 };
	const stats = { A: initialStats(), B: initialStats() };
	const sessions = new Map();
	const sockets = new Set();
	const clients = new Map();
	let port;

	function disconnect(socket) {
		const client = clients.get(socket);
		if (client?.authenticated) stats[client.room].online--;
		clients.delete(socket);
		socket.destroy();
	}

	const server = createServer(async (req, res) => {
		function reply(data, status = 200) {
			res.writeHead(status, { "Content-Type": "application/json" });
			res.end(JSON.stringify(data));
		}
		res.setHeader("Cache-Control", "no-store");
		res.setHeader("X-Content-Type-Options", "nosniff");
		res.setHeader("Referrer-Policy", "no-referrer");
		res.setHeader("Cross-Origin-Resource-Policy", "same-origin");
		res.setHeader("X-Frame-Options", "DENY");
		if (!localRequest(req, port)) return reply({ code: -1 }, 403);
		if (![prefix + "/start", prefix + "/close"].includes(req.url)) {
			if (!handle) return reply({ code: -1 }, 404);
			try { return await handle(req, res, reply); }
			catch { return reply({ ok: false, error: "处理请求失败" }, 500); }
		}
		if (req.method !== "POST" || !/^application\/json\b/i.test(req.headers["content-type"] || ""))
			return reply({ code: -1 }, 400);
		let input;
		try {
			let raw = "";
			req.setEncoding("utf8");
			for await (const chunk of req) {
				raw += chunk;
				if (raw.length > maxInput) return reply({ code: -1 }, 413);
			}
			input = JSON.parse(raw);
		} catch {
			return reply({ code: -1 }, 400);
		}
		if (req.url === prefix + "/close") {
			const id = input?.game_id;
			if (!sessions.delete(id)) return reply({ code: -3 });
			for (const [socket, client] of clients) if (client.id === id) disconnect(socket);
			return reply({ code: 0 });
		}
		const room = Object.keys(rooms).find(key => isDeepStrictEqual(input, credentials(key, rooms[key])));
		if (!room) return reply({ code: -3 });
		// An abruptly terminated bridge cannot issue /close. Reclaim abandoned sessions.
		const now = Date.now();
		const active = new Set([...clients.values()].map(client => client.id));
		for (const [id, session] of sessions)
			if (!active.has(id) && now - session.created > 60000) sessions.delete(id);
		if (sessions.size >= 256) return reply({ code: -1 }, 503);
		stats[room].starts++;
		const id = randomUUID();
		const auth = { roomid: rooms[room], key: randomUUID(), protover: 3 };
		sessions.set(id, { room, auth, created: now });
		reply({
			code: 0, game_id: id, auth_body: auth,
			anchor_info: { room_id: rooms[room], uname: "示例主播" + room, open_id: "owner-" + room },
			host_server_url_list: ["ws://127.0.0.1:" + port + "/ws/" + id],
		});
	});

	server.on("connection", socket => {
		sockets.add(socket);
		socket.on("error", () => socket.destroy());
		socket.on("close", () => {
			sockets.delete(socket);
			disconnect(socket);
		});
	});
	server.on("upgrade", (req, socket, head) => {
		if (!localRequest(req, port)) return socket.destroy();
		const id = req.url.match(/^\/ws\/([a-f0-9-]+)$/)?.[1];
		const session = sessions.get(id);
		const key = req.headers["sec-websocket-key"];
		if (!session || !key || req.headers.upgrade?.toLowerCase() !== "websocket") return socket.destroy();
		const accept = createHash("sha1").update(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
		socket.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
			"Sec-WebSocket-Accept: " + accept + "\r\n\r\n");
		const { room, auth } = session;
		const client = { id, room, authenticated: false };
		clients.set(socket, client);
		socket.setTimeout(120000, () => disconnect(socket));
		readClient(socket, head, body => {
			if (body.length < 16 || body.readUInt32BE() !== body.length || body.readUInt16BE(4) !== 16) {
				return disconnect(socket);
			}
			const op = body.readUInt32BE(8);
			if (op === 7 && !client.authenticated) {
				let data;
				try { data = JSON.parse(body.subarray(16).toString()); } catch { return disconnect(socket); }
				if (!isDeepStrictEqual(data, auth)) return disconnect(socket);
				client.authenticated = true;
				stats[room].auth++;
				stats[room].online++;
				socket.write(frame(packet(8, { code: 0 })));
			} else if (op === 2 && client.authenticated) {
				stats[room].beats++;
				socket.write(frame(packet(3, Buffer.alloc(4))));
			} else disconnect(socket);
		});
	});
	await new Promise((resolve, reject) => {
		server.once("error", reject);
		server.listen(listenPort, "127.0.0.1", resolve);
	});
	port = server.address().port;

	function send(room, events, format = "plain") {
		if (!Object.hasOwn(rooms, room)) throw new Error("Unknown room");
		const bytes = frame(eventsFrame(events, format));
		let count = 0;
		for (const [socket, client] of clients) {
			if (client.room !== room || !client.authenticated || !socket.writable) continue;
			if (socket.writableLength > 4 * 1024 * 1024) {
				disconnect(socket);
				continue;
			}
			socket.write(bytes);
			count++;
		}
		return count;
	}

	function drop(room) {
		if (!Object.hasOwn(rooms, room)) throw new Error("Unknown room");
		let count = 0;
		for (const [socket, client] of clients) {
			if (client.room !== room) continue;
			disconnect(socket);
			count++;
		}
		return count;
	}

	async function close() {
		const closed = new Promise(resolve => server.close(resolve));
		for (const socket of sockets) disconnect(socket);
		sessions.clear();
		await closed;
	}
	function add(room, id) {
		if (Object.hasOwn(rooms, room)) throw new Error("Duplicate room");
		rooms[room] = Number(id);
		stats[room] = initialStats();
	}

	function remove(room) {
		drop(room);
		for (const [id, session] of sessions) if (session.room === room) sessions.delete(id);
		delete rooms[room];
		delete stats[room];
	}

	return { port, stats, send, drop, close, add, remove };
}
