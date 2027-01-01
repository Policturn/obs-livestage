/* Livestage - GPL-2.0. Local danmaku reader, owned by the Qt UI thread. */
#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace livestage {

/* UI-thread only. Startup, stream notification and status never launch the reader.
 * Commands and their optional values are UTF-8. Shutdown is idempotent. */
void reader_startup(const std::string &data_root);
void reader_stream_started();
void reader_stream_stopped();
void reader_shutdown();
void reader_command(const std::string &command, const std::string &value = {});
nlohmann::json reader_status();

} // namespace livestage
