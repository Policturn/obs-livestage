/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Global settings under plugin_config/obs-livestage/.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace livestage {

/* Only the stable id belongs in a source. The link and speech key are
 * plaintext in memory only. Do not expose them in diagnostics or events. */
struct RoomConfig {
	std::string id;
	std::string name;
	std::string link;
};

struct SpeechConfig {
	bool enabled = false;
	std::string key;
	std::string source;
	int threshold = 300;
	bool configured = false; /* explicit choice, including disabling legacy speech */
	bool shared_key = false; /* Explicit opt-in to the reader's current-user DPAPI file. */
};

bool shared_key_present();
bool read_shared_key(std::string &secret);

struct Settings {
	uint16_t server_port = 17321;
	std::vector<std::string> template_dirs;
	std::vector<RoomConfig> rooms;
	SpeechConfig speech;
	std::map<std::string, bool> control{{"enabled", false}, {"edit", false}, {"templates", false},
					   {"sources", false}, {"tests", false}, {"live_lock", true},
					   {"auto_record", false}};
};

class Config {
public:
	static Config &get();

	/* A failed load keeps the last snapshot and blocks writes until recovery. */
	bool load();
	bool writable() const;
	Settings snapshot() const;
	/* HTTP requests only need these and should not copy all credentials. */
	uint16_t server_port() const;
	std::map<std::string, bool> control_flags() const;
	std::vector<std::string> template_dirs() const;

	/* The callback edits a copy. Only a successful atomic save publishes it. */
	bool update(const std::function<void(Settings &)> &fn);

private:
	Config() = default;
	mutable std::mutex mtx;
	std::mutex writer;
	Settings settings;
	bool ready = false;
	std::string revision; /* protected by writer, empty when no file exists */
};

} // namespace livestage
