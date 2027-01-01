#!/usr/bin/env node
/* Livestage ASR bridge - Copyright (C) 2026 Mishiki (GPL-2.0)
 * 由插件拉起的子进程：连接插件本地服务的 /bridge 通道，
 * 下行音频（二进制 PCM 16k/s16/mono）按“段”收集，每段包成 WAV 上传给
 * DeepSeek 的语音识别接口，上行识别文本（JSON 文本帧）。
 *
 * DeepSeek 只做整段转写、不支持流式：一段话停下之后才出字，没有中间结果。
 * 一段的边界由插件给出（audio-start / audio-stop），短噪声发 audio-cancel 丢弃。
 * OBS 静音切换用 audio-reset，连同在途请求、重试和排队字幕一起作废。
 *
 * 配置（ws 地址、令牌、API Key）由插件写在标准输入上，一行 JSON。命令行任何
 * 进程都看得到，密钥不能放在那里。
 * 手动运行: echo {"ws":"ws://127.0.0.1:17321/bridge","token":"…","key":"…"} | node asr-bridge.mjs
 */
import { setTimeout as sleep } from "node:timers/promises";

/* 读完整标准输入直到 EOF（插件写完配置就关掉写端） */
async function readConfig() {
	let text = "";
	process.stdin.setEncoding("utf8");
	for await (const chunk of process.stdin)
		text += chunk;
	try {
		return JSON.parse(text);
	} catch (_) {
		console.error("asr-bridge: no config on stdin (the plugin starts it)");
		process.exit(1);
	}
}

const cfg = await readConfig();
/* The plugin checks the Node version before starting this script; this is the
 * second line of defence (it also lands in the plugin's self-check output) */
if (typeof WebSocket === "undefined") {
	console.error("asr-bridge: this Node.js is too old (" + process.version + "). The bridges need Node.js 22 or newer");
	process.exit(1);
}
const WS_URL = cfg.ws || "ws://127.0.0.1:17321/bridge";
const ASR_URL = cfg.url || "https://api.deepseek.com/v1/tools/asr";
const API_KEY = cfg.key;
const TOKEN = cfg.token || ""; /* 插件每次启动随机生成，注册时出示 */
const ROLE = cfg.role || "asr"; /* 插件分配每次启动的会话号，兼容单独的桥测试 */
if (!API_KEY) { console.error("asr-bridge: config has no api key"); process.exit(1); }

const SAMPLE_RATE = 16000;
const BYTES_PER_MS = SAMPLE_RATE * 2 / 1000;
const MIN_SEGMENT_MS = 400; /* 更短的段多半是噪声串，不值得花一次请求 */
const MAX_SEGMENT_MS = 110000; /* 接口上限 120 秒。插件 10 秒就截一段，这里只是保险 */
const REQUEST_TIMEOUT_MS = 30000;
const MAX_RETRY_MS = 60000;
const TARGET_RMS = 0.1 * 32768; /* 响度归一到 -20 dBFS */
const SENTENCE_MAX_CHARS = 30; /* 一条字幕最多这么长，超了在逗号处断开 */
const MS_PER_CHAR = 170; /* 多句连发时的节奏：比说话略快，留出追赶的余量 */
const MIN_PACE_MS = 1200;

let up = null; /* 到插件的 WS */
let seq = 0;
let capturing = false;
let segment = []; /* 本段的 PCM 块 */
let segmentMs = 0;
let failures = 0; /* 连续失败的次数，决定退避多久 */
let cooldownUntil = 0; /* 这之前不上传：刚失败过，别拿新的一段去硬试 */
let segmentCounter = 0;
let pending = 0; /* 还没出结果的请求数，归零才回到 idle */
let queue = Promise.resolve(); /* 结果按段的先后顺序发出，请求本身是并发的 */
let epoch = 0;
let muted = false;
let cancel = new AbortController();
let lastError = "";

function log(...a) { console.log("[asr-bridge]", ...a); }

/* 状态上行：idle | listening | transcribing | muted | error。error 说明原因 */
function setStatus(state, error) {
	const m = { type: "status", state, epoch };
	if (state === "error") lastError = error;
	if (error) m.error = error;
	up && up.readyState === WebSocket.OPEN && up.send(JSON.stringify(m));
}

function resetAudio(m) {
	if (!Number.isSafeInteger(m.epoch) || m.epoch <= epoch || typeof m.muted !== "boolean") return;
	/* 已送达服务端的内容不能撤回。无论中止是否赶得上，都不要再重试或回传旧结果。 */
	cancel.abort();
	cancel = new AbortController();
	epoch = m.epoch;
	muted = m.muted;
	capturing = false;
	segment = [];
	segmentMs = 0;
	pending = 0;
	queue = Promise.resolve();
	if (muted) setStatus("muted");
	else if (Date.now() < cooldownUntil) setStatus("error", lastError);
	else setStatus("idle");
}

/* ------------------------------------------------------------- audio */

/* 响度归一：小声录音的句首句尾会被吃掉。只放大不压缩，峰值留 5% 余量 */
function normalize(pcm) {
	const n = pcm.length >> 1;
	let peak = 0, sum = 0;
	for (let i = 0; i < n; i++) {
		const v = pcm.readInt16LE(i * 2);
		const a = Math.abs(v);
		if (a > peak) peak = a;
		sum += v * v;
	}
	if (!peak) return pcm;
	const rms = Math.sqrt(sum / n);
	const gain = Math.min(rms > 0 ? TARGET_RMS / rms : 1, (0.95 * 32767) / peak, 64);
	if (Math.abs(gain - 1) < 0.05) return pcm;
	const out = Buffer.allocUnsafe(pcm.length);
	for (let i = 0; i < n; i++) {
		const v = Math.max(-32768, Math.min(32767, Math.round(pcm.readInt16LE(i * 2) * gain)));
		out.writeInt16LE(v, i * 2);
	}
	return out;
}

/* 16 位 PCM 前面加一个 44 字节的 WAV 头 */
function toWav(pcm) {
	const h = Buffer.alloc(44);
	h.write("RIFF", 0);
	h.writeUInt32LE(36 + pcm.length, 4);
	h.write("WAVE", 8);
	h.write("fmt ", 12);
	h.writeUInt32LE(16, 16); /* fmt 块长度 */
	h.writeUInt16LE(1, 20); /* PCM */
	h.writeUInt16LE(1, 22); /* 单声道 */
	h.writeUInt32LE(SAMPLE_RATE, 24);
	h.writeUInt32LE(SAMPLE_RATE * 2, 28); /* 字节率 */
	h.writeUInt16LE(2, 32); /* 块对齐 */
	h.writeUInt16LE(16, 34); /* 位深 */
	h.write("data", 36);
	h.writeUInt32LE(pcm.length, 40);
	return Buffer.concat([h, pcm]);
}

/* --------------------------------------------------------- recognize */

class AsrError extends Error {
	constructor(message, status, retryable) {
		super(message);
		this.status = status;
		this.retryable = retryable;
	}
}

async function postWav(wav, signal) {
	const form = new FormData();
	form.append("file", new Blob([wav], { type: "audio/wav" }), "speech.wav");
	let res;
	try {
		res = await fetch(ASR_URL, {
			method: "POST",
			headers: { Authorization: `Bearer ${API_KEY}` },
			body: form,
			signal: AbortSignal.any([signal, AbortSignal.timeout(REQUEST_TIMEOUT_MS)]),
		});
	} catch (e) {
		const timeout = e?.name === "TimeoutError" || e?.name === "AbortError";
		throw new AsrError(timeout ? "识别超时" : "连不上 DeepSeek", 0, true);
	}
	if (!res.ok) {
		/* 错误正文可能包含凭据片段，禁止转发到 Dock、日志或事件总线。 */
		await res.body?.cancel().catch(() => {});
		const s = res.status;
		throw new AsrError("HTTP " + s, s, s === 429 || s >= 500);
	}
	const data = await res.json().catch(() => null);
	if (typeof data?.text !== "string")
		throw new AsrError("接口返回的内容不是转写结果", res.status, false);
	return data.text.trim();
}

/* 只显示本地固定文案和 HTTP 状态码，绝不使用未知异常的原文。 */
function describe(err) {
	if (!(err instanceof AsrError)) return "语音识别失败，请稍后重试";
	const s = err.status;
	let head = "";
	if (s === 401) head = "DeepSeek API Key 无效。";
	else if (s === 402) head = "DeepSeek 账户余额不足。";
	else if (s === 400) head = "音频格式被拒绝。";
	else if (s === 413) head = "这段音频太大。";
	else if (s === 429) head = "DeepSeek 那边请求太多。";
	else if (s === 503 || s === 504) head = "DeepSeek 服务繁忙。";
	else if (!s) head = "";
	return (head + " " + err.message).trim();
}

/* 一段话一次识别。暂时性的失败（限流、繁忙、断网）原地重试一次 */
async function recognize(pcm, signal) {
	const wav = toWav(normalize(pcm));
	let last;
	for (let attempt = 0; attempt < 2; attempt++) {
		signal.throwIfAborted();
		try {
			return await postWav(wav, signal);
		} catch (e) {
			last = e;
			if (signal.aborted || !e.retryable) break;
			if (attempt === 0) await sleep(1000, undefined, { signal });
		}
	}
	throw last;
}

/* ----------------------------------------------------------- captions */

/* 一段的结果可能有好几句：按句末标点拆开；一句太长就在逗号处断 */
function splitCaptions(text) {
	const out = [];
	for (const sentence of text.split(/(?<=[。！？!?…；;：:])/)) {
		let chars = [...sentence.trim()];
		while (chars.length > SENTENCE_MAX_CHARS) {
			let cut = -1;
			for (let i = SENTENCE_MAX_CHARS; i > 10; i--) {
				if ("，,、 ".includes(chars[i - 1])) { cut = i; break; }
			}
			if (cut < 0) cut = SENTENCE_MAX_CHARS;
			out.push(chars.slice(0, cut).join(""));
			chars = chars.slice(cut);
		}
		if (chars.length) out.push(chars.join(""));
	}
	return out.map((s) => s.trim()).filter(Boolean);
}

/* 按说话的速度逐句发：模板一条字幕只停 4 秒，连着发只会看得到最后一句 */
async function emitCaptions(text, signal) {
	const parts = splitCaptions(text);
	for (let i = 0; i < parts.length; i++) {
		if (i > 0) {
			const delay = Math.max(MIN_PACE_MS, MS_PER_CHAR * [...parts[i - 1]].length);
			await sleep(delay, undefined, { signal }).catch(() => {});
		}
		if (signal.aborted) return 0;
		seq += 1;
		up && up.readyState === WebSocket.OPEN &&
			up.send(JSON.stringify({ type: "caption", phase: "final", text: parts[i], seq, epoch }));
	}
	return parts.length;
}

/* 一段结束：上传、识别、发字幕。请求立刻开始，结果排队按段的先后发 */
function transcribe(pcm) {
	if (Date.now() < cooldownUntil) return; /* 冷却中：这段丢掉，状态上已经写着原因 */
	if (pcm.length < MIN_SEGMENT_MS * BYTES_PER_MS) {
		setStatus(pending === 0 ? "idle" : "transcribing");
		return;
	}
	pending++;
	setStatus("transcribing");
	const started = Date.now();
	const { signal } = cancel;
	const result = recognize(pcm, signal).then((text) => ({ text }), (e) => ({ error: e }));
	segmentCounter += 1;
	const id = segmentCounter;
	queue = queue.then(async () => {
		const r = await result;
		if (signal.aborted) return;
		pending--;
		if (r.error) {
			failures++;
			const fatal = r.error.status >= 400 && r.error.status < 500 && r.error.status !== 429;
			const delay = fatal ? MAX_RETRY_MS : Math.min(5000 * 2 ** (failures - 1), MAX_RETRY_MS);
			cooldownUntil = Date.now() + delay;
			log(`segment ${id} failed (${describe(r.error)}), next try in ${Math.round(delay / 1000)}s`);
			setStatus("error", describe(r.error));
			return;
		}
		failures = 0;
		const n = await emitCaptions(r.text, signal);
		if (signal.aborted) return;
		if (pending === 0 && !capturing && Date.now() >= cooldownUntil) setStatus("idle");
		log(`segment ${id}: ${Math.round(pcm.length / BYTES_PER_MS)}ms -> ${n} caption(s) in ${Date.now() - started}ms`);
	});
}

function beginSegment() {
	if (muted) return;
	capturing = true;
	segment = [];
	segmentMs = 0;
	if (Date.now() >= cooldownUntil) setStatus("listening");
}

function pushAudio(buf) {
	if (!capturing) return;
	segment.push(buf);
	segmentMs += buf.length / BYTES_PER_MS;
	if (segmentMs >= MAX_SEGMENT_MS) {
		/* 保险：插件本该在 10 秒处截断。这里到了接口上限附近就自己截 */
		endSegment();
		beginSegment();
	}
}

function endSegment(discard = false) {
	if (!capturing) return;
	capturing = false;
	const pcm = discard ? Buffer.alloc(0) : Buffer.concat(segment);
	segment = [];
	transcribe(pcm);
}

function connectUp() {
	up = new WebSocket(WS_URL);
	up.binaryType = "arraybuffer"; /* 二进制帧直接给 ArrayBuffer，可以同步拷进本段 */
	up.onopen = () => {
		up.send(JSON.stringify({ role: ROLE, token: TOKEN }));
		log("bridge up");
		/* 别家的 Key（比如百炼的 sk-ws-…，又长又带点）发过去只会被拒，还等于把它
		 * 交给了 DeepSeek。这里一个请求都不发，只说清楚原因 */
		if (!/^[\w-]{1,64}$/.test(API_KEY)) {
			cooldownUntil = Infinity;
			log("api key does not look like a DeepSeek one: nothing will be sent");
			setStatus("error", "这个 API Key 不是 DeepSeek 的。请到 platform.deepseek.com 创建 DeepSeek 的 API Key");
		} else if (cfg.role) {
			setStatus("idle");
		}
	};
	up.onmessage = (ev) => {
		if (typeof ev.data !== "string") {
			pushAudio(Buffer.from(ev.data)); /* 二进制帧 = 本段的 PCM */
			return;
		}
		const m = JSON.parse(ev.data);
		if (m.cmd === "audio-reset") resetAudio(m);
		else if (m.cmd === "audio-start") beginSegment();
		else if (m.cmd === "audio-stop") endSegment();
		else if (m.cmd === "audio-cancel") endSegment(true);
	};
	up.onclose = () => { cancel.abort(); log("bridge down, exit"); process.exit(0); };
	up.onerror = () => { try { up.close(); } catch (_) {} };
}

connectUp();
