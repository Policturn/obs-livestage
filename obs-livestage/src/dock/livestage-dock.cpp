/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE).
 */
#include "livestage-dock.hpp"
#include "reader-panel.hpp"

#include "core/bus.hpp"
#include "core/config.hpp"
#include "core/control.hpp"
#include "core/diagnostics.hpp"
#include "core/http-server.hpp"
#include "core/livestage-core.hpp"
#include "core/process.hpp"
#include "core/test-feed.hpp"

#include <nlohmann/json.hpp>

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyleOptionButton>
#include <QStylePainter>
#include <QStringList>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <exception>
#include <functional>
#include <initializer_list>

namespace {

// Keep native keyboard handling, focus, pressed and disabled states. Icons are
// decorative and give way to the full label when the dock is narrow.
enum class Action { Danmaku, Caption, Import, Record, Mark, Folder };

QIcon action_icon(Action action, const QColor &color)
{
	QPixmap pixmap(32, 32);
	pixmap.setDevicePixelRatio(2);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(QPen(color, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	QPainterPath path;
	switch (action) {
	case Action::Danmaku:
		path.moveTo(3, 2.5);
		path.lineTo(13, 2.5);
		path.quadTo(14.5, 2.5, 14.5, 4);
		path.lineTo(14.5, 10);
		path.quadTo(14.5, 11.5, 13, 11.5);
		path.lineTo(8, 11.5);
		path.lineTo(4, 14);
		path.lineTo(4, 11.5);
		path.lineTo(3, 11.5);
		path.quadTo(1.5, 11.5, 1.5, 10);
		path.lineTo(1.5, 4);
		path.quadTo(1.5, 2.5, 3, 2.5);
		painter.drawLine(5, 7, 11, 7);
		break;
	case Action::Caption:
		painter.drawRoundedRect(QRectF(1.5, 2.5, 13, 11), 2, 2);
		painter.drawLine(4, 7, 12, 7);
		painter.drawLine(4, 10, 6, 10);
		painter.drawLine(9, 10, 12, 10);
		break;
	case Action::Import:
		painter.drawLine(8, 2, 8, 10);
		painter.drawLine(5, 7, 8, 10);
		painter.drawLine(11, 7, 8, 10);
		path.moveTo(2, 10);
		path.lineTo(2, 13.5);
		path.lineTo(14, 13.5);
		path.lineTo(14, 10);
		break;
	case Action::Record:
		painter.drawEllipse(QPointF(8, 8), 6, 6);
		painter.setBrush(color);
		painter.drawEllipse(QPointF(8, 8), 2, 2);
		break;
	case Action::Mark:
		path.moveTo(3, 14);
		path.lineTo(3, 2);
		path.cubicTo(7, 0, 9, 5, 13, 2);
		path.lineTo(13, 9);
		path.cubicTo(9, 12, 7, 7, 3, 9);
		break;
	case Action::Folder:
		path.moveTo(1.5, 3);
		path.lineTo(6, 3);
		path.lineTo(8, 5);
		path.lineTo(14.5, 5);
		path.lineTo(14.5, 13);
		path.lineTo(1.5, 13);
		path.closeSubpath();
		break;
	}
	painter.drawPath(path);
	painter.end();
	return QIcon(pixmap);
}

class QuickButton final : public QPushButton {
public:
	QuickButton(Action type, const QString &label) : QPushButton(label), action(type)
	{
		setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
		setCursor(Qt::PointingHandCursor);
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QStyleOptionButton option;
		initStyleOption(&option);
		if (!isChecked() && width() >= option.fontMetrics.horizontalAdvance(text()) + 32) {
			const auto color = option.palette.color(QPalette::Active, QPalette::ButtonText);
			if (color != icon_color) {
				icon_color = color;
				glyph = action_icon(action, color);
			}
			option.icon = glyph;
			option.iconSize = QSize(15, 15);
		}
		QStylePainter painter(this);
		painter.drawControl(QStyle::CE_PushButton, option);
	}

private:
	Action action;
	QColor icon_color;
	QIcon glyph;
};

class QuickGrid final : public QWidget {
public:
	QuickGrid(std::initializer_list<QPushButton *> actions) : buttons(actions)
	{
		grid = new QGridLayout(this);
		grid->setContentsMargins(0, 0, 0, 0);
		grid->setSpacing(6);
		arrange(3);
	}

protected:
	void resizeEvent(QResizeEvent *event) override
	{
		QWidget::resizeEvent(event);
		const int cell = buttons.front()->fontMetrics().horizontalAdvance(QStringLiteral("停止测试弹幕")) + 12;
		arrange(width() >= 3 * cell + 2 * grid->spacing() ? 3 : 2);
	}

private:
	void arrange(int columns)
	{
		if (columns == current_columns)
			return;
		current_columns = columns;
		for (int i = 0; i < 3; ++i)
			grid->setColumnStretch(i, i < columns ? 1 : 0);
		for (auto *button : buttons)
			grid->removeWidget(button);
		int index = 0;
		for (auto *button : buttons) {
			grid->addWidget(button, index / columns, index % columns);
			++index;
		}
	}

	QGridLayout *grid;
	QList<QPushButton *> buttons;
	int current_columns = 0;
};

QVBoxLayout *group(QVBoxLayout *parent, const QString &title)
{
	auto *box = new QGroupBox(title);
	parent->addWidget(box);
	auto *layout = new QVBoxLayout(box);
	layout->setContentsMargins(10, 7, 10, 10);
	layout->setSpacing(7);
	return layout;
}

QVBoxLayout *fold(QVBoxLayout *parent, const QString &title, const QString &hint, const std::function<void()> &on_open)
{
	auto *button = new QToolButton();
	button->setText(title);
	button->setToolTip(hint);
	button->setAccessibleDescription(hint);
	button->setProperty("lsFold", true);
	button->setCursor(Qt::PointingHandCursor);
	button->setCheckable(true);
	button->setArrowType(Qt::RightArrow);
	button->setIconSize(QSize(12, 12));
	button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	auto *summary = new QLabel(hint, button);
	summary->setProperty("lsTone", "muted");
	summary->setAttribute(Qt::WA_TransparentForMouseEvents);
	summary->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
	auto *line = new QHBoxLayout(button);
	line->setContentsMargins(button->fontMetrics().horizontalAdvance(title) + 44, 0, 12, 0);
	line->addWidget(summary);
	auto *body = new QWidget();
	auto *layout = new QVBoxLayout(body);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(8);
	parent->addWidget(button);
	parent->addWidget(body);
	body->hide();
	QObject::connect(button, &QToolButton::toggled, body, [button, body, on_open](bool on) {
		button->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
		if (on)
			on_open();
		body->setVisible(on);
	});
	return layout;
}

QLabel *message()
{
	auto *label = new QLabel();
	label->setTextFormat(Qt::PlainText);
	label->setWordWrap(true);
	label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	label->setVisible(false);
	return label;
}

void display(QLabel *label, const QString &text)
{
	if (label->text() != text)
		label->setText(text);
	label->setVisible(!text.isEmpty());
}

void row(QVBoxLayout *layout, std::initializer_list<QWidget *> widgets)
{
	auto *line = new QHBoxLayout();
	line->setSpacing(6);
	for (auto *widget : widgets)
		line->addWidget(widget);
	layout->addLayout(line);
}

QPushButton *website(const QString &label, const QString &url)
{
	auto *button = new QPushButton(label);
	QObject::connect(button, &QPushButton::clicked, button, [url] { QDesktopServices::openUrl(QUrl(url)); });
	return button;
}

/* Never populate an editor with a stored value, including when replacing a link. */
QLineEdit *private_field(const QString &placeholder)
{
	auto *edit = new QLineEdit();
	edit->setEchoMode(QLineEdit::Password);
	edit->setPlaceholderText(placeholder);
	edit->setInputMethodHints(Qt::ImhHiddenText | Qt::ImhSensitiveData | Qt::ImhNoPredictiveText);
	return edit;
}

QListWidget *catalog_list()
{
	auto *list = new QListWidget();
	list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
	list->setTextElideMode(Qt::ElideMiddle);
	list->setUniformItemSizes(true);
	list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
	list->setFixedHeight(3 * (list->fontMetrics().height() + 8) + 8);
	return list;
}

enum ItemRole { ItemId = Qt::UserRole, Removable, ItemPath, RoomName };

std::string selected_id(QListWidget *list)
{
	auto *item = list->currentItem();
	return item ? item->data(ItemId).toString().toStdString() : std::string();
}

/* Keep the selection and scroll position intact when only the usage count changes. */
void select_id(QListWidget *list, const std::string &id)
{
	for (int i = 0; i < list->count(); ++i) {
		if (list->item(i)->data(ItemId).toString() == QString::fromStdString(id)) {
			list->setCurrentRow(i);
			return;
		}
	}
	if (list->count())
		list->setCurrentRow(0);
}

template<typename Entries, typename Format>
void update_list(QListWidget *list, const Entries &entries, Format format)
{
	const auto id = selected_id(list);
	const QSignalBlocker block(list);
	int i = 0;
	for (const auto &entry : entries) {
		auto *item = list->item(i++);
		if (!item)
			item = new QListWidgetItem(list);
		item->setData(ItemId, QString::fromStdString(entry.id));
		format(item, entry);
	}
	while (list->count() > i)
		delete list->takeItem(i);
	if (selected_id(list) != id || !list->currentItem())
		select_id(list, id);
}

QString count_note(size_t users)
{
	return users ? QStringLiteral("%1 个源在用").arg(static_cast<qulonglong>(users)) : QStringLiteral("未使用");
}

QString journal_file(const nlohmann::json &status)
{
	const auto simulated = status.value("simulatedCount", 0ULL);
	if (simulated && simulated == status.value("count", 0ULL)) {
		auto path = QString::fromStdString(status.value("simulatedFile", ""));
		if (!path.isEmpty())
			return path;
	}
	return QString::fromStdString(status.value("file", ""));
}

QString journal_directory(const nlohmann::json &status)
{
	auto file = journal_file(status);
	if (!file.isEmpty() && QDir::isAbsolutePath(file))
		return QFileInfo(file).absolutePath();
	auto path = QString::fromStdString(status.value("sessionDirectory", ""));
	return path.isEmpty() ? QString::fromStdString(status.value("directory", "")) : path;
}

} // namespace

void LivestageDock::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);
	if (panel && event->type() == QEvent::PaletteChange)
		apply_theme();
}

void LivestageDock::apply_theme()
{
	// Scope this sheet to the scroll contents. OBS owns the surrounding dock,
	// native dialogs, fonts and palette, including live theme changes.
	const bool dark = palette().window().color().lightness() < palette().windowText().color().lightness();
	const auto sheet = QStringLiteral(R"(
		QWidget#livestagePanel { background: palette(window); }
		QFrame#quickSurface, QGroupBox, QToolButton[lsFold="true"] {
			color: palette(window-text); background: %1; border: 1px solid %2; border-radius: 10px;
		}
		QFrame#quickSurface, QGroupBox { margin: 0; }
		QGroupBox { padding: 1.55em 0 0 0; font-weight: bold; }
		QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 11px; top: 8px; }
		QLabel, QCheckBox { background: transparent; }
		QLabel#quickTitle { font-weight: bold; }
		QLabel[lsTone="muted"] { color: %3; font-weight: normal; }
		QLabel[lsTone="warning"] { color: %4; }
		QLabel#localStatus { color: %5; }
		QLabel#localStatus[offline="true"] { color: %4; }
		QToolButton[lsFold="true"] { padding: 7px 9px; margin: 0; text-align: left; min-height: 20px; }
		QPushButton {
			color: palette(window-text); background: %6; border: 1px solid %2;
			border-radius: 6px; min-width: 0; min-height: 20px; padding: 4px 5px; margin: 0;
		}
		QToolButton[lsFold="true"]:hover, QPushButton:hover { background: %7; border-color: %8; }
		QToolButton[lsFold="true"]:checked { border-color: %8; }
		QPushButton[lsTone="primary"], QPushButton:checked { color: white; background: #2465cf; border-color: #2f7cf6; }
		QPushButton[lsTone="primary"]:hover, QPushButton:checked:hover { background: #2971e4; }
		QPushButton:pressed, QPushButton:checked:pressed { color: white; background: #1c55ac; }
		QPushButton:disabled { background: %1; color: %9; border-color: %2; }
		QListWidget, QTextBrowser {
			color: palette(text); background: palette(window); border: 1px solid %2;
			border-radius: 6px; padding: 2px; selection-background-color: #2465cf; selection-color: white;
		}
		QListWidget::item { padding: 4px; border-radius: 4px; }
		QListWidget::item:hover { background: %7; }
		QListWidget::item:selected { color: white; background: #2465cf; }
		QPushButton:focus, QToolButton[lsFold="true"]:focus, QListWidget:focus, QTextBrowser:focus {
			border-color: %8;
		}
	)");
	panel->setStyleSheet(dark ? sheet.arg("#272a33", "#3b404c", "#b8bfce", "#f0bd68", "#70d8ad",
					     "#343945", "#404858", "#88b7ff", "#8d95a6")
				  : sheet.arg("#ffffff", "#dfe2e8", "#5a6371", "#985300", "#087449",
					      "#f5f6f8", "#edf4ff", "#2f7cf6", "#858b96"));
	if (diag_view) {
		diag_plain.clear();
		if (diag_view->isVisible())
			render_diag();
	}
}

LivestageDock::LivestageDock(QWidget *parent) : QWidget(parent)
{
	panel = new QWidget();
	panel->setObjectName(QStringLiteral("livestagePanel"));
	auto *layout = new QVBoxLayout(panel);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(8);
	add_quick_actions(layout);
	if (!livestage::Config::get().writable()) {
		auto *warning = message();
		warning->setProperty("lsTone", "warning");
		layout->addWidget(warning);
		display(warning, QStringLiteral("配置读取失败，已暂停写入。请核对 Windows 用户和配置文件，再重启 OBS。"));
	}
	layout->addWidget(livestage::make_reader_panel());
	add_templates(layout);
	auto *settings = fold(layout, QStringLiteral("高级设置"), QStringLiteral("链接 · 识别 · 权限 · 端口"), [this] {
		refresh_catalogs();
		sync_speech(!speech_dirty);
		sync_permissions();
	});
	advanced = settings->parentWidget();
	settings->addWidget(permission("auto_record", QStringLiteral("随 OBS 录制自动记录弹幕"),
				       QStringLiteral("跟随 OBS 录制开始与结束，无需手动切换记录。")));
	auto_record_notice = message();
	settings->addWidget(auto_record_notice);
	add_rooms(settings);
	add_speech(settings);
	add_agent_controls(fold(settings, QStringLiteral("Agent 管理"), QStringLiteral("访问与写入权限"),
				[this] { sync_permissions(); }));
	add_server(settings);
	add_diagnostics(fold(layout, QStringLiteral("链路自检"), QStringLiteral("查看或复制检查结果"),
			     [this] { render_diag(); }));
	layout->addStretch();

	auto *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidget(panel);
	apply_theme();
	auto *outer = new QVBoxLayout(this);
	outer->setContentsMargins(0, 0, 0, 0);
	outer->addWidget(scroll);

	/* The dock only needs the latest status, even during a burst of messages. */
	auto *controls = new QTimer(this);
	controls->setObjectName(QStringLiteral("livestage-controls"));
	connect(controls, &QTimer::timeout, this, [this] {
		if (isVisible())
			sync_controls();
	});
	controls->start(500);
	auto *refresh = new QTimer(this);
	connect(refresh, &QTimer::timeout, this, [this] {
		if (!isVisible())
			return;
		refresh_catalogs();
		if (advanced->isVisible())
			sync_speech();
		if (diag_view->isVisible())
			render_diag();
	});
	refresh->start(2000);
	refresh_catalogs();
	sync_controls();
}

void LivestageDock::add_quick_actions(QVBoxLayout *layout)
{
	auto *surface = new QFrame();
	surface->setObjectName(QStringLiteral("quickSurface"));
	layout->addWidget(surface);
	auto *test = new QVBoxLayout(surface);
	test->setContentsMargins(10, 9, 10, 10);
	test->setSpacing(7);
	auto *heading = new QHBoxLayout();
	auto *title = new QLabel(QStringLiteral("快捷操作"));
	title->setObjectName(QStringLiteral("quickTitle"));
	local_status = new QLabel();
	local_status->setObjectName(QStringLiteral("localStatus"));
	heading->addWidget(title);
	heading->addStretch();
	heading->addWidget(local_status);
	test->addLayout(heading);
	test_dm_btn = new QuickButton(Action::Danmaku, QStringLiteral("测试弹幕"));
	test_cap_btn = new QuickButton(Action::Caption, QStringLiteral("测试字幕"));
	test_dm_btn->setCheckable(true);
	test_cap_btn->setCheckable(true);
	test_dm_btn->setToolTip(QStringLiteral("向所有页面发送模拟弹幕、礼物、醒目留言、上舰和点赞"));
	test_cap_btn->setToolTip(QStringLiteral("向所有页面发送模拟字幕，无需启用语音识别"));
	auto *add = new QuickButton(Action::Import, QStringLiteral("导入模板…"));
	add->setEnabled(livestage::Config::get().writable());
	add->setToolTip(QStringLiteral("选择包含 index.html 的文件夹，再到来源属性中选择模板。"));
	connect(add, &QPushButton::clicked, this, &LivestageDock::add_template_folder);
	record_btn = new QuickButton(Action::Record, QStringLiteral("记录弹幕"));
	record_btn->setCheckable(true);
	record_btn->setToolTip(QStringLiteral("将弹幕记录到本机，不会开始或停止 OBS 录制。"));
	mark_btn = new QuickButton(Action::Mark, QStringLiteral("打点"));
	mark_btn->setToolTip(QStringLiteral("开始记录后，可在当前记录中插入时间标记。"));
	directory_btn = new QuickButton(Action::Folder, QStringLiteral("打开目录"));
	directory_btn->setToolTip(QStringLiteral("打开本机弹幕记录目录"));
	test->addWidget(new QuickGrid({test_dm_btn, test_cap_btn, add, record_btn, mark_btn, directory_btn}));
	record_state = message();
	record_state->setObjectName(QStringLiteral("journal-state"));
	test->addWidget(record_state);
	record_notice = message();
	record_notice->setObjectName(QStringLiteral("journal-feedback"));
	test->addWidget(record_notice);
	notice_timer = new QTimer(this);
	notice_timer->setSingleShot(true);
	connect(notice_timer, &QTimer::timeout, this, [this] { display(record_notice, {}); });
	link_status_label = message();
	link_status_label->setProperty("lsTone", "muted");
	test->addWidget(link_status_label);
	link_warning = message();
	link_warning->setProperty("lsTone", "warning");
	test->addWidget(link_warning);
	/* clicked only: polling an externally targeted test must not turn it into a broadcast. */
	connect(test_dm_btn, &QPushButton::clicked, this, [this](bool on) {
		livestage::test_feed_set(livestage::TestFeed::Danmaku, on);
		sync_controls();
	});
	connect(test_cap_btn, &QPushButton::clicked, this, [this](bool on) {
		livestage::test_feed_set(livestage::TestFeed::Caption, on);
		sync_controls();
	});
	connect(record_btn, &QPushButton::clicked, this, [this](bool on) {
		try {
			livestage::control_record(on);
			quick_feedback({});
		} catch (const std::exception &) {
			quick_feedback(QStringLiteral("无法切换记录，请检查记录目录。"));
		}
		sync_journal();
	});
	connect(mark_btn, &QPushButton::clicked, this, [this] {
		try {
			const bool marked = livestage::journal_mark("手动打点");
			quick_feedback(marked ? QStringLiteral("已打点") : QStringLiteral("未能打点，请检查记录状态。"));
		} catch (const std::exception &) {
			quick_feedback(QStringLiteral("打点失败，请检查记录状态。"));
		}
		sync_journal();
	});
	connect(directory_btn, &QPushButton::clicked, this, [this] {
		try {
			const auto status = livestage::journal_status();
			const auto path = journal_directory(status);
			if (QDir::isAbsolutePath(path) && QDir(path).exists() &&
			    QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
				return;
		} catch (const std::exception &) {
			/* A diagnostic may contain file paths. Keep the public notice generic. */
		}
		quick_feedback(QStringLiteral("无法打开目录，请确认已生成本地记录。"));
	});
}

void LivestageDock::quick_feedback(const QString &text)
{
	display(record_notice, text);
	notice_timer->start(3000);
}

void LivestageDock::sync_journal()
{
	try {
		const auto status = livestage::journal_status();
		const bool on = status.at("enabled").get<bool>();
		const bool recording = status.value("recording", false);
		const auto count = status.value("count", 0ULL);
		const auto simulated = status.value("simulatedCount", 0ULL);
		const auto dropped = status.value("dropped", 0ULL);
		const auto queued = status.value("queued", 0ULL);
		const QString time = QString::fromStdString(status.value("timecode", ""));
		const QString directory = journal_directory(status);

		QString state = on ? QStringLiteral("记录中") : QStringLiteral("未记录");
		if (on || count)
			state += QStringLiteral(" · %1 条").arg(count);
		if (simulated)
			state += QStringLiteral("（模拟 %1）").arg(simulated);
		if (recording || on) {
			state += QLatin1Char('\n');
			if (recording)
				state += status.value("paused", false) ? QStringLiteral("录制暂停 ") : QStringLiteral("录制 ");
			state += time.isEmpty() ? QStringLiteral("00:00:00") : time;
		}
		if (dropped)
			state += QStringLiteral(" · 丢弃 %1 条").arg(dropped);
		if (!status.value("error", "").empty())
			state += QStringLiteral("\n记录异常，请检查目录和磁盘空间。");
		QString detail = QFileInfo(journal_file(status)).fileName();
		if (queued)
			detail += QStringLiteral(" · %1 条待写入").arg(queued);
		record_state->setToolTip(detail.toHtmlEscaped());
		display(record_state, on || count || recording || dropped || !status.value("error", "").empty()
					      ? state
					      : QString());
		record_btn->setEnabled(true);
		record_btn->setChecked(on);
		record_btn->setText(on ? QStringLiteral("停止记录") : QStringLiteral("记录弹幕"));
		mark_btn->setEnabled(on);
		directory_btn->setEnabled(!directory.isEmpty());
	} catch (const std::exception &) {
		/* A failure must not show a speculative toggle or throw into Qt. */
		record_btn->setEnabled(false);
		mark_btn->setEnabled(false);
		directory_btn->setEnabled(false);
		display(record_state, QStringLiteral("暂时无法读取弹幕记录状态。"));
	}
}

QCheckBox *LivestageDock::permission(const std::string &key, const QString &title, const QString &hint)
{
	auto *box = new QCheckBox(title);
	box->setToolTip(hint);
	permissions.emplace(key, box);
	/* clicked only: state polling and rollback must never grant permissions. */
	connect(box, &QCheckBox::clicked, this, [this, key](bool on) {
		auto *notice = key == "auto_record" ? auto_record_notice : agent_notice;
		try {
			livestage::control_update(nlohmann::json{{key, on}});
			display(notice, {});
		} catch (const std::exception &) {
			display(notice, QStringLiteral("设置未保存，请检查本地配置。"));
		}
		sync_permissions();
	});
	return box;
}

void LivestageDock::add_agent_controls(QVBoxLayout *layout)
{
	layout->addWidget(permission("enabled", QStringLiteral("启用本机 Agent 访问"),
				     QStringLiteral("允许经鉴权的本机 Agent 读取运行状态。写入权限单独设置。")));
	agent_state = message();
	layout->addWidget(agent_state);
	auto *writes = group(layout, QStringLiteral("写入权限"));
	writes->addWidget(permission("edit", QStringLiteral("修改配置与弹幕记录"),
				     QStringLiteral("包括弹幕姬链接、服务端口、语音识别、记录开关和打点。")));
	writes->addWidget(permission("templates", QStringLiteral("管理 HTML 模板"),
				     QStringLiteral("允许 Agent 更改模板库。")));
	writes->addWidget(permission("sources", QStringLiteral("管理 OBS 来源"),
				     QStringLiteral("允许 Agent 调整来源设置。")));
	writes->addWidget(permission("tests", QStringLiteral("控制测试弹幕与字幕"),
				     QStringLiteral("测试内容可能显示在直播画面中。")));
	layout->addWidget(permission("live_lock", QStringLiteral("直播时禁止 Agent 写入"),
				     QStringLiteral("直播期间锁定以上所有写入权限，仍可读取状态。")));
	copy_auth_path = new QPushButton(QStringLiteral("复制鉴权文件路径"));
	copy_auth_path->setToolTip(QStringLiteral("仅复制本地文件位置。请勿分享文件内容。"));
	layout->addWidget(copy_auth_path);
	agent_notice = message();
	layout->addWidget(agent_notice);
	connect(copy_auth_path, &QPushButton::clicked, this, [this] {
		try {
			const auto state = livestage::control_state();
			const auto path = QString::fromStdString(state.value("token_path", ""));
			if (state.value("enabled", false) && QDir::isAbsolutePath(path) && !path.isEmpty()) {
				QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(path));
				display(agent_notice, QStringLiteral("已复制鉴权文件路径。"));
				return;
			}
		} catch (const std::exception &) {
			/* Do not put exception text, tokens or the file's contents into the dock. */
		}
		display(agent_notice, QStringLiteral("鉴权文件路径暂不可用。"));
	});
}

void LivestageDock::sync_permissions()
{
	try {
		const auto state = livestage::control_state();
		const bool enabled = state.at("enabled").get<bool>();
		int granted = 0;
		for (const auto &[key, box] : permissions) {
			const bool allowed = state.value(key, key == "live_lock");
			const bool write = key == "edit" || key == "templates" || key == "sources" || key == "tests";
			if (write && allowed)
				++granted;
			box->setChecked(allowed);
			box->setEnabled(!write || enabled);
		}
		const auto path = QString::fromStdString(state.value("token_path", ""));
		copy_auth_path->setEnabled(enabled && !path.isEmpty() && QDir::isAbsolutePath(path));
		QString summary = QStringLiteral("已关闭");
		if (enabled) {
			summary = granted ? QStringLiteral("读写 · %1 项写入权限").arg(granted) : QStringLiteral("只读");
			summary += QStringLiteral(" · 127.0.0.1:%1").arg(state.value("port", 0));
		} else if (granted) {
			summary += QStringLiteral(" · 已保留 %1 项写入权限").arg(granted);
		}
		display(agent_state, summary);
	} catch (const std::exception &) {
		for (const auto &item : permissions)
			item.second->setEnabled(false);
		copy_auth_path->setEnabled(false);
		display(agent_state, QStringLiteral("暂时无法读取 Agent 设置。"));
	}
}

void LivestageDock::add_templates(QVBoxLayout *layout)
{
	auto *tpl = group(layout, QStringLiteral("HTML 模板库"));
	template_list = catalog_list();
	template_list->setAccessibleName(QStringLiteral("HTML 模板库"));
	template_path = message();
	template_path->setProperty("lsTone", "muted");
	template_path->setTextInteractionFlags(Qt::TextSelectableByMouse);
	template_notice = message();
	tpl->addWidget(template_list);
	tpl->addWidget(template_path);
	auto *actions = new QHBoxLayout();
	template_count = message();
	template_count->setProperty("lsTone", "muted");
	actions->addWidget(template_count, 1);
	remove_btn = new QPushButton(QStringLiteral("移除"));
	remove_btn->setToolTip(QStringLiteral("仅可移除未使用的导入模板，保留原文件。"));
	remove_btn->setAccessibleName(QStringLiteral("从模板库移除所选模板"));
	actions->addWidget(remove_btn);
	tpl->addLayout(actions);
	tpl->addWidget(template_notice);
	connect(remove_btn, &QPushButton::clicked, this, &LivestageDock::remove_selected_template);
	connect(template_list, &QListWidget::currentItemChanged, this, [this] {
		display(template_notice, {});
		update_selection();
	});
}

void LivestageDock::add_rooms(QVBoxLayout *layout)
{
	auto *rooms = group(layout, QStringLiteral("星幻弹幕姬链接"));
	room_list = catalog_list();
	room_list->setAccessibleName(QStringLiteral("已保存的直播间"));
	rooms->addWidget(room_list);
	auto *add = new QPushButton(QStringLiteral("添加…"));
	add->setEnabled(livestage::Config::get().writable());
	room_edit = new QPushButton(QStringLiteral("编辑…"));
	room_remove = new QPushButton(QStringLiteral("移除"));
	room_remove->setToolTip(QStringLiteral("仅可移除未被来源使用的直播间。"));
	row(rooms, {add, room_edit, room_remove});
	room_notice = message();
	rooms->addWidget(room_notice);
	connect(add, &QPushButton::clicked, this, [this] { edit_room(true); });
	connect(room_edit, &QPushButton::clicked, this, [this] { edit_room(false); });
	connect(room_remove, &QPushButton::clicked, this, &LivestageDock::remove_selected_room);
	connect(room_list, &QListWidget::itemDoubleClicked, this, [this] { edit_room(false); });
	connect(room_list, &QListWidget::currentItemChanged, this, [this] {
		display(room_notice, {});
		update_selection();
	});
}

void LivestageDock::add_speech(QVBoxLayout *layout)
{
	auto *voice = group(layout, QStringLiteral("语音识别 · 全局"));
	speech_state = message();
	voice->addWidget(speech_state);
	speech_key = private_field(QStringLiteral("DeepSeek API Key"));
	speech_key->setAccessibleName(QStringLiteral("DeepSeek API Key"));
	voice->addWidget(speech_key);
	clear_key = new QCheckBox(QStringLiteral("清除密钥"));
	row(voice, {clear_key, website(QStringLiteral("获取密钥 ↗"), QStringLiteral("https://platform.deepseek.com/api_keys"))});
	audio_source = new QComboBox();
	audio_source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	audio_source->setMinimumContentsLength(5);
	audio_source->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	auto *refresh = new QPushButton(QStringLiteral("刷新"));
	auto *source_label = new QLabel(QStringLiteral("音频源"));
	source_label->setBuddy(audio_source);
	voice->addWidget(source_label);
	row(voice, {audio_source, refresh});
	threshold = new QSpinBox();
	threshold->setRange(0, 8000);
	threshold->setSingleStep(50);
	threshold->setSpecialValueText(QStringLiteral("0 · 全程识别"));
	auto *threshold_label = new QLabel(QStringLiteral("静音阈值"));
	threshold_label->setBuddy(threshold);
	row(voice, {threshold_label, threshold});
	auto *hint = message();
	hint->setProperty("lsTone", "warning");
	voice->addWidget(hint);
	display(hint, QStringLiteral("启用后即使未开播也会上传音频并产生费用。阈值为 0 时全程识别。"));
	speech_save = new QPushButton();
	speech_toggle = new QPushButton();
	row(voice, {speech_save, speech_toggle});
	speech_notice = message();
	voice->addWidget(speech_notice);
	voice->parentWidget()->setEnabled(livestage::Config::get().writable());

	auto changed = [this] {
		speech_dirty = true;
		display(speech_notice, QStringLiteral("有未保存的修改"));
	};
	connect(speech_key, &QLineEdit::textEdited, this, changed);
	connect(audio_source, &QComboBox::currentIndexChanged, this, changed);
	connect(threshold, &QSpinBox::valueChanged, this, changed);
	connect(clear_key, &QCheckBox::toggled, this, [this, changed](bool on) {
		changed();
		speech_key->setEnabled(!on);
		if (on)
			speech_key->clear();
		sync_speech();
	});
	connect(refresh, &QPushButton::clicked, this, [this] { refresh_audio(audio_source->currentData().toString()); });
	connect(speech_save, &QPushButton::clicked, this, [this] { apply_speech(false); });
	connect(speech_toggle, &QPushButton::clicked, this, [this] { apply_speech(true); });
	/* The scene's audio devices may only be available once this fold opens. */
}

void LivestageDock::add_server(QVBoxLayout *layout)
{
	auto *server = group(layout, QStringLiteral("本地服务端口"));
	port_spin = new QSpinBox();
	port_spin->setAccessibleName(QStringLiteral("本地服务端口"));
	port_spin->setRange(1024, 65535);
	observed_port = livestage::Config::get().server_port();
	port_spin->setValue(observed_port);
	auto *apply = new QPushButton(QStringLiteral("应用"));
	apply->setEnabled(livestage::Config::get().writable());
	row(server, {port_spin, apply});
	server_state = message();
	server->addWidget(server_state);
	connect(apply, &QPushButton::clicked, this, &LivestageDock::apply_port);
}

void LivestageDock::add_diagnostics(QVBoxLayout *layout)
{
	diag_view = new QTextBrowser();
	diag_view->setReadOnly(true);
	diag_view->setOpenLinks(false);
	diag_view->setMinimumHeight(190);
	layout->addWidget(diag_view);
	auto *recheck = new QPushButton(QStringLiteral("重新检查"));
	auto *copy = new QPushButton(QStringLiteral("复制结果"));
	row(layout, {recheck, copy});
	diag_notice = message();
	layout->addWidget(diag_notice);
	connect(recheck, &QPushButton::clicked, this, [this] {
		livestage::node_info(true);
		render_diag();
		display(diag_notice, QStringLiteral("已刷新自检结果"));
	});
	connect(copy, &QPushButton::clicked, this, [this] {
		render_diag();
		QGuiApplication::clipboard()->setText(QString::fromStdString(diag_plain));
		display(diag_notice, QStringLiteral("已复制自检结果"));
	});
}

void LivestageDock::update_selection()
{
	const bool writable = livestage::Config::get().writable();
	const auto *tpl = template_list->currentItem();
	remove_btn->setEnabled(writable && tpl && tpl->data(Removable).toBool());
	display(template_path, tpl ? tpl->data(ItemPath).toString() : QStringLiteral("模板库为空"));
	const auto *room = room_list->currentItem();
	room_edit->setEnabled(writable && room);
	room_remove->setEnabled(writable && room && room->data(Removable).toBool());
}

void LivestageDock::refresh_catalogs()
{
	const auto templates = livestage::template_catalog();
	int used = 0;
	update_list(template_list, templates, [&used](QListWidgetItem *item, const auto &tpl) {
		if (tpl.users)
			++used;
		const QString path = QDir::toNativeSeparators(QString::fromStdString(tpl.path));
		QString label = QString::fromStdString(tpl.name);
		if (!tpl.available)
			label += QStringLiteral(" · 文件缺失");
		if (tpl.builtin)
			label += QStringLiteral(" · 内置");
		if (tpl.users || !tpl.builtin)
			label += QStringLiteral(" · ") + count_note(tpl.users);
		item->setText(label);
		item->setToolTip(path.toHtmlEscaped());
		item->setData(ItemPath, tpl.builtin ? QString() : path);
		item->setData(Removable, !tpl.builtin && !tpl.users);
	});
	display(template_count, QStringLiteral("共 %1 个模板 · %2 个在用").arg(template_list->count()).arg(used));
	update_list(room_list, livestage::room_catalog(), [](QListWidgetItem *item, const auto &room) {
		const QString name = QString::fromStdString(room.name);
		item->setData(RoomName, name);
		item->setText((room.simulated ? QStringLiteral("模拟 · ") : QString()) + name +
			      QStringLiteral(" · ") + count_note(room.users));
		item->setToolTip(item->text().toHtmlEscaped());
		item->setData(Removable, !room.users);
	});
	const bool has_rooms = room_list->count() > 0;
	room_list->setVisible(has_rooms);
	room_edit->setVisible(has_rooms);
	room_remove->setVisible(has_rooms);
	update_selection();
}

void LivestageDock::add_template_folder()
{
	const auto dir = QFileDialog::getExistingDirectory(this, QStringLiteral("导入含 index.html 的模板文件夹"),
							   QString(), QFileDialog::ShowDirsOnly);
	if (dir.isEmpty())
		return;
	std::string id;
	if (!livestage::add_template_dir(dir.toStdString(), &id)) {
		quick_feedback(QStringLiteral("导入失败，请确认目录中有 index.html 且配置可保存。"));
		return;
	}
	refresh_catalogs();
	select_id(template_list, id);
	quick_feedback(QStringLiteral("模板已入库，可在来源属性里选择。"));
}

void LivestageDock::remove_selected_template()
{
	if (!remove_btn->isEnabled())
		return;
	const bool removed = livestage::remove_template_dir(selected_id(template_list));
	refresh_catalogs();
	display(template_notice, removed ? QStringLiteral("已从模板库移除，原文件保留。")
					 : QStringLiteral("无法移除，请检查模板是否在用及配置是否可写。"));
}

void LivestageDock::edit_room(bool create)
{
	const auto id = create ? std::string() : selected_id(room_list);
	if ((!create && id.empty()) || !livestage::Config::get().writable())
		return;
	auto *dialog = new QDialog(this);
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setWindowTitle(create ? QStringLiteral("添加弹幕姬链接") : QStringLiteral("编辑弹幕姬链接"));
	auto *form = new QVBoxLayout(dialog);
	auto *name = new QLineEdit();
	name->setPlaceholderText(QStringLiteral("例如：主直播间"));
	if (!create)
		name->setText(room_list->currentItem()->data(RoomName).toString());
	form->addWidget(new QLabel(QStringLiteral("备注名（来源和 HTML 可见）")));
	form->addWidget(name);
	row(form, {new QLabel(QStringLiteral("星幻弹幕姬链接")),
		   website(QStringLiteral("获取链接 ↗"),
			   QStringLiteral("https://play-live.bilibili.com/details/1675336975685?from=1"))});
	auto *link = private_field(create ? QStringLiteral("粘贴完整链接") : QStringLiteral("留空保留原链接"));
	form->addWidget(link);
	auto *notice = message();
	form->addWidget(notice);
	auto *cancel = new QPushButton(QStringLiteral("取消"));
	auto *save = new QPushButton(QStringLiteral("保存"));
	row(form, {cancel, save});
	save->setDefault(true);
	connect(cancel, &QPushButton::clicked, dialog, &QDialog::reject);
	connect(save, &QPushButton::clicked, dialog, [this, dialog, name, link, notice, id] {
		std::string error;
		if (!livestage::save_room(id, name->text().trimmed().toStdString(),
					  link->text().trimmed().toStdString(), error)) {
			display(notice, QString::fromStdString(error));
			return;
		}
		link->clear();
		refresh_catalogs();
		for (int i = 0; i < room_list->count(); ++i) {
			if (room_list->item(i)->data(RoomName).toString() == name->text().trimmed()) {
				room_list->setCurrentRow(i);
				break;
			}
		}
		display(room_notice, QStringLiteral("已保存，可在来源属性里勾选直播间。"));
		dialog->accept();
	});
	dialog->resize(360, dialog->sizeHint().height());
	dialog->open();
}

void LivestageDock::remove_selected_room()
{
	if (!room_remove->isEnabled())
		return;
	const auto id = selected_id(room_list);
	if (QMessageBox::question(this, QStringLiteral("移除直播间"),
				  QStringLiteral("移除已保存的弹幕姬链接？再次使用时需要重新添加。"),
				  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;
	std::string error;
	const bool ok = livestage::remove_room(id, error);
	refresh_catalogs();
	display(room_notice, ok ? QStringLiteral("已移除链接。") : QString::fromStdString(error));
}

void LivestageDock::refresh_audio(const QString &selected)
{
	const auto names = livestage::audio_source_names();
	const QSignalBlocker block(audio_source);
	audio_source->clear();
	audio_source->addItem(QStringLiteral("选择音频源…"), QString());
	for (const auto &name : names)
		audio_source->addItem(name, name);
	if (!selected.isEmpty() && !names.contains(selected))
		audio_source->addItem(selected + QStringLiteral("（当前不可用）"), selected);
	audio_source->setCurrentIndex(audio_source->findData(selected));
}

void LivestageDock::sync_speech(bool force)
{
	const auto voice = livestage::speech_settings();
	if (force) {
		const QSignalBlocker block(clear_key);
		clear_key->setChecked(false);
		speech_key->clear();
		speech_key->setEnabled(true);
		speech_dirty = false;
	}
	/* Scene loading may finish after the dock opens. Never overwrite an edit in progress. */
	if (!speech_dirty) {
		legacy_version = voice.legacy_version;
		const QSignalBlocker block(threshold);
		threshold->setValue(voice.threshold);
		const auto target = QString::fromStdString(voice.source);
		if (force || audio_source->currentData().toString() != target)
			refresh_audio(target);
	}
	QString state = voice.enabled ? QStringLiteral("识别已启用") : QStringLiteral("识别已暂停");
	if (voice.shared_key)
		state += voice.has_key ? QStringLiteral(" · 与海星共用密钥") : QStringLiteral(" · 请在助手设置共享密钥");
	else if (voice.has_key)
		state += voice.configured ? QStringLiteral(" · 已保存密钥") : QStringLiteral(" · 旧场景配置待确认");
	else
		state += QStringLiteral(" · 未配置密钥");
	display(speech_state, state);
	speech_key->setPlaceholderText(voice.shared_key ? QStringLiteral("已共用，填入将改用独立识别密钥") : voice.has_key ? QStringLiteral("DeepSeek API Key（留空保留）")
						     : QStringLiteral("DeepSeek API Key"));
	clear_key->setEnabled(voice.has_separate_key || clear_key->isChecked());
	const bool clear = clear_key->isChecked();
	speech_save->setText(clear ? QStringLiteral("停用并清除")
				   : (voice.enabled ? QStringLiteral("保存并继续") : QStringLiteral("保存设置")));
	speech_toggle->setText(voice.enabled ? QStringLiteral("暂停识别") : QStringLiteral("保存并启用"));
	speech_toggle->setEnabled(voice.enabled || !clear);
}

void LivestageDock::apply_speech(bool toggle)
{
	auto voice = livestage::speech_settings();
	const bool pause = toggle && voice.enabled;
	const bool clear = !pause && clear_key->isChecked();
	if (clear && QMessageBox::question(this, QStringLiteral("清除密钥"),
					   QStringLiteral("停用全局语音识别并清除已保存的密钥？旧场景文件保持原样。"),
					   QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;
	const bool enable = !clear && !pause && (toggle || voice.enabled);
	std::string error;
	if (!livestage::save_speech(enable, pause ? std::string() : speech_key->text().trimmed().toStdString(),
				    clear, pause ? voice.source : audio_source->currentData().toString().toStdString(),
				    pause ? voice.threshold : threshold->value(), error, legacy_version)) {
		sync_speech();
		display(speech_notice, QString::fromStdString(error));
		return;
	}
	/* Pausing always wins, even when pending input is invalid. Keep those edits visible. */
	sync_speech(!pause);
	if (pause)
		display(speech_notice, speech_dirty ? QStringLiteral("已暂停，输入的修改尚未保存。")
						   : QStringLiteral("已暂停识别。"));
	else
		display(speech_notice, QStringLiteral("已保存全局语音设置。"));
	sync_controls();
}

void LivestageDock::apply_port()
{
	const auto port = static_cast<uint16_t>(port_spin->value());
	const bool applied = livestage::restart_server(port);
	port_spin->setValue(livestage::Config::get().server_port());
	display(server_state, applied ? QStringLiteral("端口已应用。") : QStringLiteral("换端口失败，请检查端口占用和配置。"));
	sync_controls();
}

void LivestageDock::sync_controls()
{
	sync_journal();
	if (advanced->isVisible())
		sync_permissions();
	const auto port = livestage::Config::get().server_port();
	if (observed_port != port && !port_spin->hasFocus()) {
		observed_port = port;
		port_spin->setValue(port);
	}
	const bool dm = livestage::test_feed_running(livestage::TestFeed::Danmaku);
	const bool cap = livestage::test_feed_running(livestage::TestFeed::Caption);
	test_dm_btn->setChecked(dm);
	test_cap_btn->setChecked(cap);
	test_dm_btn->setText(dm ? QStringLiteral("停止测试弹幕") : QStringLiteral("测试弹幕"));
	test_cap_btn->setText(cap ? QStringLiteral("停止测试字幕") : QStringLiteral("测试字幕"));

	using json = nlohmann::json;
	const auto status = json::parse(livestage::bus().status_snapshot(), nullptr, false);
	int up = 0, total = 0, simulated = 0;
	QStringList warnings;
	auto *srv = livestage::server();
	const bool offline = !srv || !srv->is_listening();
	if (local_status->text().isEmpty() || local_status->property("offline").toBool() != offline) {
		local_status->setText(offline ? QStringLiteral("● 本地服务未启动") : QStringLiteral("● 本地服务正常"));
		local_status->setToolTip(offline ? QStringLiteral("请展开高级设置检查本地服务端口，或运行链路自检。")
						 : QStringLiteral("本地服务正在监听，可接收模板连接。"));
		local_status->setProperty("offline", offline);
		local_status->style()->unpolish(local_status);
		local_status->style()->polish(local_status);
	}
	if (status.is_object() && status.contains("danmaku_feeds") && status["danmaku_feeds"].is_array()) {
		for (const auto &feed : status["danmaku_feeds"]) {
			if (!feed.is_object())
				continue;
			++total;
			const bool mock = feed.value("simulated", false);
			if (mock)
				++simulated;
			if (feed.value("state", "") == "connected") {
				++up;
			} else {
				const auto name = (mock ? QStringLiteral("模拟 · ") : QString()) +
						  QString::fromStdString(feed.value("name", ""));
				warnings << name + (feed.value("state", "") == "connecting" ? QStringLiteral(" 连接中")
											    : QStringLiteral(" 未连接"));
			}
		}
	}
	const auto speech = livestage::speech_settings();
	QString voice = speech.enabled ? QStringLiteral("待命") : QStringLiteral("已暂停");
	if (speech.enabled && status.is_object()) {
		const auto state = status.value("caption", "");
		if (state == "listening")
			voice = QStringLiteral("收音中");
		else if (state == "muted")
			voice = QStringLiteral("已随音源静音");
		else if (state == "transcribing")
			voice = QStringLiteral("转写中");
		else if (state == "error")
			voice = QStringLiteral("异常，请看自检");
	}
	if (!speech.configured && speech.has_key)
		voice = QStringLiteral("待确认，请展开高级设置");
	QString summary = total ? QStringLiteral("直播间 %1/%2 已连接").arg(up).arg(total)
				: QStringLiteral("未订阅直播间");
	if (simulated)
		summary += QStringLiteral("（模拟 %1）").arg(simulated);
	summary += QStringLiteral("  ·  语音识别") + voice;
	display(link_status_label, summary);
	const auto details = warnings.join(QStringLiteral("、"));
	link_warning->setToolTip(details.toHtmlEscaped());
	display(link_warning, warnings.size() > 2 ? QStringLiteral("%1 个直播间尚未连通，悬停查看详情").arg(warnings.size())
						  : details);
}

void LivestageDock::render_diag()
{
	const auto lines = livestage::diag_collect();
	const auto report = livestage::diag_text(lines);
	if (diag_plain == report)
		return;
	diag_plain = report;
	auto esc = [](const std::string &s) { return QString::fromStdString(s).toHtmlEscaped(); };
	const bool dark = palette().window().color().lightness() < palette().windowText().color().lightness();
	const QString ok = dark ? QStringLiteral("#70d8ad") : QStringLiteral("#087449");
	const QString warn = dark ? QStringLiteral("#f0bd68") : QStringLiteral("#985300");
	const QString fail = dark ? QStringLiteral("#ff8c8c") : QStringLiteral("#b62b35");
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
	const int scroll = diag_view->verticalScrollBar()->value();
	diag_view->setHtml(html);
	diag_view->verticalScrollBar()->setValue(scroll);
}
