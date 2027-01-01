/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-source.hpp"

#include "../core/diagnostics.hpp"
#include "../core/http-server.hpp"
#include "../core/livestage-core.hpp"

#include <obs.h>
#include <obs-module.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace livestage {

static const char *BROWSER_CSS = "body { background: transparent; overflow: hidden; margin: 0; }";
static const char *COMPAT_TEMPLATE = "blc-compat";
static const char *START_TEMPLATE = "start";
static const char *NO_TEMPLATE = ":none"; /* 明确取消，不再回退到旧场景的目录 */

/* 可被自检回调独立持有，不能引用 OBS 源、浏览器或桥的裸指针。 */
struct SourceDiag {
	std::mutex mtx;
	std::string name;
	std::string mode;
	bool missing_template = false;
	bool browser = false;
	std::vector<std::string> rooms;
	size_t missing_rooms = 0;
};

struct LivestageSource {
	obs_source_t *self = nullptr;
	obs_source_t *browser = nullptr; /* private browser_source child */
	std::string channel;            /* 页面订阅号，与弹幕房间的标识分开 */
	uint32_t width = 900;
	uint32_t height = 400;
	bool active = false;

	std::vector<std::string> room_ids;
	bool legacy_room = false;
	uint64_t binding_revision = 0;
	uint64_t provider_revision = 0;
	std::atomic<uint64_t> reload_revision{0}; /* requested by the UI, consumed on the video thread */
	std::string page_url;
	std::string browser_css;
	uint64_t browser_retry_ms = 0;
	std::shared_ptr<SourceDiag> diag = std::make_shared<SourceDiag>();
};

static const char *ls_get_name(void *)
{
	const char *label = nullptr;
	return obs_module_get_string("Livestage.Source", &label) && label ? label : "Livestage 模板";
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

static std::string legacy_title(const std::string &dir)
{
	auto path = u8path(dir).lexically_normal();
	if (path.filename().empty())
		path = path.parent_path();
	return path.filename().u8string();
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

static void on_source_rename(void *data, calldata_t *cd)
{
	auto *s = (LivestageSource *)data;
	const char *name = nullptr;
	if (!calldata_get_string(cd, "new_name", &name) || !name)
		return;
	{
		std::lock_guard<std::mutex> lock(s->diag->mtx);
		s->diag->name = name;
	}
	rename_source(s->channel, name);
}

static void source_diag(SourceDiag &state, const std::string &channel, std::vector<DiagLine> &lines)
{
	std::lock_guard<std::mutex> lock(state.mtx);
	DiagLine head;
	head.name = "来源「" + state.name + "」";
	head.state = DiagState::Info;
	head.detail = state.mode.empty() ? "未选择 HTML 模板" : state.mode;
	lines.push_back(std::move(head));

	DiagLine p;
	p.name = "页面";
	p.depth = 1;
	if (state.missing_template) {
		p.state = DiagState::Fail;
		p.detail = "找不到已选的模板";
		p.hint = "在 Livestage 面板中检查模板文件夹，再到来源属性里选择模板";
	} else if (state.mode.empty()) {
		p.state = DiagState::Warn;
		p.detail = "没有设置";
		p.hint = "双击来源选择 HTML 模板，或勾选 CSS 兼容模式。新模板从 Livestage 面板导入";
	} else if (!state.browser) {
		p.state = DiagState::Fail;
		p.detail = "浏览器子源没建起来";
		p.hint = "在 OBS 设置中确认浏览器插件已启用";
	} else if (server() && server()->pages_connected(channel) > 0) {
		p.state = DiagState::Ok;
		p.detail = "已连上本地服务";
	} else {
		p.state = DiagState::Warn;
		p.detail = "尚未收到页面订阅";
		p.hint = "确认来源可见，模板已加载 /sdk.js。只显示静态内容的模板可以忽略此项";
	}
	lines.push_back(std::move(p));

	DiagLine d;
	d.name = "弹幕来源";
	d.depth = 1;
	d.state = DiagState::Info;
	for (const auto &room : state.rooms) {
		if (!d.detail.empty())
			d.detail += "、";
		d.detail += room;
	}
	if (state.rooms.empty())
		d.detail = "未选择直播间";
	else if (state.rooms.size() > 1)
		d.detail = "混合 " + std::to_string(state.rooms.size()) + " 路 · " + d.detail;
	if (state.missing_rooms) {
		d.state = DiagState::Warn;
		d.detail += "（另有 " + std::to_string(state.missing_rooms) + " 路已不可用）";
		d.hint = "在高级设置检查弹幕姬链接，再到来源属性里重新勾选";
	}
	lines.push_back(std::move(d));
}

static void *ls_create(obs_data_t *settings, obs_source_t *source)
{
	auto *s = new LivestageSource();
	s->self = source;
	s->channel = new_channel_id();
	/* The agent retains an OBS reference while calling this procedure. Never
	 * expose the browser pointer, its URL or any provider settings. */
	proc_handler_add(obs_source_get_proc_handler(source), "void livestage_page(bool refresh, out string channel)",
			 [](void *opaque, calldata_t *params) {
				 auto *view = static_cast<LivestageSource *>(opaque);
				 if (calldata_bool(params, "refresh"))
					 ++view->reload_revision;
				 calldata_set_string(params, "channel", view->channel.c_str());
			 }, s);
	const char *name = obs_source_get_name(source);
	s->diag->name = name ? name : "";
	signal_handler_connect(obs_source_get_signal_handler(source), "rename", on_source_rename, s);
	diag_add_provider(s, [state = s->diag, channel = s->channel](std::vector<DiagLine> &lines) {
		source_diag(*state, channel, lines);
	});

	s->width = (uint32_t)obs_data_get_int(settings, "width");
	if (!s->width)
		s->width = 900;
	s->height = (uint32_t)obs_data_get_int(settings, "height");
	if (!s->height)
		s->height = 400;
	obs_source_update(source, settings);
	return s;
}

static void ls_destroy(void *data)
{
	auto *s = (LivestageSource *)data;
	diag_remove_provider(s);
	if (s->self)
		signal_handler_disconnect(obs_source_get_signal_handler(s->self),
					  "rename", on_source_rename, s);
	unbind_source(s->channel);
	if (s->browser) {
		if (s->active)
			obs_source_dec_showing(s->browser);
		obs_source_release(s->browser);
	}
	delete s;
}

/* CSS 兼容页只接收皮肤和首个房间的显示选项。链接及凭据不进入页面地址。 */
static std::string compat_url(const std::string &channel, obs_data_t *settings)
{
	std::string url = template_url(COMPAT_TEMPLATE) + "?ch=" + channel;
	std::string skin = trimmed(obs_data_get_string(settings, "skin_css"));
	if (!skin.empty()) {
		if (skin.rfind("http://", 0) != 0 && skin.rfind("https://", 0) != 0)
			skin = user_file_url(skin);
		if (!skin.empty())
			url += "&skin=" + url_encode(skin);
	}
	auto opts = source_options(channel);
	if (!opts.empty())
		url += "&blc=" + url_encode(opts);
	if (obs_data_get_bool(settings, "demo_mode"))
		url += "&demo=1";
	return url;
}

static void sync_browser(LivestageSource *s)
{
	obs_data_t *bs = obs_data_create();
	obs_data_set_string(bs, "url", s->page_url.c_str());
	obs_data_set_int(bs, "width", s->width);
	obs_data_set_int(bs, "height", s->height);
	obs_data_set_string(bs, "css", s->browser_css.c_str());
	if (!s->browser) {
		s->browser = obs_source_create_private("browser_source", "livestage_browser", bs);
		if (s->browser && s->active)
			obs_source_inc_showing(s->browser);
		if (!s->browser)
			blog(LOG_WARNING, "[livestage] browser child creation failed");
	} else {
		obs_source_update(s->browser, bs);
	}
	obs_data_release(bs);
	s->browser_retry_ms = s->browser ? 0 : now_ms() + 5000;
	std::lock_guard<std::mutex> lock(s->diag->mtx);
	s->diag->browser = s->browser != nullptr;
}

/* 动态布尔项用持久 ID，改备注、排序或删除其它房间均不改变选择。 */
static std::vector<std::string> missing_room_keys(obs_data_t *settings, const std::vector<RoomChoice> &rooms)
{
	std::vector<std::string> keys;
	for (auto *item = obs_data_first(settings); item; obs_data_item_next(&item)) {
		const std::string key = obs_data_item_get_name(item);
		if (key.rfind("room_", 0) != 0 || !obs_data_item_get_bool(item))
			continue;
		if (std::none_of(rooms.begin(), rooms.end(), [&](const RoomChoice &r) { return key == "room_" + r.id; }))
			keys.push_back(key);
	}
	return keys;
}

static void ls_update(void *data, obs_data_t *settings)
{
	auto *s = (LivestageSource *)data;
	const auto w = (uint32_t)obs_data_get_int(settings, "width");
	const auto h = (uint32_t)obs_data_get_int(settings, "height");
	const bool size_changed = (w && w != s->width) || (h && h != s->height);
	if (w)
		s->width = w;
	if (h)
		s->height = h;

	SourceBinding binding;
	binding.channel = s->channel;
	const char *name = obs_source_get_name(s->self);
	binding.name = name ? name : "";
	binding.template_id = obs_data_get_string(settings, "template_id");
	if (binding.template_id.empty()) {
		binding.legacy_dir = obs_data_get_string(settings, "template_dir");
		if (!binding.legacy_dir.empty())
			binding.template_id = legacy_template_id(binding.legacy_dir);
	} else if (binding.template_id == NO_TEMPLATE) {
		binding.template_id.clear();
	}

	const auto rooms = room_catalog();
	std::vector<std::string> labels;
	for (const auto &r : rooms) {
		if (obs_data_get_bool(settings, ("room_" + r.id).c_str())) {
			binding.room_ids.push_back(r.id);
			labels.push_back(r.name);
		}
	}

	/* 旧字段仅用于兼容，绝不复制到新的 OBS 设置项或 URL。 */
	if (obs_data_get_bool(settings, "legacy_room_enabled"))
		binding.legacy_link = trimmed(obs_data_get_string(settings, "danmaku_link"));
	const bool legacy_room = !binding.legacy_link.empty();
	if (legacy_room)
		labels.emplace_back("旧场景链接");
	binding.legacy_key = obs_data_get_string(settings, "api_key");
	binding.legacy_audio = obs_data_get_string(settings, "caption_source");
	binding.legacy_threshold = (int)obs_data_get_int(settings, "vad_threshold");

	/* 同一浏览器换了房间组合也要清除上次的弹幕。 */
	if (s->room_ids != binding.room_ids || s->legacy_room != legacy_room) {
		s->room_ids = binding.room_ids;
		s->legacy_room = legacy_room;
		++s->binding_revision;
	}
	const auto template_id = binding.template_id;
	const auto legacy_dir = binding.legacy_dir;
	bind_source(std::move(binding));
	/* 面板中原地更换链接时，绑定的 ID 可不变，但不能保留上个房间的消息。 */
	const auto revision = source_revision(s->channel);
	if (s->provider_revision != revision) {
		s->provider_revision = revision;
		++s->binding_revision;
	}

	const bool compat = obs_data_get_bool(settings, "css_compat");
	std::string mode;
	bool missing = false;
	std::string url;
	if (compat) {
		url = compat_url(s->channel, settings);
		mode = "CSS 兼容模式";
	} else {
		std::string title;
		if (!legacy_dir.empty()) {
			std::error_code ec;
			const auto path = u8path(legacy_dir);
			if (!template_id.empty() && std::filesystem::is_regular_file(path / "index.html", ec))
				title = legacy_title(legacy_dir);
			missing = title.empty();
		} else if (!template_id.empty()) {
			for (const auto &entry : template_catalog()) {
				if (entry.id == template_id && entry.available) {
					title = entry.name;
					break;
				}
			}
			missing = title.empty();
		}
		if (!title.empty())
			mode = "HTML 模板「" + title + "」";
		url = template_url(title.empty() ? START_TEMPLATE : template_id) + "?ch=" + s->channel;
	}
	if (obs_data_get_bool(settings, "show_room_name"))
		url += "&showRoom=1";
	if (s->binding_revision)
		url += "&rev=" + std::to_string(s->binding_revision);
	if (const auto reload = s->reload_revision.load())
		url += "&reload=" + std::to_string(reload);
	const std::string css = compat ? obs_data_get_string(settings, "custom_css") : BROWSER_CSS;
	const auto missing_rooms = missing_room_keys(settings, rooms).size();
	{
		std::lock_guard<std::mutex> lock(s->diag->mtx);
		s->diag->mode = std::move(mode);
		s->diag->missing_template = missing;
		s->diag->rooms = std::move(labels);
		s->diag->missing_rooms = missing_rooms;
	}
	/* 比较实际地址，端口变更时 HTML 和引导页都应跟随。 */
	if (url != s->page_url || size_changed || css != s->browser_css || !s->browser) {
		s->page_url = std::move(url);
		s->browser_css = css;
		sync_browser(s);
	}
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
	if (!s->browser && !s->page_url.empty() && now_ms() >= s->browser_retry_ms)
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

/* CSS 仅切换渲染方式。选择哪些直播间与页面的具体用途无关。 */
static void show_compat_fields(obs_properties_t *props, bool on)
{
	for (const char *key : {"skin_css", "lbl_skin", "custom_css", "lbl_custom_css", "demo_mode"}) {
		if (auto *p = obs_properties_get(props, key))
			obs_property_set_visible(p, on);
	}
	for (const char *key : {"template_id", "lbl_template"}) {
		if (auto *p = obs_properties_get(props, key))
			obs_property_set_visible(p, !on);
	}
}

static bool on_compat_toggled(obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	show_compat_fields(props, obs_data_get_bool(settings, "css_compat"));
	return true;
}

static void add_template_picker(obs_properties_t *group, obs_data_t *settings)
{
	add_label(group, "lbl_template", "HTML 模板");
	auto *picker = obs_properties_add_list(group, "template_id", "", OBS_COMBO_TYPE_LIST,
					      OBS_COMBO_FORMAT_STRING);
	const std::string selected = obs_data_get_string(settings, "template_id");
	const std::string old = obs_data_get_string(settings, "template_dir");
	if (!old.empty()) {
		const auto label = "旧场景 · " + legacy_title(old);
		obs_property_list_add_string(picker, label.c_str(), "");
	}
	obs_property_list_add_string(picker, "（未选择）", old.empty() && selected != NO_TEMPLATE ? "" : NO_TEMPLATE);

	const auto choices = template_catalog();
	bool found = selected.empty() || selected == NO_TEMPLATE;
	for (const auto &entry : choices) {
		std::string label = entry.name;
		if (entry.builtin)
			label += "（内置）";
		else if (std::count_if(choices.begin(), choices.end(), [&](const TemplateChoice &t) {
				 return t.name == entry.name;
			 }) > 1)
			label += " · " + entry.path;
		if (entry.id == selected)
			found = true;
		if (!entry.available)
			label += "（不可用）";
		const size_t idx = obs_property_list_add_string(picker, label.c_str(), entry.id.c_str());
		if (!entry.available)
			obs_property_list_item_disable(picker, idx, true);
	}
	/* OBS 遇到当前值不在下拉列表时会自动写入第一项，保留失效项以便手动恢复。 */
	if (!found) {
		const size_t idx = obs_property_list_add_string(picker, "（模板已缺失，请重新选择）", selected.c_str());
		obs_property_list_item_disable(picker, idx, true);
	}
}

static obs_properties_t *ls_properties(void *data)
{
	auto *s = (LivestageSource *)data;
	auto *settings = s ? obs_source_get_settings(s->self) : obs_data_create();
	auto *props = obs_properties_create();
	{
		auto *g = obs_properties_create();
		auto *compat = obs_properties_add_bool(g, "css_compat", "CSS 兼容模式");
		obs_property_set_modified_callback(compat, on_compat_toggled);
		add_template_picker(g, settings);
		add_label(g, "lbl_skin", "皮肤 CSS（本地路径或链接）");
		obs_properties_add_text(g, "skin_css", "", OBS_TEXT_DEFAULT);
		add_label(g, "lbl_custom_css", "自定义 CSS");
		obs_properties_add_text(g, "custom_css", "", OBS_TEXT_MULTILINE);
		auto *demo = obs_properties_add_bool(g, "demo_mode", "演示模式");
		obs_property_set_long_description(demo, "刷假弹幕预览皮肤，正式直播时关闭");
		obs_properties_add_group(props, "page_group", "页面", OBS_GROUP_NORMAL, g);
	}
	{
		auto *g = obs_properties_create();
		const auto rooms = room_catalog();
		const bool legacy = !trimmed(obs_data_get_string(settings, "danmaku_link")).empty();
		if (rooms.empty() && !legacy)
			add_label(g, "lbl_no_rooms", "在 Livestage 面板的高级设置中添加弹幕姬链接");
		for (const auto &r : rooms)
			obs_properties_add_bool(g, ("room_" + r.id).c_str(), r.name.c_str());
		if (legacy)
			obs_properties_add_bool(g, "legacy_room_enabled", "旧场景链接（仅此源）");
		for (const auto &key : missing_room_keys(settings, rooms))
			obs_properties_add_bool(g, key.c_str(), "已失效的直播间（可取消勾选）");
		obs_properties_add_bool(g, "show_room_name", "在弹幕旁显示直播间名称（需模板支持）");
		obs_properties_add_group(props, "rooms_group", "弹幕来源（可多选）", OBS_GROUP_NORMAL, g);
	}
	{
		auto *g = obs_properties_create();
		add_label(g, "lbl_width", "宽");
		obs_properties_add_int(g, "width", "", 64, 8192, 1);
		add_label(g, "lbl_height", "高");
		obs_properties_add_int(g, "height", "", 64, 8192, 1);
		obs_properties_add_group(props, "size_group", "画面尺寸", OBS_GROUP_NORMAL, g);
	}
	show_compat_fields(props, obs_data_get_bool(settings, "css_compat"));
	obs_data_release(settings);
	return props;
}

static void ls_get_defaults(obs_data_t *settings)
{
	obs_data_set_default_int(settings, "width", 900);
	obs_data_set_default_int(settings, "height", 400);
	obs_data_set_default_bool(settings, "legacy_room_enabled", true);
	obs_data_set_default_int(settings, "vad_threshold", 300); /* 保留旧场景的阈值语义 */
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
