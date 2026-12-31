#pragma once

#include <QFrame>
#include <QString>
#include <QWidget>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

class QAction;
class QLabel;
class QPushButton;
class QTimer;
class QToolButton;
class QVBoxLayout;

struct SlotSize {
	uint32_t w = 0, h = 0;
	bool horizontal() const { return w >= h; }
	bool operator==(const SlotSize &o) const { return w == o.w && h == o.h; }
};

// Dock-wide preferences, shared by every slot and scene collection.
struct DockSettings {
	bool allow_pause = false;
	std::vector<SlotSize> sizes;
	SlotSize default_horizontal;
	SlotSize default_vertical;

	static DockSettings load(); // always returns at least one size per orientation
	void save() const;
};

// One slot in the dock: scene name, state and its own controls.
class SlotRow : public QFrame {
	Q_OBJECT
public:
	explicit SlotRow(QWidget *parent = nullptr);

	std::string slot_id;

	QToolButton *rec_btn = nullptr;
	QToolButton *pause_btn = nullptr;
	QLabel *title = nullptr;
	QLabel *subtitle = nullptr;
	QToolButton *horizontal_btn = nullptr;
	QToolButton *vertical_btn = nullptr;
	QToolButton *size_btn = nullptr;
	QToolButton *more_btn = nullptr;
	QAction *configure_action = nullptr;
	QAction *replay_action = nullptr;
	QAction *enable_action = nullptr;
	QAction *remove_action = nullptr;

	const QString &title_text() const { return title_text_; }
	void set_texts(const QString &title_text, const QString &subtitle_text);
	void set_look(bool selected, bool recording, bool paused, bool enabled, bool busy);

signals:
	void clicked();
	void double_clicked();

protected:
	void mousePressEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;

private:
	void elide();
	QString title_text_;
	QString subtitle_text_;
	int look_ = -1;
};

class MultiSceneRecordDock : public QWidget {
	Q_OBJECT
public:
	explicit MultiSceneRecordDock(QWidget *parent = nullptr);
	~MultiSceneRecordDock();

	void stop_timer();

public slots:
	// Syncs the rows with the slot list and each slot's true state. Rows are
	// only recreated when slots were added, removed or replaced.
	void refresh();

private:
	void rebuild_rows();
	SlotRow *make_row(const std::string &id);
	SlotRow *row_for(const std::string &id) const;

	void on_add();
	void on_settings();
	void on_start_all();
	void on_stop_all();
	// Record and pause are toggles, so the second click of a double click
	// would undo the first. Clicks made while a stop blocks the UI are also
	// delivered right after it. Each button ignores clicks for a moment
	// counted from the END of its last action.
	bool cooling_down(const std::string &key) const;
	void start_cooldown(const std::string &key);
	void show_stopping(const std::string &id);
	void on_record(const std::string &id);
	void on_pause(const std::string &id);
	void on_configure(const std::string &id);
	void on_toggle_enabled(const std::string &id);
	void on_remove(const std::string &id);
	void set_orientation(const std::string &id, bool horizontal);
	void apply_size(const std::string &id, uint32_t width, uint32_t height);

	// Selecting a browser in the preview selects its slot, and the reverse.
	// The first acts only when the preview selection changes, so a row picked
	// by hand is not overridden.
	void follow_canvas_selection();
	void select_on_canvas(const std::string &id);
	void select_row(const std::string &id);

	QPushButton *start_all_btn_ = nullptr;
	QPushButton *stop_all_btn_ = nullptr;
	QPushButton *add_btn_ = nullptr;
	QToolButton *settings_btn_ = nullptr;
	QVBoxLayout *rows_layout_ = nullptr;
	QLabel *empty_label_ = nullptr;
	QLabel *status_label_ = nullptr;
	QWidget *scroll_ = nullptr;

	QTimer *tick_timer_ = nullptr;      // elapsed time, linked browser sizes
	QTimer *selection_timer_ = nullptr; // preview selection

	DockSettings settings_;
	std::vector<SlotRow *> rows_;
	std::string selected_id_;
	std::string last_canvas_uuid_;
	std::map<std::string, uint64_t> cooldown_until_ns_;
};
