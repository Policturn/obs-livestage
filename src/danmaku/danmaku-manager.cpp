/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Danmaku producer, one per Livestage source: the
 * source's link belongs to this feed alone. Its bridge registers as
 * "danmaku:<channel>" and its events are published on that channel, so only
 * the page of that source shows them. The protocol lives in the node bridge.
 */
#include "danmaku-manager.hpp"

#include "../core/bus.hpp"
#include "../core/livestage-core.hpp"
#include "../core/status.hpp"

#include <obs.h>

#include <nlohmann/json.hpp>

#include <chrono>

namespace livestage {

using json = nlohmann::json;

static const char ROLE_PREFIX[] = "danmaku:";

static uint64_t now_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

DanmakuFeed::DanmakuFeed(std::string channel) : channel_(std::move(channel)) {}

DanmakuFeed::~DanmakuFeed()
{
	running_ = false;
	if (worker_.joinable())
		worker_.join();
	std::lock_guard<std::mutex> lock(mtx_);
	if (process_) {
		kill_bridge(process_);
		process_ = nullptr;
	}
	livestage_forget_channel(channel_);
}

void DanmakuFeed::set_link(std::string link)
{
	bool stopped = link.empty();
	{
		std::lock_guard<std::mutex> lock(mtx_);
		if (link == link_)
			return;
		link_ = std::move(link);
		if (process_) {
			kill_bridge(process_); /* respawn with the new link on the next tick */
			process_ = nullptr;
		}
		if (!worker_.joinable() && !stopped) {
			running_ = true;
			worker_ = std::thread(&DanmakuFeed::worker, this);
		}
	}
	livestage_set_feed_state(channel_, stopped ? "disconnected" : "connecting");
}

bool DanmakuFeed::bridge_running()
{
	std::lock_guard<std::mutex> lock(mtx_);
	return bridge_alive(process_);
}

void DanmakuFeed::worker()
{
	uint64_t last_spawn_ms = 0;
	uint64_t next_tick_ms = 0;
	int rapid_deaths = 0;
	while (running_) {
		if (now_ms() >= next_tick_ms) {
			next_tick_ms = now_ms() + 1000;
			std::lock_guard<std::mutex> lock(mtx_);
			if (!link_.empty()) {
				uint64_t now = now_ms();
				if (!bridge_alive(process_)) {
					if (process_) {
						/* it just died on its own; count rapid restart loops */
						bridge_release(process_);
						process_ = nullptr;
						if (now - last_spawn_ms < 30000)
							rapid_deaths++;
						else
							rapid_deaths = 0;
					}
					/* back off when the bridge keeps dying fast */
					uint64_t backoff = rapid_deaths >= 3 ? 30000 : 1000;
					if (now - last_spawn_ms >= backoff) {
						json cfg = {{"role", ROLE_PREFIX + channel_},
							    {"link", link_},
							    {"token", bridge_token()},
							    {"ws", bridge_ws_url()}};
						process_ = spawn_bridge("danmaku-bridge.mjs",
									cfg.dump());
						last_spawn_ms = now;
						/* one that cannot even start (no node.exe) is a
						 * death too, otherwise this retries every second */
						if (!process_ && rapid_deaths < 3)
							rapid_deaths++;
						if (!process_) {
							/* 起不来多半是 Node.js 的事：原因和办法都写到状态上，
							 * 面板里直接能看到。装好之后这里每 30 秒会再试 */
							NodeInfo node = node_info(false);
							std::string why = node.usable()
									  ? std::string("弹幕脚本起不来")
									  : node.problem + "。" + node.hint;
							livestage_set_feed_state(channel_, "disconnected",
										  why.c_str());
						}
					}
				} else if (rapid_deaths && last_spawn_ms &&
					   now - last_spawn_ms > 60000) {
					rapid_deaths = 0; /* stable for a minute */
				}
			} else if (process_) {
				kill_bridge(process_);
				process_ = nullptr;
			}
		}
		/* short naps so destroying the source never waits a whole tick */
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	std::lock_guard<std::mutex> lock(mtx_);
	if (process_) {
		kill_bridge(process_);
		process_ = nullptr;
	}
}

void danmaku_on_bridge_text(const std::string &role, const std::string &text)
{
	constexpr size_t P = sizeof(ROLE_PREFIX) - 1;
	if (role.compare(0, P, ROLE_PREFIX) != 0)
		return;
	std::string channel = role.substr(P);

	json m = json::parse(text, nullptr, false);
	if (m.is_discarded())
		return;

	std::string type = m.value("type", "");
	if (type == "danmaku") {
		json d = m.contains("data") ? m["data"] : json::object();
		/* only the page of this source's channel gets it */
		bus().publish("danmaku", d.dump(), channel);
	} else if (type == "status") {
		std::string state = m.value("state", "disconnected");
		std::string error = m.value("error", "");
		auto anchor = m.value("anchor", json::object());
		std::string uname = anchor.value("uname", "");
		if (state == "connected") {
			blog(LOG_INFO, "[livestage] danmaku connected: %s (room %lld) [%s]",
			     uname.c_str(), (long long)anchor.value("room_id", 0LL),
			     channel.c_str());
		} else if (!error.empty()) {
			/* the bridge says why: an expired link shows up here */
			blog(LOG_WARNING, "[livestage] danmaku [%s]: %s", channel.c_str(),
			     error.c_str());
		}
		livestage_set_feed_state(channel, state.c_str(), error.c_str(), uname.c_str());
	}
}

} // namespace livestage
