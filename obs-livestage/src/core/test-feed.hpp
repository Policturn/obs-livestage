/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Synthetic bus traffic for checking templates and
 * skins without a live room: a random danmaku every couple of seconds, and a
 * caption track that grows partial by partial before each final.
 * All synthetic events are marked with test:true on the envelope.
 */
#pragma once

#include <nlohmann/json_fwd.hpp>

#include <string>

namespace livestage {

enum class TestFeed { Danmaku, Caption };

/* channel: aim the events at the page of one source only (it subscribes with
 * /events?ch=<channel>). Empty sends them to every page. */
void test_feed_shot(TestFeed kind, const std::string &channel = {});

/* One custom SDK payload. The caller validates the destination; the feed
 * validates the content and owns the envelope, provider and caption sequence.
 * Invalid input throws std::invalid_argument without echoing user data. */
void test_feed_custom(TestFeed kind, const std::string &channel, const nlohmann::json &data);

/* Clear simulated content on this channel without changing either switch. */
void test_feed_clear(TestFeed kind, const std::string &channel = {});

/* Start / stop a continuous test stream; returns whether it is running.
 * Danmaku alternates between two mock providers without opening any link.
 * Stop or re-target emits test_clear with {kind:"danmaku"|"caption"} on
 * the previous channel. A stop without a stream clears shots on channel. */
bool test_feed_set(TestFeed kind, bool on, const std::string &channel = {});
bool test_feed_running(TestFeed kind);

/* Both streams right now, as JSON: {"danmaku":{"on":..,"ch":..},"caption":{…}} */
std::string test_feed_state();

/* Stop both streams and join the worker (plugin shutdown). */
void test_feed_shutdown();

} // namespace livestage
