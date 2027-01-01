/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Local PCM framing and pause detection. No OBS or I/O. */
#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace livestage {

/* The resampler and asr-bridge both use mono signed 16-bit samples. */
struct CaptionPcm {
	static constexpr size_t SAMPLE_RATE = 16000;
	static constexpr size_t BYTES_PER_MS = SAMPLE_RATE * sizeof(int16_t) / 1000;
	static constexpr size_t FRAME_BYTES = 100 * BYTES_PER_MS;
	using Bytes = std::vector<uint8_t>;
};

/* The audio callback pushes PCM, the worker pops frames. Access is serialized
 * by tap_mtx. A mute is a cancellation, never a normal end of speech. */
class CaptionFrames : public CaptionPcm {
public:
	bool muted() const { return muted_; }
	uint64_t epoch() const { return epoch_; }
	bool accepts(uint64_t epoch) const { return !muted_ && epoch == epoch_; }

	/* Even a mute/unmute pair between worker ticks invalidates all previous
	 * frames, in-progress speech and replies already on the way back. */
	bool set_muted(bool muted)
	{
		if (muted == muted_)
			return false;
		muted_ = muted;
		++epoch_;
		reset();
		return true;
	}

	void append(const uint8_t *data, size_t size)
	{
		if (muted_)
			return;
		while (size) {
			size_t take = FRAME_BYTES - partial.size();
			if (take > size)
				take = size;
			partial.insert(partial.end(), data, data + take);
			data += take;
			size -= take;
			if (partial.size() == FRAME_BYTES)
				enqueue();
		}
	}

	bool pop(Bytes &frame)
	{
		if (ready.empty())
			return false;
		frame = std::move(ready.front());
		ready.pop_front();
		return true;
	}

	void reset()
	{
		ready.clear();
		partial.clear();
	}

private:
	void enqueue()
	{
		if (ready.size() >= 100) { /* up to 10 seconds of backlog */
			ready.clear();
			ready.emplace_back(); /* never stitch across a dropped interval */
		}
		ready.emplace_back();
		ready.back().swap(partial);
	}

	bool muted_ = false;
	uint64_t epoch_ = 0;
	Bytes partial;
	std::deque<Bytes> ready;
};

class CaptionSegmenter : public CaptionPcm {
public:
	enum class Action { Begin, Audio, Stop, Discard };

	void reset()
	{
		preroll.clear();
		sent = voiced = quiet = 0;
	}

	/* One call per frame. Pre-roll and silence count toward the upload size
	 * limit, but not toward the minimum viable speech duration. */
	template<typename Sink> void push(const Bytes &frame, int threshold, Sink &&send)
	{
		if (frame.empty()) {
			if (sent)
				finish(send);
			else
				reset();
			return;
		}

		const bool speech = threshold <= 0 || rms(frame) >= threshold;
		if (!sent) {
			if (!speech) {
				preroll.insert(preroll.end(), frame.begin(), frame.end());
				if (preroll.size() > PREROLL)
					preroll.erase(preroll.begin(), preroll.end() - PREROLL);
				return;
			}
			send(Action::Begin, nullptr, 0);
			if (!preroll.empty()) {
				send(Action::Audio, preroll.data(), preroll.size());
				sent = preroll.size();
				preroll.clear();
			}
		}

		send(Action::Audio, frame.data(), frame.size());
		sent += frame.size();
		if (speech) {
			voiced += frame.size();
			quiet = 0;
		} else {
			quiet += frame.size();
		}
		if (sent >= LIMIT || quiet >= TAIL)
			finish(send); /* wait for speech before starting another segment */
	}

private:
	static constexpr size_t PREROLL = 300 * BYTES_PER_MS;
	static constexpr size_t TAIL = 500 * BYTES_PER_MS;
	static constexpr size_t MIN_VOICE = 400 * BYTES_PER_MS;
	static constexpr size_t LIMIT = 10000 * BYTES_PER_MS;

	static double rms(const Bytes &frame)
	{
		int64_t sum = 0;
		const size_t count = frame.size() / sizeof(int16_t);
		for (size_t i = 0; i < count; ++i) {
			int16_t v;
			std::memcpy(&v, frame.data() + i * sizeof(v), sizeof(v));
			sum += static_cast<int64_t>(v) * v;
		}
		return count ? std::sqrt(static_cast<double>(sum) / static_cast<double>(count)) : 0;
	}

	template<typename Sink> void finish(Sink &send)
	{
		send(voiced >= MIN_VOICE ? Action::Stop : Action::Discard, nullptr, 0);
		reset();
	}

	Bytes preroll;
	size_t sent = 0, voiced = 0, quiet = 0;
};

} // namespace livestage
