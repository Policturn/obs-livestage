/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Event bus: producers publish normalized events,
 * the local server broadcasts them to every HTML template subscriber.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace livestage {

/* Subscription token; unsubscribe by copying + Bus::unsubscribe, or let the
 * returned shared_ptr die (RAII). */
class Bus;
class BusSubscription {
public:
	~BusSubscription();
	BusSubscription(const BusSubscription &) = delete;
	BusSubscription &operator=(const BusSubscription &) = delete;
	BusSubscription(BusSubscription &&other) noexcept;

private:
	friend class Bus;
	BusSubscription(Bus *bus, uint64_t id);
	Bus *bus;
	uint64_t id;
};

class Bus {
public:
	using Handler = std::function<void(const std::string &)>;

	/* Build the versioned envelope and broadcast. Returns the serialized event.
	 * `channel` names the page this event is for: each source has its own
	 * channel and its own danmaku link. Empty = every page. Handlers run on
	 * the caller's thread and must stay quick. */
	std::string publish(std::string_view type, std::string_view data_json,
			    std::string_view channel = {});

	/* Current status snapshot (last published status payload), if any. */
	std::string status_snapshot();

	std::unique_ptr<BusSubscription> subscribe(Handler handler);

private:
	friend class BusSubscription;
	void unsubscribe(uint64_t id);
	/* remembers the last status payload for new pages and /api/status */
	void publish_status(std::string_view data_json);

	mutable std::mutex mtx;
	std::map<uint64_t, Handler> subscribers;
	std::string last_status;
	uint64_t next_id = 1;
};

/* Should a page subscribed to `channel` get this event? Events without a
 * channel are global and reach every page; a page without a channel gets
 * everything. */
bool bus_event_for(const std::string &event, const std::string &channel);

Bus &bus();

} // namespace livestage
