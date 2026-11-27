/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Synthetic bus traffic for checking templates and
 * skins without a live room: a random danmaku every couple of seconds, and a
 * caption track that grows partial by partial before each final.
 * Every event has exactly the shape the bridges produce.
 */
#pragma once

#include <string>

namespace livestage {

enum class TestFeed { Danmaku, Caption };

/* channel: aim the events at the page of one source only (it subscribes with
 * /events?ch=<channel>). Empty sends them to every page. */
void test_feed_shot(TestFeed kind, const std::string &channel = {});

/* Start / stop a continuous test stream; returns whether it is running.
 * Turning it on for another channel switches the stream over. */
bool test_feed_set(TestFeed kind, bool on, const std::string &channel = {});
bool test_feed_running(TestFeed kind);

/* Both streams right now, as JSON: {"danmaku":{"on":..,"ch":..},"caption":{…}} */
std::string test_feed_state();

/* Stop both streams and join the worker (plugin shutdown). */
void test_feed_shutdown();

} // namespace livestage
