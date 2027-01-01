/* Offline C++17 test. Link src/core/{bus,test-feed}.cpp with this file.
 * Give this test and the implementation separate object names under MSVC.
 * The test uses the actual worker, scheduler and bus, but no OBS or sockets. */
#include "../../src/core/bus.hpp"
#include "../../src/core/test-feed.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace livestage {
int caption_seq_next()
{
	static std::atomic<int> seq{0};
	return ++seq;
}
} // namespace livestage

using namespace livestage;
using namespace std::chrono_literals;
using json = nlohmann::json;
constexpr auto DM = TestFeed::Danmaku;
constexpr auto CAP = TestFeed::Caption;

static void check(bool ok, const char *message)
{
	if (!ok)
		throw std::runtime_error(message);
}

class Inbox {
	std::mutex mutex;
	std::condition_variable changed;
	std::vector<json> events;
	std::unique_ptr<BusSubscription> subscription; // unsubscribe before destroying the queue

public:
	explicit Inbox(const std::string &channel)
	{
		subscription = bus().subscribe([this](const std::string &text) {
			std::lock_guard<std::mutex> lock(mutex);
			events.push_back(json::parse(text, nullptr, false));
			changed.notify_all();
		}, channel);
	}

	std::vector<json> take()
	{
		std::lock_guard<std::mutex> lock(mutex);
		std::vector<json> result;
		result.swap(events);
		return result;
	}

	/* Wait for a specific type so concurrent captions cannot advance the DM checks. */
	json await_event(const char *type)
	{
		std::unique_lock<std::mutex> lock(mutex);
		json result;
		bool received = changed.wait_for(lock, 3500ms, [&] {
			for (const json &e : events) {
				if (e.at("type") == type) {
					result = e;
					return true;
				}
			}
			return false;
		});
		check(received, "scheduled event timed out");
		return result;
	}
};

static bool cleared(const json &e, const char *kind, const char *channel)
{
	return e.at("type") == "test_clear" && e.at("test") == true &&
	       e.at("data").at("kind") == kind && e.value("ch", "") == channel;
}

static void custom_payloads()
{
	Inbox all(""), a("A"), b("B");
	test_feed_custom(DM, "A", {{"cmd", "DM"}, {"uname", "小满"}, {"msg", "晚上好！"},
				   {"is_admin", true}, {"reply_uname", "观众"},
				   {"fans_medal", {{"name", "星星"}, {"level", 12}, {"wearing", true}}}});
	test_feed_custom(DM, "A", {{"cmd", "GIFT"}, {"gift", {{"name", "苹果"}, {"num", 3},
							       {"price", 1000}, {"paid", true}}}});
	test_feed_custom(DM, "A", {{"cmd", "GUARD"}, {"guard_level", 2}});
	test_feed_custom(DM, "A", {{"cmd", "LIKE"}, {"like_count", 4}});
	test_feed_custom(DM, "A", {{"cmd", "ENTER"}});
	test_feed_custom(DM, "A", {{"cmd", "SUPER_CHAT"}, {"sc", {{"message", "加油"}, {"rmb", 30},
								   {"msg_id", "example-1"}}}});
	test_feed_custom(DM, "A", {{"cmd", "SUPER_CHAT_DEL"}, {"sc", {{"msg_ids", {"example-1"}}}}});
	test_feed_clear(DM, "A");
	const auto dm = a.take();
	check(dm.size() == 8 && dm == all.take() && b.take().empty() && cleared(dm.back(), "danmaku", "A"),
	      "targeted custom events and clear reach only the correct subscribers");
	for (size_t i = 0; i + 1 < dm.size(); ++i) {
		const auto &e = dm[i];
		check(e.at("ch") == "A" && e.at("type") == "danmaku" && e.at("test") == true &&
			      e.at("provider").at("id") == "test-main", "custom provider and test flag");
	}
	check(dm[0]["data"]["uname"] == "小满" && dm[0]["data"]["fans_medal"]["level"] == 12 &&
		      dm[0]["data"]["is_admin"] == true && dm[0]["data"]["reply_uname"] == "观众" &&
		      dm[1]["data"]["gift"]["num"] == 3 && dm[2]["data"]["guard_level"] == 2 &&
		      dm[3]["data"]["like_count"] == 4 && dm[4]["data"]["cmd"] == "ENTER" &&
		      dm[5]["data"]["sc"]["msg_id"] == dm[6]["data"]["sc"]["msg_ids"][0],
	      "validated custom payloads preserve SDK fields");

	test_feed_custom(CAP, "", {{"phase", "partial"}, {"text", "晚"}, {"seq", 99999}});
	test_feed_custom(CAP, "", {{"phase", "final"}, {"text", "晚安"}, {"seq", 99999}});
	test_feed_custom(CAP, "", {{"text", "下一句"}});
	test_feed_clear(CAP);
	const auto captions = a.take();
	check(captions == b.take() && captions == all.take() && captions.size() == 4 &&
		      cleared(captions.back(), "caption", ""), "global custom captions and clear");
	const int first = captions[0].at("data").at("seq").get<int>();
	check(first > 0 && first != 99999 && captions[0].at("test") == true &&
		      captions[1].at("data").at("seq") == first && captions[2].at("data").at("seq") > first &&
		      captions[2].at("data").at("phase") == "final", "custom caption sequences are allocated locally");

	auto reject = [](TestFeed kind, const json &bad) {
		try {
			test_feed_custom(kind, "", bad);
		} catch (const std::invalid_argument &) {
			return;
		}
		throw std::runtime_error("an invalid custom payload was accepted");
	};
	reject(DM, json::array());
	reject(DM, {{"cmd", "status"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"type", "test_clear"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"ch", "B"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"uface", "https://example.invalid/a.png"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"emoji_img_url", "//example.invalid/a.png"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"uname", "<img>"}});
	reject(DM, {{"cmd", "DM"}, {"msg", "test"}, {"isAnchor", 1}});
	reject(DM, {{"cmd", "GIFT"}, {"gift", {{"name", "apple"}, {"num", -1}}}});
	reject(DM, {{"cmd", "GIFT"}, {"gift", {{"name", "apple"}, {"url", "unused"}}}});
	reject(DM, {{"cmd", "SUPER_CHAT_DEL"}, {"sc", {{"msg_ids", {"ok", 5}}}}});
	reject(DM, {{"cmd", "GUARD"}, {"guard_level", 4}});
	reject(CAP, {{"text", " "}});
	reject(CAP, {{"text", std::string(2049, 'a')}});
	reject(CAP, {{"text", "test"}, {"phase", "other"}});
	reject(CAP, {{"text", "test"}, {"seq", 1.5}});
	reject(CAP, {{"text", "test"}, {"test", false}});
	reject(CAP, {{"text", "test"}, {"provider", {{"id", "fake"}}}});
	reject(CAP, {{"text", "HTTPS://example.invalid"}});
	check(a.take().empty() && b.take().empty() && all.take().empty(), "invalid input published nothing");
}

static void run_tests()
{
	custom_payloads();
	Inbox all(""), a("A"), b("B");
	struct Shutdown {
		~Shutdown() { test_feed_shutdown(); }
	} shutdown;
	check(!test_feed_running(DM) && !test_feed_running(CAP), "tests start disabled");

	test_feed_shot(DM, "A");
	test_feed_set(DM, false, "A");
	auto shots = a.take();
	check(shots.size() == 2 && shots[0].at("type") == "danmaku" &&
		      cleared(shots[1], "danmaku", "A") && b.take().empty(),
	      "targeted one-shot and clear are isolated");
	test_feed_shot(CAP);
	test_feed_set(CAP, false);
	auto global = a.take();
	check(global == b.take() && global.size() == 2 && !global[0].contains("ch") &&
		      global[0].at("data").at("phase") == "final" && cleared(global[1], "caption", ""),
	      "untargeted caption and clear reach both pages");

	check(test_feed_set(DM, true, "A"), "start danmaku");
	auto first = a.await_event("danmaku");
	check(first.at("provider").at("id") == "test-main" && first.at("ch") == "A",
	      "first simulated room on A");
	a.take();
	test_feed_custom(DM, "B", {{"cmd", "DM"}, {"msg", "targeted preview"}});
	test_feed_clear(DM, "B");
	const auto preview = b.take();
	check(test_feed_running(DM) && preview.size() == 2 && cleared(preview.back(), "danmaku", "B"),
	      "clearing a custom preview does not stop or redirect the other stream");
	test_feed_set(DM, true, "A"); // must not reset the room cycle
	test_feed_set(CAP, true, "B");
	auto before = b.await_event("caption");
	check(before.at("data").at("phase") == "partial", "first caption is partial");
	test_feed_set(CAP, true, "A");
	auto after = a.await_event("caption");
	check(after.at("ch") == "A" && after.at("data").at("phase") == "partial" &&
		      after.at("data").at("seq").get<int>() > before.at("data").at("seq").get<int>(),
	      "retargeting starts a new sentence");
	auto old = b.take();
	check(!old.empty() && cleared(old.back(), "caption", "B"), "old caption target cleared");
	check(!test_feed_set(CAP, false) && test_feed_running(DM), "stop only caption");
	auto state = json::parse(test_feed_state());
	check(state.at("caption").at("on") == false && state.at("danmaku").at("on") == true &&
		      state.at("danmaku").at("ch") == "A", "state snapshot after stopping caption");
	auto second = a.await_event("danmaku");
	check(second.at("provider").at("id") == "test-guest" &&
		      second.at("provider").at("name") != first.at("provider").at("name"),
	      "continuous danmaku rotates between providers");
	bool caption_cleared = false;
	for (const auto &e : a.take()) {
		check(!caption_cleared || e.at("type") != "caption", "late partial after stop");
		if (e.at("type") == "test_clear") {
			check(!caption_cleared && cleared(e, "caption", "A"), "clear only the active caption scope");
			caption_cleared = true;
		}
	}
	check(caption_cleared && b.take().empty(), "no further traffic on B");

	test_feed_set(DM, true, "B");
	auto moved = b.await_event("danmaku");
	auto old_dm = a.take();
	check(old_dm.size() == 1 && cleared(old_dm[0], "danmaku", "A") &&
		      moved.at("provider").at("id") == "test-main", "room cycle restarts on B only");
	test_feed_set(DM, false);
	auto stopped = b.take();
	check(!stopped.empty() && cleared(stopped.back(), "danmaku", "B"), "stop clears former DM channel");

	test_feed_set(CAP, true, "A");
	a.await_event("caption");
	test_feed_shutdown();
	auto last = a.take();
	check(!last.empty() && cleared(last.back(), "caption", "A"), "shutdown clears active partial");
	test_feed_shot(DM);
	test_feed_custom(CAP, "", {{"text", "late"}});
	test_feed_clear(DM);
	check(!test_feed_set(DM, true) && a.take().empty() && b.take().empty(), "shutdown rejects new sends");
	const auto observed = all.take();
	check(observed.size() >= 4 && observed[0] == shots[0] && observed[1] == shots[1] &&
		      observed[2] == global[0] && observed[3] == global[1], "unscoped listener receives both scopes");
	for (const auto &e : observed)
		check(e.at("v") == 1 && e.at("test") == true && e.at("data").is_object(),
		      "every synthetic event and clear carries the test marker");
}

int main()
{
	try {
		auto task = std::async(std::launch::async, run_tests);
		if (task.wait_for(10s) != std::future_status::ready) {
			std::cerr << "FAIL: test feed did not finish within 10 seconds" << std::endl;
			std::_Exit(1);
		}
		task.get();
		std::cout << "PASS: custom payloads, synthetic feeds, routing, room rotation, retarget, clear and shutdown\n";
		return 0;
	} catch (const std::exception &error) {
		std::cerr << "FAIL: " << error.what() << '\n';
		return 1;
	}
}
