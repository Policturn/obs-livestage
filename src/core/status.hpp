/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). The bus's "status" events:
 *   {danmaku, caption, danmaku_error?, caption_error?, danmaku_feeds?}
 * `danmaku` rolls up every link; `danmaku_feeds` has one line per link
 * {ch, name, state, error?, anchor?}.
 */
#pragma once

#include <string>

namespace livestage {

/* Caption side: idle | listening | transcribing | error. */
void livestage_publish_status(const char *caption_state, const char *caption_error = nullptr);

/* Danmaku side, per link. channel is the source's page channel; name is
 * what to call it in the UI (the OBS source name). */
void livestage_set_feed_state(const std::string &channel, const char *state,
			      const char *error = nullptr, const char *anchor = nullptr);
void livestage_name_channel(const std::string &channel, const std::string &name);
/* The source is gone: drop its line. */
void livestage_forget_channel(const std::string &channel);

/* What the status holds for one danmaku feed. For the chain self-check. */
struct FeedStatusView {
	std::string state;
	std::string error;
	std::string anchor;
};
/* False when nothing was ever reported for this channel. */
bool livestage_feed_status(const std::string &channel, FeedStatusView &out);

/* The OBS source name registered for a channel; empty when there is none. */
std::string livestage_channel_name(const std::string &channel);
/* How many Livestage sources exist right now. */
size_t livestage_channel_count();

} // namespace livestage
