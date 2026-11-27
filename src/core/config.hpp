/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Persistent plugin settings (obs_data JSON file
 * under plugin_config/obs-livestage/).
 */
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

extern "C" {
#include <obs.h>
}

namespace livestage {

/* All settings, mirroring the JSON file. Only things that are no source's
 * business live here: the danmaku link and the ASR key stay in the settings of
 * the source they belong to and are never written to disk by the plugin. */
struct Settings {
	uint16_t server_port = 17321;
	std::vector<std::string> template_dirs; /* user-added template folders */
};

class Config {
public:
	static Config &get();

	void load();
	void save();

	Settings settings;

	void update(const std::function<void(Settings &)> &fn); /* update + save */

private:
	Config() = default;
	std::mutex mtx;
};

} // namespace livestage
