/* Livestage - GPL-2.0. Pages subscribe by stable room id. Only the registry
 * knows credentials. Each active connection has a separate, short-lived id. */
#include "providers.hpp"
#include "livestage-core.hpp"
#include "config.hpp"
#include "diagnostics.hpp"
#include "bus.hpp"
#include "status.hpp"
#include "../caption/caption-manager.hpp"
#include "../danmaku/danmaku-manager.hpp"

#include <QUrlQuery>
#include <QUuid>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace livestage {
namespace {
using json = nlohmann::json;

struct Input {
	RoomConfig room;
	std::string session;
	std::string state = "connecting";
	std::string error, anchor, remote;
	std::vector<std::string> pages;
	uint64_t revision = 0;
};

std::mutex registry;
std::map<std::string, SourceBinding> pages;
std::map<std::string, Input> active;
std::condition_variable changes;
std::thread worker;
bool stopping = false, dirty = false;
bool pause_override = false;
uint64_t legacy_version = 0;
uint64_t revision = 0;
std::string caption_state = "idle", caption_error;

std::string trim(const std::string &s)
{
	return QString::fromStdString(s).trimmed().toStdString();
}

bool selected(const SourceBinding &page, const std::string &id)
{
	return std::find(page.room_ids.begin(), page.room_ids.end(), id) != page.room_ids.end();
}

bool simulated(const std::string &link)
{
	return link.rfind("http://127.0.0.1:", 0) == 0 && link.find("/livestage-mock/room/") != std::string::npos;
}

size_t count_users(const std::string &id)
{
	return std::count_if(pages.begin(), pages.end(), [&](const auto &entry) {
		return selected(entry.second, id);
	});
}

/* A legacy scene can prefill a single complete choice. Never select by
 * pointer order, combine different owners, or start a new paid session
 * before the user has confirmed the global choice. */
SpeechConfig resolve_speech(const Settings &cfg, bool &conflict)
{
	conflict = false;
	if (cfg.speech.configured) {
		auto effective = cfg.speech;
		if (pause_override)
			effective.enabled = false;
		return effective;
	}
	SpeechConfig result;
	for (const auto &[ch, p] : pages) {
		if (p.legacy_key.empty())
			continue;
		if (!result.key.empty() && (p.legacy_key != result.key || p.legacy_audio != result.source ||
					    p.legacy_threshold != result.threshold)) {
			conflict = true;
			return {};
		}
		result.key = p.legacy_key;
		result.source = p.legacy_audio;
		result.threshold = p.legacy_threshold;
	}
	return result;
}

/* Call under registry. Only selected links have a process. The session id
 * changes on replacement so an old connection cannot post into a new room. */
void rebuild()
{
	const Settings cfg = Config::get().snapshot();
	std::map<std::string, Input> next;
	std::map<std::string, std::string> links;
	for (const auto &r : cfg.rooms)
		links.emplace(r.link, r.id);
	/* A legacy link may outlive its first subscriber. Never derive its next
	 * session from whichever OBS page happens to sort first. */
	for (const auto &[id, input] : active)
		if (id.rfind("legacy-", 0) == 0)
			links.emplace(input.room.link, id);
	auto attach = [&](const RoomConfig &room, const std::string &page) {
		auto &input = next[room.id];
		if (input.session.empty()) {
			auto prev = active.find(room.id);
			if (prev != active.end() && prev->second.room.link == room.link) {
				input = std::move(prev->second);
				input.pages.clear();
				if (input.room.name != room.name)
					input.revision = ++revision;
			} else {
				input.revision = ++revision;
				input.session = room.id + "-" + std::to_string(input.revision);
			}
			input.room = room;
		}
		if (input.pages.empty() || input.pages.back() != page)
			input.pages.push_back(page);
	};
	for (const auto &[ch, p] : pages) {
		for (const auto &r : cfg.rooms)
			if (selected(p, r.id) || p.legacy_link == r.link)
				attach(r, ch);
		if (!p.legacy_link.empty()) {
			auto &id = links[p.legacy_link];
			if (id.empty())
				id = "legacy-" + QUuid::createUuid().toString(QUuid::Id128).toStdString();
			if (id.rfind("legacy-", 0) == 0) {
				attach({id, "旧场景链接", p.legacy_link}, ch);
			}
		}
	}
	active.swap(next);
	dirty = true;
	changes.notify_one();
}

/* No OBS calls, joins or child process creation while holding registry.
 * A sequence of changes during a scene load is coalesced to the latest plan. */
void run_providers()
{
	std::map<std::string, std::unique_ptr<DanmakuFeed>> running;
	for (;;) {
		std::map<std::string, std::string> wanted;
		SpeechConfig speech;
		{
			std::unique_lock<std::mutex> lock(registry);
			changes.wait(lock, [] { return stopping || dirty; });
			if (stopping)
				break;
			dirty = false;
			for (const auto &[id, input] : active)
				wanted[input.session] = input.room.link;
			if (!pages.empty() && !pause_override)
				speech = Config::get().snapshot().speech;
		}
		if (speech.configured && speech.enabled && speech.shared_key && !read_shared_key(speech.key)) {
			caption_apply_settings({}, {}, 300, "全局设置");
			livestage_publish_status("error", "无法使用共享密钥，请在直播助手的数据接入中检查。");
		} else if (speech.configured && speech.enabled)
			caption_apply_settings(speech.key, speech.source, speech.threshold, "全局设置");
		else
			caption_apply_settings({}, {}, 300, "全局设置");
		for (auto it = running.begin(); it != running.end();) {
			if (!wanted.count(it->first))
				it = running.erase(it);
			else
				++it;
		}
		for (const auto &[session, link] : wanted) {
			if (running.count(session))
				continue;
			{
				std::lock_guard<std::mutex> lock(registry);
				if (stopping || dirty)
					break;
			}
			auto feed = std::make_unique<DanmakuFeed>(session);
			feed->set_link(link);
			running.emplace(session, std::move(feed));
		}
	}
}

Input *lookup(const std::string &session)
{
	for (auto &[id, room] : active)
		if (room.session == session)
			return &room;
	return nullptr;
}

void push_status()
{
	/* Serialize snapshot and publication so a late update cannot overwrite
	 * a newer disconnected/paused state. No registry lock in callbacks. */
	static std::mutex publish;
	std::lock_guard<std::mutex> order(publish);
	json st;
	{
		std::lock_guard<std::mutex> lock(registry);
		std::string best = "disconnected", errors;
		json feeds = json::array();
		for (const auto &[id, in] : active) {
			if (in.state == "connected" || (best != "connected" && in.state == "connecting"))
				best = in.state;
			json item = {{"ch", id}, {"name", in.room.name}, {"state", in.state}};
			if (simulated(in.room.link))
				item["simulated"] = true;
			if (!in.anchor.empty())
				item["anchor"] = in.anchor;
			if (!in.error.empty()) {
				item["error"] = in.error;
				errors += (errors.empty() ? "" : "；") + in.room.name + "：" + in.error;
			}
			feeds.push_back(std::move(item));
		}
		st = {{"danmaku", best}, {"danmaku_feeds", std::move(feeds)}, {"caption", caption_state}};
		if (!errors.empty())
			st["danmaku_error"] = errors;
		if (!caption_error.empty())
			st["caption_error"] = caption_error;
	}
	bus().publish("status", st.dump());
}
} // namespace

void providers_start()
{
	std::lock_guard<std::mutex> lock(registry);
	stopping = false;
	if (!worker.joinable())
		worker = std::thread(run_providers);
}

void providers_stop()
{
	{
		std::lock_guard<std::mutex> lock(registry);
		stopping = true;
		pages.clear();
		active.clear();
		changes.notify_one();
	}
	if (worker.joinable())
		worker.join();
}

void bind_source(SourceBinding binding)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		if (stopping || binding.channel.empty())
			return;
		const std::string ch = binding.channel;
		auto old = pages.find(ch);
		if (old == pages.end() ? !binding.legacy_key.empty() :
		    (old->second.legacy_key != binding.legacy_key ||
		     old->second.legacy_audio != binding.legacy_audio ||
		     old->second.legacy_threshold != binding.legacy_threshold))
			++legacy_version;
		pages[ch] = std::move(binding);
		rebuild();
	}
	push_status();
}

void unbind_source(const std::string &channel)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		const auto it = pages.find(channel);
		if (it == pages.end())
			return;
		if (!it->second.legacy_key.empty())
			++legacy_version;
		pages.erase(it);
		rebuild();
	}
	push_status();
}

void rename_source(const std::string &channel, const std::string &name)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		auto it = pages.find(channel);
		if (it == pages.end())
			return;
		it->second.name = name;
		if (it->second.legacy_link.empty())
			return;
		rebuild();
	}
	push_status();
}

size_t source_count()
{
	std::lock_guard<std::mutex> lock(registry);
	return pages.size();
}

std::map<std::string, size_t> template_usage()
{
	std::map<std::string, size_t> result;
	std::lock_guard<std::mutex> lock(registry);
	for (const auto &[ch, p] : pages)
		if (!p.template_id.empty())
			++result[p.template_id];
	return result;
}

std::map<std::string, std::string> legacy_templates()
{
	std::map<std::string, std::string> result;
	std::lock_guard<std::mutex> lock(registry);
	for (const auto &[ch, p] : pages)
		if (!p.legacy_dir.empty() && !p.template_id.empty())
			result.emplace(p.template_id, p.legacy_dir);
	return result;
}

std::string source_options(const std::string &channel)
{
	std::lock_guard<std::mutex> lock(registry);
	auto it = pages.find(channel);
	if (it == pages.end())
		return {};
	const auto &p = it->second;
	for (const auto &id : p.room_ids) {
		auto found = active.find(id);
		if (found != active.end())
			return link_options(found->second.room.link);
	}
	return link_options(p.legacy_link);
}

uint64_t source_revision(const std::string &channel)
{
	std::lock_guard<std::mutex> lock(registry);
	uint64_t result = 0;
	for (const auto &[id, in] : active)
		if (std::find(in.pages.begin(), in.pages.end(), channel) != in.pages.end())
			result = (std::max)(result, in.revision);
	return result;
}

std::vector<RoomChoice> room_catalog()
{
	std::vector<RoomChoice> result;
	std::lock_guard<std::mutex> lock(registry);
	for (const auto &r : Config::get().snapshot().rooms) {
		auto it = active.find(r.id);
		result.push_back({r.id, r.name, it == active.end() ? 0 : it->second.pages.size(), simulated(r.link)});
	}
	return result;
}

bool save_room(std::string id, std::string name, std::string link, std::string &error)
{
	name = trim(name);
	link = trim(link);
	if (name.empty() || name.size() > 128 || name.find_first_of("\r\n?&=") != std::string::npos ||
	    name.find("://") != std::string::npos || name.rfind("sk-", 0) == 0) {
		error = "请用简短的直播间备注，链接粘贴到下方链接栏。";
		return false;
	}
	{
		std::lock_guard<std::mutex> lock(registry);
		auto rooms = Config::get().snapshot().rooms;
		auto it = std::find_if(rooms.begin(), rooms.end(), [&](const RoomConfig &r) { return r.id == id; });
		if (!id.empty() && it == rooms.end()) {
			error = "这个直播间已移除，请刷新后再试。";
			return false;
		}
		if (it != rooms.end() && link.empty())
			link = it->link;
		for (const auto &r : rooms) {
			if (r.id != id && (r.link == link || r.name == name)) {
				error = "备注或链接已存在。需要共享时，直接在来源里勾选已有直播间。";
				return false;
			}
		}
		const QUrl url(QString::fromStdString(link));
		const QUrlQuery query(url);
		const auto mid = query.queryItemValue("Mid");
		if (url.path().contains("livestage-mock", Qt::CaseInsensitive) ||
		    url.host().startsWith("127.") || url.host() == "localhost" || url.host() == "::1") {
			const QString prefix = "http://127.0.0.1:" + QString::number(url.port()) + "/livestage-mock/room/" + mid + "?";
			if (url.port() < 1024 || mid.isEmpty() || mid.size() > 20 ||
			    mid.toStdString().find_first_not_of("0123456789") != std::string::npos ||
			    link.rfind(prefix.toStdString(), 0) != 0 || url.hasFragment() ||
			    query.allQueryItemValues("Code").size() != 1 || query.allQueryItemValues("CodeSign").size() != 1 ||
			    query.allQueryItemValues("Mid").size() != 1 || query.allQueryItemValues("Timestamp").size() != 1) {
				error = "无效的本机模拟链接，请从测试工具重新复制。";
				return false;
			}
		}
		if (link.size() > 16384 || !url.isValid() || url.host().isEmpty() ||
		    (url.scheme() != "https" && url.scheme() != "http") ||
		    query.queryItemValue("Code").isEmpty() || query.queryItemValue("CodeSign").isEmpty() ||
		    query.queryItemValue("Mid").isEmpty() || query.queryItemValue("Timestamp").isEmpty()) {
			error = "请粘贴完整的星幻弹幕姬链接。";
			return false;
		}
		if (it == rooms.end()) {
			id = "r" + QUuid::createUuid().toString(QUuid::Id128).toStdString();
			rooms.push_back({id, name, link});
		} else {
			*it = {id, name, link};
		}
		if (!Config::get().update([&](Settings &s) { s.rooms = rooms; })) {
			error = "无法保存直播间配置，原设置已保留。";
			return false;
		}
		rebuild();
	}
	push_status();
	refresh_livestage_sources();
	return true;
}

bool reconnect_room(const std::string &id)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		auto it = active.find(id);
		if (it == active.end())
			return false;
		auto &input = it->second;
		input.state = "connecting";
		input.anchor.clear();
		input.error.clear();
		input.remote.clear();
		input.session = id + "-" + std::to_string(++revision);
		dirty = true;
		changes.notify_one();
	}
	push_status();
	return true;
}

bool remove_room(const std::string &id, std::string &error)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		if (count_users(id) || active.count(id)) {
			error = "仍有来源在使用这个直播间，请先取消勾选。";
			return false;
		}
		if (!Config::get().update([&](Settings &s) {
			    auto &v = s.rooms;
			    v.erase(std::remove_if(v.begin(), v.end(),
						   [&](const auto &r) { return r.id == id; }), v.end());
		    })) {
			error = "无法保存更改，原设置已保留。";
			return false;
		}
		rebuild();
	}
	refresh_livestage_sources();
	return true;
}

SpeechView speech_settings()
{
	std::lock_guard<std::mutex> lock(registry);
	bool conflict;
	const auto s = resolve_speech(Config::get().snapshot(), conflict);
	return {s.enabled, s.shared_key ? shared_key_present() : !s.key.empty(), s.configured,
		s.source, s.threshold, legacy_version, s.shared_key, !s.key.empty()};
}

bool save_speech(bool enabled, std::string key, bool clear_key, std::string audio_source,
		 int threshold, std::string &error, uint64_t expected_legacy_version, std::optional<bool> shared_key)
{
	std::lock_guard<std::mutex> lock(registry);
	bool conflict;
	auto speech = resolve_speech(Config::get().snapshot(), conflict);
	if (!speech.configured && !clear_key && trim(key).empty() && expected_legacy_version != legacy_version) {
		error = "旧场景的语音设置已变化。请重新确认音频源并填写密钥。";
		return false;
	}
	if (shared_key.value_or(false) && !trim(key).empty()) {
		error = "共用密钥时无需填写独立识别密钥。";
		return false;
	}
	if (shared_key.has_value())
		speech.shared_key = *shared_key;
	if (clear_key) {
		speech.key.clear();
		speech.shared_key = false;
	} else if (!trim(key).empty()) {
		speech.shared_key = false;
		speech.key = trim(key);
	}
	if (speech.key.size() > 1024 || speech.key.find_first_of("\r\n") != std::string::npos ||
	    threshold < 0 || threshold > 8000) {
		error = "请检查密钥格式和静音阈值。";
		return false;
	}
	if (enabled && ((speech.shared_key ? !shared_key_present() : speech.key.empty()) || audio_source.empty())) {
		error = "启用识别前请设置密钥并选择音频源。";
		return false;
	}
	speech.configured = true;
	speech.enabled = enabled;
	speech.source = std::move(audio_source);
	speech.threshold = threshold;
	if (!Config::get().update([&](Settings &s) { s.speech = speech; })) {
		if (!enabled) {
			pause_override = true;
			dirty = true;
			changes.notify_one();
			error = "本次运行已暂停识别，但配置未写入。重启可能恢复原设置。";
		} else {
			error = "无法保存语音配置，原设置已保留。";
		}
		return false;
	}
	pause_override = false;
	dirty = true;
	changes.notify_one();
	return true;
}

void livestage_publish_status(const char *state, const char *error)
{
	if (state) {
		std::lock_guard<std::mutex> lock(registry);
		caption_state = state;
		caption_error = error ? error : "";
	}
	push_status();
}

void livestage_set_feed_state(const std::string &session, const char *state, const char *error,
			      const char *anchor, const std::string &remote_room)
{
	{
		std::lock_guard<std::mutex> lock(registry);
		auto in = lookup(session);
		if (!in)
			return;
		in->state = state ? state : "disconnected";
		in->error = error ? error : "";
		in->anchor = anchor ? anchor : "";
		in->remote = remote_room;
	}
	push_status();
}

void publish_danmaku(const std::string &session, const std::string &payload)
{
	std::string id, name, remote;
	bool mock = false, primary = true;
	std::vector<std::string> channels;
	{
		std::lock_guard<std::mutex> lock(registry);
		auto in = lookup(session);
		if (!in || in->state != "connected")
			return;
		id = in->room.id;
		name = in->room.name;
		mock = simulated(in->room.link);
		remote = in->remote;
		channels = in->pages;
		/* Different links may resolve to the same room. For each page,
		 * prefer one connected input, never combine unrelated rooms by text. */
		if (!in->remote.empty()) {
			for (const auto &[other_id, other] : active) {
				if (other_id >= id)
					break;
				if (other.state != "connected" || other.remote != in->remote || simulated(other.room.link) != mock)
					continue;
				primary = false;
				for (const auto &ch : other.pages)
					channels.erase(std::remove(channels.begin(), channels.end(), ch), channels.end());
			}
		}
	}
	bus().publish_room(payload, id, name, channels, remote, mock, primary);
}

void providers_diag(std::vector<DiagLine> &lines)
{
	std::lock_guard<std::mutex> lock(registry);
	const auto cfg = Config::get().snapshot();
	if (!Config::get().writable())
		lines.push_back({"本地配置", DiagState::Fail, "读取或解密失败，已禁止覆盖", "请检查当前 Windows 用户和配置备份。"});
	bool conflict;
	const auto speech = resolve_speech(cfg, conflict);
	if (conflict)
		lines.push_back({"旧场景语音", DiagState::Warn, "多套设置冲突，识别未启动", "请在高级设置中明确配置全局语音。"});
	else if (!speech.configured && !speech.key.empty())
		lines.push_back({"旧场景语音", DiagState::Warn, "已识别旧配置，尚未上传音频", "请在高级设置中确认后启用。"});
	else if (speech.configured && !speech.enabled)
		lines.push_back({"语音识别", DiagState::Info, "已暂停", "可在高级设置中启用。"});
	else if (speech.enabled && pages.empty())
		lines.push_back({"语音识别", DiagState::Info, "等待添加 Livestage 来源", {}});
	for (const auto &[id, in] : active) {
		DiagLine l;
		l.name = "弹幕 · " + in.room.name;
		l.detail = in.state == "connected" ? "已连接" : in.state == "connecting" ? "连接中" : "未连接";
		l.state = in.state == "connected" ? DiagState::Ok : in.state == "connecting" ? DiagState::Warn : DiagState::Fail;
		l.detail += " · " + std::to_string(in.pages.size()) + " 个来源";
		if (!in.error.empty()) {
			l.detail += " · " + in.error;
			l.hint = diag_hint_for_error(in.error);
		}
		lines.push_back(std::move(l));
	}
}
} // namespace livestage
