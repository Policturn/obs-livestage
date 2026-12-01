/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Settings dock: connection status, chain self-check,
 * server, templates, test feeds.
 */
#pragma once

#include "core/bus.hpp"
#include "core/diagnostics.hpp"

#include <QWidget>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QLabel>
#include <QTextBrowser>
#include <QTimer>

#include <memory>
#include <string>
#include <vector>

class LivestageDock : public QWidget {
	Q_OBJECT

public:
	explicit LivestageDock(QWidget *parent = nullptr);

private:
	void refresh_templates();
	void add_template_folder();
	void remove_selected_template();
	void add_selected_to_scene();
	void sync_test_feeds();
	void show_status(const QString &event);
	void apply_port();

	/* 链路自检：定时刷新；“重新检查”先重新问一遍 Node.js */
	void render_diag();
	void recheck_diag();
	void copy_diag();
	void show_diag(const std::vector<livestage::DiagLine> &lines);

	QListWidget *template_list = nullptr;
	QSpinBox *port_spin = nullptr;
	QLabel *status_label = nullptr;        /* transient messages */
	QLabel *server_state_label = nullptr;  /* whether the local server is really up */
	QLabel *link_status_label = nullptr;
	QTextBrowser *diag_view = nullptr;
	QPushButton *scene_btn = nullptr;
	QPushButton *remove_btn = nullptr;
	QPushButton *test_dm_btn = nullptr;
	QPushButton *test_cap_btn = nullptr;
	QTimer *feed_sync_timer = nullptr;
	QTimer *diag_timer = nullptr;
	std::string diag_plain; /* what "复制结果" copies */
	std::unique_ptr<livestage::BusSubscription> status_sub;
};
