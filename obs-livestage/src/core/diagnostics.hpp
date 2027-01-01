/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Chain self-check: every part of the plugin reports
 * whether its step works, what it knows right now, and what to do when it
 * does not. The dock shows it, /api/diag returns it as text.
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace livestage {

enum class DiagState {
	Ok,   /* this step works */
	Info, /* nothing to judge, just a fact worth knowing */
	Warn, /* not there yet, or cannot tell */
	Fail, /* broken: nothing further down the chain can work */
};

struct DiagLine {
	std::string name;  /* the step */
	DiagState state = DiagState::Info;
	std::string detail; /* what is known right now. Never a secret: no key, no link */
	std::string hint;   /* what to do when this step is not ok */
	int depth = 0;      /* 0 = a step of the chain, 1 = belongs to the line above */
};

/* A part of the plugin appends its lines, as one complete block. */
using DiagProvider = std::function<void(std::vector<DiagLine> &)>;

/* Parts are asked in order of `group` and, within a group, in the order they
 * registered, so the report reads top to bottom along the chain:
 *   0 = plugin, local server, Node.js   1 = one block per source   2 = captions.
 * Re-registering an owner replaces its provider. */
void diag_add_provider(const void *owner, DiagProvider fn, int group = 1);
void diag_remove_provider(const void *owner);

/* Every line, right now. Cheap enough to call from the dock every couple of
 * seconds: nothing is waited for. To ask node.exe for its version again, call
 * node_info(true) first. */
std::vector<DiagLine> diag_collect();

/* The lines as plain text, for the clipboard and for /api/diag. */
std::string diag_text(const std::vector<DiagLine> &lines);

/* Advice for an error message reported by a bridge. Empty when nothing fits. */
std::string diag_hint_for_error(const std::string &error);

} // namespace livestage
