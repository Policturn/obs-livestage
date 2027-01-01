/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "config.hpp"

#ifdef LIVESTAGE_CONFIG_TEST
#include <QTemporaryDir>
#else
#include <obs.h>
#endif
#include <nlohmann/json.hpp>

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>

#include <memory>
#include <set>
#include <utility>

namespace livestage {

#ifdef LIVESTAGE_CONFIG_TEST
/* Test binaries never resolve OBS configuration paths, even on setup failure. */
static QString test_path;
QString use_test_directory(const QTemporaryDir &dir)
{
	test_path = dir.isValid() ? dir.filePath(QStringLiteral("测试目录/settings.json")) : QString();
	return test_path;
}
#endif

namespace {

using json = nlohmann::json;

static QString settings_path()
{
#ifdef LIVESTAGE_CONFIG_TEST
	return test_path;
#else
	std::unique_ptr<char, decltype(&bfree)> path(
		obs_module_get_config_path(obs_get_module("obs-livestage"), "settings.json"), bfree);
	return path ? QString::fromUtf8(path.get()) : QString();
#endif
}

/* Version 2 stores each secret as base64 of a current-user DPAPI blob.
 * No plaintext fallback, including temporary files and error output. */
struct LocalBlob {
	DATA_BLOB value{};
	~LocalBlob()
	{
		if (value.pbData) {
			SecureZeroMemory(value.pbData, value.cbData);
			LocalFree(value.pbData);
		}
	}
};

static bool protect(const std::string &text, std::string &encoded)
{
	encoded.clear();
	if (text.empty())
		return true;
	if (text.size() > MAXDWORD)
		return false;
	DATA_BLOB in{static_cast<DWORD>(text.size()), reinterpret_cast<BYTE *>(const_cast<char *>(text.data()))};
	LocalBlob out;
	if (!CryptProtectData(&in, L"Livestage", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out.value))
		return false;
	encoded = QByteArray::fromRawData(reinterpret_cast<const char *>(out.value.pbData), out.value.cbData)
			  .toBase64()
			  .toStdString();
	return !encoded.empty();
}

static bool unprotect(const std::string &encoded, std::string &text)
{
	text.clear();
	if (encoded.empty())
		return true;
	auto bytes = QByteArray::fromBase64Encoding(QByteArray::fromStdString(encoded),
						    QByteArray::AbortOnBase64DecodingErrors);
	if (!bytes || bytes.decoded.isEmpty() || bytes.decoded.size() > static_cast<qsizetype>(MAXDWORD))
		return false;
	DATA_BLOB in{static_cast<DWORD>(bytes.decoded.size()), reinterpret_cast<BYTE *>(bytes.decoded.data())};
	LocalBlob out;
	if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out.value) ||
	    !out.value.cbData)
		return false;
	text.assign(reinterpret_cast<const char *>(out.value.pbData), out.value.cbData);
	return true;
}

static bool valid(const Settings &s)
{
	if (!s.server_port || s.speech.threshold < 0 || s.speech.threshold > 8000 ||
	    (s.speech.shared_key && !s.speech.configured))
		return false;
	std::set<std::string> ids;
	for (const auto &room : s.rooms) {
		if (room.id.empty() || room.name.empty() || room.link.empty() || !ids.insert(room.id).second)
			return false;
	}
	return true;
}

/* The previous OBS JSON format has no schema marker, and represents each
 * template by an object containing "dir". Never import old plaintext secrets. */
static bool decode(const QByteArray &bytes, Settings &s)
{
	const auto data = json::parse(bytes.constData(), bytes.constData() + bytes.size(), nullptr, false);
	if (!data.is_object())
		return false;
	const bool legacy = !data.contains("schema");
	if (legacy && (data.contains("rooms") || data.contains("speech")))
		return false;
	if (!legacy && (data.at("schema") != 2 || !data.contains("server_port") || !data.contains("template_dirs")))
		return false;

	if (data.contains("server_port")) {
		const auto &port = data.at("server_port");
		if (!port.is_number_integer() || port < 0 || port > 65535)
			return false;
		if (port != 0 || !legacy)
			s.server_port = port.get<uint16_t>();
	}
	if (data.contains("template_dirs")) {
		const auto &dirs = data.at("template_dirs");
		if (!dirs.is_array())
			return false;
		for (const auto &item : dirs) {
			auto dir = item.at("dir").get<std::string>();
			if (!dir.empty())
				s.template_dirs.emplace_back(std::move(dir));
		}
	}
	if (legacy)
		return true;
	if (data.contains("control")) {
		const auto &control = data.at("control");
		if (!control.is_object())
			return false;
		for (auto &[key, flag] : s.control)
			flag = control.value(key, flag);
	}

	const auto &rooms = data.at("rooms");
	if (!rooms.is_array())
		return false;
	for (const auto &item : rooms) {
		RoomConfig room;
		room.id = item.at("id").get<std::string>();
		room.name = item.at("name").get<std::string>();
		if (!unprotect(item.at("link_dpapi").get<std::string>(), room.link))
			return false;
		s.rooms.emplace_back(std::move(room));
	}

	const auto &speech = data.at("speech");
	s.speech.configured = speech.at("configured").get<bool>();
	s.speech.shared_key = speech.value("shared_key", false);
	s.speech.enabled = speech.at("enabled").get<bool>();
	s.speech.source = speech.at("source").get<std::string>();
	const auto &threshold = speech.at("threshold");
	if (!threshold.is_number_integer() || threshold < 0 || threshold > 8000)
		return false;
	s.speech.threshold = threshold.get<int>();
	return unprotect(speech.at("key_dpapi").get<std::string>(), s.speech.key) && valid(s);
}

static bool encode(const Settings &s, QByteArray &bytes)
{
	if (!valid(s))
		return false;

	json dirs = json::array(), rooms = json::array();
	for (const auto &dir : s.template_dirs)
		dirs.push_back({{"dir", dir}});

	std::string secret;
	for (const auto &room : s.rooms) {
		if (!protect(room.link, secret))
			return false;
		rooms.push_back({{"id", room.id}, {"name", room.name}, {"link_dpapi", secret}});
	}
	if (!protect(s.speech.key, secret))
		return false;
	json speech = {{"configured", s.speech.configured}, {"enabled", s.speech.enabled}, {"shared_key", s.speech.shared_key},
		       {"source", s.speech.source}, {"threshold", s.speech.threshold}, {"key_dpapi", secret}};
	json data = {{"schema", 2}, {"server_port", s.server_port}, {"template_dirs", std::move(dirs)},
		     {"rooms", std::move(rooms)}, {"speech", std::move(speech)}, {"control", s.control}};
	bytes = QByteArray::fromStdString(data.dump(2));
	return true;
}

static std::string fingerprint(const QByteArray &bytes)
{
	return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toStdString();
}

/* Only an absent file is a fresh installation. In particular, a permission
 * error or an empty/truncated existing file must not trigger a default save. */
static bool read_file(const QString &path, QByteArray &bytes, std::string &revision)
{
	if (path.isEmpty())
		return false;
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) {
		if (GetFileAttributesW(reinterpret_cast<LPCWSTR>(path.utf16())) != INVALID_FILE_ATTRIBUTES)
			return false;
		DWORD error = GetLastError();
		if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
			return false;
		revision.clear();
		return true;
	}
	bytes = file.readAll();
	if (bytes.isEmpty() || file.error() != QFileDevice::NoError)
		return false;
	revision = fingerprint(bytes);
	return true;
}

} // namespace

/* The companion is the sole writer. Named location only: no caller-supplied
 * paths, no cross-process key transfer, no fallback to a different account. */
static QString shared_key_path()
{
#ifdef LIVESTAGE_CONFIG_TEST
	return test_path.isEmpty() ? QString() : QFileInfo(test_path).dir().filePath(QStringLiteral("stella.key"));
#else
	if (qEnvironmentVariable("LIVESTAGE_READER_TEST") == QStringLiteral("dry-run"))
		return {};
	PWSTR folder = nullptr;
	const auto hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &folder);
	const auto root = SUCCEEDED(hr) && folder ? QString::fromWCharArray(folder) : QString();
	CoTaskMemFree(folder);
	return root.isEmpty() ? QString() : QDir(root).filePath(QStringLiteral("LivestageReader/stella.key"));
#endif
}

bool shared_key_present()
{
	const auto path = shared_key_path();
	if (path.isEmpty())
		return false;
	const QFileInfo info(path);
	return info.isFile() && !info.isSymLink() && info.size() > 0 && info.size() <= 4096;
}

bool read_shared_key(std::string &secret)
{
	secret.clear();
	if (!shared_key_present())
		return false;
	QFile file(shared_key_path());
	if (!file.open(QIODevice::ReadOnly))
		return false;
	const auto blob = file.read(4097);
	if (blob.isEmpty() || blob.size() > 4096 || !file.atEnd() ||
	    !unprotect(blob.toBase64().toStdString(), secret))
		return false;
	if (secret.size() < 19 || secret.size() > 223 || secret.compare(0, 3, "sk-") != 0 ||
	    secret.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") != std::string::npos) {
		SecureZeroMemory(secret.data(), secret.size());
		secret.clear();
		return false;
	}
	return true;
}

Config &Config::get()
{
	static Config instance;
	return instance;
}

Settings Config::snapshot() const
{
	std::lock_guard<std::mutex> lock(mtx);
	return settings;
}

uint16_t Config::server_port() const
{
	std::lock_guard<std::mutex> lock(mtx);
	return settings.server_port;
}

std::map<std::string, bool> Config::control_flags() const
{
	std::lock_guard<std::mutex> lock(mtx);
	return settings.control;
}

std::vector<std::string> Config::template_dirs() const
{
	std::lock_guard<std::mutex> lock(mtx);
	return settings.template_dirs;
}

bool Config::writable() const
{
	std::lock_guard<std::mutex> lock(mtx);
	return ready;
}

bool Config::load()
{
	std::lock_guard<std::mutex> transaction(writer);
	{
		std::lock_guard<std::mutex> lock(mtx);
		ready = false;
	}

	QByteArray bytes;
	Settings next;
	try {
		if (!read_file(settings_path(), bytes, revision) || (!revision.empty() && !decode(bytes, next)))
			return false;
	} catch (const json::exception &) {
		/* Do not log parse exceptions: they may quote input. */
		return false;
	}

	std::lock_guard<std::mutex> lock(mtx);
	settings = std::move(next);
	ready = true;
	return true;
}

bool Config::update(const std::function<void(Settings &)> &fn)
{
	/* Readers keep using the old snapshot during encryption and disk I/O. */
	std::lock_guard<std::mutex> transaction(writer);
	if (!writable())
		return false;
	auto next = snapshot();
	fn(next);

	QByteArray bytes;
	try {
		if (!encode(next, bytes))
			return false;
	} catch (const json::exception &) {
		return false;
	}

	const QString path = settings_path();
	QByteArray existing;
	std::string current;
	if (!read_file(path, existing, current) || current != revision)
		return false; /* another instance or an external edit changed the file */
	if (!QDir().mkpath(QFileInfo(path).absolutePath()))
		return false;

	QSaveFile file(path);
	file.setDirectWriteFallback(false);
	auto new_revision = fingerprint(bytes);
	if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
		return false;
	revision = std::move(new_revision);
	std::lock_guard<std::mutex> lock(mtx);
	settings = std::move(next);
	return true;
}

} // namespace livestage
