/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). One supervised bridge per subscribed room. */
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
	/* channel: unique input session, independent of any page */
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
