/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Node helper-process launcher shared by bridges.
 */
#pragma once

#include <string>

namespace livestage {

/* A running bridge process. Holds the process handle, so liveness and
 * termination always refer to this exact process: Windows reuses process ids,
 * and a bare id can end up pointing at an unrelated program. Null = none. */
using BridgeHandle = void *;

/* Spawn node.exe with "<data>\bridge\<script>.mjs". config_json is handed to
 * the bridge on its stdin, followed by EOF: it carries everything the bridge
 * needs (ws url, token, role, link or api key), so none of it ever shows up
 * on a command line. Returns null on failure (for instance when node.exe is
 * not on PATH). */
BridgeHandle spawn_bridge(const std::string &script_name, const std::string &config_json);

/* True while the process is alive. */
bool bridge_alive(BridgeHandle bridge);

/* Terminate the process and wait (up to 3s) for it. Closes the handle, so
 * the caller must drop it. */
void kill_bridge(BridgeHandle bridge);

/* The process exited on its own: let go of the handle. */
void bridge_release(BridgeHandle bridge);

/* Secret every bridge presents when it registers on /bridge. Fresh for each
 * plugin run, so a web page cannot impersonate a bridge. */
const std::string &bridge_token();

} // namespace livestage
