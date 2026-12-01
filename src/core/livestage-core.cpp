/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-core.hpp"

#include "bus.hpp"
#include "config.hpp"
#include "diagnostics.hpp"
#include "http-server.hpp"
#include "process.hpp"
#include "status.hpp"
#include "test-feed.hpp"
#include "../plugin-support.h"
#include "../source/livestage-source.hpp"
#include "../caption/caption-manager.hpp"
#include "../danmaku/danmaku-manager.hpp"

#include <nlohmann/json.hpp>

#include <windows.h>
#include <obs-frontend-api.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <vector>

namespace livestage {

uint16_t live_server_port();

using json = nlohmann::json;
namespace fs = std::filesystem;

/* dock provides this (Qt side) */
void create_dock();

static std::mutex core_mtx;
static HttpServer *g_server = nullptr;
static std::string g_builtin_dir;
std::string g_data_root; /* module data dir, used by the node bridges */

/* OBS 给的路径是 UTF-8；std::filesystem::path(std::string) 却按 ANSI 代码页解码，
 * 中文目录名会因此找不到。所有 fs::path 一律从这里构造。 */
fs::path u8path(const std::string &utf8)
{
	if (utf8.empty())
		return {};
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
	std::wstring wide(len > 1 ? (size_t)(len - 1) : 0, L'\0');
	if (len > 1)
		MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), len);
	return fs::path(wide);
}

std::map<std::string, std::string> templates_all()
{
	std::map<std::string, std::string> out;

	auto add_dir = [&](const std::string &dir, bool builtin) {
		std::error_code ec;
		if (!fs::is_directory(u8path(dir), ec))
			return;
		for (auto &entry : fs::directory_iterator(u8path(dir), ec)) {
			if (!entry.is_directory(ec))
				continue;
			std::string id = entry.path().filename().u8string();
			/* user templates may shadow built-ins */
			if (!builtin || out.find(id) == out.end())
				out[id] = entry.path().u8string();
		}
	};

	add_dir(g_builtin_dir, true);
	/* user entries are single template folders themselves (id = folder name) */
	size_t user_total = Config::get().settings.template_dirs.size();
	for (auto &dir : Config::get().settings.template_dirs) {
		std::error_code ec;
		fs::path p = u8path(dir);
		if (!fs::is_directory(p, ec)) {
			blog(LOG_WARNING, "[livestage] templates_all: not a dir '%s'", dir.c_str());
			continue;
		}
		std::string id = p.filename().u8string();
		if (!id.empty() && fs::exists(p / "index.html", ec))
			out[id] = dir;
		else
			blog(LOG_WARNING, "[livestage] templates_all: no index '%s'", dir.c_str());
	}
	/* 每个模板文件请求都会走到这里，别刷日志 */
	blog(LOG_DEBUG, "[livestage] templates_all: user=%zu result=%zu", user_total, out.size());

	return out;
}

bool add_template_dir(const std::string &path, std::string *id_out)
{
	std::error_code ec;
	fs::path p = u8path(path);
	if (!fs::is_directory(p, ec))
		return false;
	if (!fs::exists(p / "index.html", ec)) {
		blog(LOG_WARNING, "[livestage] add_template_dir: no index.html in '%s'",
		     path.c_str());
		return false;
	}
	std::string id = p.filename().u8string();
	if (id.empty())
		return false;
	if (id_out)
		*id_out = id;

	/* avoid duplicates */
	Config::get().update([&](Settings &s) {
		for (auto &existing : s.template_dirs)
			if (u8path(existing).filename().u8string() == id)
				return;
		s.template_dirs.push_back(path);
	});
	return true;
}

bool remove_template_dir(const std::string &id)
{
	bool removed = false;
	Config::get().update([&](Settings &s) {
		std::vector<std::string> keep;
		for (auto &dir : s.template_dirs) {
			if (u8path(dir).filename().u8string() == id) {
				removed = true;
				continue;
			}
			keep.push_back(dir);
		}
		s.template_dirs.swap(keep);
	});
	return removed;
}

/* The port pages and bridges should use. When the server is not listening
 * (its port was taken, say) this is still the configured port: the addresses
 * have to be right for the moment the server does come up. */
static uint16_t current_port()
{
	if (g_server && g_server->is_listening())
		return g_server->port();
	return Config::get().settings.server_port;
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

/* The server came up on a port: every page's address carries the port, so
 * hand every Livestage source its settings again; the page is reloaded when
 * its address changed. Runs on the thread that restarted the server (the UI). */
static void reload_livestage_pages()
{
	obs_enum_sources(
		[](void *, obs_source_t *src) -> bool {
			if (strcmp(obs_source_get_id(src), "livestage_template") != 0)
				return true;
			obs_data_t *settings = obs_source_get_settings(src);
			obs_source_update(src, settings);
			obs_data_release(settings);
			return true;
		},
		nullptr);
	/* and the plain browser sources that were made from the dock's template
	 * list, if there are any (only refreshed, never created here) */
	for (auto &[id, dir] : templates_all()) {
		std::string name = "Livestage - " + id;
		obs_source_t *existing = obs_get_source_by_name(name.c_str());
		if (!existing)
			continue;
		obs_data_t *cur = obs_source_get_settings(existing);
		obs_data_set_string(cur, "url", template_url(id).c_str());
		obs_source_update(existing, cur);
		obs_data_release(cur);
		obs_source_release(existing);
	}
}

bool add_browser_source(const std::string &id)
{
	auto templates = templates_all();
	if (templates.find(id) == templates.end())
		return false;

	std::string url = template_url(id);

	obs_data_t *settings = obs_data_create();
	obs_data_set_string(settings, "url", url.c_str());
	obs_data_set_int(settings, "width", 900);
	obs_data_set_int(settings, "height", 400);
	obs_data_set_string(settings, "css",
			    "body { background: transparent; overflow: hidden; margin: 0; }");

	std::string name = "Livestage - " + id;
	obs_source_t *existing = obs_get_source_by_name(name.c_str());
	obs_source_t *src;
	if (existing) {
		/* already there: just refresh its URL */
		obs_data_t *cur = obs_source_get_settings(existing);
		obs_data_set_string(cur, "url", url.c_str());
		obs_source_update(existing, cur);
		obs_data_release(cur);
		obs_source_release(existing);
		return true;
	}

	src = obs_source_create("browser_source", name.c_str(), settings, nullptr);
	obs_data_release(settings);
	if (!src)
		return false;

	obs_source_t *scene_src = obs_frontend_get_current_scene();
	obs_scene_t *scene = obs_scene_from_source(scene_src);
	if (scene)
		obs_scene_add(scene, src);
	obs_source_release(scene_src);
	obs_source_release(src);
	return true;
}

bool restart_server(uint16_t port)
{
	std::lock_guard<std::mutex> lock(core_mtx);
	if (!g_server)
		return false;
	bool ok = g_server->start(port);
	if (ok) {
		livestage_publish_status(nullptr);
		reload_livestage_pages(); /* their addresses carry the port */
	}
	return ok;
}

/* -------------------------------------------------- caption settings registry */

struct SourceSnapshot {
	std::string key;
	std::string caption_source;
	std::string owner; /* this source's name in OBS, for the self-check */
	int vad = 300;
};
static std::mutex g_src_mtx;
static std::map<void *, SourceSnapshot> g_sources;

/* 字幕整条链路只有一条：密钥、音频源、静音阈值作为一个整体，取第一个填了密钥的
 * 源，别的源只填了一半的设置不会混进来。阈值照原样用，0 是“全程识别”。
 * 弹幕不在这里：每个源用自己的链接、起自己的桥（见 danmaku-manager）。 */
static void recompute_caption_settings()
{
	std::string key, cap_src, owner;
	int vad = 300;
	{
		std::lock_guard<std::mutex> lock(g_src_mtx);
		for (auto &[token, s] : g_sources) {
			if (key.empty() && !s.key.empty()) {
				key = s.key;
				cap_src = s.caption_source;
				owner = s.owner;
				vad = s.vad;
			}
		}
	}
	caption_apply_settings(key, cap_src, vad, owner);
}

void livestage_update_source(void *token, const std::string &api_key,
			     const std::string &caption_source, int vad_threshold,
			     const std::string &owner)
{
	{
		std::lock_guard<std::mutex> lock(g_src_mtx);
		g_sources[token] = {api_key, caption_source, owner, vad_threshold};
	}
	recompute_caption_settings();
}

void livestage_remove_source(void *token)
{
	{
		std::lock_guard<std::mutex> lock(g_src_mtx);
		g_sources.erase(token);
	}
	recompute_caption_settings();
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
	return "http://127.0.0.1:" + std::to_string(live_server_port()) + "/files/" + id +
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
		if (key.empty() || key == "Code" || key == "Mid" || key == "Timestamp" ||
		    key == "CodeSign" || key == "skin" || key == "skinUrl")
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

/* --------------------------------------------------------------- status */

/* 每个带链接的源是一条弹幕通道，各记各的状态。channel 由 livestage_name_channel
 * 登记（源创建时），livestage_forget_channel 注销（源删除时）：没登记的通道
 * 收到的状态一律丢弃——那是源已经删掉之后，桥留下的最后一句话。 */
struct FeedStatus {
	std::string state = "disconnected";
	std::string error; /* 为什么没连上；只在有话要说时有 */
	std::string anchor; /* 主播名，连上后才有 */
};
static std::mutex g_status_mtx;
static std::map<std::string, FeedStatus> g_feeds;
static std::map<std::string, std::string> g_channel_names; /* channel -> OBS 源名 */
static std::string g_caption_state = "idle";
static std::string g_caption_error;

/* 调用方持 g_status_mtx。error 字段说明哪个环节不通（链接过期、识别任务被拒…），
 * 只在有话要说时才带 */
static json status_json_locked()
{
	/* 弹幕汇总：有源连上就算连上，否则有在连的算连接中 */
	std::string dm = "disconnected";
	std::string dm_error;
	json feeds = json::array();
	size_t connected = 0, connecting = 0;
	for (auto &[ch, f] : g_feeds) {
		if (f.state == "connected")
			connected++;
		else if (f.state == "connecting")
			connecting++;
		auto name = g_channel_names.find(ch);
		std::string label = name != g_channel_names.end() ? name->second : ch;
		json item = {{"ch", ch}, {"name", label}, {"state", f.state}};
		if (!f.error.empty()) {
			item["error"] = f.error;
			if (!dm_error.empty())
				dm_error += "；";
			dm_error += label + "：" + f.error;
		}
		if (!f.anchor.empty())
			item["anchor"] = f.anchor;
		feeds.push_back(item);
	}
	if (connected)
		dm = "connected";
	else if (connecting)
		dm = "connecting";

	json st = {{"danmaku", dm},
		   {"caption", g_caption_state},
		   {"danmaku_feeds", feeds}};
	if (!dm_error.empty())
		st["danmaku_error"] = dm_error;
	if (!g_caption_error.empty())
		st["caption_error"] = g_caption_error;
	return st;
}

/* 推给卡住的页面会阻塞，所以拼好消息、放开锁再发 */
static void publish_status()
{
	std::string payload;
	{
		std::lock_guard<std::mutex> lock(g_status_mtx);
		payload = status_json_locked().dump();
	}
	bus().publish("status", payload);
}

void livestage_publish_status(const char *caption_state, const char *caption_error)
{
	{
		std::lock_guard<std::mutex> lock(g_status_mtx);
		if (caption_state) {
			g_caption_state = caption_state;
			g_caption_error = caption_error ? caption_error : "";
		}
	}
	publish_status();
}

void livestage_set_feed_state(const std::string &channel, const char *state,
			      const char *error, const char *anchor)
{
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(g_status_mtx);
		if (g_channel_names.find(channel) == g_channel_names.end())
			return; /* 源已经不在了 */
		FeedStatus &f = g_feeds[channel];
		if (state && f.state != state) {
			f.state = state;
			changed = true;
		}
		std::string err = error ? error : "";
		std::string who = anchor ? anchor : "";
		changed = changed || err != f.error || who != f.anchor;
		f.error = std::move(err);
		f.anchor = std::move(who);
	}
	if (changed)
		publish_status();
}

void livestage_name_channel(const std::string &channel, const std::string &name)
{
	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(g_status_mtx);
		auto it = g_channel_names.find(channel);
		changed = it == g_channel_names.end() || it->second != name;
		g_channel_names[channel] = name;
	}
	if (changed)
		publish_status();
}

void livestage_forget_channel(const std::string &channel)
{
	{
		std::lock_guard<std::mutex> lock(g_status_mtx);
		g_feeds.erase(channel);
		g_channel_names.erase(channel);
	}
	publish_status();
}

bool livestage_feed_status(const std::string &channel, FeedStatusView &out)
{
	std::lock_guard<std::mutex> lock(g_status_mtx);
	auto it = g_feeds.find(channel);
	if (it == g_feeds.end())
		return false;
	out.state = it->second.state;
	out.error = it->second.error;
	out.anchor = it->second.anchor;
	return true;
}

std::string livestage_channel_name(const std::string &channel)
{
	std::lock_guard<std::mutex> lock(g_status_mtx);
	auto it = g_channel_names.find(channel);
	return it == g_channel_names.end() ? std::string() : it->second;
}

size_t livestage_channel_count()
{
	std::lock_guard<std::mutex> lock(g_status_mtx);
	return g_channel_names.size();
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
			if (livestage_channel_count() == 0) {
				/* 刚装好的机器就是从这里开始的 */
				p.name = "Livestage 模板来源";
				p.state = DiagState::Warn;
				p.detail = "一个都还没添加";
				p.hint = "在“来源”面板点 + 选“Livestage 模板”，再双击它设置页面和弹幕链接";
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

	/* 脚本自己打印的东西：报错都在这里，别处看不到。堆栈的最后几行最没用，
	 * 所以优先显示报错信息那一行（Error: …），再带它后面一行 */
	for (const char *script : {"danmaku-bridge.mjs", "asr-bridge.mjs"}) {
		std::vector<std::string> out = bridge_output(script, 40);
		if (out.empty())
			continue;
		size_t at = out.size();
		for (size_t i = out.size(); i-- > 0;) {
			const std::string &l = out[i];
			bool is_frame = l.compare(0, 5, "    at ") == 0;
			if (!is_frame && l.find("Error") != std::string::npos) {
				at = i;
				break;
			}
		}
		size_t from = at < out.size() ? at : out.size() - 1;
		size_t to = at < out.size() ? (at + 2 < out.size() ? at + 2 : out.size()) : out.size();
		for (size_t i = from; i < to; i++) {
			DiagLine l;
			l.name = script;
			l.depth = 1;
			l.detail = out[i];
			lines.push_back(std::move(l));
		}
	}
}

uint16_t live_server_port()
{
	return current_port();
}

void startup()
{
	register_livestage_source();
	/* 旧版本把弹幕链接和识别密钥写进这个文件。它们现在只留在各自的源设置里：
	 * 读一遍马上写回去，旧字段就此清掉 */
	Config::get().load();
	Config::get().save();

	std::string data_root = resolve_data_root();
	if (!data_root.empty())
		g_builtin_dir = data_root + "\\templates";

	blog(LOG_INFO, "[livestage] data root: %s", data_root.empty() ? "<none>" : data_root.c_str());

	g_data_root = data_root;
	static HttpServer server_instance(data_root, [] { return templates_all(); });
	g_server = &server_instance;
	set_server_instance(&server_instance);
	server_instance.set_file_dirs_fn([] { return file_dirs_all(); });
	server_instance.set_bridge_token(bridge_token());
	if (!server_instance.start(Config::get().settings.server_port)) {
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
	/* 生产者不从配置文件恢复：源加载时各自带设置来登记（livestage_update_source
	 * 管字幕，源自己的 DanmakuFeed 管弹幕） */
}

void shutdown()
{
	test_feed_shutdown();
	caption_shutdown();
	/* 弹幕的桥随各自的源销毁时已经停了；这里等读脚本输出的线程看到 EOF，
	 * 它们不能活到 DLL 被卸载之后 */
	process_shutdown();
	std::lock_guard<std::mutex> lock(core_mtx);
	diag_remove_provider(&core_diag);
	diag_remove_provider(&caption_diag);
	if (g_server) {
		g_server->stop();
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
