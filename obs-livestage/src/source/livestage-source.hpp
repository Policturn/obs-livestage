/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). OBS source type: one source = one HTML template view.
 * A source binds a template and zero or more named rooms to a page channel.
 * The private browser child renders it. Credentials and providers live in core.
 */
#pragma once

namespace livestage {

/* Register the source type (call once during obs_module_load). */
void register_livestage_source();

} // namespace livestage
