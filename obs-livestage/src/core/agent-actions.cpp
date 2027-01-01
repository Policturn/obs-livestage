/* Livestage - GPL-2.0. UI-thread dispatcher for authenticated local tools. */
#include "control.hpp"
#include "reader.hpp"
#include "agent-templates.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "diagnostics.hpp"
#include "http-server.hpp"
#include "livestage-core.hpp"
#include "test-feed.hpp"
#include "../source/agent-sources.hpp"
#include <obs.h>
#include "../plugin-support.h"

#include <obs-frontend-api.h>
#include <QCoreApplication>
#include <QString>
#include <map>
#include <mutex>
#include <set>

namespace livestage {
using json = nlohmann::json;
void control_schedule_port(uint16_t port);

namespace {
std::mutex stats_mutex;
std::map<std::string, json> reports;
[[noreturn]] void reject(const std::string &error)
{
	throw std::invalid_argument(error);
}

int number(const json &value, int low, int high)
{
	if (!value.is_number_integer() || value < low || value > high)
		reject("数字超出范围");
	return value.get<int>();
}

json rooms()
{
	json entries = json::array();
	for (const auto &room : room_catalog())
		entries.push_back({{"id", room.id}, {"name", room.name}, {"users", room.users}, {"simulated", room.simulated}});
	return entries;
}

json page_stats(const std::string &uuid)
{
	auto sources = agent_sources("sources.list", json::object()).at("sources");
	json pages = json::array();
	for (const auto &src : sources) {
		if (!uuid.empty() && src.at("uuid") != uuid)
			continue;
		auto ch = src.at("channel").get<std::string>();
		auto connected = server()->pages_connected(ch);
		std::lock_guard<std::mutex> lock(stats_mutex);
		pages.push_back({{"uuid", src.at("uuid")}, {"name", src.at("name")}, {"channel", ch},
				 {"connected", connected}, {"stats", reports.count(ch) ? reports.at(ch) : json::object()}});
	}
	if (pages.empty() && !uuid.empty())
		reject("来源不存在");
	return {{"pages", std::move(pages)}};
}

json test_command(const std::string &action, const json &args)
{
	const auto uuid = args.value("uuid", "");
	const bool all = args.value("all", false);
	if (all == !uuid.empty())
		reject("请选择一个来源，或明确指定 all=true");
	std::string ch;
	if (!all) {
		ch = page_stats(uuid).at("pages").at(0).at("channel").get<std::string>();
		if (ch.empty())
			reject("来源频道尚未就绪");
	}
	const auto name = args.value("kind", "");
	if (name != "danmaku" && name != "caption")
		reject("请选择弹幕或字幕");
	auto kind = name == "danmaku" ? TestFeed::Danmaku : TestFeed::Caption;
	if (action == "tests.send") {
		if (args.contains("data"))
			test_feed_custom(kind, ch, args.at("data"));
		else
			test_feed_shot(kind, ch);
	} else if (action == "tests.clear") {
		test_feed_clear(kind, ch);
	} else {
		auto current = json::parse(test_feed_state()).at(name);
		bool on = args.at("on").get<bool>();
		if (!on && current.at("on").get<bool>() && !all && current.at("ch") != ch)
			reject("测试流正在另一个来源运行");
		test_feed_set(kind, on, ch);
	}
	return json::parse(test_feed_state());
}
} // namespace

void control_page_report(const std::string &channel, const std::string &payload)
{
	// Untrusted page telemetry. No free-form error text, URLs or identifiers.
	try {
		const auto msg = json::parse(payload);
		if (msg.at("type") != "page_stats")
			return;
		const auto &data = msg.at("data");
		json clean;
		for (const char *key : {"danmaku", "caption", "tests", "errors", "line", "width", "height",
					 "scroll_width", "scroll_height"})
			clean[key] = number(data.at(key), 0, 2147483647);
		const auto type = data.value("latest_error", "");
		if (type.empty() || type == "handler" || type == "script" || type == "promise" || type == "resource")
			clean["latest_error"] = type;
		std::lock_guard<std::mutex> lock(stats_mutex);
		if (reports.size() < 512 || reports.count(channel))
			reports[channel] = std::move(clean);
	} catch (...) {
	}
}

void control_page_closed(const std::string &channel)
{
	std::lock_guard<std::mutex> lock(stats_mutex);
	reports.erase(channel);
}

json agent_action(const std::string &action, const json &args, const std::string &templates)
{
	static const std::set<std::string> reads{"status", "diagnostics", "rooms.list", "speech.get", "templates.list", "reader.status",
		"templates.read", "sources.list", "sources.capture", "pages.stats", "journal.status", "journal.recent"};
	auto permissions = control_state();
	permissions.erase("token_path");
	if (!permissions.at("enabled").get<bool>())
		reject("管理已关闭");
	if (!reads.count(action)) {
		const auto category = action.substr(0, action.find('.'));
		const auto permission = category == "tests" || category == "sources" || category == "templates"
						? category : "edit";
		if (!permissions.at(permission).get<bool>())
			reject("未授权此类写入，请检查 Livestage 面板");
		if (permissions.at("live_lock").get<bool>() &&
		    (permissions.at("streaming").get<bool>() || obs_frontend_streaming_active()))
			reject("直播锁已开启，不能修改");
	}
	if (action == "status") {
		auto snap = bus().status_snapshot();
		return {{"version", PLUGIN_VERSION}, {"obs", obs_get_version_string()}, {"pid", QCoreApplication::applicationPid()},
			{"permissions", permissions}, {"status", snap.empty() ? json::object() : json::parse(snap)},
			{"tests", json::parse(test_feed_state())}, {"journal", journal_status()}};
	}
	if (action == "diagnostics")
		return {{"text", diag_text(diag_collect())}, {"pages", page_stats("").at("pages")}};
	if (action == "reader.control" || action == "reader.status") {
		if (action == "reader.control") {
			auto op = args.value("op", "");
			if (op != "start" && op != "stop" && op != "skip" && op != "clear" && op != "status")
				reject("未知播报操作");
			if (op == "start" && !permissions.at("tests").get<bool>())
				reject("开启播报需要同时授权测试和配置写入，海星按字计费");
			reader_command(op);
		}
		auto state = reader_status();
		state.erase("voices");
		state.erase("voice");
		return state;
	}
	if (action == "pages.stats")
		return page_stats(args.value("uuid", ""));
	if (action == "settings.update") {
		auto port = number(args.at("port"), 1024, 65535);
		control_schedule_port(static_cast<uint16_t>(port));
		return {{"scheduled", true}, {"port", port}};
	}
	if (action.rfind("templates.", 0) == 0) {
		auto result = agent_templates(action, args, templates);
		if (action == "templates.update" || action == "templates.rollback")
			agent_reload_template(result.at("id").get<std::string>());
		return result;
	}
	if (action.rfind("sources.", 0) == 0)
		return agent_sources(action, args);
	if (action == "rooms.list")
		return {{"rooms", rooms()}};
	if (action == "rooms.save") {
		const auto name = QString::fromStdString(args.at("name").get<std::string>()).trimmed().toStdString();
		std::string error;
		if (!save_room(args.value("id", ""), name, args.value("link", ""), error))
			reject(error);
		for (const auto &room : rooms())
			if (room.at("name") == name)
				return room;
		reject("保存后未找到直播间");
	}
	if (action == "rooms.remove" || action == "rooms.reconnect") {
		std::string error;
		auto id = args.at("id").get<std::string>();
		bool found = false;
		for (const auto &room : room_catalog())
			found |= room.id == id;
		if (!found)
			reject("直播间不存在");
		if (action == "rooms.remove" && !remove_room(id, error))
			reject(error);
		if (action == "rooms.reconnect" && !reconnect_room(id))
			reject("没有正在使用此链接的来源");
		return {{"id", id}};
	}
	if (action == "speech.get" || action == "speech.update") {
		auto settings = speech_settings();
		if (action == "speech.update") {
			std::string error;
			auto threshold = number(args.value("threshold", json(settings.threshold)), 0, 8000);
			if (!save_speech(args.value("enabled", settings.enabled), args.value("key", ""),
					 args.value("clear_key", false), args.value("source", settings.source), threshold, error,
					 settings.legacy_version))
				reject(error);
			settings = speech_settings();
		}
		return {{"enabled", settings.enabled}, {"has_key", settings.has_key}, {"configured", settings.configured}, {"shared_key", settings.shared_key},
			{"source", settings.source}, {"threshold", settings.threshold}};
	}
	if (action == "tests.send" || action == "tests.set" || action == "tests.clear")
		return test_command(action, args);
	if (action == "journal.recent")
		return journal_recent(number(args.value("limit", json(50)), 1, 200));
	if (action == "journal.mark" && !journal_mark(args.at("note").get<std::string>()))
		reject("请先开启弹幕记录，检查写入状态");
	if (action == "journal.set") {
		if (args.contains("auto"))
			control_update({{"auto_record", args.at("auto").get<bool>()}});
		if (args.contains("enabled"))
			control_record(args.at("enabled").get<bool>());
	}
	if (action == "journal.status" || action == "journal.set" || action == "journal.mark") {
		auto status = journal_status();
		status["auto"] = Config::get().control_flags().at("auto_record");
		return status;
	}
	reject("未知操作");
}
} // namespace livestage
