// node --test scripts/tests/test-sdk.cjs
// The real SDK runs in a VM with no network, OBS, credentials or wall-clock waits.
'use strict';
const assert = require('node:assert/strict');
const test = require('node:test');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

const code = fs.readFileSync(path.join(__dirname, '../../data/sdk.js'), 'utf8');
const plain = value => JSON.parse(JSON.stringify(value));

function page({ search = '?skin=demo&ch=room_v1', protocol = 'http:', failOnce = false, window = {} } = {}) {
	const sockets = [], errors = [], timers = new Map();
	let nextId = 0;
	let now = new Date(2026, 11, 13, 23, 59, 59, 250).getTime(); // local Sunday
	class LocalDate extends Date {
		constructor(...args) { super(...(args.length ? args : [now])); }
		static now() { return now; }
	}
	class Socket {
		constructor(url) {
			if (failOnce) { failOnce = false; throw new Error('offline'); }
			this.url = url;
			this.readyState = 1;
			this.sent = [];
			sockets.push(this);
		}
		send(message) { this.sent.push(JSON.parse(message)); }
		message(obj) { this.onmessage({ data: JSON.stringify(obj) }); }
		close() { this.readyState = 3; this.onclose(); }
	}
	vm.runInNewContext(code, {
		window, location: { search, protocol, host: 'local.invalid:17331' },
		Date: LocalDate, URLSearchParams, WebSocket: Socket,
		setTimeout(fn, delay) {
			const id = nextId++;
			timers.set(id, { fn, at: now + delay });
			return id;
		},
		clearTimeout(id) { timers.delete(id); },
		console: { error(...args) { errors.push(args); } }
	}, { filename: 'sdk.js' });
	function advance(ms) {
		now += ms;
		for (const [id, task] of [...timers]) {
			if (task.at <= now && timers.delete(id)) task.fn();
		}
	}
	return { sdk: window.Livestage, sockets, errors, timers, advance, now: () => now };
}

test('v1 envelope and merged providers are passed through without template classification', () => {
	const { sdk, sockets, timers } = page();
	assert.equal(sdk.version, 1);
	assert.equal(sockets[0].url, 'ws://local.invalid:17331/events?ch=room_v1');
	const all = [], danmaku = [], clear = [];
	sdk.on('*', e => all.push(e));
	sdk.on('danmaku', e => danmaku.push(e));
	sdk.on('test_clear', e => clear.push(e.data.kind));
	const base = { v: 1, type: 'danmaku', ch: 'room_v1', ts: 47 };
	const events = [
		{ ...base, provider: { id: 'main', name: '主台' }, data: { cmd: 'DM', msg: 'hello' } },
		{ ...base, provider: { id: 'guest', name: '嘉宾' }, data: { cmd: 'GIFT', gift: { num: 3 } } },
		{ ...base, data: { cmd: 'LIKE' } },
		{ ...base, test: true, data: { cmd: 'SUPER_CHAT' } },
		{ v: 1, type: 'caption', data: { seq: 1, phase: 'final', text: '你好' } },
		{ v: 1, type: 'test_clear', data: { kind: 'danmaku' } },
		{ v: 1, type: 'test_clear', data: { kind: 'caption' } },
		{ v: 1, type: 'new-producer', data: { value: 1 } }
	];
	for (const event of events) sockets[0].message(event);
	assert.deepEqual(plain(all), events);
	assert.deepEqual(plain(danmaku), events.slice(0, 4));
	assert.deepEqual(clear, ['danmaku', 'caption']);
	assert.equal(timers.size, 0);
});

test('status snapshots survive edits to event data and previous snapshots', () => {
	const { sdk, sockets } = page({ search: '', protocol: 'https:' });
	assert.equal(sockets[0].url, 'wss://local.invalid:17331/events');
	assert.equal(sdk.status(), null);
	sdk.on('status', e => { e.data.danmaku_feeds.length = 0; });
	const data = { caption: 'idle', danmaku_feeds: [{ ch: 'main', name: '主台' }] };
	sockets[0].message({ type: 'status', data });
	const snapshot = sdk.status();
	assert.deepEqual(plain(snapshot), data);
	snapshot.danmaku_feeds[0].name = 'other';
	assert.deepEqual(plain(sdk.status()), data);
	sockets[0].message({ type: 'status', data: { ...data, caption: 'listening' } });
	assert.equal(sdk.status().caption, 'listening');
});

test('subscriptions are independent, idempotent, and safe to change while handling events', () => {
	const { sdk, sockets, errors } = page();
	const received = [];
	const echo = () => received.push('echo');
	const remove = sdk.on('custom', echo);
	sdk.on('custom', echo);
	remove();
	remove();
	const once = sdk.on('custom', () => {
		once();
		removeLater();
		sdk.on('custom', () => received.push('new'));
		throw new Error('one template callback failed');
	});
	const removeLater = sdk.on('custom', () => received.push('removed'));
	sdk.on('*', e => received.push(e.type));
	sockets[0].onmessage({ data: 'bad JSON' });
	sockets[0].message(null);
	sockets[0].message({});
	sockets[0].message({ type: 'custom' });
	sockets[0].message({ type: 'custom' });
	assert.deepEqual(received, ['echo', 'custom', 'echo', 'new', 'custom']);
	assert.equal(errors.length, 1);
});

test('clock is local, synchronous, aligned to the next second and demand-driven', () => {
	const { sdk, timers, advance, now } = page();
	const fields = {
		unixMs: now(), iso: new Date(now()).toISOString(), year: 2026, month: 12,
		day: 13, hour: 23, minute: 59, second: 59, weekday: 0
	};
	assert.deepEqual(plain(sdk.clock()), fields);
	const wildcard = [], a = [], b = [];
	sdk.on('*', e => wildcard.push(e));
	assert.equal(timers.size, 0);
	const unA = sdk.on('clock', e => a.push(e));
	const unB = sdk.on('clock', e => b.push(e));
	assert.deepEqual(plain(a), [{ v: 1, type: 'clock', ts: now(), data: fields }]);
	assert.deepEqual(plain(a), plain(b));
	assert.equal(timers.size, 1);
	assert.equal(wildcard.length, 0);
	advance(749);
	assert.equal(a.length, 1);
	advance(1);
	assert.equal(a[1].ts, now());
	assert.equal(a[1].data.second, 0);
	assert.equal(a[1].data.day, 14);
	assert.equal(a[1].data.weekday, 1);
	assert.equal(wildcard.length, 1);
	unA();
	advance(7250); // a suspended page resumes with a single current event
	assert.equal(a.length, 2);
	assert.equal(b.length, 3);
	assert.equal(b[2].data.second, 7);
	assert.equal(timers.size, 1);
	advance(750);
	assert.equal(b[3].data.second, 8);
	unB();
	assert.equal(timers.size, 0);
	advance(10000);
	assert.equal(wildcard.length, 3);
});

test('network recovery preserves page scope and never duplicates the clock timer', () => {
	const { sdk, sockets, timers, advance } = page({ failOnce: true });
	const messages = [];
	sdk.on('caption', e => messages.push(e.data.text));
	const stop = sdk.on('clock', () => {});
	assert.equal(timers.size, 2);
	advance(2000);
	assert.equal(timers.size, 1);
	const first = sockets[0];
	first.onerror();
	first.close();
	assert.equal(timers.size, 2);
	advance(1999);
	assert.equal(sockets.length, 1);
	advance(1);
	assert.equal(sockets.length, 2);
	assert.equal(sockets[1].url, first.url);
	first.message({ type: 'caption', data: { text: 'stale' } });
	first.onerror();
	sockets[1].message({ type: 'caption', data: { text: 'fresh' } });
	assert.deepEqual(messages, ['fresh']);
	stop();
	assert.equal(timers.size, 0);
});

const hello = { type: 'hello', data: {} };
const monitor = enabled => ({ type: 'monitor', data: { enabled } });

test('monitor is private, opt-in per socket, rate limited, idle-free and cumulative on reconnect', () => {
	const { sdk, sockets, timers, advance } = page();
	const first = sockets[0], types = [];
	sdk.on('*', e => types.push(e.type));
	sdk.on('monitor', () => types.push('unexpected'));
	first.message(monitor(true)); // ignored before hello
	first.message(hello);
	first.message(monitor('true'));
	first.message({ type: 'danmaku', test: true, data: { msg: 'private' } });
	first.message({ type: 'test_clear', test: true });
	first.message({ type: 'caption', data: { text: 'private' } });
	assert.deepEqual(first.sent, []);
	assert.equal(timers.size, 0);
	assert.deepEqual(types, ['hello', 'danmaku', 'test_clear', 'caption']);
	first.message(monitor(true));
	first.message(monitor(true));
	assert.deepEqual(first.sent, [{ type: 'page_stats', data: {
		danmaku: 1, caption: 1, tests: 1, errors: 0, latest_error: '', line: 0,
		width: 0, height: 0, scroll_width: 0, scroll_height: 0
	} }]);
	for (let i = 0; i < 50; i++) first.message({ type: 'danmaku' });
	first.message({ type: 'caption', test: true });
	assert.equal(timers.size, 1);
	advance(999);
	assert.equal(first.sent.length, 1);
	advance(1);
	assert.equal(first.sent.length, 2);
	assert.equal(first.sent[1].data.danmaku, 51);
	assert.equal(first.sent[1].data.tests, 2);
	assert.equal(timers.size, 0);
	first.message({ type: 'caption' });
	first.message(monitor(false));
	first.message({ type: 'danmaku' });
	assert.equal(timers.size, 0);
	first.message(monitor(true));
	assert.equal(first.sent.length, 2); // toggling cannot bypass throttling
	first.close();
	assert.equal(timers.size, 1); // only reconnect survives
	advance(2000);
	const second = sockets[1];
	second.message(hello);
	first.message(monitor(true));
	second.message({ type: 'danmaku' });
	assert.equal(timers.size, 0);
	assert.equal(first.sent.length, 2);
	assert.deepEqual(second.sent, []);
	second.message(monitor(true));
	assert.equal(second.sent[0].data.caption, 3);
	assert.equal(second.sent[0].data.danmaku, 53);
	advance(5000);
	assert.equal(second.sent.length, 1);
	assert.ok(!types.includes('monitor') && !types.includes('unexpected'));
});

test('page diagnostics send error categories and line numbers but never error text or URLs', () => {
	const listeners = {};
	const window = {
		addEventListener(type, fn, capture) {
			listeners[type] = fn;
			if (type === 'error') assert.equal(capture, true);
		}
	};
	const { sdk, sockets, advance, timers } = page({ window });
	const socket = sockets[0];
	socket.message(hello);
	const secret = 'https://private.invalid/secret';
	listeners.error({ target: window, message: secret, filename: secret, lineno: 42 });
	assert.equal(timers.size, 0);
	socket.message(monitor(true));
	function check(count, category, line) {
		const { data } = socket.sent.at(-1);
		assert.equal(data.errors, count);
		assert.equal(data.latest_error, category);
		assert.equal(data.line, line);
		assert.ok(!JSON.stringify(socket.sent).includes(secret));
	}
	check(1, 'script', 42);
	listeners.error({ target: { src: secret }, lineno: 50 });
	advance(1000);
	check(2, 'resource', 0);
	listeners.unhandledrejection({ reason: new Error(secret) });
	advance(1000);
	check(3, 'promise', 0);
	sdk.on('caption', () => { throw new Error(secret); });
	socket.message({ type: 'caption', data: { text: secret } });
	advance(1000);
	check(4, 'handler', 0);
	listeners.error({ target: window, lineno: -80 });
	advance(1000);
	check(5, 'script', 0);
});

test('resize reports deduplicate unchanged sizes and detach when monitoring stops', () => {
	const listeners = {}, observed = new Set();
	let changed;
	const window = {
		innerWidth: 800, innerHeight: 600,
		document: {
			documentElement: { scrollWidth: 850, scrollHeight: 600 },
			body: { scrollWidth: 800, scrollHeight: 940 }
		},
		addEventListener(type, fn) { listeners[type] = fn; },
		ResizeObserver: class {
			constructor(fn) { changed = fn; }
			observe(el) { observed.add(el); }
			disconnect() { observed.clear(); }
		}
	};
	const { sockets, advance, timers } = page({ window });
	const socket = sockets[0];
	socket.message(hello);
	listeners.resize();
	assert.equal(observed.size, 0);
	assert.equal(timers.size, 0);
	socket.message(monitor(true));
	assert.equal(observed.size, 2);
	const { width, height, scroll_width, scroll_height } = socket.sent[0].data;
	assert.deepEqual([width, height, scroll_width, scroll_height], [800, 600, 850, 940]);
	changed();
	listeners.resize();
	advance(1000);
	assert.equal(socket.sent.length, 1);
	window.innerWidth = 900;
	window.document.body.scrollHeight = 1200;
	changed();
	advance(0);
	assert.equal(socket.sent[1].data.width, 900);
	assert.equal(socket.sent[1].data.scroll_height, 1200);
	socket.message(monitor(false));
	listeners.resize();
	assert.equal(observed.size, 0);
	assert.equal(timers.size, 0);
});
