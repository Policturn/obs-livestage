/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Standalone Windows configuration regression.
 * Compile both this file and config.cpp with LIVESTAGE_CONFIG_TEST, no OBS.
 */
#ifndef LIVESTAGE_CONFIG_TEST
#error Define LIVESTAGE_CONFIG_TEST for the isolated configuration test target.
#endif

#include "../../src/core/config.hpp"

#include <nlohmann/json.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <windows.h>

#include <cstdio>

namespace livestage {
/* Only defined in the test build. Linking a production config.cpp fails. */
QString use_test_directory(const QTemporaryDir &dir);
} // namespace livestage

namespace {

using namespace livestage;
using json = nlohmann::json;

struct Failure {
	int line;
};

static void require(bool condition, int line)
{
	if (!condition)
		throw Failure{line};
}

#define CHECK(condition) require((condition), __LINE__)

static void replace_fixture(const QString &path, const QByteArray &bytes)
{
	QFile file(path);
	CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
	CHECK(file.write(bytes) == bytes.size());
	CHECK(file.flush());
}

static QByteArray read_fixture(const QString &path)
{
	QFile file(path);
	CHECK(file.open(QIODevice::ReadOnly));
	QByteArray bytes = file.readAll();
	CHECK(file.error() == QFileDevice::NoError);
	return bytes;
}

static void run()
{
	Config &cfg = Config::get();
	CHECK(!cfg.load()); /* No directory yet, and no fallback to an OBS path. */
	CHECK(!shared_key_present());
	QTemporaryDir temp(QDir::temp().filePath(QStringLiteral("livestage-config-XXXXXX")));
	CHECK(temp.isValid());
	const QString path = use_test_directory(temp);
	CHECK(!path.isEmpty() && path.startsWith(temp.path() + '/'));
	CHECK(cfg.load() && cfg.writable());
	CHECK(cfg.server_port() == 17321 && cfg.template_dirs().empty());
	CHECK(!cfg.snapshot().speech.configured && !cfg.snapshot().speech.enabled);
	CHECK(!cfg.control_flags().at("enabled") && cfg.control_flags().at("live_lock"));
	CHECK(!QFile::exists(path));
	CHECK(cfg.update([](Settings &s) { s.server_port = 17331; }));
	CHECK(QFile::exists(path));

	/* The previous plugin wrote an OBS array of {"dir": "..."} objects. */
	const QByteArray legacy = R"({"server_port":17341,"template_dirs":[{"dir":"X:/模拟/模板"}]})";
	replace_fixture(path, legacy);
	CHECK(cfg.load() && cfg.server_port() == 17341);
	CHECK(cfg.template_dirs().size() == 1 && cfg.template_dirs()[0] == "X:/模拟/模板");
	CHECK(read_fixture(path) == legacy); /* no rewrite on load */

	const std::string link_a = "https://alpha.invalid/room?sample=first";
	const std::string link_b = "https://bravo.invalid/room?sample=second";
	const std::string key = "synthetic-test-only";
	bool old_snapshot_visible = false;
	CHECK(cfg.update([&](Settings &s) {
		s.rooms = {{"room_a", "第一间", link_a}, {"room_b", "第二间", link_b}};
		s.speech = {true, key, "虚拟麦克风", 0, true};
		s.control["auto_record"] = true;
		s.control["sources"] = true;
		old_snapshot_visible = cfg.snapshot().rooms.empty();
	}));
	CHECK(old_snapshot_visible);

	const QByteArray stored = read_fixture(path);
	CHECK(!stored.contains(key.c_str()));
	CHECK(!stored.contains(link_a.c_str()) && !stored.contains(link_b.c_str()));
	const auto doc = json::parse(stored.toStdString());
	CHECK(doc.at("schema") == 2 && doc.at("rooms").size() == 2);
	CHECK(!doc.at("rooms")[0].at("link_dpapi").get<std::string>().empty());
	CHECK(!doc.at("speech").at("key_dpapi").get<std::string>().empty());
	{
		const auto credential = QFileInfo(path).dir().filePath(QStringLiteral("stella.key"));
		const auto independent = cfg.snapshot().speech;
		CHECK(cfg.update([](Settings &s) {
			s.speech.shared_key = true;
			s.speech.key = "sk-test-placeholder-local-only";
		}));
		const auto blob = json::parse(read_fixture(path).toStdString()).at("speech").at("key_dpapi").get<std::string>();
		QFile f(credential);
		CHECK(f.open(QIODevice::WriteOnly | QIODevice::NewOnly));
		CHECK(f.write(QByteArray::fromBase64(QByteArray::fromStdString(blob))) > 0);
		f.close();
		CHECK(cfg.update([](Settings &s) { s.speech.key.clear(); }));
		CHECK(cfg.load() && cfg.snapshot().speech.shared_key && cfg.snapshot().speech.key.empty());
		std::string recovered;
		CHECK(shared_key_present() && read_shared_key(recovered) && recovered == "sk-test-placeholder-local-only");
		CHECK(f.remove());
		CHECK(!read_shared_key(recovered) && recovered.empty());
		CHECK(cfg.update([&](Settings &s) { s.speech = independent; }));
	}

	/* Clear the in-memory copy so the test really depends on decrypting. */
	replace_fixture(path, legacy);
	CHECK(cfg.load() && cfg.snapshot().rooms.empty());
	replace_fixture(path, stored);
	CHECK(cfg.load());
	const auto roundtrip = cfg.snapshot();
	CHECK(roundtrip.control.at("auto_record") && roundtrip.control.at("sources") && !roundtrip.control.at("enabled"));
	CHECK(roundtrip.rooms.size() == 2);
	CHECK(roundtrip.rooms[0].id == "room_a" && roundtrip.rooms[0].link == link_a);
	CHECK(roundtrip.rooms[1].name == "第二间" && roundtrip.rooms[1].link == link_b);
	CHECK(roundtrip.speech.configured && roundtrip.speech.enabled);
	CHECK(roundtrip.speech.key == key && roundtrip.speech.source == "虚拟麦克风");
	CHECK(roundtrip.speech.threshold == 0 && roundtrip.server_port == 17341);
	CHECK(roundtrip.template_dirs.size() == 1 && roundtrip.template_dirs[0] == "X:/模拟/模板");

	/* Reject invalid edits and a Windows file replacement denied by a reader. */
	CHECK(!cfg.update([](Settings &s) { s.rooms[1].id = s.rooms[0].id; }));
	CHECK(!cfg.update([](Settings &s) { s.speech.threshold = 8001; }));
	HANDLE reader = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ,
				    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	CHECK(reader != INVALID_HANDLE_VALUE);
	const bool wrote = cfg.update([](Settings &s) { s.server_port = 17401; });
	CloseHandle(reader);
	CHECK(!wrote && cfg.server_port() == 17341 && read_fixture(path) == stored);
	CHECK(cfg.snapshot().rooms[1].id == "room_b" && cfg.snapshot().speech.threshold == 0);

	auto reject = [&](const QByteArray &bad) {
		replace_fixture(path, bad);
		CHECK(!cfg.update([](Settings &s) { s.server_port = 17402; })); /* externally changed */
		CHECK(!cfg.load() && !cfg.writable());
		CHECK(!cfg.update([](Settings &s) { s.rooms.clear(); }));
		CHECK(cfg.snapshot().rooms.size() == 2 && cfg.server_port() == 17341);
		CHECK(read_fixture(path) == bad);
		replace_fixture(path, stored);
		CHECK(cfg.load() && cfg.writable());
	};
	reject(QByteArray());
	reject("{");
	auto bad = doc;
	bad["speech"]["key_dpapi"] = "not base64";
	reject(QByteArray::fromStdString(bad.dump()));
	bad = doc;
	bad["rooms"][0]["link_dpapi"] = QByteArray("not a DPAPI blob").toBase64().toStdString();
	reject(QByteArray::fromStdString(bad.dump()));
	bad = doc;
	bad["schema"] = 999;
	reject(QByteArray::fromStdString(bad.dump()));

	CHECK(cfg.update([](Settings &s) {
		s.rooms.clear();
		s.speech = {};
		s.speech.configured = true;
	}));
	CHECK(cfg.load());
	const auto cleared = cfg.snapshot();
	CHECK(cleared.rooms.empty() && cleared.speech.key.empty() && cleared.speech.configured);
	CHECK(!cleared.speech.enabled && cleared.speech.threshold == 300);
}

} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	try {
		run();
	} catch (const Failure &failure) {
		std::fprintf(stderr, "Config regression failed at line %d\n", failure.line);
		return 1;
	} catch (...) {
		std::fprintf(stderr, "Unexpected configuration test error\n");
		return 1;
	}
	std::puts("PASS: isolated config, legacy import, DPAPI round trip, atomic save and failure recovery");
	return 0;
}
