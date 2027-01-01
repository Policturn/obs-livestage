/* Livestage - GPL-2.0. Shared HTML directory registry. */
#include "livestage-core.hpp"
#include "providers.hpp"
#include "config.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <algorithm>
#include <set>

namespace livestage {
namespace fs = std::filesystem;
static std::string g_builtin_dir;

void set_builtin_dir(const std::string &dir)
{
	g_builtin_dir = dir; // configured once before starting the service
}

/* OBS 给的路径是 UTF-8；std::filesystem::path(std::string) 却按 ANSI 代码页解码，
 * 中文目录名会因此找不到。所有 fs::path 一律从这里构造。 */
fs::path u8path(const std::string &utf8)
{
	return fs::path(QString::fromStdString(utf8).toStdWString());
}

/* A template is a directory, not a data type. Folder names can collide
 * across drives, or with a built-in, so routing uses a separate stable id. */
static QString normalized_dir(const std::string &dir)
{
	if (dir.empty())
		return {};
	return QDir::cleanPath(QFileInfo(QString::fromStdString(dir)).absoluteFilePath());
}

std::string legacy_template_id(const std::string &dir)
{
	const auto normalized = normalized_dir(dir).toCaseFolded().toUtf8();
	if (normalized.isEmpty())
		return {};
	return "tpl-" + QCryptographicHash::hash(normalized, QCryptographicHash::Sha256)
				.toHex().left(32).toStdString();
}

static bool usable_dir(const std::string &dir)
{
	std::error_code error;
	return !dir.empty() && fs::is_regular_file(u8path(dir) / "index.html", error);
}

static std::map<std::string, std::string> builtins()
{
	std::map<std::string, std::string> out;
	if (g_builtin_dir.empty())
		return out;
	std::error_code ec;
	for (fs::directory_iterator it(u8path(g_builtin_dir), ec), end; !ec && it != end; it.increment(ec)) {
		const auto path = it->path();
		if (usable_dir(path.u8string()))
			out.emplace(path.filename().u8string(), path.u8string());
	}
	return out;
}

std::map<std::string, std::string> templates_all()
{
	auto out = builtins();
	/* Old plain browser URLs used the folder name. Preserve a deterministic
	 * alias, but never allow it to shadow another template's canonical id. */
	std::map<std::string, std::string> aliases;
	for (const auto &path : Config::get().template_dirs()) {
		const auto dir = normalized_dir(path);
		if (!usable_dir(path))
			continue;
		out.emplace(legacy_template_id(path), path);
		aliases.emplace(QFileInfo(dir).fileName().toStdString(), path);
	}
	for (const auto &[id, path] : legacy_templates())
		if (usable_dir(path))
			out.emplace(id, path);
	out.insert(aliases.begin(), aliases.end());
	return out;
}

std::vector<TemplateChoice> template_catalog()
{
	std::vector<TemplateChoice> out;
	auto usage = template_usage();
	const std::map<std::string, std::string> labels = {
		{"danmaku-list", "弹幕列表"}, {"subtitle-bar", "底部字幕"}, {"live-desk", "直播信息栏"}};
	for (const auto &[id, dir] : builtins()) {
		if (id == "start" || id == "blc-compat")
			continue;
		const auto label = labels.find(id);
		out.push_back({id, label == labels.end() ? id : label->second, dir, true, true, usage[id]});
	}
	std::set<std::string> seen;
	for (const auto &path : Config::get().template_dirs()) {
		const auto id = legacy_template_id(path);
		if (!id.empty() && seen.insert(id).second)
			out.push_back({id, QFileInfo(normalized_dir(path)).fileName().toStdString(),
				       path, false, usable_dir(path), usage[id]});
	}
	return out;
}

bool add_template_dir(const std::string &path, std::string *id_out)
{
	auto dir = normalized_dir(path).toStdString();
	if (!usable_dir(dir))
		return false;
	auto id = legacy_template_id(dir);
	for (const auto &old : Config::get().template_dirs())
		if (legacy_template_id(old) == id) {
			if (id_out)
				*id_out = id;
			return true;
		}
	if (!Config::get().update([&](Settings &s) { s.template_dirs.push_back(dir); }))
		return false;
	if (id_out)
		*id_out = id;
	refresh_livestage_sources();
	return true;
}

bool remove_template_dir(const std::string &id)
{
	if (template_usage().count(id))
		return false;
	auto dirs = Config::get().template_dirs();
	auto last = std::remove_if(dirs.begin(), dirs.end(), [&](const auto &p) { return legacy_template_id(p) == id; });
	if (last == dirs.end())
		return false;
	dirs.erase(last, dirs.end());
	if (!Config::get().update([&](Settings &s) { s.template_dirs = dirs; }))
		return false;
	refresh_livestage_sources();
	return true;
}

} // namespace livestage
