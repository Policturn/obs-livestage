// compacts monitor.js output: node monitor.js N | node brief.js
let s = "";
process.stdin.on("data", (d) => (s += d)).on("end", () => {
  const j = JSON.parse(s.split("\n").filter((l) => l !== "socket closed").join("\n"));
  console.log(JSON.stringify({
    total: j.total, otherEvents: j.total - j.danmaku.count - j.caption.events,
    danmaku: j.danmaku,
    caption: { events: j.caption.events, sentences: j.caption.sentences, stepGapMs: j.caption.stepGapMs, allOk: j.caption.allOk, seqMonotonic: j.caption.seqMonotonic },
    envelopeOk: j.envelopeOk,
  }, null, 1));
});
