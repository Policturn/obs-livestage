/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "config.hpp"

#include "livestage-core.hpp"

#include <windows.h>

#include <filesystem>
#include <functional>

namespace livestage {

Config &Config::get()
{
	static Config instance;
	return instance;
}

void Config::load()
{
	std::lock_guard<std::mutex> lock(mtx);

	char *path = obs_module_get_config_path(obs_get_module("obs-livestage"), "settings.json");
	if (!path)
		return;

	obs_data_t *data = obs_data_create_from_json_file(path);
	bfree(path);
	if (!data)
		return;

	settings.server_port = (uint16_t)obs_data_get_int(data, "server_port");
	if (settings.server_port == 0)
		settings.server_port = 17321;

	settings.template_dirs.clear();
	obs_data_array_t *arr = obs_data_get_array(data, "template_dirs");
	if (arr) {
		size_t n = obs_data_array_count(arr);
		for (size_t i = 0; i < n; ++i) {
			obs_data_t *item = obs_data_array_item(arr, i);
			const char *dir = obs_data_get_string(item, "dir");
			if (dir && *dir)
				settings.template_dirs.emplace_back(dir);
			obs_data_release(item);
		}
		obs_data_array_release(arr);
	}

	obs_data_release(data);
}

void Config::save()
{
	std::lock_guard<std::mutex> lock(mtx);

	char *path = obs_module_get_config_path(obs_get_module("obs-livestage"), "settings.json");
	if (!path)
		return;

	/* ensure parent dir exists (obs will not create it for us). The path can be
	 * relative with forward slashes (portable installs) and can hold non-ASCII. */
	{
		std::error_code ec;
		std::filesystem::path parent = u8path(path).parent_path();
		if (!parent.empty())
			std::filesystem::create_directories(parent, ec);
	}

	obs_data_t *data = obs_data_create();
	obs_data_set_default_int(data, "server_port", 17321);
	obs_data_set_int(data, "server_port", settings.server_port);

	obs_data_array_t *arr = obs_data_array_create();
	for (auto &dir : settings.template_dirs) {
		obs_data_t *item = obs_data_create();
		obs_data_set_string(item, "dir", dir.c_str());
		obs_data_array_push_back(arr, item);
		obs_data_release(item);
	}
	obs_data_set_array(data, "template_dirs", arr);
	obs_data_array_release(arr);

	obs_data_save_json_safe(data, path, "tmp", "bak");
	bfree(path);
	obs_data_release(data);
}

void Config::update(const std::function<void(Settings &)> &fn)
{
	{
		std::lock_guard<std::mutex> lock(mtx);
		fn(settings);
	}
	save();
}

} // namespace livestage
