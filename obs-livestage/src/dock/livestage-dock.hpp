/* Livestage - Copyright (C) 2026 Mishiki
 * GPL-2.0 (see LICENSE). Shared data providers, HTML library and tests.
 */
#pragma once

#include <QWidget>
#include <QStringList>

#include <cstdint>
#include <map>
#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QTextBrowser;
class QTimer;
class QVBoxLayout;

namespace livestage {
void create_dock();
QStringList audio_source_names();
}

class LivestageDock : public QWidget {
	Q_OBJECT

public:
	explicit LivestageDock(QWidget *parent = nullptr);

protected:
	void changeEvent(QEvent *event) override;

private:
	void apply_theme();
	void add_quick_actions(QVBoxLayout *layout);
	void add_agent_controls(QVBoxLayout *layout);
	QCheckBox *permission(const std::string &key, const QString &title, const QString &hint);
	void sync_permissions();
	void sync_journal();
	void quick_feedback(const QString &text);
	void add_templates(QVBoxLayout *layout);
	void add_rooms(QVBoxLayout *layout);
	void add_speech(QVBoxLayout *layout);
	void add_server(QVBoxLayout *layout);
	void add_diagnostics(QVBoxLayout *layout);

	void refresh_catalogs();
	void update_selection();
	void add_template_folder();
	void remove_selected_template();
	void edit_room(bool create);
	void remove_selected_room();
	void refresh_audio(const QString &selected);
	void sync_speech(bool force = false);
	void apply_speech(bool toggle);
	void apply_port();
	void sync_controls();
	void render_diag();

	QWidget *panel = nullptr;
	QListWidget *template_list = nullptr;
	QLabel *template_count = nullptr;
	QLabel *template_path = nullptr;
	QLabel *template_notice = nullptr;
	QPushButton *remove_btn = nullptr;
	QPushButton *test_dm_btn = nullptr;
	QPushButton *test_cap_btn = nullptr;
	QPushButton *record_btn = nullptr;
	QPushButton *mark_btn = nullptr;
	QPushButton *directory_btn = nullptr;
	QLabel *record_state = nullptr;
	QLabel *record_notice = nullptr;
	QTimer *notice_timer = nullptr;
	QLabel *local_status = nullptr;
	QLabel *link_status_label = nullptr;
	QLabel *link_warning = nullptr;
	QWidget *advanced = nullptr;
	std::map<std::string, QCheckBox *> permissions;
	QPushButton *copy_auth_path = nullptr;
	QLabel *agent_state = nullptr;
	QLabel *agent_notice = nullptr;
	QLabel *auto_record_notice = nullptr;
	QListWidget *room_list = nullptr;
	QPushButton *room_edit = nullptr;
	QPushButton *room_remove = nullptr;
	QLabel *room_notice = nullptr;
	QLineEdit *speech_key = nullptr;
	QCheckBox *clear_key = nullptr;
	QComboBox *audio_source = nullptr;
	QSpinBox *threshold = nullptr;
	QPushButton *speech_toggle = nullptr;
	QPushButton *speech_save = nullptr;
	QLabel *speech_state = nullptr;
	QLabel *speech_notice = nullptr;
	bool speech_dirty = false;
	uint64_t legacy_version = 0;
	QSpinBox *port_spin = nullptr;
	uint16_t observed_port = 0;
	QLabel *server_state = nullptr;
	QTextBrowser *diag_view = nullptr;
	QLabel *diag_notice = nullptr;
	std::string diag_plain;
};
