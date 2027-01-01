/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Loopback-only HTTP/1.1 + WebSocket server.
 * One thread per connection; blocking sockets; good enough for a handful
 * of local template pages.
 */
#include "http-server.hpp"

#include "bus.hpp"
#include "control.hpp"
#include "diagnostics.hpp"
#include "livestage-core.hpp"
#include "test-feed.hpp"
#include "ws-util.hpp"

#include <obs.h>

#include <cctype>
#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <vector>

#include <winsock2.h>
#include <ws2tcpip.h>

#pragma comment(lib, "ws2_32.lib")

namespace livestage {

using json = nlohmann::json;

/* ------------------------------------------------------------ utilities */

static bool send_all(uintptr_t sock, const void *data, size_t len)
{
	const char *p = (const char *)data;
	while (len) {
		int n = ::send((SOCKET)sock, p, (int)len, 0);
		if (n <= 0)
			return false;
		p += n;
		len -= (size_t)n;
	}
	return true;
}

static bool send_str(uintptr_t sock, const std::string &s)
{
	return send_all(sock, s.data(), s.size());
}

static std::string recv_http_head(uintptr_t sock, bool &error)
{
	std::string buf;
	error = false;
	while (buf.find("\r\n\r\n") == std::string::npos) {
		if (buf.size() > 64 * 1024) {
			error = true;
			return {};
		}
		char tmp[4096];
		int n = ::recv((SOCKET)sock, tmp, sizeof(tmp), 0);
		if (n <= 0) {
			error = true;
			return {};
		}
		buf.append(tmp, (size_t)n);
	}
	return buf;
}

static std::string to_lower(std::string s)
{
	for (char &c : s)
		c = (char)std::tolower((unsigned char)c);
	return s;
}

static std::string url_decode(const std::string &in)
{
	std::string out;
	out.reserve(in.size());
	for (size_t i = 0; i < in.size(); ++i) {
		if (in[i] == '%' && i + 2 < in.size() && isxdigit((unsigned char)in[i + 1]) &&
		    isxdigit((unsigned char)in[i + 2])) {
			int v = (isdigit((unsigned char)in[i + 1]) ? in[i + 1] - '0'
								   : (tolower(in[i + 1]) - 'a' + 10))
					* 16 +
				(isdigit((unsigned char)in[i + 2]) ? in[i + 2] - '0'
								   : (tolower(in[i + 2]) - 'a' + 10));
			out += (char)v;
			i += 2;
		} else {
			out += in[i];
		}
	}
	return out;
}

/* query string (with or without the leading '?') → decoded key/value pairs */
static std::map<std::string, std::string> parse_query(const std::string &raw_query)
{
	std::map<std::string, std::string> out;
	std::string query = raw_query;
	if (!query.empty() && query[0] == '?')
		query.erase(0, 1);
	size_t pos = 0;
	while (pos < query.size()) {
		size_t end = query.find('&', pos);
		if (end == std::string::npos)
			end = query.size();
		std::string kv = query.substr(pos, end - pos);
		pos = end + 1;
		size_t eq = kv.find('=');
		if (eq == std::string::npos)
			out[url_decode(kv)] = "";
		else
			out[url_decode(kv.substr(0, eq))] = url_decode(kv.substr(eq + 1));
	}
	return out;
}

static bool path_is_safe(const std::string &rel)
{
	if (rel.empty())
		return false;
	if (rel.find("..") != std::string::npos)
		return false;
	if (rel.find('\\') != std::string::npos)
		return false;
	if (rel[0] == '/')
		return false;
	return true;
}

/* A page channel is a plain token (the sources use 16 hex digits). Anything
 * else is dropped rather than put into the event envelope. */
static bool channel_is_safe(const std::string &ch)
{
	if (ch.empty() || ch.size() > 64)
		return false;
	for (unsigned char c : ch)
		if (!std::isalnum(c) && c != '-' && c != '_')
			return false;
	return true;
}

static std::string mime_for(const std::string &path)
{
	auto ends = [&](const char *ext) {
		size_t n = strlen(ext);
		return path.size() >= n &&
		       to_lower(path.substr(path.size() - n)) == ext;
	};
	if (ends(".html") || ends(".htm"))
		return "text/html; charset=utf-8";
	if (ends(".js") || ends(".mjs"))
		return "text/javascript; charset=utf-8";
	if (ends(".css"))
		return "text/css; charset=utf-8";
	if (ends(".json"))
		return "application/json; charset=utf-8";
	if (ends(".png"))
		return "image/png";
	if (ends(".jpg") || ends(".jpeg"))
		return "image/jpeg";
	if (ends(".gif"))
		return "image/gif";
	if (ends(".svg"))
		return "image/svg+xml";
	if (ends(".webp"))
		return "image/webp";
	if (ends(".ico"))
		return "image/x-icon";
	if (ends(".woff"))
		return "font/woff";
	if (ends(".woff2"))
		return "font/woff2";
	if (ends(".ttf"))
		return "font/ttf";
	if (ends(".otf"))
		return "font/otf";
	if (ends(".mp3") || ends(".m4a") || ends(".wav") || ends(".ogg"))
		return "audio/" + path.substr(path.rfind('.') + 1);
	return "application/octet-stream";
}

static bool read_file_limited(const std::string &path, std::string &out, size_t cap = 8 * 1024 * 1024)
{
	/* path 是 UTF-8（可能是中文目录名）：ifstream(std::string) 会按 ANSI 代码页解释 */
	std::ifstream f(u8path(path), std::ios::binary | std::ios::ate);
	if (!f)
		return false;
	auto size = f.tellg();
	if ((long long)size < 0 || (long long)size > (long long)cap)
		return false;
	out.resize((size_t)size);
	f.seekg(0);
	f.read(out.data(), size);
	return !!f;
}

/* -------------------------------------------------------------- server */

HttpServer::HttpServer(std::string data_path_,
		       std::function<std::map<std::string, std::string>()> get_templates_)
	: data_path(std::move(data_path_)),
	  get_templates(std::move(get_templates_))
{
}

HttpServer::~HttpServer()
{
	stop();
}

static WSADATA wsa;
static int wsa_refs = 0;
static std::mutex wsa_mtx;

bool HttpServer::start(uint16_t port)
{
	stop();

	auto fail = [&](const std::string &why) {
		blog(LOG_WARNING, "[livestage] server: %s", why.c_str());
		std::lock_guard<std::mutex> lock(state_mtx);
		listen_error = why;
		return false;
	};

	{
		std::lock_guard<std::mutex> lock(wsa_mtx);
		if (wsa_refs++ == 0) {
			if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
				--wsa_refs;
				return fail("无法启动网络组件（错误码 " +
					    std::to_string(WSAGetLastError()) + "）");
			}
		}
	}

	SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET) {
		int err = WSAGetLastError();
		{
			std::lock_guard<std::mutex> lock(wsa_mtx);
			if (--wsa_refs == 0)
				WSACleanup();
		}
		return fail("无法创建监听套接字（错误码 " + std::to_string(err) + "）");
	}

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

	BOOL exclusive = TRUE;
	setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
		   sizeof(exclusive));

	if (bind(s, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(s, 8) != 0) {
		int err = WSAGetLastError();
		closesocket(s);
		{
			std::lock_guard<std::mutex> lock(wsa_mtx);
			if (--wsa_refs == 0)
				WSACleanup();
		}
		/* WSAEADDRINUSE: something else on this machine has the port. It may
		 * well be another copy of OBS running this very plugin. */
		if (err == WSAEADDRINUSE)
			return fail("端口 " + std::to_string(port) +
				    " 已被别的程序占用（如果同时开着另一个 OBS，它们用的端口要不一样）");
		return fail("无法监听 127.0.0.1:" + std::to_string(port) + "（错误码 " +
			    std::to_string(err) + "）");
	}

	listen_sock = (uintptr_t)s;
	listen_port = port;
	{
		std::lock_guard<std::mutex> lock(state_mtx);
		listen_error.clear();
	}
	run = true;
	try {
		accept_thread = std::thread([this, s] { accept_loop((uintptr_t)s); });
	} catch (...) {
		stop();
		return fail("无法启动本地服务监听线程");
	}
	return true;
}

bool HttpServer::running() const
{
	return run;
}

bool HttpServer::is_listening() const
{
	return run;
}

std::string HttpServer::last_error() const
{
	std::lock_guard<std::mutex> lock(state_mtx);
	return listen_error;
}

int HttpServer::pages_connected(const std::string &channel) const
{
	std::lock_guard<std::mutex> lock(state_mtx);
	auto it = page_counts.find(channel);
	return it == page_counts.end() ? 0 : it->second;
}

int HttpServer::pages_connected_total() const
{
	std::lock_guard<std::mutex> lock(state_mtx);
	return (int)page_total;
}

void HttpServer::stop()
{
	if (!run && !accept_thread.joinable())
		return;
	run = false;
	closesocket((SOCKET)listen_sock);
	if (accept_thread.joinable())
		accept_thread.join();
	listen_sock = 0;

	/* All accepted sockets now have an owned worker or have been closed.
	 * Wake every blocked socket before waiting for any one worker. */
	{
		std::lock_guard<std::mutex> lock(conn_mtx);
		for (const auto &client : connections)
			if (!client.finished)
				::shutdown((SOCKET)client.sock, SD_BOTH);
	}
	for (auto &client : connections)
		client.worker.join();
	connections.clear();
	{
		std::lock_guard<std::mutex> lock(wsa_mtx);
		if (--wsa_refs == 0)
			WSACleanup();
	}
}

void HttpServer::reap_connections()
{
	for (auto it = connections.begin(); it != connections.end();) {
		auto current = it++;
		{
			std::lock_guard<std::mutex> lock(conn_mtx);
			if (!current->finished)
				continue;
		}
		current->worker.join();
		connections.erase(current);
	}
}

void HttpServer::accept_loop(uintptr_t listener)
{
	while (run) {
		sockaddr_in peer{};
		int peer_len = sizeof(peer);
		SOCKET conn = accept((SOCKET)listener, (sockaddr *)&peer, &peer_len);
		if (conn == INVALID_SOCKET)
			break; /* listen socket closed */

		reap_connections();
		/* an idle or stalled peer must not park a thread forever */
		DWORD head_timeout = 15000, send_timeout = 5000;
		setsockopt(conn, SOL_SOCKET, SO_RCVTIMEO, (const char *)&head_timeout,
			   sizeof(head_timeout));
		setsockopt(conn, SOL_SOCKET, SO_SNDTIMEO, (const char *)&send_timeout,
			   sizeof(send_timeout));
		/* event frames are small; do not let Nagle hold them back */
		BOOL nodelay = TRUE;
		setsockopt(conn, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay,
			   sizeof(nodelay));

		try {
			auto &client = connections.emplace_back((uintptr_t)conn);
			client.worker = std::thread([this, ptr = &client] { handle_connection(*ptr); });
		} catch (...) {
			if (!connections.empty() && !connections.back().worker.joinable())
				connections.pop_back();
			closesocket(conn);
			blog(LOG_WARNING, "[livestage] failed to start connection worker");
		}
	}
}

void HttpServer::handle_connection(Connection &client)
{
	try {
		if (run)
			dispatch(client.sock);
	} catch (...) {
		/* A single invalid message or failed file read must not terminate OBS. */
		blog(LOG_WARNING, "[livestage] local request failed");
	}
	std::lock_guard<std::mutex> lock(conn_mtx);
	closesocket((SOCKET)client.sock);
	client.finished = true;
}

/* scheme://host[:port] -- only pages served from this machine may talk to us.
 * Any web site the user visits can address 127.0.0.1, and browsers always
 * attach Origin to such cross-origin requests and WebSocket handshakes.
 * Allowed: loopback hosts and html files opened straight from disk. An
 * opaque "null" origin stays out: any site can produce one with a sandboxed
 * iframe, while no web page can claim to be file://. */
static bool origin_allowed(const std::string &origin)
{
	if (origin == "file://")
		return true;
	size_t p = origin.find("://");
	std::string host = p == std::string::npos ? origin : origin.substr(p + 3);
	if (host.rfind("[::1]", 0) == 0)
		return true;
	size_t end = host.find_first_of("/:");
	if (end != std::string::npos)
		host.resize(end);
	host = to_lower(host);
	return host == "127.0.0.1" || host == "localhost";
}

void HttpServer::dispatch(uintptr_t sock)
{
	bool error = false;
	std::string head = recv_http_head(sock, error);
	if (error)
		return;
	const size_t body_at = head.find("\r\n\r\n") + 4;
	auto body = head.substr(body_at);
	head.resize(body_at);

	/* parse request line + headers */
	size_t line_end = head.find("\r\n");
	std::string request_line = head.substr(0, line_end);
	std::string rest = head.substr(line_end + 2);

	std::string method, path, version;
	{
		size_t a = request_line.find(' ');
		size_t b = request_line.rfind(' ');
		if (a == std::string::npos || b == a)
			return;
		method = request_line.substr(0, a);
		path = request_line.substr(a + 1, b - a - 1);
		version = request_line.substr(b + 1);
	}

	std::map<std::string, std::string> headers;
	size_t pos = 0;
	while (pos < rest.size()) {
		size_t e = rest.find("\r\n", pos);
		if (e == std::string::npos)
			e = rest.size();
		std::string line = rest.substr(pos, e - pos);
		pos = e + 2;
		size_t c = line.find(':');
		if (c == std::string::npos)
			continue;
		auto key = to_lower(line.substr(0, c));
		if ((key == "authorization" || key == "host" || key == "content-length") && headers.count(key))
			return;
		const auto value = line.find_first_not_of(" \t", c + 1);
		headers[key] = value == std::string::npos ? "" : line.substr(value);
	}

	if (path.rfind("/api/v1/", 0) == 0) {
		// No Origin, cookies, CORS, query tokens or redirects on the management surface.
		auto respond = [&](const std::string &status, const std::string &data) {
			send_str(sock, "HTTP/1.1 " + status + "\r\nContent-Type: application/json; charset=utf-8\r\n"
				 "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
				 std::to_string(data.size()) + "\r\n\r\n" + data);
		};
		if (method != "POST" || headers.count("origin") || headers.count("sec-fetch-site") ||
		    headers["host"] != "127.0.0.1:" + std::to_string(port()) ||
		    !control_authorized(headers["authorization"])) {
			respond("403 Forbidden", R"({"ok":false,"error":"管理未开启或无权访问"})");
			return;
		}
		const auto &length = headers["content-length"];
		if (path.size() > 72 || path.find('?') != std::string::npos || length.empty() || length.size() > 7 ||
		    length.find_first_not_of("0123456789") != std::string::npos ||
		    to_lower(headers["content-type"]).rfind("application/json", 0) != 0 ||
		    headers.count("transfer-encoding") || std::stoul(length) > 2097152) {
			respond("400 Bad Request", R"({"ok":false,"error":"需要不超过 2 MiB 的 JSON 请求"})");
			return;
		}
		size_t bytes = std::stoul(length);
		while (body.size() < bytes) {
			char chunk[16384];
			int n = ::recv((SOCKET)sock, chunk, (int)(std::min)(bytes - body.size(), sizeof(chunk)), 0);
			if (n <= 0)
				return;
			body.append(chunk, (size_t)n);
		}
		if (body.size() != bytes)
			return;
		respond("200 OK", control_request(headers["authorization"], path.substr(8), body));
		return;
	}

	auto origin = headers.find("origin");
	if (origin != headers.end() && !origin_allowed(origin->second)) {
		blog(LOG_WARNING, "[livestage] refused request from origin '%s'",
		     origin->second.c_str());
		send_str(sock, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
		return;
	}

	/* split off the query before decoding: an encoded '?' inside a value
	 * must not be mistaken for the separator */
	size_t qmark = path.find('?');
	std::string base = url_decode(qmark == std::string::npos ? path
								 : path.substr(0, qmark));
	std::string raw_query = qmark == std::string::npos ? std::string()
							   : path.substr(qmark + 1);

	if (to_lower(headers["upgrade"]) == "websocket" &&
	    (base == "/events" || base == "/bridge")) {
		/* a page says whose danmaku it wants: /events?ch=<channel> */
		std::string channel = base == "/events"
					      ? parse_query(raw_query)["ch"]
					      : std::string();
		if (!channel_is_safe(channel))
			channel.clear();
		serve_ws(sock, headers, base == "/bridge", channel);
		return;
	}

	serve_http(sock, method, base, parse_query(raw_query), headers);
}

void HttpServer::serve_http(uintptr_t sock, const std::string &method, const std::string &path,
			    const std::map<std::string, std::string> &query,
			    const std::map<std::string, std::string> &headers)
{
	auto respond = [&](const std::string &status, const std::string &content_type,
			   const std::string &body) {
		std::string out = "HTTP/1.1 " + status + "\r\n";
		out += "Content-Type: " + content_type + "\r\n";
		out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
		out += "Cache-Control: no-store\r\n";
		out += "Access-Control-Allow-Origin: *\r\n";
		out += "Connection: close\r\n\r\n";
		out += body;
		send_str(sock, out);
	};

	if (method == "POST" && (path == "/api/test" || path == "/api/test/feed")) {
		if (!control_legacy_tests() || headers.count("origin") || headers.count("sec-fetch-site")) {
			respond("403 Forbidden", "application/json", R"({"ok":false,"error":"请使用已授权的管理接口"})");
			return;
		}
		/* dev helpers. /api/test?kind=danmaku|caption sends one random event;
		 * /api/test/feed?kind=..&on=1|0 switches a continuous test stream.
		 * Either takes &ch=<channel> to aim at one source's page only. */
		TestFeed kind = query.count("kind") && query.at("kind") == "caption"
					? TestFeed::Caption
					: TestFeed::Danmaku;
		auto ch = query.find("ch");
		if (ch != query.end() && (ch->second.empty() || !channel_is_safe(ch->second))) {
			respond("400 Bad Request", "application/json", R"({"ok":false,"error":"无效频道"})");
			return;
		}
		std::string channel = ch != query.end() && channel_is_safe(ch->second)
					      ? ch->second
					      : std::string();
		std::string body;
			if (path == "/api/test/feed") {
				auto on_it = query.find("on");
				bool on = on_it == query.end() ||
					  (on_it->second != "0" && on_it->second != "false");
			test_feed_set(kind, on, channel);
			body = test_feed_state();
		} else {
			test_feed_shot(kind, channel);
			body = "{\"ok\":true}";
		}
		respond("200 OK", "application/json; charset=utf-8", body);
		return;
	}

	if (method != "GET" && method != "HEAD") {
		respond("405 Method Not Allowed", "text/plain; charset=utf-8", "method not allowed");
		return;
	}

	if (path == "/sdk.js") {
		std::string body;
		if (read_file_limited(data_path + "\\sdk.js", body))
			respond("200 OK", "text/javascript; charset=utf-8", body);
		else
			respond("404 Not Found", "text/plain; charset=utf-8", "sdk.js missing");
		return;
	}

	if (path == "/api/status") {
		std::string snap = bus().status_snapshot();
		std::string body = snap.empty() ? "{\"danmaku\":\"disconnected\",\"caption\":\"idle\"}"
						: snap;
		respond("200 OK", "application/json; charset=utf-8", body);
		return;
	}

	if (path == "/api/diag") {
		/* the chain self-check as text, same as the dock's "复制结果" */
		respond("200 OK", "text/plain; charset=utf-8", diag_text(diag_collect()));
		return;
	}

	if (path == "/api/templates") {
		json arr = json::array();
		for (const auto &t : template_catalog())
			arr.push_back({{"id", t.id}, {"name", t.name}, {"path", t.path},
				       {"builtin", t.builtin}, {"available", t.available}, {"users", t.users}});
		respond("200 OK", "application/json; charset=utf-8", arr.dump());
		return;
	}

	if (path.rfind("/templates/", 0) == 0) {
		std::string rest = path.substr(strlen("/templates/"));
		size_t slash = rest.find('/');
		std::string id = slash == std::string::npos ? rest : rest.substr(0, slash);
		std::string rel = slash == std::string::npos ? "" : rest.substr(slash + 1);
		if (!path_is_safe(id) || (!rel.empty() && !path_is_safe(rel))) {
			respond("400 Bad Request", "text/plain; charset=utf-8", "bad path");
			return;
		}
		auto templates = get_templates();
		auto it = templates.find(id);
		if (it == templates.end()) {
			respond("404 Not Found", "text/plain; charset=utf-8", "no such template");
			return;
		}
		if (rel.empty() || rel.back() == '/') {
			rel += "index.html";
		}
		std::string full = it->second + "\\" + rel;
		std::replace(full.begin(), full.end(), '/', '\\');
		if (!serve_file(sock, full, 8 * 1024 * 1024))
			respond("404 Not Found", "text/plain; charset=utf-8", "file not found");
		return;
	}

	if (path.rfind("/files/", 0) == 0) {
		/* user-picked files: /files/<folder id>/<rel path> */
		std::string rest = path.substr(strlen("/files/"));
		size_t slash = rest.find('/');
		std::string id = slash == std::string::npos ? rest : rest.substr(0, slash);
		std::string rel = slash == std::string::npos ? "" : rest.substr(slash + 1);
		bool served = false;
		std::function<std::map<std::string, std::string>()> lookup;
		{
			std::lock_guard<std::mutex> lock(file_dirs_mtx);
			lookup = get_file_dirs;
		}
		if (path_is_safe(id) && !rel.empty() && path_is_safe(rel) && lookup) {
			auto dirs = lookup();
			auto dir = dirs.find(id);
			if (dir != dirs.end()) {
				std::string full = dir->second + "\\" + rel;
				std::replace(full.begin(), full.end(), '/', '\\');
				/* skin folders may carry big CJK webfonts */
				served = serve_file(sock, full, 96 * 1024 * 1024);
			}
		}
		if (!served)
			respond("404 Not Found", "text/plain; charset=utf-8", "file not found");
		return;
	}

	respond("404 Not Found", "text/plain; charset=utf-8", "not found");
}

bool HttpServer::serve_file(uintptr_t sock, const std::string &abs_path, size_t cap)
{
	std::string body;
	if (control_private_path(abs_path) || !read_file_limited(abs_path, body, cap))
		return false;
	std::string out = "HTTP/1.1 200 OK\r\n";
	out += "Content-Type: " + mime_for(abs_path) + "\r\n";
	out += "Content-Length: " + std::to_string(body.size()) + "\r\n";
	out += "Cache-Control: no-store\r\n";
	out += "Access-Control-Allow-Origin: *\r\n";
	out += "Connection: close\r\n\r\n";
	out += body;
	send_str(sock, out);
	return true;
}

void HttpServer::serve_ws(uintptr_t sock, const std::map<std::string, std::string> &headers,
			  bool is_bridge, const std::string &channel)
{
	auto key = headers.find("sec-websocket-key");
	if (key == headers.end())
		return; /* not a websocket handshake; the connection thread closes the socket */
	std::string resp = "HTTP/1.1 101 Switching Protocols\r\n";
	resp += "Upgrade: websocket\r\n";
	resp += "Connection: Upgrade\r\n";
	resp += "Sec-WebSocket-Accept: " + ws_accept_key(key->second) + "\r\n\r\n";
	if (!send_str(sock, resp))
		return;

	/* from here on the peer may stay silent for hours: only the request
	 * head needed a timeout */
	DWORD no_timeout = 0;
	setsockopt((SOCKET)sock, SOL_SOCKET, SO_RCVTIMEO, (const char *)&no_timeout,
		   sizeof(no_timeout));

	/* --- sending ---
	 * A page gets a queue drained by its own thread: a page that stops
	 * reading blocks nothing but itself, so producers and the other pages
	 * keep flowing. A bridge socket is only written by bridge_send() and by
	 * the pong below, both under bridge_send_mtx. */
	std::mutex out_mtx;
	std::condition_variable out_cv;
	std::deque<std::vector<uint8_t>> out_queue;
	size_t out_bytes = 0;
	bool out_done = false;
	std::atomic<bool> dead{false};

	std::thread sender;
	if (!is_bridge) {
		sender = std::thread([&] {
			std::unique_lock<std::mutex> lock(out_mtx);
			for (;;) {
				out_cv.wait(lock, [&] { return out_done || !out_queue.empty(); });
				if (out_queue.empty())
					return;
				std::vector<uint8_t> frame = std::move(out_queue.front());
				out_queue.pop_front();
				out_bytes -= frame.size();
				lock.unlock();
				bool ok = send_all(sock, frame.data(), frame.size());
				lock.lock();
				if (!ok) {
					/* the peer is gone. Wake the recv loop, which owns the
					 * socket: it is still open because that loop has not
					 * finished yet. */
					dead = true;
					::shutdown((SOCKET)sock, SD_BOTH);
					return;
				}
			}
		});
	}
	auto enqueue_locked = [&](std::vector<uint8_t> frame) {
		/* A page that stopped reading cannot grow the queue unboundedly. */
		if (!out_done && !dead && frame.size() <= 8 * 1024 * 1024 - out_bytes) {
			const size_t bytes = frame.size();
			out_queue.push_back(std::move(frame));
			out_bytes += bytes;
			out_cv.notify_one();
		}
	};
	auto send_frame = [&](std::vector<uint8_t> frame) {
		if (is_bridge) {
			std::lock_guard<std::mutex> lock(bridge_send_mtx);
			if (!dead)
				send_all(sock, frame.data(), frame.size());
			return;
		}
		std::lock_guard<std::mutex> lock(out_mtx);
		enqueue_locked(std::move(frame));
	};

	std::string bridge_role;
	std::unique_ptr<BusSubscription> sub;
	bool counted = false; /* this page is in the "pages connected" count */
	auto disconnect = [&] {
		dead = true;
		/* Wait out publishers before releasing the queue. No queue mutex
		 * is held here: a delivery in progress may need it to finish. */
		sub.reset();
		if (counted) {
			std::lock_guard<std::mutex> lock(state_mtx);
			auto it = page_counts.find(channel);
			if (it != page_counts.end() && --(it->second) <= 0) {
				page_counts.erase(it);
				control_page_closed(channel);
			}
			--page_total;
		}
		if (sender.joinable()) {
			{
				std::lock_guard<std::mutex> lock(out_mtx);
				out_done = true;
				out_queue.clear();
			}
			out_cv.notify_all();
		}
		::shutdown((SOCKET)sock, SD_BOTH);
		if (sender.joinable())
			sender.join();
		if (is_bridge) {
			{
				std::lock_guard<std::mutex> lock(bridge_mtx);
				for (auto it = bridge_conns.begin(); it != bridge_conns.end();) {
					if (it->second == sock)
						it = bridge_conns.erase(it);
					else
						++it;
				}
			}
			/* Wait for the last in-flight write before closing the socket. */
			std::lock_guard<std::mutex> send_lock(bridge_send_mtx);
		}
	};
	/* Also join the sender if a frame or callback throws. */
	struct SessionGuard {
		decltype(disconnect) &finish;
		~SessionGuard() { finish(); }
	} guard{disconnect};

	if (!is_bridge) {
		{
			std::lock_guard<std::mutex> lock(state_mtx);
			page_counts[channel]++;
			page_total++;
			counted = true;
		}
		/* Register and sample status in one operation. Live sends wait at
		 * out_mtx until both initial frames have been enqueued. */
		std::lock_guard<std::mutex> lock(out_mtx);
		std::string snap;
		sub = bus().subscribe([&](const std::string &ev) { send_frame(ws_text_frame(ev)); }, channel, &snap);
		enqueue_locked(ws_text_frame("{\"v\":1,\"type\":\"hello\",\"ts\":0,\"data\":{}}"));
		if (control_enabled() && !channel.empty())
			enqueue_locked(ws_text_frame(R"({"v":1,"type":"monitor","data":{"enabled":true}})"));
		if (!snap.empty())
			enqueue_locked(ws_text_frame("{\"v\":1,\"type\":\"status\",\"ts\":0,\"data\":" + snap + "}"));
	}

	/* recv loop: answer pings, honor close; pages send no app messages */
	std::vector<uint8_t> buf;
	char tmp[4096];
	while (!dead) {
		int n = ::recv((SOCKET)sock, tmp, sizeof(tmp), 0);
		if (n <= 0)
			break;
		buf.insert(buf.end(), tmp, tmp + n);
		for (;;) {
			WsFrame f = ws_parse_frame(buf, /*from_client=*/true);
			if (!f.valid)
				break;
			if (f.opcode == 0x9) { /* ping */
				send_frame(ws_pong_frame(f.payload.data(), f.payload.size()));
			} else if (f.opcode == 0x8) { /* close */
				send_frame(ws_close_frame());
				dead = true;
			} else if (f.opcode == 0x1 && !is_bridge && !channel.empty() && f.payload.size() <= 1024) {
				if (control_enabled())
					control_page_report(channel, std::string((const char *)f.payload.data(), f.payload.size()));
			} else if (f.opcode == 0x1 && is_bridge) {
				/* text from a bridge process */
				std::string text((const char *)f.payload.data(), f.payload.size());
				try {
					json m = json::parse(text);
					if (m.contains("role") && m["role"].is_string()) {
						if (!bridge_token.empty() &&
						    m.value("token", "") != bridge_token) {
							/* not one of our bridges: e.g. a web page trying
							 * to pose as the danmaku bridge and feed the overlay */
							blog(LOG_WARNING,
							     "[livestage] refused bridge role '%s': wrong token",
							     m["role"].get<std::string>().c_str());
							dead = true;
							continue;
						}
						bridge_role = m["role"].get<std::string>();
						BridgeAttachHandler attach;
						{
							std::lock_guard<std::mutex> lock(bridge_mtx);
							bridge_conns[bridge_role] = sock;
							attach = bridge_attach_handler;
						}
						blog(LOG_INFO, "[livestage] bridge registered: %s",
						     bridge_role.c_str());
						if (attach)
							attach(bridge_role);
						continue;
					}
					BridgeTextHandler handle;
					{
						std::lock_guard<std::mutex> lock(bridge_mtx);
						auto it = bridge_conns.find(bridge_role);
						if (it != bridge_conns.end() && it->second == sock)
							handle = bridge_text_handler;
					}
					if (handle)
						handle(bridge_role, text);
				} catch (...) {
					blog(LOG_WARNING, "[livestage] ignored invalid bridge event");
				}
			}
			if (dead)
				break;
		}
	}
}

/* ------------------------------------------------------------- bridge */

void HttpServer::set_file_dirs_fn(std::function<std::map<std::string, std::string>()> fn)
{
	std::lock_guard<std::mutex> lock(file_dirs_mtx);
	get_file_dirs = std::move(fn);
}

void HttpServer::set_bridge_text_handler(BridgeTextHandler h)
{
	std::lock_guard<std::mutex> lock(bridge_mtx);
	bridge_text_handler = std::move(h);
}

void HttpServer::set_bridge_attach_handler(BridgeAttachHandler h)
{
	std::lock_guard<std::mutex> lock(bridge_mtx);
	bridge_attach_handler = std::move(h);
}

void HttpServer::set_bridge_token(std::string token)
{
	std::lock_guard<std::mutex> lock(bridge_mtx);
	bridge_token = std::move(token);
}

bool HttpServer::bridge_connected(const std::string &role)
{
	std::lock_guard<std::mutex> lock(bridge_mtx);
	auto it = bridge_conns.find(role);
	return it != bridge_conns.end();
}

bool HttpServer::bridge_send(const std::string &role, const void *data, size_t len,
			     bool binary)
{
	/* Held for the whole send: the connection thread takes this mutex before
	 * it closes a bridge socket, so a send can never land on a closed (and
	 * possibly re-used) handle, and two senders cannot interleave frames. */
	std::lock_guard<std::mutex> send_lock(bridge_send_mtx);
	uintptr_t target = 0;
	{
		std::lock_guard<std::mutex> lock(bridge_mtx);
		auto it = bridge_conns.find(role);
		if (it == bridge_conns.end())
			return false;
		target = it->second;
	}
	/* bridge is the WS client; our frames go out unmasked */
	std::vector<uint8_t> frame = binary ? ws_binary_frame((const uint8_t *)data, len)
					    : ws_text_frame(std::string((const char *)data, len));
	return send_all(target, frame.data(), frame.size());
}

static HttpServer *g_instance = nullptr;

HttpServer *server()
{
	return g_instance;
}

void set_server_instance(HttpServer *s)
{
	g_instance = s;
}

} // namespace livestage
