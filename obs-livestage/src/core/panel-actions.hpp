/* Livestage - GPL-2.0. Private OBS companion commands. */
#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>

namespace livestage {

/* Only the OBS UI thread may dispatch these operations, from the child pipe.
 * Never expose this dispatcher to HTML, HTTP clients or the Agent API.
 * snapshot returns rooms, templates, journal, speech, tests, server and streaming.
 * tests.set, journal.{set,mark,open}, templates.{import,remove},
 * rooms.{save,remove,reconnect} and speech.save return the updated snapshot.
 * audio.list returns source labels on demand. Lists may set truncated=true.
 * Failures throw std::runtime_error with a user-facing, non-sensitive message. */
nlohmann::json panel_action(const std::string &op, const nlohmann::json &args);

} // namespace livestage
