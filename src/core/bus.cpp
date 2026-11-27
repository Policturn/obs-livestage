/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "bus.hpp"

#include <chrono>
#include <utility>

extern "C" {
#include <obs.h>
}

namespace livestage {

static int64_t now_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::system_clock::now().time_since_epoch())
		.count();
}

/* A channel-scoped event carries the channel as its first field, so the server
 * can route by looking at the first bytes instead of parsing every event per
 * page. The whole event stays one valid JSON object:
 *   {"ch":"<channel>","v":1,"type":…,"ts":…,"data":…} */
static constexpr char CH_PREFIX[] = "{\"ch\":\"";

std::string Bus::publish(std::string_view type, std::string_view data_json,
			 std::string_view channel)
{
	std::string ev;
	if (!channel.empty()) {
		ev += CH_PREFIX;
		ev += channel;
		ev += "\","; /* the object is already open: what follows are more fields */
	} else {
		ev += "{";
	}
	ev += "\"v\":1,\"type\":\"";
	ev += type;
	ev += "\",\"ts\":";
	ev += std::to_string(now_ms());
	ev += ",\"data\":";
	/* data_json is produced by nlohmann::json::dump() upstream; trust it,
	 * but guard against empty payloads so the envelope stays valid JSON. */
	ev += data_json.empty() ? "null" : data_json;
	ev += "}";

	if (type == "status")
		publish_status(data_json);

	std::vector<Handler> targets;
	{
		std::lock_guard<std::mutex> lock(mtx);
		targets.reserve(subscribers.size());
		for (auto &[id, h] : subscribers)
			targets.push_back(h);
	}
	for (auto &h : targets) {
		try {
			h(ev);
		} catch (...) {
			/* a dead subscriber must not stall the bus */
		}
	}
	return ev;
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

void Bus::publish_status(std::string_view data_json)
{
	std::lock_guard<std::mutex> lock(mtx);
	last_status = data_json;
}

std::string Bus::status_snapshot()
{
	std::lock_guard<std::mutex> lock(mtx);
	return last_status;
}

std::unique_ptr<BusSubscription> Bus::subscribe(Handler handler)
{
	std::lock_guard<std::mutex> lock(mtx);
	auto sub = std::unique_ptr<BusSubscription>(new BusSubscription(this, next_id));
	subscribers.emplace(next_id, std::move(handler));
	++next_id;
	return sub;
}

void Bus::unsubscribe(uint64_t id)
{
	std::lock_guard<std::mutex> lock(mtx);
	subscribers.erase(id);
}

BusSubscription::BusSubscription(Bus *b, uint64_t i) : bus(b), id(i) {}
BusSubscription::~BusSubscription()
{
	if (bus)
		bus->unsubscribe(id);
}
BusSubscription::BusSubscription(BusSubscription &&other) noexcept
	: bus(other.bus), id(other.id)
{
	other.bus = nullptr;
}

Bus &bus()
{
	static Bus instance;
	return instance;
}

} // namespace livestage
