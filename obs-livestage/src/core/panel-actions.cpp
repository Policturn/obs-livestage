/* Livestage - GPL-2.0. Commands exclusively for the OBS-owned local panel. */
#include "panel-actions.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "control.hpp"
#include "http-server.hpp"
#include "livestage-core.hpp"
#include "test-feed.hpp"
#include "../dock/livestage-dock.hpp"

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

namespace livestage {
namespace {
using json = nlohmann::json;

// Only explicit UI errors may leave the process. JSON, filesystem and other
// exceptions can contain caller input, account parameters or absolute paths.
struct PanelError : std::runtime_error {
	using std::runtime_error::runtime_error;
};

std::string field(const json &args, const char *key, size_t limit, bool required = true)
{
	if (!required && !args.contains(key))
		return {};
	const auto &value = args.at(key).get_ref<const std::string &>();
	if (value.size() > limit || value.find_first_of("\r\n\0", 0, 3) != std::string::npos)
		throw PanelError("输入过长或含有换行，请检查。");
	if (required && value.empty())
		throw PanelError("请填写必填项。");
	return value;
}

// Only return display labels and directory paths. Never echo a pasted
// credential in an old room label, source name or template directory.
bool displayable(const std::string &s, size_t limit)
{
	static const QRegularExpression sensitive(
		QStringLiteral(R"((://|[\x00-\x1f]|sk-[a-z0-9_-]{8,}|(?:codesign|code|access_token|api[_-]?key|token)=|bearer\s+|agent\.token))"),
		QRegularExpression::CaseInsensitiveOption);
	return s.size() <= limit && !sensitive.match(QString::fromStdString(s)).hasMatch();
}

bool append(json &array, json item, size_t &budget)
{
	const auto bytes = item.dump().size() + 1;
	if (bytes > budget)
		return false;
	budget -= bytes;
	array.push_back(std::move(item));
	return true;
}

std::map<std::string, std::string> feed_states()
{
	std::map<std::string, std::string> states;
	const auto snapshot = json::parse(bus().status_snapshot(), nullptr, false);
	const auto feeds = snapshot.find("danmaku_feeds");
	if (feeds != snapshot.end() && feeds->is_array()) {
		for (const auto &feed : *feeds) {
			if (!feed.is_object() || !feed.contains("ch") || !feed.at("ch").is_string())
				continue;
			const auto state = feed.value("state", "");
			if (state == "connected" || state == "connecting")
				states.emplace(feed.at("ch").get<std::string>(), state);
		}
	}
	return states;
}

json snapshot()
{
	const auto control = control_state();
	const auto speech = speech_settings();
	const auto live = json::parse(bus().status_snapshot(), nullptr, false);
	const bool muted = live.is_object() && live.value("caption", "") == "muted";
	const auto record = journal_status();
	const auto *http = server();
	const bool listening = http && http->is_listening();
	const auto port = listening && http->port() ? http->port() : Config::get().server_port();
	const auto source = displayable(speech.source, 512) ? speech.source : "";
	// Project individual fields. No feed diagnostics, recent messages, journal
	// files, OBS recording names or Agent tokens belong in the panel protocol.
	json result = {
		{"streaming", control.value("streaming", false)},
		{"server", {{"listening", listening}, {"port", port}}},
		{"speech", {{"enabled", speech.enabled}, {"has_key", speech.has_key}, {"source", source},
			    {"threshold", speech.threshold}, {"legacy_version", speech.legacy_version}, {"muted", muted},
			    {"shared_key", speech.shared_key}, {"has_separate_key", speech.has_separate_key}}},
		{"tests", {{"danmaku", test_feed_running(TestFeed::Danmaku)}, {"caption", test_feed_running(TestFeed::Caption)}}},
		{"journal", {{"enabled", record.value("enabled", false)}, {"count", record.value("count", 0ULL)},
			     {"recording", record.value("recording", false)}, {"paused", record.value("paused", false)},
			     {"timecode", record.value("timecode", "")}, {"auto", control.value("auto_record", false)},
			     {"dropped", record.value("dropped", 0ULL)}, {"failed", !record.value("error", "").empty()}}},
		{"rooms", json::array()}, {"templates", json::array()}, {"truncated", false}};
	// Reserve independent budgets for both lists; compact response < 48 KiB.
	size_t room_budget = 18 * 1024, template_budget = 26 * 1024;
	const auto states = feed_states();
	for (const auto &room : room_catalog()) {
		const auto it = states.find(room.id);
		const std::string state = !room.users ? "idle" : it == states.end() ? "disconnected" : it->second;
		if (!displayable(room.id, 128) || !append(result["rooms"], {
				{"id", room.id}, {"name", displayable(room.name, 128) ? room.name : "已隐藏"},
				{"state", state}, {"uses", room.users}, {"simulated", room.simulated}}, room_budget))
			result["truncated"] = true;
	}
	for (const auto &item : template_catalog()) {
		if (!displayable(item.id, 256) || !append(result["templates"], {
				{"id", item.id}, {"name", displayable(item.name, 768) ? item.name : "已隐藏"},
				{"path", displayable(item.path, 2048) ? item.path : ""}, {"uses", item.users},
				{"builtin", item.builtin}, {"available", item.available}}, template_budget))
			result["truncated"] = true;
	}
	return result;
}

json audio_list()
{
	json sources = json::array();
	size_t budget = 44 * 1024;
	bool truncated = false;
	for (const auto &name : audio_source_names()) {
		const auto label = name.toStdString();
		if (!displayable(label, 512) || !append(sources, label, budget))
			truncated = true;
	}
	return {{"sources", std::move(sources)}, {"truncated", truncated}};
}

void open_journal()
{
	const auto status = journal_status();
	const auto root = QString::fromStdString(status.value("directory", ""));
	const auto session = QString::fromStdString(status.value("sessionDirectory", ""));
	const auto path = session.isEmpty() ? root : session;
	// Only the journal's own existing directory can be opened. Reject redirected
	// session folders and files even if a session has since been moved.
	const auto base = QFileInfo(root).canonicalFilePath();
	const auto target = QFileInfo(path).canonicalFilePath();
	if (!QDir::isAbsolutePath(root) || base.isEmpty() || !QFileInfo(target).isDir() ||
	    !(target == base || target.startsWith(base + '/')) || !QDesktopServices::openUrl(QUrl::fromLocalFile(target)))
		throw PanelError("无法打开目录，请先生成弹幕记录。");
}

void import_template(const std::string &path)
{
	auto dir = QDir::fromNativeSeparators(QString::fromStdString(path));
	if (dir.size() < 4 || !dir[0].isLetter() || dir.mid(1, 2) != ":/" || dir.indexOf(':', 2) >= 0 ||
	    !displayable(path, 2048))
		throw PanelError("请选择本地模板目录。");
	dir = QDir::cleanPath(dir);
	const auto index = QDir(dir).filePath("index.html");
	if (QDir(dir).isRoot() || !QFileInfo(index).isFile() || control_private_path(index.toStdString()) ||
	    !add_template_dir(dir.toStdString()))
		throw PanelError("无法导入，请选择包含 index.html 的独立模板目录。");
}

void save_recognition(const json &args)
{
	const bool enabled = args.at("enabled").get<bool>();
	const bool clear = args.value("clear_key", false);
	const auto key = field(args, "key", 1024, false);
	const auto source = field(args, "source", 512, enabled);
	const auto &threshold = args.at("threshold");
	if (!threshold.is_number_integer() || threshold < 0 || threshold > 8000)
		throw PanelError("静音阈值应为 0 到 8000 之间的整数。");
	if (clear && (enabled || !key.empty()))
		throw PanelError("清除密钥时请停用识别，并留空密钥输入框。");
	if (!displayable(source, 512) || (enabled && !audio_source_names().contains(QString::fromStdString(source))))
		throw PanelError("请选择当前可用的音频源。");
	const auto version = args.value("legacy_version", speech_settings().legacy_version);
	std::string error;
	const auto use_shared = args.contains("shared_key") ? std::optional<bool>(args.at("shared_key").get<bool>()) : std::nullopt;
	if (!save_speech(enabled, key, clear, source, threshold.get<int>(), error, version, use_shared))
		throw PanelError(error);
}

void apply_panel_change(const std::string &op, const json &args)
{
	if ((op == "templates.remove" || op == "rooms.remove") && control_state().value("streaming", false))
		throw PanelError("直播期间无法移除，请下播后再试。");
	if (op == "tests.set") {
		const auto kind = field(args, "kind", 12);
		if (kind != "danmaku" && kind != "caption")
			throw PanelError("请选择测试弹幕或测试字幕。");
		const bool on = args.at("on").get<bool>();
		if (test_feed_set(kind == "danmaku" ? TestFeed::Danmaku : TestFeed::Caption, on) != on)
			throw PanelError("测试切换失败。");
	} else if (op == "journal.set") {
		if (args.size() != 1)
			throw PanelError("请一次只修改一项记录设置。");
		if (args.contains("auto")) {
			control_update({{"auto_record", args.at("auto").get<bool>()}});
		} else {
			const bool enabled = args.at("enabled").get<bool>();
			control_record(enabled);
			if (journal_status().at("enabled") != enabled)
				throw PanelError("无法切换记录，请检查记录目录。");
		}
	} else if (op == "journal.mark") {
		if (!journal_mark(field(args, "note", 1024)))
			throw PanelError("打点失败，请检查弹幕记录状态。");
	} else if (op == "journal.open" && args.empty()) {
		open_journal();
	} else if (op == "templates.import") {
		import_template(field(args, "path", 2048));
	} else if (op == "templates.remove") {
		if (!remove_template_dir(field(args, "id", 256)))
			throw PanelError("无法移除模板，请确认是未被引用的自定义模板。");
	} else if (op == "rooms.save") {
		std::string error;
		if (!save_room(field(args, "id", 128, false), field(args, "name", 128), field(args, "link", 16384, false), error))
			throw PanelError(error);
	} else if (op == "rooms.remove" || op == "rooms.reconnect") {
		const auto id = field(args, "id", 128);
		const auto rooms = room_catalog();
		if (std::none_of(rooms.begin(), rooms.end(), [&](const RoomChoice &room) { return room.id == id; }))
			throw PanelError("直播间不存在，请刷新。");
		std::string error;
		if (op == "rooms.remove" && !remove_room(id, error))
			throw PanelError(error);
		if (op == "rooms.reconnect" && !reconnect_room(id))
			throw PanelError("请先在模板来源中勾选这个直播间。");
	} else if (op == "speech.save") {
		save_recognition(args);
	} else {
		throw PanelError("不支持该面板操作。");
	}
}
} // namespace

nlohmann::json panel_action(const std::string &op, const nlohmann::json &args)
{
	try {
		if (!args.is_object())
			throw PanelError("面板参数格式错误。");
		if (op == "audio.list")
			return audio_list();
		if (op != "snapshot")
			apply_panel_change(op, args);
		return snapshot();
	} catch (const PanelError &) {
		throw;
	} catch (...) {
		throw std::runtime_error("面板操作失败，请刷新并检查设置。");
	}
}
} // namespace livestage
