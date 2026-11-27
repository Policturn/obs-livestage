// usage: node scripts/build-compat-assets.js <app.css> <vendors.css> <jsapp.js> data/templates/blc-compat
//
// Rebuilds the CSS-compat template's snapshot of the danmaku page (blc.huixinghao.cn)
// when the site ships a new front-end build:
//   1. open https://blc.huixinghao.cn/room/test in a browser and read the asset names from the
//      page source (they carry a build stamp, e.g. /css/app.1792565307461.css)
//   2. download /css/app.<stamp>.css, /css/chunk.chunk-vendors.<stamp>.css and /js/jsapp.<stamp>.js
//   3. run this script on the three files, then re-check blc-compat.js against the new bundle
// Builds the CSS-compat template's static assets from a snapshot of the danmaku page:
//  - blc-base.css : the page's own stylesheet (site-relative /static/ urls made absolute) + the
//                   Element-UI rules the room actually uses (badge / carousel / tooltip)
//  - blc-emoticons.js : the page's [text] emoticon table, as `window.BLC_EMOTICONS = [...]`
const fs = require("fs");
const path = require("path");
const [, , appCssPath, vendorsCssPath, jsPath, outDir] = process.argv;

/* ---- base css ---- */
let appCss = fs.readFileSync(appCssPath, "utf8");
const before = (appCss.match(/url\((["']?)\/static\//g) || []).length;
appCss = appCss.replace(/url\((["']?)\/static\//g, "url($1https://blc.huixinghao.cn/static/");

/* pull the vendor rules the room uses out of the Element-UI bundle */
const vendors = fs.readFileSync(vendorsCssPath, "utf8");
function topRules(css) {
  const rules = [];
  let i = 0, start = 0, depth = 0, str = null, com = false;
  while (i < css.length) {
    const c = css[i];
    if (com) { if (c === "*" && css[i + 1] === "/") { com = false; start = i + 2; } i++; continue; }
    if (str) { if (c === "\\") { i += 2; continue; } if (c === str) str = null; i++; continue; }
    if (c === "/" && css[i + 1] === "*") { com = true; i += 2; continue; }
    if (c === '"' || c === "'") { str = c; i++; continue; }
    if (c === "(") depth++;
    if (c === ")") depth--;
    if (c === "{" && depth === 0) {
      let j = i + 1, d = 1, s = null, cm = false;
      while (j < css.length) {
        const ch = css[j];
        if (cm) { if (ch === "*" && css[j + 1] === "/") { cm = false; j += 2; continue; } j++; continue; }
        if (s) { if (ch === "\\") { j += 2; continue; } if (ch === s) s = null; j++; continue; }
        if (ch === "/" && css[j + 1] === "*") { cm = true; j += 2; continue; }
        if (ch === '"' || ch === "'") { s = ch; j++; continue; }
        if (ch === "{") d++;
        if (ch === "}") d--;
        if (!d) break;
        j++;
      }
      rules.push(css.slice(start, j + 1));
      i = j + 1; start = i; continue;
    }
    i++;
  }
  return rules.map((r) => r.trim()).filter(Boolean);
}
const wanted = /^(\.el-badge|\.el-carousel|\.el-tooltip|\.el-zoom-in-center|\.el-message\b)/;
const vendorRules = topRules(vendors).filter((r) => wanted.test(r));

const header = `/* Livestage CSS-compat base - snapshot of the blc.huixinghao.cn room stylesheet
 * (blivechat open-live custom build, bundle stamp 1792565307461) plus the
 * Element-UI rules the room uses. Site-relative /static/ asset urls are made
 * absolute so guard badges and paid-skin images load from the site.
 * Skins are layered on top of this file. */
`;
const baseCss = header + appCss.trim() + "\n\n/* ---- Element-UI subset used by the room (repeated mark, VIP carousel, tooltips) ---- */\n" + vendorRules.join("\n") + "\n";
fs.mkdirSync(outDir, { recursive: true });
fs.writeFileSync(path.join(outDir, "blc-base.css"), baseCss);

/* ---- text emoticon table ---- */
const js = fs.readFileSync(jsPath, "utf8");
const key = "d032:function(e){e.exports=JSON.parse('";
const a = js.indexOf(key);
if (a < 0) throw new Error("emoticon module not found");
const b = js.indexOf("')}", a + key.length);
let lit = js.slice(a + key.length, b);
// decode a JS single-quoted string literal without eval
let json = "";
for (let i = 0; i < lit.length; i++) {
  if (lit[i] !== "\\") { json += lit[i]; continue; }
  const n = lit[++i];
  if (n === "n") json += "\n"; else if (n === "t") json += "\t"; else if (n === "r") json += "\r";
  else if (n === "u") { json += String.fromCharCode(parseInt(lit.slice(i + 1, i + 5), 16)); i += 4; }
  else json += n;
}
const list = JSON.parse(json).map(({ keyword, url }) => ({ keyword, url: url.replace(/^http:/, "https:") }));
fs.writeFileSync(path.join(outDir, "blc-emoticons.js"),
  "/* Livestage CSS-compat: [text] emoticon table used by the blc.huixinghao.cn room page */\n" +
  "window.BLC_EMOTICONS = " + JSON.stringify(list) + ";\n");
console.log(JSON.stringify({
  staticUrlsRewritten: before,
  vendorRulesKept: vendorRules.length,
  baseCssBytes: baseCss.length,
  emoticons: list.length,
  sample: list.slice(0, 3),
}, null, 1));
