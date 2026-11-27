/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). OBS source type: one source = one HTML template view.
 * Hosts a private browser-source child that renders the template page served
 * by the local server. Source properties carry all per-instance settings:
 * width/height, danmaku link, ASR API key, template directory.
 */
#pragma once

#include <string>

namespace livestage {

/* Register the source type (call once during obs_module_load). */
void register_livestage_source();

} // namespace livestage
