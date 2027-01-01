/* Livestage - GPL-2.0. One private companion per OBS session. */
#include "reader.hpp"
#include "panel-actions.hpp"
#include "bus.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace livestage {
namespace {
using json = nlohmann::json;
constexpr int max_event = 64 * 1024;
constexpr int max_pending = 64;
constexpr int max_status = 1024 * 1024;
constexpr int pipe_limit = 128 * 1024;

bool forwardable(const std::string &line, bool dry_run)
{
	// Never let a multiline payload inject a second command into the pipe.
	if (line.size() > max_event || line.find_first_of("\r\n\0", 0, 3) != std::string::npos)
		return false;
	auto event = json::parse(line, nullptr, false);
	if (!event.is_object() || event.contains("op") || !event.contains("type") || event["type"] != "danmaku" ||
	    (event.contains("test") && event["test"] != false))
		return false;
	auto provider = event.find("provider");
	if (provider == event.end())
		return true;
	return provider->is_object() &&
	       (dry_run || !provider->contains("simulated") || (*provider)["simulated"] == false);
}

class Reader final : public QObject {
public:
	explicit Reader(QCoreApplication *app) : QObject(app)
	{
#ifdef Q_OS_WIN
		child.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
			args->flags |= CREATE_NO_WINDOW;
			args->startupInfo->dwFlags |= STARTF_USESHOWWINDOW;
			args->startupInfo->wShowWindow = SW_SHOWNOACTIVATE;
		});
#endif
		child.setStandardErrorFile(QProcess::nullDevice());
		connect(app, &QCoreApplication::aboutToQuit, this, [this] { shutdown(); });
		connect(&child, &QProcess::readyReadStandardOutput, this, [this] { read_status(); });
		connect(&child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError reason) {
			if (reason == QProcess::FailedToStart)
				fail("弹幕播报程序启动失败，请检查插件安装");
			else if (reason != QProcess::Crashed && !quitting)
				fail("弹幕播报程序管道通信失败");
		});
		connect(&child, &QProcess::finished, this, [this](int code, QProcess::ExitStatus how) {
			disarm();
			latest = json::object();
			if (code == 23 && how == QProcess::NormalExit)
				error = "另一播报器正在运行，请先退出独立版或关闭另一实例的播报。";
			else if (error.empty() && (!quitting || code != 0 || how == QProcess::CrashExit))
				error = "弹幕播报程序意外退出，退出码 " + std::to_string(code);
		});
	}

	~Reader() override { shutdown(); }

	void shutdown()
	{
		if (closing)
			return;
		closing = true;
		disarm();
		latest = json::object();
		disconnect(&child, nullptr, this, nullptr);
		if (child.state() == QProcess::NotRunning)
			return;
		if (!quitting) {
			child.write("{\"op\":\"quit\",\"value\":\"\"}\n");
			child.closeWriteChannel();
		}
		if (!child.waitForFinished(1000) && child.state() != QProcess::NotRunning) {
			child.kill();
			child.waitForFinished(200);
		}
	}

	json status() const
	{
		auto result = latest;
		result["running"] = child.state() != QProcess::NotRunning;
		result["armed"] = armed && bool(subscription);
		result["error"] = error;
		result["bridgeDropped"] = dropped.load();
		return result;
	}

	void command(const QString &directory, const std::string &op, const std::string &value)
	{
		if (closing)
			return;
		if (child.state() == QProcess::NotRunning) {
			if (op == "quit")
				return;
			const QFileInfo exe(QDir(directory).filePath("reader/LivestageReader.exe"));
			if (!QDir::isAbsolutePath(directory) || !exe.isFile()) {
				error = "找不到弹幕播报程序，请检查插件安装";
				return;
			}
			error.clear();
			dropped = 0;
			quitting = stopping = false;
			dry_run = qEnvironmentVariable("LIVESTAGE_READER_TEST") == QStringLiteral("dry-run");
			child.setWorkingDirectory(exe.absolutePath());
			child.start(exe.absoluteFilePath(), {dry_run ? "--obs-pipe-test" : "--obs-pipe"});
		}
		if (quitting || child.state() == QProcess::NotRunning)
			return;
		if (op == "stop" || op == "quit") {
			armed = false;
			// Wait for the stop acknowledgement before accepting another
			// armed:true, including a start from the child's own settings.
			stopping = true;
			disarm();
		} else if ((op == "clear" || op == "new") && subscription) {
			disarm();
			arm();
		}
		// Leave room for control messages even when the event stream is saturated.
		if (value.size() > max_event) {
			fail("弹幕播报程序指令过长");
			return;
		}
		auto line = json{{"op", op}, {"value", value}}.dump(-1, ' ', false, json::error_handler_t::replace);
		if (child.bytesToWrite() + qint64(line.size()) + 1 > pipe_limit * 2) {
			fail("弹幕播报程序控制管道拥堵");
			return;
		}
		send(line);
		if (op == "quit") {
			quitting = true;
			child.closeWriteChannel();
		}
	}

private:
	// Private, inherited pipe only. Panel requests are never interpreted as
	// status, retained in latest, relayed to Agent, or published to HTML.
	void panel_request(const json &request)
	{
		if (closing || quitting || !request.contains("seq") || !request.at("seq").is_number_unsigned())
			return;
		json response{{"op", "panel.result"}, {"seq", request.at("seq")}};
		try {
			const auto op = request.at("panelOp").get<std::string>();
			const auto &args = request.at("args");
			if (op.size() > 64 || !args.is_object())
				throw std::invalid_argument("invalid request");
			response["data"] = panel_action(op, args);
		} catch (const std::runtime_error &e) {
			response["failure"] = e.what();
		} catch (...) {
			response["failure"] = "操作未完成，请检查输入。";
		}
		auto line = response.dump(-1, ' ', false, json::error_handler_t::replace);
		if (line.size() > 110000 || child.bytesToWrite() > pipe_limit) {
			response.erase("data");
			response["failure"] = "助手通信繁忙，请稍后重试。";
			line = response.dump();
		}
		send(line);
	}

	void fail(const char *message)
	{
		error = message;
		quitting = true;
		disarm();
		latest = json::object();
		if (child.state() != QProcess::NotRunning)
			child.kill();
	}

	void send(const std::string &line)
	{
		const auto bytes = QByteArray::fromStdString(line) + '\n';
		if (child.write(bytes) != bytes.size())
			fail("无法写入弹幕播报程序管道");
	}

	void read_status()
	{
		while (!quitting && child.canReadLine()) {
			const auto line = child.readLine(max_status + 2);
			if (!line.endsWith('\n')) {
				fail("弹幕播报程序状态过长");
				return;
			}
			auto state = json::parse(line.constData(), line.constData() + line.size(), nullptr, false);
			if (!state.is_object()) {
				fail("弹幕播报程序状态格式错误");
				return;
			}
			if (state.contains("panelOp")) {
				panel_request(state);
				continue;
			}
			latest = std::move(state);
			const bool playing_enabled = latest.contains("armed") && latest["armed"] == true;
			if (!playing_enabled)
				stopping = false;
			const bool next_armed = playing_enabled && !stopping;
			const bool listen = next_armed || (!stopping && latest.contains("watch") && latest["watch"] == true);
			if (subscription && (!listen || next_armed != armed))
				disarm();
			armed = next_armed;
			if (listen && !subscription)
				arm();
		}
		if (!quitting && child.bytesAvailable() > max_status)
			fail("弹幕播报程序状态过长");
	}

	void arm()
	{
		// Subscribe only after an affirmative child status. The global listener
		// gets a single copy even when several sources share the same upstream.
		subscription = bus().subscribe([this, epoch = generation, test = dry_run](const std::string &event) {
			if (!forwardable(event, test))
				return;
			// Bus publishers run outside the UI thread. Bound posted Qt events
			// independently of the child's (also bounded) pending write buffer.
			if (pending.fetch_add(1) >= max_pending) {
				--pending;
				++dropped;
				return;
			}
			const bool posted = QMetaObject::invokeMethod(this, [this, epoch, event] {
				--pending;
				if (epoch != generation || !subscription)
					return;
				if (child.bytesToWrite() + qint64(event.size()) + 1 > pipe_limit) {
					++dropped;
					return;
				}
				send(event);
			}, Qt::QueuedConnection);
			if (!posted) {
				--pending;
				++dropped;
			}
		});
	}

	void disarm()
	{
		// Reset waits for publishers. Qt discards posted calls when this object
		// is destroyed. A new session must reject previous calls already queued.
		subscription.reset();
		++generation;
	}

	QProcess child;
	std::unique_ptr<BusSubscription> subscription;
	std::atomic<int> pending{0};
	std::atomic<uint64_t> dropped{0};
	uint64_t generation = 0;
	bool dry_run = false, quitting = false, stopping = false, closing = false, armed = false;
	json latest = json::object();
	std::string error;
};

std::optional<QString> root;
std::string stream_start;
QPointer<Reader> reader;
} // namespace

void reader_startup(const std::string &data_root)
{
	root = QString::fromStdString(data_root);
}

void reader_shutdown()
{
	stream_start.clear();
	root.reset();
	if (reader)
		reader->shutdown();
	delete reader.data();
}

void reader_stream_started()
{
	// Don't launch a TTS process just for an OBS event. Pass the same boundary
	// when a reader is first used or subsequently restarted during this stream.
	stream_start = std::to_string(QDateTime::currentMSecsSinceEpoch());
	if (reader && root && reader->status().value("running", false))
		reader->command(*root, "stream", stream_start);
}

void reader_stream_stopped()
{
	stream_start.clear();
}

void reader_command(const std::string &command, const std::string &value)
{
	if (command != "launch" && command != "panel" && command != "start" && command != "stop" && command != "settings" && command != "skip" &&
	    command != "clear" && command != "preview" && command != "voice" && command != "new" &&
	    command != "usage" && command != "status" && command != "quit")
		return;
	if (!root || !QCoreApplication::instance() || QCoreApplication::closingDown())
		return;
	if (!reader)
		reader = new Reader(QCoreApplication::instance());
	if (!stream_start.empty() && command != "quit" && !reader->status().value("running", false))
		reader->command(*root, "stream", stream_start);
	reader->command(*root, command, value);
}

json reader_status()
{
	return reader ? reader->status() : json{{"running", false}, {"armed", false}, {"error", ""}};
}

} // namespace livestage
