/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Caption producer via the local node bridge:
 * cuts the resampled OBS audio into utterances (a pause or the length limit
 * ends one), hands each to asr-bridge.mjs over the /bridge WS channel, which
 * uploads it to DeepSeek's speech-to-text and sends the text back.
 */
#include "caption-manager.hpp"
#include "segmenter.hpp"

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

#include <atomic>
#include <chrono>
#include <condition_variable>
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
	std::string owner; /* 全局设置或旧场景 */

	/* OBS 回调只拿 tap_mtx。锁内不做网络、进程操作或回调注册。 */
	obs_source_t *source = nullptr;
	audio_resampler_t *resampler = nullptr;
	bool reset_resampler = false;
	std::mutex tap_mtx;
	std::condition_variable wake;
	CaptionFrames frames;

	uint32_t global_rate = 48000;
	uint32_t global_channels = 2;

	BridgeHandle process = nullptr;
	uint64_t generation = 0;
	uint64_t bridge_epoch = 0;
	std::string role;
	bool attached = false;

	/* VAD 闸门（默认开：阈值>0 时静音不上传、自动结束一段） */
	int vad_threshold = 300; /* s16 RMS 阈值，0=全程识别 */
	CaptionSegmenter segmenter;

	std::string reported_state; /* 上一次发出去的状态：只记变化 */
	std::string reported_error;
	uint64_t last_caption_ms = 0; /* 最近一条字幕发出去的时刻，0 = 还没出过 */
};

static CaptionState g_caption;
static std::atomic<bool> g_running{false};
static std::thread g_worker;

static uint64_t now_ms()
{
	return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

/* ------------------------------------------------------- audio capture */

/* 在 tap_mtx 下更新。面板静音信号可能发生在没有音频帧时；捕获回调
 * 的 muted 还覆盖按住说话、按住静音等实际被 OBS 静音的帧。 */
static void update_mute(CaptionState *st, bool muted)
{
	if (!st->frames.set_muted(muted))
		return;
	if (muted)
		st->reset_resampler = true; /* 丢掉重采样器内部的延迟样本 */
	st->wake.notify_one();
}

static void on_source_mute(void *param, calldata_t *data)
{
	auto *st = static_cast<CaptionState *>(param);
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	if (st->source && st->source == calldata_ptr(data, "source"))
		update_mute(st, calldata_bool(data, "muted") || obs_source_muted(st->source));
}

static void on_audio_capture(void *param, obs_source_t *src, const struct audio_data *data,
			     bool muted)
{
	auto *st = (CaptionState *)param;
	/* OBS 的音频线程不访问网络、进程或 worker 的状态锁。 */
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	if (src != st->source || !st->resampler || obs_source_removed(src))
		return;
	update_mute(st, muted || obs_source_muted(src));
	if (st->frames.muted() || st->reset_resampler || !data || data->frames == 0)
		return;

	uint8_t *out_data[MAX_AV_PLANES] = {};
	uint32_t out_frames = 0;
	uint64_t out_ts = 0;
	if (!audio_resampler_resample(st->resampler, out_data, &out_frames, &out_ts,
				      data->data, data->frames))
		return;
	if (out_frames == 0 || !out_data[0])
		return;

	st->frames.append(out_data[0], static_cast<size_t>(out_frames) * sizeof(int16_t));
}

/* 发送每条指令和接受每个回包前重查，不能只看 worker 上次轮询的布尔值。 */
static bool accepting(CaptionState *st, uint64_t epoch)
{
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	return g_running && st->source && !obs_source_removed(st->source) && !obs_source_muted(st->source) &&
	       st->frames.accepts(epoch);
}

static bool tap_attached(CaptionState *st)
{
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	return st->source && st->resampler && !obs_source_removed(st->source);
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
		st->reset_resampler = false;
		st->frames.set_muted(false);
		st->frames.reset();
	}
	if (src) {
		signal_handler_disconnect(obs_source_get_signal_handler(src), "mute", on_source_mute, st);
		obs_source_remove_audio_capture_callback(src, on_audio_capture, st);
		obs_source_release(src);
	}
	if (resampler)
		audio_resampler_destroy(resampler);
}

static audio_resampler_t *create_resampler(const CaptionState *st)
{
	resample_info in{};
	in.format = AUDIO_FORMAT_FLOAT_PLANAR;
	in.samples_per_sec = st->global_rate;
	in.speakers = (speaker_layout)st->global_channels;
	resample_info out{};
	out.format = AUDIO_FORMAT_16BIT;
	out.samples_per_sec = CaptionPcm::SAMPLE_RATE;
	out.speakers = SPEAKERS_MONO;
	return audio_resampler_create(&out, &in);
}

static void rebuild_tap_locked(CaptionState *st)
{
	detach_tap(st);
	if (st->source_name.empty())
		return;

	obs_source_t *src = obs_get_source_by_name(st->source_name.c_str());
	if (!src)
		return;
	if (obs_source_removed(src) || !(obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO)) {
		obs_source_release(src);
		return;
	}

	struct obs_audio_info ai;
	if (obs_get_audio_info(&ai)) {
		st->global_rate = ai.samples_per_sec;
		st->global_channels = (uint32_t)ai.speakers;
	}

	audio_resampler_t *resampler = create_resampler(st);
	if (!resampler) {
		obs_source_release(src);
		blog(LOG_WARNING, "[livestage] caption: unable to resample audio");
		return;
	}
	signal_handler_connect(obs_source_get_signal_handler(src), "mute", on_source_mute, st);
	{
		/* 先订阅，再取初值。挂上采集回调之前就能识别已静音的源。 */
		std::lock_guard<std::mutex> lock(st->tap_mtx);
		st->source = src;
		st->resampler = resampler;
		st->frames.set_muted(obs_source_muted(src));
	}
	obs_source_add_audio_capture_callback(src, on_audio_capture, st);
	blog(LOG_INFO, "[livestage] caption: audio tap attached (%uch @ %uHz)",
	     st->global_channels, st->global_rate);
}

/* -------------------------------------------------------- node process */

/* 仅在状态锁下调用。禁止上一会话的预滚、半帧或未完成片段跨过重连。 */
static void reset_audio_locked(CaptionState *st)
{
	st->segmenter.reset();
	std::lock_guard<std::mutex> lock(st->tap_mtx);
	st->frames.reset();
}

static void kill_node_locked(CaptionState *st)
{
	st->role.clear();
	st->attached = false;
	reset_audio_locked(st);
	if (st->process) {
		kill_bridge(st->process); /* closes the handle */
		st->process = nullptr;
	}
}

static void spawn_node_locked(CaptionState *st)
{
	if (st->process || st->api_key.empty())
		return;
	/* 新进程使用独立的本地角色，迟到的旧连接消息不能写入新会话。 */
	st->role = "asr:" + std::to_string(++st->generation);
	json cfg = {{"role", st->role},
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
	if (role.compare(0, 4, "asr:") != 0)
		return;
	std::lock_guard<std::recursive_mutex> state_lock(g_caption.mtx);
	if (!g_caption.process || role != g_caption.role)
		return;
	reset_audio_locked(&g_caption);
	g_caption.attached = true;
	g_caption.bridge_epoch = 0;
	/* 新的桥进程 = 新的一套计数，之前的映射作废 */
	std::lock_guard<std::mutex> lock(g_seq_mtx);
	g_seq_map.clear();
}

/* ------------------------------------------------------ bridge events */

/* 同一路的最后一条字幕与静音状态按顺序发布，OBS 回调不等这把锁。 */
static std::mutex g_publish_mtx;

/* 记下字幕这一路现在的状态并发布。状态和原因都没变就不重复发。
 * 调用方不能持有 g_caption.mtx：发布要放在锁外。 */
static void set_caption_state(std::string state, std::string error, const std::string &role = {},
			      uint64_t epoch = 0)
{
	std::lock_guard<std::mutex> publish(g_publish_mtx);
	bool changed = false;
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		if (!role.empty() && (!g_caption.attached || role != g_caption.role || !accepting(&g_caption, epoch)))
			return;
		/* OBS 是静音状态的唯一来源。即使桥还没连上，面板也会同步。 */
		std::lock_guard<std::mutex> tap(g_caption.tap_mtx);
		if (g_caption.frames.muted()) {
			state = "muted";
			error.clear();
		} else if (state.empty()) {
			if (g_caption.reported_state != "muted")
				return;
			state = "idle";
		}
		changed = state != g_caption.reported_state || error != g_caption.reported_error;
		g_caption.reported_state = state;
		g_caption.reported_error = error;
	}
	if (!changed)
		return;
	/* 只记状态，不将转写结果或错误正文放入 OBS 日志。 */
	blog(LOG_INFO, "[livestage] caption: %s", state.c_str());
	/* 状态发布放在锁外：推给卡住的页面会阻塞，不能带着状态锁等 */
	livestage_publish_status(state.c_str(), error.empty() ? nullptr : error.c_str());
}

void caption_on_bridge_text(const std::string &role, const std::string &text)
{
	if (role.compare(0, 4, "asr:") != 0)
		return;
	json m = json::parse(text, nullptr, false);
	if (!m.is_object() || !m["type"].is_string() || !m["epoch"].is_number_unsigned())
		return;

	const auto epoch = m["epoch"].get<uint64_t>();
	std::string type = m.value("type", "");
	if (type == "caption") {
		if (!m["text"].is_string() || !m["seq"].is_number_integer() ||
		    !m["phase"].is_string())
			return;
		std::lock_guard<std::mutex> publish(g_publish_mtx);
		int seq;
		{
			std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
			if (!g_caption.attached || g_caption.role != role || !accepting(&g_caption, epoch))
				return;
			g_caption.last_caption_ms = now_ms();
			seq = caption_seq_bridge(m.value("seq", 1));
		}
		json d = {{"phase", m.value("phase", "partial")},
			  {"text", m.value("text", "")},
			  {"seq", seq}};
		bus().publish("caption", d.dump());
		return;
	}
	if (type != "status" || !m["state"].is_string() ||
	    (m.contains("error") && !m["error"].is_string()))
		return;

	set_caption_state(m.value("state", "idle"), m.value("error", ""), role, epoch);
}

/* ------------------------------------------------------- worker loop */

static bool send_frame_locked(HttpServer &srv, const CaptionPcm::Bytes &frame)
{
	using Action = CaptionSegmenter::Action;
	bool ok = true;
	auto send = [&](Action action, const uint8_t *data, size_t len) {
		if (!ok || !accepting(&g_caption, g_caption.bridge_epoch))
			return;
		const char *cmd = nullptr;
		switch (action) {
		case Action::Begin:
			cmd = R"({"cmd":"audio-start"})";
			break;
		case Action::Stop:
			cmd = R"({"cmd":"audio-stop"})";
			break;
		case Action::Discard:
			cmd = R"({"cmd":"audio-cancel"})";
			break;
		case Action::Audio:
			ok = srv.bridge_send(g_caption.role, data, len, true);
			return;
		}
		if (cmd)
			ok = srv.bridge_send(g_caption.role, cmd, std::strlen(cmd), false);
	};
	g_caption.segmenter.push(frame, g_caption.vad_threshold, send);
	return ok;
}

/* 只在 worker 中调用。静音期间保留本地桥连接以便恢复，取消请求、重试
 * 和待显示的分句。快速开关时也发送新 epoch，旧回复从静音回调起就失效。 */
static bool pump_audio_locked(HttpServer &srv, uint64_t &epoch)
{
	CaptionPcm::Bytes frame;
	bool muted, reset, ready;
	{
		std::lock_guard<std::mutex> lock(g_caption.tap_mtx);
		epoch = g_caption.frames.epoch();
		muted = g_caption.frames.muted();
		reset = g_caption.reset_resampler;
		ready = g_caption.frames.pop(frame);
	}
	if (epoch != g_caption.bridge_epoch) {
		g_caption.segmenter.reset();
		const auto cmd = json{{"cmd", "audio-reset"}, {"epoch", epoch}, {"muted", muted}}.dump();
		if (!srv.bridge_send(g_caption.role, cmd.data(), cmd.size(), false))
			return false;
		g_caption.bridge_epoch = epoch;
	}
	if (reset) {
		auto *replacement = create_resampler(&g_caption);
		{
			std::lock_guard<std::mutex> lock(g_caption.tap_mtx);
			std::swap(replacement, g_caption.resampler);
			g_caption.reset_resampler = false;
		}
		audio_resampler_destroy(replacement);
	}
	return !ready || send_frame_locked(srv, frame);
}

static void caption_worker()
{
	uint64_t last_spawn_ms = 0;
	uint64_t last_tap_retry_ms = 0;
	int rapid_deaths = 0;
	while (g_running) {
		uint64_t epoch;
		{
			std::lock_guard<std::mutex> lock(g_caption.tap_mtx);
			epoch = g_caption.frames.epoch();
		}
		bool stopped = false;     /* 刚停掉了脚本：状态回到待命 */
		std::string stuck;        /* 脚本起不来的原因：状态写成出错 */
		{
			std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);

			bool want = !g_caption.api_key.empty() &&
				    !g_caption.source_name.empty();

			if (want) {
				uint64_t now = now_ms();
				if (g_caption.source && !tap_attached(&g_caption)) {
					detach_tap(&g_caption);
					kill_node_locked(&g_caption);
					stopped = true;
				}
				if (!bridge_alive(g_caption.process)) {
					if (g_caption.process) {
						kill_node_locked(&g_caption); /* closes the process handle */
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
				if (!tap_attached(&g_caption) &&
				    now - last_tap_retry_ms >= 2000) {
					last_tap_retry_ms = now;
					rebuild_tap_locked(&g_caption);
				}

				HttpServer *srv = server();
				if (g_caption.attached && srv && srv->bridge_connected(g_caption.role)) {
					if (!pump_audio_locked(*srv, epoch)) {
						kill_node_locked(&g_caption);
						stuck = "与字幕脚本连接中断，正在重试";
					}
				} else {
					g_caption.attached = false;
					reset_audio_locked(&g_caption);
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
		set_caption_state(!stuck.empty() ? "error" : stopped ? "idle" : "", stuck);
		std::unique_lock<std::mutex> lock(g_caption.tap_mtx);
		g_caption.wake.wait_for(lock, std::chrono::milliseconds(50),
					[epoch] { return !g_running || epoch != g_caption.frames.epoch(); });
	}

	/* shutdown cleanup */
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		detach_tap(&g_caption);
		kill_node_locked(&g_caption);
		g_caption.api_key.clear();
		g_caption.source_name.clear();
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
			detach_tap(&g_caption);
			kill_node_locked(&g_caption);
			stopped = true;
			g_caption.last_caption_ms = 0;
		} else if (changed) {
			kill_node_locked(&g_caption); /* respawn with the new key */
			rebuild_tap_locked(&g_caption);
			reset_audio_locked(&g_caption);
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
	std::string source, state, error, role;
	int vad = 300;
	uint64_t last_caption_ms = 0;
	bool has_process = false, muted = false;
	{
		std::lock_guard<std::recursive_mutex> lock(g_caption.mtx);
		DiagLine head;
		head.name = "字幕";
		if (g_caption.api_key.empty()) {
			head.state = DiagState::Info;
			head.detail = "未启用";
			head.hint = "在 Livestage 面板的“高级设置”中配置语音识别并启用";
			lines.push_back(std::move(head));
			return;
		}
		head.state = DiagState::Info;
		head.detail = g_caption.owner == "旧场景" ? "沿用旧场景的语音设置" : "使用全局语音设置";
		lines.push_back(std::move(head));

		source = g_caption.source_name;
		role = g_caption.role;
		vad = g_caption.vad_threshold;
		state = g_caption.reported_state;
		error = g_caption.reported_error;
		last_caption_ms = g_caption.last_caption_ms;
		has_process = bridge_alive(g_caption.process);
		std::lock_guard<std::mutex> tap(g_caption.tap_mtx);
		muted = g_caption.frames.muted();
	}

	{
		DiagLine a;
		a.name = "音频源";
		a.depth = 1;
		if (source.empty()) {
			a.state = DiagState::Warn;
			a.detail = "还没选";
			a.hint = "在 Livestage 面板的“高级设置”中选择音频源";
		} else if (!tap_attached(&g_caption)) {
			a.state = DiagState::Fail;
			a.detail = "无法采集「" + source + "」";
			a.hint = "检查音频设备是否可用。在 Livestage 面板的“高级设置”中重新选择音频源";
		} else if (muted) {
			a.detail = "「" + source + "」已静音";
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
		v.detail = std::to_string(vad) + (vad <= 0 ? "（未静音时全程识别）" : "（根据音量分段）");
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
		} else if (!srv || !srv->bridge_connected(role)) {
			b.state = DiagState::Warn;
			b.detail = "已启动，还没连上插件";
			b.hint = "稍等几秒后重新检查本地服务和 Node.js 状态";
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
		if (muted) {
			r.detail = "音频源已静音，识别暂停";
			r.hint = "在 OBS 取消该音频源的静音即可恢复识别";
		} else if (state == "error") {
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
		if (last_caption_ms == 0 && muted) {
			c.detail = "还没出过字幕";
		} else if (last_caption_ms == 0) {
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
	g_caption.wake.notify_one();
	if (g_worker.joinable())
		g_worker.join();
}

} // namespace livestage
