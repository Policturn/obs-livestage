/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Caption producer via the local node bridge:
 * cuts the resampled OBS audio into utterances (a pause or the length limit
 * ends one), hands each to asr-bridge.mjs over the /bridge WS channel, which
 * uploads it to DeepSeek's speech-to-text and sends the text back.
 */
#include "caption-manager.hpp"

#include "../core/bus.hpp"
#include "../core/diagnostics.hpp"
#include "../core/http-server.hpp"
#include "../core/livestage-core.hpp"
#include "../core/process.hpp"
#include "../core/status.hpp"

#include <obs.h>

#include <media-io/audio-io.h>
#include <media-io/audio-resampler.h>

#include <nlohmann/json.hpp>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>

namespace livestage {

using json = nlohmann::json;

struct CaptionState {
	/* 状态锁：worker 与设置变更之间。锁下会有阻塞发送、等待进程结束，
	 * 所以音频回调绝不碰它 */
	std::recursive_mutex mtx;

	std::string api_key;
	std::string source_name;
	std::string owner; /* the OBS source the settings come from (for the self-check) */

	/* 音频采集：source / resampler 两个指针归 tap_mtx 管，音频回调只拿这把锁 */
	obs_source_t *source = nullptr;
	audio_resampler_t *resampler = nullptr;
	std::mutex tap_mtx;

	std::vector<uint8_t> pcm_buffer; /* 16k/s16/mono accumulation */
	std::mutex pcm_mtx;

	uint32_t global_rate = 48000;
	uint32_t global_channels = 2;

	BridgeHandle process = nullptr;

	/* VAD 闸门（默认开：阈值>0 时静音不上传、自动结束一段） */
	int vad_threshold = 300;     /* s16 RMS 阈值，0=全程识别 */
	int silence_ms = 0;          /* 连续静音时长 */
	bool task_open = false;      /* 当前是否有打开的一段 */
	int segment_ms = 0;          /* 当前这一段已经送出去多长 */
	std::vector<uint8_t> preroll; /* 人声起点前的预滚音频（防咬字） */

	std::string reported_state; /* 上一次发出去的状态：只记变化 */
	std::string reported_error;
	uint64_t last_caption_ms = 0; /* 最近一条字幕发出去的时刻，0 = 还没出过 */
};

static CaptionState g_caption;
static std::atomic<bool> g_running{false};
static std::thread g_worker;

/* 识别是整段上传的：一段结束之后才出字。 */
static constexpr int SILENCE_TAIL_MS = 500; /* 连续静音这么久算一段结束 */
static constexpr int MAX_SEGMENT_MS = 10000; /* 一段最长这么长，到了硬截 */

static uint64_t now_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

/* ------------------------------------------------------- audio capture */

static void on_audio_capture(void *param, obs_source_t *, const struct audio_data *data,
			     bool muted)
{
	auto *st = (CaptionState *)param;
	if (muted || !data || data->frames == 0)
		return;

	/* 跑在 OBS 的音频线程上：只拿 tap_mtx，里面不做任何可能阻塞的事 */
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	if (!st->resampler)
		return;

	uint8_t *out_data[MAX_AV_PLANES] = {};
	uint32_t out_frames = 0;
	uint64_t out_ts = 0;
	if (!audio_resampler_resample(st->resampler, out_data, &out_frames, &out_ts,
				      data->data, data->frames))
		return;
	if (out_frames == 0 || !out_data[0])
		return;

	size_t bytes = (size_t)out_frames * 2;
	{
		std::lock_guard<std::mutex> lock2(st->pcm_mtx);
		st->pcm_buffer.insert(st->pcm_buffer.end(), out_data[0],
				      out_data[0] + bytes);
		if (st->pcm_buffer.size() > 320000) /* 10s backlog cap */
			st->pcm_buffer.clear();
	}
}

static bool tap_attached(CaptionState *st)
{
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	return st->source != nullptr;
}

/* 摘掉音频采集。调用方不能持有 tap_mtx：移除回调要等正在执行的回调结束，
 * 而回调自己要拿 tap_mtx —— 拿着它去等就是死锁。 */
static void detach_tap(CaptionState *st)
{
	obs_source_t *src = nullptr;
	audio_resampler_t *resampler = nullptr;
	{
		std::lock_guard<std::mutex> lock(st->tap_mtx);
		src = st->source;
		resampler = st->resampler;
		st->source = nullptr;
		st->resampler = nullptr; /* 之后进来的回调直接返回 */
	}
	if (src) {
		obs_source_remove_audio_capture_callback(src, on_audio_capture, st);
		obs_source_release(src);
	}
	if (resampler)
		audio_resampler_destroy(resampler);
}

static void rebuild_tap_locked(CaptionState *st)
{
	detach_tap(st);
	if (st->source_name.empty())
		return;

	obs_source_t *src = obs_get_source_by_name(st->source_name.c_str());
	if (!src) {
		std::string names;
		obs_enum_sources(
			[](void *param, obs_source_t *s) -> bool {
				auto *n = (std::string *)param;
				if (!n->empty())
					*n += ", ";
				*n += obs_source_get_name(s);
				return true;
			},
			&names);
		blog(LOG_WARNING, "[livestage] caption: audio source '%s' not found; existing: [%s]",
		     st->source_name.c_str(), names.c_str());
		return;
	}
	if (!(obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO)) {
		blog(LOG_WARNING, "[livestage] caption: '%s' is not an audio source",
		     st->source_name.c_str());
		obs_source_release(src);
		return;
	}

	struct obs_audio_info ai;
	if (obs_get_audio_info(&ai)) {
		st->global_rate = ai.samples_per_sec;
		st->global_channels = (uint32_t)ai.speakers;
	}

	resample_info in{};
	in.format = AUDIO_FORMAT_FLOAT_PLANAR;
	in.samples_per_sec = st->global_rate;
	in.speakers = (speaker_layout)st->global_channels;
	resample_info out{};
	out.format = AUDIO_FORMAT_16BIT;
	out.samples_per_sec = 16000;
	out.speakers = SPEAKERS_MONO;

	audio_resampler_t *resampler = audio_resampler_create(&out, &in);
	{
		/* 先放好指针，回调一挂上就能用 */
		std::lock_guard<std::mutex> lock(st->tap_mtx);
		st->source = src;
		st->resampler = resampler;
	}
	obs_source_add_audio_capture_callback(src, on_audio_capture, st);
	blog(LOG_INFO, "[livestage] caption: tapping '%s' (%uch @ %uHz)",
	     st->source_name.c_str(), st->global_channels, st->global_rate);
}

/* -------------------------------------------------------- node process */

static void kill_node_locked(CaptionState *st)
{
	if (st->process) {
		kill_bridge(st->process); /* closes the handle */
		st->process = nullptr;
	}
}

static void spawn_node_locked(CaptionState *st)
{
	if (st->process || st->api_key.empty())
		return;
	json cfg = {{"role", "asr"},
		    {"key", st->api_key},
		    {"token", bridge_token()},
		    {"ws", bridge_ws_url()}};
	st->process = spawn_bridge("asr-bridge.mjs", cfg.dump());
}

/* ------------------------------------------------------------- seq 分配 */

/* 模板靠 seq 判断中间结果是否过期，所以总线上的 seq 必须全局单调递增。
 * 但识别桥每次重连都从 1 重新计数，测试流又是另一套计数——各数各的就会撞。
 * 这里是唯一的出处：真实字幕按“本次桥会话”做映射，测试流直接取新号。 */
static std::mutex g_seq_mtx;
static int g_seq_counter = 0;                    /* 发出去过的最大 seq */
static std::vector<std::pair<int, int>> g_seq_map; /* 桥 seq → 总线 seq，本次会话 */

static int caption_seq_bridge(int bridge_seq)
{
	std::lock_guard<std::mutex> lock(g_seq_mtx);
	for (auto &[bridge, bus] : g_seq_map) {
		if (bridge == bridge_seq)
			return bus;
	}
	int bus = ++g_seq_counter;
	g_seq_map.emplace_back(bridge_seq, bus);
	if (g_seq_map.size() > 16)
		g_seq_map.erase(g_seq_map.begin()); /* 一句话用不完这么多条 */
	return bus;
}

int caption_seq_next()
{
	std::lock_guard<std::mutex> lock(g_seq_mtx);
	return ++g_seq_counter;
}

void caption_on_bridge_attached(const std::string &role)
{
	if (role != "asr")
		return;
	/* 新的桥进程 = 新的一套计数，之前的映射作废 */
	std::lock_guard<std::mutex> lock(g_seq_mtx);
	g_seq_map.clear();
}

/* ------------------------------------------------------ bridge events */

/* 记下字幕这一路现在的状态并发布。状态和原因都没变就不重复发。
 * 调用方不能持有 g_caption.mtx：发布要放在锁外。 */
static void set_caption_state(const std::string &state, const std::string &error)
{
	bool changed = false;
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		changed = state != g_caption.reported_state || error != g_caption.reported_error;
		g_caption.reported_state = state;
		g_caption.reported_error = error;
	}
	if (!changed)
		return;
	/* 桥的每条消息是调试级日志；这里只在状态变化时记一行 */
	blog(LOG_INFO, "[livestage] caption: %s%s%s", state.c_str(), error.empty() ? "" : " - ",
	     error.c_str());
	/* 状态发布放在锁外：推给卡住的页面会阻塞，不能带着状态锁等 */
	livestage_publish_status(state.c_str(), error.empty() ? nullptr : error.c_str());
}

void caption_on_bridge_text(const std::string &role, const std::string &text)
{
	if (role != "asr")
		return;
	json m = json::parse(text, nullptr, false);
	if (m.is_discarded())
		return;

	std::string type = m.value("type", "");
	if (type == "caption") {
		{
			std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
			g_caption.last_caption_ms = now_ms();
		}
		json d = {{"phase", m.value("phase", "partial")},
			  {"text", m.value("text", "")},
			  {"seq", caption_seq_bridge(m.value("seq", 1))}};
		bus().publish("caption", d.dump());
		return;
	}
	if (type != "status")
		return;

	set_caption_state(m.value("state", "idle"), m.value("error", ""));
}

/* ------------------------------------------------------- worker loop */

static void caption_worker()
{
	uint64_t last_spawn_ms = 0;
	int rapid_deaths = 0;
	while (g_running) {
		bool stopped = false;     /* 刚停掉了脚本：状态回到待命 */
		std::string stuck;        /* 脚本起不来的原因：状态写成出错 */
		{
			std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);

			bool want = !g_caption.api_key.empty() &&
				    !g_caption.source_name.empty();

			if (want) {
				uint64_t now = now_ms();
				if (!bridge_alive(g_caption.process)) {
					if (g_caption.process) {
						bridge_release(g_caption.process); /* died on its own */
						g_caption.process = nullptr;
						if (now - last_spawn_ms < 30000)
							rapid_deaths++;
						else
							rapid_deaths = 0;
					}
					/* back off when the bridge keeps dying fast */
					uint64_t backoff =
						rapid_deaths >= 3 ? 30000 : 200;
					if (now - last_spawn_ms >= backoff) {
						spawn_node_locked(&g_caption);
						last_spawn_ms = now;
						/* one that cannot even start is a death too */
						if (!g_caption.process && rapid_deaths < 3)
							rapid_deaths++;
					}
				} else if (rapid_deaths && last_spawn_ms &&
					   now - last_spawn_ms > 60000) {
					rapid_deaths = 0;
				}

				/* audio source may appear after scene load (global
				 * devices are created late): retry the tap forever */
				static uint64_t last_tap_retry_ms = 0;
				if (!tap_attached(&g_caption) &&
				    now - last_tap_retry_ms >= 2000) {
					last_tap_retry_ms = now;
					rebuild_tap_locked(&g_caption);
				}

				HttpServer *srv = server();
				if (srv && srv->bridge_connected("asr")) {
					static const char start_cmd[] = "{\"cmd\":\"audio-start\"}";
					static const char stop_cmd[] = "{\"cmd\":\"audio-stop\"}";

					/* pop one 100ms chunk per tick */
					std::vector<uint8_t> chunk;
					{
						std::lock_guard<std::mutex> lock2(g_caption.pcm_mtx);
						if (g_caption.pcm_buffer.size() >= 3200) {
							chunk.assign(g_caption.pcm_buffer.begin(),
								     g_caption.pcm_buffer.begin() + 3200);
							g_caption.pcm_buffer.erase(
								g_caption.pcm_buffer.begin(),
								g_caption.pcm_buffer.begin() + 3200);
						}
					}

					auto feed = [&](const void *data, size_t len) {
						srv->bridge_send("asr", data, len, true);
					};
					auto keep_preroll = [&]() {
						g_caption.preroll.insert(g_caption.preroll.end(),
									 chunk.begin(), chunk.end());
						if (g_caption.preroll.size() > 960) /* 300ms */
							g_caption.preroll.erase(
								g_caption.preroll.begin(),
								g_caption.preroll.end() - 960);
					};

					if (!chunk.empty()) {
						/* RMS 能量（s16 样本） */
						int64_t acc = 0;
						int n = (int)chunk.size() / 2;
						const int16_t *samples = (const int16_t *)chunk.data();
						for (int i = 0; i < n; ++i)
							acc += (int64_t)samples[i] * samples[i];
						double rms = n ? sqrt((double)acc / n) : 0;
						bool speech = g_caption.vad_threshold <= 0 ||
							      rms >= g_caption.vad_threshold;

						if (speech) {
							g_caption.silence_ms = 0;
							if (!g_caption.task_open) {
								srv->bridge_send("asr", start_cmd,
										 sizeof(start_cmd) - 1, false);
								/* 预滚先走，咬住起始音 */
								if (!g_caption.preroll.empty())
									feed(g_caption.preroll.data(),
									     g_caption.preroll.size());
								g_caption.task_open = true;
								g_caption.segment_ms = 0;
							}
							if (g_caption.task_open) {
								feed(chunk.data(), chunk.size());
								g_caption.segment_ms += 100;
								if (g_caption.segment_ms >= MAX_SEGMENT_MS) {
									/* 到长度上限：截掉这一段，紧接着开下一段 */
									srv->bridge_send("asr", stop_cmd,
											 sizeof(stop_cmd) - 1, false);
									srv->bridge_send("asr", start_cmd,
											 sizeof(start_cmd) - 1, false);
									g_caption.segment_ms = 0;
								}
							}
							keep_preroll();
						} else if (g_caption.task_open) {
							g_caption.silence_ms += 100;
							if (g_caption.silence_ms <= SILENCE_TAIL_MS) {
								feed(chunk.data(), chunk.size()); /* 收尾余晖 */
								keep_preroll();
							} else {
								srv->bridge_send("asr", stop_cmd,
										 sizeof(stop_cmd) - 1, false);
								g_caption.task_open = false;
								g_caption.preroll.clear();
							}
						} else {
							keep_preroll(); /* 静音期攒预滚 */
						}
					}
				} else {
					/* 桥不在：别把音频攒着，连回来后一口气送出去的
					 * 只会是过期好几十秒的声音 */
					std::lock_guard<std::mutex> lock2(g_caption.pcm_mtx);
					g_caption.pcm_buffer.clear();
					g_caption.task_open = false;
				}
			} else if (g_caption.process) {
				kill_node_locked(&g_caption);
				stopped = true;
			}

			/* 配置齐全却没有脚本：多半是 Node.js 的问题。把原因放到状态上，
			 * 不然外面只会看到一片安静 */
			if (want && !g_caption.process) {
				NodeInfo node = node_info(false);
				if (!node.usable())
					stuck = node.problem;
			}
		}
		if (stopped)
			set_caption_state("idle", "");
		if (!stuck.empty())
			set_caption_state("error", stuck);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	/* shutdown cleanup */
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		kill_node_locked(&g_caption);
		detach_tap(&g_caption);
	}
}

/* ------------------------------------------------------- public api */

void caption_apply_settings(std::string api_key, std::string source_name, int vad_threshold,
			    std::string owner)
{
	bool stopped = false;
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);

		bool changed = api_key != g_caption.api_key || source_name != g_caption.source_name;
		g_caption.api_key = std::move(api_key);
		g_caption.source_name = std::move(source_name);
		g_caption.owner = std::move(owner);
		g_caption.vad_threshold = vad_threshold;

		if (g_caption.source_name.empty() || g_caption.api_key.empty()) {
			kill_node_locked(&g_caption);
			detach_tap(&g_caption);
			stopped = true;
			g_caption.last_caption_ms = 0;
		} else if (changed) {
			rebuild_tap_locked(&g_caption);
			kill_node_locked(&g_caption); /* respawn with the new key */
			g_caption.last_caption_ms = 0;
		}
	}

	if (stopped) {
		set_caption_state("idle", "");
		return;
	}

	std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
	if (!g_running) {
		g_running = true;
		g_worker = std::thread(caption_worker);
	}
}

/* ------------------------------------------------- 链路自检：字幕 */

/* 这里说的都不带密钥。可能被 Dock 的刷新和 /api/diag 同时调用。 */
void caption_diag(std::vector<DiagLine> &lines)
{
	std::string source, state, error;
	int vad = 300;
	uint64_t last_caption_ms = 0;
	bool has_process = false;
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		DiagLine head;
		head.name = "字幕";
		if (g_caption.api_key.empty()) {
			head.state = DiagState::Info;
			head.detail = "没有配置（没有填 API Key）";
			head.hint = "要用字幕的话，双击一个来源，在“实时字幕”里填 DeepSeek 的 API Key、选音频源";
			lines.push_back(std::move(head));
			return;
		}
		head.state = DiagState::Info;
		head.detail = "API Key 填在来源「" + g_caption.owner + "」";
		lines.push_back(std::move(head));

		source = g_caption.source_name;
		vad = g_caption.vad_threshold;
		state = g_caption.reported_state;
		error = g_caption.reported_error;
		last_caption_ms = g_caption.last_caption_ms;
		has_process = bridge_alive(g_caption.process);
	}

	{
		DiagLine a;
		a.name = "音频源";
		a.depth = 1;
		if (source.empty()) {
			a.state = DiagState::Warn;
			a.detail = "还没选";
			a.hint = "在来源属性的“实时字幕”里选要识别的音频（比如你的麦克风）";
		} else if (!tap_attached(&g_caption)) {
			a.state = DiagState::Fail;
			a.detail = "找不到「" + source + "」";
			a.hint = "这个名字的音频源现在不在 OBS 里（改名或删掉了）。在属性里重新选一个";
		} else {
			a.state = DiagState::Ok;
			a.detail = "正在采集「" + source + "」";
		}
		lines.push_back(std::move(a));
	}

	{
		DiagLine v;
		v.name = "静音阈值";
		v.depth = 1;
		v.detail = std::to_string(vad) + (vad <= 0 ? "（一直识别）" : "（低于它的声音不上传）");
		lines.push_back(std::move(v));
	}

	{
		DiagLine b;
		b.name = "字幕脚本";
		b.depth = 1;
		HttpServer *srv = server();
		if (!has_process) {
			NodeInfo node = node_info(false);
			b.state = DiagState::Fail;
			b.detail = node.usable() ? "没有在运行" : node.problem;
			b.hint = node.usable() ? "点“重新检查”；还不行就把这份结果发出来" : node.hint;
		} else if (!srv || !srv->bridge_connected("asr")) {
			b.state = DiagState::Warn;
			b.detail = "已启动，还没连上插件";
			b.hint = "正常几秒内会连上。一直是这样就把这份结果发出来（上面有脚本自己的输出）";
		} else {
			b.state = DiagState::Ok;
			b.detail = "运行中，已连上插件";
		}
		lines.push_back(std::move(b));
	}

	{
		DiagLine r;
		r.name = "识别";
		r.depth = 1;
		if (state == "error") {
			r.state = DiagState::Fail;
			r.detail = error.empty() ? "出错" : error;
			r.hint = diag_hint_for_error(error);
		} else if (state == "listening") {
			r.state = DiagState::Ok;
			r.detail = "正在收音";
		} else if (state == "transcribing") {
			r.state = DiagState::Ok;
			r.detail = "正在转写";
		} else {
			r.state = DiagState::Ok;
			r.detail = "待命（有声音就会开始）";
		}
		lines.push_back(std::move(r));
	}

	{
		DiagLine c;
		c.name = "最近一条字幕";
		c.depth = 1;
		if (last_caption_ms == 0) {
			c.state = DiagState::Warn;
			c.detail = "还没出过字幕";
			c.hint = "对着麦克风说一句话，停顿一下，一两秒后应该出来。"
				 "不出来先看“音频源”和“识别”两行";
		} else {
			c.state = DiagState::Info;
			c.detail = std::to_string((now_ms() - last_caption_ms) / 1000) + " 秒前";
		}
		lines.push_back(std::move(c));
	}
}

void caption_shutdown()
{
	g_running = false;
	if (g_worker.joinable())
		g_worker.join();
}

} // namespace livestage
