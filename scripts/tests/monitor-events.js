// usage: [LIVESTAGE_PORT=<port>] node scripts/tests/monitor-events.js <seconds> | node scripts/tests/brief.js
// Subscribes to the plugin's /events stream and summarizes what came through
// (cadence, event kinds, caption partial/final sequencing). Read-only.
const secs = +(process.argv[2] || 10);
const ws = new WebSocket(`ws://127.0.0.1:${process.env.LIVESTAGE_PORT || "17321"}/events`);
const t0 = Date.now();
const events = [];
ws.onmessage = (ev) => { let e; try { e = JSON.parse(ev.data); } catch (_) { return; } events.push({ t: Date.now() - t0, ...e }); };
ws.onclose = () => { console.log("socket closed"); };
setTimeout(() => {
  ws.close();
  const dan = events.filter((e) => e.type === "danmaku");
  const cap = events.filter((e) => e.type === "caption");
  const byCmd = {};
  for (const e of dan) byCmd[e.data.cmd] = (byCmd[e.data.cmd] || 0) + 1;
  const gaps = dan.slice(1).map((e, i) => e.t - dan[i].t);
  const stat = (a) => a.length ? { min: Math.min(...a), max: Math.max(...a), avg: Math.round(a.reduce((x, y) => x + y, 0) / a.length) } : null;
  // caption sequences: group partials and their final by seq
  const seqs = [...new Set(cap.map((e) => e.data.seq))].sort((a, b) => a - b);
  const sentences = seqs.map((q) => {
    const parts = cap.filter((e) => e.data.seq === q);
    const final = parts.find((e) => e.data.phase === "final");
    return { seq: q, partials: parts.filter((e) => e.data.phase === "partial").length, final: final ? final.data.text : null,
      finalTextEmpty: !!final && !final.data.text, grows: parts.every((e, i) => i === 0 || e.data.text.length >= parts[i - 1].data.text.length),
      finalMatchesLastPartial: final ? parts[parts.length - 2] === undefined || parts[parts.length - 2].data.text === final.data.text : null,
      orderOk: parts[parts.length - 1].data.phase === "final" && parts.slice(0, -1).every((e) => e.data.phase === "partial") };
  });
  const capGaps = cap.slice(1).map((e, i) => e.t - cap[i].t);
  const sc = dan.filter((e) => e.data.cmd === "SUPER_CHAT");
  const del = dan.filter((e) => e.data.cmd === "SUPER_CHAT_DEL");
  const sample = dan.slice(0, 4).map((e) => JSON.stringify(e.data).slice(0, 170));
  console.log(JSON.stringify({
    seconds: secs, total: events.length, statusEvents: events.filter((e) => e.type === "status").length,
    danmaku: { count: dan.length, byCmd, gapMs: stat(gaps), superChats: sc.length, retractions: del.length, retractedIds: del.flatMap((e) => e.data.sc.msg_ids) },
    caption: { events: cap.length, sentences: sentences.length, stepGapMs: stat(capGaps), sequences: sentences,
      seqMonotonic: cap.every((e, i) => i === 0 || e.data.seq >= cap[i - 1].data.seq), allOk: sentences.every((s) => !s.finalTextEmpty && s.grows && s.finalMatchesLastPartial && s.orderOk && s.final) },
    envelopeOk: events.every((e) => e.v === 1 && typeof e.type === "string" && typeof e.ts === "number" && e.data && typeof e.data === "object"),
    sample,
  }, null, 1));
  setTimeout(() => process.exit(0), 200);
}, secs * 1000);
