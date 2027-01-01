// usage: node preview-server.js <pluginDataDir> [port] [filesDir]
// Minimal stand-in for the plugin's local server, so the compat template can be
// previewed in a normal browser without OBS: /sdk.js, /templates/<id>/<rel>, /files/<any>/<rel>.
const http = require("http");
const fs = require("fs");
const path = require("path");
const [, , dataDir, portArg, filesDir] = process.argv;
const port = +(portArg || 17399);
const MIME = { ".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".mjs": "text/javascript; charset=utf-8", ".css": "text/css; charset=utf-8", ".json": "application/json; charset=utf-8", ".png": "image/png", ".jpg": "image/jpeg", ".svg": "image/svg+xml", ".webp": "image/webp", ".woff2": "font/woff2", ".woff": "font/woff", ".ttf": "font/ttf" };
http.createServer((req, res) => {
  const send = (status, type, body) => { res.writeHead(status, { "Content-Type": type, "Cache-Control": "no-store" }); res.end(body); };
  const pathname = decodeURIComponent((req.url || "/").split("?")[0]);
  let file = null;
  if (pathname === "/sdk.js") file = path.join(dataDir, "sdk.js");
  else if (pathname.startsWith("/templates/")) file = path.join(dataDir, "templates", pathname.slice("/templates/".length));
  else if (pathname.startsWith("/files/") && filesDir) file = path.join(filesDir, pathname.split("/").slice(3).join("/"));
  if (!file || file.includes("..") || !fs.existsSync(file) || !fs.statSync(file).isFile()) return send(404, "text/plain", "not found: " + pathname);
  send(200, MIME[path.extname(file).toLowerCase()] || "application/octet-stream", fs.readFileSync(file));
}).listen(port, "127.0.0.1", () => console.log("preview server on http://127.0.0.1:" + port));
