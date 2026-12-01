/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Core glue: server lifecycle, template registry,
 * browser-source creation. Exposes a C API for plugin-main.c.
 */
#pragma once

#include <filesystem>
#include <map>
#include <string>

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

/* Template registry: id -> folder path (built-ins + user dirs). */
std::map<std::string, std::string> templates_all();
/* id_out 收到模板 id（文件夹名）。 */
bool add_template_dir(const std::string &path, std::string *id_out = nullptr);
bool remove_template_dir(const std::string &id);
std::string template_url(const std::string &id);

/* Create/refresh a browser source for the template in the current scene. */
bool add_browser_source(const std::string &id);

/* (Re)start the local server on the given port. */
bool restart_server(uint16_t port);

/* 桥回连本地服务的地址（ws://127.0.0.1:<当前端口>/bridge）。 */
std::string bridge_ws_url();


/* 字幕设置登记：整条字幕链路只有一条，密钥 / 音频源 / 静音阈值作为整体取第一个
 * 填了密钥的源。vad_threshold 照原样用，0 = 全程识别。owner 是这个源在 OBS 里的
 * 名字，自检时用来说“密钥填在哪个源”。
 * 弹幕不经过这里：每个源自己持有 DanmakuFeed。 */
void livestage_update_source(void *token, const std::string &api_key,
			     const std::string &caption_source, int vad_threshold,
			     const std::string &owner = {});
void livestage_remove_source(void *token);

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
