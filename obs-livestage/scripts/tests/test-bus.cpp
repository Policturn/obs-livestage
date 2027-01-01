/* Standalone C++17 regression test. Link with bus.cpp and diagnostics.cpp.
 * Uses no OBS instance, local service, room links or external providers. */
#include "../../src/core/bus.hpp"
#include "../../src/core/diagnostics.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <stdexcept>
#include <utility>

using namespace livestage;
using namespace std::chrono_literals;
using json = nlohmann::json;

static void check(bool ok, const char *description)
{
	if (!ok)
		throw std::runtime_error(description);
}

static void routing()
{
	Bus b;
	std::vector<json> all, mix, duplicate_page, single, unrelated;
	auto collect = [](std::vector<json> &out) {
		return [&out](const std::string &ev) { out.push_back(json::parse(ev)); };
	};
	auto a = b.subscribe(collect(all));
	auto m = b.subscribe(collect(mix), "mix");
	auto m2 = b.subscribe(collect(duplicate_page), "mix");
	auto s = b.subscribe(collect(single), "single");
	auto u = b.subscribe(collect(unrelated), "other");

	const std::string alias = "嘉宾 \"M\"\\直播间\nB";
	const json dm = {{"cmd", "DM"}, {"msg", "hello"}, {"fans_medal", {{"level", 12}}}};
	const json gift = {{"cmd", "GIFT"}, {"gift", {{"name", "花"}, {"num", 2}}}};
	b.publish_room(dm.dump(), "guest", alias, {});
	check(all.empty() && mix.empty() && single.empty() && unrelated.empty(), "empty target set");
	b.publish_room(dm.dump(), "guest", alias, {"mix", "mix"});
	b.publish_room(gift.dump(), "main", "主台", {"single", "mix"});
	check(all.size() == 2 && mix.size() == 2 && single.size() == 1 && unrelated.empty(),
	      "one copy per subscribed page, isolation from other pages");
	check(mix == duplicate_page, "different pages on one channel see the same traffic");
	check(mix[0].at("ch") == "mix" && mix[1].at("ch") == "mix" && single[0].at("ch") == "single",
	      "page channel retained");
	check(all[0].at("ch") == "guest" && all[1].at("ch") == "main", "unscoped channel identifies room");
	check(mix[0].at("provider").at("name") == alias && mix[0].at("provider").at("id") == "guest" &&
		      mix[1].at("provider").at("id") == "main" && single[0].at("provider") == all[1].at("provider"),
	      "provider identity and escaped room label");
	check(mix[0].at("data") == dm && mix[0].at("type") == "danmaku" && !mix[0].contains("test") &&
		      single[0].at("data") == gift && mix[1].at("data") == gift,
	      "real messages preserve the complete payload");

	auto test = b.publish("danmaku", dm.dump(), "mix", true, "mock", "演示");
	check(mix.size() == 3 && all.size() == 3 && single.size() == 1 && unrelated.empty() &&
		      mix.back().at("test") == true && all.back() == json::parse(test) &&
		      mix.back().at("provider").at("id") == "mock" && mix.back().at("provider").at("name") == "演示",
	      "targeted synthetic traffic");
	check(bus_event_for(test, "mix") && bus_event_for(test, "") && !bus_event_for(test, "other"),
	      "legacy channel filter");
	auto caption = b.publish("caption", R"({"phase":"final","text":"Hi"})");
	const std::string status = R"({"caption":"idle"})";
	b.publish("status", status);
	check(bus_event_for(caption, "other") && b.status_snapshot() == status, "global caption and status");
	std::string snapshot;
	auto late = b.subscribe([](const auto &) {}, "mix", &snapshot);
	check(snapshot == status, "a new subscriber receives the latest snapshot");
	for (auto *events : {&all, &mix, &single, &unrelated}) {
		check(events->size() >= 2 && events->at(events->size() - 2) == json::parse(caption) &&
			      events->back().at("data") == json::parse(status),
		      "every page receives global events");
	}
}

/* Removing a target that is still in a dispatch snapshot must skip it.
 * Both callbacks also unregister themselves without waiting on their own call. */
static void unregister_inside_dispatch()
{
	Bus b;
	std::unique_ptr<BusSubscription> first, second;
	int calls = 0;
	first = b.subscribe([&](const auto &) {
		++calls;
		second.reset();
		first.reset();
	});
	second = b.subscribe([&](const auto &) { calls += 100; });
	b.publish("caption", "{}");
	b.publish("caption", "{}");
	check(calls == 1, "unsubscribe during dispatch");

	int early = 0, late = 0;
	diag_add_provider(&late, [&](auto &) { ++late; }, 2);
	diag_add_provider(&early, [&](auto &) {
		++early;
		diag_remove_provider(&late);
		diag_remove_provider(&early);
	}, 0);
	diag_collect();
	diag_collect();
	check(early == 1 && !late, "diagnostic group order and removal during collection");
}

/* A callback stays inside its critical section until explicitly released.
 * A timeout here can never release it, even on a slow build host. */
template<typename Attach, typename Invoke> static void in_flight(Attach attach, Invoke invoke)
{
	std::promise<void> entered, leaving, removing;
	auto gate = leaving.get_future().share();
	auto remove = attach([&](const auto &) {
		entered.set_value();
		gate.wait();
	});
	auto active = std::async(std::launch::async, invoke);
	entered.get_future().wait();
	auto removed = std::async(std::launch::async, [&] {
		removing.set_value();
		remove();
	});
	removing.get_future().wait();
	bool blocked = removed.wait_for(30ms) == std::future_status::timeout;
	leaving.set_value();
	active.get();
	removed.get();
	check(blocked, "unregister must wait for another thread's in-flight callback");
}

static void run_tests()
{
	routing();
	unregister_inside_dispatch();
	Bus b;
	std::unique_ptr<BusSubscription> token;
	in_flight([&](Bus::Handler h) {
		token = b.subscribe(std::move(h));
		return [&] { token.reset(); };
	}, [&] { b.publish("status", "{}"); });
	int owner = 0;
	in_flight([&](DiagProvider h) {
		diag_add_provider(&owner, std::move(h));
		return [&] { diag_remove_provider(&owner); };
	}, [] { diag_collect(); });
}

int main()
{
	try {
		auto tests = std::async(std::launch::async, run_tests);
		if (tests.wait_for(15s) != std::future_status::ready) {
			std::cerr << "FAIL: bus or diagnostics deadlock" << std::endl;
			std::_Exit(1);
		}
		tests.get();
		std::cout << "PASS: room routing, event envelopes, subscriptions and diagnostics\n";
		return 0;
	} catch (const std::exception &ex) {
		std::cerr << "FAIL: " << ex.what() << '\n';
		return 1;
	}
}
