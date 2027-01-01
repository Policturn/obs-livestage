/* Livestage - GPL-2.0. Exercise the real provider registry, config and bus.
 * The only producers in this executable are in-memory fakes. Never link
 * OBS, a process launcher, the production bridges or the network service. */
#ifndef LIVESTAGE_CONFIG_TEST
#error This test requires an isolated config.cpp build.
#endif

#include "../../src/core/bus.hpp"
#include "../../src/core/config.hpp"
#include "../../src/core/diagnostics.hpp"
#include "../../src/core/livestage-core.hpp"
#include "../../src/core/providers.hpp"
#include "../../src/core/status.hpp"
#include "../../src/caption/caption-manager.hpp"
#include "../../src/danmaku/danmaku-manager.hpp"

#include <nlohmann/json.hpp>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <map>
#include <mutex>
#include <utility>

using namespace std::chrono_literals;
using json = nlohmann::json;

namespace {
struct Failure {
	int line;
};

#define CHECK(expr) do { if (!(expr)) throw Failure{__LINE__}; } while (false)

/* Probe fields are only accessed under this mutex. Wait for the real
 * reconciliation worker to publish a complete set, without guessing delays. */
struct Probe {
	std::mutex mutex;
	std::condition_variable changed;
	std::map<std::string, std::string> sessions; /* fake link -> running session */
	std::string key, audio;
	int threshold = 300;
	bool duplicate = false, used_legacy_key = false;
} probe;

const std::string fake_key = "fixture-global-only";
QString config_path;
const std::string sample = R"({"cmd":"DM","uname":"小满","msg":"晚上好"})";

std::string link(const std::string &tag)
{
	return "https://room.invalid/test?Code=mock&Mid=100&Timestamp=1&CodeSign=fixture-" + tag;
}

auto sessions(std::initializer_list<std::string> expected)
{
	std::unique_lock<std::mutex> lock(probe.mutex);
	CHECK(probe.changed.wait_for(lock, 3s, [&] {
		if (probe.sessions.size() != expected.size())
			return false;
		for (const auto &url : expected)
			if (!probe.sessions.count(url))
				return false;
		return true;
	}));
	CHECK(!probe.duplicate);
	return probe.sessions;
}

void speech(bool enabled)
{
	std::unique_lock<std::mutex> lock(probe.mutex);
	CHECK(probe.changed.wait_for(lock, 3s, [&] {
		return enabled ? probe.key == fake_key && probe.audio == "全局麦克风" && probe.threshold == 0
			       : probe.key.empty() && probe.audio.empty();
	}));
	CHECK(!probe.used_legacy_key);
}
} // namespace

namespace livestage {
/* Only present when config.cpp was compiled with LIVESTAGE_CONFIG_TEST. */
QString use_test_directory(const QTemporaryDir &dir);

DanmakuFeed::DanmakuFeed(std::string channel) : channel_(std::move(channel)) {}

void DanmakuFeed::set_link(std::string url)
{
	std::lock_guard<std::mutex> lock(probe.mutex);
	link_ = std::move(url);
	if (!probe.sessions.emplace(link_, channel_).second)
		probe.duplicate = true;
	probe.changed.notify_all();
}

DanmakuFeed::~DanmakuFeed()
{
	std::lock_guard<std::mutex> lock(probe.mutex);
	probe.sessions.erase(link_);
	probe.changed.notify_all();
}

void caption_apply_settings(std::string key, std::string audio, int threshold, std::string)
{
	std::lock_guard<std::mutex> lock(probe.mutex);
	if (!key.empty() && key != fake_key)
		probe.used_legacy_key = true;
	probe.key = std::move(key);
	probe.audio = std::move(audio);
	probe.threshold = threshold;
	probe.changed.notify_all();
}

void refresh_livestage_sources(bool) {}
std::string link_options(const std::string &url)
{
	return url == link("a") ? "A" : url == link("b") ? "B" : "";
}
} // namespace livestage

namespace {
using namespace livestage;

SourceBinding page(const std::string &ch, std::vector<std::string> ids = {})
{
	SourceBinding p;
	p.channel = p.name = ch;
	p.room_ids = std::move(ids);
	p.template_id = "any-html";
	return p;
}

struct Page {
	std::vector<json> events;
	std::unique_ptr<BusSubscription> sub;
	explicit Page(const std::string &channel)
	{
		sub = bus().subscribe([this](const std::string &text) {
			const auto e = json::parse(text);
			if (e.at("type") == "danmaku")
				events.push_back(e);
		}, channel);
	}
};

void rooms()
{
	std::string error;
	CHECK(!save_room({}, "测试", "invalid", error));
	CHECK(save_room({}, "主台", link("a"), error));
	CHECK(save_room({}, "嘉宾", link("b"), error));
	CHECK(!save_room({}, "重复地址", link("a"), error));
	CHECK(!save_room({}, "主台", link("other"), error));
	const auto catalog = room_catalog();
	CHECK(catalog.size() == 2 && !catalog[0].users && !catalog[1].users);
	const auto a = catalog[0].id, b = catalog[1].id;
	CHECK(a != b && !a.empty() && !b.empty());
	Page mix("mix"), left("left"), right("right"), empty("empty"), all("");
	bind_source(page("mix", {a, b, a}));
	bind_source(page("left", {a}));
	bind_source(page("right", {b}));
	bind_source(page("empty"));
	const auto running = sessions({link("a"), link("b")});
	const auto sa = running.at(link("a")), sb = running.at(link("b"));
	CHECK(source_count() == 4 && template_usage().at("any-html") == 4);
	CHECK(room_catalog()[0].users == 2 && room_catalog()[1].users == 2);
	CHECK(source_options("mix") == "A" && source_options("empty").empty());
	CHECK(!remove_room(a, error));
	publish_danmaku(sa, sample);
	CHECK(mix.events.empty() && all.events.empty());
	livestage_set_feed_state(sa, "connected", nullptr, nullptr, "101");
	livestage_set_feed_state(sb, "connected", nullptr, nullptr, "102");
	publish_danmaku(sa, sample);
	publish_danmaku(sb, sample);
	CHECK(mix.events.size() == 2 && all.events.size() == 2 && empty.events.empty());
	CHECK(left.events.size() == 1 && right.events.size() == 1);
	CHECK(mix.events.at(0).at("provider").at("id") == a && mix.events.at(1).at("provider").at("id") == b);
	CHECK(mix.events.at(0).at("ch") == "mix" && mix.events.at(1).at("data") == json::parse(sample));
	CHECK(bus().status_snapshot().find("CodeSign") == std::string::npos);

	const auto rev = source_revision("left");
	CHECK(save_room(a, "主舞台", {}, error));
	CHECK(source_revision("left") != rev);
	publish_danmaku(sa, sample);
	CHECK(left.events.back().at("provider").at("name") == "主舞台");

	/* Two signed links resolve to the same upstream room. The mixed page
	 * must see it once, while either isolated page still gets its own copy. */
	livestage_set_feed_state(sb, "connected", nullptr, nullptr, "101");
	all.events.clear();
	mix.events.clear();
	left.events.clear();
	right.events.clear();
	publish_danmaku(sa, sample);
	publish_danmaku(sb, sample);
	CHECK(mix.events.size() == 1 && left.events.size() == 1 && right.events.size() == 1);
	CHECK(all.events.size() == 1);
	const bool primary_a = mix.events[0].at("provider").at("id") == a;
	livestage_set_feed_state(primary_a ? sa : sb, "disconnected");
	publish_danmaku(sa, sample);
	publish_danmaku(sb, sample);
	CHECK(mix.events.size() == 2 && mix.events.back().at("provider").at("id") == (primary_a ? b : a));
	CHECK(all.events.size() == 2);
	CHECK(mix.events.at(0).at("provider").at("roomId") == "101" &&
	      mix.events.at(1).at("provider").at("roomId") == "101");

	CHECK(save_room(a, "主舞台", link("new"), error));
	const auto changed = sessions({link("new"), link("b")});
	const auto next = changed.at(link("new"));
	CHECK(next != sa && changed.at(link("b")) == sb);
	left.events.clear();
	livestage_set_feed_state(sa, "connected", nullptr, nullptr, "999");
	publish_danmaku(sa, sample);
	CHECK(left.events.empty());
	livestage_set_feed_state(next, "connected", nullptr, nullptr, "999");
	bind_source(page("mix", {b}));
	CHECK(source_options("mix") == "B");
	mix.events.clear();
	publish_danmaku(next, sample);
	CHECK(left.events.size() == 1 && mix.events.empty());
	unbind_source("left");
	CHECK(sessions({link("b")}).at(link("b")) == sb);
	CHECK(remove_room(a, error) && !remove_room(b, error));
	unbind_source("right");
	unbind_source("mix");
	unbind_source("empty");
	sessions({});
	CHECK(remove_room(b, error) && room_catalog().empty() && source_count() == 0);
}

void legacy_and_speech()
{
	std::string error;
	auto first = page("first");
	first.legacy_dir = "X:/fixtures/legacy";
	first.legacy_link = link("old");
	first.legacy_key = "legacy-fixture";
	first.legacy_audio = "旧麦克风";
	first.legacy_threshold = 700;
	bind_source(first);
	const auto before = sessions({first.legacy_link});
	const auto view = speech_settings();
	CHECK(!view.configured && !view.enabled && view.has_key && view.source == first.legacy_audio &&
	      view.threshold == 700);
	CHECK(legacy_templates().at(first.template_id) == first.legacy_dir);
	auto second = first;
	second.channel = second.name = "second";
	bind_source(second);
	CHECK(speech_settings().has_key && sessions({first.legacy_link}) == before);
	unbind_source("first");
	CHECK(sessions({first.legacy_link}) == before);
	CHECK(!save_speech(true, {}, false, "旧麦克风", 700, error, view.legacy_version));
	bind_source(first);
	second.legacy_threshold = 500;
	bind_source(second);
	CHECK(!speech_settings().has_key && !speech_settings().enabled);
	std::vector<DiagLine> diag;
	providers_diag(diag);
	const auto text = diag_text(diag);
	CHECK(text.find("冲突") != std::string::npos && text.find(first.legacy_key) == std::string::npos &&
	      text.find("CodeSign") == std::string::npos);
	CHECK(!save_speech(true, {}, false, "全局麦克风", 0, error));
	speech(false);

	/* A global entry that matches an old link reuses one provider. */
	CHECK(save_room({}, "旧房间", first.legacy_link, error));
	const auto saved = room_catalog();
	CHECK(saved.size() == 1 && saved[0].users == 2 && !remove_room(saved[0].id, error));
	bind_source(page("third", {saved[0].id}));
	CHECK(room_catalog()[0].users == 3);
	CHECK(save_speech(true, fake_key, false, "全局麦克风", 0, error));
	speech(true);
	CHECK(speech_settings().configured && speech_settings().enabled && speech_settings().threshold == 0);
	unbind_source("first");
	unbind_source("second");
	unbind_source("third");
	sessions({});
	speech(false);
	CHECK(source_count() == 0 && legacy_templates().empty());
	bind_source(first);
	speech(true);
	CHECK(speech_settings().source == "全局麦克风");
	/* An external write blocks persistence but must never block a local pause. */
	QFile external(config_path);
	CHECK(external.open(QIODevice::Append));
	CHECK(external.write(" ") == 1);
	external.close();
	CHECK(!save_speech(false, {}, false, "全局麦克风", 0, error));
	speech(false);
	CHECK(!speech_settings().enabled && Config::get().snapshot().speech.enabled);
	CHECK(Config::get().load());
	CHECK(save_speech(false, {}, false, "全局麦克风", 0, error));
	speech(false);
	CHECK(speech_settings().has_key && !speech_settings().enabled);
	CHECK(save_speech(false, {}, true, {}, 300, error));
	CHECK(!speech_settings().has_key && speech_settings().configured);
	CHECK(Config::get().load() && !speech_settings().has_key);
	sessions({first.legacy_link}); /* stop with an active room */
}

void run()
{
	providers_start();
	try {
		rooms();
		legacy_and_speech();
	} catch (...) {
		providers_stop();
		throw;
	}
	providers_stop();
	sessions({});
	speech(false);
	CHECK(source_count() == 0);
}
} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	try {
		QTemporaryDir temp(QDir::temp().filePath(QStringLiteral("livestage-providers-XXXXXX")));
		config_path = use_test_directory(temp);
		CHECK(temp.isValid() && config_path.startsWith(temp.path() + '/'));
		CHECK(Config::get().load());
		auto tests = std::async(std::launch::async, run);
		if (tests.wait_for(30s) != std::future_status::ready) {
			std::fprintf(stderr, "FAIL: provider worker timeout\n");
			std::_Exit(1);
		}
		tests.get();
	} catch (const Failure &e) {
		std::fprintf(stderr, "FAIL: provider regression at line %d\n", e.line);
		return 1;
	} catch (...) {
		std::fprintf(stderr, "FAIL: unexpected provider regression error\n");
		return 1;
	}
	std::puts("PASS: shared feeds, room routing and failover, legacy scenes, global speech, shutdown");
	return 0;
}
