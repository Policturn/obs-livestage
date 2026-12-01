// usage: [LIVESTAGE_PORT=<port>] node scripts/tests/test-access.js   (plugin must be running in OBS)
// Checks who the plugin's local server lets in: HTTP by Origin, the /events
// WebSocket by Origin, and the /bridge WebSocket without the per-run token.
// Read-only apart from one refused /bridge hello. Two OBS instances on one
// machine means two plugin servers: set LIVESTAGE_PORT to pick the other one.
import net from "node:net";

const PORT = process.env.LIVESTAGE_PORT || "17321";
const BASE = `http://127.0.0.1:${PORT}`;
const results = [];
const check = (name, ok, detail) => { results.push({ name, ok: !!ok, detail }); console.log(`${ok ? "PASS" : "FAIL"}  ${name}  ${detail ?? ""}`); };

async function httpGet(path, origin) {
  try {
    const headers = origin === undefined ? {} : { Origin: origin };
    const res = await fetch(BASE + path, { headers });
    const body = await res.text();
    return { status: res.status, len: body.length };
  } catch (e) { return { status: 0, err: e.message }; }
}

// raw WebSocket handshake so the Origin header can be chosen freely
function handshake(path, origin) {
  return new Promise((resolve) => {
    const sock = net.connect(Number(PORT), "127.0.0.1");
    let buf = "";
    sock.setTimeout(2500, () => { sock.destroy(); resolve({ status: "(timeout)", open: false }); });
    sock.on("connect", () => {
      const lines = [
        `GET ${path} HTTP/1.1`, `Host: 127.0.0.1:${PORT}`, "Upgrade: websocket", "Connection: Upgrade",
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==", "Sec-WebSocket-Version: 13",
      ];
      if (origin !== undefined) lines.push(`Origin: ${origin}`);
      sock.write(lines.join("\r\n") + "\r\n\r\n");
    });
    sock.on("data", (d) => {
      buf += d.toString("latin1");
      if (buf.includes("\r\n\r\n")) {
        const status = buf.split("\r\n")[0];
        const open = status.includes(" 101 ");
        // give the server a moment to drop a connection it does not want
        setTimeout(() => { sock.destroy(); resolve({ status, open, stillOpen: !sock.destroyed }); }, 400);
      }
    });
    sock.on("close", () => { if (!buf.includes("\r\n\r\n")) resolve({ status: "(closed before reply)", open: false, buf }); });
    sock.on("error", (e) => resolve({ status: "(error) " + e.message, open: false }));
  });
}

// a real WebSocket client: used where the server must see a proper client
function bridgeHello(message, origin) {
  return new Promise((resolve) => {
    const ws = new WebSocket(`ws://127.0.0.1:${PORT}/bridge`, origin === undefined ? [] : { headers: { Origin: origin } });
    const out = { opened: false, closed: false };
    const timer = setTimeout(() => { try { ws.close(); } catch (_) {} resolve(out); }, 2500);
    ws.onopen = () => { out.opened = true; ws.send(JSON.stringify(message)); };
    ws.onclose = () => { out.closed = true; clearTimeout(timer); resolve(out); };
    ws.onerror = () => {};
  });
}

const A = BASE, B = "http://localhost:5500", C = "file://";
const X = "https://evil.example", N = "null";

let r;
r = await httpGet("/api/status", undefined); check("HTTP without Origin (tools, OBS)", r.status === 200, JSON.stringify(r));
r = await httpGet("/api/status", A); check("HTTP from plugin origin", r.status === 200, JSON.stringify(r));
r = await httpGet("/api/status", B); check("HTTP from localhost dev server", r.status === 200, JSON.stringify(r));
r = await httpGet("/api/status", C); check("HTTP from file:// page", r.status === 200, JSON.stringify(r));
r = await httpGet("/api/status", X); check("HTTP from a foreign site is refused", r.status === 403, JSON.stringify(r));
r = await httpGet("/api/status", N); check("HTTP from opaque origin is refused", r.status === 403, JSON.stringify(r));

r = await handshake("/events", A); check("/events from plugin origin upgrades", r.open, r.status);
r = await handshake("/events", B); check("/events from localhost dev server upgrades", r.open, r.status);
r = await handshake("/events?ch=0123456789abcdef", A); check("/events with a page channel upgrades", r.open, r.status);
r = await handshake("/events", X); check("/events from a foreign site is refused", !r.open && r.status.includes("403"), r.status);
r = await handshake("/events", N); check("/events from opaque origin is refused", !r.open && r.status.includes("403"), r.status);

r = await bridgeHello({ role: "danmaku" }); check("/bridge without token is dropped", !r.closed === false && r.closed, `opened=${r.opened} closed=${r.closed}`);
r = await bridgeHello({ role: "danmaku", token: "not-the-token" }); check("/bridge with wrong token is dropped", r.closed, `opened=${r.opened} closed=${r.closed}`);

const failed = results.filter((x) => !x.ok);
console.log(`\n${results.length - failed.length}/${results.length} passed`);
process.exit(failed.length ? 1 : 0);
