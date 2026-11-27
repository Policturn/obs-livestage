/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Synthetic bus traffic for checking templates and
 * skins without a live room: a random danmaku every couple of seconds, and a
 * caption track that grows partial by partial before each final.
 * Every event has exactly the shape the bridges produce.
 */
#include "test-feed.hpp"

#include "../caption/caption-manager.hpp"
#include "bus.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <random>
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
	"玲玲", "黑炎", "深海少女", "小电视", "阿伟", "拓海", "Lumine",
	"海带塔_Hopeful", "麻瓜Muggle", "椅子_Official", "DoodleBear", "空条承太郎",
	"Rick", "星野", "桃桃", "雾雨",
};
static const char *const MEDALS[] = {
	"門电路", "玲喵", "非門", "深海", "小电视", "電波",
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

struct ScPending {
	std::string id;
	std::string channel; /* retraction goes where the super chat went */
	Clock::time_point until;
};
/* The feed worker and one-shot callers share the next two */
static std::vector<ScPending> g_sc_live;
static std::mutex g_state_mtx;

/* One random danmaku, published on `channel`. track_sc: retract super chats
 * after a while (worker only) */
static void emit_danmaku(bool track_sc, const std::string &channel)
{
	if (track_sc) {
		std::map<std::string, std::vector<std::string>> expired;
		{
			std::lock_guard<std::mutex> lock(g_state_mtx);
			auto now = Clock::now();
			for (auto it = g_sc_live.begin(); it != g_sc_live.end();) {
				if (it->until <= now) {
					expired[it->channel].push_back(it->id);
					it = g_sc_live.erase(it);
				} else {
					++it;
				}
			}
		}
		for (auto &[ch, ids] : expired) {
			json del;
			del["cmd"] = "SUPER_CHAT_DEL";
			del["sc"]["msg_ids"] = ids;
			bus().publish("danmaku", del.dump(), ch);
		}
	}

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
		std::string id = std::to_string(between(100000, 999999999));
		d["cmd"] = "SUPER_CHAT";
		d["sc"]["rmb"] = pick(SC_PRICES);
		d["sc"]["message"] = pick(SC_TEXTS);
		d["sc"]["msg_id"] = id;
		if (track_sc) {
			std::lock_guard<std::mutex> lock(g_state_mtx);
			g_sc_live.push_back({id, channel,
					     Clock::now() +
						     std::chrono::seconds(between(
							     (int)SC_MIN_LIFE.count(),
							     (int)SC_MAX_LIFE.count()))});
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
	bus().publish("danmaku", d.dump(), channel);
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

/* Advance the caption track by one step. Returns true when an event is due.
 * Same shape as the ASR bridge: the partials of a sentence and its final all
 * carry the same seq. Caller holds g_state_mtx. */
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
	bool due;
	{
		std::lock_guard<std::mutex> lock(g_state_mtx);
		due = caption_step(phase, text, seq);
	}
	if (!due)
		return;
	json d;
	d["phase"] = phase;
	d["text"] = text;
	d["seq"] = seq;
	bus().publish("caption", d.dump(), channel);
}

/* One whole sentence, right now (one-shot callers) */
static void emit_caption_final(const std::string &channel)
{
	json d;
	{
		std::lock_guard<std::mutex> lock(g_state_mtx);
		/* whatever sentence was in progress is dropped, the stream goes on after this one */
		g_track.sentence.clear();
		g_track.pos = 0;
		g_track.final_pending = false;
		g_track.idle_steps = between(CAPTION_GAP_MIN, CAPTION_GAP_MAX);
		d["phase"] = "final";
		d["text"] = pick(SENTENCES);
		d["seq"] = caption_seq_next();
	}
	bus().publish("caption", d.dump(), channel);
}

/* --------------------------------------------------------------- worker */

struct Feed {
	std::atomic<bool> running{false};
	std::string channel; /* guarded by g_mtx */
	Clock::time_point due{};
};
static Feed g_danmaku;
static Feed g_caption;
static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::atomic<bool> g_quit{false};
static std::thread g_worker;

static bool any_running()
{
	return g_danmaku.running || g_caption.running;
}

/* One worker paces both streams. Publishing happens with the mutex released:
 * a template page that stops reading must not hold up the other stream. */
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
		bool danmaku = g_danmaku.running && g_danmaku.due <= now;
		bool caption = g_caption.running && g_caption.due <= now;
		/* never burst to catch up after a late tick */
		std::string danmaku_channel, caption_channel;
		if (danmaku) {
			g_danmaku.due = now + DANMAKU_EVERY;
			danmaku_channel = g_danmaku.channel;
		}
		if (caption) {
			g_caption.due = now + CAPTION_STEP;
			caption_channel = g_caption.channel;
		}

		lock.unlock();
		if (danmaku)
			emit_danmaku(true, danmaku_channel);
		if (caption)
			emit_caption_step(caption_channel);
		lock.lock();
	}
}

static Feed &feed_of(TestFeed kind)
{
	return kind == TestFeed::Caption ? g_caption : g_danmaku;
}

/* --------------------------------------------------------------- API */

void test_feed_shot(TestFeed kind, const std::string &channel)
{
	if (kind == TestFeed::Caption)
		emit_caption_final(channel);
	else
		emit_danmaku(false, channel);
}

bool test_feed_running(TestFeed kind)
{
	return feed_of(kind).running;
}

bool test_feed_set(TestFeed kind, bool on, const std::string &channel)
{
	Feed &f = feed_of(kind);
	{
		std::lock_guard<std::mutex> lock(g_mtx);
		if (on) {
			if (!g_quit && (!f.running || f.channel != channel)) {
				f.running = true;
				f.channel = channel;
				f.due = Clock::now(); /* first event right away */
			}
		} else {
			f.running = false;
		}
		if (any_running() && !g_worker.joinable())
			g_worker = std::thread(feed_loop);
	}
	g_cv.notify_all();
	return f.running;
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
		std::lock_guard<std::mutex> lock(g_mtx);
		g_quit = true;
		g_danmaku.running = false;
		g_caption.running = false;
	}
	g_cv.notify_all();
	if (g_worker.joinable())
		g_worker.join();
}

} // namespace livestage
