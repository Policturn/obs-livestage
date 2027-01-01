/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Local service, templates and input bindings. Exposes a C API for plugin-main.c.
 */
#pragma once

#include <filesystem>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace livestage {

/* OBS 给的路径是 UTF-8：所有 std::filesystem::path 都从这里构造，
 * 直接用 std::string 构造会按 ANSI 代码页解码，中文路径会找不到。 */
std::filesystem::path u8path(const std::string &utf8);

/* Start config load + local server. Called from obs_module_load. */
void startup();

/* Stop server. Called from obs_module_unload. */
void shutdown();

/* Called from obs_module_post_load: create the Qt dock. */
void post_load();

/* Catalog entries contain labels and stable ids, never credentials. */
struct TemplateChoice {
	std::string id, name, path;
	bool builtin, available;
	size_t users;
};
std::vector<TemplateChoice> template_catalog();
void set_builtin_dir(const std::string &dir);
std::string legacy_template_id(const std::string &dir);
std::map<std::string, std::string> templates_all();
bool add_template_dir(const std::string &path, std::string *id_out = nullptr);
bool remove_template_dir(const std::string &id);
std::string template_url(const std::string &id);
void refresh_livestage_sources(bool properties = true);
bool restart_server(uint16_t port);
std::string bridge_ws_url();

struct RoomChoice {
	std::string id, name;
	size_t users;
	bool simulated = false;
};
struct SpeechView {
	bool enabled, has_key, configured;
	std::string source;
	int threshold;
	uint64_t legacy_version;
	bool shared_key = false;
	bool has_separate_key = false;
};
struct SourceBinding {
	std::string channel, name, template_id, legacy_dir;
	std::vector<std::string> room_ids;
	std::string legacy_link, legacy_key, legacy_audio;
	int legacy_threshold = 300;
};
std::vector<RoomChoice> room_catalog();
bool save_room(std::string id, std::string name, std::string link, std::string &error);
bool remove_room(const std::string &id, std::string &error);
bool reconnect_room(const std::string &id);
SpeechView speech_settings();
bool save_speech(bool enabled, std::string key, bool clear_key, std::string audio_source,
		 int threshold, std::string &error, uint64_t expected_legacy_version = 0,
		 std::optional<bool> shared_key = std::nullopt);
void bind_source(SourceBinding binding);
void unbind_source(const std::string &channel);
void rename_source(const std::string &channel, const std::string &name);
std::string source_options(const std::string &channel);
uint64_t source_revision(const std::string &channel);

/* CSS 兼容模式（内置 blc-compat 房间页）的辅助 */
std::string url_encode(const std::string &text);
/* 把一个本地文件交给本地服务托管（皮肤 CSS 及其同目录资源），
 * 返回可直接放进页面地址的 url；文件不存在时返回空串 */
std::string user_file_url(const std::string &path);
/* 从弹幕姬链接里取出房间配置参数，去掉身份参数 */
std::string link_options(const std::string &link);

}

/* C API used by plugin-main.c */
#ifdef __cplusplus
extern "C" {
#endif

void livestage_startup(void);
void livestage_shutdown(void);
void livestage_post_load(void);

#ifdef __cplusplus
}
#endif
