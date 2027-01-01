#include "manager.hpp"
#include "plugin-main.hpp"

#include <algorithm>
#include <mutex>
#include <vector>

SlotManager &SlotManager::instance()
{
	static SlotManager m;
	return m;
}

void SlotManager::init()
{
	obs_frontend_add_event_callback(&SlotManager::frontend_event_cb, this);
	obs_frontend_add_save_callback(&SlotManager::save_cb, this);
}

void SlotManager::shutdown()
{
	obs_frontend_remove_event_callback(&SlotManager::frontend_event_cb, this);
	obs_frontend_remove_save_callback(&SlotManager::save_cb, this);
	stop_all();
	unregister_all_hotkeys();
	std::lock_guard<std::mutex> lk(mtx_);
	slots_.clear();

	// After stop_all() every consumer released, so the registry must already
	// be empty. Defensively clear it AFTER stop_all() and flag any leak:
	// erasing runs ~SharedEncoder for any surviving context (encoder->view->
	// scene order) so nothing leaks across module unload / OBS exit.
	// shared_mtx_ is a strict leaf; taking it while holding mtx_ keeps the
	// global order (mtx_ -> ... -> shared_mtx_) and never inverts it.
	std::lock_guard<std::mutex> slk(shared_mtx_);
	for (auto &kv : shared_) {
		blog(LOG_ERROR, "[multi-scene-rec] leaked shared encoder context for group '%s' at shutdown",
		     kv.first.c_str());
	}
	shared_.clear();
}

// ----------------------------------------------------------------------------
// CRUD
// ----------------------------------------------------------------------------

void SlotManager::rebuild_id_index()
{
	id_index_.clear();
	for (size_t i = 0; i < slots_.size(); ++i)
		id_index_[slots_[i]->config().id] = i;
}

SlotManager::SlotSnapshot SlotManager::snapshot_slots() const
{
	std::lock_guard<std::mutex> lk(mtx_);
	return {slots_, generation_}; // copies shared_ptrs under mtx_
}

size_t SlotManager::slot_count() const
{
	std::lock_guard<std::mutex> lk(mtx_);
	return slots_.size();
}

SceneSlot *SlotManager::slot_at(size_t i) const
{
	// The returned pointer is only valid until the next slot mutation
	// (add/remove/load_from). load_from() can rebuild slots_ from a
	// different thread, so callers that cache this pointer across calls
	// MUST check generation() for consistency (see refresh_stats()).
	std::lock_guard<std::mutex> lk(mtx_);
	return i < slots_.size() ? slots_[i].get() : nullptr;
}

bool SlotManager::any_running() const
{
	// SceneSlot::is_running() is a lock-free atomic load on running_, so the
	// scan never nests under slot_mtx_. Returns false for an empty slots_.
	std::lock_guard<std::mutex> lk(mtx_);
	for (auto &s : slots_) {
		if (s->is_running())
			return true;
	}
	return false;
}

void SlotManager::add_slot(const SceneSlot::Config &cfg)
{
	SceneSlot *added = nullptr;
	bool start_it = false;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		slots_.emplace_back(std::make_shared<SceneSlot>(cfg));
		slots_.back()->register_hotkeys();
		added = slots_.back().get();
		start_it = started_;
		rebuild_id_index();
	}
	// start() resolves its group key and owner Config under mtx_ itself
	// (briefly) before acquiring the shared encoder, so it must be called
	// WITHOUT holding mtx_ (std::mutex is non-recursive). No pre-resolution:
	// a sharing slot whose owner is not running still starts — the shared
	// context is built from the owner's persisted Config.
	if (start_it && added)
		added->start();
}

void SlotManager::remove_slot(size_t i)
{
	// F-004: detach under mtx_, stop OUTSIDE it. stop() can block for the
	// full output flush (up to 5 s on a slow target); holding mtx_ across it
	// froze every manager consumer — dock repaints, sharing-slot lookups,
	// persistence. Same detach-under-lock/stop-outside-lock shape as
	// stop_all(). After the lock is released the slot is undiscoverable
	// (erased + generation bumped), so sharing-slot lookups during the flush
	// fail cleanly via the existing not-found paths ("[deleted]").
	std::shared_ptr<SceneSlot> doomed;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		if (i >= slots_.size())
			return;
		slots_[i]->unregister_hotkeys();
		doomed = std::move(slots_[i]);
		slots_.erase(slots_.begin() + i);
		++generation_;
		rebuild_id_index();
	}
	// Stopping this slot no longer cascades to other slots: a sharing slot
	// keeps its own reference to the shared encoder context, which survives
	// until its own last consumer releases. stop() -> teardown() ->
	// release_shared_encoder() takes slot_mtx_ then shared_mtx_ (leaf) with
	// mtx_ already released — no lock-order change.
	doomed->stop();
}

void SlotManager::update_slot(size_t i, const SceneSlot::Config &cfg)
{
	SceneSlot *s = nullptr;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		if (i >= slots_.size())
			return;
		s = slots_[i].get();
	}
	// update_config() may stop() then start(); start() resolves its group
	// key / owner Config under mtx_ internally, so update_config must run
	// WITHOUT holding mtx_ (non-recursive). The acquire path replaces the
	// former pre-resolved encoder argument entirely.
	s->update_config(cfg);
}

bool SlotManager::update_slot_by_id(const std::string &slot_id, const SceneSlot::Config &cfg)
{
	// F-005: resolve id -> slot atomically under mtx_; a stale row index
	// from before a modal dialog can never redirect the update. The
	// shared_ptr keeps the resolved slot alive across the unlocked
	// update_config call (which may stop() + start(), so it must run
	// without mtx_ held — see update_slot above).
	std::shared_ptr<SceneSlot> s;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		auto it = id_index_.find(slot_id);
		if (it == id_index_.end() || it->second >= slots_.size())
			return false;
		s = slots_[it->second];
	}
	s->update_config(cfg);
	return true;
}

bool SlotManager::remove_slot_by_id(const std::string &slot_id)
{
	// F-005 + F-004: resolve id -> index and detach atomically under mtx_,
	// then flush outside the lock — same detach-then-stop shape as
	// remove_slot(size_t).
	std::shared_ptr<SceneSlot> doomed;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		auto it = id_index_.find(slot_id);
		if (it == id_index_.end() || it->second >= slots_.size())
			return false;
		const size_t i = it->second;
		slots_[i]->unregister_hotkeys();
		doomed = std::move(slots_[i]);
		slots_.erase(slots_.begin() + i);
		++generation_;
		rebuild_id_index();
	}
	doomed->stop();
	return true;
}

bool SlotManager::sync_linked_sizes()
{
	bool changed = false;
	for (auto &s : snapshot_slots().items)
		changed |= s->sync_linked_size();
	return changed;
}

static std::string group_of(const SceneSlot::Config &c)
{
	return c.shared_encoder_slot_id.empty() ? c.id : c.shared_encoder_slot_id;
}

SlotManager::PauseResult SlotManager::pause_slot(const std::string &id, bool paused)
{
	const auto items = snapshot_slots().items;
	std::shared_ptr<SceneSlot> target;
	for (auto &s : items)
		if (s->config().id == id)
			target = s;
	if (!target || !target->is_running())
		return PauseResult::Unavailable;
	if (paused) {
		const std::string group = group_of(target->config());
		for (auto &s : items)
			if (s != target && s->is_running() && group_of(s->config()) == group)
				return PauseResult::SharedEncoder;
	}
	return target->set_paused(paused) ? PauseResult::Ok : PauseResult::Unavailable;
}

bool SlotManager::encoder_group_paused(const std::string &group_key) const
{
	for (auto &s : snapshot_slots().items)
		if (s->is_paused() && group_of(s->config()) == group_key)
			return true;
	return false;
}

SlotManager::SizePresetResult SlotManager::apply_size_preset(const std::string &id, uint32_t width, uint32_t height)
{
	std::shared_ptr<SceneSlot> target;
	const auto items = snapshot_slots().items;
	auto find = [&items](const std::string &want) -> std::shared_ptr<SceneSlot> {
		for (auto &s : items)
			if (s->config().id == want)
				return s;
		return nullptr;
	};
	target = find(id);
	// A slot that borrows an encoder records its owner's picture and size.
	if (target && !target->config().shared_encoder_slot_id.empty())
		target = find(target->config().shared_encoder_slot_id);
	if (!target)
		return SizePresetResult::NotFound;

	// Resizing the browser would distort any recording that shows it.
	const SceneSlot::Config cfg = target->config();
	for (auto &s : items) {
		if (!s->is_running())
			continue;
		const auto &c = s->config();
		if (c.scene_name == cfg.scene_name || c.id == cfg.id || c.shared_encoder_slot_id == cfg.id)
			return SizePresetResult::Recording;
	}

	const bool linked = !cfg.size_source_uuid.empty() || !cfg.size_source_name.empty();
	if (linked) {
		switch (size_link::resize_source(cfg, width, height)) {
		case size_link::ResizeResult::Ok:
			break;
		case size_link::ResizeResult::NotFound:
			return SizePresetResult::NotFound;
		case size_link::ResizeResult::NotResizable:
			return SizePresetResult::NotResizable;
		}
	}
	return target->set_size_preset(width, height) ? SizePresetResult::Ok : SizePresetResult::Recording;
}

bool SlotManager::set_slot_enabled_by_id(const std::string &id, bool enabled)
{
	// Feature 019 (research D4): resolve under mtx_, copy the shared_ptr,
	// release mtx_, then take slot_mtx_ inside set_enabled — observes the
	// global order mtx_ -> slot_mtx_ without holding both.
	std::shared_ptr<SceneSlot> s;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		auto it = id_index_.find(id);
		if (it == id_index_.end() || it->second >= slots_.size())
			return false;
		s = slots_[it->second];
	}
	s->set_enabled(enabled);
	return true;
}

// ----------------------------------------------------------------------------
// start / stop / hotkeys for all
// ----------------------------------------------------------------------------

void SlotManager::start_selected()
{
	// Feature 019 (research D3): same shape as stop_all() — snapshot under
	// mtx_, act outside the lock — but filtered to enabled slots. started_
	// is still set so add_slot keeps auto-starting newly added slots (new
	// slots default to enabled, so the semantics are unchanged). start()'s
	// running_ CAS keeps already-running slots untouched (FR-006).
	std::vector<std::shared_ptr<SceneSlot>> snapshot;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		started_ = true;
		snapshot = slots_;
	}
	for (auto &s : snapshot)
		if (s->config().enabled)
			s->start();
}

void SlotManager::stop_selected()
{
	// Feature 019 (research D3): filters enabled AND is_running (lock-free
	// atomic), so idle slots are untouched (FR-007). Lifecycle paths keep
	// using the unfiltered stop_all() below.
	std::vector<std::shared_ptr<SceneSlot>> snapshot;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		started_ = false;
		snapshot = slots_;
	}
	for (auto &s : snapshot)
		if (s->config().enabled && s->is_running())
			s->stop();
}

void SlotManager::stop_all()
{
	std::vector<std::shared_ptr<SceneSlot>> snapshot;
	{
		std::lock_guard<std::mutex> lk(mtx_);
		started_ = false;
		snapshot = slots_;
	}
	for (auto &s : snapshot)
		s->stop();
}

void SlotManager::register_all_hotkeys()
{
	std::lock_guard<std::mutex> lk(mtx_);
	for (auto &s : slots_)
		s->register_hotkeys();

	// Feature 019 (research D5): plugin-global "Start/Stop selected"
	// hotkeys ride the same register cycle, so a scene-collection switch
	// re-applies the NEW collection's bindings from the pending arrays
	// (stashed by load_from). Registration is idempotent via the
	// OBS_INVALID_HOTKEY_ID guard; pending arrays are applied then
	// released exactly once.
	if (hk_start_selected_ == OBS_INVALID_HOTKEY_ID)
		hk_start_selected_ = obs_hotkey_register_frontend("msr.start_selected",
								  "Multi-Scene Record: Start selected",
								  &SlotManager::on_start_selected_hotkey, this);
	if (pending_hk_start_selected_) {
		if (hk_start_selected_ != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_load(hk_start_selected_, pending_hk_start_selected_);
		obs_data_array_release(pending_hk_start_selected_);
		pending_hk_start_selected_ = nullptr;
	}

	if (hk_stop_selected_ == OBS_INVALID_HOTKEY_ID)
		hk_stop_selected_ = obs_hotkey_register_frontend("msr.stop_selected",
								 "Multi-Scene Record: Stop selected",
								 &SlotManager::on_stop_selected_hotkey, this);
	if (pending_hk_stop_selected_) {
		if (hk_stop_selected_ != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_load(hk_stop_selected_, pending_hk_stop_selected_);
		obs_data_array_release(pending_hk_stop_selected_);
		pending_hk_stop_selected_ = nullptr;
	}
}

void SlotManager::unregister_all_hotkeys()
{
	std::lock_guard<std::mutex> lk(mtx_);
	for (auto &s : slots_)
		s->unregister_hotkeys();

	// Feature 019: mirror registration. Bindings were already persisted by
	// save_to (OBS saves the collection before switching/exiting), so no
	// capture is needed here — the next register_all_hotkeys() restores
	// from the incoming collection's pending arrays.
	if (hk_start_selected_ != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(hk_start_selected_);
		hk_start_selected_ = OBS_INVALID_HOTKEY_ID;
	}
	if (hk_stop_selected_ != OBS_INVALID_HOTKEY_ID) {
		obs_hotkey_unregister(hk_stop_selected_);
		hk_stop_selected_ = OBS_INVALID_HOTKEY_ID;
	}
}

void SlotManager::on_start_selected_hotkey(void *data, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed)
		return;
	auto *self = static_cast<SlotManager *>(data);
	if (!self)
		return;

	// FR-011 (research D7): the hotkey path must never pop a dialog — a
	// zero-eligible press logs and does nothing.
	bool any_enabled = false;
	{
		std::lock_guard<std::mutex> lk(self->mtx_);
		for (auto &s : self->slots_) {
			if (s->config().enabled) {
				any_enabled = true;
				break;
			}
		}
	}
	if (!any_enabled) {
		blog(LOG_INFO, "[multi-scene-rec] start selected: no enabled slots to start");
		return;
	}

	// F-008 precedent: start() is cheap under its locks, so starting stays
	// on the hotkey thread — exactly like the per-slot record hotkey.
	self->start_selected();
	notify_dock_refresh();
}

void SlotManager::on_stop_selected_hotkey(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (!pressed)
		return;

	// Constitution III: stop() can block up to 5 s per output flush, so
	// the actual stop is deferred to the UI task queue — same deferral as
	// on_record_hotkey's stop branch. SlotManager is a module-lifetime
	// singleton, so no weak-ptr keep-alive is needed (unlike per-slot
	// handles).
	obs_queue_task(
		OBS_TASK_UI,
		[](void *) {
			SlotManager::instance().stop_selected();
			notify_dock_refresh();
		},
		nullptr, false);
}

bool SlotManager::config_by_slot_id(const std::string &slot_id, SceneSlot::Config &out) const
{
	std::lock_guard<std::mutex> lk(mtx_);
	auto it = id_index_.find(slot_id);
	if (it == id_index_.end() || it->second >= slots_.size())
		return false;
	out = slots_[it->second]->config();
	return true;
}

EffectiveRC SlotManager::effective_rate_control(const SceneSlot::Config &c) const
{
	// (a) Owner slot: pass through its own fields.
	if (c.shared_encoder_slot_id.empty())
		return {c.rate_control, c.rc_value, false, ""};

	// (b) Consumer: resolve owner Config via existing path (takes mtx_ briefly
	//     and releases before we touch shared_mtx_). On lookup failure (e.g.
	//     orphan consumer: owner deleted while consumer survives) return safe
	//     last-resort values matching slot_from_data's CBR/6000 defaults. The
	//     empty owner_slot_name signals the orphan case to the editor for the
	//     "(inherited — owner missing)" label shape.
	SceneSlot::Config owner;
	if (!config_by_slot_id(c.shared_encoder_slot_id, owner))
		return {"CBR", 6000, false, ""};

	EffectiveRC eff{owner.rate_control, owner.rc_value, false, owner.name};

	// (c) Overlay fallback ONLY when a SharedEncoder row exists for this
	//     group and was built under the obs_x264/CBR fallback path. Takes
	//     leaf shared_mtx_ briefly, never nested with mtx_ above.
	{
		std::lock_guard<std::mutex> slk(shared_mtx_);
		auto it = shared_.find(c.shared_encoder_slot_id);
		if (it != shared_.end() && it->second && it->second->encoder_fallback_) {
			eff.mode = "CBR";
			eff.value = rc_util::is_bitrate_based(owner.rate_control) ? owner.rc_value : 6000;
			eff.fallback = true;
		}
	}
	return eff;
}

// ----------------------------------------------------------------------------
// shared-encoder registry
//
// LOCKING: shared_mtx_ is a strict LEAF. acquire/release take ONLY
// shared_mtx_ and must never take mtx_ or slot_mtx_, and must not hold
// shared_mtx_ across any other lock acquisition. Callers resolve the owner
// Config beforehand (config_by_slot_id, under mtx_ briefly) and pass it by
// value. start() calls acquire AFTER releasing that mtx_ lookup and BEFORE
// taking slot_mtx_; teardown_locked() calls release while holding slot_mtx_
// (allowed: shared_mtx_ is a leaf, never held while taking slot_mtx_/mtx_).
// Global order therefore remains mtx_ -> slot_mtx_ -> shared_mtx_.
// ----------------------------------------------------------------------------

SharedEncoder *SlotManager::acquire_shared_encoder(const std::string &group_key, const SceneSlot::Config &owner_cfg)
{
	std::lock_guard<std::mutex> lk(shared_mtx_);

	auto it = shared_.find(group_key);
	if (it == shared_.end()) {
		// First consumer for this group builds the context from the owner
		// Config. Concurrent first-start of the same group is serialized by
		// shared_mtx_: the first builds, every other find-and-increments.
		// A slot joining an existing context uses that context's (possibly
		// older) settings until use_count returns to 0 and it is rebuilt.
		auto ctx = std::make_unique<SharedEncoder>();
		if (!ctx->build(owner_cfg)) {
			blog(LOG_ERROR, "[multi-scene-rec] failed to build shared encoder for group '%s'",
			     group_key.c_str());
			return nullptr; // ctx destroyed here -> partial cleanup in dtor
		}
		it = shared_.emplace(group_key, std::move(ctx)).first;
	}

	SharedEncoder *ctx = it->second.get();
	// Hand the caller its own strong ref (the matching final release of the
	// creation ref happens in release_shared_encoder when use_count hits 0).
	obs_encoder_t *ref = obs_encoder_get_ref(ctx->venc_);
	if (!ref) {
		blog(LOG_ERROR, "[multi-scene-rec] shared encoder for group '%s' is being destroyed",
		     group_key.c_str());
		if (ctx->use_count_ == 0)
			shared_.erase(it); // nothing else holds it; drop the dead context
		return nullptr;
	}
	++ctx->use_count_;
	return ctx;
}

void SlotManager::release_shared_encoder(const std::string &group_key)
{
	std::lock_guard<std::mutex> lk(shared_mtx_);

	auto it = shared_.find(group_key);
	if (it == shared_.end())
		return; // defensive: never built / already gone
	SharedEncoder *ctx = it->second.get();

	// Release the caller's consumer ref (taken via obs_encoder_get_ref in
	// acquire_shared_encoder) and decrement the group's use-count.
	if (ctx->venc_)
		obs_encoder_release(ctx->venc_);
	if (ctx->use_count_ > 0)
		--ctx->use_count_;

	// Last consumer: destroy the context. ~SharedEncoder performs the
	// mandatory order — final encoder release (matching create), then view
	// (set_source null / remove / destroy), then scene (dec_showing /
	// release). Erasing under shared_mtx_ runs that dtor synchronously, so
	// a subsequent rebuild for the same key cannot collide.
	if (ctx->use_count_ == 0)
		shared_.erase(it);
}

std::string SlotManager::slot_name_by_id(const std::string &slot_id) const
{
	std::lock_guard<std::mutex> lk(mtx_);
	auto it = id_index_.find(slot_id);
	if (it == id_index_.end() || it->second >= slots_.size())
		return {};
	return slots_[it->second]->config().name;
}

size_t SlotManager::generation() const
{
	std::lock_guard<std::mutex> lk(mtx_);
	return generation_;
}

// ----------------------------------------------------------------------------
// persistence
// ----------------------------------------------------------------------------

static obs_data_t *slot_to_data(const SceneSlot::Config &c)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "id", c.id.c_str());
	obs_data_set_string(d, "name", c.name.c_str());
	obs_data_set_string(d, "scene_name", c.scene_name.c_str());
	obs_data_set_int(d, "width", c.width);
	obs_data_set_int(d, "height", c.height);
	obs_data_set_string(d, "size_source_uuid", c.size_source_uuid.c_str());
	obs_data_set_string(d, "size_source_name", c.size_source_name.c_str());
	obs_data_set_int(d, "fps_num", c.fps_num);
	obs_data_set_int(d, "fps_den", c.fps_den);
	obs_data_set_string(d, "path", c.path.c_str());
	obs_data_set_string(d, "container", c.container.c_str());
	obs_data_set_string(d, "video_encoder_id", c.video_encoder_id.c_str());
	obs_data_set_string(d, "shared_encoder_slot_id", c.shared_encoder_slot_id.c_str());
	obs_data_set_string(d, "audio_encoder_id", c.audio_encoder_id.c_str());
	obs_data_set_string(d, "rate_control", c.rate_control.c_str());
	obs_data_set_int(d, "rc_value", c.rc_value);
	obs_data_set_int(d, "max_bitrate", c.max_bitrate);
	obs_data_set_int(d, "audio_bitrate", c.audio_bitrate);
	obs_data_set_int(d, "audio_tracks", c.audio_tracks);
	obs_data_set_bool(d, "replay_enabled", c.replay_enabled);
	obs_data_set_bool(d, "replay_only", c.replay_only);
	obs_data_set_int(d, "replay_seconds", c.replay_seconds);
	obs_data_set_int(d, "replay_max_size_mb", c.replay_max_size_mb);

	// New encoder settings fields
	obs_data_set_int(d, "keyframe_interval_sec", c.keyframe_interval_sec);
	obs_data_set_string(d, "encoder_preset", c.encoder_preset.c_str());
	obs_data_set_string(d, "encoder_profile", c.encoder_profile.c_str());
	obs_data_set_string(d, "encoder_tune", c.encoder_tune.c_str());
	obs_data_set_string(d, "multipass", c.multipass.c_str());
	obs_data_set_bool(d, "lookahead", c.lookahead);
	obs_data_set_bool(d, "psycho_aq", c.psycho_aq);
	obs_data_set_int(d, "b_frames", c.b_frames);
	obs_data_set_int(d, "gpu_index", c.gpu_index);
	obs_data_set_bool(d, "advanced_settings", c.advanced_settings);
	obs_data_set_int(d, "max_qp", c.max_qp);
	obs_data_set_int(d, "min_qp", c.min_qp);
	obs_data_set_bool(d, "cabac", c.cabac);
	obs_data_set_string(d, "x264opts", c.x264opts.c_str());
	obs_data_set_bool(d, "mbtree", c.mbtree);
	obs_data_set_int(d, "aq_mode", c.aq_mode);
	obs_data_set_bool(d, "nvenc_repeat_headers", c.nvenc_repeat_headers);
	obs_data_set_bool(d, "nvenc_force_idr", c.nvenc_force_idr);
	obs_data_set_bool(d, "nvenc_dyn_bitrate", c.nvenc_dyn_bitrate);
	obs_data_set_bool(d, "amf_enforce_hrd", c.amf_enforce_hrd);
	obs_data_set_bool(d, "amf_vbaq", c.amf_vbaq);
	obs_data_set_bool(d, "amf_pre_analysis", c.amf_pre_analysis);
	obs_data_set_bool(d, "amf_enable_throughput", c.amf_enable_throughput);
	obs_data_set_int(d, "qsv_async_depth", c.qsv_async_depth);
	obs_data_set_string(d, "qsv_latency", c.qsv_latency.c_str());
	obs_data_set_bool(d, "vt_realtime", c.vt_realtime);
	obs_data_set_int(d, "vt_frames_before_start", c.vt_frames_before_start);
	obs_data_set_string(d, "hevc_tier", c.hevc_tier.c_str());
	obs_data_set_int(d, "av1_tile_cols", c.av1_tile_cols);
	obs_data_set_int(d, "av1_tile_rows", c.av1_tile_rows);
	obs_data_set_bool(d, "enabled", c.enabled);
	return d;
}

// O-002: `props_cache` is a per-load-pass memo (owned by load_from's stack)
// mapping encoder id -> introspected properties, so N slots sharing one
// encoder id cost ONE obs_get_encoder_properties call instead of N. Null
// results are cached too (unknown encoder id stays one lookup). Entries are
// destroyed by load_from when the pass ends; validation logic is untouched.
static SceneSlot::Config slot_from_data(obs_data_t *d, std::unordered_map<std::string, obs_properties_t *> &props_cache)
{
	SceneSlot::Config c;
	c.id = obs_data_get_string(d, "id");
	c.name = obs_data_get_string(d, "name");
	c.scene_name = obs_data_get_string(d, "scene_name");
	c.width = (uint32_t)obs_data_get_int(d, "width");
	c.height = (uint32_t)obs_data_get_int(d, "height");
	c.size_source_uuid = obs_data_get_string(d, "size_source_uuid");
	c.size_source_name = obs_data_get_string(d, "size_source_name");
	c.fps_num = (uint32_t)obs_data_get_int(d, "fps_num");
	c.fps_den = (uint32_t)obs_data_get_int(d, "fps_den");
	c.path = obs_data_get_string(d, "path");
	c.container = obs_data_get_string(d, "container");
	c.video_encoder_id = obs_data_get_string(d, "video_encoder_id");
	c.shared_encoder_slot_id = obs_data_get_string(d, "shared_encoder_slot_id");
	c.audio_encoder_id = obs_data_get_string(d, "audio_encoder_id");
	c.rate_control = obs_data_get_string(d, "rate_control");
	c.rc_value = (uint32_t)obs_data_get_int(d, "rc_value");
	c.max_bitrate = (uint32_t)obs_data_get_int(d, "max_bitrate");
	c.audio_bitrate = (uint32_t)obs_data_get_int(d, "audio_bitrate");
	c.audio_tracks = (uint32_t)obs_data_get_int(d, "audio_tracks");
	c.replay_enabled = obs_data_get_bool(d, "replay_enabled");
	c.replay_only = obs_data_get_bool(d, "replay_only");
	c.replay_seconds = (uint32_t)obs_data_get_int(d, "replay_seconds");
	c.replay_max_size_mb = (uint32_t)obs_data_get_int(d, "replay_max_size_mb");

	// Defaults + back-compat for older saved configs.
	if (c.video_encoder_id.empty())
		c.video_encoder_id = "obs_x264";
	if (c.audio_encoder_id.empty())
		c.audio_encoder_id = "ffmpeg_aac";
	if (c.rate_control.empty())
		c.rate_control = "CBR";
	if (c.rc_value == 0) {
		// Older saves stored "video_bitrate" instead of rate_control/rc_value.
		long long old_br = obs_data_get_int(d, "video_bitrate");
		c.rc_value = old_br > 0 ? (uint32_t)old_br : 6000;
	}
	if (c.audio_tracks == 0)
		c.audio_tracks = 0x01;
	if (c.width == 0)
		c.width = 1920;
	if (c.height == 0)
		c.height = 1080;
	if (c.fps_num == 0 || c.fps_num > 240000)
		c.fps_num = 60;
	if (c.fps_den == 0 || c.fps_den > 1001)
		c.fps_den = 1;
	if (c.container.empty())
		c.container = "mp4";
	if (c.audio_bitrate == 0)
		c.audio_bitrate = 160;
	if (c.replay_seconds == 0)
		c.replay_seconds = 30;

	// Feature 006 — consumer-side normalization (Decision 2) and standalone
	// load-time validation (Decisions 3 and 4). Explicit if/else branching
	// keeps the consumer-only and standalone-only paths unambiguous.
	if (!c.shared_encoder_slot_id.empty()) {
		// T010 / FR-006 / FR-012 — consumer slots must never carry standalone
		// rate-control values. The sentinel + 0 are what every read site
		// (editor, log, replay-buffer estimate) recognises as "ask the helper
		// for the owner's effective values". The orphan-consumer warning
		// (T010b) runs in load_from's post-pass for the subset whose
		// shared_encoder_slot_id reference does not resolve.
		c.rate_control = "<inherited>";
		c.rc_value = 0;
	} else {
		// Standalone slot: introspect the selected encoder once and validate
		// the persisted mode + value. Same property-accessor pattern the
		// editor uses, so the editor's range source and the load-time clamp
		// source agree by construction. O-002: the cache owns the properties;
		// a hit skips the (expensive) introspection entirely.
		obs_properties_t *props = nullptr;
		if (!c.video_encoder_id.empty()) {
			auto cached = props_cache.find(c.video_encoder_id);
			if (cached != props_cache.end()) {
				props = cached->second;
			} else {
				props = obs_get_encoder_properties(c.video_encoder_id.c_str());
				props_cache.emplace(c.video_encoder_id, props);
			}
		}
		if (props) {
			// T011 / Decision 4 / FR-015 — mode-substitute-and-warn.
			obs_property_t *rc_prop = obs_properties_get(props, "rate_control");
			if (rc_prop && obs_property_get_type(rc_prop) == OBS_PROPERTY_LIST) {
				size_t count = obs_property_list_item_count(rc_prop);
				bool in_list = false;
				std::string first_mode;
				for (size_t i = 0; i < count; ++i) {
					const char *val = obs_property_list_item_string(rc_prop, i);
					if (!val || !*val)
						continue;
					if (first_mode.empty())
						first_mode = val;
					if (c.rate_control == val) {
						in_list = true;
						break;
					}
				}
				if (!in_list && !first_mode.empty()) {
					std::string original_rc = c.rate_control;
					c.rate_control = first_mode;
					blog(LOG_WARNING,
					     "[multi-scene-rec] '%s': rate-control '%s' not supported by %s; substituted '%s'",
					     c.name.c_str(), original_rc.c_str(), c.video_encoder_id.c_str(),
					     c.rate_control.c_str());
				}
			}

			// T012 / Decision 3 / FR-013 — value-clamp-and-warn against the
			// (possibly substituted) mode. Bitrate-based modes use "bitrate";
			// quality-based modes walk rc_util::quality_keys() then
			// quality_split_keys() (first match wins) — same order as
			// set_quality_value's write site so the introspected range and
			// the write target are derived from the same list.
			if (!rc_util::is_lossless(c.rate_control)) {
				obs_property_t *range_p = nullptr;
				if (rc_util::is_bitrate_based(c.rate_control)) {
					range_p = obs_properties_get(props, "bitrate");
				} else {
					for (const char *const *k = rc_util::quality_keys(); *k; ++k) {
						obs_property_t *p = obs_properties_get(props, *k);
						if (p) {
							range_p = p;
							break;
						}
					}
					if (!range_p) {
						for (const char *const *k = rc_util::quality_split_keys(); *k; ++k) {
							obs_property_t *p = obs_properties_get(props, *k);
							if (p) {
								range_p = p;
								break;
							}
						}
					}
				}
				if (range_p && obs_property_get_type(range_p) == OBS_PROPERTY_INT) {
					int rmin = obs_property_int_min(range_p);
					int rmax = obs_property_int_max(range_p);
					if ((int)c.rc_value < rmin || (int)c.rc_value > rmax) {
						uint32_t original_value = c.rc_value;
						c.rc_value = (int)c.rc_value < rmin ? (uint32_t)rmin : (uint32_t)rmax;
						blog(LOG_WARNING,
						     "[multi-scene-rec] '%s': rc value %u out of range for %s on %s [%d, %d]; clamped to %u",
						     c.name.c_str(), original_value, c.rate_control.c_str(),
						     c.video_encoder_id.c_str(), rmin, rmax, c.rc_value);
					}
				}
			}
			// O-002: no obs_properties_destroy here — the cache owns props;
			// load_from destroys every cached entry when the pass ends.
		}
	}

	// ---- New encoder settings (absent in old saves) ----

	// keyframe_interval_sec: 0 if absent → use former hardcoded default 2.
	c.keyframe_interval_sec = (uint32_t)obs_data_get_int(d, "keyframe_interval_sec");
	if (c.keyframe_interval_sec == 0)
		c.keyframe_interval_sec = 2;

	// String fields: obs_data_get_string returns "" when key is absent.
	// Empty string → apply_family_presets uses former hardcoded default. Correct.
	c.encoder_preset = obs_data_get_string(d, "encoder_preset");
	c.encoder_profile = obs_data_get_string(d, "encoder_profile");
	c.encoder_tune = obs_data_get_string(d, "encoder_tune");
	c.multipass = obs_data_get_string(d, "multipass");
	c.x264opts = obs_data_get_string(d, "x264opts");
	c.qsv_latency = obs_data_get_string(d, "qsv_latency");
	c.hevc_tier = obs_data_get_string(d, "hevc_tier");

	// lookahead: former hardcoded default was false; obs_data missing-key → false. OK.
	c.lookahead = obs_data_get_bool(d, "lookahead");
	c.advanced_settings = obs_data_get_bool(d, "advanced_settings");
	c.nvenc_repeat_headers = obs_data_get_bool(d, "nvenc_repeat_headers");
	c.nvenc_force_idr = obs_data_get_bool(d, "nvenc_force_idr");
	c.nvenc_dyn_bitrate = obs_data_get_bool(d, "nvenc_dyn_bitrate");
	c.amf_enforce_hrd = obs_data_get_bool(d, "amf_enforce_hrd");
	c.amf_vbaq = obs_data_get_bool(d, "amf_vbaq");
	c.amf_pre_analysis = obs_data_get_bool(d, "amf_pre_analysis");
	c.amf_enable_throughput = obs_data_get_bool(d, "amf_enable_throughput");
	c.vt_realtime = obs_data_get_bool(d, "vt_realtime");

	// psycho_aq: former NVENC hardcoded default was TRUE.
	// obs_data missing-key → false → would change behavior for existing NVENC users.
	// Use obs_data_has_user_value to detect absent key and default to true.
	c.psycho_aq = obs_data_has_user_value(d, "psycho_aq") ? obs_data_get_bool(d, "psycho_aq") : true;

	// cabac: x264 default is ON; struct default is true.
	// Absent key → false from obs_data, but advanced_settings=false for old saves
	// so this value is never applied anyway. Use has_user_value for correctness.
	c.cabac = obs_data_has_user_value(d, "cabac") ? obs_data_get_bool(d, "cabac") : true;

	// mbtree: same reasoning as cabac.
	c.mbtree = obs_data_has_user_value(d, "mbtree") ? obs_data_get_bool(d, "mbtree") : true;

	// Int fields where -1 = "do not set" but 0 is a valid value.
	// obs_data_get_int returns 0 for absent keys. Use has_user_value to distinguish.
	c.b_frames = obs_data_has_user_value(d, "b_frames") ? (int)obs_data_get_int(d, "b_frames") : -1;
	c.gpu_index = obs_data_has_user_value(d, "gpu_index") ? (int)obs_data_get_int(d, "gpu_index") : -1;
	c.max_qp = obs_data_has_user_value(d, "max_qp") ? (int)obs_data_get_int(d, "max_qp") : -1;
	c.min_qp = obs_data_has_user_value(d, "min_qp") ? (int)obs_data_get_int(d, "min_qp") : -1;
	c.aq_mode = obs_data_has_user_value(d, "aq_mode") ? (int)obs_data_get_int(d, "aq_mode") : -1;
	c.qsv_async_depth = obs_data_has_user_value(d, "qsv_async_depth") ? (int)obs_data_get_int(d, "qsv_async_depth")
									  : -1;
	c.vt_frames_before_start = obs_data_has_user_value(d, "vt_frames_before_start")
					   ? (int)obs_data_get_int(d, "vt_frames_before_start")
					   : -1;
	c.av1_tile_cols = obs_data_has_user_value(d, "av1_tile_cols") ? (int)obs_data_get_int(d, "av1_tile_cols") : -1;
	c.av1_tile_rows = obs_data_has_user_value(d, "av1_tile_rows") ? (int)obs_data_get_int(d, "av1_tile_rows") : -1;

	// Feature 019: absent key (pre-feature save) defaults to true so old
	// collections load fully enabled — same has_user_value pattern as
	// psycho_aq/cabac/mbtree above (FR-002, SC-002). Stored beside the
	// stable slot id, so the flag can never shift between slots (FR-003).
	c.enabled = obs_data_has_user_value(d, "enabled") ? obs_data_get_bool(d, "enabled") : true;

	// c.id left empty if absent -> SceneSlot ctor generates a fresh one.
	return c;
}

void SlotManager::save_to(obs_data_t *save_data)
{
	obs_data_t *root = obs_data_create();
	obs_data_array_t *arr = obs_data_array_create();
	{
		std::lock_guard<std::mutex> lk(mtx_);
		for (auto &s : slots_) {
			obs_data_t *d = slot_to_data(s->config());
			// ITEM A: also persist this slot's two hotkey bindings into the
			// same per-slot obs_data under stable keys. Done here (not in
			// slot_to_data, which only sees a Config) because it needs the
			// live SceneSlot. slot_to_data's contract is unchanged.
			s->save_hotkey_bindings(d);
			obs_data_array_push_back(arr, d);
			obs_data_release(d);
		}

		// Feature 019 (ITEM A): persist the two global hotkey bindings at
		// the plugin root (they are plugin-global, not per-slot). Prefer
		// the live hotkeys; fall back to a not-yet-applied pending array
		// (a save landing between load_from and FINISHED_LOADING).
		if (hk_start_selected_ != OBS_INVALID_HOTKEY_ID) {
			obs_data_array_t *a = obs_hotkey_save(hk_start_selected_);
			if (a) {
				obs_data_set_array(root, "hk_start_selected", a);
				obs_data_array_release(a);
			}
		} else if (pending_hk_start_selected_) {
			obs_data_set_array(root, "hk_start_selected", pending_hk_start_selected_);
		}
		if (hk_stop_selected_ != OBS_INVALID_HOTKEY_ID) {
			obs_data_array_t *a = obs_hotkey_save(hk_stop_selected_);
			if (a) {
				obs_data_set_array(root, "hk_stop_selected", a);
				obs_data_array_release(a);
			}
		} else if (pending_hk_stop_selected_) {
			obs_data_set_array(root, "hk_stop_selected", pending_hk_stop_selected_);
		}
	}
	obs_data_set_array(root, "slots", arr);
	obs_data_array_release(arr);
	obs_data_set_obj(save_data, "multi_scene_record", root);
	obs_data_release(root);
}

void SlotManager::load_from(obs_data_t *save_data)
{
	obs_data_t *root = obs_data_get_obj(save_data, "multi_scene_record");
	if (!root)
		return;
	obs_data_array_t *arr = obs_data_get_array(root, "slots");
	if (!arr) {
		obs_data_release(root);
		return;
	}

	{
		std::lock_guard<std::mutex> lk(mtx_);

		// Feature 019 (ITEM A): stash the global hotkey bindings for
		// register_all_hotkeys() to apply then release. Replace any
		// unapplied leftover first (double load without registration).
		// obs_data_get_array returns an owned ref; nullptr when absent.
		if (pending_hk_start_selected_)
			obs_data_array_release(pending_hk_start_selected_);
		pending_hk_start_selected_ = obs_data_get_array(root, "hk_start_selected");
		if (pending_hk_stop_selected_)
			obs_data_array_release(pending_hk_stop_selected_);
		pending_hk_stop_selected_ = obs_data_get_array(root, "hk_stop_selected");

		slots_.clear();
		size_t n = obs_data_array_count(arr);
		// O-002: per-load-pass encoder introspection cache. slot_from_data
		// fills it on first sight of each encoder id and reuses it for every
		// later slot in this pass; all entries are destroyed right after the
		// loop so nothing outlives the pass.
		std::unordered_map<std::string, obs_properties_t *> props_cache;
		for (size_t i = 0; i < n; ++i) {
			obs_data_t *d = obs_data_array_item(arr, i);
			SceneSlot::Config c = slot_from_data(d, props_cache);
			slots_.emplace_back(std::make_shared<SceneSlot>(c));
			// ITEM A: hotkeys are registered later (FINISHED_LOADING /
			// SCENE_COLLECTION_CHANGED), so stash the saved bindings on the
			// new slot now; register_hotkeys() applies+releases them. Each
			// obs_data_get_array returns a ref this loop owns; ownership is
			// transferred to the slot (do not release here). Absent keys
			// (older saves / freshly added slots) -> nullptr -> normal
			// registration with no binding to restore.
			obs_data_array_t *hkr = obs_data_get_array(d, "hk_record");
			obs_data_array_t *hkp = obs_data_get_array(d, "hk_save_replay");
			slots_.back()->set_pending_hotkey_bindings(hkr, hkp);
			obs_data_release(d);
		}

		// O-002: the pass is over — destroy every cached introspection
		// result (null entries recorded for unknown encoder ids are no-ops).
		for (auto &entry : props_cache)
			if (entry.second)
				obs_properties_destroy(entry.second);
		props_cache.clear();

		// T010b — orphan-consumer warning: any consumer whose
		// shared_encoder_slot_id does NOT resolve to a sibling owner is left
		// as an orphan. effective_rate_control returns safe last-resort
		// values for orphans and the editor displays "(inherited — owner
		// missing)" so the dangling reference is surfaced without crashing.
		// This second pass runs while still holding mtx_, so we iterate
		// slots_ directly rather than calling config_by_slot_id (which would
		// re-take mtx_).
		for (auto &consumer : slots_) {
			const auto &cc = consumer->config();
			if (cc.shared_encoder_slot_id.empty())
				continue;
			bool resolved = false;
			for (auto &owner_s : slots_) {
				if (owner_s->config().id == cc.shared_encoder_slot_id) {
					resolved = true;
					break;
				}
			}
			if (!resolved) {
				blog(LOG_WARNING,
				     "[multi-scene-rec] '%s': shared_encoder_slot_id '%s' does not resolve "
				     "— orphan consumer; reads will return safe last-resort values until "
				     "the user re-points the slot or deletes it",
				     cc.name.c_str(), cc.shared_encoder_slot_id.c_str());
			}
		}

		rebuild_id_index();
		++generation_;
	}
	obs_data_array_release(arr);
	obs_data_release(root);
	// Hotkeys are registered on FINISHED_LOADING / SCENE_COLLECTION_CHANGED,
	// once the frontend hotkey system is guaranteed to be available.
}

// ----------------------------------------------------------------------------
// frontend callbacks
// ----------------------------------------------------------------------------

void SlotManager::frontend_event_cb(enum obs_frontend_event event, void *ptr)
{
	auto *self = static_cast<SlotManager *>(ptr);
	if (!self)
		return;

	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		// Slots exist (loaded from save data); register their hotkeys now.
		self->register_all_hotkeys();
		break;

	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_PROFILE_CHANGING:
		// Slots are about to be torn down / reloaded.
		self->stop_all();
		self->unregister_all_hotkeys();
		break;

	case OBS_FRONTEND_EVENT_EXIT:
		self->stop_all();
		self->unregister_all_hotkeys();
		break;

	default:
		break;
	}
}

void SlotManager::save_cb(obs_data_t *save_data, bool saving, void *ptr)
{
	auto *self = static_cast<SlotManager *>(ptr);
	if (!self)
		return;
	if (saving)
		self->save_to(save_data);
	else
		self->load_from(save_data);
}

// =============================================================================
// audio of off-air scenes
// =============================================================================

namespace {

constexpr const char *kKeeperId = "msr_audio_keeper";

// Since 32.0 libobs mixes a source found twice in the active tree exactly
// once, straight into the output, and every scene skips it. There the keeper
// lists each child twice and leaves all the mixing to libobs, which decides
// within a single audio tick. Older versions add up every occurrence, so the
// keeper lists children once and mixes only those that are not on air.
int keeper_copies()
{
	static const int copies = obs_get_version() >= MAKE_SEMANTIC_VERSION(32, 0, 0) ? 2 : 1;
	return copies;
}

struct Keeper {
	obs_source_t *self = nullptr;
	std::mutex mtx;                       // guards children
	std::vector<obs_source_t *> children; // strong references
};

void collect_source(obs_source_t *, obs_source_t *child, void *param)
{
	static_cast<std::vector<obs_source_t *> *>(param)->push_back(child);
}

const char *keeper_name(void *)
{
	return "Multi-Scene Record audio";
}

void *keeper_create(obs_data_t *, obs_source_t *source)
{
	auto *k = new Keeper;
	k->self = source;
	return k;
}

void keeper_destroy(void *data)
{
	auto *k = static_cast<Keeper *>(data);
	for (auto *c : k->children)
		obs_source_release(c);
	delete k;
}

void keeper_enum(void *data, obs_source_enum_proc_t cb, void *param)
{
	auto *k = static_cast<Keeper *>(data);
	std::vector<obs_source_t *> children;
	{
		std::lock_guard<std::mutex> lk(k->mtx);
		for (auto *c : k->children)
			if (auto *ref = obs_source_get_ref(c))
				children.push_back(ref);
	}
	for (auto *c : children) {
		for (int i = 0; i < keeper_copies(); ++i)
			cb(k->self, c, param);
		obs_source_release(c);
	}
}

// Everything already audible through the other output channels. Read on every
// audio tick, so a scene switch neither doubles nor drops a source.
void collect_on_air(obs_source_t *self, std::vector<obs_source_t *> &on_air)
{
	for (uint32_t ch = 0; ch < MAX_CHANNELS; ++ch) {
		obs_source_t *root = obs_get_output_source(ch);
		if (root && root != self) {
			on_air.push_back(root);
			obs_source_enum_active_tree(root, collect_source, &on_air);
		}
		obs_source_release(root);
	}
}

bool keeper_audio_render(void *data, uint64_t *ts_out, struct obs_source_audio_mix *out, uint32_t mixers,
			 size_t channels, size_t sample_rate)
{
	if (keeper_copies() > 1)
		return false; // libobs mixes the children

	auto *k = static_cast<Keeper *>(data);
	std::vector<obs_source_t *> children;
	{
		std::lock_guard<std::mutex> lk(k->mtx);
		for (auto *c : k->children)
			if (auto *ref = obs_source_get_ref(c))
				children.push_back(ref);
	}
	std::vector<obs_source_t *> on_air; // only compared, never dereferenced
	collect_on_air(k->self, on_air);

	uint64_t timestamp = 0;
	std::vector<obs_source_t *> playing;
	for (auto *c : children) {
		if (std::find(on_air.begin(), on_air.end(), c) != on_air.end() || obs_source_audio_pending(c))
			continue;
		const uint64_t ts = obs_source_get_audio_timestamp(c);
		if (!ts)
			continue;
		playing.push_back(c);
		if (!timestamp || ts < timestamp)
			timestamp = ts;
	}
	for (auto *c : playing) {
		const uint64_t ts = obs_source_get_audio_timestamp(c);
		const size_t pos = (size_t)ns_to_audio_frames(sample_rate, ts - timestamp);
		if (pos >= AUDIO_OUTPUT_FRAMES)
			continue;
		struct obs_source_audio_mix child;
		obs_source_get_audio_mix(c, &child);
		for (size_t mix = 0; mix < MAX_AUDIO_MIXES; ++mix) {
			if (!(mixers & (1u << mix)))
				continue;
			for (size_t ch = 0; ch < channels; ++ch) {
				float *dst = out->output[mix].data[ch];
				const float *src = child.output[mix].data[ch];
				if (!dst || !src)
					continue;
				for (size_t i = pos; i < AUDIO_OUTPUT_FRAMES; ++i)
					dst[i] += src[i - pos];
			}
		}
	}
	for (auto *c : children)
		obs_source_release(c);
	*ts_out = timestamp;
	return timestamp != 0;
}

struct KeeperState {
	bool enabled = false;
	bool suspended = true; // until the first scene collection has loaded
	obs_source_t *source = nullptr;
	uint32_t channel = 0;
};
KeeperState g_keeper;

// Audio sources a scene would play on air: visible items, nested scenes and
// groups included. Returned with a reference each.
std::vector<obs_source_t *> scene_audio_sources(const std::string &scene_name)
{
	std::vector<obs_source_t *> out;
	obs_source_t *scene = obs_get_source_by_name(scene_name.c_str());
	if (scene && obs_scene_from_source(scene)) {
		obs_source_enum_active_tree(
			scene,
			[](obs_source_t *, obs_source_t *child, void *param) {
				const uint32_t flags = obs_source_get_output_flags(child);
				if (!(flags & OBS_SOURCE_AUDIO) || (flags & OBS_SOURCE_COMPOSITE))
					return;
				auto *v = static_cast<std::vector<obs_source_t *> *>(param);
				if (std::find(v->begin(), v->end(), child) == v->end())
					if (auto *ref = obs_source_get_ref(child))
						v->push_back(ref);
			},
			&out);
	}
	obs_source_release(scene);
	return out;
}

void set_children(Keeper *k, const std::vector<obs_source_t *> &want)
{
	std::vector<obs_source_t *> have;
	{
		std::lock_guard<std::mutex> lk(k->mtx);
		have = k->children;
	}
	// The list and libobs' activation counts must change in step: a child is
	// listed only between add_active_child and remove_active_child.
	for (auto *c : have) {
		if (std::find(want.begin(), want.end(), c) != want.end())
			continue;
		{
			std::lock_guard<std::mutex> lk(k->mtx);
			k->children.erase(std::find(k->children.begin(), k->children.end(), c));
		}
		for (int i = 0; i < keeper_copies(); ++i)
			obs_source_remove_active_child(k->self, c);
		obs_source_release(c);
	}
	for (auto *c : want) {
		if (std::find(have.begin(), have.end(), c) != have.end())
			continue;
		// One activation per listed copy, or the counts would not balance.
		int added = 0;
		while (added < keeper_copies() && obs_source_add_active_child(k->self, c))
			++added;
		if (added < keeper_copies()) {
			while (added-- > 0)
				obs_source_remove_active_child(k->self, c);
			continue;
		}
		if (auto *ref = obs_source_get_ref(c)) {
			std::lock_guard<std::mutex> lk(k->mtx);
			k->children.push_back(ref);
		} else {
			while (added-- > 0)
				obs_source_remove_active_child(k->self, c);
		}
	}
}

void remove_keeper()
{
	if (!g_keeper.source)
		return;
	auto *k = static_cast<Keeper *>(obs_obj_get_data(g_keeper.source));
	set_children(k, {});
	obs_source_t *current = obs_get_output_source(g_keeper.channel);
	if (current == g_keeper.source)
		obs_set_output_source(g_keeper.channel, nullptr);
	obs_source_release(current);
	obs_source_release(g_keeper.source);
	g_keeper.source = nullptr;
}

} // namespace

void keep_audio::register_source()
{
	static obs_source_info info = {};
	info.id = kKeeperId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_COMPOSITE | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_DO_NOT_SELF_MONITOR;
	info.get_name = keeper_name;
	info.create = keeper_create;
	info.destroy = keeper_destroy;
	info.enum_active_sources = keeper_enum;
	info.audio_render = keeper_audio_render;
	obs_register_source(&info);
}

void keep_audio::sync()
{
	if (!g_keeper.enabled || g_keeper.suspended) {
		remove_keeper();
		return;
	}
	if (!g_keeper.source) {
		g_keeper.source = obs_source_create_private(kKeeperId, "Multi-Scene Record audio", nullptr);
		if (!g_keeper.source)
			return;
	}
	obs_source_t *current = obs_get_output_source(g_keeper.channel);
	const bool placed = current == g_keeper.source;
	obs_source_release(current);
	if (!placed) {
		// OBS uses the first channels; take the last free one.
		uint32_t ch = MAX_CHANNELS;
		while (ch > 8) {
			obs_source_t *used = obs_get_output_source(--ch);
			obs_source_release(used);
			if (!used)
				break;
		}
		g_keeper.channel = ch;
		obs_set_output_source(ch, g_keeper.source);
	}

	std::vector<obs_source_t *> want;
	for (auto &s : SlotManager::instance().snapshot_slots().items) {
		const auto &c = s->config();
		if (!c.enabled)
			continue;
		for (auto *src : scene_audio_sources(c.scene_name)) {
			if (std::find(want.begin(), want.end(), src) == want.end())
				want.push_back(src);
			else
				obs_source_release(src);
		}
	}
	set_children(static_cast<Keeper *>(obs_obj_get_data(g_keeper.source)), want);
	for (auto *src : want)
		obs_source_release(src);
}

void keep_audio::set_enabled(bool enabled)
{
	if (enabled != g_keeper.enabled)
		blog(LOG_INFO, "[multi-scene-rec] audio of off-air scenes: %s", enabled ? "kept active" : "off");
	g_keeper.enabled = enabled;
	sync();
}

void keep_audio::suspend()
{
	g_keeper.suspended = true;
	remove_keeper();
}

void keep_audio::resume()
{
	g_keeper.suspended = false;
	sync();
}

std::vector<keep_audio::Leak> keep_audio::find_leaks()
{
	struct Entry {
		SceneSlot::Config cfg;
		std::vector<obs_source_t *> sources;
	};
	std::vector<Entry> entries;
	for (auto &s : SlotManager::instance().snapshot_slots().items)
		if (s->config().enabled)
			entries.push_back({s->config(), scene_audio_sources(s->config().scene_name)});

	std::vector<Leak> leaks;
	std::vector<obs_source_t *> seen;
	for (auto &from : entries) {
		for (auto *src : from.sources) {
			if (std::find(seen.begin(), seen.end(), src) != seen.end())
				continue;
			seen.push_back(src);
			Leak leak;
			const char *name = obs_source_get_name(src);
			leak.source = name ? name : "";
			const uint32_t tracks = obs_source_get_audio_mixers(src);
			for (auto &to : entries)
				if ((tracks & to.cfg.audio_tracks) &&
				    std::find(to.sources.begin(), to.sources.end(), src) == to.sources.end())
					leak.scenes.push_back(to.cfg.scene_name);
			if (!leak.scenes.empty())
				leaks.push_back(std::move(leak));
		}
	}
	for (auto &e : entries)
		for (auto *src : e.sources)
			obs_source_release(src);
	return leaks;
}

// =============================================================================
// listening to a slot
// =============================================================================

namespace {

struct Monitored {
	obs_weak_source_t *weak = nullptr;
	bool changed = false; // we turned monitoring on, so we turn it off
};
std::vector<std::string> g_listening;
std::vector<Monitored> g_monitored;

void set_monitored(const std::vector<obs_source_t *> &want)
{
	std::vector<Monitored> kept;
	std::vector<obs_source_t *> have; // only compared
	for (auto &m : g_monitored) {
		obs_source_t *src = obs_weak_source_get_source(m.weak);
		if (src && std::find(want.begin(), want.end(), src) != want.end()) {
			kept.push_back(m);
			have.push_back(src);
		} else {
			if (src) {
				if (m.changed &&
				    obs_source_get_monitoring_type(src) == OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT)
					obs_source_set_monitoring_type(src, OBS_MONITORING_TYPE_NONE);
				obs_source_dec_active(src);
			}
			obs_weak_source_release(m.weak);
		}
		obs_source_release(src);
	}
	for (auto *src : want) {
		if (std::find(have.begin(), have.end(), src) != have.end())
			continue;
		Monitored m;
		m.weak = obs_source_get_weak_source(src);
		// Monitors stay silent while their source is inactive.
		obs_source_inc_active(src);
		if (obs_source_get_monitoring_type(src) == OBS_MONITORING_TYPE_NONE) {
			obs_source_set_monitoring_type(src, OBS_MONITORING_TYPE_MONITOR_AND_OUTPUT);
			m.changed = true;
		}
		kept.push_back(m);
	}
	g_monitored = std::move(kept);
}

} // namespace

bool slot_monitor::is_on(const std::string &slot_id)
{
	return std::find(g_listening.begin(), g_listening.end(), slot_id) != g_listening.end();
}

void slot_monitor::toggle(const std::string &slot_id, bool keep_others)
{
	const bool was_on = is_on(slot_id);
	if (keep_others)
		g_listening.erase(std::remove(g_listening.begin(), g_listening.end(), slot_id), g_listening.end());
	else
		g_listening.clear();
	if (!was_on)
		g_listening.push_back(slot_id);
	sync();
}

void slot_monitor::sync()
{
	std::vector<obs_source_t *> want;
	for (auto &s : SlotManager::instance().snapshot_slots().items) {
		const auto &c = s->config();
		if (!is_on(c.id))
			continue;
		for (auto *src : scene_audio_sources(c.scene_name)) {
			if (std::find(want.begin(), want.end(), src) == want.end())
				want.push_back(src);
			else
				obs_source_release(src);
		}
	}
	set_monitored(want);
	for (auto *src : want)
		obs_source_release(src);
}

void slot_monitor::stop_all()
{
	g_listening.clear();
	set_monitored({});
}

obs_source_t *slot_monitor::main_source(const SceneSlot::Config &cfg)
{
	obs_source_t *main = nullptr;
	for (auto *src : scene_audio_sources(cfg.scene_name)) {
		const char *uuid = obs_source_get_uuid(src);
		const bool linked = uuid && cfg.size_source_uuid == uuid;
		if (!main || linked)
			std::swap(main, src);
		obs_source_release(src);
	}
	return main;
}

slot_monitor::AudioPath slot_monitor::audio_path(const SceneSlot::Config &cfg)
{
	obs_source_t *src = main_source(cfg);
	if (!src)
		return AudioPath::NoSource;
	std::vector<obs_source_t *> on_air; // the keeper's sources included
	collect_on_air(nullptr, on_air);

	AudioPath path = AudioPath::Ok;
	if (!(obs_source_get_audio_mixers(src) & cfg.audio_tracks))
		path = AudioPath::OtherTrack;
	else if (obs_source_get_monitoring_type(src) == OBS_MONITORING_TYPE_MONITOR_ONLY)
		path = AudioPath::MonitorOnly;
	else if (obs_source_muted(src))
		path = AudioPath::Muted;
	else if (obs_source_get_volume(src) <= 0.0f)
		path = AudioPath::VolumeZero;
	else if (std::find(on_air.begin(), on_air.end(), src) == on_air.end())
		path = AudioPath::OffAir;
	obs_source_release(src);
	return path;
}
