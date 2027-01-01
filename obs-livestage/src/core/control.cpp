/* Livestage - GPL-2.0. Local-only agent access and OBS recording lifecycle. */
#include "control.hpp"
#include "reader.hpp"
#include "bus.hpp"
#include "config.hpp"
#include "http-server.hpp"
#include "livestage-core.hpp"

#include <obs-frontend-api.h>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRandomGenerator>
#include <QTimer>
#include <QUuid>
#include <windows.h>
#include <sddl.h>
#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <mutex>

namespace livestage {
using json = nlohmann::json;
json agent_action(const std::string &action, const json &args, const std::string &templates);
namespace {
std::mutex gate;
std::string bearer;
QString directory;
QObject *dispatcher = nullptr;
std::atomic<bool> streaming{false};
bool automatic = false;
obs_output_t *recording_output = nullptr;
std::mutex video_mutex;
bool recording = false, paused = false;

QString token_path()
{
	return directory.isEmpty() ? QString() : directory + "/agent.token";
}

std::string create_token()
{
	if (directory.isEmpty() || !QDir().mkpath(directory))
		return {};
	// Generate a different token per run, protected from other Windows users
	// from the first write. Never follow or truncate a user-supplied file.
	QByteArray secret;
	for (int i = 0; i < 8; ++i)
		secret += QByteArray::number(QRandomGenerator::system()->generate(), 16).rightJustified(8, '0');
	PSECURITY_DESCRIPTOR descriptor = nullptr;
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)(A;;FA;;;SY)", SDDL_REVISION_1,
								 &descriptor, nullptr))
		return {};
	SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
	auto temp = QDir::toNativeSeparators(token_path() + "." + QUuid::createUuid().toString(QUuid::Id128)).toStdWString();
	HANDLE handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
	LocalFree(descriptor);
	if (handle == INVALID_HANDLE_VALUE)
		return {};
	DWORD written = 0;
	bool ok = WriteFile(handle, secret.constData(), 64, &written, nullptr) && written == 64;
	CloseHandle(handle);
	if (!ok || !MoveFileExW(temp.c_str(), QDir::toNativeSeparators(token_path()).toStdWString().c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(temp.c_str());
		return {};
	}
	return "Bearer " + secret.toStdString();
}

void remove_token()
{
	if (bearer.empty())
		return;
	// A second instance sharing this config directory may have replaced the file.
	QFile file(token_path());
	if (file.open(QIODevice::ReadOnly) && file.read(65).toStdString() == bearer.substr(7))
		file.remove();
	bearer.clear();
}

void split(void *, calldata_t *params)
{
	auto next = calldata_string(params, "next_file");
	std::lock_guard<std::mutex> lock(video_mutex);
	if (recording && next)
		journal_recording(true, paused, next);
}

void finish_recording()
{
	if (recording_output) {
		signal_handler_disconnect(obs_output_get_signal_handler(recording_output), "file_changed", split, nullptr);
		obs_output_release(recording_output);
		recording_output = nullptr;
	}
	if (automatic) {
		journal_enable(false);
		automatic = false;
	}
	std::lock_guard<std::mutex> lock(video_mutex);
	recording = paused = false;
	journal_recording(false, false, {});
}

void frontend(obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		// The assistant belongs to this OBS session. No logon task or independent
		// polling service. A missing companion leaves the native dock usable.
		reader_command("launch");
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
		streaming = true;
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		streaming = true;
		reader_stream_started();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		streaming = false;
		reader_stream_stopped();
		break;
	case OBS_FRONTEND_EVENT_RECORDING_STARTED: {
		if (recording_output)
			break;
		std::unique_ptr<char, decltype(&bfree)> filename(obs_frontend_get_last_recording(), bfree);
		{
			std::lock_guard<std::mutex> lock(video_mutex);
			recording = true;
			paused = false;
			journal_recording(true, false, filename ? filename.get() : "");
		}
		recording_output = obs_frontend_get_recording_output();
		if (recording_output)
			signal_handler_connect(obs_output_get_signal_handler(recording_output), "file_changed", split, nullptr);
		if (Config::get().control_flags().at("auto_record") && !journal_status().at("enabled").get<bool>()) {
			journal_enable(true);
			automatic = true;
		}
		break;
	}
	case OBS_FRONTEND_EVENT_RECORDING_PAUSED:
	case OBS_FRONTEND_EVENT_RECORDING_UNPAUSED: {
		std::lock_guard<std::mutex> lock(video_mutex);
		if (recording) {
			paused = event == OBS_FRONTEND_EVENT_RECORDING_PAUSED;
			journal_recording(true, paused, {});
		}
		break;
	}
	case OBS_FRONTEND_EVENT_RECORDING_STOPPED:
		finish_recording();
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		reader_shutdown();
		finish_recording();
		journal_enable(false);
		break;
	default: break;
	}
}

std::string failure(const std::string &message)
{
	return json{{"ok", false}, {"error", message}}.dump();
}
} // namespace

void control_record(bool enabled)
{
	automatic = false;
	journal_enable(enabled);
}

bool control_enabled()
{
	std::lock_guard<std::mutex> lock(gate);
	return !bearer.empty();
}

bool control_legacy_tests()
{
	return !control_enabled() && !streaming.load();
}

bool control_authorized(const std::string &header)
{
	std::lock_guard<std::mutex> lock(gate);
	if (!dispatcher || bearer.empty() || header.size() != bearer.size())
		return false;
	unsigned diff = 0;
	for (size_t i = 0; i < bearer.size(); ++i)
		diff |= unsigned(header[i] ^ bearer[i]);
	return !diff;
}

bool control_private_path(const std::string &path)
{
	// Never serve configuration or logs even when an ancestor is a selected skin folder.
	const auto file = QFileInfo(QString::fromStdString(path)).canonicalFilePath().toCaseFolded();
	if (file.isEmpty() || file.endsWith("/agent.token") || file.contains("/agent.token."))
		return true;
	const auto root = QFileInfo(directory).canonicalFilePath().toCaseFolded();
	return !root.isEmpty() && file.startsWith(root + "/") && !file.startsWith(root + "/managed/");
}

json control_state()
{
	json flags = Config::get().control_flags();
	flags["enabled"] = control_enabled();
	flags["token_path"] = QDir::toNativeSeparators(token_path()).toStdString();
	flags["port"] = Config::get().server_port();
	flags["streaming"] = streaming.load();
	return flags;
}

void control_update(const json &patch)
{
	auto flags = Config::get().control_flags();
	if (!patch.is_object())
		throw std::invalid_argument("无效设置");
	for (auto &[key, value] : patch.items()) {
		if (!flags.count(key) || !value.is_boolean())
			throw std::invalid_argument("无效权限选项");
		flags[key] = value.get<bool>();
	}
	const bool before = control_enabled();
	if (!patch.contains("enabled"))
		flags["enabled"] = before;
	const bool enable = flags["enabled"];
	std::string fresh;
	if (enable && !before) {
		fresh = create_token();
		if (fresh.empty())
			throw std::invalid_argument("无法创建本机鉴权文件，请检查配置目录权限。");
	}
	bool saved = Config::get().update([&](Settings &s) { s.control = flags; });
	{
		std::lock_guard<std::mutex> lock(gate);
		if (!fresh.empty())
			bearer = std::move(fresh);
		if (!enable || (!saved && !before))
			remove_token();
	}
	if (before != control_enabled())
		bus().publish("monitor", control_enabled() ? R"({"enabled":true})" : R"({"enabled":false})");
	if (!saved)
		throw std::invalid_argument("无法保存控制设置，请检查配置文件。");
}

void control_start()
{
	std::unique_ptr<char, decltype(&bfree)> path(obs_module_get_config_path(obs_get_module("obs-livestage"), "settings.json"), bfree);
	if (!path || !*path)
		return;
	directory = QDir::cleanPath(QFileInfo(QString::fromUtf8(path.get())).absolutePath());
	journal_start((directory + "/journal").toStdString());
	obs_frontend_add_event_callback(frontend, nullptr);
	std::lock_guard<std::mutex> lock(gate);
	dispatcher = new QObject;
	dispatcher->moveToThread(QCoreApplication::instance()->thread());
	if (Config::get().writable() && Config::get().control_flags().at("enabled"))
		bearer = create_token();
}

void control_stop()
{
	QObject *target;
	{
		std::lock_guard<std::mutex> lock(gate);
		target = dispatcher;
		dispatcher = nullptr;
		remove_token();
	}
	if (target) {
		obs_frontend_remove_event_callback(frontend, nullptr);
		delete target;
		finish_recording();
		journal_stop();
	}
}

// Port changes must be deferred until the response can leave the existing
// listener. A queued operation rechecks permission and cannot outlive the plugin.
void control_schedule_port(uint16_t port)
{
	QTimer::singleShot(350, dispatcher, [port] {
		const auto flags = control_state();
		if (control_enabled() && flags.at("edit") && !(flags.at("live_lock") && streaming.load()))
			restart_server(port);
	});
}

std::string control_request(const std::string &auth, const std::string &action, const std::string &body)
{
	using namespace std::chrono_literals;
	if (!control_authorized(auth))
		return failure("管理未开启或令牌已失效");
	auto args = json::parse(body, [](int depth, json::parse_event_t, json &) { return depth < 32; }, false);
	if (!args.is_object() || body.find("\\u0000") != std::string::npos)
		return failure("需要 JSON 参数对象");
	struct Request {
		std::promise<std::string> reply;
		std::atomic<bool> claimed{false};
	};
	auto task = std::make_shared<Request>();
	auto result = task->reply.get_future();
	{
		std::lock_guard<std::mutex> lock(gate);
		if (!dispatcher)
			return failure("插件正在关闭");
		QMetaObject::invokeMethod(dispatcher, [task, auth, action, args = std::move(args)] {
			if (task->claimed.exchange(true))
				return;
			std::string response;
			try {
				if (!control_authorized(auth))
					throw std::invalid_argument("令牌已失效");
				auto data = agent_action(action, args, (directory + "/managed").toStdString());
				response = json{{"ok", true}, {"result", std::move(data)}}.dump();
			} catch (const std::invalid_argument &err) {
				response = failure(err.what());
			} catch (...) {
				response = failure("参数无效或操作失败");
			}
			task->reply.set_value(std::move(response));
		}, Qt::QueuedConnection);
	}
	const auto deadline = std::chrono::steady_clock::now() + 8s;
	while (result.wait_for(40ms) != std::future_status::ready) {
		if (!server() || !server()->running() || !control_enabled() || std::chrono::steady_clock::now() >= deadline) {
			bool started = task->claimed.exchange(true);
			return failure(started ? "操作执行中，请查询结果后再试" : "操作超时，已取消");
		}
	}
	return result.get();
}
} // namespace livestage
