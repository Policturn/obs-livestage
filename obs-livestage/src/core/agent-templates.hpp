/* Livestage - GPL-2.0. Template commands, serialized by the UI dispatcher. */
#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>

namespace livestage {

/* managed_root is supplied by the plugin, never taken from request arguments.
 * Throws std::invalid_argument with a user-facing message, never a local path. */
nlohmann::json agent_templates(const std::string &action, const nlohmann::json &args,
			       const std::string &managed_root);

} // namespace livestage
