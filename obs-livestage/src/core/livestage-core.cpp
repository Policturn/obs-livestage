/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-core.hpp"

#include "config.hpp"
#include "control.hpp"
#include "reader.hpp"
#include "diagnostics.hpp"
#include "http-server.hpp"
#include "process.hpp"
#include "providers.hpp"
#include "status.hpp"
#include "test-feed.hpp"
#include <obs.h>
#include "../plugin-support.h"
#include "../source/livestage-source.hpp"
#include "../caption/caption-manager.hpp"
#include "../danmaku/danmaku-manager.hpp"

#include <windows.h>

#include <set>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <vector>

namespace livestage {

namespace fs = std::filesystem;

/* dock provides this (Qt side) */
void create_dock();

static std::mutex core_mtx;
static HttpServer *g_server = nullptr;
std::string g_data_root; /* module data dir, used by the node bridges */

/* The port pages and bridges should use. When the server is not listening
 * (its port was taken, say) this is still the configured port: the addresses
 * have to be right for the moment the server does come up. */
static uint16_t current_port()
{
	if (g_server && g_server->is_listening())
		return g_server->port();
	return Config::get().server_port();
}

std::string template_url(const std::string &id)
{
	return "http://127.0.0.1:" + std::to_string(current_port()) + "/templates/" + id +
	       "/index.html";
}

std::string bridge_ws_url()
{
	/* 端口跟着设置走。同一台机器上两个 OBS 同时开着时各用各的端口，
	 * 桥必须连回自己这个实例，不然会连到另一个 OBS 的插件上被令牌拒绝 */
	return "ws://127.0.0.1:" + std::to_string(current_port()) + "/bridge";
}

/* Enumerate under OBS's lock, then notify without holding it. Plain browser
 * sources belong to the user and must never be rewritten by guessing a name. */
void refresh_livestage_sources(bool properties)
{
	std::vector<obs_source_t *> views;
	obs_enum_sources([](void *opaque, obs_source_t *src) {
		if (strcmp(obs_source_get_id(src), "livestage_template") == 0) {
			if (auto ref = obs_source_get_ref(src))
				static_cast<std::vector<obs_source_t *> *>(opaque)->push_back(ref);
		}
		return true;
	}, &views);
	for (auto *src : views) {
		if (properties)
			obs_source_update_properties(src);
		obs_source_update(src, nullptr);
		obs_source_release(src);
	}
}

bool restart_server(uint16_t port)
{
	std::lock_guard<std::mutex> lock(core_mtx);
	if (!g_server || !port)
		return false;
	const auto previous = Config::get().server_port();
	const bool was_running = g_server->is_listening();
	if (was_running && previous == port)
		return true;
	bool ok = g_server->start(port);
	if (ok && port != previous && !Config::get().update([&](Settings &s) { s.server_port = port; })) {
		g_server->stop();
		ok = false;
	}
	if (!ok && was_running)
		g_server->start(previous);
	if (g_server->is_listening()) {
		livestage_publish_status(nullptr);
		refresh_livestage_sources(false);
	}
	return ok;
}

/* ------------------------------------------------- CSS 兼容模式：皮肤文件 */

std::string url_encode(const std::string &text)
{
	static const char *hex = "0123456789ABCDEF";
	std::string out;
	out.reserve(text.size() * 3);
	for (unsigned char c : text) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += (char)c;
		} else {
			out += '%';
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out;
}

/* user-picked folders served at /files/<id>/… : id -> folder path */
static std::mutex g_files_mtx;
static std::map<std::string, std::string> g_file_dirs;

static std::map<std::string, std::string> file_dirs_all()
{
	std::lock_guard<std::mutex> lock(g_files_mtx);
	return g_file_dirs;
}

/* 页面加载不了 file://，所以把皮肤 CSS 及其同目录资源交给本地服务托管。
 * 文件不存在时返回空串。 */
std::string user_file_url(const std::string &path)
{
	std::error_code ec;
	fs::path p = u8path(path);
	if (path.empty() || !fs::is_regular_file(p, ec))
		return {};
	std::string dir = p.parent_path().u8string();

	/* FNV-1a 64 of the folder path: stable id, not the path itself */
	uint64_t hash = 1469598103934665603ULL;
	for (unsigned char c : dir) {
		hash ^= c;
		hash *= 1099511628211ULL;
	}
	char id[17];
	snprintf(id, sizeof(id), "%016llx", (unsigned long long)hash);

	{
		std::lock_guard<std::mutex> lock(g_files_mtx);
		g_file_dirs[id] = dir;
	}
	return "http://127.0.0.1:" + std::to_string(current_port()) + "/files/" + id +
	       "/" + url_encode(p.filename().u8string());
}

/* 弹幕姬链接 query 里的房间配置（showDanmaku / maxNumber / minGiftPrice …），
 * 去掉身份参数，交给兼容页面原样读取 */
std::string link_options(const std::string &link)
{
	size_t q = link.find('?');
	if (q == std::string::npos)
		return {};
	std::string query = link.substr(q + 1);
	size_t hash = query.find('#');
	if (hash != std::string::npos)
		query.resize(hash);

	std::string out = "https://blc.huixinghao.cn/room/open-live?";
	bool first = true;
	size_t pos = 0;
	while (pos < query.size()) {
		size_t end = query.find('&', pos);
		if (end == std::string::npos)
			end = query.size();
		std::string kv = query.substr(pos, end - pos);
		pos = end + 1;
		size_t eq = kv.find('=');
		std::string key = eq == std::string::npos ? kv : kv.substr(0, eq);
		/* Only forward display settings. Unknown URL parameters may be credentials. */
		static const std::set<std::string> display = {
			"showDanmaku", "showGift", "showGiftInfo", "showSuperchat", "showLike",
			"showNewMember", "mergeGift", "mergeSimilarDanmaku", "danmakuAtBottom",
			"tickerAtButtom", "userBlur", "minGiftPrice", "minTickerPrice", "maxNumber",
			"fadeOutNum", "pinTime", "blockGiftDanmaku", "blockLevel", "blockNewbie",
			"blockNotMobileVerified", "blockKeywords", "blockUsers", "blockMedalLevel",
			"minDanmakuInterval", "maxDanmakuInterval", "imageShowType", "maxImage",
			"showTranslateDanmakuOnly", "emoticonSize"};
		if (!display.count(key))
			continue;
		if (!first)
			out += "&";
		out += kv;
		first = false;
	}
	return first ? std::string() : out;
}

/* Data root from our own DLL location, independent of OBS module path logic.
 * Legacy layout: <obs>/obs-plugins/64bit/xxx.dll -> <obs>/data/obs-plugins/obs-livestage
 * OBS 33 layout: <obs>/plugins/obs-livestage/xxx.dll -> sibling ./data */
static std::string resolve_data_root()
{
	HMODULE h = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
				   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			   (LPCWSTR)&resolve_data_root, &h);
	if (!h)
		return {};
	wchar_t wide[MAX_PATH] = {};
	GetModuleFileNameW(h, wide, MAX_PATH);
	std::string dir;
	{
		char buf[MAX_PATH * 2] = {};
		WideCharToMultiByte(CP_UTF8, 0, wide, -1, buf, sizeof(buf), nullptr, nullptr);
		std::string full(buf);
		size_t cut = full.rfind('\\');
		if (cut == std::string::npos)
			return {};
		dir = full.substr(0, cut);
	}

	auto exists = [](const std::string &p) {
		std::error_code ec;
		return fs::exists(u8path(p), ec);
	};

	/* OBS 33+ layout: dll sits in plugins/obs-livestage/ */
	if (exists(dir + "\\data\\sdk.js"))
		return dir + "\\data";

	/* legacy: dll in obs-plugins/64bit/, data at ../../data/obs-plugins/obs-livestage */
	std::string legacy = dir + "\\..\\..\\data\\obs-plugins\\obs-livestage";
	if (exists(legacy + "\\sdk.js"))
		return legacy;

	/* last resort for portable installs where dll sits directly in a dir with data/ */
	if (exists(dir + "\\..\\data\\obs-plugins\\obs-livestage\\sdk.js"))
		return dir + "\\..\\data\\obs-plugins\\obs-livestage";
	return {};
}

/* --------------------------------------------------------- 链路自检：全局 */

/* 插件、本地服务、Node.js 这几步不属于哪个源，放在一起报。
 * 这里在 Dock 的刷新里被调用，也可能在 /api/diag 的连接线程上被调用：
 * 只读状态，不等任何东西（Node 的版本是缓存过的）。 */
static void core_diag(std::vector<DiagLine> &lines)
{
	{
		DiagLine l;
		l.name = "插件";
		l.state = DiagState::Ok;
		l.detail = std::string("已加载，版本 ") + PLUGIN_VERSION + "（OBS " +
			  obs_get_version_string() + "）";
		lines.push_back(std::move(l));
	}

	HttpServer *srv = g_server;
	{
		DiagLine l;
		l.name = "本地服务";
		std::string why = srv ? srv->last_error() : std::string("还没启动");
		if (srv && srv->is_listening()) {
			l.state = DiagState::Ok;
			l.detail = "http://127.0.0.1:" + std::to_string(srv->port());
		} else {
			l.state = DiagState::Fail;
			l.detail = "没有启动" + (why.empty() ? std::string() : "：" + why);
			l.hint = "在 Livestage 面板的“本地服务端口”里换一个没人用的端口（比如 17322），再点“应用”";
		}
		lines.push_back(std::move(l));

		if (srv) {
			int pages = srv->pages_connected_total();
			DiagLine p;
			p.depth = 1;
			if (source_count() == 0) {
				/* 刚装好的机器就是从这里开始的 */
				p.name = "Livestage 模板来源";
				p.state = DiagState::Warn;
				p.detail = "一个都还没添加";
				p.hint = "在“来源”面板点 + 选“Livestage 模板”，再双击它选择模板和直播间";
			} else {
				p.name = "已连接的页面";
				p.detail = std::to_string(pages) + " 个";
				p.state = pages > 0 ? DiagState::Ok : DiagState::Warn;
				if (pages == 0)
					p.hint = "模板页面一个都没连上来。来源要在场景里显示着页面才会加载（眼睛图标点亮，"
						 "OBS 窗口不最小化）。如果从来都没连上过，看下面每个来源的“页面”那一行";
			}
			lines.push_back(std::move(p));
		}
	}

	{
		NodeInfo node = node_info(false);
		DiagLine l;
		l.name = "Node.js";
		if (node.usable()) {
			l.state = node.version.empty() ? DiagState::Warn : DiagState::Ok;
			l.detail = node.version.empty() ? "找到了，但问不到它的版本"
							: "版本 " + node.version;
		} else {
			l.state = DiagState::Fail;
			l.detail = node.problem;
			l.hint = node.hint;
		}
		lines.push_back(std::move(l));
		if (!node.exe.empty()) {
			DiagLine where;
			where.name = "位置";
			where.depth = 1;
			where.detail = node.exe;
			lines.push_back(std::move(where));
		}
	}

	providers_diag(lines);
}

void startup()
{
	register_livestage_source();
	if (!Config::get().load())
		blog(LOG_WARNING, "[livestage] settings unavailable; automatic writes disabled");

	std::string data_root = resolve_data_root();
	if (!data_root.empty())
		set_builtin_dir(data_root + "\\templates");

	blog(LOG_INFO, "[livestage] data root: %s", data_root.empty() ? "<none>" : data_root.c_str());

	g_data_root = data_root;
	reader_startup(data_root);
	control_start();
	static HttpServer server_instance(data_root, [] { return templates_all(); });
	g_server = &server_instance;
	set_server_instance(&server_instance);
	server_instance.set_file_dirs_fn([] { return file_dirs_all(); });
	server_instance.set_bridge_token(bridge_token());
	if (!server_instance.start(Config::get().server_port())) {
		/* 不只是写日志：自检面板和端口那一行都会显示这句 */
		blog(LOG_ERROR, "[livestage] local server is NOT running: %s",
		     server_instance.last_error().c_str());
	}

	/* 报告的顺序：全局这几步 → 每个来源 → 字幕 */
	diag_add_provider(&core_diag, core_diag, 0);
	diag_add_provider(&caption_diag, caption_diag, 2);

	livestage_publish_status(nullptr);

	/* single bridge-text dispatcher feeding every producer module */
	if (g_server) {
		g_server->set_bridge_text_handler([](const std::string &role,
						      const std::string &text) {
			caption_on_bridge_text(role, text);
			danmaku_on_bridge_text(role, text);
		});
		g_server->set_bridge_attach_handler([](const std::string &role) {
			caption_on_bridge_attached(role); /* 序号映射随桥会话重置 */
		});
	}
	providers_start();
}

void shutdown()
{
	reader_shutdown();
	control_stop();
	test_feed_shutdown();
	providers_stop();
	caption_shutdown();
	std::lock_guard<std::mutex> lock(core_mtx);
	diag_remove_provider(&core_diag);
	diag_remove_provider(&caption_diag);
	if (g_server) {
		g_server->stop();
		set_server_instance(nullptr);
		g_server = nullptr;
	}
}

void post_load()
{
	create_dock();
}

} // namespace livestage

extern "C" {

void livestage_startup(void)
{
	livestage::startup();
}

void livestage_shutdown(void)
{
	livestage::shutdown();
}

void livestage_post_load(void)
{
	livestage::post_load();
}
}
