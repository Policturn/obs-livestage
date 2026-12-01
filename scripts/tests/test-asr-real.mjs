// usage: DEEPSEEK_API_KEY=<key> node scripts/tests/test-asr-real.mjs data/bridge/asr-bridge.mjs <speech.wav> ["<what the recording says>"]
// Calls the REAL DeepSeek speech-to-text through the real asr-bridge.mjs, so it
// costs the duration of the audio, twice: once as recorded and once scaled down
// to a whisper, to see the loudness normalization hold against the real service.
// The key goes to the bridge on its stdin and is scrubbed from everything printed.
// The audio must be 16 kHz / 16-bit / mono PCM WAV. A stand-in for the plugin's
// /bridge channel feeds it to the bridge; OBS is not needed.
import fs from "node:fs";
import http from "node:http";
import crypto from "node:crypto";
import { spawn } from "node:child_process";

const [, , bridgePath, wavPath, expected] = process.argv;
const KEY = process.env.DEEPSEEK_API_KEY || "";
if (!bridgePath || !wavPath || !KEY) {
  console.error('usage: DEEPSEEK_API_KEY=<key> node scripts/tests/test-asr-real.mjs <asr-bridge.mjs> <speech.wav> ["<expected text>"]');
  process.exit(2);
}
const PORT = 17399;
const TOKEN = "smoke-" + crypto.randomBytes(6).toString("hex");

// ---- the WAV file's PCM ----
function wavPcm(file) {
  const b = fs.readFileSync(file);
  let p = 12;
  while (p + 8 <= b.length) {
    const id = b.toString("latin1", p, p + 4), n = b.readUInt32LE(p + 4);
    if (id === "fmt " && !(b.readUInt16LE(p + 8) === 1 && b.readUInt16LE(p + 10) === 1 && b.readUInt32LE(p + 12) === 16000 && b.readUInt16LE(p + 22) === 16))
      throw new Error("the wav must be 16 kHz / 16-bit / mono PCM");
    if (id === "data") return b.subarray(p + 8, p + 8 + n);
    p += 8 + n + (n % 2);
  }
  throw new Error("no data chunk in the wav");
}
const pcm = wavPcm(wavPath);
const whisper = Buffer.alloc(pcm.length);
for (let i = 0; i < pcm.length / 2; i++) whisper.writeInt16LE(Math.round(pcm.readInt16LE(i * 2) * 0.04), i * 2); // about -28 dB

// ---- stand-in for the plugin's side of /bridge ----
function acceptKey(key) {
  return crypto.createHash("sha1").update(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64");
}
function parseFrames(buf) {
  const out = [];
  let o = 0;
  while (o + 2 <= buf.length) {
    const opcode = buf[o] & 0x0f, masked = (buf[o + 1] & 0x80) !== 0;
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

// One utterance through a freshly started bridge. Returns what the bridge sent back.
function recognize(audio) {
  return new Promise((resolve, reject) => {
    const server = http.createServer((_, res) => res.end("bridge stand-in"));
    const events = [];
    let socket;
    let stoppedAt = 0; // when the utterance ended, to time the captions against
    server.on("upgrade", (req, s) => {
      socket = s;
      s.on("error", () => {});
      s.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
        `Sec-WebSocket-Accept: ${acceptKey(req.headers["sec-websocket-key"])}\r\n\r\n`);
      let pendingBuf = Buffer.alloc(0);
      s.on("data", (chunk) => {
        pendingBuf = Buffer.concat([pendingBuf, chunk]);
        const { frames, rest } = parseFrames(pendingBuf);
        pendingBuf = Buffer.from(rest);
        for (const f of frames) {
          if (f.opcode !== 0x1) continue;
          const m = JSON.parse(f.payload.toString("utf8"));
          if (m.role) { events.push({ t: Date.now(), type: "role", tokenOk: m.token === TOKEN }); continue; }
          events.push({ t: Date.now(), ...m });
        }
      });
    });
    server.listen(PORT, "127.0.0.1", () => {});
    const child = spawn("node", [bridgePath], { stdio: ["pipe", "pipe", "pipe"] });
    const logs = [];
    child.stdout.on("data", (d) => logs.push(d.toString().trim()));
    child.stderr.on("data", (d) => logs.push("stderr: " + d.toString().trim()));
    child.stdin.end(JSON.stringify({ ws: `ws://127.0.0.1:${PORT}/bridge`, token: TOKEN, key: KEY })); // no url: the real endpoint
    const done = () => { child.kill(); server.close(); resolve({ events, logs, stoppedAt }); };
    const fail = (why) => { child.kill(); server.close(); reject(new Error(`${why}\n${logs.join("\n")}`)); };
    const timer = setTimeout(() => fail("timed out"), 90000);
    const wait = (ms) => new Promise((r) => setTimeout(r, ms));
    (async () => {
      const t0 = Date.now();
      while (!events.some((e) => e.type === "role")) { if (Date.now() - t0 > 8000) return fail("bridge did not register"); await wait(40); }
      const send = (obj) => socket.write(textFrame(JSON.stringify(obj)));
      const sendAudio = (buf) => socket.write(Buffer.concat([Buffer.from([0x82, 126, buf.length >> 8, buf.length & 255]), buf]));
      send({ cmd: "audio-start" });
      for (let o = 0; o < audio.length; o += 3200) sendAudio(audio.subarray(o, o + 3200)); // 100 ms frames
      send({ cmd: "audio-stop" });
      stoppedAt = Date.now();
      const t1 = Date.now();
      while (!events.some((e) => e.type === "status" && (e.state === "idle" || e.state === "error"))) {
        if (Date.now() - t1 > 60000) return fail("no final status");
        await wait(50);
      }
      await wait(300); // the last caption is sent right before "idle"
      clearTimeout(timer);
      done();
    })().catch((e) => { clearTimeout(timer); fail(e.message); });
  });
}

// Character error rate against what was said, punctuation ignored
function cer(got, want) {
  const clean = (s) => [...s].filter((c) => !/[，。！？、；：“”‘’（）《》,.!?;:'"()\s]/.test(c));
  const a = clean(got), b = clean(want);
  const d = Array.from({ length: a.length + 1 }, (_, i) => [i, ...Array(b.length).fill(0)]);
  for (let j = 0; j <= b.length; j++) d[0][j] = j;
  for (let i = 1; i <= a.length; i++) for (let j = 1; j <= b.length; j++)
    d[i][j] = Math.min(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (a[i - 1] === b[j - 1] ? 0 : 1));
  return { rate: b.length ? d[a.length][b.length] / b.length : 0, chars: b.length };
}

const scrub = (s) => String(s).split(KEY).join("<key>");
const sec = (ms) => (ms / 1000).toFixed(2) + " s";
const failed = [];
for (const [name, audio] of [["as recorded", pcm], ["at a whisper (4% volume)", whisper]]) {
  console.log(`\n=== ${name}: ${(audio.length / 32000).toFixed(2)} s of audio`);
  let r;
  try { r = await recognize(audio); } catch (e) { console.log("  FAILED: " + scrub(e.message)); failed.push(name); continue; }
  const stopped = r.stoppedAt;
  const statuses = r.events.filter((e) => e.type === "status").map((e) => `${e.state}@+${((e.t - stopped) / 1000).toFixed(2)}s`);
  const caps = r.events.filter((e) => e.type === "caption");
  console.log("  status: " + statuses.join(" -> "));
  if (!r.events.find((e) => e.type === "role")?.tokenOk) { console.log("  bridge did not present the token"); failed.push(name); }
  const err = r.events.find((e) => e.type === "status" && e.state === "error");
  if (err) { console.log("  error from DeepSeek: " + scrub(err.error)); failed.push(name); continue; }
  for (const c of caps) console.log(`  caption #${c.seq} (+${((c.t - stopped) / 1000).toFixed(2)} s after the audio ended): ${scrub(c.text)}`);
  const text = caps.map((c) => c.text).join("");
  console.log("  joined: " + scrub(text));
  if (caps.length) console.log(`  first caption ${sec(caps[0].t - stopped)} after the audio ended, last ${sec(caps[caps.length - 1].t - stopped)}`);
  if (expected) {
    const c = cer(text, expected);
    console.log(`  against what was said: character error rate ${(c.rate * 100).toFixed(1)}% (${c.chars} characters)`);
    if (c.rate > 0.15) failed.push(name);
  } else if (!caps.length) failed.push(name);
  for (const line of r.logs) if (/segment \d+:|segment \d+ failed/.test(line)) console.log("  bridge: " + scrub(line));
}
console.log(failed.length ? `\nFAILED: ${failed.join("; ")}` : "\nOK");
process.exit(failed.length ? 1 : 0);
