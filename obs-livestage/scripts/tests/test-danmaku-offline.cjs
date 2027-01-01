// Exercise the actual event loop with fake stdin, WebSockets, clock and fetch.
// No credentials, live OBS, network access, user folders or node packages.
const assert = require('node:assert/strict');
const { test } = require('node:test');
const fs = require('node:fs');
const vm = require('node:vm');
const { Readable } = require('node:stream');
const path = require('node:path');
const zlib = require('node:zlib');

const source = fs.readFileSync(path.join(__dirname, '../../data/bridge/danmaku-bridge.mjs'), 'utf8')
  .replace(/^#![^\n]*\n/, '').replace('import zlib from "node:zlib";', '');
const tick = () => new Promise(resolve => setImmediate(resolve));

function frame(op, event, proto = 1) {
  const body = Buffer.isBuffer(event) ? event : Buffer.from(JSON.stringify(event));
  const head = Buffer.alloc(16);
  head.writeUInt32BE(body.length + head.length);
  head.writeUInt16BE(head.length, 4);
  head.writeUInt16BE(proto, 6);
  head.writeUInt32BE(op, 8);
  return { data: Buffer.concat([head, body]) };
}

async function fixture({
  rejected = false, anchor = { open_id: 'owner' }, link, hosts = ['wss://remote.invalid/'],
  response = {}, invalid = false
} = {}) {
  const events = [], sockets = [], timers = new Set(), exits = [], requests = [];
  const cfg = {
    role: 'danmaku:test-1', token: 'fixture', ws: 'ws://plugin.invalid/bridge',
    link: link ?? 'https://example.invalid/?Mid=2&Code=C&CodeSign=fixture&Timestamp=1',
  };
  class FakeSocket {
    static OPEN = 1;
    constructor(url) {
      this.url = url;
      this.sent = [];
      this.local = url === cfg.ws;
      this.readyState = 1;
      sockets.push(this);
      queueMicrotask(() => this.onopen());
    }
    send(data) {
      if (this.local) events.push(JSON.parse(data));
      else this.sent.push(data);
    }
    close() {
      if (this.readyState === 1) { this.readyState = 3; this.onclose(); }
    }
  }
  function timer(fn, ms) {
    const handle = { fn, ms };
    timers.add(handle);
    return handle;
  }
  async function advance(ms) {
    const pending = [...timers].find(t => t.ms === ms);
    assert.ok(pending, 'expected a pending timer at ' + ms);
    timers.delete(pending);
    pending.fn();
    await tick();
  }
  const context = {
    process: {
      stdin: Readable.from([JSON.stringify(cfg)]),
      exit(n) {
        exits.push(n);
        if (invalid) throw new Error('fixture exit');
      }
    },
    URL, Buffer, console: invalid ? { error() {} } : console, WebSocket: FakeSocket, zlib,
    AbortSignal: { timeout: () => ({}) },
    setTimeout: timer, setInterval: timer, clearTimeout: h => timers.delete(h), clearInterval: h => timers.delete(h),
    async fetch(url, options) {
      requests.push({ url, method: options.method, redirect: options.redirect, body: JSON.parse(options.body) });
      if (url.endsWith('/close')) return {};
      assert.ok(url.endsWith('/start'));
      return { ...response, json: async () => rejected ? { code: -3, desc: 'DO-NOT-FORWARD' } : {
        code: 0, game_id: 'test', anchor_info: { room_id: 123, uname: '示例主播', ...anchor },
        auth_body: {}, host_server_url_list: hosts
      } };
    }
  };
  const execution = vm.runInNewContext('(async()=>{' + source + '})()', context);
  if (invalid) {
    await assert.rejects(execution, /fixture exit/);
    assert.deepEqual(exits, [1]);
    assert.deepEqual(requests, []);
    assert.deepEqual(sockets, []);
    return;
  }
  await execution;
  await tick();
  assert.equal(events[0].role, cfg.role);
  assert.deepEqual(exits, []);
  return { events, sockets, advance, requests };
}

test('A single connection carries chat and interactions and marks disconnection immediately', async () => {
  const { events, sockets, advance, requests } = await fixture();
  assert.equal(requests[0].url, 'https://blc-api.huixinghao.cn/start');
  const remote = sockets[1];
  assert.equal(remote.url, 'wss://remote.invalid/');
  remote.onmessage(frame(8, { code: 0 }));
  assert.equal(events.at(-1).anchor.room_id, '123');
  assert.equal(events.at(-1).state, 'connected');
  for (const [upstream, normalized] of [
    ['DM','DM'], ['SEND_GIFT','GIFT'], ['GUARD','GUARD'], ['LIKE','LIKE'], ['LIVE_ROOM_ENTER','ENTER'],
    ['SUPER_CHAT','SUPER_CHAT'], ['SUPER_CHAT_DEL','SUPER_CHAT_DEL'], ['LIVE_START','LIVE_START'], ['LIVE_END','LIVE_END']
  ]) {
    remote.onmessage(frame(5, { cmd: 'LIVE_OPEN_PLATFORM_' + upstream, data: { msg: '你好', open_id: 'owner' } }));
    assert.equal(events.at(-1).type, 'danmaku');
    assert.equal(events.at(-1).data.cmd, normalized);
  }
  remote.close();
  assert.equal(events.at(-1).state, 'disconnected');
  await tick();
  await advance(5000);
  assert.equal(sockets.length, 3);
  sockets[2].onmessage(frame(8, { code: 0 }));
  await advance(90000);
  assert.equal(events.at(-1).state, 'disconnected');
});

for (const [proto, compress] of [[2, zlib.deflateSync], [3, zlib.brotliCompressSync]]) {
  test('Protocol ' + proto + ' handles compressed JSON, packet lists and bad siblings in wire order', async () => {
    const { sockets, events } = await fixture();
    const remote = sockets[1];
    const chat = msg => ({ cmd: 'LIVE_OPEN_PLATFORM_DM', data: { msg, open_id: 'owner' } });
    const heartbeat = frame(3, Buffer.from([0, 0, 0, 42])).data;
    const badHeader = frame(5, chat('bad header')).data;
    badHeader.writeUInt16BE(15, 4);
    const batch = Buffer.concat([
      frame(5, chat('内层一'), 0).data, heartbeat, badHeader, frame(5, Buffer.from('{')).data,
      frame(5, { cmd: 'LIVE_OPEN_PLATFORM_SUPER_CHAT_DEL', data: { message_ids: 1 } }).data,
      frame(5, chat('内层二')).data, Buffer.alloc(16)
    ]);
    const packets = Buffer.concat([
      frame(5, chat('before auth')).data, frame(8, { code: 0 }).data,
      frame(5, compress(Buffer.from(JSON.stringify(chat('直接压缩')))), proto).data,
      frame(5, Buffer.from('broken'), proto).data, heartbeat, frame(5, compress(batch), proto).data,
      frame(5, chat('外层')).data, frame(5, chat('truncated')).data.subarray(0, 22)
    ]);
    remote.onmessage({ data: Uint8Array.from(packets).buffer });
    const messages = events.filter(e => e.type === 'danmaku');
    assert.deepEqual(messages.map(e => e.data.msg), ['直接压缩', '内层一', '内层二', '外层']);
    assert.ok(messages.every(e => e.data.isAnchor === true));
    assert.equal(events.filter(e => e.state === 'connected').length, 1);
  });
}

test('Missing or empty open_id never identifies an ordinary viewer as the anchor', async () => {
  for (const viewer of [{}, { open_id: null }, { open_id: '' }]) {
    const { sockets, events } = await fixture({ anchor: viewer });
    const remote = sockets[1];
    remote.onmessage(frame(8, { code: 0 }));
    for (const cmd of ['DM', 'SEND_GIFT', 'SUPER_CHAT', 'GUARD', 'LIKE', 'LIVE_ROOM_ENTER']) {
      const data = cmd === 'GUARD' ? { user_info: viewer } : viewer;
      remote.onmessage(frame(5, { cmd: 'LIVE_OPEN_PLATFORM_' + cmd, data }));
    }
    const messages = events.filter(e => e.type === 'danmaku');
    assert.equal(messages.length, 6);
    assert.ok(messages.every(e => e.data.isAnchor === false));
  }
});

test('Failed /start backs off without forwarding upstream error bodies', async () => {
  const { events, advance } = await fixture({ rejected: true });
  await advance(5000);
  await advance(10000);
  assert.equal(events.filter(e => e.state === 'disconnected').length, 3);
  assert.ok(!JSON.stringify(events).includes('DO-NOT-FORWARD'));
});

test('Unconfirmed connections time out and repeated handshake failures back off', async () => {
  const { events, sockets, advance } = await fixture();
  await advance(20000);
  assert.equal(events.at(-1).state, 'disconnected');
  await advance(5000);
  sockets[2].onmessage(frame(8, { code: -1, detail: 'DO-NOT-FORWARD' }));
  await tick();
  await advance(10000);
  assert.equal(sockets.length, 4);
  assert.ok(!JSON.stringify(events).includes('DO-NOT-FORWARD'));
});

const mockBase = 'http://127.0.0.1:18210/livestage-mock';
const mockLink = mockBase + '/room/101?Code=DEMO_A&Mid=101&Timestamp=1&CodeSign=fixture-A';
const mockWs = 'ws://127.0.0.1:18210/ws/room_101-a';

test('Mock link uses the actual start, auth, data, heartbeat, close and reconnect paths on loopback', async () => {
  const { events, sockets, advance, requests } = await fixture({ link: mockLink, hosts: [mockWs] });
  const remote = sockets[1];
  assert.deepEqual(requests, [{
    url: mockBase + '/start', method: 'POST', redirect: 'error',
    body: { code: 'DEMO_A', mid: '101', timestamp: '1', sign: 'fixture-A' }
  }]);
  assert.equal(remote.url, mockWs);
  assert.equal(remote.sent[0].readUInt32BE(8), 7);
  remote.onmessage(frame(8, { code: 0 }));
  remote.onmessage(frame(5, { cmd: 'LIVE_OPEN_PLATFORM_DM', data: { msg: '本机测试' } }));
  assert.equal(events.at(-1).data.msg, '本机测试');
  await advance(30000);
  assert.equal(remote.sent[1].readUInt32BE(8), 2);
  remote.close();
  await tick();
  assert.deepEqual(requests[1], {
    url: mockBase + '/close', method: 'POST', redirect: 'error', body: { game_id: 'test' }
  });
  await advance(5000);
  assert.deepEqual(requests[2], requests[0]);
  assert.equal(sockets[2].url, mockWs);
  assert.ok(!JSON.stringify(events).includes('fixture-A'));
});

test('Malformed mock links fail before opening sockets or posting to a real server', async () => {
  for (const link of [
    mockLink.replace('127.0.0.1', 'external.invalid'), mockLink.replace('127.0.0.1', 'localhost'),
    mockLink.replace('127.0.0.1', '127.1'), mockLink.replace('127.0.0.1', 'u@127.0.0.1'),
    mockLink.replace('http:', 'https:'), mockLink.replace('18210', '1023'), mockLink.replace('18210', '65536'),
    mockLink.replace('/101?', '/x?'), mockLink.replace('/101?', '/100?'), mockLink.replace('/101?', '/abc/../101?'),
    mockLink + '&Mid=102', mockLink + '#fragment', mockLink.replace('/livestage-mock', '/other')
  ]) await fixture({ link, invalid: true });
});

test('Mock responses cannot redirect, switch ports or fall back to production hosts', async () => {
  const invalidHosts = [
    [], null, ['wss://remote.invalid/'], [mockWs.replace('18210', '18211')],
    [mockWs.replace('127.0.0.1', '127.0.0.1@external.invalid')], [mockWs.replace('ws:', 'wss:')],
    [mockWs.replace('/ws/', '/wrong/')], [mockWs + '/extra'], [mockWs + '?url=other'], [mockWs + '#x']
  ];
  for (const options of [
    ...invalidHosts.map(hosts => ({ hosts })),
    { hosts: [mockWs], response: { status: 302 } },
    { hosts: [mockWs], response: { redirected: true } }
  ]) {
    const { events, sockets, requests, advance } = await fixture({ link: mockLink, ...options });
    assert.equal(events.at(-1).state, 'disconnected');
    await advance(5000);
    assert.equal(sockets.length, 1);
    assert.equal(requests.filter(r => r.url === mockBase + '/start').length, 2);
    assert.ok(requests.every(r => r.redirect === 'error' &&
      [mockBase + '/start', mockBase + '/close'].includes(r.url)));
  }
});

test('DM preserves explicit admin and reply values, uses only upstream seconds or milliseconds', async () => {
  const { sockets, events } = await fixture();
  const remote = sockets[1];
  remote.onmessage(frame(8, { code: 0 }));
  function chat(data, timestamp) {
    remote.onmessage(frame(5, { cmd: 'LIVE_OPEN_PLATFORM_DM', data, timestamp }));
    return events.at(-1).data;
  }
  const dm = chat({ timestamp: 1760000123, is_admin: false, reply_uname: '小明' }, 1760000000);
  assert.equal(dm.sent_at_ms, 1760000123000);
  assert.equal(dm.is_admin, false);
  assert.equal(dm.reply_uname, '小明');
  const ms = chat({ timestamp: '1760000123456', is_admin: 1, reply_uname: '' });
  assert.equal(ms.sent_at_ms, 1760000123456);
  assert.equal(ms.is_admin, 1);
  assert.equal(ms.reply_uname, '');
  assert.equal(chat({}, 1760000123).sent_at_ms, 1760000123000);
  for (const data of [{}, { is_admin: 'false', reply_uname: {}, timestamp: -1 }]) {
    const message = chat(data);
    for (const field of ['sent_at_ms', 'is_admin', 'reply_uname']) assert.ok(!(field in message));
  }
});
