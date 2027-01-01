/* Livestage - GPL-2.0. Exercise the real dock and event bus under Qt minimal.
 * No OBS, external service, process launcher, desktop clipboard or file picker.
 * The test-only configuration path is provided by a disposable QTemporaryDir. */
#ifndef LIVESTAGE_CONFIG_TEST
#error This target requires the isolated config.cpp build.
#endif

#include "../../src/core/bus.hpp"
#include "../../src/core/config.hpp"
#include "../../src/core/control.hpp"
#include "../../src/core/diagnostics.hpp"
#include "../../src/core/http-server.hpp"
#include "../../src/core/livestage-core.hpp"
#include "../../src/core/panel-actions.hpp"
#include "../../src/core/process.hpp"
#include "../../src/core/providers.hpp"
#include "../../src/core/reader.hpp"
#include "../../src/core/test-feed.hpp"
#include "../../src/caption/caption-manager.hpp"
#include "../../src/danmaku/danmaku-manager.hpp"
#include "../../src/dock/livestage-dock.hpp"

#include <nlohmann/json.hpp>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPalette>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace {
std::atomic<bool> producer_called{false};
int enumerations = 0;
bool rechecked = false;
constexpr char sample_key[] = "dock-fixture-only";
constexpr char sample_room[] = "https://dock.invalid/demo?Code=fixture&Mid=1&Timestamp=1&CodeSign=dock-only";
constexpr char mock_room[] = "http://127.0.0.1:22333/livestage-mock/room/42?Code=mock&Mid=42&Timestamp=1&CodeSign=fixture";
nlohmann::json flags = {{"enabled", false}, {"edit", false}, {"templates", false}, {"sources", false},
			{"tests", false}, {"live_lock", true}, {"auto_record", false}, {"port", 17321},
			{"token_path", "X:/fixture-only/auth-path"}, {"ignored", "fixture-private-value"}};
nlohmann::json journal = {{"enabled", false}, {"recording", false}, {"paused", false}, {"timecode", "00:00:00.000"},
			  {"count", 0}, {"dropped", 0}, {"queued", 0}, {"error", ""}, {"directory", ""}};
bool reject_update = false;
bool preview_server = false;
int flag_writes = 0, record_writes = 0, markers = 0;
} // namespace

namespace livestage {
QString use_test_directory(const QTemporaryDir &dir);
nlohmann::json control_state() { return flags; }
bool control_private_path(const std::string &path) { return path.find("/private-fixture/") != std::string::npos; }
nlohmann::json journal_status() { return journal; }

void control_update(const nlohmann::json &patch)
{
	++flag_writes;
	if (reject_update || !patch.is_object() || patch.size() != 1 || !patch.begin()->is_boolean() ||
	    !flags.at(patch.begin().key()).is_boolean())
		throw std::runtime_error("fixture-private-value");
	flags.update(patch);
}

void control_record(bool on)
{
	++record_writes;
	if (reject_update)
		throw std::runtime_error("fixture-private-value");
	journal["enabled"] = on;
}

bool journal_mark(const std::string &)
{
	if (!journal.at("enabled").get<bool>())
		return false;
	++markers;
	return true;
}

QStringList audio_source_names()
{
	++enumerations;
	return {QStringLiteral("模拟麦克风"), QStringLiteral("模拟桌面")};
}

/* Status fixture only, with no socket code or background service. */
HttpServer::HttpServer(std::string, std::function<std::map<std::string, std::string>()>) {}
HttpServer::~HttpServer() = default;
HttpServer *server()
{
	static HttpServer fixture({}, {});
	return preview_server ? &fixture : nullptr;
}
bool HttpServer::is_listening() const { return preview_server; }
bool restart_server(uint16_t) { return false; }
NodeInfo node_info(bool refresh)
{
	rechecked = refresh;
	return {};
}

void refresh_livestage_sources(bool) {}
std::string link_options(const std::string &) { return {}; }
DanmakuFeed::DanmakuFeed(std::string channel) : channel_(std::move(channel)) { producer_called = true; }
DanmakuFeed::~DanmakuFeed() = default;
void DanmakuFeed::set_link(std::string) { producer_called = true; }
void caption_apply_settings(std::string, std::string, int, std::string) { producer_called = true; }
int caption_seq_next()
{
	static std::atomic<int> sequence{0};
	return ++sequence;
}
} // namespace livestage

namespace {
using namespace livestage;
using json = nlohmann::json;

struct Failure {
	int line;
};
#define CHECK(expr) do { if (!(expr)) throw Failure{__LINE__}; } while (false)

QGroupBox *section(QWidget *root, const QString &title)
{
	for (auto *box : root->findChildren<QGroupBox *>())
		if (box->title() == title)
			return box;
	throw Failure{__LINE__};
}

template<class T = QPushButton> T *button(QWidget *root, const QString &label)
{
	for (auto *b : root->findChildren<T *>())
		if (b->text() == label)
			return b;
	throw Failure{__LINE__};
}

template<class T> T *child(QWidget *root)
{
	auto *widget = root->findChild<T *>();
	CHECK(widget);
	return widget;
}

QLineEdit *editor(QWidget *parent, QLineEdit::EchoMode mode)
{
	for (auto *field : parent->findChildren<QLineEdit *>())
		if (field->echoMode() == mode)
			return field;
	throw Failure{__LINE__};
}

void test_buttons(LivestageDock &dock)
{
	auto *dm = button(&dock, "测试弹幕");
	auto *cap = button(&dock, "测试字幕");
	auto *add = button(&dock, "导入模板…");
	CHECK(dm->isVisible() && !dm->isChecked() && cap->isVisible() && !cap->isChecked());
	CHECK(add->isVisible() && add->isEnabled() && add->parentWidget() == dm->parentWidget());
	auto *reader = section(&dock, "弹幕播报");
	CHECK(reader->isVisible() && add->mapTo(&dock, QPoint()).y() < reader->mapTo(&dock, QPoint()).y());
	CHECK(reader->mapTo(&dock, QPoint()).y() < section(&dock, "HTML 模板库")->mapTo(&dock, QPoint()).y());
	CHECK(button(reader, "开启播报")->isEnabled() && button(reader, "试听")->isEnabled());
	CHECK(!button(reader, "跳过")->isEnabled() && !button(reader, "清空")->isEnabled());
	CHECK(button(reader, "明细")->isEnabled() && !reader_status().at("running").get<bool>());
	reader_stream_started();
	CHECK(!reader_status().at("running").get<bool>());
	CHECK(child<QScrollArea>(&dock)->horizontalScrollBar()->maximum() == 0);
	auto *local = dock.findChild<QLabel *>("localStatus");
	CHECK(local && local->isVisible() && local->text().contains("未启动"));

	std::mutex mutex;
	std::condition_variable progress;
	bool message = false, subtitle = false, dm_clear = false, cap_clear = false;
	auto subscription = bus().subscribe([&](const std::string &text) {
		const auto event = json::parse(text);
		if (!event.value("test", false))
			return;
		std::lock_guard<std::mutex> lock(mutex);
		message |= event.at("type") == "danmaku";
		subtitle |= event.at("type") == "caption";
		if (event.at("type") == "test_clear") {
			dm_clear |= event.at("data").at("kind") == "danmaku";
			cap_clear |= event.at("data").at("kind") == "caption";
		}
		progress.notify_one();
	});

	dm->click();
	cap->click();
	CHECK(dm->isChecked() && cap->isChecked());
	CHECK(dm->text() == "停止测试弹幕" && cap->text() == "停止测试字幕");
	{
		std::unique_lock<std::mutex> lock(mutex);
		CHECK(progress.wait_for(lock, std::chrono::seconds(3), [&] { return message && subtitle; }));
	}
	dm->click();
	CHECK(!test_feed_running(TestFeed::Danmaku) && test_feed_running(TestFeed::Caption));
	cap->click();
	CHECK(!dm->isChecked() && !cap->isChecked() && !test_feed_running(TestFeed::Caption));
	{
		std::lock_guard<std::mutex> lock(mutex);
		CHECK(dm_clear && cap_clear);
	}
	CHECK(!speech_settings().enabled && !speech_settings().has_key);
	CHECK(!reader_status().at("running").get<bool>());
}

/* Trigger one real polling cycle without waiting on a wall-clock delay. */
void poll(LivestageDock &dock)
{
	auto *timer = dock.findChild<QTimer *>("livestage-controls");
	CHECK(timer && timer->isActive());
	CHECK(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
}

void test_journal(LivestageDock &dock, const QTemporaryDir &temp)
{
	auto *record = button(&dock, "记录弹幕");
	auto *mark = button(&dock, "打点");
	auto *open = button(&dock, "打开目录");
	auto *state = dock.findChild<QLabel *>("journal-state");
	auto *feedback = dock.findChild<QLabel *>("journal-feedback");
	CHECK(state && feedback && record->isVisible() && !record->isChecked());
	CHECK(!mark->isEnabled() && !open->isEnabled());
	reject_update = true;
	record->click();
	CHECK(!record->isChecked() && !feedback->text().contains("fixture-private-value"));
	reject_update = false;
	record->click();
	CHECK(record->isChecked() && record->text() == "停止记录" && mark->isEnabled());
	mark->click();
	CHECK(markers == 1 && feedback->text().contains("已打点"));
	journal.update(nlohmann::json{{"recording", true}, {"paused", true}, {"timecode", "00:01:23.456"},
				     {"count", 7}, {"simulatedCount", 7}, {"dropped", 2},
				     {"file", temp.filePath("events.csv").toStdString()},
				     {"simulatedFile", temp.filePath("simulated.csv").toStdString()}});
	poll(dock);
	CHECK(state->text().contains("录制暂停") && state->text().contains("00:01:23.456"));
	CHECK(state->text().contains("模拟 7") && state->text().contains("丢弃 2"));
	CHECK(state->toolTip().contains("simulated.csv") && open->isEnabled());
	journal["simulatedCount"] = 2;
	poll(dock);
	CHECK(state->toolTip().contains("events.csv"));
	record->click();
	CHECK(!mark->isEnabled() && !record->isChecked());
	journal["enabled"] = true;
	poll(dock);
	CHECK(record->isChecked() && mark->isEnabled() && record_writes == 3);
	journal["enabled"] = false;
	poll(dock);
	CHECK(!record->isChecked() && record_writes == 3);
}

void test_agent(LivestageDock &dock)
{
	auto *fold = button<QToolButton>(&dock, "Agent 管理");
	auto *automatic = button<QCheckBox>(&dock, "随 OBS 录制自动记录弹幕");
	auto *enabled = button<QCheckBox>(&dock, "启用本机 Agent 访问");
	auto *lock = button<QCheckBox>(&dock, "直播时禁止 Agent 写入");
	auto *general = button<QCheckBox>(&dock, "修改配置与弹幕记录");
	auto *tpl = button<QCheckBox>(&dock, "管理 HTML 模板");
	auto *src = button<QCheckBox>(&dock, "管理 OBS 来源");
	auto *tests = button<QCheckBox>(&dock, "控制测试弹幕与字幕");
	auto *copy = button(&dock, "复制鉴权文件路径");
	CHECK(fold->isVisible() && !fold->isChecked() && !enabled->isVisible() && automatic->isVisible());
	automatic->click();
	CHECK(flags.at("auto_record") == true && flags.at("enabled") == false);
	fold->click();
	CHECK(enabled->isVisible() && !enabled->isChecked() && lock->isChecked() && !copy->isEnabled());
	CHECK(!general->isEnabled() && !tpl->isEnabled() && !src->isEnabled() && !tests->isEnabled());
	enabled->click();
	CHECK(enabled->isChecked() && copy->isEnabled() && !general->isChecked());
	tpl->click();
	CHECK(flags.at("templates") == true && flags.at("edit") == false && flags.at("sources") == false);
	src->click();
	tests->click();
	general->click();
	CHECK(flags.at("sources") == true && flags.at("tests") == true && flags.at("edit") == true);
	reject_update = true;
	lock->click();
	CHECK(lock->isChecked() && flags.at("live_lock") == true);
	reject_update = false;
	const auto before = flag_writes;
	flags["tests"] = false;
	flags["auto_record"] = false;
	flags["token_path"] = "";
	poll(dock);
	CHECK(!tests->isChecked() && !automatic->isChecked() && !copy->isEnabled() && flag_writes == before);
	for (auto *label : dock.findChildren<QLabel *>()) {
		CHECK(!label->text().contains("fixture-private-value"));
		CHECK(!label->text().contains("auth-path"));
	}
	enabled->click();
	CHECK(!enabled->isChecked() && !general->isEnabled() && automatic->isEnabled());
	fold->click();
	CHECK(!enabled->isVisible());
}

QString make_template(const QTemporaryDir &temp, const QString &name)
{
	const QString path = temp.filePath(name);
	CHECK(QDir().mkpath(path));
	QFile file(path + "/index.html");
	CHECK(file.open(QIODevice::WriteOnly));
	CHECK(file.write("<p>offline fixture</p>") > 0);
	return path;
}

void templates(LivestageDock &dock, const QString &unused_path, const std::string &used_id)
{
	auto *box = section(&dock, "HTML 模板库");
	CHECK(box->isVisible() && button(&dock, "导入模板…")->isEnabled());
	auto *list = child<QListWidget>(box);
	auto *remove = button(box, "移除");
	CHECK(list->count() == 3);
	auto select = [&](const std::string &id) {
		for (int i = 0; i < list->count(); ++i) {
			if (list->item(i)->data(Qt::UserRole).toString().toStdString() == id) {
				list->setCurrentRow(i);
				return;
			}
		}
		throw Failure{__LINE__};
	};
	select("danmaku-list");
	CHECK(!remove->isEnabled());
	select(used_id);
	CHECK(!remove->isEnabled() && list->currentItem()->text().contains("1 个源在用"));
	select(legacy_template_id(unused_path.toStdString()));
	CHECK(remove->isEnabled());
	remove->click();
	CHECK(list->count() == 2 && QFile::exists(unused_path + "/index.html"));
	CHECK(Config::get().template_dirs().size() == 1);
}

void speech(QGroupBox *box, QToolButton *advanced)
{
	auto *key = editor(box, QLineEdit::Password);
	auto *audio = child<QComboBox>(box);
	auto *threshold = child<QSpinBox>(box);
	auto *enable = button(box, "保存并启用");
	auto *save = button(box, "保存设置");
	CHECK(key->text().isEmpty() && threshold->value() == 300);
	enable->click();
	CHECK(!speech_settings().enabled && !speech_settings().configured);

	key->setText(sample_key);
	audio->setCurrentIndex(audio->findData(QStringLiteral("模拟麦克风")));
	threshold->setValue(0);
	advanced->click();
	CHECK(!box->isVisible());
	advanced->click();
	CHECK(key->text() == sample_key && threshold->value() == 0);
	save->click();
	const auto s = speech_settings();
	CHECK(s.configured && s.has_key && !s.enabled && s.threshold == 0 && s.source == "模拟麦克风");
	CHECK(key->text().isEmpty());
	enable->click();
	CHECK(speech_settings().enabled && key->text().isEmpty());
	/* Pausing must not inadvertently persist a draft change. */
	threshold->setValue(500);
	button(box, "暂停识别")->click();
	CHECK(!speech_settings().enabled && speech_settings().threshold == 0);
	CHECK(threshold->value() == 500 && speech_settings().has_key);
	save->click();
	CHECK(speech_settings().threshold == 500 && !speech_settings().enabled);
	CHECK(Config::get().snapshot().speech.key == sample_key);
}

void rooms(LivestageDock &dock, SourceBinding &page, QToolButton *advanced)
{
	auto *box = section(&dock, "星幻弹幕姬链接");
	auto *list = child<QListWidget>(box);
	CHECK(box->isVisible() && list->count() == 0);
	auto open = [&](const QString &action) {
		button(box, action)->click();
		for (auto *dialog : dock.findChildren<QDialog *>())
			if (dialog->isVisible())
				return dialog;
		throw Failure{__LINE__};
	};
	auto *add = open("添加…");
	editor(add, QLineEdit::Normal)->setText("主直播间");
	auto *link = editor(add, QLineEdit::Password);
	link->setText("invalid");
	button(add, "保存")->click();
	CHECK(add->isVisible() && room_catalog().empty());
	link->setText(sample_room);
	button(add, "保存")->click();
	CHECK(list->count() == 1 && room_catalog().size() == 1);
	const auto id = room_catalog()[0].id;
	auto *edit = open("编辑…");
	CHECK(editor(edit, QLineEdit::Password)->text().isEmpty());
	CHECK(editor(edit, QLineEdit::Normal)->text() == "主直播间");
	editor(edit, QLineEdit::Normal)->setText("联动主台");
	button(edit, "保存")->click();
	const auto catalog = room_catalog();
	CHECK(catalog.size() == 1 && catalog[0].id == id && catalog[0].name == "联动主台");
	CHECK(Config::get().snapshot().rooms.at(0).link == sample_room);
	CHECK(!list->item(0)->text().contains("CodeSign") && !list->item(0)->toolTip().contains("CodeSign"));
	page.room_ids = {id};
	bind_source(page);
	advanced->click();
	advanced->click();
	CHECK(!button(box, "移除")->isEnabled() && list->item(0)->text().contains("1 个源在用"));
	std::string error;
	CHECK(save_room({}, "备用台", mock_room, error));
	advanced->click();
	advanced->click();
	CHECK(list->count() == 2 && list->item(1)->text().contains("模拟"));
	CHECK(!list->item(1)->text().contains("CodeSign") && !list->item(1)->toolTip().contains("127.0.0.1"));
}

void test_panel(const QTemporaryDir &temp, const SourceBinding &page)
{
	const auto clean = [](const std::string &value) {
		for (const auto *secret : {sample_key, "fixture-private-value", "auth-path", "CodeSign", "anchor-fixture",
					   "secret-fragment", "events.csv", "127.0.0.1"})
			CHECK(value.find(secret) == std::string::npos);
	};
	const auto refuse = [&](const std::string &op, const json &args) {
		try {
			panel_action(op, args);
		} catch (const std::runtime_error &e) {
			CHECK(*e.what());
			clean(e.what());
			return;
		}
		throw Failure{__LINE__};
	};
	CHECK(!flags.at("enabled").get<bool>() && !journal.at("enabled").get<bool>());
	flags["token_path"] = "X:/fixture-only/auth-path";
	journal["error"] = "fixture-private-value";
	const auto id = page.room_ids.at(0);
	json feed = {{"ch", id}, {"state", "connected"}, {"anchor", "anchor-fixture"}, {"error", sample_room}};
	bus().publish("status", json{{"danmaku_feeds", json::array({feed})}}.dump());
	const auto before = enumerations;
	const auto state = panel_action("snapshot", json::object());
	clean(state.dump());
	CHECK(enumerations == before && !state.at("truncated").get<bool>());
	CHECK(state["server"]["port"] == 17321 && state["server"]["listening"] == false);
	CHECK(state["rooms"].size() == 2 && state["rooms"][0]["state"] == "connected");
	CHECK(state["rooms"][0]["uses"] == 1 && state["rooms"][1]["simulated"] == true);
	CHECK(state["rooms"][1]["state"] == "idle" && state["templates"].size() == 2);
	CHECK(state["journal"]["failed"] == true && state["journal"]["count"] == 7);
	CHECK(state["speech"]["has_key"] == true && state["speech"]["source"] == "模拟麦克风");
	CHECK(panel_action("audio.list", json::object())["sources"].size() == 2);
	CHECK(enumerations == before + 1);
	journal["error"] = "";
	for (auto kind : {"danmaku", "caption"}) {
		CHECK(panel_action("tests.set", {{"kind", kind}, {"on", true}})["tests"][kind] == true);
		CHECK(panel_action("tests.set", {{"kind", kind}, {"on", false}})["tests"][kind] == false);
	}
	const auto old_flags = flags;
	refuse("control.update", {{"enabled", true}});
	refuse("journal.set", {{"auto", true}, {"enabled", true}});
	refuse("journal.open", {{"path", sample_room}});
	refuse("journal.mark", {{"note", "手动打点"}});
	refuse("tests.set", {{"kind", sample_key}, {"on", true}});
	refuse("tests.set", {{"kind", "caption"}, {"on", sample_key}});
	reject_update = true;
	refuse("journal.set", {{"auto", true}});
	reject_update = false;
	CHECK(flags == old_flags);
	CHECK(panel_action("journal.set", {{"auto", true}})["journal"]["auto"] == true);
	CHECK(panel_action("journal.set", {{"auto", false}})["journal"]["auto"] == false);
	CHECK(flags == old_flags);
	CHECK(panel_action("journal.set", {{"enabled", true}})["journal"]["enabled"] == true);
	const auto previous_markers = markers;
	panel_action("journal.mark", {{"note", "手动打点"}});
	CHECK(markers == previous_markers + 1);
	CHECK(panel_action("journal.set", {{"enabled", false}})["journal"]["enabled"] == false);

	refuse("speech.save", {{"source", "模拟麦克风"}, {"enabled", true}, {"threshold", 8001}, {"key", sample_key}});
	refuse("speech.save", {{"source", "模拟麦克风"}, {"enabled", true}, {"threshold", 300}, {"clear_key", true}});
	clean(panel_action("speech.save", {{"source", "模拟桌面"}, {"enabled", false}, {"threshold", 350}}).dump());
	CHECK(speech_settings().threshold == 350 && speech_settings().has_key);
	refuse("rooms.remove", {{"id", id}});
	refuse("rooms.save", {{"name", "备用"}, {"link", sample_key}});
	CHECK(panel_action("rooms.reconnect", {{"id", id}})["rooms"][0]["state"] == "connecting");
	const auto mock_id = state["rooms"][1]["id"];
	clean(panel_action("rooms.save", {{"id", mock_id}, {"name", "备用修改"}}).dump());
	CHECK(room_catalog().back().name == "备用修改" && room_catalog().back().simulated);

	const auto path = make_template(temp, "独立面板模板").toStdString();
	const auto template_id = legacy_template_id(path);
	refuse("templates.import", {{"path", "../relative"}});
	refuse("templates.import", {{"path", make_template(temp, "private-fixture").toStdString()}});
	refuse("templates.remove", {{"id", page.template_id}});
	CHECK(panel_action("templates.import", {{"path", path}})["templates"].size() == 3);
	flags["streaming"] = true;
	refuse("templates.remove", {{"id", template_id}});
	refuse("rooms.remove", {{"id", mock_id}});
	flags["streaming"] = false;
	CHECK(panel_action("rooms.remove", {{"id", mock_id}})["rooms"].size() == 1);
	CHECK(panel_action("templates.remove", {{"id", template_id}})["templates"].size() == 2);
	CHECK(QFile::exists(QString::fromStdString(path) + "/index.html"));
	CHECK(add_template_dir(make_template(temp, "sk-secret-fragment").toStdString()));
	clean(panel_action("snapshot", json::object()).dump());
	CHECK(!producer_called && !reader_status().at("running").get<bool>());
}

void preview(const QString &destination)
{
	QDir output(destination);
	CHECK(!destination.isEmpty() && output.mkpath("."));
	QTemporaryDir temp(QDir::temp().filePath(QStringLiteral("livestage-preview-XXXXXX")));
	CHECK(temp.isValid() && use_test_directory(temp).startsWith(temp.path() + '/'));
	CHECK(Config::get().load());
	for (const auto &id : {"danmaku-list", "live-desk", "subtitle-bar"})
		make_template(temp, QStringLiteral("builtin/") + id);
	set_builtin_dir(temp.filePath("builtin").toStdString());
	SourceBinding page;
	page.channel = page.name = "preview-page";
	page.template_id = "danmaku-list";
	bind_source(page);
	preview_server = true;

	QApplication::setStyle("Fusion");
	QFont font(QStringLiteral("Microsoft YaHei UI"));
	font.setPixelSize(14);
	QApplication::setFont(font);
	QPalette theme;
	theme.setColor(QPalette::Window, QColor("#1d1f26"));
	theme.setColor(QPalette::Base, QColor("#272a33"));
	theme.setColor(QPalette::Button, QColor("#343945"));
	theme.setColor(QPalette::Highlight, QColor("#2465cf"));
	for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::HighlightedText}) {
		theme.setColor(role, QColor("#f5f6fa"));
		theme.setColor(QPalette::Disabled, role, QColor("#8d95a6"));
	}
	QApplication::setPalette(theme);
	// Use native Windows font shaping, but never map or activate the widget.
	LivestageDock dock;
	dock.setAttribute(Qt::WA_DontShowOnScreen);
	dock.setAttribute(Qt::WA_ShowWithoutActivating);
	dock.resize(360, 720);
	dock.show();
	const auto capture = [&](int width, const QString &name) {
		dock.resize(width, 820);
		QCoreApplication::processEvents();
		auto *last = button<QToolButton>(&dock, "链路自检");
		dock.resize(width, last->mapTo(&dock, QPoint(0, last->height())).y() + 8);
		QCoreApplication::processEvents();
		QImage image(dock.size(), QImage::Format_ARGB32_Premultiplied);
		image.fill(Qt::transparent);
		dock.render(&image);
		CHECK(image.save(output.filePath(name), "PNG"));
		CHECK(dock.width() == width && child<QScrollArea>(&dock)->horizontalScrollBar()->maximum() == 0);
		auto *first = button(&dock, "测试弹幕");
		auto *third = button(&dock, "导入模板…");
		CHECK(first->geometry().top() == third->geometry().top());
		CHECK(first->width() >= first->fontMetrics().horizontalAdvance("停止测试弹幕") + 12);
	};
	capture(360, "dock-360.png");
	capture(470, "dock-470.png");
	journal.update(json{{"enabled", true}, {"recording", true}, {"timecode", "00:13:24.860"},
			    {"count", 128}, {"directory", temp.path().toStdString()}});
	bus().publish("status", R"({"danmaku_feeds":[{"name":"主直播间","state":"connected","simulated":true}]})");
	poll(dock);
	capture(360, "dock-360-active.png");
	unbind_source(page.channel);
	CHECK(!producer_called && !enumerations && !record_writes && !flag_writes);
}

void run()
{
	QTemporaryDir temp(QDir::temp().filePath(QStringLiteral("livestage-dock-XXXXXX")));
	CHECK(temp.isValid() && use_test_directory(temp).startsWith(temp.path() + '/'));
	CHECK(Config::get().load());
	make_template(temp, "builtin/danmaku-list");
	set_builtin_dir(temp.filePath("builtin").toStdString());
	auto in_use = make_template(temp, "A/同名模板");
	auto unused = make_template(temp, "B/同名模板");
	SourceBinding page;
	page.channel = page.name = "offline-view";
	CHECK(add_template_dir(in_use.toStdString(), &page.template_id));
	CHECK(add_template_dir(unused.toStdString()));
	bind_source(page); /* No providers_start() in this binary. */

	LivestageDock dock;
	dock.resize(365, 650);
	dock.show();
	QCoreApplication::processEvents();
	auto *advanced = button<QToolButton>(&dock, "高级设置");
	auto *diag = button<QToolButton>(&dock, "链路自检");
	auto *voice = section(&dock, "语音识别 · 全局");
	auto *report = child<QTextBrowser>(&dock);
	CHECK(!advanced->isChecked() && !diag->isChecked() && !voice->isVisible() && !report->isVisible());
	CHECK(!section(&dock, "星幻弹幕姬链接")->isVisible() && !enumerations);

	test_buttons(dock);
	test_journal(dock, temp);
	templates(dock, unused, page.template_id);
	advanced->click();
	CHECK(voice->isVisible() && enumerations > 0 && !report->isVisible());
	test_agent(dock);
	speech(voice, advanced);
	rooms(dock, page, advanced);
	auto *port = section(&dock, "本地服务端口");
	auto *spin = child<QSpinBox>(port);
	spin->setValue(17341);
	button(port, "应用")->click();
	CHECK(spin->value() == Config::get().server_port() && spin->value() == 17321);

	advanced->click();
	diag_add_provider(&dock, providers_diag);
	diag->click();
	CHECK(report->isVisible() && !voice->isVisible());
	button(&dock, "重新检查")->click();
	const auto text = report->toPlainText();
	CHECK(rechecked && text.contains("联动主台") && !text.contains("CodeSign") && !text.contains(sample_key));
	diag->click();
	CHECK(!report->isVisible());
	diag_remove_provider(&dock);
	test_panel(temp, page);
	unbind_source(page.channel);
	CHECK(!producer_called && Config::get().load() && Config::get().snapshot().speech.key == sample_key);
}

} // namespace

int main(int argc, char **argv)
{
	const bool screenshots = argc == 3 && std::strcmp(argv[1], "--preview") == 0;
	qputenv("QT_QPA_PLATFORM", screenshots ? "windows" : "minimal");
	QApplication app(argc, argv);
	try {
		if (screenshots) {
			CHECK(QApplication::platformName() == "windows" && app.arguments().size() == 3);
			preview(app.arguments().at(2));
		} else {
			CHECK(QApplication::platformName() == "minimal");
			run();
		}
	} catch (const Failure &e) {
		livestage::test_feed_shutdown();
		std::fprintf(stderr, "FAIL: dock UI regression at line %d\n", e.line);
		return 1;
	} catch (...) {
		livestage::test_feed_shutdown();
		std::fprintf(stderr, "FAIL: unexpected dock UI regression error\n");
		return 1;
	}
	livestage::test_feed_shutdown();
	std::puts(screenshots ? "PASS: offline dark dock previews at 360 and 470 pixels"
			      : "PASS: offline Qt dock, test streams, journal, Agent permissions, templates, speech and rooms");
	return 0;
}
