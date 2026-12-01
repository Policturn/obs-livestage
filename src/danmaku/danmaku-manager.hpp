/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Danmaku producer, one per Livestage source: the
 * source's link belongs to this feed alone. Its bridge registers as
 * "danmaku:<channel>" and its events are published on that channel, so only
 * the page of that source shows them. The protocol lives in the node bridge.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "../core/process.hpp"

namespace livestage {

class DanmakuFeed {
public:
	/* channel: the source's page channel; it also names the bridge role */
	explicit DanmakuFeed(std::string channel);
	~DanmakuFeed();
	DanmakuFeed(const DanmakuFeed &) = delete;
	DanmakuFeed &operator=(const DanmakuFeed &) = delete;

	/* (Re)connect with this link. An empty link stops the feed. */
	void set_link(std::string link);

	/* True while this feed's bridge process is alive. For the chain self-check. */
	bool bridge_running();

private:
	void worker();

	const std::string channel_;
	std::mutex mtx_;
	std::string link_;
	BridgeHandle process_ = nullptr;
	std::thread worker_;
	std::atomic<bool> running_{false};
};

/* Bridge text dispatcher hook (role "danmaku:<channel>"). */
void danmaku_on_bridge_text(const std::string &role, const std::string &text);

} // namespace livestage
