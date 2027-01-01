/* Isolated C++17 test. Only synthetic bus messages and a temporary directory.
 * Link src/core/bus.cpp and src/core/journal.cpp with Qt Core and nlohmann. */
#include "../../src/core/bus.hpp"
#include "../../src/core/journal.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>

#include <chrono>
#include <cstdio>
#include <thread>

namespace {
using namespace livestage;
using namespace std::chrono_literals;
using json = nlohmann::json;

struct Failure {
	int line;
};

#define CHECK(expr) do { if (!(expr)) throw Failure{__LINE__}; } while (false)

QByteArray read(const json &name)
{
	QFile file(QString::fromStdString(name.get<std::string>()));
	CHECK(file.open(QIODevice::ReadOnly));
	return file.readAll();
}

void run()
{
	QTemporaryDir temp;
	CHECK(temp.isValid());
	const auto root = temp.filePath(QStringLiteral("弹幕记录"));
	journal_start(root.toStdString());
	CHECK(!journal_status().at("enabled").get<bool>() && !journal_mark("disabled"));

	/* Recording can predate the journal. Repeated pause notifications must
	 * neither restart the clock nor count the paused time twice. */
	journal_recording(true, false, "X:/private/session-a.mkv");
	std::this_thread::sleep_for(30ms);
	journal_recording(true, true, "");
	const auto paused_at = journal_status().at("elapsedMs").get<int64_t>();
	CHECK(paused_at >= 20);
	journal_enable(true);
	journal_enable(true);
	bus().publish("status", "{}");
	bus().publish("caption", R"({"text":"off-topic"})");
	bus().publish("danmaku", R"({"cmd":"DM","msg":"test-feed"})", "", true);
	bus().publish_room(R"({"cmd":"DM","uname":"  =name","msg":"@abc,\"xyz\"\n下一行","sent_at_ms":12345,"open_id":"not-for-export","uface":"https://invalid.example"})",
			   "guest", "嘉宾", {"one", "two"}, "1001");
	std::this_thread::sleep_for(30ms);
	journal_recording(true, true, "X:/private/session-a.mkv");
	CHECK(journal_mark("高光"));
	CHECK(journal_status().at("elapsedMs") == paused_at);
	journal_recording(true, false, "");
	std::this_thread::sleep_for(20ms);
	bus().publish_room(R"({"cmd":"GIFT","gift":{"name":"花","paid":true,"num":3,"price":1500}})",
			   "guest", "嘉宾", {"one"}, "1001");
	journal_recording(true, true, "");
	journal_recording(true, true, "X:/private/session-b.mkv");
	bus().publish_room(R"({"cmd":"SUPER_CHAT","sc":{"rmb":30,"msg_id":"id1","message":"早上好"}})",
			   "main", "主场", {"one"}, "2002");
	bus().publish_room(R"({"cmd":"SUPER_CHAT_DEL","sc":{"msg_ids":["id1"]}})",
			   "main", "主场", {"one"}, "2002");
	bus().publish_room(R"({"cmd":"GUARD","guard_level":3,"num":2,"uname":"fixture-only"})",
			   "fixture", "模拟房间", {"one", "two"}, "3003", true);
	journal_recording(false, false, "");
	bus().publish_room(R"({"cmd":"DM","uname":"https://invalid.example","msg":"看这里 https://example.invalid/?CodeSign=private"})",
			   "main", "主场", {"one"});
	bus().publish_room(R"({"cmd":"LIKE","like_count":3})", "main", "主场", {"one"});
	CHECK(journal_mark("token=not-for-export"));
	journal_enable(false);
	CHECK(!journal_mark("disabled"));
	const auto status = journal_status();
	CHECK(status.at("count") == 9 && status.at("simulatedCount") == 1);
	CHECK(status.at("queued") == 0 && status.at("dropped") == 0 && status.at("error") == "");
	const auto csv = read(status.at("file"));
	const auto lines = read(status.at("jsonl"));
	CHECK(csv.startsWith("\xEF\xBB\xBF") && csv.count('\n') == 9 && lines.count('\n') == 8);
	CHECK(csv.contains("\"'=name\"") && csv.contains("\"'@abc,\"\"xyz\"\""));
	CHECK(!lines.contains("fixture-only") && !csv.contains("fixture-only"));
	CHECK(read(status.at("simulatedJsonl")).count('\n') == 1);
	CHECK(read(status.at("simulatedFile")).contains("fixture-only"));
	const auto rows = journal_recent(999);
	CHECK(rows.size() == 9 && journal_recent(0).empty() && journal_recent(1).front() == rows.back());
	CHECK(json::parse(lines.split('\n').first().toStdString()) == rows.at(0));
	CHECK(rows[0]["elapsedMs"] == paused_at && rows[0]["paused"] == true && rows[0]["sent_at_ms"] == 12345);
	CHECK(rows[0]["roomId"] == "1001" && rows[0]["providerId"] == "guest");
	CHECK(rows[1]["cmd"] == "MARK" && rows[1]["highlight"] == true && rows[1]["elapsedMs"] == paused_at);
	CHECK(rows[2]["amountCny"] == 4.5 && rows[2]["quantity"] == 3 && rows[2]["elapsedMs"] > paused_at);
	CHECK(rows[3]["segmentIndex"] == 2 && rows[3]["segmentMs"] == 0 && rows[3]["recordingFile"] == "session-b.mkv");
	CHECK(rows[3]["amountCny"] == 30 && rows[3]["scId"] == "id1" && rows[4]["scIds"][0] == "id1");
	CHECK(rows[5]["simulated"] == true && rows[5]["guardLevel"] == 3);
	CHECK(rows[6]["recording"] == false && rows[6]["elapsedMs"] == rows[6]["sessionMs"]);
	CHECK(rows[7]["quantity"] == 3 && rows[8]["highlight"] == true);
	const auto all = csv + lines + QByteArray::fromStdString(rows.dump());
	for (const auto *excluded : {"off-topic", "test-feed", "https://", "private", "not-for-export", "open_id"})
		CHECK(!all.contains(excluded));

	journal_enable(true);
	for (int i = 0; i < 210; ++i)
		CHECK(journal_mark(std::to_string(i)));
	journal_stop();
	CHECK(journal_status().at("file") != status.at("file"));
	CHECK(journal_status().at("count") == 210 && journal_recent(999).size() == 200);
	CHECK(journal_recent(999).front().at("content") == "10");
	CHECK(read(status.at("file")) == csv);

	/* A regular file cannot be used as a directory. Surface the error
	 * without truncating the first journal or silently falling back. */
	journal_start(status.at("file").get<std::string>());
	journal_enable(true);
	journal_stop();
	CHECK(journal_status().at("error") != "" && read(status.at("file")) == csv);
}
} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	try {
		run();
		std::puts("PASS journal: timeline, routing, redaction, CSV, JSONL, marks, limits and I/O errors");
		return 0;
	} catch (const Failure &e) {
		std::fprintf(stderr, "FAIL journal line %d\n", e.line);
	} catch (...) {
		std::fputs("FAIL journal unexpected exception\n", stderr);
	}
	livestage::journal_stop();
	return 1;
}
