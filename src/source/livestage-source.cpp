/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-source.hpp"

#include "../core/config.hpp"
#include "../core/diagnostics.hpp"
#include "../core/http-server.hpp"
#include "../core/livestage-core.hpp"
#include "../core/status.hpp"
#include "../danmaku/danmaku-manager.hpp"

#include <obs.h>

#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>

namespace livestage {

static const char *BROWSER_CSS = "body { background: transparent; overflow: hidden; margin: 0; }";
static const char *COMPAT_TEMPLATE = "blc-compat";
static const char *START_TEMPLATE = "start"; /* 还没设置页面时显示的引导页 */

struct LivestageSource {
	obs_source_t *self = nullptr;
	obs_source_t *browser = nullptr; /* private browser_source child */

	/* 这个源的弹幕通道号：页面地址带着它订阅，桥按它注册，事件只发给这个源的页面 */
	std::string channel;
	std::unique_ptr<DanmakuFeed> danmaku; /* 这个源自己的弹幕桥，填了链接才有 */

	std::string template_dir;
	std::string caption_source;
	uint32_t width = 900;
	uint32_t height = 400;
	std::string danmaku_link;
	std::string api_key;

	/* CSS 兼容模式 */
	bool css_compat = false;
	std::string skin_css;
	std::string custom_css;
	bool demo = false;

	std::string template_id;
	std::string page_key;      /* 页面地址相关设置的最后取值，变了才重载页面 */
	std::string browser_css;   /* 浏览器子源当前应用的自定义 CSS */
	std::string rejected_dir;  /* 已报过“被拒绝”的模板目录 */
	uint64_t browser_retry_ms = 0; /* 浏览器子源没建起来时，下一次重试的时刻 */
	bool active = false;

	/* 链路自检要读的那几样。面板的刷新和 /api/diag 的连接线程都会来读，
	 * 而它们在界面线程上改：所以单独放一份，加锁 */
	std::mutex diag_mtx;
	struct {
		std::string mode;     /* 页面是什么：CSS 兼容模式 / HTML 模板「…」 / 空 */
		bool browser = false; /* 浏览器子源建起来了 */
		bool link = false;    /* 填了弹幕链接 */
		DanmakuFeed *feed = nullptr;
	} diag;
};

static const char *ls_get_name(void *)
{
	return "Livestage 模板";
}

static uint64_t now_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

static std::string trimmed(const char *text)
{
	std::string out = text ? text : "";
	size_t a = out.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return {};
	size_t b = out.find_last_not_of(" \t\r\n");
	return out.substr(a, b - a + 1);
}

/* 通道号只是个路由标签，不保密：随机取一个不会重的就行 */
static std::string new_channel_id()
{
	static std::mutex mtx;
	static std::mt19937_64 engine{std::random_device{}()};
	std::lock_guard<std::mutex> lock(mtx);
	char buf[17];
	snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)engine());
	return buf;
}

/* 源改名后 Dock 上的通道名跟着改 */
static void on_source_rename(void *data, calldata_t *cd)
{
	auto *s = (LivestageSource *)data;
	const char *name = nullptr;
	/* 参数里的字符串只在回调期间有效，通道登记处会复制一份 */
	if (calldata_get_string(cd, "new_name", &name) && name)
		livestage_name_channel(s->channel, name);
}

/* 链路自检里属于这个源的几行，见它的定义 */
static void source_diag(LivestageSource *s, std::vector<DiagLine> &lines);

static void *ls_create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new LivestageSource();
	s->self = source;
	s->channel = new_channel_id();

	const char *name = obs_source_get_name(source);
	livestage_name_channel(s->channel, name ? name : "");
	signal_handler_connect(obs_source_get_signal_handler(source), "rename",
			       on_source_rename, s);
	diag_add_provider(s, [s](std::vector<DiagLine> &lines) { source_diag(s, lines); });

	const char *dir = obs_data_get_string(settings, "template_dir");
	if (dir && *dir)
		s->template_dir = dir;
	s->width = (uint32_t)obs_data_get_int(settings, "width");
	if (!s->width)
		s->width = 900;
	s->height = (uint32_t)obs_data_get_int(settings, "height");
	if (!s->height)
		s->height = 400;

	obs_source_update(source, settings);
	return s;
}

/* 链路自检里属于这个源的几行：页面、弹幕。链接和密钥本身不会出现在这里。
 * 可能在 Dock 的刷新里被调用，也可能在 /api/diag 的连接线程上。 */
static void source_diag(LivestageSource *s, std::vector<DiagLine> &lines)
{
	std::string mode;
	bool browser = false;
	bool link = false;
	DanmakuFeed *feed = nullptr;
	{
		std::lock_guard<std::mutex> lock(s->diag_mtx);
		mode = s->diag.mode;
		browser = s->diag.browser;
		link = s->diag.link;
		feed = s->diag.feed;
	}
	const std::string &channel = s->channel; /* fixed once the source exists */

	DiagLine head;
	head.name = "来源「" + livestage_channel_name(channel) + "」";
	head.state = DiagState::Info;
	head.detail = mode.empty() ? "还没设置要显示的页面" : mode;
	lines.push_back(std::move(head));

	DiagLine p;
	p.name = "页面";
	p.depth = 1;
	if (mode.empty()) {
		p.state = DiagState::Warn;
		p.detail = "没有设置";
		p.hint = "双击这个来源：勾“CSS 兼容模式”，或者填“HTML 模板目录”。"
			 "只用来填字幕设置的来源可以不管这一行";
	} else if (!browser) {
		p.state = DiagState::Fail;
		p.detail = "浏览器子源没建起来";
		p.hint = "OBS 的“浏览器”源不可用（被停用了，或者 OBS 开在安全模式）。"
			 "到 设置 → 插件 里确认“浏览器”是启用的";
	} else if (server() && server()->pages_connected(channel) > 0) {
		p.state = DiagState::Ok;
		p.detail = "已连上本地服务";
	} else {
		p.state = DiagState::Warn;
		p.detail = "还没连上本地服务";
		p.hint = "来源要在场景里显示着页面才会加载：眼睛图标要点亮，OBS 窗口不能最小化，"
			 "预览不能是关着的。这些情况下页面不连是正常的。刚打开的话等几秒再点“重新检查”";
	}
	lines.push_back(std::move(p));

	if (!link)
		return;

	DiagLine d;
	d.name = "弹幕";
	d.depth = 1;
	HttpServer *srv = server();
	if (!feed || !feed->bridge_running()) {
		NodeInfo node = node_info(false);
		d.state = DiagState::Fail;
		d.detail = node.usable() ? "脚本没有在运行" : node.problem;
		d.hint = node.usable() ? "点“重新检查”；还不行就把这份结果发出来" : node.hint;
	} else if (!srv || !srv->bridge_connected("danmaku:" + channel)) {
		d.state = DiagState::Warn;
		d.detail = "脚本已启动，还没连上插件";
		d.hint = "正常几秒内会连上。一直是这样就把这份结果发出来（最上面有脚本自己的输出）";
	} else {
		FeedStatusView fs;
		if (!livestage_feed_status(channel, fs))
			fs.state = "connecting";
		if (fs.state == "connected") {
			d.state = DiagState::Ok;
			d.detail = "已连接" + (fs.anchor.empty() ? std::string() : "（" + fs.anchor + "）");
		} else if (fs.state == "connecting") {
			d.state = DiagState::Warn;
			d.detail = "连接中…";
			d.hint = "一般几秒内连上。一直是这样：看最上面脚本自己的输出，或者把这份结果发出来";
		} else {
			d.state = DiagState::Fail;
			d.detail = fs.error.empty() ? "未连接" : fs.error;
			d.hint = diag_hint_for_error(fs.error);
			if (d.hint.empty())
				d.hint = "把这份结果发出来";
		}
	}
	lines.push_back(std::move(d));
}

static void ls_destroy(void *data)
{
	auto *s = (LivestageSource *)data;
	diag_remove_provider(s); /* 先于别的一切：自检不能再碰到这个源 */
	if (s->self)
		signal_handler_disconnect(obs_source_get_signal_handler(s->self),
					  "rename", on_source_rename, s);
	s->danmaku.reset(); /* 停掉这个源自己的弹幕桥 */
	livestage_remove_source(s);
	if (s->browser)
		obs_source_release(s->browser);
	delete s;
}

/* 内置兼容房间的地址：皮肤 CSS（网络链接直接给，本地文件交给本地服务托管）
 * + 弹幕姬链接里的房间配置 + 演示开关 */
static std::string compat_url(const LivestageSource *s)
{
	std::string url = template_url(COMPAT_TEMPLATE);
	std::vector<std::string> params;

	/* 页面只收这个源自己的弹幕（见 sdk.js） */
	params.push_back("ch=" + s->channel);

	if (!s->skin_css.empty()) {
		if (s->skin_css.rfind("http://", 0) == 0 || s->skin_css.rfind("https://", 0) == 0) {
			params.push_back("skin=" + url_encode(s->skin_css));
		} else {
			std::string served = user_file_url(s->skin_css);
			if (!served.empty())
				params.push_back("skin=" + url_encode(served));
			else
				blog(LOG_WARNING, "[livestage] css compat: skin css not found '%s'",
				     s->skin_css.c_str());
		}
	}
	std::string opts = link_options(s->danmaku_link);
	if (!opts.empty())
		params.push_back("blc=" + url_encode(opts));
	if (s->demo)
		params.push_back("demo=1");

	for (size_t i = 0; i < params.size(); i++)
		url += (i == 0 ? "?" : "&") + params[i];
	return url;
}

/* 浏览器子源该显示的页面由哪些设置决定：这个值变了才需要重载页面 */
static std::string page_key(const LivestageSource *s)
{
	if (s->css_compat)
		return "compat\n" + compat_url(s);
	return s->template_dir.empty() ? std::string() : "template\n" + s->template_dir;
}

/* 浏览器子源附带的自定义 CSS：兼容模式下就是用户的“自定义 CSS”（接在皮肤之后） */
static std::string browser_css(const LivestageSource *s)
{
	if (s->css_compat)
		return s->custom_css;
	return BROWSER_CSS;
}

/* 让浏览器子源显示当前该显示的页面：兼容房间，或用户模板的 index.html。
 * 页面地址没变时只同步尺寸与自定义 CSS（不重载）。 */
static void sync_browser(LivestageSource *s)
{
	std::string url;

	if (s->css_compat) {
		url = compat_url(s);
	} else if (!s->template_dir.empty()) {
		/* register user template with the local server */
		std::string id;
		if (add_template_dir(s->template_dir, &id)) {
			s->template_id = id;
			/* 页面只收这个源自己的弹幕（见 sdk.js） */
			url = template_url(id) + "?ch=" + s->channel;
		} else if (s->rejected_dir != s->template_dir) {
			/* video_tick 会逐帧重试，同一个目录只报一次 */
			s->rejected_dir = s->template_dir;
			blog(LOG_WARNING, "[livestage] template dir rejected: %s",
			     s->template_dir.c_str());
		}
	}

	std::string css = browser_css(s);

	/* 给链路自检留一份：页面是什么、浏览器子源在不在 */
	const bool no_page = url.empty();
	auto note_diag = [&] {
		std::lock_guard<std::mutex> lock(s->diag_mtx);
		s->diag.mode = no_page
				       ? std::string()
				       : (s->css_compat ? "CSS 兼容模式"
							: "HTML 模板「" + s->template_id + "」");
		s->diag.browser = s->browser != nullptr;
	};

	/* 还没设置页面：不再是一片空白，显示内置的引导页。上面写着该做什么，
	 * 并且把自检结果显示在画面里。设置好之后 page_key 变了，自然换成真正的页面 */
	if (no_page)
		url = template_url(START_TEMPLATE) + "?ch=" + s->channel;

	if (!s->browser) {
		obs_data_t *bs = obs_data_create();
		obs_data_set_string(bs, "url", url.c_str());
		obs_data_set_int(bs, "width", s->width);
		obs_data_set_int(bs, "height", s->height);
		obs_data_set_string(bs, "css", css.c_str());
		s->browser = obs_source_create_private("browser_source",
						       "livestage_browser", bs);
		obs_data_release(bs);
		if (s->browser && s->active)
			obs_source_inc_showing(s->browser);
		blog(s->browser ? LOG_INFO : LOG_WARNING,
		     "[livestage] browser child create: %s url=%s",
		     s->browser ? "OK" : "FAILED", url.c_str());
	} else {
		obs_data_t *bs = obs_source_get_settings(s->browser);
		obs_data_set_string(bs, "url", url.c_str());
		obs_data_set_int(bs, "width", s->width);
		obs_data_set_int(bs, "height", s->height);
		obs_data_set_string(bs, "css", css.c_str());
		obs_source_update(s->browser, bs);
		obs_data_release(bs);
	}
	s->page_key = page_key(s);
	s->browser_css = css;
	/* 没建起来时 video_tick 会来重试：隔 5 秒，别每帧建一次刷一屏日志 */
	s->browser_retry_ms = s->browser ? 0 : now_ms() + 5000;
	note_diag();
}

static void ls_update(void *data, obs_data_t *settings)
{
	auto *s = (LivestageSource *)data;

	uint32_t w = (uint32_t)obs_data_get_int(settings, "width");
	uint32_t h = (uint32_t)obs_data_get_int(settings, "height");

	std::string dir = obs_data_get_string(settings, "template_dir");
	std::string link = obs_data_get_string(settings, "danmaku_link");
	std::string key = obs_data_get_string(settings, "api_key");
	std::string cap_src = obs_data_get_string(settings, "caption_source");
	long long vad = obs_data_get_int(settings, "vad_threshold");

	bool size_changed = (w && w != s->width) || (h && h != s->height);

	if (w)
		s->width = w;
	if (h)
		s->height = h;

	s->template_dir = dir;
	s->danmaku_link = link;
	s->api_key = key;
	s->caption_source = cap_src;
	s->css_compat = obs_data_get_bool(settings, "css_compat");
	s->skin_css = trimmed(obs_data_get_string(settings, "skin_css"));
	s->custom_css = trimmed(obs_data_get_string(settings, "custom_css"));
	s->demo = obs_data_get_bool(settings, "demo_mode");

	std::string pk = page_key(s);
	std::string css = browser_css(s);
	blog(LOG_INFO, "[livestage] ls_update: dir='%s' compat=%d page_changed=%d size_changed=%d has_browser=%d",
	     dir.c_str(), (int)s->css_compat, (int)(pk != s->page_key), (int)size_changed,
	     (int)(s->browser != nullptr));

	/* 这个源的弹幕：自己的链接、自己的桥，别的源填什么链接互不相干 */
	if (!link.empty() && !s->danmaku)
		s->danmaku = std::make_unique<DanmakuFeed>(s->channel);
	if (s->danmaku)
		s->danmaku->set_link(link);
	{
		std::lock_guard<std::mutex> lock(s->diag_mtx);
		s->diag.link = !link.empty();
		s->diag.feed = s->danmaku.get();
	}

	/* 字幕整条链路只有一条，各源在这里登记，由 core 挑一个完整的 */
	const char *self_name = obs_source_get_name(s->self);
	livestage_update_source(s, key, cap_src, (int)vad, self_name ? self_name : "");

	if (pk != s->page_key || size_changed || css != s->browser_css || !s->browser)
		sync_browser(s);
}

static uint32_t ls_get_width(void *data)
{
	return ((LivestageSource *)data)->width;
}

static uint32_t ls_get_height(void *data)
{
	return ((LivestageSource *)data)->height;
}

static void ls_video_render(void *data, gs_effect_t *)
{
	auto *s = (LivestageSource *)data;
	if (s->browser)
		obs_source_video_render(s->browser);
}

static void ls_activate(void *data)
{
	auto *s = (LivestageSource *)data;
	s->active = true;
	if (s->browser)
		obs_source_inc_showing(s->browser);
}

static void ls_deactivate(void *data)
{
	auto *s = (LivestageSource *)data;
	s->active = false;
	if (s->browser)
		obs_source_dec_showing(s->browser);
}

static void ls_video_tick(void *data, float)
{
	auto *s = (LivestageSource *)data;
	/* lazy child creation: obs-browser may load after us */
	if (!s->browser && !s->page_key.empty() && now_ms() >= s->browser_retry_ms)
		sync_browser(s);
}

/* 说明文字单独一行，放在输入控件上面。
 *
 * OBS 的属性面板是两列表单：每个输入控件左边固定留一个标签位，把控件自己的
 * 说明留空，标签位就没有宽度，控件横跨整行。说明改用这种纯文字行。
 * 纯文字行显示的是它自己的“设置值”，所以名字要取一个永远不会被写进设置的。 */
static void add_label(obs_properties_t *props, const char *name, const char *text)
{
	obs_property_t *label = obs_properties_add_text(props, name, text, OBS_TEXT_INFO);
	obs_property_text_set_info_type(label, OBS_TEXT_INFO_NORMAL);
}

/* 兼容模式只显示用得上的项：开着是皮肤相关的，关着只剩模板目录 */
static void show_compat_fields(obs_properties_t *props, bool on)
{
	obs_property_t *p;
	if ((p = obs_properties_get(props, "skin_css")) != nullptr)
		obs_property_set_visible(p, on);
	if ((p = obs_properties_get(props, "lbl_skin")) != nullptr)
		obs_property_set_visible(p, on);
	if ((p = obs_properties_get(props, "custom_css")) != nullptr)
		obs_property_set_visible(p, on);
	if ((p = obs_properties_get(props, "lbl_custom_css")) != nullptr)
		obs_property_set_visible(p, on);
	if ((p = obs_properties_get(props, "demo_mode")) != nullptr)
		obs_property_set_visible(p, on);
	if ((p = obs_properties_get(props, "template_dir")) != nullptr)
		obs_property_set_visible(p, !on);
	if ((p = obs_properties_get(props, "lbl_template")) != nullptr)
		obs_property_set_visible(p, !on);
}

static bool on_compat_toggled(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	show_compat_fields(props, obs_data_get_bool(settings, "css_compat"));
	return true; /* 让面板按新的显示/隐藏重排 */
}

static obs_properties_t *ls_properties(void *data)
{
	auto *s = (LivestageSource *)data;
	obs_properties_t *props = obs_properties_create();

	/* 画面尺寸 */
	{
		obs_properties_t *g = obs_properties_create();
		add_label(g, "lbl_width", "宽");
		obs_properties_add_int(g, "width", "", 64, 8192, 1);
		add_label(g, "lbl_height", "高");
		obs_properties_add_int(g, "height", "", 64, 8192, 1);
		obs_properties_add_group(props, "size_group", "画面尺寸", OBS_GROUP_NORMAL, g);
	}

	/* 弹幕 */
	{
		obs_properties_t *g = obs_properties_create();
		add_label(g, "lbl_link", "星幻弹幕链接");
		obs_properties_add_text(g, "danmaku_link", "", OBS_TEXT_DEFAULT);
		obs_property_t *btn = obs_properties_add_button(g, "get_link_btn", "获取链接 ↗",
								 nullptr);
		obs_property_button_set_url(
			btn, (char *)"https://play-live.bilibili.com/details/1675336975685?from=1");
		obs_properties_add_group(props, "link_group", "弹幕", OBS_GROUP_NORMAL, g);
	}

	/* 实时字幕 */
	{
		obs_properties_t *g = obs_properties_create();
		add_label(g, "lbl_key", "DeepSeek API Key");
		obs_properties_add_text(g, "api_key", "", OBS_TEXT_PASSWORD);
		obs_property_t *btn = obs_properties_add_button(g, "get_key_btn", "获取 API Key ↗",
								 nullptr);
		obs_property_button_set_url(
			btn, (char *)"https://platform.deepseek.com/api_keys");
		add_label(g, "lbl_caption_source", "音频源");
		obs_property_t *src_list = obs_properties_add_list(g, "caption_source", "",
								    OBS_COMBO_TYPE_LIST,
								    OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(src_list, "（不启用）", "");
		obs_enum_sources(
			[](void *param, obs_source_t *src) -> bool {
				auto *lp = (obs_property_t *)param;
				uint32_t flags = obs_source_get_output_flags(src);
				if ((flags & OBS_SOURCE_AUDIO) != 0)
					obs_property_list_add_string(
						lp, obs_source_get_name(src),
						obs_source_get_name(src));
				return true;
			},
			src_list);
		add_label(g, "lbl_vad", "静音阈值（0 = 全程识别）");
		obs_properties_add_int(g, "vad_threshold", "", 0, 8000, 50);
		obs_properties_add_group(props, "caption_group", "实时字幕", OBS_GROUP_NORMAL, g);
	}

	/* 页面：兼容模式（皮肤 CSS）或 HTML 模板，二选一 */
	{
		obs_properties_t *g = obs_properties_create();
		obs_property_t *compat = obs_properties_add_bool(g, "css_compat", "CSS 兼容模式");
		obs_property_set_long_description(
			compat, "页面结构模拟星幻弹幕姬，它的皮肤 CSS 可以直接用；开启后不用 HTML 模板目录");
		obs_property_set_modified_callback(compat, on_compat_toggled);
		/* 文本框而不是文件选择框：皮肤多半是网络链接，文件选择框里填不了 */
		add_label(g, "lbl_skin", "皮肤 CSS（本地路径或链接）");
		obs_properties_add_text(g, "skin_css", "", OBS_TEXT_DEFAULT);
		add_label(g, "lbl_custom_css", "自定义 CSS");
		obs_properties_add_text(g, "custom_css", "", OBS_TEXT_MULTILINE);
		obs_property_t *demo = obs_properties_add_bool(g, "demo_mode", "演示模式");
		obs_property_set_long_description(demo, "刷假弹幕预览皮肤；正式直播时关闭");
		add_label(g, "lbl_template", "HTML 模板目录");
		obs_properties_add_path(g, "template_dir", "", OBS_PATH_DIRECTORY, nullptr, nullptr);
		obs_properties_add_group(props, "page_group", "页面", OBS_GROUP_NORMAL, g);
	}

	show_compat_fields(props, s && s->css_compat);
	return props;
}

static void ls_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "width", 900);
	obs_data_set_default_int(settings, "height", 400);
	/* 没填过的源按 300 算。默认值必须是正常阈值而不是 0：0 现在是“全程识别”，
	 * 老场景里没有这一项，不该一升级就一直上传音频 */
	obs_data_set_default_int(settings, "vad_threshold", 300);
}

void register_livestage_source()
{
	obs_source_info info = {};
	info.id = "livestage_template";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW |
			    OBS_SOURCE_DO_NOT_DUPLICATE;
	info.get_name = ls_get_name;
	info.create = ls_create;
	info.destroy = ls_destroy;
	info.get_width = ls_get_width;
	info.get_height = ls_get_height;
	info.get_defaults = ls_get_defaults;
	info.get_properties = ls_properties;
	info.update = ls_update;
	info.video_render = ls_video_render;
	info.video_tick = ls_video_tick;
	info.activate = ls_activate;
	info.deactivate = ls_deactivate;

	obs_register_source(&info);
}

} // namespace livestage
