/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Node helper-process launcher shared by bridges, and
 * the look-up of node.exe itself: where it is, how old it is, whether the
 * bridges can run on it.
 */
#pragma once

#include <string>
#include <vector>

namespace livestage {

/* A running bridge process. Holds the process handle, so liveness and
 * termination always refer to this exact process: Windows reuses process ids,
 * and a bare id can end up pointing at an unrelated program. Null = none. */
using BridgeHandle = void *;

/* node.exe as the plugin found it. Nothing here is a secret. */
struct NodeInfo {
	std::string exe;     /* UTF-8 path; empty when node.exe was not found */
	std::string version; /* "v24.12.0"; empty when node did not answer */
	bool too_old = false; /* it answered, but below what the bridges need */
	std::string problem; /* why the bridges cannot run; empty when they can */
	std::string hint;    /* what to do about `problem` */
	bool usable() const { return !exe.empty() && !too_old; }
};

/* Lowest Node version the bridges run on (they use Node's built-in WebSocket). */
int node_min_major();

/* Looks node.exe up (PATH, then the usual install folders) and asks it for its
 * version. The answer is kept; `recheck` asks again, at most every two seconds.
 * While there is a problem it is re-checked on its own every 15 seconds, so a
 * Node installed into its default folder is picked up without restarting OBS. */
NodeInfo node_info(bool recheck);

/* Spawn node.exe with "<data>\bridge\<script>.mjs". config_json is handed to
 * the bridge on its stdin, followed by EOF: it carries everything the bridge
 * needs (ws url, token, role, link or api key), so none of it ever shows up
 * on a command line. Whatever the script prints is kept in bridge_output().
 * Returns null when node.exe cannot be used or the process cannot start. */
BridgeHandle spawn_bridge(const std::string &script_name, const std::string &config_json);

/* True while the process is alive. */
bool bridge_alive(BridgeHandle bridge);

/* Terminate the process and wait (up to 3s) for it. Closes the handle, so
 * the caller must drop it. */
void kill_bridge(BridgeHandle bridge);

/* The process exited on its own: let go of the handle. */
void bridge_release(BridgeHandle bridge);

/* The last lines the most recent process running this script printed, oldest
 * first. This is where a bridge that died on start-up says why. */
std::vector<std::string> bridge_output(const std::string &script_name, size_t max_lines);

/* Call once every bridge has been stopped, before the module is unloaded:
 * waits for the threads that read bridge output to reach EOF. */
void process_shutdown();

/* Secret every bridge presents when it registers on /bridge. Fresh for each
 * plugin run, so a web page cannot impersonate a bridge. */
const std::string &bridge_token();

} // namespace livestage
