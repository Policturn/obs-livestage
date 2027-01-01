/* Livestage - GPL-2.0. Frontend operations are called on the OBS UI thread. */
#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace livestage {

nlohmann::json agent_sources(const std::string &action, const nlohmann::json &args);
void agent_reload_template(const std::string &template_id);

} // namespace livestage
