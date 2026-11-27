/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Settings dock: server, templates, test feeds.
 */
#pragma once

#include "core/bus.hpp"

#include <QWidget>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QLabel>
#include <QTimer>

#include <memory>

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

	QListWidget *template_list = nullptr;
	QSpinBox *port_spin = nullptr;
	QLabel *status_label = nullptr;
	QLabel *link_status_label = nullptr;
	QPushButton *scene_btn = nullptr;
	QPushButton *remove_btn = nullptr;
	QPushButton *test_dm_btn = nullptr;
	QPushButton *test_cap_btn = nullptr;
	QTimer *feed_sync_timer = nullptr;
	std::unique_ptr<livestage::BusSubscription> status_sub;
};
