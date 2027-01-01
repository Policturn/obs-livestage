/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Timeline uses a monotonic clock. The wall clock
 * and the provider's optional send time are for cross-checking only. */
#include "journal.hpp"
#include "bus.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace livestage {
namespace {

using json = nlohmann::json;
using Millis = int64_t;
constexpr size_t QUEUE_MAX = 2048;
constexpr size_t EVENT_BYTES_MAX = 64 * 1024;
constexpr size_t QUEUE_BYTES_MAX = 8 * 1024 * 1024;
constexpr int RECENT_MAX = 200;

Millis now_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

std::string timecode(Millis ms)
{
	return QStringLiteral("%1:%2:%3.%4")
		.arg(ms / 3600000, 2, 10, QChar('0'))
		.arg(ms / 60000 % 60, 2, 10, QChar('0'))
		.arg(ms / 1000 % 60, 2, 10, QChar('0'))
		.arg(ms % 1000, 3, 10, QChar('0'))
		.toStdString();
}

/* Only explicit fields below reach output. Never keep arbitrary event data,
 * avatar URLs, user IDs, credentials or diagnostic bodies in journal files. */
std::string clean(QString value, int max_chars = 1024)
{
	static const QRegularExpression secret(
		QStringLiteral(R"((?:[a-z][a-z0-9+.-]{0,15}://|//[a-z0-9]|www\.|huixinghao\.cn|b23\.tv|sk-[a-z0-9_.-]{6,}|bearer\s+|(?:api[_ -]?key|token|secret|codeSign|authorization|access[_-]?key)\s*[:=]))"),
		QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression controls(QStringLiteral(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}])"));
	value.replace(controls, QStringLiteral(" "));
	if (secret.match(value).hasMatch())
		return "【已隐藏】";
	return value.trimmed().left(max_chars).toStdString();
}

const json &field(const json &object, const char *key)
{
	static const json missing;
	auto it = object.find(key);
	return it == object.end() ? missing : *it;
}

std::string text(const json &object, const char *key, int max_chars = 1024)
{
	const auto &value = field(object, key);
	return value.is_string() ? clean(QString::fromStdString(value.get<std::string>()), max_chars) : "";
}

int64_t integer(const json &value, int64_t fallback = 0)
{
	if (value.is_number_integer() && value >= 0 && value <= INT64_MAX)
		return value.get<int64_t>();
	return fallback;
}

struct Timeline {
	bool recording = false;
	bool paused = false;
	Millis start = 0;
	Millis paused_at = 0;
	Millis paused_total = 0;
	Millis segment_start = 0; /* position on the recording timeline */
	int segment = 0;
	std::string file;

	Millis position(Millis tick) const { return (paused ? paused_at : tick) - start - paused_total; }

	void update(bool active, bool pause, const std::string &name, Millis tick)
	{
		if (!active) {
			*this = {};
			return;
		}
		if (!recording) {
			start = tick;
			segment = 1;
			recording = true;
		}
		if (paused != pause) {
			if (pause)
				paused_at = tick;
			else
				paused_total += tick - paused_at;
			paused = pause;
		}
		if (!name.empty() && name != file) {
			if (!file.empty()) {
				++segment;
				segment_start = position(tick);
			}
			file = name;
		}
	}
};

struct Stamp {
	Millis wall;
	Millis session;
	Millis elapsed;
	Millis segment;
	int index;
	bool recording;
	bool paused;
	std::string file;

	json fields() const
	{
		return {{"recording", recording},
			{"paused", paused},
			{"recordingFile", file},
			{"sessionMs", session},
			{"elapsedMs", elapsed},
			{"recordingMs", recording ? json(elapsed) : json(nullptr)},
			{"timecode", timecode(elapsed)},
			{"segmentIndex", index},
			{"segmentMs", recording ? json(segment) : json(nullptr)},
			{"segmentTimecode", recording ? timecode(segment) : ""}};
	}
};

struct Pending {
	Stamp stamp;
	bool mark;
	std::string payload;
};

struct State {
	std::mutex mutex;
	std::condition_variable ready;
	Timeline clock;
	Millis session_start = 0;
	Millis session_end = 0;
	bool enabled = false;
	QString directory;
	QString session_dir;
	std::string error;
	std::deque<Pending> queue;
	size_t pending_bytes = 0;
	bool writing = false;
	std::deque<json> recent;
	uint64_t count = 0;
	uint64_t simulated = 0;
	uint64_t dropped = 0;

	Stamp stamp() const
	{
		const auto tick = now_ms();
		const auto session = !session_start ? 0 : (session_end ? session_end : tick) - session_start;
		const auto elapsed = clock.recording ? clock.position(tick) : session;
		return {QDateTime::currentMSecsSinceEpoch(), session, elapsed, elapsed - clock.segment_start,
			clock.segment, clock.recording, clock.paused, clock.file};
	}
};

State state;
std::mutex lifecycle; /* only for start, stop and enable, never taken by the writer or bus */
std::unique_ptr<BusSubscription> subscription;
std::thread writer;

/* The bus callback does no disk I/O, data formatting, or server calls.
 * The queue contains transient transport envelopes only, bounded in both
 * bytes and count. No unfiltered record is ever exposed through recent(). */
bool enqueue(const std::string &input, bool mark)
{
	std::lock_guard<std::mutex> lock(state.mutex);
	if (!state.enabled)
		return false;
	if (input.size() > EVENT_BYTES_MAX || state.queue.size() >= QUEUE_MAX ||
	    state.pending_bytes + input.size() > QUEUE_BYTES_MAX) {
		++state.dropped;
		return false;
	}
	state.queue.push_back({state.stamp(), mark, input});
	state.pending_bytes += input.size();
	state.ready.notify_one();
	return true;
}

/* Whitelist every exported field. Unknown event payloads are deliberately
 * not exported. Currency is CNY: one paid gift coin is 1/1000 yuan. */
json make_row(const Pending &item)
{
	json event;
	if (!item.mark) {
		event = json::parse(item.payload, nullptr, false);
		if (field(event, "type") != "danmaku" || field(event, "test") == true)
			return nullptr;
	}
	const auto &d = field(event, "data");
	const auto &p = field(event, "provider");
	const auto cmd = item.mark ? std::string("MARK") : text(d, "cmd", 32);
	std::string content, kind, gift_name, sc_id;
	bool highlight = false;
	json amount = nullptr, ids = json::array();
	int64_t quantity = 1;
	const auto guard = integer(field(d, "guard_level"));
	if (item.mark) {
		kind = "手动标记";
		content = clean(QString::fromStdString(item.payload));
		highlight = true;
	} else if (cmd == "DM") {
		kind = "弹幕";
		content = text(d, "msg");
	} else if (cmd == "GIFT") {
		kind = "礼物";
		const auto &gift = field(d, "gift");
		gift_name = text(gift, "name", 120);
		quantity = integer(field(gift, "num"), 1);
		content = gift_name + " × " + std::to_string(quantity);
		if (field(gift, "paid") == true) {
			const auto price = integer(field(gift, "price"), -1);
			if (price >= 0)
				amount = static_cast<double>(price) * static_cast<double>(quantity) / 1000.;
			highlight = true;
		} else if (field(gift, "paid") == false) {
			amount = 0;
		}
	} else if (cmd == "SUPER_CHAT") {
		kind = "醒目留言";
		const auto &sc = field(d, "sc");
		sc_id = text(sc, "msg_id", 80);
		content = text(sc, "message");
		const auto &rmb = field(sc, "rmb");
		if (rmb.is_number() && rmb >= 0 && std::isfinite(rmb.get<double>()))
			amount = rmb;
		highlight = true;
	} else if (cmd == "SUPER_CHAT_DEL") {
		kind = "撤回醒目留言";
		const auto &removed = field(field(d, "sc"), "msg_ids");
		if (removed.is_array()) {
			for (const auto &value : removed) {
				if (ids.size() >= 100)
					break;
				if (value.is_string())
					ids.push_back(clean(QString::fromStdString(value.get<std::string>()), 80));
			}
		}
		quantity = static_cast<int64_t>(ids.size());
		content = kind;
	} else if (cmd == "GUARD") {
		kind = "上舰";
		quantity = integer(field(d, "num"), 1);
		content = guard == 1 ? "总督" : guard == 2 ? "提督" : guard == 3 ? "舰长" : "大航海";
		highlight = true;
	} else if (cmd == "LIKE") {
		kind = "点赞";
		quantity = integer(field(d, "like_count"), 1);
		content = kind;
	} else if (cmd == "ENTER") {
		kind = content = "进入直播间";
	} else if (cmd == "LIVE_START") {
		kind = "开播";
		content = text(d, "title");
	} else if (cmd == "LIVE_END") {
		kind = content = "下播";
	} else {
		return nullptr;
	}
	const auto local = QDateTime::fromMSecsSinceEpoch(item.stamp.wall);
	const auto sent = integer(field(d, "sent_at_ms"));
	auto row = item.stamp.fields();
	row.update(json{{"utc", local.toUTC().toString(Qt::ISODateWithMs).toStdString()},
			{"local", local.toOffsetFromUtc(local.offsetFromUtc()).toString(Qt::ISODateWithMs).toStdString()},
			{"ts", item.stamp.wall},
			{"sent_at_ms", sent ? json(sent) : json(nullptr)},
			{"providerId", text(p, "id", 96)},
			{"roomId", text(p, "roomId", 64)},
			{"room", text(p, "name", 128)},
			{"cmd", cmd},
			{"kind", kind},
			{"nickname", text(d, "uname", 128)},
			{"content", content},
			{"quantity", quantity},
			{"amountCny", amount},
			{"giftName", gift_name},
			{"guardLevel", guard},
			{"scId", sc_id},
			{"scIds", std::move(ids)},
			{"highlight", highlight},
			{"simulated", field(p, "simulated") == true}});
	return row;
}

struct Column {
	const char *key;
	const char *label;
};

constexpr Column columns[] = {
	{"timecode", "剪辑时间码"}, {"segmentTimecode", "分段时间码"}, {"recordingFile", "录制文件"},
	{"paused", "录制暂停"}, {"highlight", "醒目标记"}, {"kind", "互动类型"}, {"room", "直播间"},
	{"nickname", "昵称"}, {"content", "内容"}, {"quantity", "数量"}, {"amountCny", "金额（元）"},
	{"local", "本地时间"}, {"utc", "UTC时间"}, {"ts", "接收时间戳（毫秒）"}, {"sent_at_ms", "发送时间戳（毫秒）"},
	{"recording", "录制中"}, {"recordingMs", "录制毫秒"}, {"segmentIndex", "分段序号"},
	{"segmentMs", "分段毫秒"}, {"sessionMs", "会话毫秒"}, {"providerId", "来源标识"},
	{"roomId", "房间号"}, {"cmd", "事件"}, {"scId", "醒目留言编号"}, {"scIds", "撤回编号"},
	{"simulated", "模拟数据"},
};

QByteArray csv_line(const json *row)
{
	QByteArray line;
	for (const auto &column : columns) {
		if (!line.isEmpty())
			line += ',';
		QByteArray cell;
		if (!row) {
			cell = column.label;
		} else {
			const auto &v = row->at(column.key);
			if (v.is_boolean()) {
				cell = v == true ? "是" : "否";
			} else if (v.is_string()) {
				const auto str = QString::fromStdString(v.get<std::string>());
				cell = str.toUtf8();
				/* Quoting alone does not prevent formula interpretation by Excel. */
				const auto trimmed = str.trimmed();
				if (!trimmed.isEmpty() && QStringLiteral("=+-@＝＋－＠").contains(trimmed.front()))
					cell.prepend('\'');
			} else if (!v.is_null()) {
				cell = QByteArray::fromStdString(v.dump());
			}
		}
		cell.replace("\"", "\"\"");
		line += '"';
		line += cell;
		line += '"';
	}
	line += "\r\n";
	return line;
}

struct Output {
	QFile csv, jsonl;

	bool open(const QString &base)
	{
		csv.setFileName(base + ".csv");
		jsonl.setFileName(base + ".jsonl");
		const auto flags = QIODevice::WriteOnly | QIODevice::NewOnly;
		if (!csv.open(flags) || !jsonl.open(flags))
			return false;
		const auto header = QByteArray("\xEF\xBB\xBF", 3) + csv_line(nullptr);
		return csv.write(header) == header.size() && csv.flush();
	}

	bool append(const json &row)
	{
		const auto c = csv_line(&row);
		const auto j = QByteArray::fromStdString(row.dump()) + '\n';
		const auto before_c = csv.pos(), before_j = jsonl.pos();
		if (csv.write(c) == c.size() && jsonl.write(j) == j.size() && csv.flush() && jsonl.flush())
			return true;
		/* Keep the pair aligned after an I/O failure whenever the device allows it. */
		csv.resize(before_c);
		jsonl.resize(before_j);
		return false;
	}
};

void fail(const char *error)
{
	std::lock_guard<std::mutex> lock(state.mutex);
	state.error = error;
	state.enabled = false;
	state.session_end = now_ms();
	state.dropped += state.queue.size() + static_cast<size_t>(state.writing);
	state.writing = false;
	state.pending_bytes = 0;
	state.queue.clear();
}

void write_loop(const QString &directory)
{
	Output live, simulated;
	if (!QDir().mkpath(directory) || !live.open(directory + "/events")) {
		fail("无法创建弹幕记录文件，请检查目录与写入权限");
		return;
	}
	for (;;) {
		Pending item;
		{
			std::unique_lock<std::mutex> lock(state.mutex);
			state.ready.wait(lock, [] { return !state.enabled || !state.queue.empty(); });
			if (state.queue.empty())
				return;
			item = std::move(state.queue.front());
			state.queue.pop_front();
			state.pending_bytes -= item.payload.size();
			state.writing = true;
		}
		auto row = make_row(item);
		bool mock = !row.is_null() && row.at("simulated") == true;
		if (mock && !simulated.csv.isOpen() && !simulated.open(directory + "/simulated")) {
			fail("无法创建隔离的模拟记录文件，请检查目录与写入权限");
			return;
		}
		if (!row.is_null() && !(mock ? simulated : live).append(row)) {
			fail("弹幕记录写入失败，请检查可用空间和目录权限");
			return;
		}
		std::lock_guard<std::mutex> lock(state.mutex);
		state.writing = false;
		if (!row.is_null()) {
			++state.count;
			if (mock)
				++state.simulated;
			state.recent.emplace_back(std::move(row));
			if (state.recent.size() > RECENT_MAX)
				state.recent.pop_front();
		}
	}
}

/* Caller holds lifecycle. Release the queue lock before unsubscribing and
 * joining: a publisher may already be approaching enqueue(). */
void finish_session()
{
	{
		std::lock_guard<std::mutex> lock(state.mutex);
		if (state.enabled)
			state.session_end = now_ms();
		state.enabled = false;
	}
	state.ready.notify_one();
	subscription.reset();
	if (writer.joinable())
		writer.join();
}

} // namespace

void journal_start(const std::string &directory)
{
	std::lock_guard<std::mutex> guard(lifecycle);
	finish_session();
	std::lock_guard<std::mutex> lock(state.mutex);
	state.directory = QDir::fromNativeSeparators(QString::fromStdString(directory));
	state.session_dir.clear();
	state.session_start = state.session_end = 0;
	state.recent.clear();
	state.count = state.simulated = state.dropped = 0;
	state.error.clear();
	if (state.directory.isEmpty() || !QDir::isAbsolutePath(state.directory))
		state.error = "请选择有效的弹幕记录绝对目录";
}

void journal_stop()
{
	std::lock_guard<std::mutex> guard(lifecycle);
	finish_session();
	std::lock_guard<std::mutex> lock(state.mutex);
	state.clock = {};
}

void journal_enable(bool enabled)
{
	std::lock_guard<std::mutex> guard(lifecycle);
	if (!enabled) {
		finish_session();
		return;
	}
	{
		std::lock_guard<std::mutex> lock(state.mutex);
		if (state.enabled)
			return;
		if (state.directory.isEmpty() || !QDir::isAbsolutePath(state.directory)) {
			state.error = "请选择有效的弹幕记录绝对目录";
			return;
		}
	}
	finish_session(); /* collect a previous writer that failed */
	const auto suffix = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd/HHmmss-zzz-")) +
			    QUuid::createUuid().toString(QUuid::Id128).left(10);
	QString directory;
	{
		std::lock_guard<std::mutex> lock(state.mutex);
		directory = state.session_dir = QDir(state.directory).filePath(suffix);
		state.session_start = now_ms();
		state.session_end = 0;
		state.recent.clear();
		state.count = state.simulated = state.dropped = 0;
		state.error.clear();
		state.enabled = true;
	}
	try {
		subscription = bus().subscribe([](const std::string &event) {
			if (event.find("\"type\":\"danmaku\"") != std::string::npos)
				enqueue(event, false);
		}, "");
		writer = std::thread([directory] {
			try {
				write_loop(directory);
			} catch (...) {
				fail("弹幕记录写入异常，请检查文件后重新开启");
			}
		});
	} catch (...) {
		subscription.reset();
		fail("无法启动弹幕记录线程");
	}
}

void journal_recording(bool active, bool paused, const std::string &file)
{
	auto filename = QString::fromStdString(file);
	filename.replace('\\', '/');
	const auto name = filename.contains("://") ? std::string() : clean(QFileInfo(filename).fileName(), 255);
	std::lock_guard<std::mutex> lock(state.mutex);
	state.clock.update(active, paused, name, now_ms());
}

json journal_status()
{
	std::lock_guard<std::mutex> lock(state.mutex);
	const auto path = [](const char *name) {
		return state.session_dir.isEmpty() ? std::string() : (state.session_dir + name).toStdString();
	};
	auto status = state.stamp().fields();
	status.update(json{{"enabled", state.enabled},
			   {"directory", state.directory.toStdString()},
			   {"sessionDirectory", state.session_dir.toStdString()},
			   {"file", path("/events.csv")},
			   {"jsonl", path("/events.jsonl")},
			   {"simulatedFile", state.simulated ? path("/simulated.csv") : ""},
			   {"simulatedJsonl", state.simulated ? path("/simulated.jsonl") : ""},
			   {"count", state.count},
			   {"simulatedCount", state.simulated},
			   {"dropped", state.dropped},
			   {"queued", state.queue.size() + static_cast<size_t>(state.writing)},
			   {"error", state.error}});
	return status;
}

json journal_recent(int limit)
{
	json out = json::array();
	if (limit <= 0)
		return out;
	std::lock_guard<std::mutex> lock(state.mutex);
	size_t start = state.recent.size() > static_cast<size_t>(limit) ? state.recent.size() - limit : 0;
	for (size_t i = start; i < state.recent.size(); ++i)
		out.push_back(state.recent[i]);
	return out;
}

bool journal_mark(const std::string &note)
{
	return enqueue(note, true);
}

} // namespace livestage
