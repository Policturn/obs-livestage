/* Livestage - GPL-2.0. Offline HTML template editing for the local agent.
 * All paths other than an explicit import come from the plugin's catalog.
 * Only direct children of managed_root can be replaced. */
#include "agent-templates.hpp"
#include "livestage-core.hpp"

#include <nlohmann/json.hpp>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <windows.h>

#include <algorithm>
#include <stdexcept>

namespace livestage {
namespace {

using json = nlohmann::json;
constexpr size_t max_files = 32;
constexpr size_t max_file_bytes = 128 * 1024;
constexpr size_t max_total_bytes = 384 * 1024;

[[noreturn]] void fail(const char *message)
{
	throw std::invalid_argument(message);
}

std::string required(const json &args, const char *key)
{
	const auto it = args.find(key);
	if (it == args.end() || !it->is_string() || it->get_ref<const std::string &>().empty())
		fail("缺少必填参数，或参数不是非空文本。");
	return it->get<std::string>();
}

bool valid_utf8(const std::string &text)
{
	return text.find('\0') == std::string::npos &&
	       (text.empty() || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(),
						    nullptr, 0) > 0);
}

bool component(const QString &name)
{
	static const QRegularExpression reserved(
		QStringLiteral(R"(^(?:CON|PRN|AUX|NUL|COM[0-9¹²³]|LPT[0-9¹²³]|CONIN\$|CONOUT\$)(?:\.|$))"),
		QRegularExpression::CaseInsensitiveOption);
	static const QRegularExpression invalid(QStringLiteral(R"([<>:"/\\|?*\x00-\x1f])"));
	return !name.isEmpty() && name.size() <= 120 && name == name.trimmed() &&
	       !name.startsWith('.') && !name.endsWith('.') && !name.contains("..") &&
	       !reserved.match(name).hasMatch() && !invalid.match(name).hasMatch();
}

bool text_file(const QString &name)
{
	const auto ext = name.section('.', -1).toLower();
	return name.contains('.') && (ext == "html" || ext == "htm" || ext == "css" || ext == "js" || ext == "mjs");
}

bool asset_file(const QString &name)
{
	static const QSet<QString> types = {"png", "jpg", "jpeg", "gif", "webp", "woff", "woff2", "ttf", "otf"};
	return name.contains('.') && types.contains(name.section('.', -1).toLower());
}

void check_key(const QString &key)
{
	const auto parts = key.split('/');
	if (key.size() > 180 || parts.size() > 5)
		fail("模板相对路径过长或目录超过四层。");
	static const QRegularExpression private_name(
		QStringLiteral(R"((?:^|[-_.])(?:secrets?|credentials?|passwords?|tokens?|api[-_]?keys?|private|settings|cookies?)(?:[-_.]|$))"),
		QRegularExpression::CaseInsensitiveOption);
	for (const auto &part : parts) {
		if (!component(part) || private_name.match(part).hasMatch())
			fail("模板文件名不合法或包含受保护的名称。");
	}
}

void check_text(const std::string &text)
{
	if (text.size() > max_file_bytes || !valid_utf8(text))
		fail("模板文件必须是 UTF-8 文本，单个文件不能超过 128 KiB。");
	static const QRegularExpression sensitive(
		QStringLiteral(R"((?:\bsk-[a-z0-9_.-]{12,}|codesign(?:=|%3d)|-----BEGIN [A-Z ]*PRIVATE KEY-----|\bbearer\s+[a-z0-9_.-]{12,}))"),
		QRegularExpression::CaseInsensitiveOption);
	if (sensitive.match(QString::fromStdString(text)).hasMatch())
		fail("模板似乎含有凭据，请移除后再操作。");
}

void validate(const json &files)
{
	if (!files.is_object() || files.empty() || files.size() > max_files)
		fail("files 应是包含 1 至 32 个文件的路径到文本映射。");
	size_t bytes = 0;
	QSet<QString> paths;
	for (auto it = files.begin(); it != files.end(); ++it) {
		const auto key = QString::fromStdString(it.key());
		check_key(key);
		if (!text_file(key) || !it->is_string())
			fail("只支持 .html、.htm、.css、.js、.mjs 文本文件。");
		const auto folded = key.toCaseFolded();
		if (paths.contains(folded))
			fail("存在大小写重复的模板路径。");
		paths.insert(folded);
		const auto &value = it->get_ref<const std::string &>();
		check_text(value);
		bytes += value.size();
		if (bytes > max_total_bytes)
			fail("模板文本合计不能超过 384 KiB。");
	}
	if (!files.contains("index.html") ||
	    QString::fromStdString(files.at("index.html").get<std::string>()).trimmed().isEmpty())
		fail("模板根目录必须包含非空的 index.html。");
}

LPCWSTR native_ptr(const QString &path)
{
	return reinterpret_cast<LPCWSTR>(path.utf16());
}

bool within(const QString &parent, const QString &path)
{
	return !parent.isEmpty() && (parent.compare(path, Qt::CaseInsensitive) == 0 ||
				    path.startsWith(parent + '/', Qt::CaseInsensitive));
}

/* Reject traversal before normalization. Do not follow junctions and symlinks
 * in any path component, including the catalog entry itself. */
QString local_dir(const std::string &raw, bool create = false)
{
	const QString dir = QDir::fromNativeSeparators(QString::fromStdString(raw));
	static const QRegularExpression drive(QStringLiteral("^[A-Za-z]:/"));
	if (!drive.match(dir).hasMatch() || dir.size() <= 3 || dir.size() > 1024 ||
	    dir.contains(QChar::Null) || dir.lastIndexOf(':') != 1)
		fail("请指定本机的绝对模板目录。");
	auto prefix = dir.left(3);
	const auto volume = QDir::toNativeSeparators(prefix);
	if (GetDriveTypeW(native_ptr(volume)) != DRIVE_FIXED)
		fail("仅支持本地固定磁盘。");
	for (const auto &part : dir.mid(3).split('/', Qt::SkipEmptyParts)) {
		if (part == "." || part == ".." || part.endsWith('.') || part != part.trimmed() ||
		    part.contains('~') || part.contains('*') || part.contains('?'))
			fail("模板目录含无效路径段。");
		prefix = QDir(prefix).filePath(part);
		const auto path = QDir::toNativeSeparators(prefix);
		DWORD attrs = GetFileAttributesW(native_ptr(path));
		if (attrs == INVALID_FILE_ATTRIBUTES && create && GetLastError() == ERROR_FILE_NOT_FOUND) {
			if (!QDir().mkdir(prefix))
				fail("无法创建模板目录。");
			attrs = GetFileAttributesW(native_ptr(path));
		}
		if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
		    (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
			fail("模板目录不可用，或包含链接、目录联接点。");
	}
	if (prefix.size() <= 3)
		fail("不能使用磁盘根目录。");
	return prefix;
}

/* Recheck the actual opened handle before inspecting the file content.
 * Optional image/font assets only need a metadata check. */
std::string read_file(const QString &path, bool asset = false)
{
	const auto native = QDir::toNativeSeparators(path);
	struct Reader {
		HANDLE handle;
		~Reader()
		{
			if (handle != INVALID_HANDLE_VALUE)
				CloseHandle(handle);
		}
	} reader{CreateFileW(native_ptr(native), asset ? FILE_READ_ATTRIBUTES : GENERIC_READ,
			      FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			      FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
	BY_HANDLE_FILE_INFORMATION info{};
	if (reader.handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(reader.handle, &info) ||
	    info.nNumberOfLinks != 1 || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
	    info.nFileSizeHigh || info.nFileSizeLow > (asset ? 8 * 1024 * 1024 : max_file_bytes))
		fail("文件大小超限，或不是可读的普通模板文件。");
	if (asset)
		return {};
	std::string value(info.nFileSizeLow, '\0');
	DWORD actual = 0;
	if (info.nFileSizeLow && (!ReadFile(reader.handle, value.data(), info.nFileSizeLow, &actual, nullptr) ||
				 actual != info.nFileSizeLow))
		fail("读取模板文件失败。");
	return value;
}

struct Contents {
	json files = json::object();
	bool assets = false;
	QStringList keys;
	size_t entries = 0;
	qint64 bytes = 0;
};

/* Enumerate a bounded tree before reading any contents. Images and fonts
 * may be served from a registered external folder but are never returned. */
void enumerate(const QString &base, const QString &relative, Contents &result)
{
	const QDir folder(relative.isEmpty() ? base : base + '/' + relative);
	if (!folder.isReadable())
		fail("无法读取模板目录。");
	QDirIterator it(folder.path(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
	while (it.hasNext()) {
		it.next();
		if (++result.entries > 96)
			fail("模板目录项目过多。");
		const auto key = relative.isEmpty() ? it.fileName() : relative + '/' + it.fileName();
		check_key(key);
		const auto native = QDir::toNativeSeparators(it.filePath());
		const DWORD attrs = GetFileAttributesW(native_ptr(native));
		if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM |
									 FILE_ATTRIBUTE_HIDDEN)))
			fail("不允许读取链接、系统文件或隐藏文件。");
		if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
			if (key.count('/') >= 4)
				fail("模板子目录超过四层。");
			enumerate(base, key, result);
		} else if (text_file(key)) {
			result.keys.append(key);
			result.bytes += it.fileInfo().size();
			if (result.keys.size() > (qsizetype)max_files || result.bytes > (qint64)max_total_bytes)
				fail("模板文件数或总大小超限。");
		} else if (asset_file(key)) {
			read_file(it.filePath(), true);
			result.assets = true;
		} else {
			fail("模板目录包含非模板文件，请使用独立的模板文件夹。");
		}
	}
}

Contents read_tree(const QString &base)
{
	Contents result;
	enumerate(base, {}, result);
	if (!result.keys.contains("index.html"))
		fail("没有找到 index.html。");
	for (const auto &key : result.keys)
		result.files[key.toStdString()] = read_file(base + '/' + key);
	validate(result.files);
	return result;
}

std::string revision(const json &files)
{
	return QCryptographicHash::hash(QByteArray::fromStdString(files.dump()), QCryptographicHash::Sha256)
		.toHex().toStdString();
}

void merge(json &files, const json &args)
{
	auto patch = args.find("files");
	if (patch == args.end() || !patch->is_object() || patch->empty() || patch->size() > max_files)
		fail("请提供需要写入的 files 对象。");
	files.update(*patch);
	validate(files);
}

void write_tree(const QString &path, const json &files)
{
	validate(files);
	if (!QDir().mkdir(path))
		fail("无法创建模板暂存目录。");
	for (auto it = files.begin(); it != files.end(); ++it) {
		const QString file = path + '/' + QString::fromStdString(it.key());
		const auto parent = QFileInfo(file).absolutePath();
		local_dir(parent.toStdString(), true);
		QFile out(file);
		const auto &value = it->get_ref<const std::string &>();
		if (!out.open(QIODevice::NewOnly | QIODevice::WriteOnly) ||
		    out.write(value.data(), (qint64)value.size()) != (qint64)value.size() || !out.flush())
			fail("写入模板暂存文件失败。");
	}
}

bool rename_dir(const QString &src, const QString &dst)
{
	const auto from = QDir::toNativeSeparators(src);
	const auto to = QDir::toNativeSeparators(dst);
	return MoveFileExW(native_ptr(from), native_ptr(to), MOVEFILE_WRITE_THROUGH) != FALSE;
}

struct Library {
	QString root, versions;
	std::vector<TemplateChoice> entries;

	explicit Library(const std::string &managed_root)
	{
		root = QDir::fromNativeSeparators(QString::fromStdString(managed_root));
		if (root.size() <= 3 || root != QDir::cleanPath(root) || !root.mid(1).startsWith(":/") ||
		    root.contains(QChar::Null) || root.lastIndexOf(':') != 1)
			fail("托管模板根目录无效。");
		versions = QFileInfo(root).absolutePath() + "/.livestage-versions";
		if (within(versions, root))
			fail("模板和版本目录不能重叠。");
		entries = template_catalog();
	}

	bool managed(const TemplateChoice &item) const
	{
		const auto path = QDir::cleanPath(QString::fromStdString(item.path));
		return !item.builtin && QFileInfo(path).absolutePath().compare(root, Qt::CaseInsensitive) == 0 &&
		       component(QFileInfo(path).fileName());
	}

	void check_storage() const
	{
		for (const auto &item : entries) {
			const auto path = QDir::cleanPath(QString::fromStdString(item.path));
			if (within(path, versions) || within(versions, path) || within(path, root) ||
			    (within(root, path) && !managed(item)))
				fail("模板托管目录或备份目录与已注册的目录冲突。");
		}
	}

	QString folder(const std::string &name) const
	{
		const auto child = QString::fromStdString(name);
		if (!component(child) || child.contains('~') || child.size() > 64)
			fail("请使用长度不超过 64 的独立模板名，不能包含路径。");
		return root + '/' + child;
	}

	QString previous(const QString &dir) const
	{
		return versions + '/' + QFileInfo(dir).fileName();
	}

	json create(const std::string &name, const json &files) const
	{
		validate(files);
		check_storage();
		const auto target = folder(name);
		local_dir(root.toStdString(), true);
		local_dir(versions.toStdString(), true);
		if (QFileInfo::exists(target) || QFileInfo::exists(previous(target)))
			fail("模板名已被使用，请换一个名称。移除模板不会删除原文件。");
		QTemporaryDir stage(versions + "/new-XXXXXX");
		if (!stage.isValid())
			fail("无法创建暂存目录。");
		const auto ready = stage.filePath("ready");
		write_tree(ready, files);
		if (!rename_dir(ready, target))
			fail("无法创建模板，请检查名称及目录权限。");
		std::string id;
		if (!add_template_dir(target.toStdString(), &id)) {
			if (!rename_dir(target, ready))
				fail("注册失败，新文件已保留。");
			fail("无法在模板库中注册该模板。");
		}
		return {{"id", id}, {"name", name}, {"revision", revision(files)}, {"managed", true},
			{"canRollback", false}};
	}
};

/* Keep exactly the previous complete tree outside every served directory.
 * Stage all writes first. A failed switch restores the live path; if Windows
 * prevents recovery we retain both copies rather than deleting either. */
void replace_tree(const QString &dir, const QString &previous, const QString &versions, const json &files,
		  const json &current)
{
	local_dir(versions.toStdString(), true);
	QTemporaryDir stage(versions + "/work-XXXXXX");
	if (!stage.isValid())
		fail("无法创建暂存目录。");
	const QString ready = stage.filePath("ready"), retired = stage.filePath("retired");
	write_tree(ready, files);
	const bool has_previous = QFileInfo::exists(previous);
	if (has_previous && read_tree(local_dir(previous.toStdString())).assets)
		fail("备份目录含额外文件，已停止更新。");
	const auto fresh = read_tree(local_dir(dir.toStdString()));
	if (fresh.assets || fresh.files != current)
		fail("模板已变化，请重新读取。");
	if (has_previous && !rename_dir(previous, retired))
		fail("无法切换历史版本。");
	const bool backed_up = rename_dir(dir, previous);
	if (backed_up && rename_dir(ready, dir))
		return;
	if ((backed_up && !rename_dir(previous, dir)) || (has_previous && !rename_dir(retired, previous))) {
		stage.setAutoRemove(false);
		fail("模板切换被占用，已保留原文件和暂存副本，请检查版本目录。");
	}
	fail("无法切换模板，原文件已保留。");
}

void check_import(const QString &path, const Library &library)
{
	const auto parent = QFileInfo(library.root).absolutePath();
	if (within(parent, path) || within(path, parent))
		fail("不允许导入插件配置目录或其父目录。");
	static const QRegularExpression system(
		QStringLiteral(R"((?:^|/)(?:Windows|Program Files(?: \(x86\))?|ProgramData|System Volume Information|obs-studio|\.ssh|\.codex|\.git|\.aws|\.livestage-versions)(?:/|$))"),
		QRegularExpression::CaseInsensitiveOption);
	if (system.match(path).hasMatch())
		fail("请将模板单独放在自己的本地模板目录中。");
}

json execute(const std::string &action, const json &args, const Library &library)
{
	if (!args.is_object())
		fail("模板命令需要对象参数。");
	if (action == "templates.list") {
		auto templates = json::array();
		for (const auto &entry : library.entries)
			templates.push_back({{"id", entry.id}, {"name", entry.name}, {"builtin", entry.builtin},
					     {"available", entry.available}, {"users", entry.users},
					     {"managed", library.managed(entry)}});
		return {{"templates", std::move(templates)}};
	}
	if (action == "templates.import") {
		const auto dir = local_dir(required(args, "path"));
		check_import(dir, library);
		read_tree(dir);
		std::string id;
		if (!add_template_dir(dir.toStdString(), &id))
			fail("无法导入模板，请检查模板库配置。");
		return {{"id", id}, {"managed", false}};
	}
	if (action == "templates.create") {
		auto files = json::object();
		merge(files, args);
		return library.create(required(args, "name"), files);
	}

	const auto id = required(args, "id");
	const auto it = std::find_if(library.entries.begin(), library.entries.end(),
				     [&](const auto &entry) { return entry.id == id; });
	if (it == library.entries.end())
		fail("模板未注册。");
	if (action == "templates.remove") {
		if (it->builtin || it->users || !remove_template_dir(id))
			fail("无法移除内置、被使用或无法保存更改的模板。");
		return {{"id", id}, {"removed", true}};
	}
	if (!it->available)
		fail("模板文件不可用。");
	const bool managed = library.managed(*it);
	const auto dir = local_dir(it->path);
	if (within(library.versions, dir) || within(dir, library.root))
		fail("不允许读取配置目录或历史版本。");
	const auto previous = library.previous(dir);
	const auto current = read_tree(dir);
	const auto rev = revision(current.files);
	if (action == "templates.read")
		return {{"id", id}, {"name", it->name}, {"managed", managed}, {"files", current.files},
			{"revision", rev}, {"hasAssets", current.assets},
			{"canRollback", managed && QFileInfo::exists(previous)}};
	if (action != "templates.update" && action != "templates.copy" && action != "templates.rollback")
		fail("不支持此模板命令。");
	if (args.contains("revision") && args.at("revision") != rev)
		fail("模板版本已变更，重新读取后再试。");
	if (current.assets)
		fail("模板含图片或字体。此接口只复制和编辑纯文本模板。");
	json next = current.files;
	if (action == "templates.copy") {
		if (args.contains("files"))
			merge(next, args);
		return library.create(required(args, "name"), next);
	}

	if (!managed)
		fail("内置模板和外部模板只读，请先复制到托管目录。");
	library.check_storage();
	if (action == "templates.rollback") {
		if (!QFileInfo::exists(previous))
			fail("还没有可回滚的版本。");
		next = read_tree(local_dir(previous.toStdString())).files;
	} else {
		merge(next, args);
	}
	if (next != current.files)
		replace_tree(dir, previous, library.versions, next, current.files);
	return {{"id", id}, {"revision", revision(next)}, {"managed", true},
		{"canRollback", QFileInfo::exists(previous)}};
}

} // namespace

json agent_templates(const std::string &action, const json &args, const std::string &managed_root)
{
	try {
		return execute(action, args, Library(managed_root));
	} catch (const std::invalid_argument &) {
		throw;
	} catch (...) {
		fail("模板操作失败，请检查参数和目录。");
	}
}

} // namespace livestage
