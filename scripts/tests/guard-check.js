// usage: node guard-check.js <project dir>
// Both bridge scripts must refuse to run, with a message naming the Node version,
// when the global WebSocket is missing (Node older than 22).
const { spawnSync } = require("child_process");
const path = require("path");
const fs = require("fs");
const root = path.resolve(process.argv[2]);
let failed = 0;
for (const name of ["asr-bridge.mjs", "danmaku-bridge.mjs"]) {
  const bridge = path.join(root, "data", "bridge", name).replace(/\\/g, "/");
  // a wrapper that removes the global first, then runs the bridge unchanged
  const wrapper = `delete globalThis.WebSocket;\nawait import(${JSON.stringify("file:///" + bridge)});`;
  const r = spawnSync(process.execPath, ["--input-type=module", "-e", wrapper], {
    input: '{"token":"t","key":"k","link":"l"}',
    encoding: "utf8",
  });
  const last = (r.stderr || "").split("\n").filter(Boolean).pop() || "";
  const ok = r.status === 1 && /too old/.test(last) && /22 or newer/.test(last);
  if (!ok) failed++;
  console.log(`${ok ? "PASS" : "FAIL"}  ${name}: exit ${r.status}  ${last.slice(0, 160)}`);
}
console.log(failed ? "\nFAILED" : "\nOK");
process.exit(failed ? 1 : 0);
