/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). The bus's "status" events:
 *   {danmaku, caption, danmaku_error?, caption_error?, danmaku_feeds?}
 * `danmaku_feeds` has one entry per active input
 * {ch, name, state, error?, anchor?}. Its ch is the provider id.
 */
#pragma once

#include <string>

namespace livestage {

/* Caption side: idle | listening | muted | transcribing | error. */
void livestage_publish_status(const char *caption_state, const char *caption_error = nullptr);

/* Session names identify a running bridge, not the public room or the
 * destination page. Retired sessions are ignored. */
void livestage_set_feed_state(const std::string &session, const char *state,
			      const char *error = nullptr, const char *anchor = nullptr,
			      const std::string &remote_room = {});

} // namespace livestage
