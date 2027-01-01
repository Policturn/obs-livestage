/* Livestage - GPL-2.0. The dock owns permission changes. Browser pages are never agents. */
#pragma once
#include "journal.hpp"
#include <nlohmann/json.hpp>
#include <string>

namespace livestage {
void control_start();
void control_stop();
nlohmann::json control_state();
void control_update(const nlohmann::json &patch);
void control_record(bool enabled);
bool control_authorized(const std::string &header);
bool control_enabled();
bool control_legacy_tests();
bool control_private_path(const std::string &path);
std::string control_request(const std::string &auth, const std::string &action, const std::string &body);
void control_page_report(const std::string &channel, const std::string &payload);
void control_page_closed(const std::string &channel);
} // namespace livestage
