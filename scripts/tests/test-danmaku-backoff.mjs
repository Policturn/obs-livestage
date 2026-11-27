// usage: node scripts/tests/test-danmaku-backoff.mjs data/bridge/danmaku-bridge.mjs
// Runs without OBS; makes three signed-but-invalid /start requests.
// Runs the real danmaku-bridge.mjs against a stand-in for the plugin's /bridge
// channel with a deliberately invalid signed link, and records what it reports
// and when: the reason must come through, and retries must back off.
import http from "node:http";
import crypto from "node:crypto";
import { spawn } from "node:child_process";

const [, , bridgePath] = process.argv;
const PORT = 17399;
const TOKEN = "smoke-" + crypto.randomBytes(6).toString("hex");
const t0 = Date.now();
const log = [];
const results = [];
const check = (name, ok, detail) => { results.push(!!ok); console.log(`${ok ? "PASS" : "FAIL"}  ${name}  ${detail ?? ""}`); };

function acceptKey(key) { return crypto.createHash("sha1").update(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest("base64"); }
function parseFrames(buf) {
  const out = []; let o = 0;
  while (o + 2 <= buf.length) {
    const opcode = buf[o] & 0x0f, masked = (buf[o + 1] & 0x80) !== 0;
    let len = buf[o + 1] & 0x7f, h = 2;
    if (len === 126) { if (o + 4 > buf.length) break; len = buf.readUInt16BE(o + 2); h = 4; }
    const mlen = masked ? 4 : 0;
    if (o + h + mlen + len > buf.length) break;
    const mask = masked ? buf.subarray(o + h, o + h + 4) : null;
    const payload = Buffer.from(buf.subarray(o + h + mlen, o + h + mlen + len));
    if (mask) for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i % 4];
    out.push({ opcode, payload }); o += h + mlen + len;
  }
  return { frames: out, rest: buf.subarray(o) };
}

const server = http.createServer((_, res) => res.end("bridge stand-in"));
server.on("upgrade", (req, socket) => {
  socket.write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
    `Sec-WebSocket-Accept: ${acceptKey(req.headers["sec-websocket-key"])}\r\n\r\n`);
  let pending = Buffer.alloc(0);
  socket.on("data", (chunk) => {
    pending = Buffer.concat([pending, chunk]);
    const { frames, rest } = parseFrames(pending);
    pending = Buffer.from(rest);
    for (const f of frames) {
      if (f.opcode !== 0x1) continue;
      let m; try { m = JSON.parse(f.payload.toString("utf8")); } catch (_) { continue; }
      const at = ((Date.now() - t0) / 1000).toFixed(1) + "s";
      if (m.role) { log.push(`${at} role=${m.role} token ok=${m.token === TOKEN}`); check("bridge presents the token", m.token === TOKEN); continue; }
      if (m.type === "status") log.push(`${at} status=${m.state}${m.error ? " error=" + JSON.stringify(m.error) : ""}`);
    }
  });
});
server.listen(PORT, "127.0.0.1", () => {});

const link = "https://blc.huixinghao.cn/room/open-live?Code=INVALID&Mid=1&Timestamp=1&CodeSign=deadbeef";
// config on stdin, as the plugin hands it over (nothing secret on a command line)
const child = spawn("node", [bridgePath], { stdio: ["pipe", "ignore", "ignore"] });
child.stdin.end(JSON.stringify({ ws: `ws://127.0.0.1:${PORT}/bridge`, link, token: TOKEN }));

// observe long enough for three attempts (immediate, +5s, +10s)
setTimeout(() => {
  child.kill();
  server.close();
  console.log(log.join("\n"));
  const disconnects = log.filter((l) => l.includes("status=disconnected"));
  check("every failure carries a reason", disconnects.length > 0 && disconnects.every((l) => l.includes("error=")), `${disconnects.length} failures`);
  const times = disconnects.map((l) => parseFloat(l));
  const gaps = times.slice(1).map((t, i) => +(t - times[i]).toFixed(1));
  check("retries back off (gaps grow, no 5s hammering)", gaps.length >= 2 && gaps[0] >= 5 && gaps[1] >= 10 && gaps[1] > gaps[0], `gaps=${gaps.join(", ")}s`);
  const failed = results.filter((ok) => !ok).length;
  console.log(`\n${results.length - failed}/${results.length} passed`);
  process.exit(failed ? 1 : 0);
}, 17000);
