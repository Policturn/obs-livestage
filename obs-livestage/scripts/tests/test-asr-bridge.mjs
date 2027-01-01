// usage: node scripts/tests/test-asr-bridge.mjs data/bridge/asr-bridge.mjs
// Runs without OBS, without a DeepSeek key, and spends nothing.
// Exercises the real asr-bridge.mjs between two stand-ins: one for the
// plugin's /bridge channel, one for DeepSeek's speech-to-text endpoint, and
// checks what the bridge puts on the wire.
import http from "node:http";
import crypto from "node:crypto";
import { spawn } from "node:child_process";
import { once } from "node:events";

const [, , bridgePath] = process.argv;
if (!bridgePath) throw new Error("supply the local asr-bridge.mjs path");
let session = 0;
const listen = async (server) => {
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  return server.address().port;
};
const TOKEN = "smoke-" + crypto.randomBytes(6).toString("hex");
const KEY = "sk-test-" + crypto.randomBytes(8).toString("hex");
const REJECTED = "invalid-demo-Z_hQ"; // synthetic suffix echoed only inside the stand-in's 401
const results = [];
const check = (name, ok, detail) => { results.push(!!ok); console.log(`${ok ? "PASS" : "FAIL"}  ${name}  ${detail ?? ""}`); };

// ---- minimal server side of the plugin's WebSocket channel ----
function acceptKey(key) {
  return crypto.createHash("sha1").update(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
}
function parseFrames(buf) {
  const out = [];
  let o = 0;
  while (o + 2 <= buf.length) {
    const opcode = buf[o] & 0x0f;
    const masked = (buf[o + 1] & 0x80) !== 0;
    let len = buf[o + 1] & 0x7f, h = 2;
    if (len === 126) { if (o + 4 > buf.length) break; len = buf.readUInt16BE(o + 2); h = 4; }
    const mlen = masked ? 4 : 0;
    if (o + h + mlen + len > buf.length) break;
    const mask = masked ? buf.subarray(o + h, o + h + 4) : null;
    const payload = Buffer.from(buf.subarray(o + h + mlen, o + h + mlen + len));
    if (mask) for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i % 4];
    out.push({ opcode, payload });
    o += h + mlen + len;
  }
  return { frames: out, rest: buf.subarray(o) };
}
const textFrame = (text) => {
  const p = Buffer.from(text, "utf8");
  return Buffer.concat([Buffer.from(p.length < 126 ? [0x81, p.length] : [0x81, 126, p.length >> 8, p.length & 255]), p]);
};

// ---- stand-in for DeepSeek's speech-to-text endpoint ----
const httpLog = []; // one entry per request that reached the endpoint
const scriptedReplies = [];
const extractFile = (rec) => {
  const m = /boundary=("?)([^";]+)\1/.exec(rec.type || "");
  if (!m || rec.method !== "POST") return null;
  const boundary = Buffer.from(`--${m[2]}`);
  const start = rec.body.indexOf(boundary);
  const head = rec.body.indexOf(Buffer.from("filename="), start);
  const dataAt = rec.body.indexOf(Buffer.from("\r\n\r\n"), head);
  const end = rec.body.indexOf(Buffer.concat([Buffer.from("\r\n"), boundary]), dataAt);
  if (start < 0 || head < 0 || dataAt < 0 || end < 0) return null;
  return rec.body.subarray(dataAt + 4, end);
};
const asr = http.createServer((req, res) => {
  const chunks = [];
  req.on("data", (c) => chunks.push(c));
  req.on("end", () => {
    const rec = { method: req.method, url: req.url, auth: req.headers.authorization || "", type: req.headers["content-type"] || "", body: Buffer.concat(chunks) };
    httpLog.push(rec);
    if (rec.auth !== `Bearer ${KEY}`) {
      res.writeHead(401, { "Content-Type": "application/json" }); // same shape as DeepSeek's own error body
      res.end(JSON.stringify({ error: { message: `Authentication Fails, Your api key: ****${rec.auth.slice(-4)} is invalid`, type: "authentication_error", code: "invalid_request_error" } }));
      return;
    }
    if (scriptedReplies.length) return scriptedReplies.shift()(res);
    res.writeHead(200, { "Content-Type": "application/json" });
    const file = extractFile(rec);
    const ms = file ? (file.length - 44) / 32 : 0;
    // a longer utterance comes back as two sentences, to see the pacing
    res.end(JSON.stringify({ request_id: "r_" + httpLog.length, text: ms >= 1000 ? "今天天气不错。我们去公园吧！" : "一句话。", duration_ms: Math.round(ms) }));
  });
});
const ASR_PORT = await listen(asr);

// ---- the plugin side: hands the bridge utterances ----
const pcm = (ms, amp) => {
  const b = Buffer.alloc(16000 * ms / 1000 * 2);
  for (let i = 0; i < b.length / 2; i++) b.writeInt16LE(Math.round((Math.random() * 2 - 1) * amp), i * 2);
  return b;
};
const wait = (ms) => new Promise((r) => setTimeout(r, ms));

// Each helper uses a different role, as allocated by the production caption manager.
async function runBridge(key, scenario) {
  const role = "asr:" + (++session);
  const server = http.createServer((_, res) => res.end("bridge stand-in"));
  const events = []; // every text frame the bridge sent, with arrival times
  let socket;
  server.on("upgrade", (req, s) => {
    socket = s;
    s.on("error", () => {}); // the bridge is killed at the end; its socket then resets
    s.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
      `Sec-WebSocket-Accept: ${acceptKey(req.headers["sec-websocket-key"])}\r\n\r\n`);
    let pending = Buffer.alloc(0);
    s.on("data", (chunk) => {
      pending = Buffer.concat([pending, chunk]);
      const { frames, rest } = parseFrames(pending);
      pending = Buffer.from(rest);
      for (const f of frames) {
        if (f.opcode !== 0x1) continue;
        const m = JSON.parse(f.payload.toString("utf8"));
        if (m.role) {
          events.push({ t: 0, role: m.role, token: m.token });
          continue; // an initial idle/error status can be in the same TCP chunk
        }
        events.push({ t: Date.now(), ...m });
      }
    });
  });
  const WS_PORT = await listen(server);
  const child = spawn(process.execPath, [bridgePath], { stdio: ["pipe", "pipe", "pipe"], windowsHide: true });
  const closed = once(child, "close");
  const logs = [];
  child.stdout.on("data", (d) => logs.push(d.toString().trim()));
  child.stderr.on("data", (d) => logs.push("stderr: " + d.toString().trim()));
  // config on stdin, the way the plugin hands it over
  child.stdin.end(JSON.stringify({ ws: `ws://127.0.0.1:${WS_PORT}/bridge`, role, token: TOKEN, key, url: `http://127.0.0.1:${ASR_PORT}/v1/tools/asr` }));
  const send = (obj) => socket && socket.write(textFrame(JSON.stringify(obj)));
  const sendAudio = (buf) => socket && socket.write(Buffer.concat([Buffer.from([0x82, 126, buf.length >> 8, buf.length & 255]), buf]));
  const until = async (pred, ms = 15000) => {
    const t0 = Date.now();
    while (Date.now() - t0 < ms) {
      if (events.some(pred)) return;
      if (child.exitCode !== null || child.signalCode) throw new Error(role + " exited before expected event");
      await wait(40);
    }
    throw new Error(role + " timed out waiting for a bridge event");
  };
  try {
    await until((e) => e.role);
    check("bridge registers its assigned session and token", events[0].role === role && events[0].token === TOKEN, role);
    await scenario({ send, sendAudio, until, events });
  } finally {
    socket?.destroy();
    server.close();
    child.kill();
    await closed;
  }
  return { events, logs };
}

const statusAfter = (events, type) => events.filter((e) => e.type === "status").map((e) => e.state);
const captions = (events) => events.filter((e) => e.type === "caption");

// ---------------- scenario 1: a good key ----------------
// A complete segment, a 100 ms blip, then a long-enough segment explicitly cancelled.
const s1 = await runBridge(KEY, async ({ send, sendAudio, until, events }) => {
  await until((e) => e.type === "status" && e.state === "idle");
  const idleCount = () => events.filter((e) => e.type === "status" && e.state === "idle").length;
  send({ cmd: "audio-start" });
  for (let t = 0; t < 1500; t += 100) sendAudio(pcm(100, 40));
  send({ cmd: "audio-stop" });
  await until(() => idleCount() >= 2); // after the last paced sentence
  send({ cmd: "audio-start" });
  sendAudio(pcm(100, 40));
  send({ cmd: "audio-stop" });
  await until(() => idleCount() >= 3);
  check("a 100 ms blip is not uploaded", httpLog.length === 1, `${httpLog.length} request(s) so far`);
  send({ cmd: "audio-start" });
  sendAudio(pcm(100, 3000));
  for (let t = 0; t < 500; t += 100) sendAudio(pcm(100, 0));
  send({ cmd: "audio-cancel" });
  await until(() => idleCount() >= 4);
  check("audio-cancel discards a 600 ms segment without a request", httpLog.length === 1, `${httpLog.length} request(s) so far`);
});

const req1 = httpLog[0];
check("upload goes to POST /v1/tools/asr with the key as a Bearer header", req1 && req1.method === "POST" && req1.url === "/v1/tools/asr" && req1.auth === `Bearer ${KEY}`, `${req1?.method} ${req1?.url} auth ok=${req1?.auth === `Bearer ${KEY}`}`);
const wav1 = req1 ? extractFile(req1) : null;
check("multipart body carries one WAV file part", !!wav1 && /multipart\/form-data; boundary=/.test(req1.type), `type=${(req1?.type || "").split(";")[0]} bytes=${wav1?.length}`);
const wavOk = !!wav1 && wav1.toString("latin1", 0, 4) === "RIFF" && wav1.toString("latin1", 8, 12) === "WAVE" && wav1.readUInt16LE(20) === 1 && wav1.readUInt16LE(22) === 1 && wav1.readUInt32LE(24) === 16000 && wav1.readUInt16LE(34) === 16 && wav1.readUInt32LE(40) === wav1.length - 44;
check("WAV is 16-bit mono PCM at 16 kHz with a consistent data length", wavOk, wav1 ? `fmt=${wav1.readUInt16LE(20)} ch=${wav1.readUInt16LE(22)} rate=${wav1.readUInt32LE(24)} bits=${wav1.readUInt16LE(34)} data=${wav1.readUInt32LE(40)}` : "");
const ms1 = wav1 ? (wav1.length - 44) / 32 : 0;
check("uploaded duration matches what was sent (1500 ms)", Math.abs(ms1 - 1500) <= 100, `${ms1} ms`);
let peak1 = 0;
if (wav1) for (let i = 0; i < (wav1.length - 44) / 2; i++) peak1 = Math.max(peak1, Math.abs(wav1.readInt16LE(44 + i * 2)));
check("quiet audio is amplified before upload (input peak 40)", peak1 > 1000, `peak=${peak1}`);
const st1 = statusAfter(s1.events, "status");
check("status starts idle and returns to idle after speech, blip and cancellation", st1.join(",") === "idle,listening,transcribing,idle,listening,idle,listening,idle", st1.join(","));
const caps1 = captions(s1.events);
check("a two-sentence result arrives as two finals, in order", caps1.length === 2 && caps1[0].text === "今天天气不错。" && caps1[1].text === "我们去公园吧！" && caps1[0].phase === "final" && caps1[0].seq === 1 && caps1[1].seq === 2, caps1.map((c) => `${c.seq}:${c.text}`).join(" | "));
const gap1 = caps1.length === 2 ? caps1[1].t - caps1[0].t : -1;
check("the second sentence is paced (not in the same burst)", gap1 >= 1100 && gap1 <= 5000, `${gap1} ms after the first`);

// ---------------- scenario 2: a wrong key ----------------
const s2 = await runBridge(REJECTED, async ({ send, sendAudio, until, events }) => {
  send({ cmd: "audio-start" });
  for (let t = 0; t < 1200; t += 100) sendAudio(pcm(100, 3000));
  send({ cmd: "audio-stop" });
  await until((e) => e.type === "status" && e.state === "error");
  const before = httpLog.length;
  await wait(200);
  send({ cmd: "audio-start" });
  for (let t = 0; t < 1200; t += 100) sendAudio(pcm(100, 3000));
  send({ cmd: "audio-stop" });
  await wait(1500);
  if (httpLog.length !== before) events.push({ type: "status", state: "retried-during-cooldown" });
});
const err2 = s2.events.find((e) => e.type === "status" && e.state === "error");
check("a rejected key shows up as an API Key error", !!err2 && /API Key/.test(err2.error || ""));
const rejectedOutput = s2.logs.join("") + JSON.stringify(s2.events);
check("the 401 response and key suffix never appear in logs or status",
  httpLog[1]?.auth === `Bearer ${REJECTED}` && !rejectedOutput.includes(REJECTED.slice(-4)) &&
  !rejectedOutput.includes("Authentication Fails"));
check("a rejected key produces no caption", captions(s2.events).length === 0, `${captions(s2.events).length} caption(s)`);
check("no early retry while cooling down after rejection", httpLog.length === 2 && !s2.events.some((e) => e.state === "retried-during-cooldown"), `${httpLog.length} request(s) in total`);

// ---------------- scenario 3: another company's key ----------------
// shaped like a DashScope (Bailian) key: long, with dots. Entirely made up.
// It must never leave the machine.
const FOREIGN = "sk-ws-ZqXwEr123456." + "x".repeat(80);
const s3 = await runBridge(FOREIGN, async ({ send, sendAudio, until }) => {
  await until((e) => e.type === "status" && e.state === "error", 5000);
  send({ cmd: "audio-start" });
  for (let t = 0; t < 1200; t += 100) sendAudio(pcm(100, 3000));
  send({ cmd: "audio-stop" });
  await wait(1200);
});
const err3 = s3.events.find((e) => e.type === "status" && e.state === "error");
check("a key that is clearly not DeepSeek's is refused before any request", !!err3 && /DeepSeek/.test(err3.error || ""), err3?.error);
check("that key is never sent anywhere", httpLog.length === 2 && !s3.logs.join("\n").includes(FOREIGN), `${httpLog.length} request(s) in total`);
check("the key never appears in bridge output", ![...s1.logs, ...s2.logs].join("\n").includes(KEY) && !JSON.stringify([...s1.events, ...s2.events]).includes(KEY), "");

// ---------------- scenario 4: OBS mute/unmute ----------------
const s4 = await runBridge(KEY, async ({ send, sendAudio, until, events }) => {
  const reset = (epoch, muted) => send({ cmd: "audio-reset", epoch, muted });
  const state = (epoch, name) => until((e) => e.type === "status" && e.epoch === epoch && e.state === name);
  const speech = (ms, finish = true) => {
    send({ cmd: "audio-start" });
    for (let t = 0; t < ms; t += 100) sendAudio(pcm(100, 3000));
    if (finish) send({ cmd: "audio-stop" });
  };
  const before = httpLog.length;
  await state(0, "idle");
  speech(800, false);
  reset(1, true);
  await state(1, "muted");
  send({ cmd: "audio-stop" }); // old, unfinished segment
  reset(0, false); // a stale resume cannot unlock the muted bridge
  speech(800);
  reset(2, false);
  await state(2, "idle");
  check("muting discards live speech and rejects audio until resume", httpLog.length === before &&
    events.filter((e) => e.epoch === 1).length === 1);

  speech(1500);
  await until((e) => e.type === "caption" && e.epoch === 2);
  const resumed = extractFile(httpLog[before]);
  check("only fresh PCM reaches the endpoint on resume", resumed?.length === 44 + 1500 * 32);
  speech(600); // queued behind the paced second sentence
  await until(() => httpLog.length === before + 2);
  reset(3, true);
  await state(3, "muted");
  reset(4, false);
  await state(4, "idle");

  let interrupted = false;
  scriptedReplies.push((res) => {
    // Hold the reply open until the bridge cancels its request.
    res.on("close", () => { interrupted = !res.writableEnded; });
  });
  speech(700);
  await until(() => httpLog.length === before + 3);
  reset(5, true);
  await state(5, "muted");
  await until(() => interrupted, 4000);
  check("mute aborts the outstanding HTTP request", interrupted);

  reset(6, false);
  await state(6, "idle");
  scriptedReplies.push((res) => { res.writeHead(503); res.end(); });
  speech(800);
  await until(() => httpLog.length === before + 4);
  await wait(100); // the bridge is now waiting to retry
  reset(8, false); // both transitions occurred in one worker tick
  await state(8, "idle");
  speech(500);
  await until((e) => e.type === "caption" && e.epoch === 8);
  await wait(1500); // past the old retry and sentence pacing deadlines
  check("rapid mute/unmute interrupts retries and never replays old speech", httpLog.length === before + 5);
  const final = captions(events);
  check("no queued or delayed subtitles survive mute", final.length === 2 &&
    final[0].epoch === 2 && final[0].text === "今天天气不错。" && final[1].epoch === 8 && final[1].text === "一句话。");
  check("cancelled callbacks never emit stale status or errors", events.slice(1).every((e, i, list) =>
    e.state !== "error" && (!i || e.epoch >= list[i - 1].epoch)) && events.at(-1).state === "idle");
});

asr.close();
const failed = results.filter((ok) => !ok).length;
if (failed) {
  // A failure may be a redaction regression. Never print the raw logs.
  console.log("statuses seen: " + [s1, s2, s3, s4].map((s) => statusAfter(s?.events || []).join(",")).join(" | "));
}
console.log(`\n${results.length - failed}/${results.length} passed`);
process.exit(failed ? 1 : 0);
