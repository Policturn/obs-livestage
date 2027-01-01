/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Local livestream interaction journal. */
#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace livestage {

/* Lifecycle: start configures the root, enable opens a fresh session.
 * Disable and stop drain queued writes and close both files. */
void journal_start(const std::string &directory);
void journal_stop();
void journal_enable(bool enabled);

/* OBS frontend supplies recording transitions even while journaling is off.
 * Repeated notifications are harmless. A changed filename starts a segment. */
void journal_recording(bool active, bool paused, const std::string &file);

nlohmann::json journal_status();
nlohmann::json journal_recent(int limit); /* oldest first, latest 200 at most */
bool journal_mark(const std::string &note); /* true = accepted into the write queue */

} // namespace livestage
