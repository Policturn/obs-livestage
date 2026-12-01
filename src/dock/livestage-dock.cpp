/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-dock.hpp"

#include "core/config.hpp"
#include "core/diagnostics.hpp"
#include "core/http-server.hpp"
#include "core/livestage-core.hpp"
#include "core/process.hpp"
#include "core/test-feed.hpp"

#include <obs-frontend-api.h>

#include <nlohmann/json.hpp>

#include <QClipboard>
#include <QFileDialog>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QStringList>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <map>
#include <vector>

namespace livestage {

void create_dock()
{
	static LivestageDock *dock = nullptr;
	if (dock)
		return;
	dock = new LivestageDock();
	obs_frontend_add_dock_by_id("livestageDock", "Livestage", dock);
}

} // namespace livestage

LivestageDock::LivestageDock(QWidget *parent) : QWidget(parent)
{
	auto *root = new QWidget(this);
	auto *layout = new QVBoxLayout(root);

	/* --- 连接状态：弹幕 / 字幕两路现在是什么情况，为什么没连上 --- */
	auto *link_group = new QGroupBox(QStringLiteral("连接状态"), root);
	auto *link_layout = new QVBoxLayout(link_group);
	link_status_label = new QLabel(link_group);
	link_status_label->setTextFormat(Qt::PlainText); /* 桥上报的原因按纯文本显示 */
	link_status_label->setWordWrap(true);
	link_layout->addWidget(link_status_label);
	/* 状态来自总线上的 status 事件（可能在任意线程上发布），转回界面线程再改文字 */
	status_sub = livestage::bus().subscribe([this](const std::string &ev) {
		QMetaObject::invokeMethod(
			this, [this, ev] { show_status(QString::fromStdString(ev)); },
			Qt::QueuedConnection);
	});
	show_status(QString::fromStdString(livestage::bus().status_snapshot()));

	/* --- 链路自检：每一步通没通、没通该怎么办 --- */
	auto *diag_group = new QGroupBox(QStringLiteral("链路自检"), root);
	auto *diag_layout = new QVBoxLayout(diag_group);
	diag_view = new QTextBrowser(diag_group);
	diag_view->setReadOnly(true);
	diag_view->setOpenLinks(false);
	diag_view->setMinimumHeight(190);
	diag_layout->addWidget(diag_view);
	auto *diag_btns = new QHBoxLayout();
	auto *recheck_btn = new QPushButton(QStringLiteral("重新检查"), diag_group);
	auto *copy_btn = new QPushButton(QStringLiteral("复制结果"), diag_group);
	recheck_btn->setToolTip(QStringLiteral("重新问一遍 Node.js 的版本，再把每一步刷新一次"));
	copy_btn->setToolTip(QStringLiteral(
		"把自检结果复制到剪贴板（不含密钥和链接），可以直接发给别人帮忙看"));
	diag_btns->addWidget(recheck_btn);
	diag_btns->addWidget(copy_btn);
	diag_btns->addStretch();
	diag_layout->addLayout(diag_btns);
	connect(recheck_btn, &QPushButton::clicked, this, &LivestageDock::recheck_diag);
	connect(copy_btn, &QPushButton::clicked, this, &LivestageDock::copy_diag);
	/* 源是场景加载之后才来的，所以不是只画一次：定时刷新 */
	diag_timer = new QTimer(this);
	connect(diag_timer, &QTimer::timeout, this, &LivestageDock::render_diag);
	diag_timer->start(2000);

	/* --- 本地服务 --- */
	auto *server_group = new QGroupBox(QStringLiteral("本地服务端口"), root);
	auto *server_layout = new QVBoxLayout(server_group);
	auto *server_row = new QHBoxLayout();
	port_spin = new QSpinBox(server_group);
	port_spin->setRange(1024, 65535);
	port_spin->setValue(livestage::Config::get().settings.server_port);
	auto *port_btn = new QPushButton(QStringLiteral("应用"), server_group);
	status_label = new QLabel(server_group);
	server_state_label = new QLabel(server_group);
	server_row->addWidget(port_spin);
	server_row->addWidget(port_btn);
	server_row->addStretch();
	/* 面板常常浮成窄条：状态文字单独一行，免得把“端口”挤掉 */
	server_layout->addLayout(server_row);
	server_layout->addWidget(server_state_label);
	server_layout->addWidget(status_label);
	connect(port_btn, &QPushButton::clicked, this, &LivestageDock::apply_port);

	/* --- 模板 --- */
	auto *tpl_group = new QGroupBox(QStringLiteral("HTML 模板"), root);
	auto *tpl_layout = new QVBoxLayout(tpl_group);
	template_list = new QListWidget(tpl_group);
	template_list->setMinimumHeight(120);
	auto *tpl_btns = new QHBoxLayout();
	auto *add_btn = new QPushButton(QStringLiteral("添加文件夹…"), tpl_group);
	remove_btn = new QPushButton(QStringLiteral("移除"), tpl_group);
	scene_btn = new QPushButton(QStringLiteral("添加到场景"), tpl_group);
	tpl_btns->addWidget(add_btn);
	tpl_btns->addWidget(remove_btn);
	tpl_btns->addStretch();
	tpl_btns->addWidget(scene_btn);
	tpl_layout->addWidget(template_list);
	tpl_layout->addLayout(tpl_btns);
	connect(add_btn, &QPushButton::clicked, this, &LivestageDock::add_template_folder);
	connect(remove_btn, &QPushButton::clicked, this, &LivestageDock::remove_selected_template);
	connect(scene_btn, &QPushButton::clicked, this, &LivestageDock::add_selected_to_scene);

	/* --- 测试：两个开关，打开后持续按节奏发随机内容 --- */
	auto *test_group = new QGroupBox(QStringLiteral("链路测试"), root);
	auto *test_layout = new QHBoxLayout(test_group);
	test_dm_btn = new QPushButton(test_group);
	test_cap_btn = new QPushButton(test_group);
	test_dm_btn->setToolTip(QStringLiteral(
		"打开后每 2 秒发送一条随机弹幕（弹幕 / 礼物 / 醒目留言 / 上舰 / 点赞），所有模板都能收到"));
	test_cap_btn->setToolTip(QStringLiteral(
		"打开后持续发送随机字幕：先逐字给出中间结果，再给出定稿"));
	for (QPushButton *btn : {test_dm_btn, test_cap_btn}) {
		btn->setCheckable(true);
		/* “发送中”比默认文字宽，按宽的那个留位，免得切换时左右跳动 */
		int wide = std::max(btn->fontMetrics().horizontalAdvance(QStringLiteral("测试弹幕 · 发送中")),
				    btn->fontMetrics().horizontalAdvance(QStringLiteral("测试字幕 · 发送中")));
		btn->setMinimumWidth(wide + 40);
		test_layout->addWidget(btn);
	}
	test_layout->addStretch();
	/* 只响应用户的点击。不能用 toggled：对状态时的 setChecked 也会触发它，
	 * 于是测试流被自己用“不带频道”重开一遍，接口指定的频道半秒内就丢了 */
	connect(test_dm_btn, &QPushButton::clicked, this, [](bool on) {
		livestage::test_feed_set(livestage::TestFeed::Danmaku, on);
	});
	connect(test_cap_btn, &QPushButton::clicked, this, [](bool on) {
		livestage::test_feed_set(livestage::TestFeed::Caption, on);
	});
	/* 开关状态以测试流本身为准（它也可能被 /api/test/feed 改过） */
	feed_sync_timer = new QTimer(this);
	connect(feed_sync_timer, &QTimer::timeout, this, &LivestageDock::sync_test_feeds);
	feed_sync_timer->start(500);
	sync_test_feeds();

	layout->addWidget(link_group);
	layout->addWidget(diag_group);
	layout->addWidget(server_group);
	layout->addWidget(tpl_group);
	layout->addWidget(test_group);
	layout->addStretch();
	/* 面板比窗口高的时候可以滚动，别把下面几组挡掉 */
	auto *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidget(root);
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->addWidget(scroll);

	refresh_templates();
	render_diag();
}

/* ------------------------------------------------------- 链路自检 */

void LivestageDock::render_diag()
{
	std::vector<livestage::DiagLine> lines = livestage::diag_collect();
	diag_plain = livestage::diag_text(lines);
	show_diag(lines);

	/* 端口那一行说真话：监听上了才是“运行中" */
	livestage::HttpServer *srv = livestage::server();
	QString state;
	if (srv && srv->is_listening()) {
		state = QStringLiteral("127.0.0.1:%1 运行中").arg(srv->port());
	} else {
		QString why = srv ? QString::fromStdString(srv->last_error())
				  : QStringLiteral("还没启动");
		state = QStringLiteral("本地服务没有启动") +
			(why.isEmpty() ? QString() : QStringLiteral("：") + why) +
			QStringLiteral("。见上面的链路自检");
	}
	if (server_state_label->text() != state)
		server_state_label->setText(state);
}

void LivestageDock::recheck_diag()
{
	livestage::node_info(true);
	render_diag();
}

void LivestageDock::copy_diag()
{
	QGuiApplication::clipboard()->setText(QString::fromStdString(diag_plain));
	status_label->setText(QStringLiteral("自检结果已复制"));
}

/* 有颜色的显示：通的绿点，要留意的黄色，没通的红叉，后面跟一行“怎么办" */
void LivestageDock::show_diag(const std::vector<livestage::DiagLine> &lines)
{
	auto esc = [](const std::string &s) { return QString::fromStdString(s).toHtmlEscaped(); };
	/* 深色浅色主题里都看得清的几种颜色 */
	const QString ok = QStringLiteral("#4caf50");
	const QString warn = QStringLiteral("#e0a63a");
	const QString fail = QStringLiteral("#e05a5a");
	QString html = QStringLiteral("<div style='white-space:pre-wrap'>");
	bool first = true;
	for (const livestage::DiagLine &line : lines) {
		QString mark, color;
		switch (line.state) {
		case livestage::DiagState::Ok:
			mark = QStringLiteral("●");
			color = ok;
			break;
		case livestage::DiagState::Warn:
			mark = QStringLiteral("!");
			color = warn;
			break;
		case livestage::DiagState::Fail:
			mark = QStringLiteral("✘");
			color = fail;
			break;
		case livestage::DiagState::Info:
			mark = QStringLiteral("·");
			break;
		}
		int indent = line.depth > 0 ? 16 : 0;
		if (line.depth == 0 && !first)
			html += QStringLiteral("<div style='height:6px'></div>");
		first = false;
		html += QStringLiteral("<div style='margin-left:%1px'><span style='color:%2'>%3</span> ")
			    .arg(indent)
			    .arg(color, mark);
		if (line.depth == 0)
			html += QStringLiteral("<b>") + esc(line.name) + QStringLiteral("</b>");
		else
			html += esc(line.name);
		html += QStringLiteral("：") + esc(line.detail) + QStringLiteral("</div>");
		if (!line.hint.empty())
			html += QStringLiteral(
					"<div style='margin-left:%1px; color:%2'>怎么办：%3</div>")
				    .arg(indent + 14)
				    .arg(line.state == livestage::DiagState::Fail ? fail : warn,
					 esc(line.hint));
	}
	html += QStringLiteral("</div>");
	diag_view->setHtml(html);
}
void LivestageDock::refresh_templates()
{
	template_list->clear();
	auto templates = livestage::templates_all();
	bool has_user = false;
	auto user_dirs = livestage::Config::get().settings.template_dirs;
	/* 自定义与否看文件夹名是否就是这个 id。不能用“路径里包含 id”：
	 * 内置模板的 id（比如 "danmaku-list"）出现在别人的路径里就被算成自定义了 */
	std::vector<std::string> user_ids;
	for (auto &u : user_dirs)
		user_ids.push_back(livestage::u8path(u).filename().u8string());
	for (auto &[id, path] : templates) {
		bool is_user = std::find(user_ids.begin(), user_ids.end(), id) != user_ids.end();
		auto *item = new QListWidgetItem(QString::fromStdString(id) +
						 (is_user ? QStringLiteral("  (自定义)") : QStringLiteral("  (内置)")),
						 template_list);
		item->setData(Qt::UserRole, QString::fromStdString(id));
		item->setData(Qt::UserRole + 1, is_user);
	}
}

void LivestageDock::add_template_folder()
{
	QString dir = QFileDialog::getExistingDirectory(
		this, QStringLiteral("选择模板文件夹（内含 index.html）"), QString(),
		QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
	if (dir.isEmpty())
		return;
	if (!livestage::add_template_dir(dir.toStdString())) {
		status_label->setText(QStringLiteral("添加失败：文件夹缺少 index.html 或重名"));
		return;
	}
	refresh_templates();
}

void LivestageDock::remove_selected_template()
{
	auto *item = template_list->currentItem();
	if (!item || !item->data(Qt::UserRole + 1).toBool())
		return;
	livestage::remove_template_dir(item->data(Qt::UserRole).toString().toStdString());
	refresh_templates();
}

void LivestageDock::add_selected_to_scene()
{
	auto *item = template_list->currentItem();
	if (!item)
		return;
	std::string id = item->data(Qt::UserRole).toString().toStdString();
	if (livestage::add_browser_source(id))
		status_label->setText(QStringLiteral("已添加/更新浏览器源"));
	else
		status_label->setText(QStringLiteral("添加失败"));
}

void LivestageDock::sync_test_feeds()
{
	const QString names[] = {QStringLiteral("测试弹幕"), QStringLiteral("测试字幕")};
	QPushButton *buttons[] = {test_dm_btn, test_cap_btn};
	const livestage::TestFeed kinds[] = {livestage::TestFeed::Danmaku,
					     livestage::TestFeed::Caption};
	for (int i = 0; i < 2; i++) {
		bool on = livestage::test_feed_running(kinds[i]);
		/* 只改显示。setChecked 会发 toggled，但开关没接 toggled，不会反过来去改测试流 */
		if (buttons[i]->isChecked() != on)
			buttons[i]->setChecked(on);
		buttons[i]->setText(on ? names[i] + QStringLiteral(" · 发送中") : names[i]);
	}
}

void LivestageDock::show_status(const QString &event)
{
	using json = nlohmann::json;
	json ev = json::parse(event.toStdString(), nullptr, false);
	if (ev.is_discarded() || ev.value("type", "") != "status" || !ev.contains("data"))
		return;
	const json &d = ev["data"];
	auto text = [&](const char *key) {
		return QString::fromStdString(d.value(key, ""));
	};
	auto label = [](const std::map<std::string, QString> &names, const QString &state,
			const QString &fallback) {
		auto it = names.find(state.toStdString());
		return it == names.end() ? fallback : it->second;
	};
	/* 字幕在两次识别之间本来就没有连接，所以“空闲/未连接”都算待命 */
	static const std::map<std::string, QString> DANMAKU = {
		{"connected", QStringLiteral("已连接")},
		{"connecting", QStringLiteral("连接中…")},
		{"disconnected", QStringLiteral("未连接")},
	};
	static const std::map<std::string, QString> CAPTION = {
		{"listening", QStringLiteral("收音中")},
		{"transcribing", QStringLiteral("转写中")},
		{"idle", QStringLiteral("待命")},
		{"disconnected", QStringLiteral("待命")},
		{"error", QStringLiteral("出错")},
	};
	QString caption = label(CAPTION, text("caption"), QStringLiteral("待命"));

	/* 弹幕按源各连各的：一个源一行。没有源填链接时只写“未连接" */
	QStringList lines;
	QStringList errors;
	json feeds = d.value("danmaku_feeds", json::array());
	if (feeds.empty()) {
		lines << QStringLiteral("弹幕：") +
			       label(DANMAKU, text("danmaku"), QStringLiteral("未连接"));
	} else {
		QStringList each;
		size_t up = 0;
		for (const json &f : feeds) {
			QString name = QString::fromStdString(f.value("name", ""));
			QString state = QString::fromStdString(f.value("state", "disconnected"));
			if (state == "connected")
				up++;
			QString line = label(DANMAKU, state, QStringLiteral("未连接"));
			QString anchor = QString::fromStdString(f.value("anchor", ""));
			if (!anchor.isEmpty())
				line += QStringLiteral("（") + anchor + QStringLiteral("）");
			each << name + QStringLiteral("：") + line;
			QString err = QString::fromStdString(f.value("error", ""));
			if (!err.isEmpty())
				errors << name + QStringLiteral("：") + err;
		}
		if (each.size() == 1) {
			lines << QStringLiteral("弹幕：") + each.first();
		} else {
			lines << QStringLiteral("弹幕：%1 个源，%2 个已连接").arg(each.size()).arg((uint)up);
			for (const QString &line : each)
				lines << QStringLiteral("　") + line;
		}
	}
	lines << QStringLiteral("字幕：") + caption;
	/* 有原因就单独一行，写明是哪个源：链接过期、识别服务拒绝…… */
	for (const QString &err : errors)
		lines << err;
	QString caption_error = text("caption_error");
	if (!caption_error.isEmpty())
		lines << QStringLiteral("字幕：") + caption_error;
	QString out = lines.join(QLatin1Char('\n'));
	if (link_status_label->text() != out)
		link_status_label->setText(out);
}

void LivestageDock::apply_port()
{
	uint16_t port = (uint16_t)port_spin->value();
	livestage::Config::get().update([port](livestage::Settings &s) { s.server_port = port; });
	if (livestage::restart_server(port)) {
		status_label->setText(QStringLiteral("服务已重启于端口 %1。模板页面要重新打开才会用新端口").arg(port));
		port_spin->setValue(port);
	} else {
		/* 原因（多半是端口被占）写在下面那行和链路自检里 */
		status_label->setText(QStringLiteral("换端口失败"));
	}
	render_diag();
}
