/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Minimal loopback HTTP + WebSocket server that
 * hosts the SDK, template folders and the /events bus stream.
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace livestage {

class HttpServer {
public:
	/* get_templates returns id -> absolute folder path of every available
	 * template (built-in + user added). Called per request, so the dock can
	 * change the set at runtime. */
	HttpServer(std::string data_path,
		   std::function<std::map<std::string, std::string>()> get_templates);
	~HttpServer();

	bool start(uint16_t port);
	void stop();

	bool running() const;
	uint16_t port() const { return listen_port; }
	/* True while the port is actually held. last_error() says why the most
	 * recent start() failed, for instance because another program has the
	 * port; empty when listening. */
	bool is_listening() const;
	std::string last_error() const;

	/* Pages (template windows) connected to /events right now: how many are
	 * subscribed to `channel`, and how many in total. A source's page only
	 * connects once that source is showing in a scene. */
	int pages_connected(const std::string &channel) const;
	int pages_connected_total() const;

	/* Extra folders served at /files/<id>/<rel path> (user-picked files such as
	 * a skin .css, plus the assets sitting next to it). Same per-request
	 * lookup as the template list. */
	void set_file_dirs_fn(std::function<std::map<std::string, std::string>()> fn);

	/* Bridge channel: local helper processes (node) connect to /bridge and
	 * announce {role:"...", token:"..."}. Text they send is forwarded to the
	 * handler. */
	using BridgeTextHandler = std::function<void(const std::string &role,
						     const std::string &text)>;
	void set_bridge_text_handler(BridgeTextHandler h);
	/* Called on the connection thread right after a bridge announces its role. */
	using BridgeAttachHandler = std::function<void(const std::string &role)>;
	void set_bridge_attach_handler(BridgeAttachHandler h);
	/* Secret a bridge must present to register. Without it any web page could
	 * walk in and impersonate the danmaku bridge. */
	void set_bridge_token(std::string token);
	bool bridge_send(const std::string &role, const void *data, size_t len,
			 bool binary);
	bool bridge_connected(const std::string &role);

private:
	void accept_loop();
	/* Owns the socket for the lifetime of the connection: tracks it, serves
	 * it, and is the only place that closes it. */
	void handle_connection(uintptr_t sock);
	/* Parses the request head and hands off to HTTP or WebSocket. */
	void dispatch(uintptr_t sock);
	void serve_http(uintptr_t sock, const std::string &method, const std::string &path,
			const std::map<std::string, std::string> &query,
			const std::map<std::string, std::string> &headers);
	/* channel: what the page subscribed to on /events?ch=.. (empty = all) */
	void serve_ws(uintptr_t sock, const std::map<std::string, std::string> &headers,
		      bool is_bridge, const std::string &channel);
	bool serve_file(uintptr_t sock, const std::string &abs_path, size_t cap);
	bool track_socket(uintptr_t sock);
	void untrack_socket(uintptr_t sock);

	std::string data_path;
	std::function<std::map<std::string, std::string>()> get_templates;
	std::mutex file_dirs_mtx;
	std::function<std::map<std::string, std::string>()> get_file_dirs;

	std::thread accept_thread;
	uintptr_t listen_sock = 0;
	uint16_t listen_port = 0;
	std::atomic<bool> run{false};

	/* why the last start() failed, and which pages are connected */
	mutable std::mutex state_mtx;
	std::string listen_error;
	std::map<std::string, int> page_counts;
	size_t page_total = 0;

	/* every live connection, so stop() can signal them and wait until no
	 * thread is left inside this code (the DLL is unloaded right after) */
	std::mutex conn_mtx;
	std::condition_variable conn_done;
	std::set<uintptr_t> conn_socks;
	size_t conn_live = 0;

	/* bridge registry: role -> socket */
	std::mutex bridge_mtx;
	std::map<std::string, uintptr_t> bridge_conns;
	BridgeTextHandler bridge_text_handler;
	BridgeAttachHandler bridge_attach_handler;
	std::string bridge_token;
	/* serializes writes to a bridge socket, and lets the connection thread
	 * wait for a send in flight before it closes that socket */
	std::mutex bridge_send_mtx;
};

HttpServer *server();
void set_server_instance(HttpServer *s);

} // namespace livestage
