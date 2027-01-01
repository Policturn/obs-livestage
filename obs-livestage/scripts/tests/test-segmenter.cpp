/* Isolated C++17 tests. No OBS, audio device, network, or API credentials. */
#include "../../src/caption/segmenter.hpp"

#include <cstdio>
#include <cstdlib>

using namespace livestage;

static unsigned checks;

static void check(bool ok, const char *name)
{
	if (!ok) {
		std::fprintf(stderr, "FAIL %s\n", name);
		std::exit(1);
	}
	++checks;
}

struct Capture {
	using Action = CaptionSegmenter::Action;
	using Bytes = CaptionPcm::Bytes;
	CaptionFrames input;
	CaptionSegmenter gate;
	int threshold = 300;
	bool receiving = false;
	size_t accumulated = 0, cancelled = 0, begins = 0;
	std::vector<size_t> uploads;

	void drain()
	{
		Bytes frame;
		while (input.pop(frame)) {
			gate.push(frame, threshold, [this](Action op, const uint8_t *, size_t size) {
				if (op == Action::Begin) {
					receiving = true;
					++begins;
					accumulated = 0;
				} else if (!receiving) {
					check(false, "received audio or a boundary before start");
				} else if (op == Action::Audio) {
					accumulated += size;
				} else {
					if (op == Action::Discard)
						++cancelled;
					else
						uploads.push_back(accumulated / 32);
					receiving = false;
				}
			});
		}
	}

	void audio(size_t ms, bool speech)
	{
		/* Small discontiguous chunks like the output of a resampler. */
		const Bytes data(32 * ms, speech ? 0x11 : 0);
		size_t p = 0;
		while (p < data.size()) {
			size_t n = data.size() - p;
			if (n > 702)
				n = 702;
			input.append(data.data() + p, n);
			p += n;
			drain();
		}
	}

	void set_muted(bool muted)
	{
		if (input.set_muted(muted)) {
			gate.reset();
			receiving = false; /* bridge audio-reset */
			accumulated = 0;
		}
	}
};

int main()
{
	Capture pre;
	pre.audio(2800, false);
	check(pre.begins == 0, "initial silence does not start a segment");
	pre.audio(500, true);
	pre.audio(400, false);
	check(pre.receiving && pre.uploads.empty(), "400ms pause remains inside segment");
	pre.audio(100, false);
	check(!pre.receiving && pre.uploads == std::vector<size_t>{1300}, "300ms pre-roll + 500ms speech + 500ms tail");

	Capture noise;
	noise.audio(500, false);
	noise.audio(100, true);
	noise.audio(500, false);
	check(noise.cancelled == 1 && noise.uploads.empty(), "short spike is cancelled despite pre-roll and tail");
	noise.audio(400, true);
	noise.audio(500, false);
	check(noise.uploads == std::vector<size_t>{900}, "exact 400ms voice is retained");

	Capture hard;
	hard.audio(10000, true);
	hard.audio(1600, false);
	check(hard.uploads == std::vector<size_t>{10000}, "hard cut does not upload a trailing silent segment");
	check(hard.begins == 1 && hard.cancelled == 0, "reopen only on speech");
	hard.audio(6200, true);
	hard.audio(300, false);
	hard.audio(3200, true);
	check(hard.uploads == std::vector<size_t>({10000, 10000}), "pre-roll and internal silence count toward limit");

	Capture mute;
	mute.audio(643, true);
	const auto before = mute.input.epoch();
	mute.set_muted(true);
	mute.set_muted(true);
	mute.audio(900, true);
	check(mute.uploads.empty() && !mute.receiving && mute.begins == 1, "mute cancels instead of flushing");
	check(mute.input.epoch() == before + 1 && !mute.input.accepts(mute.input.epoch()), "mute is idempotent");
	mute.set_muted(false);
	mute.audio(400, true);
	mute.audio(500, false);
	check(mute.uploads == std::vector<size_t>{900}, "post-mute speech starts without the old 43ms partial frame");
	check(!mute.input.accepts(before) && mute.input.accepts(mute.input.epoch()), "late results cannot cross mute");

	CaptionFrames backlog;
	CaptionPcm::Bytes bytes(3 * CaptionPcm::FRAME_BYTES + 56, 0x11);
	backlog.append(bytes.data(), bytes.size());
	const auto old = backlog.epoch();
	backlog.set_muted(true);
	backlog.set_muted(false);
	check(!backlog.accepts(old) && !backlog.pop(bytes), "rapid toggle invalidates all queued frames");

	Capture continuous;
	continuous.threshold = 0;
	continuous.set_muted(true);
	continuous.audio(11000, true);
	check(!continuous.begins, "initial OBS mute blocks continuous mode");
	continuous.set_muted(false);
	continuous.audio(10500, false);
	continuous.set_muted(true);
	check(continuous.uploads == std::vector<size_t>{10000}, "threshold zero drops unfinished speech on mute");

	Capture change;
	change.audio(379, false);
	change.set_muted(true);
	change.set_muted(false);
	change.audio(500, true);
	change.audio(500, false);
	check(change.uploads == std::vector<size_t>{1000}, "mute drops pre-roll and incomplete frames");
	change.audio(600, true);
	change.input.reset();
	change.gate.reset();
	change.audio(600, false);
	check(change.uploads.size() == 1, "reset discards unfinished utterance");

	std::printf("PASS %u segmenter checks\n", checks);
}
