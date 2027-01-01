/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Event bus: producers publish normalized events,
 * the local server broadcasts them to every HTML template subscriber.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace livestage {

/* Destroying the token cancels pending deliveries and waits for any running
 * handler. A page can then release its queue, and a dock can release its UI. */
struct BusListener;
class BusSubscription {
public:
	~BusSubscription();
	BusSubscription(const BusSubscription &) = delete;
	BusSubscription &operator=(const BusSubscription &) = delete;
	BusSubscription(BusSubscription &&other) noexcept;

private:
	friend class Bus;
	explicit BusSubscription(std::shared_ptr<BusListener> listener);
	std::shared_ptr<BusListener> listener;
};

class Bus {
public:
	using Handler = std::function<void(const std::string &)>;

	/* Build the versioned envelope and broadcast. Returns the serialized event.
	 * Empty channel = every page. The test flag marks synthetic traffic.
	 * Handlers run on the caller's thread and must stay quick. */
	std::string publish(std::string_view type, std::string_view data_json,
			    std::string_view channel = {}, bool test = false,
			    std::string_view provider_id = {}, std::string_view provider_name = {});

	/* One upstream event, potentially many OBS source channels. A page
	 * without a channel receives a single copy with ch = room_id. */
	void publish_room(std::string_view data_json, const std::string &room_id,
			  const std::string &room_name, const std::vector<std::string> &channels,
			  const std::string &remote_room = {}, bool simulated = false, bool primary = true);

	/* Current status snapshot (last published status payload), if any. */
	std::string status_snapshot();

	/* Optional initial_status is sampled atomically with registration. */
	std::unique_ptr<BusSubscription> subscribe(Handler handler, std::string channel = {},
						   std::string *initial_status = nullptr);

private:
	std::vector<std::shared_ptr<BusListener>> targets(std::string_view status = {});
	std::mutex mtx;
	std::vector<std::weak_ptr<BusListener>> subscribers;
	std::string last_status;
};

/* Should a page subscribed to `channel` get this event? Events without a
 * channel are global and reach every page; a page without a channel gets
 * everything. */
bool bus_event_for(const std::string &event, const std::string &channel);

Bus &bus();

} // namespace livestage
