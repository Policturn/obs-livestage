/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "bus.hpp"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <utility>

namespace livestage {

static int64_t now_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::system_clock::now().time_since_epoch())
		.count();
}

/* A snapshot contains slots, never raw callbacks. Unsubscribing invalidates
 * even a slot already in a publisher's snapshot. The per-slot gate permits
 * self-unsubscribe without holding the registry lock while calling a handler. */
struct BusListener {
	BusListener(Bus::Handler fn, std::string ch) : handler(std::move(fn)), channel(std::move(ch)) {}

	void deliver(const std::string &event)
	{
		std::lock_guard<std::recursive_mutex> lock(gate);
		if (!active)
			return;
		try {
			handler(event);
		} catch (...) {
			/* A failed subscriber must not stall other pages. */
		}
	}

	const Bus::Handler handler;
	const std::string channel;
	std::recursive_mutex gate;
	bool active = true;
};

/* Keep ch first for bus_event_for() and clients using the original envelope. */
static constexpr char CH_PREFIX[] = "{\"ch\":\"";

static std::string envelope(std::string_view type, std::string_view data_json,
			    std::string_view channel, bool test, int64_t timestamp,
			    std::string_view provider = {})
{
	std::string ev;
	if (!channel.empty()) {
		ev += "{\"ch\":";
		ev += nlohmann::json(std::string(channel)).dump();
		ev += ",";
	} else {
		ev += "{";
	}
	ev += "\"v\":1,\"type\":";
	ev += nlohmann::json(std::string(type)).dump();
	ev += ",\"ts\":";
	ev += std::to_string(timestamp);
	if (test)
		ev += ",\"test\":true";
	if (!provider.empty()) {
		ev += ",\"provider\":";
		ev += provider;
	}
	ev += ",\"data\":";
	/* data_json is produced by nlohmann::json::dump() upstream; trust it,
	 * but guard against empty payloads so the envelope stays valid JSON. */
	ev += data_json.empty() ? "null" : data_json;
	ev += "}";
	return ev;
}

static std::string provider_json(std::string_view id, std::string_view name, std::string_view remote_room = {},
				 bool simulated = false)
{
	if (id.empty())
		return {};
	nlohmann::json provider{{"id", std::string(id)}, {"name", std::string(name)}};
	if (!remote_room.empty())
		provider["roomId"] = std::string(remote_room);
	if (simulated)
		provider["simulated"] = true;
	return provider.dump();
}

std::string Bus::publish(std::string_view type, std::string_view data_json,
			 std::string_view channel, bool test,
			 std::string_view provider_id, std::string_view provider_name)
{
	auto event = envelope(type, data_json, channel, test, now_ms(), provider_json(provider_id, provider_name));
	for (const auto &target : targets(type == "status" ? data_json : std::string_view{})) {
		if (channel.empty() || target->channel.empty() || target->channel == channel)
			target->deliver(event);
	}
	return event;
}

void Bus::publish_room(std::string_view data_json, const std::string &room_id,
		       const std::string &room_name, const std::vector<std::string> &channels,
		       const std::string &remote_room, bool simulated, bool primary)
{
	if (room_id.empty() || std::none_of(channels.begin(), channels.end(),
					   [](const auto &ch) { return !ch.empty(); }))
		return;
	const auto timestamp = now_ms();
	const auto provider = provider_json(room_id, room_name, remote_room, simulated);
	/* Walk listeners once, even if two bindings resolve to the same page. */
	for (const auto &target : targets()) {
		const auto &ch = target->channel;
		// The journal and other global listeners see one copy even when
		// disjoint pages use different links to the same upstream room.
		if (ch.empty() ? !primary : std::find(channels.begin(), channels.end(), ch) == channels.end())
			continue;
		target->deliver(envelope("danmaku", data_json, ch.empty() ? room_id : ch, false, timestamp, provider));
	}
}

bool bus_event_for(const std::string &event, const std::string &channel)
{
	constexpr size_t P = sizeof(CH_PREFIX) - 1;
	if (event.size() < P || event.compare(0, P, CH_PREFIX) != 0)
		return true; /* global */
	if (channel.empty())
		return true; /* unscoped page: everything */
	size_t end = event.find('"', P);
	return end != std::string::npos &&
	       event.compare(P, end - P, channel) == 0;
}

std::vector<std::shared_ptr<BusListener>> Bus::targets(std::string_view status)
{
	std::lock_guard<std::mutex> lock(mtx);
	if (!status.empty())
		last_status = status;
	std::vector<std::shared_ptr<BusListener>> result;
	result.reserve(subscribers.size());
	for (const auto &pending : subscribers)
		if (auto listener = pending.lock())
			result.push_back(std::move(listener));
	return result;
}

std::string Bus::status_snapshot()
{
	std::lock_guard<std::mutex> lock(mtx);
	return last_status;
}

std::unique_ptr<BusSubscription> Bus::subscribe(Handler handler, std::string channel, std::string *initial_status)
{
	auto listener = std::make_shared<BusListener>(std::move(handler), std::move(channel));
	auto sub = std::unique_ptr<BusSubscription>(new BusSubscription(listener));
	std::lock_guard<std::mutex> lock(mtx);
	subscribers.erase(std::remove_if(subscribers.begin(), subscribers.end(),
					 [](const auto &slot) { return slot.expired(); }),
			  subscribers.end());
	if (initial_status)
		*initial_status = last_status;
	subscribers.emplace_back(listener);
	return sub;
}

BusSubscription::BusSubscription(std::shared_ptr<BusListener> slot) : listener(std::move(slot))
{
}

BusSubscription::~BusSubscription()
{
	if (listener) {
		std::lock_guard<std::recursive_mutex> lock(listener->gate);
		listener->active = false;
	}
}

BusSubscription::BusSubscription(BusSubscription &&other) noexcept = default;

Bus &bus()
{
	static Bus instance;
	return instance;
}

} // namespace livestage
