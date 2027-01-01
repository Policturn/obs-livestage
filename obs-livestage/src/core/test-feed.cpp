/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Synthetic bus traffic for checking templates and
 * skins without a live room: a random danmaku every couple of seconds, and a
 * caption track that grows partial by partial before each final.
 * Test payloads follow the real contract, with test:true on the envelope.
 */
#include "test-feed.hpp"

#include "../caption/caption-manager.hpp"
#include "bus.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace livestage {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

/* Cadence of the two streams */
static constexpr auto DANMAKU_EVERY = std::chrono::seconds(2);
static constexpr auto CAPTION_STEP = std::chrono::milliseconds(150);
/* Silence between two caption sentences, in steps */
static constexpr int CAPTION_GAP_MIN = 12;
static constexpr int CAPTION_GAP_MAX = 18;
/* How long a test super chat stays up before it is retracted */
static constexpr auto SC_MIN_LIFE = std::chrono::seconds(8);
static constexpr auto SC_MAX_LIFE = std::chrono::seconds(20);

/* ------------------------------------------------------------ random pools */

static const char *const NAMES[] = {
	"演示观众01", "晚风样例", "一朵小云", "雨后天晴", "星光", "纸飞机", "Demo-Ocean",
	"测试台_02", "橘子汽水", "窗边的水杯", "Sample-03", "薄荷冰",
	"Demo-04", "银河漫步", "草莓吐司", "雾雨",
};
static const char *const MEDALS[] = {
	"测试团", "星光", "云朵", "深海", "风铃", "电波",
};
static const char *const DANMAKU_TEXTS[] = {
	"主播好", "来了来了", "666666", "哈哈哈哈哈", "这个操作可以啊", "前排",
	"今天状态不错", "这首歌好听", "awsl", "下把玩什么", "刚来，请问播多久了",
	"有一说一确实", "关注了关注了", "大家好 [花]", "确实", "这就是大佬吗",
	"什么情况[妙]", "泪目", "打卡", "[dog] 你这操作", "好耶", "蹲一个", "路上小心",
};
/* name, unit price in 金瓜子, paid */
struct Gift {
	const char *name;
	int price;
	bool paid;
};
static const Gift GIFTS[] = {
	{"辣条", 100, false},   {"小心心", 0, false},     {"吃瓜", 100, true},
	{"比心", 500, true},    {"冰阔落", 1000, true},   {"给大佬递茶", 2000, true},
	{"喵娘", 5200, true},   {"B坷垃", 9900, true},    {"礼花", 28000, true},
	{"花式夸夸", 39000, true}, {"天空之翼", 100000, true}, {"小电视飞船", 1245000, true},
};
static const int SC_PRICES[] = {30, 50, 100, 200, 500, 1000, 2000};
static const char *const SC_TEXTS[] = {
	"主播加油！", "求个好友位", "这首歌再来一遍", "路上小心，播得开心",
	"老板大气，老板身体健康", "第一次发SC，支持一下", "今天的声音很好听",
	"下播了记得休息",
};
static const char *const SENTENCES[] = {
	"大家好，欢迎来到直播间。", "今天我们继续上次的内容。", "这个东西效果怎么样？",
	"我先看一下弹幕。", "谢谢老板的礼物。", "等一下我去倒杯水。",
	"这个角色强度还挺高的。", "有没有人想一起玩？", "刚刚那个地方我没看清，再来一遍。",
	"网络好像有点卡。", "我们休息五分钟马上回来。", "这首歌的名字叫什么来着？",
	"新来的朋友可以点个关注。", "今天的直播就到这里，晚安。", "我把画质调高一点。",
	"这个boss的机制其实很简单。",
};

static std::mt19937 &rng()
{
	thread_local std::mt19937 engine{std::random_device{}()};
	return engine;
}
static int between(int a, int b)
{
	return std::uniform_int_distribution<int>(a, b)(rng());
}
static bool chance(double probability)
{
	return std::bernoulli_distribution(probability)(rng());
}
template <size_t N> static const char *pick(const char *const (&pool)[N])
{
	return pool[(size_t)between(0, (int)N - 1)];
}
template <typename T, size_t N> static const T &pick(const T (&pool)[N])
{
	return pool[(size_t)between(0, (int)N - 1)];
}
static std::string random_id()
{
	char buf[17];
	for (char &c : buf)
		c = "0123456789abcdef"[between(0, 15)];
	return std::string(buf, sizeof(buf));
}

/* ------------------------------------------------------------ event builders */

/* Fields every danmaku event carries */
static json user()
{
	json d;
	d["uname"] = pick(NAMES);
	d["uface"] = "";
	d["open_id"] = random_id();
	d["isAnchor"] = chance(0.05);
	return d;
}
static json medal()
{
	json m;
	m["name"] = pick(MEDALS);
	m["level"] = between(1, 38);
	m["wearing"] = chance(0.6);
	return m;
}
static int guard_level()
{
	int roll = between(1, 100);
	if (roll <= 70)
		return 0;
	if (roll <= 90)
		return 3; /* 舰长 */
	if (roll <= 97)
		return 2; /* 提督 */
	return 1;         /* 总督 */
}

struct MockRoom {
	const char *id;
	const char *name;
};
/* These are synthetic providers, not entries in the user's link registry.
 * Alternate the two on a continuous stream so one page can preview a mix. */
static constexpr std::array<MockRoom, 2> ROOMS = {{{"test-main", "模拟主直播间"},
						  {"test-guest", "模拟嘉宾间"}}};
static size_t g_next_room = 0;

struct ScPending {
	std::string id;
	MockRoom room;
	Clock::time_point until;
};
/* Serialize synthetic output with stop/switch. A clear always follows all
 * in-flight test messages on the old channel, before any new messages. */
static std::mutex g_output_mtx;
static std::vector<ScPending> g_sc_live;

/* One random danmaku, published on `channel`. track_sc: retract super chats
 * after a while (worker only) */
static void emit_danmaku(bool track_sc, const std::string &channel)
{
	if (track_sc) {
		auto now = Clock::now();
		for (auto it = g_sc_live.begin(); it != g_sc_live.end();) {
			if (it->until > now) {
				++it;
				continue;
			}
			json del;
			del["cmd"] = "SUPER_CHAT_DEL";
			del["sc"]["msg_ids"] = json::array({it->id});
			bus().publish("danmaku", del.dump(), channel, true, it->room.id, it->room.name);
			it = g_sc_live.erase(it);
		}
	}

	const MockRoom &room = ROOMS[track_sc ? g_next_room++ % ROOMS.size() : 0];
	int roll = between(1, 100);
	json d = user();
	if (roll <= 60) {
		d["cmd"] = "DM";
		d["msg"] = pick(DANMAKU_TEXTS);
		d["guard_level"] = guard_level();
		d["fans_medal"] = medal();
		d["emoji_img_url"] = "";
	} else if (roll <= 75) {
		const Gift &g = pick(GIFTS);
		d["cmd"] = "GIFT";
		d["gift"]["name"] = g.name;
		d["gift"]["num"] = chance(0.7) ? 1 : between(2, 5);
		d["gift"]["price"] = g.price;
		d["gift"]["paid"] = g.paid;
	} else if (roll <= 85) {
		std::string id = "test-" + random_id();
		d["cmd"] = "SUPER_CHAT";
		d["sc"]["rmb"] = pick(SC_PRICES);
		d["sc"]["message"] = pick(SC_TEXTS);
		d["sc"]["msg_id"] = id;
		if (track_sc) {
			const auto ttl = std::chrono::seconds(between((int)SC_MIN_LIFE.count(),
								    (int)SC_MAX_LIFE.count()));
			g_sc_live.push_back({id, room, Clock::now() + ttl});
		}
	} else if (roll <= 90) {
		d["cmd"] = "GUARD";
		d["guard_level"] = between(1, 3);
		d["num"] = 1;
	} else {
		d["cmd"] = "LIKE";
		d["like_count"] = between(1, 8);
		d["fans_medal"] = medal();
	}
	bus().publish("danmaku", d.dump(), channel, true, room.id, room.name);
}

/* UTF-8: position of the start of the `count`-th character after `pos` */
static size_t advance_chars(const std::string &text, size_t pos, int count)
{
	while (count-- > 0 && pos < text.size()) {
		++pos;
		while (pos < text.size() && ((unsigned char)text[pos] & 0xC0) == 0x80)
			++pos;
	}
	return pos;
}

struct CaptionTrack {
	std::string sentence; /* empty: between two sentences */
	size_t pos = 0;
	int seq = 0; /* seq of the sentence in progress, from the shared allocator */
	int idle_steps = 0;
	bool final_pending = false;
};
static CaptionTrack g_track;

/* A caller's seq only groups a partial and its final on the same channel.
 * Never put an external sequence into the counter shared with real ASR. */
struct CustomSentence {
	int input_seq;
	int bus_seq;
};
static std::map<std::string, CustomSentence> g_custom_sentences;

/* Advance the caption track by one step. Returns true when an event is due.
 * Same shape as the ASR bridge: the partials of a sentence and its final all
 * carry the same seq. Caller holds g_output_mtx. */
static bool caption_step(std::string &phase, std::string &text, int &seq)
{
	CaptionTrack &t = g_track;
	if (t.final_pending) {
		t.final_pending = false;
		t.idle_steps = between(CAPTION_GAP_MIN, CAPTION_GAP_MAX);
		phase = "final";
		text = t.sentence;
		seq = t.seq;
		t.sentence.clear(); /* back to "between sentences" */
		return true;
	}
	if (t.idle_steps > 0) {
		--t.idle_steps;
		return false;
	}
	if (t.sentence.empty()) {
		t.sentence = pick(SENTENCES);
		t.pos = 0;
		t.seq = caption_seq_next();
	}
	t.pos = advance_chars(t.sentence, t.pos, between(1, 3));
	t.pos = std::min(t.pos, t.sentence.size());
	phase = "partial";
	text = t.sentence.substr(0, t.pos);
	seq = t.seq;
	if (t.pos >= t.sentence.size())
		t.final_pending = true; /* the final goes out on the next step */
	return true;
}

static void emit_caption_step(const std::string &channel)
{
	std::string phase, text;
	int seq = 0;
	if (!caption_step(phase, text, seq))
		return;
	json d;
	d["phase"] = phase;
	d["text"] = text;
	d["seq"] = seq;
	bus().publish("caption", d.dump(), channel, true);
}

/* One whole sentence, right now (one-shot callers) */
static void emit_caption_final(const std::string &channel, bool replace_partial)
{
	json d;
	if (replace_partial) {
		/* A shot on another channel must not reset the ongoing sentence. */
		g_track = {};
		g_track.idle_steps = between(CAPTION_GAP_MIN, CAPTION_GAP_MAX);
	}
	d["phase"] = "final";
	d["text"] = pick(SENTENCES);
	d["seq"] = caption_seq_next();
	bus().publish("caption", d.dump(), channel, true);
}

/* Only the matching kind and channel are cleared. Pages can preserve real
 * chat and captions even if test and real events have interleaved. */
static void clear_feed(TestFeed kind, const std::string &channel, bool reset_stream = true)
{
	if (kind == TestFeed::Caption) {
		if (reset_stream)
			g_track = {};
		if (channel.empty())
			g_custom_sentences.clear();
		else
			g_custom_sentences.erase(channel);
	} else if (reset_stream) {
		g_sc_live.clear();
		g_next_room = 0;
	}
	const json d = {{"kind", kind == TestFeed::Caption ? "caption" : "danmaku"}};
	bus().publish("test_clear", d.dump(), channel, true);
}

/* --------------------------------------------------------------- worker */

struct Feed {
	std::atomic<bool> running{false};
	std::string channel;
	Clock::time_point due{};
};
static Feed g_danmaku;
static Feed g_caption;
/* g_mtx guards the schedule and HTTP state snapshot. To change a target or
 * start/stop a feed take g_output_mtx first, then g_mtx. The scheduler never
 * waits for output with g_mtx held, and publishing does not hold g_mtx. */
static std::mutex g_mtx;
static std::condition_variable g_cv;
static bool g_quit = false;
static std::thread g_worker;

static bool any_running()
{
	return g_danmaku.running || g_caption.running;
}

/* Re-check after acquiring the output lock: the caller may have stopped or
 * redirected either stream between the timer waking and this lock. */
static void emit_due()
{
	std::lock_guard<std::mutex> output(g_output_mtx);
	bool danmaku, caption;
	{
		std::lock_guard<std::mutex> lock(g_mtx);
		const auto now = Clock::now();
		danmaku = g_danmaku.running && g_danmaku.due <= now;
		caption = g_caption.running && g_caption.due <= now;
		if (danmaku)
			g_danmaku.due = now + DANMAKU_EVERY;
		if (caption)
			g_caption.due = now + CAPTION_STEP;
	}
	if (danmaku)
		emit_danmaku(true, g_danmaku.channel);
	if (caption)
		emit_caption_step(g_caption.channel);
}

static void feed_loop()
{
	std::unique_lock<std::mutex> lock(g_mtx);
	for (;;) {
		if (g_quit)
			return;
		if (!any_running()) {
			g_cv.wait(lock, [] { return g_quit || any_running(); });
			continue;
		}
		auto now = Clock::now();
		Clock::time_point next = Clock::time_point::max();
		if (g_danmaku.running)
			next = std::min(next, g_danmaku.due);
		if (g_caption.running)
			next = std::min(next, g_caption.due);
		if (now < next) {
			/* returns early when a stream is started or stopped */
			g_cv.wait_until(lock, next);
			continue;
		}
		lock.unlock();
		emit_due();
		lock.lock();
	}
}

static Feed &feed_of(TestFeed kind)
{
	return kind == TestFeed::Caption ? g_caption : g_danmaku;
}

/* ----------------------------------------------------- custom test payloads */

namespace {
using Fields = std::initializer_list<std::string_view>;

void check_fields(const json &obj, Fields allowed, Fields extra = {})
{
	if (!obj.is_object())
		throw std::invalid_argument("测试数据必须是对象");
	for (auto it = obj.begin(); it != obj.end(); ++it) {
		const std::string_view key = it.key();
		if (std::find(allowed.begin(), allowed.end(), key) == allowed.end() &&
		    std::find(extra.begin(), extra.end(), key) == extra.end())
			throw std::invalid_argument("测试数据包含此消息类型不支持的字段");
	}
}

const json &required(const json &obj, const char *key)
{
	auto it = obj.find(key);
	if (it == obj.end())
		throw std::invalid_argument(std::string("测试数据缺少字段 ") + key);
	return *it;
}

std::string plain_text(const json &value, size_t limit)
{
	if (!value.is_string())
		throw std::invalid_argument("测试文本必须是字符串");
	const auto &text = value.get_ref<const std::string &>();
	if (text.size() > limit || text.find_first_not_of(' ') == std::string::npos)
		throw std::invalid_argument("测试文本不能为空且不得超过 " + std::to_string(limit) + " 字节");
	std::string lower(text);
	for (char &ch : lower) {
		const auto c = static_cast<unsigned char>(ch);
		if (c < 32 || c == 127 || ch == '<' || ch == '>' || ch == '\\')
			throw std::invalid_argument("测试文本只允许单行纯文本");
		if (ch >= 'A' && ch <= 'Z')
			ch = static_cast<char>(ch + ('a' - 'A'));
	}
	for (const char *prefix : {"//", "http:", "https:", "data:", "javascript:", "file:", "blob:", "ftp:", "ws:", "wss:"}) {
		if (lower.find(prefix) != std::string::npos)
			throw std::invalid_argument("测试文本不允许包含资源链接");
	}
	return text;
}

std::string token(const json &value)
{
	auto text = plain_text(value, 64);
	if (text.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") !=
	    std::string::npos)
		throw std::invalid_argument("测试 ID 仅允许英文字母、数字、下划线和短横线");
	return text;
}

int integer(const json &obj, const char *key, int low, int high, int fallback = -1)
{
	if (!obj.contains(key) && fallback >= 0)
		return fallback;
	const auto &v = required(obj, key);
	if (!v.is_number_integer() || v < low || v > high)
		throw std::invalid_argument(std::string("测试数值必须是范围内的整数：") + key);
	return v.get<int>();
}

bool flag(const json &obj, const char *key, bool fallback)
{
	if (!obj.contains(key))
		return fallback;
	const auto &v = obj.at(key);
	if (!v.is_boolean())
		throw std::invalid_argument(std::string("测试字段必须是布尔值：") + key);
	return v.get<bool>();
}

/* Build a fresh payload, including at nested levels. No resource, transport,
 * source or account fields can pass through from the request. */
json custom_danmaku(const json &input)
{
	const auto cmd = plain_text(required(input, "cmd"), 24);
	json d = {{"cmd", cmd}};
	const Fields common = {"cmd", "uname", "isAnchor", "open_id", "uface", "guard_level", "fans_medal"};
	if (cmd == "SUPER_CHAT_DEL") {
		check_fields(input, {"cmd", "sc"});
		const auto &sc = required(input, "sc");
		check_fields(sc, {"msg_ids"});
		const auto &ids = required(sc, "msg_ids");
		if (!ids.is_array() || ids.empty() || ids.size() > 32)
			throw std::invalid_argument("测试撤回消息请提供 1 到 32 个 ID");
		for (const auto &id : ids)
			d["sc"]["msg_ids"].push_back(token(id));
		return d;
	}

	if (cmd == "DM") {
		check_fields(input, common, {"msg", "emoji_img_url", "is_admin", "reply_uname"});
		if (input.contains("is_admin"))
			d["is_admin"] = flag(input, "is_admin", false);
		if (input.contains("reply_uname"))
			d["reply_uname"] = plain_text(input.at("reply_uname"), 96);
		d["msg"] = plain_text(required(input, "msg"), 2048);
		d["emoji_img_url"] = "";
	} else if (cmd == "GIFT") {
		check_fields(input, common, {"gift"});
		const auto &gift = required(input, "gift");
		check_fields(gift, {"name", "num", "price", "paid"});
		d["gift"] = {{"name", plain_text(required(gift, "name"), 96)},
			     {"num", integer(gift, "num", 1, 1000000, 1)},
			     {"price", integer(gift, "price", 0, 100000000, 0)},
			     {"paid", flag(gift, "paid", true)}};
	} else if (cmd == "SUPER_CHAT") {
		check_fields(input, common, {"sc"});
		const auto &sc = required(input, "sc");
		check_fields(sc, {"message", "rmb", "msg_id"});
		d["sc"] = {{"message", plain_text(required(sc, "message"), 2048)},
			   {"rmb", integer(sc, "rmb", 1, 1000000)},
			   {"msg_id", sc.contains("msg_id") ? token(sc.at("msg_id")) : "test-" + random_id()}};
	} else if (cmd == "GUARD") {
		check_fields(input, common, {"num"});
		d["num"] = integer(input, "num", 1, 1000000, 1);
	} else if (cmd == "LIKE") {
		check_fields(input, common, {"like_count"});
		d["like_count"] = integer(input, "like_count", 1, 1000000, 1);
	} else if (cmd == "ENTER") {
		check_fields(input, common);
	} else {
		throw std::invalid_argument("不支持此测试弹幕类型");
	}
	for (const char *field : {"uface", "emoji_img_url"}) {
		if (input.contains(field) && input.at(field) != "")
			throw std::invalid_argument("测试头像和表情地址必须为空字符串");
	}
	d["uname"] = input.contains("uname") ? plain_text(input.at("uname"), 96) : "测试观众";
	d["uface"] = "";
	d["open_id"] = input.contains("open_id") ? token(input.at("open_id")) : random_id();
	d["isAnchor"] = flag(input, "isAnchor", false);
	d["guard_level"] = cmd == "GUARD" ? integer(input, "guard_level", 1, 3) :
					    integer(input, "guard_level", 0, 3, 0);
	if (input.contains("fans_medal")) {
		const auto &m = input.at("fans_medal");
		check_fields(m, {"name", "level", "wearing"});
		d["fans_medal"] = {{"name", plain_text(required(m, "name"), 96)},
				   {"level", integer(m, "level", 0, 1000, 1)},
				   {"wearing", flag(m, "wearing", true)}};
	}
	return d;
}
} // namespace

/* --------------------------------------------------------------- API */

void test_feed_custom(TestFeed kind, const std::string &channel, const json &data)
{
	try {
		if (kind == TestFeed::Danmaku) {
			const auto body = custom_danmaku(data).dump();
			std::lock_guard<std::mutex> output(g_output_mtx);
			if (!g_quit)
				bus().publish("danmaku", body, channel, true, ROOMS[0].id, ROOMS[0].name);
			return;
		}
		if (kind != TestFeed::Caption)
			throw std::invalid_argument("仅支持测试弹幕和字幕");
		check_fields(data, {"phase", "text", "seq"});
		const auto text = plain_text(required(data, "text"), 2048);
		const std::string phase = data.contains("phase") ? plain_text(data.at("phase"), 7) : "final";
		if (phase != "partial" && phase != "final")
			throw std::invalid_argument("测试字幕阶段应为 partial 或 final");
		const int input_seq = integer(data, "seq", 1, 2147483647, 0);
		std::lock_guard<std::mutex> output(g_output_mtx);
		if (g_quit)
			return;
		const auto it = g_custom_sentences.find(channel);
		const int seq = it != g_custom_sentences.end() && it->second.input_seq == input_seq
					? it->second.bus_seq
					: caption_seq_next();
		const auto body = json{{"phase", phase}, {"text", text}, {"seq", seq}}.dump();
		if (phase == "partial")
			g_custom_sentences[channel] = {input_seq, seq};
		else
			g_custom_sentences.erase(channel);
		bus().publish("caption", body, channel, true);
	} catch (const json::exception &) {
		throw std::invalid_argument("测试消息格式或 UTF-8 编码有误");
	}
}

void test_feed_clear(TestFeed kind, const std::string &channel)
{
	std::lock_guard<std::mutex> output(g_output_mtx);
	if (!g_quit)
		clear_feed(kind, channel, false);
}

void test_feed_shot(TestFeed kind, const std::string &channel)
{
	std::lock_guard<std::mutex> output(g_output_mtx);
	if (g_quit)
		return;
	if (kind == TestFeed::Caption)
		emit_caption_final(channel, g_caption.running && g_caption.channel == channel);
	else
		emit_danmaku(false, channel);
}

bool test_feed_running(TestFeed kind)
{
	return feed_of(kind).running;
}

bool test_feed_set(TestFeed kind, bool on, const std::string &channel)
{
	std::lock_guard<std::mutex> output(g_output_mtx);
	Feed &f = feed_of(kind);
	bool clear;
	std::string old_channel;
	{
		std::lock_guard<std::mutex> lock(g_mtx);
		if (g_quit)
			return false;
		if (on && f.running && f.channel == channel)
			return true;

		/* An explicit stop with no stream also clears prior one-shot events. */
		clear = f.running || !on;
		old_channel = f.running ? f.channel : channel;
		if (on && !g_worker.joinable())
			g_worker = std::thread(feed_loop);
		f.channel = on ? channel : std::string();
		f.running = on;
		f.due = Clock::now();
	}
	if (clear)
		clear_feed(kind, old_channel);
	g_cv.notify_all();
	return on;
}

std::string test_feed_state()
{
	std::lock_guard<std::mutex> lock(g_mtx);
	json st;
	st["danmaku"] = {{"on", g_danmaku.running.load()}, {"ch", g_danmaku.channel}};
	st["caption"] = {{"on", g_caption.running.load()}, {"ch", g_caption.channel}};
	return st.dump();
}

void test_feed_shutdown()
{
	{
		std::lock_guard<std::mutex> output(g_output_mtx);
		bool danmaku, caption;
		{
			std::lock_guard<std::mutex> lock(g_mtx);
			if (g_quit)
				return;
			g_quit = true;
			danmaku = g_danmaku.running.exchange(false);
			caption = g_caption.running.exchange(false);
		}
		if (danmaku)
			clear_feed(TestFeed::Danmaku, g_danmaku.channel);
		if (caption)
			clear_feed(TestFeed::Caption, g_caption.channel);
	}
	g_cv.notify_all();
	if (g_worker.joinable())
		g_worker.join();
}

} // namespace livestage
