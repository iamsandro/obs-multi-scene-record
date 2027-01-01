#pragma once

#include "slot.hpp"

#include <obs.h>

#include <QByteArray>
#include <QFrame>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

class QAction;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;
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
	bool keep_audio = false; // audio of off-air scenes stays active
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
	QToolButton *interact_btn = nullptr; // only with a browser in the scene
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

// Live picture of a scene, cropped to exactly what its slot records.
class ScenePreview : public QWidget {
	Q_OBJECT
public:
	explicit ScenePreview(QWidget *parent = nullptr);
	~ScenePreview();

	void set_target(const std::string &scene_name, uint32_t width, uint32_t height);
	void set_rendering(bool on);
	QPaintEngine *paintEngine() const override { return nullptr; } // drawn by OBS

signals:
	void clicked();
	void double_clicked();

protected:
	bool event(QEvent *e) override;
	void paintEvent(QPaintEvent *e) override;
	void resizeEvent(QResizeEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseDoubleClickEvent(QMouseEvent *e) override;

private:
	void create_display();
	void destroy_display();
	void release_scene();
	QSize pixel_size() const;
	static void draw(void *param, uint32_t cx, uint32_t cy);

	obs_display_t *display_ = nullptr;
	std::string scene_name_;

	// Shared with the graphics thread. Only a weak reference is held, so an
	// open preview never delays closing a scene collection.
	std::mutex mtx_;
	obs_weak_source_t *scene_ = nullptr;
	uint32_t width_ = 0;
	uint32_t height_ = 0;
};

// Volume of a slot's scene, with an icon that is green while sound reaches the
// slot's own tracks in OBS's mix, which is what gets recorded.
class AudioStrip : public QWidget {
	Q_OBJECT
public:
	explicit AudioStrip(QWidget *parent = nullptr);
	~AudioStrip();

	void set_state(const SceneSlot::Config &cfg, const QString &tracks_text, bool recording, bool listening);
	void push_peak(float peak); // linear, about every 50 ms
	void set_expanded(bool expanded);

	QToolButton *listen_btn = nullptr;
	QToolButton *expand_btn = nullptr;
	uint32_t tracks = 0;

private:
	static constexpr int kSilentTicks = 60; // 3 s
	void update_icon();
	void show_volume();
	void set_volume(int position);

	QLabel *icon_ = nullptr;
	QSlider *volume_ = nullptr;
	QLabel *tracks_label_ = nullptr;
	obs_fader_t *fader_ = nullptr; // same scale as OBS's mixer
	SceneSlot::Config cfg_;
	bool recording_ = false; // and not paused
	QString silence_reason_;
	int listening_ = -1;
	int silent_ticks_ = kSilentTicks;
};

// What the slot's main source shows: the address of a browser or the window of
// a capture, both editable in place, and a button for its properties.
class SourceBar : public QWidget {
	Q_OBJECT
public:
	explicit SourceBar(QWidget *parent = nullptr);

	void set_slot(const SceneSlot::Config &cfg);

	QToolButton *properties_btn = nullptr;

private:
	obs_source_t *source() const; // with a reference; null if gone
	void apply_url();
	void fill_windows();

	std::string source_name_;
	const char *window_key_ = nullptr; // setting that holds the window
	QLineEdit *url_ = nullptr;
	QToolButton *window_ = nullptr;
	QLabel *name_ = nullptr;
};

// Peak of each of OBS's audio tracks, read from the same mix the encoders use.
class TrackMeter {
public:
	TrackMeter() = default;
	~TrackMeter() { disconnect(); }
	TrackMeter(const TrackMeter &) = delete;
	TrackMeter &operator=(const TrackMeter &) = delete;

	void connect();
	void disconnect();
	float take_peak(size_t track); // and start a new reading

private:
	static void on_audio(void *param, size_t track, struct audio_data *data);
	audio_t *audio_ = nullptr;
	size_t planes_ = 0;
	std::atomic<float> peaks_[MAX_AUDIO_MIXES] = {};
};

// One preview with its controls.
struct SlotTile {
	QFrame *frame = nullptr;
	AudioStrip *audio = nullptr;
	SourceBar *source = nullptr;
	ScenePreview *preview = nullptr;
	SlotRow *row = nullptr;
	int look = -1;
};

// Window with every slot at once. Deleted when closed, which also stops
// rendering the previews.
class MultiviewWindow : public QWidget {
	Q_OBJECT
public:
	MultiviewWindow();
	~MultiviewWindow();

	void set_tiles(std::vector<SlotTile> tiles); // takes ownership of the frames
	void toggle_full_screen();

	// Shows a single slot over the whole screen, or goes back to all of
	// them. There, a click on the picture hides or shows its controls.
	void toggle_solo(const std::string &slot_id);
	bool is_solo(const std::string &slot_id) const { return solo_id_ == slot_id; }
	void picture_clicked();
	void picture_double_clicked();

	// Makes another top-level window belong to this one: it stays above it
	// and is closed with it.
	void adopt(QWidget *window);

	std::vector<SlotTile> tiles;
	QPushButton *start_all_btn = nullptr;
	QPushButton *stop_all_btn = nullptr;
	QLabel *status = nullptr;

protected:
	void resizeEvent(QResizeEvent *e) override;
	void changeEvent(QEvent *e) override;
	void closeEvent(QCloseEvent *e) override;

private:
	void arrange();
	void close_adopted();
	void leave_solo();
	void show_controls(bool visible);
	void update_rendering();
	std::string solo_id_;
	bool full_before_solo_ = false;
	QByteArray geometry_before_solo_;
	QTimer *click_timer_ = nullptr;
	QWidget *top_ = nullptr;
	void update_levels();
	TrackMeter meter_;
	QTimer *level_timer_ = nullptr;
	std::vector<QPointer<QWidget>> adopted_;
	QGridLayout *grid_ = nullptr;
	QWidget *area_ = nullptr;
	QLabel *empty_ = nullptr;
	QPushButton *full_btn_ = nullptr;
	int columns_ = 0;
};

class MultiSceneRecordDock : public QWidget {
	Q_OBJECT
public:
	explicit MultiSceneRecordDock(QWidget *parent = nullptr);
	~MultiSceneRecordDock();

	// Stops the timers and closes the multiview. Must run before OBS shuts
	// its graphics down.
	void shutdown_ui();

public slots:
	// Syncs the rows with the slot list and each slot's true state. Rows are
	// only recreated when slots were added, removed or replaced.
	void refresh();

private:
	void rebuild_rows();
	SlotRow *make_row(const std::string &id);
	SlotRow *row_for(const std::string &id) const;
	SlotTile make_tile(const std::string &id);
	void open_multiview();
	QWidget *popup_parent(); // the window the user is working in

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
	void on_interact(const std::string &id);
	void on_properties(const std::string &id);
	void attach_window_to_multiview(const char *class_name);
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
	QToolButton *multiview_btn_ = nullptr;
	QPointer<MultiviewWindow> multiview_;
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
