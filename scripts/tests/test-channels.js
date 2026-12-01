// usage: LIVESTAGE_PORT=<port> node scripts/tests/test-channels.js   (plugin must be running in OBS)
// Every Livestage source has its own channel and its own danmaku link. A page
// opened with /events?ch=<channel> must get that channel's danmaku plus the
// global events; a page without a channel gets everything.
//
// This script INJECTS test danmaku and captions into the instance it talks to,
// so it refuses to guess which one: give it the port explicitly. Two OBS
// instances on one machine means two plugin servers, and one of them may be
// live on air (the portable dev instance is set to its own port for that reason).
const PORT = process.env.LIVESTAGE_PORT;
if (!/^\d+$/.test(PORT || "")) {
  console.error("set LIVESTAGE_PORT to the port of the plugin instance to test, e.g. LIVESTAGE_PORT=17331 (this script sends test events to it)");
  process.exit(2);
}
const BASE = `http://127.0.0.1:${PORT}`;
const EVENTS = `ws://127.0.0.1:${PORT}/events`;
const A = "aaaa1111aaaa1111", B = "bbbb2222bbbb2222";
const results = [];
const check = (name, ok, detail) => { results.push({ name, ok: !!ok, detail }); console.log(`${ok ? "PASS" : "FAIL"}  ${name}  ${detail ?? ""}`); };
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function page(query) {
  return new Promise((resolve, reject) => {
    const ws = new WebSocket(EVENTS + query);
    const events = [];
    ws.onmessage = (ev) => { try { events.push(JSON.parse(ev.data)); } catch (_) { events.push({ broken: true }); } };
    ws.onerror = () => {};
    ws.onopen = () => resolve({ ws, events });
    setTimeout(() => reject(new Error("connect timeout " + query)), 3000);
  });
}
async function post(path) {
  const res = await fetch(BASE + path, { method: "POST" });
  return { status: res.status, body: await res.text() };
}
const shot = (channel) => post("/api/test?kind=danmaku" + (channel ? "&ch=" + encodeURIComponent(channel) : ""));
// A room that is on air right now sends real danmaku on its own channel, and the
// unscoped page receives those too. Only the test's own events count: its two
// channels, and the global ones (real danmaku always carry their channel).
const isTestDanmaku = (e) => e.type === "danmaku" && (e.ch === undefined || e.ch === A || e.ch === B);
const newDanmaku = (p, from) => p.events.slice(from).filter(isTestDanmaku);
const mark = (pages) => pages.map((p) => p.events.length);
const counts = (pages, marks) => pages.map((p, i) => newDanmaku(p, marks[i]).length);

const all = await page(""), pa = await page("?ch=" + A), pb = await page("?ch=" + B);
const pages = [all, pa, pb];
for (let i = 0; i < 50 && pages.some((p) => !p.events.length); i++) await sleep(100);

check("every page gets hello + the status snapshot on connect",
  pages.every((p) => p.events[0]?.type === "hello" && p.events[1]?.type === "status"),
  pages.map((p) => p.events.slice(0, 2).map((e) => e.type).join(",")).join(" | "));

let m = mark(pages); await shot(A); await sleep(400);
check("a shot aimed at channel A reaches only page A (and unscoped pages)", JSON.stringify(counts(pages, m)) === "[1,1,0]", counts(pages, m).join(","));

m = mark(pages); await shot(B); await sleep(400);
check("a shot aimed at channel B reaches only page B (and unscoped pages)", JSON.stringify(counts(pages, m)) === "[1,0,1]", counts(pages, m).join(","));

m = mark(pages); await shot(undefined); await sleep(400);
check("a shot without a channel reaches every page", JSON.stringify(counts(pages, m)) === "[1,1,1]", counts(pages, m).join(","));

// a continuous stream is aimed the same way
m = mark(pages);
let r = await post("/api/test/feed?kind=danmaku&on=1&ch=" + A);
let state;
try { state = JSON.parse(r.body); } catch (_) {}
check("feed API reports the stream and its channel", r.status === 200 && state?.danmaku?.on === true && state?.danmaku?.ch === A, r.body);
await sleep(2600);
let c = counts(pages, m);
check("the continuous stream on channel A stays out of page B", c[0] >= 1 && c[1] >= 1 && c[2] === 0, c.join(","));
await post("/api/test/feed?kind=danmaku&on=0");
m = mark(pages); await sleep(3000);
check("the stream stops on request", counts(pages, m).every((n) => n === 0), counts(pages, m).join(","));

// a channel value that is not a plain token is dropped: the page is unscoped
const odd = await page("?ch=" + encodeURIComponent('x","y'));
await sleep(300);
const om = odd.events.length;
await shot(A); await sleep(400);
check("a malformed channel makes the page unscoped rather than breaking the envelope",
  odd.events.slice(om).some(isTestDanmaku) && !odd.events.some((e) => e.broken), "");

check("every event every page received parsed as JSON", pages.concat([odd]).every((p) => !p.events.some((e) => e.broken)), "");

for (const p of pages.concat([odd])) p.ws.close();

const failed = results.filter((x) => !x.ok);
console.log(`\n${results.length - failed.length}/${results.length} passed`);
process.exit(failed.length ? 1 : 0);
