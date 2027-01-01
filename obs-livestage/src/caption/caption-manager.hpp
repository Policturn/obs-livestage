/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Caption producer: taps an OBS audio source,
 * resamples to 16k/s16/mono, cuts it into utterances and hands each to the
 * node bridge, which transcribes it with DeepSeek's speech-to-text.
 * Captions are finals only: a whole utterance goes up at once, so the text
 * arrives after a pause, never while it is still being spoken.
 */
#pragma once

#include <string>
#include <vector>

namespace livestage {

struct DiagLine;
/* Apply new settings; (re)starts or stops the pipeline as needed.
 * Empty api key or empty source name stops captioning. owner identifies
 * global settings or a legacy scene for the self-check. */
void caption_apply_settings(std::string api_key, std::string source_name, int vad_threshold = 300,
			    std::string owner = {});

/* Stop everything (module unload). */
void caption_shutdown();

/* Bridge text dispatcher hook (role "asr:<session>"). */
void caption_on_bridge_text(const std::string &role, const std::string &text);

/* Called whenever a bridge process (re)announces its role. */
void caption_on_bridge_attached(const std::string &role);

/* Fresh caption seq from the one counter every caption producer shares. */
int caption_seq_next();

/* The caption steps of the chain self-check. Register with diag_add_provider. */
void caption_diag(std::vector<DiagLine> &lines);

} // namespace livestage
