/* Livestage - GPL-2.0. Only the plugin's own public sources can be targeted.
 * All frontend operations are serialized by the caller on OBS's UI thread. */
#include "agent-sources.hpp"

#include "../core/http-server.hpp"
#include "../core/livestage-core.hpp"

#include <obs.hpp>
#include <obs-frontend-api.h>
#include <graphics/vec4.h>

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QUuid>

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <set>
#include <stdexcept>
#include <utility>

namespace livestage {
namespace {
using json = nlohmann::json;
constexpr const char *source_type = "livestage_template";

[[noreturn]] void reject(const char *reason)
{
	throw std::invalid_argument(reason);
}

bool ours(obs_source_t *src)
{
	return src && !obs_obj_is_private(src) && !obs_source_removed(src) && obs_source_get_id(src) &&
	       std::strcmp(obs_source_get_id(src), source_type) == 0;
}

std::string text(const json &v, size_t limit)
{
	if (!v.is_string())
		reject("需要文本参数。");
	const auto &value = v.get_ref<const std::string &>();
	if (value.size() > limit || value.find('\0') != std::string::npos)
		reject("文本过长或包含无效字符。");
	return value;
}

int integer(const json &args, const char *key, int low, int high, int fallback)
{
	if (!args.contains(key))
		return fallback;
	const auto &v = args.at(key);
	if (!v.is_number_integer() || v < low || v > high)
		reject("尺寸必须为限定范围内的整数。");
	return v.get<int>();
}

bool safe_label(const std::string &s)
{
	static const QRegularExpression sensitive(
		QStringLiteral(R"((://|[\\/]|[\x00-\x1f]|CodeSign\s*(?:=|%3d)|api[_ -]?key\s*[:=]|sk-[a-z0-9_.-]{8,}|bearer\s+\S+))"),
		QRegularExpression::CaseInsensitiveOption);
	return !s.empty() && s.size() <= 512 && !sensitive.match(QString::fromStdString(s)).hasMatch();
}

std::string display_name(obs_source_t *src)
{
	const char *value = src ? obs_source_get_name(src) : nullptr;
	if (!value)
		return {};
	return safe_label(value) ? value : "（名称已隐藏）";
}

std::string channel(obs_source_t *src, bool refresh = false)
{
	uint8_t storage[256];
	calldata_t params;
	calldata_init_fixed(&params, storage, sizeof(storage));
	calldata_set_bool(&params, "refresh", refresh);
	if (!proc_handler_call(obs_source_get_proc_handler(src), "livestage_page", &params))
		return {};
	const char *id = calldata_string(&params, "channel");
	if (refresh)
		obs_source_update(src, nullptr); /* actual reload on the next video tick */
	return id ? id : "";
}

std::string selected_template(obs_data_t *data)
{
	const std::string id = obs_data_get_string(data, "template_id");
	if (id.empty())
		return legacy_template_id(obs_data_get_string(data, "template_dir"));
	return id != ":none" && safe_label(id) ? id : "";
}

/* Take references under the OBS enumeration lock, then collect details
 * after releasing that lock. No general-purpose source enumeration API. */
std::vector<OBSSource> our_sources()
{
	std::vector<OBSSource> views;
	obs_enum_sources([](void *data, obs_source_t *src) {
		if (ours(src))
			static_cast<std::vector<OBSSource> *>(data)->emplace_back(src);
		return true;
	}, &views);
	return views;
}

struct Scenes {
	obs_frontend_source_list list{};
	OBSSourceAutoRelease current = obs_frontend_get_current_scene();
	Scenes() { obs_frontend_get_scenes(&list); }
	~Scenes() { obs_frontend_source_list_free(&list); }

	obs_scene_t *find(const std::string &name) const
	{
		for (size_t i = 0; i < list.sources.num; ++i) {
			auto *src = list.sources.array[i];
			if (name.empty() ? current.Get() == src : name == obs_source_get_name(src))
				return obs_scene_from_source(src);
		}
		reject("找不到目标场景。");
	}
};

struct Placements {
	std::string scene;
	bool parent_visible;
	int depth;
	std::map<obs_source_t *, json> &items;
};

bool visit_item(obs_scene_t *, obs_sceneitem_t *item, void *ctx)
{
	auto &p = *static_cast<Placements *>(ctx);
	const bool visible = p.parent_visible && obs_sceneitem_visible(item);
	if (obs_sceneitem_is_group(item) && p.depth < 16) {
		Placements group{p.scene, visible, p.depth + 1, p.items};
		obs_sceneitem_group_enum_items(item, visit_item, &group);
		return true;
	}
	auto *src = obs_sceneitem_get_source(item);
	if (!ours(src))
		return true;
	vec2 pos{}, scale{};
	obs_sceneitem_get_pos(item, &pos);
	obs_sceneitem_get_scale(item, &scale);
	p.items[src].push_back(json{{"scene", p.scene}, {"item_id", obs_sceneitem_get_id(item)},
				    {"visible", visible}, {"group_depth", p.depth},
				    {"x", pos.x}, {"y", pos.y}, {"scale_x", scale.x}, {"scale_y", scale.y},
				    {"rotation", obs_sceneitem_get_rot(item)}});
	return true;
}

struct Index {
	json names = json::array();
	std::map<obs_source_t *, json> items;

	explicit Index(const Scenes &scenes)
	{
		for (size_t i = 0; i < scenes.list.sources.num; ++i) {
			auto *src = scenes.list.sources.array[i];
			auto *scene = obs_scene_from_source(src);
			if (!scene)
				continue;
			Placements p{display_name(src), true, 0, items};
			names.push_back(p.scene);
			obs_scene_enum_items(scene, visit_item, &p);
		}
	}

	json layout(obs_source_t *src) const
	{
		auto it = items.find(src);
		return it == items.end() ? json::array() : it->second;
	}
};

/* Return an allowlist. In particular, never serialize the source's settings
 * object, since legacy scenes can still carry plaintext credentials. */
json describe(obs_source_t *src, const Index &index, const std::vector<RoomChoice> &rooms)
{
	OBSDataAutoRelease settings = obs_source_get_settings(src);
	auto ch = channel(src);
	auto *http = server();
	json ids = json::array();
	for (const auto &r : rooms)
		if (obs_data_get_bool(settings, ("room_" + r.id).c_str()))
			ids.push_back(r.id);
	auto placements = index.layout(src);
	const bool shown = std::any_of(placements.begin(), placements.end(),
				       [](const auto &p) { return p.at("visible") == true; });
	return {{"uuid", obs_source_get_uuid(src)}, {"name", display_name(src)}, {"channel", ch},
		{"width", obs_data_get_int(settings, "width")}, {"height", obs_data_get_int(settings, "height")},
		{"template_id", selected_template(settings)}, {"room_ids", std::move(ids)},
		{"css_compat", obs_data_get_bool(settings, "css_compat")},
		{"show_room_name", obs_data_get_bool(settings, "show_room_name")},
		{"demo_mode", obs_data_get_bool(settings, "demo_mode")},
		{"has_custom_css", *obs_data_get_string(settings, "custom_css") != '\0'},
		{"has_skin_css", *obs_data_get_string(settings, "skin_css") != '\0'},
		{"legacy_room_enabled", obs_data_has_user_value(settings, "danmaku_link") &&
					obs_data_get_bool(settings, "legacy_room_enabled")},
		{"active", obs_source_active(src)}, {"showing", obs_source_showing(src)}, {"visible", shown},
		{"page_connections", http && !ch.empty() ? http->pages_connected(ch) : 0},
		{"scenes", std::move(placements)}};
}

/* A new skin must be a local CSS file in a registered template. A URL
 * already selected in the UI can be retained, never supplied from scratch. */
std::string checked_skin(const std::string &value, obs_data_t *current)
{
	if (value.empty())
		return {};
	const bool same = current && value == obs_data_get_string(current, "skin_css");
	if (same && (value.rfind("https://", 0) == 0 || value.rfind("http://", 0) == 0))
		return value;
	const auto path = QDir::fromNativeSeparators(QString::fromStdString(value));
	static const QRegularExpression drive(QStringLiteral("^[A-Za-z]:/"));
	if (!drive.match(path).hasMatch() || path.indexOf(':', 2) >= 0 || QDir::cleanPath(path) != path ||
	    !path.endsWith(".css", Qt::CaseInsensitive))
		reject("请使用已导入模板文件夹中的本地 CSS 文件。");
	QString root;
	if (!same) {
		for (const auto &entry : template_catalog()) {
			const auto base = QDir::cleanPath(QString::fromStdString(entry.path));
			if (entry.available && base.size() > 3 && path.startsWith(base + '/', Qt::CaseInsensitive)) {
				root = base;
				break;
			}
		}
		if (root.isEmpty())
			reject("皮肤不在可用模板目录内。");
	}
	const auto volume = QDir::toNativeSeparators(path.left(3));
	if (GetDriveTypeW(reinterpret_cast<LPCWSTR>(volume.utf16())) != DRIVE_FIXED)
		reject("皮肤必须位于本机磁盘。");
	QString prefix = path.left(2);
	for (const auto &part : path.mid(3).split('/')) {
		if (part.isEmpty() || part == ".." || part.endsWith('.') || part.trimmed() != part ||
		    part.contains('~') || part.contains('?') || part.contains('*'))
			reject("皮肤路径无效。");
		prefix += '/' + part;
		const auto native = QDir::toNativeSeparators(prefix);
		const DWORD attrs = GetFileAttributesW(reinterpret_cast<LPCWSTR>(native.utf16()));
		if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
			reject("皮肤不可用，或路径包含目录联接或符号链接。");
	}
	const QFileInfo file(path);
	const auto resolved = file.canonicalFilePath();
	if (!resolved.isEmpty() && file.isFile() && resolved.endsWith(".css", Qt::CaseInsensitive)) {
		if (same)
			return value;
		const auto base = QFileInfo(root).canonicalFilePath();
		if (!base.isEmpty() && resolved.startsWith(base + '/', Qt::CaseInsensitive))
			return resolved.toStdString();
	}
	reject("皮肤不在可用模板目录内，或文件不可用。");
}

/* Stage the whole edit in a new object, so validation errors never change a
 * live source. An explicit room_ids array fully replaces old bindings. */
OBSDataAutoRelease changes(const json &args, obs_data_t *current, const std::vector<RoomChoice> &rooms)
{
	OBSDataAutoRelease patch = obs_data_create();
	for (auto key : {"width", "height"})
		if (args.contains(key))
			obs_data_set_int(patch, key, integer(args, key, 64, 8192, 0));
	for (auto key : {"show_room_name", "css_compat", "demo_mode"}) {
		if (!args.contains(key))
			continue;
		if (!args.at(key).is_boolean())
			reject("开关只能使用布尔值。");
		obs_data_set_bool(patch, key, args.at(key).get<bool>());
	}
	if (args.contains("template_id")) {
		const auto id = text(args.at("template_id"), 256);
		if (!id.empty()) {
			const auto catalog = template_catalog();
			if (std::none_of(catalog.begin(), catalog.end(), [&](const TemplateChoice &entry) {
				    return entry.available && entry.id == id;
			    }))
				reject("模板不存在或不可用，请先在面板中导入。");
		}
		obs_data_set_string(patch, "template_id", id.empty() ? ":none" : id.c_str());
	}
	if (args.contains("room_ids")) {
		const auto &ids = args.at("room_ids");
		if (!ids.is_array() || ids.size() > rooms.size())
			reject("请提供有效的直播间标识数组。");
		std::set<std::string> selected;
		for (const auto &id : ids) {
			const auto value = text(id, 128);
			if (std::none_of(rooms.begin(), rooms.end(), [&](const auto &r) { return r.id == value; }) ||
			    !selected.insert(value).second)
				reject("直播间不存在或重复。");
		}
		if (current) {
			for (auto *item = obs_data_first(current); item; obs_data_item_next(&item)) {
				const char *key = obs_data_item_get_name(item);
				if (std::strncmp(key, "room_", 5) == 0 && obs_data_item_get_bool(item))
					obs_data_set_bool(patch, key, false);
			}
		}
		for (const auto &id : selected)
			obs_data_set_bool(patch, ("room_" + id).c_str(), true);
		obs_data_set_bool(patch, "legacy_room_enabled", false);
	}
	if (args.contains("skin_css")) {
		const auto value = checked_skin(text(args.at("skin_css"), 4096), current);
		obs_data_set_string(patch, "skin_css", value.c_str());
	}
	if (args.contains("custom_css")) {
		const auto value = text(args.at("custom_css"), 65536);
		static const QRegularExpression external(QStringLiteral(R"((?:@import|url\s*\(|image-set\s*\(|://|\\))"),
							 QRegularExpression::CaseInsensitiveOption);
		if (external.match(QString::fromStdString(value)).hasMatch())
			reject("自定义 CSS 只接受本地样式，外部资源请通过 OBS 界面配置。");
		obs_data_set_string(patch, "custom_css", value.c_str());
	}
	return patch;
}

struct Capture {
	obs_source_t *src;
	int max_width, max_height;
	uint32_t width = 0, height = 0;
	QImage pixels;
};

/* OBS executes this task between video frames. Never fall back to the
 * desktop or program output. Do not change scene visibility to get pixels. */
void render_source(void *opaque)
{
	auto &c = *static_cast<Capture *>(opaque);
	c.width = obs_source_get_width(c.src);
	c.height = obs_source_get_height(c.src);
	if (!c.width || !c.height)
		return;
	const double scale = (std::min)({1.0, double(c.max_width) / c.width, double(c.max_height) / c.height});
	const int w = (std::max)(1, int(std::lround(c.width * scale)));
	const int h = (std::max)(1, int(std::lround(c.height * scale)));
	QImage frame(w, h, QImage::Format_RGBA8888_Premultiplied);
	if (frame.isNull())
		return;
	struct Graphics {
		Graphics() { obs_enter_graphics(); }
		~Graphics() { obs_leave_graphics(); }
	} graphics;
	std::unique_ptr<gs_texrender_t, decltype(&gs_texrender_destroy)> texture(
		gs_texrender_create(GS_RGBA, GS_ZS_NONE), gs_texrender_destroy);
	std::unique_ptr<gs_stagesurf_t, decltype(&gs_stagesurface_destroy)> stage(
		gs_stagesurface_create(w, h, GS_RGBA), gs_stagesurface_destroy);
	if (!texture || !stage || !gs_texrender_begin(texture.get(), w, h))
		return;
	vec4 clear{};
	gs_clear(GS_CLEAR_COLOR, &clear, 0.0f, 0);
	gs_ortho(0, float(c.width), 0, float(c.height), -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
	obs_source_video_render(c.src);
	gs_blend_state_pop();
	gs_texrender_end(texture.get());
	auto *rendered = gs_texrender_get_texture(texture.get());
	if (!rendered)
		return;
	gs_stage_texture(stage.get(), rendered);
	uint8_t *pixels = nullptr;
	uint32_t stride = 0;
	if (!gs_stagesurface_map(stage.get(), &pixels, &stride))
		return;
	if (pixels && stride >= uint32_t(w) * 4) {
		for (int y = 0; y < h; ++y)
			std::memcpy(frame.scanLine(y), pixels + size_t(y) * stride, size_t(w) * 4);
		c.pixels = std::move(frame);
	}
	gs_stagesurface_unmap(stage.get());
}

json capture(obs_source_t *src, const json &args, const Index &index)
{
	Capture c{src, integer(args, "max_width", 1, 1920, 1280), integer(args, "max_height", 1, 1080, 720), 0, 0, {}};
	obs_video_info video{};
	if (!obs_get_video_info(&video))
		reject("OBS 视频尚未就绪。");
	obs_queue_task(OBS_TASK_GRAPHICS, render_source, &c, true);
	if (c.pixels.isNull())
		reject("无法读取该来源的画面，请等待页面加载后重试。");
	const int w = c.pixels.width(), h = c.pixels.height();
	int x0 = w, y0 = h, x1 = -1, y1 = -1;
	for (int y = 0; y < h; ++y) {
		const auto *row = c.pixels.constScanLine(y);
		for (int x = 0; x < w; ++x) {
			if (row[4 * x + 3] == 0)
				continue;
			x0 = (std::min)(x0, x);
			x1 = (std::max)(x1, x);
			y0 = (std::min)(y0, y);
			y1 = y;
		}
	}
	json bounds = nullptr;
	if (x1 >= 0)
		bounds = {{"x", x0}, {"y", y0}, {"width", x1 - x0 + 1}, {"height", y1 - y0 + 1}};
	QBuffer png;
	if (!png.open(QIODevice::WriteOnly) || !c.pixels.save(&png, "PNG"))
		reject("来源截图编码失败。");
	return {{"uuid", obs_source_get_uuid(src)}, {"mime", "image/png"}, {"data", png.data().toBase64().toStdString()},
		{"width", w}, {"height", h}, {"source_width", c.width}, {"source_height", c.height},
		{"layout", {{"items", index.layout(src)}, {"transparent", x1 < 0}, {"content_bounds", std::move(bounds)}}}};
}

void validate_fields(const std::string &action, const json &args)
{
	if (!args.is_object())
		reject("来源参数应为对象。");
	std::set<std::string> allowed;
	if (action == "sources.create" || action == "sources.update") {
		allowed = {"name", "template_id", "room_ids", "width", "height", "css_compat",
			   "show_room_name", "demo_mode", "custom_css", "skin_css"};
		allowed.insert(action == "sources.create" ? "scene" : "uuid");
	} else if (action == "sources.refresh") {
		allowed = {"uuid"};
	} else if (action == "sources.capture") {
		allowed = {"uuid", "max_width", "max_height"};
	} else if (action != "sources.list") {
		reject("不支持的来源操作。");
	}
	for (auto it = args.begin(); it != args.end(); ++it)
		if (!allowed.count(it.key()))
			reject("来源参数包含不支持的字段。");
}
} // namespace

void agent_reload_template(const std::string &template_id)
{
	if (template_id.empty())
		return;
	for (const auto &src : our_sources()) {
		OBSDataAutoRelease settings = obs_source_get_settings(src);
		if (!obs_data_get_bool(settings, "css_compat") && selected_template(settings) == template_id)
			channel(src, true);
	}
}

json agent_sources(const std::string &action, const json &args)
{
	validate_fields(action, args);
	Scenes scenes;
	if (action == "sources.list") {
		const Index index(scenes);
		const auto rooms = room_catalog();
		json result = json::array();
		for (const auto &src : our_sources())
			result.push_back(describe(src, index, rooms));
		return {{"scenes", index.names}, {"current_scene", display_name(scenes.current)},
			{"sources", std::move(result)}};
	}

	const bool create = action == "sources.create";
	OBSSourceAutoRelease src;
	if (!create) {
		if (!args.contains("uuid"))
			reject("请指定 Livestage 来源的 UUID。");
		const auto uuid = text(args.at("uuid"), 36);
		if (uuid.size() != 36 || QUuid::fromString(QString::fromStdString(uuid)).isNull())
			reject("来源 UUID 无效。");
		src = obs_get_source_by_uuid(uuid.c_str());
		if (!ours(src))
			reject("未找到指定的 Livestage 来源。");
		if (action == "sources.capture")
			return capture(src, args, Index(scenes));
		if (action == "sources.refresh") {
			if (channel(src, true).empty())
				reject("来源暂时不可用。");
			return describe(src, Index(scenes), room_catalog());
		}
	}

	std::string name;
	if (args.contains("name")) {
		name = QString::fromStdString(text(args.at("name"), 256)).trimmed().toStdString();
		if (!safe_label(name))
			reject("请指定简短的名称，勿包含路径或凭据。");
		OBSSourceAutoRelease existing = obs_get_source_by_name(name.c_str());
		if (existing && existing.Get() != src.Get())
			reject("该来源名称已被占用。");
	} else if (create) {
		reject("创建来源需要指定名称。");
	} else if (args.size() == 1) {
		reject("请至少指定一项需要更新的属性。");
	}

	const auto rooms = room_catalog();
	OBSDataAutoRelease current = src ? obs_source_get_settings(src) : nullptr;
	auto patch = changes(args, current, rooms);
	if (create) {
		auto *scene = scenes.find(args.contains("scene") ? text(args.at("scene"), 512) : "");
		src = obs_source_create(source_type, name.c_str(), patch, nullptr);
		if (!src || !obs_scene_add(scene, src))
			reject("创建或加入场景失败。");
	} else {
		if (!name.empty() && name != obs_source_get_name(src))
			obs_source_set_name(src, name.c_str());
		obs_source_update(src, patch);
		obs_source_update_properties(src);
	}
	obs_frontend_save();
	return describe(src, Index(scenes), rooms);
}

} // namespace livestage
