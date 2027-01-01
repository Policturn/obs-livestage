/* Livestage - GPL-2.0. Real file operations inside a fresh private directory,
 * an in-memory catalog, and no OBS, user configuration, or network access. */
#include "../../src/core/agent-templates.hpp"
#include "../../src/core/livestage-core.hpp"

#include <nlohmann/json.hpp>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <stdexcept>

namespace {
using json = nlohmann::json;
std::vector<livestage::TemplateChoice> catalog;
QString root;
bool reject_registration = false;

struct Failure {
	int line;
};
#define CHECK(condition) do { if (!(condition)) throw Failure{__LINE__}; } while (false)

void write_fixture(const QString &path, const QByteArray &value)
{
	CHECK(QDir().mkpath(QFileInfo(path).absolutePath()));
	QFile file(path);
	CHECK(file.open(QIODevice::NewOnly | QIODevice::WriteOnly));
	CHECK(file.write(value) == value.size());
}

json call(const std::string &action, const json &args = json::object())
{
	return livestage::agent_templates("templates." + action, args, root.toStdString());
}

void rejected(const std::string &action, const json &args)
{
	try {
		call(action, args);
	} catch (const std::invalid_argument &e) {
		CHECK(*e.what() && std::string(e.what()).find(root.toStdString()) == std::string::npos);
		return;
	}
	std::fprintf(stderr, "Unexpected success: %s\n", action.c_str());
	throw Failure{__LINE__};
}
} // namespace

namespace livestage {
std::vector<TemplateChoice> template_catalog()
{
	return catalog;
}

bool add_template_dir(const std::string &dir, std::string *out)
{
	if (reject_registration)
		return false;
	const QFileInfo path(QString::fromStdString(dir));
	CHECK(path.isDir());
	CHECK(QFileInfo::exists(path.absoluteFilePath() + "/index.html"));
	*out = "fixture-" + std::to_string(catalog.size());
	catalog.push_back({*out, path.fileName().toStdString(), dir, false, true, 0});
	return true;
}

bool remove_template_dir(const std::string &id)
{
	const auto it = std::find_if(catalog.begin(), catalog.end(), [&](auto &entry) { return entry.id == id; });
	if (it == catalog.end() || it->builtin || it->users)
		return false;
	catalog.erase(it);
	return true;
}
} // namespace livestage

namespace {
void run()
{
	QTemporaryDir temp;
	CHECK(temp.isValid());
	root = temp.filePath("config/managed");
	const auto builtin = temp.filePath("builtin");
	const auto external = temp.filePath("external");
	write_fixture(builtin + "/index.html", "<body>Built-in</body>");
	write_fixture(external + "/index.html", "<body>External</body>");
	write_fixture(external + "/styles/page.css", "body{color:red}");
	catalog.push_back({"test", "内置", builtin.toStdString(), true, true, 0});
	CHECK(call("list").at("templates").size() == 1);
	CHECK(!QFileInfo::exists(root));
	const json patch = {{"index.html", "新页面"}};
	rejected("update", {{"id", "test"}, {"files", patch}});
	rejected("remove", {{"id", "test"}});
	rejected("read", {{"id", external.toStdString()}});
	rejected("import", {{"path", "../external"}});
	rejected("import", {{"path", external.toStdString() + "/../builtin"}});
	rejected("import", {{"path", "//invalid.local/share"}});
	auto ext = call("import", {{"path", external.toStdString()}}).at("id");
	const auto before = call("read", {{"id", ext}});
	CHECK(before.at("files").size() == 2 && !before.at("managed").get<bool>());
	rejected("update", {{"id", ext}, {"files", patch}});
	rejected("rollback", {{"id", ext}});
	const auto copy = call("copy", {{"id", ext}, {"name", "直播页"}, {"files", patch}});
	const auto id = copy.at("id");
	auto read = [&] { return call("read", {{"id", id}}); };
	const auto original = read();
	CHECK(original.at("managed").get<bool>() && !original.at("canRollback").get<bool>());
	CHECK(original.at("files").at("index.html") == "新页面");
	CHECK(original.at("files").contains("styles/page.css"));
	CHECK(call("read", {{"id", ext}}) == before);
	CHECK(call("list").dump().find(temp.path().toStdString()) == std::string::npos);
	rejected("rollback", {{"id", id}});
	rejected("create", {{"name", "直播页"}, {"files", patch}});
	rejected("create", {{"name", "file"}, {"files", {{"missing.html", "no entry"}}}});
	rejected("create", {{"name", "../outside"}, {"files", patch}});
	rejected("create", {{"name", "CON"}, {"files", patch}});
	rejected("create", {{"name", "outside/"}, {"files", patch}});
	rejected("create", {{"name", "abs"}, {"files", {{"index.html", std::string(131073, 'x')}}}});
	rejected("create", {{"name", "invalid"}, {"files", {{"index.html", std::string("x\0y", 3)}}}});
	rejected("update", {{"id", id}, {"files", patch}, {"revision", "old"}});
	for (const char *name : {"../x.html", "/x.js", "C:/x.html", "x/y/../../x.js", "C:\\x.html",
				 "odd\\script.js", "file.txt", ".hidden.js", "settings.json", "secret.js",
				 "agent.token", "x:alt.js", "a//b.js", "aux.js", "INDEX.HTML"}) {
		rejected("update", {{"id", id}, {"files", {{name, "z"}}}});
	}
	CHECK(read() == original);
	const auto rev = original.at("revision");
	auto result = call("update", {{"id", id}, {"files", {{"index.html", "第二版"}, {"assets/run.js", "ok"}}},
				      {"revision", rev}});
	CHECK(result.at("canRollback").get<bool>() && result.at("revision") != rev);
	CHECK(read().at("files").size() == 3);
	CHECK(QFileInfo::exists(temp.filePath("config/.livestage-versions/直播页/index.html")));
	CHECK(!QFileInfo::exists(root + "/直播页/.livestage-versions"));
	rejected("import", {{"path", temp.filePath("config/.livestage-versions/直播页").toStdString()}});
	rejected("rollback", {{"id", id}, {"revision", rev}});
	call("rollback", {{"id", id}, {"revision", result.at("revision")}});
	CHECK(read().at("files") == original.at("files"));
	CHECK(!QFileInfo::exists(root + "/直播页/assets/run.js"));
	call("rollback", {{"id", id}});
	CHECK(read().at("files").at("index.html") == "第二版");

	catalog.back().users = 1;
	rejected("remove", {{"id", id}});
	catalog.back().users = 0;
	call("remove", {{"id", id}});
	rejected("read", {{"id", id}});
	CHECK(QFileInfo::exists(root + "/直播页/index.html"));

	reject_registration = true;
	rejected("create", {{"name", "notregistered"}, {"files", patch}});
	CHECK(!QFileInfo::exists(root + "/notregistered"));
	reject_registration = false;
	CHECK(call("create", {{"name", "全新模板"}, {"files", patch}}).at("managed").get<bool>());

	write_fixture(external + "/agent.token", "fixture");
	rejected("read", {{"id", ext}});
	rejected("import", {{"path", external.toStdString()}});
	const auto source = temp.filePath("outside.html");
	write_fixture(source, "outside");
	const auto other = temp.filePath("linked/index.html");
	CHECK(QDir().mkdir(temp.filePath("linked")));
	CHECK(CreateHardLinkW(reinterpret_cast<LPCWSTR>(other.utf16()), reinterpret_cast<LPCWSTR>(source.utf16()),
			      nullptr) != FALSE);
	rejected("import", {{"path", temp.filePath("linked").toStdString()}});
	const auto link = temp.filePath("link-dir");
	if (CreateSymbolicLinkW(reinterpret_cast<LPCWSTR>(link.utf16()), reinterpret_cast<LPCWSTR>(builtin.utf16()),
				SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE))
		rejected("import", {{"path", link.toStdString()}});
	else
		std::puts("SKIP: directory symlink creation unavailable");
}
} // namespace

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	try {
		run();
	} catch (const Failure &failure) {
		std::fprintf(stderr, "Template regression failed at line %d\n", failure.line);
		return 1;
	} catch (const std::exception &error) {
		std::fprintf(stderr, "Unexpected template error: %s\n", error.what());
		return 1;
	}
	std::puts("PASS: isolated template lifecycle, revisions, read-only originals and path guards");
	return 0;
}
