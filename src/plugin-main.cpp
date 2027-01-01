#include <obs.h>
#include <obs-module.h>
#include <obs-frontend-api.h>

#include "manager.hpp"
#include "ui-dock.hpp"
#include "plugin-main.hpp"

#include <QMainWindow>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-multi-scene-record", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Multi-Scene Record";
}
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Independent per-scene recording and replay buffers";
}

static MultiSceneRecordDock *g_dock = nullptr;

MultiSceneRecordDock *get_dock()
{
	return g_dock;
}

void notify_dock_refresh()
{
	obs_queue_task(
		OBS_TASK_UI,
		[](void *) {
			if (auto *dock = get_dock())
				dock->refresh();
		},
		nullptr, false);
}

// The dock must be registered during obs_module_load: OBS restores the saved
// dock layout (QMainWindow::restoreState) BEFORE it emits FINISHED_LOADING, and
// Qt ignores the saved position of any dock that does not exist at that moment.
static void create_dock()
{
	if (g_dock)
		return;
	auto *main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!main_window)
		return;
	auto *dock = new MultiSceneRecordDock(main_window);
	if (!obs_frontend_add_dock_by_id("multi_scene_record_dock", "Multi-Scene Record", dock)) {
		delete dock;
		return;
	}
	g_dock = dock;
	QObject::connect(g_dock, &QObject::destroyed, []() { g_dock = nullptr; });
}

// Named (non-lambda) so it can be passed to obs_frontend_remove_event_callback
// on module unload. A lambda has no stable address to unregister.
static void dock_event_cb(enum obs_frontend_event event, void *)
{
	// CLEANUP also comes at exit, before EXIT and before OBS checks that every
	// source was released.
	if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING ||
	    event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP) {
		slot_monitor::stop_all();
		keep_audio::suspend();
		return;
	}
	if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED) {
		keep_audio::resume();
		return;
	}
	if (event == OBS_FRONTEND_EVENT_EXIT) {
		slot_monitor::stop_all();
		keep_audio::suspend();
		if (g_dock)
			g_dock->shutdown_ui();
		return;
	}
	if (event != OBS_FRONTEND_EVENT_FINISHED_LOADING)
		return;
	// Fallback in case the main window was not available at module load.
	create_dock();
	// The dock was built before the slots were loaded: repaint it now.
	if (g_dock)
		g_dock->refresh();
	keep_audio::resume();
}

bool obs_module_load(void)
{
	blog(LOG_INFO, "[multi-scene-rec] loading v%s", PLUGIN_VERSION);
	keep_audio::register_source();
	SlotManager::instance().init();

	// Create the dock now so OBS can restore its saved position and visibility.
	create_dock();
	obs_frontend_add_event_callback(&dock_event_cb, nullptr);

	return true;
}

void obs_module_unload(void)
{
	blog(LOG_INFO, "[multi-scene-rec] unloading");
	SlotManager::instance().shutdown();

	// Remove the event callback so it cannot fire into unmapped code after unload.
	// Do NOT touch g_dock here — Qt owns the widget (parented via add_dock_by_id)
	// and may have already destroyed it as a child of the closing main window.
	// The dock stops its own timer in its destructor.
	obs_frontend_remove_event_callback(&dock_event_cb, nullptr);
	g_dock = nullptr;
}
