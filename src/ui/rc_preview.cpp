// rc_preview.cpp - RecordingController: preview frame access, preview pipeline, snapshot editing.
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

bool RecordingController::GetPreviewFrame(std::vector<uint8_t> &out, int &out_w, int &out_h) {
    if (!pipeline_) return false;
    int nw = 0, nh = 0;
    uint64_t seq = 0; // 0 = never seen one -> always returns the current frame
    if (GetPreviewFrameIfNew(out, out_w, out_h, nw, nh, seq) != 1) return false;
    // Legacy contract: `out` is exactly out_w*out_h*3 bytes on success.
    out.resize((size_t)out_w * (size_t)out_h * 3);
    return true;
}

int RecordingController::GetPreviewFrameIfNew(std::vector<uint8_t> &out, int &out_w, int &out_h,
                                              int &native_w, int &native_h, uint64_t &seq) {
    if (!pipeline_) return 0;
    // Room for the largest thumbnail this pipeline can produce.
    const size_t cap = (size_t)std::max(state_.preview_width, 2) *
                       (size_t)std::max(state_.preview_height, 2) * 3;
    if (out.size() < cap) out.resize(cap);
    return hr_pl_get_preview_ex(pipeline_, out.data(), out.size(), &out_w, &out_h,
                                &native_w, &native_h, &seq);
}

void RecordingController::SetPreviewViewSize(int w, int h) {
    if (w < 64 || h < 64) return;
    pv_view_w_ = w;
    pv_view_h_ = h;
    if (!pipeline_) return;
    int mw = 0, mh = 0;
    ScaledPreviewSize(mw, mh);
    w = std::min(w, mw);
    h = std::min(h, mh);
    hr_pl_set_preview_size(pipeline_, w & ~1, h & ~1);
}

uint64_t RecordingController::PreviewSeq() const {
    return pipeline_ ? hr_pl_get_preview_seq(pipeline_) : 0;
}

bool RecordingController::GetPreviewNativeSize(int &w, int &h) {
    w = h = 0;
    if (pipeline_ && hr_pl_get_native_size(pipeline_, &w, &h) && w > 0 && h > 0) return true;
    w = capture_w_;
    h = capture_h_;
    return w > 0 && h > 0;
}

void RecordingController::EnsurePreview() {
    if (pipeline_ || state_.disable_preview) return; // already running, or user turned it off
    // See JoinPendingPreviewTeardown()'s comment (recording_controller.h) -
    // without this, creating a new pipeline right after TeardownPreview()
    // The old pipeline is still being destroyed (a stuck DXGI capture can take seconds): don't wait for it
    // on the UI thread, retry on the next SyncOverlays() tick instead. No failure is counted for this.
    if (preview_teardown_running_.load(std::memory_order_acquire)) {
        next_preview_retry_ = std::chrono::steady_clock::now();
        return;
    }
    JoinPendingPreviewTeardown();   // the thread has finished here, so this returns at once
    ResolveCaptureSize();
    // pipe_fd=0 -> hr_pl_create() leaves this in preview-only mode (frames
    // captured + thumbnailed for the UI, nothing written anywhere) - see
    // its "false -> preview only" comment in pipeline.cpp. Start()
    int pvw = 0, pvh = 0;
    ScaledPreviewSize(pvw, pvh);
    pipeline_ = CreatePipelineForTarget(/*pipe_fd=*/0, pvw, pvh);
    pipeline_output_idx_ = capture_output_idx_;
    last_overlays_sent_valid_ = false;
    if (pipeline_ && !hr_pl_start(pipeline_)) {
        hr_pl_destroy(pipeline_);
        pipeline_ = nullptr;
    }
    if (!pipeline_) {
        // This used to fail completely silently - no error, no
        // status change, nothing - so a stuck DXGI capture (dx_create()
        if (preview_retry_streak_ < 1'000'000) ++preview_retry_streak_; // don't overflow if this runs for days
        if (preview_retry_streak_ >= kPreviewRetryBackoffAfter && !preview_unavailable_) {
            preview_unavailable_ = true;
            hr::log::warn("Preview: capture pipeline has failed to start " +
                        std::to_string(preview_retry_streak_) +
                        " times in a row - backing off retries. Common causes: "
                        "running over RDP/a virtual display, a just-changed display "
                        "mode, or insufficient permissions.");
        }
        return;
    }
    // Reached only on success - clear any backoff state from earlier failures so the next time
    // preview needs to (re)start (settings change, monitor reconnected, etc.) it retries at
    // the fast cadence again instead of staying artificially slow.
    preview_retry_streak_ = 0;
    preview_unavailable_ = false;
    // Same crop rect ResolveCaptureSize() above just resolved for Start()
    hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
    hr_pl_set_preview_fps(pipeline_, state_.preview_fps);
    hr_pl_set_preview_low(pipeline_, preview_low_ ? 1 : 0);
    // EnsurePreview() already bailed out above when state_.disable_preview
    // is set, so reaching here means the preview genuinely is wanted.
    hr_pl_set_preview_needed(pipeline_, 1);
}

void RecordingController::TeardownPreview() {
    // Never tear down while an actual recording owns this pipeline -
    // Stop() is what decides whether to keep or destroy it for a running
    // recording, based on the same state_.disable_preview flag.
    if (!pipeline_ || state_.recording) return;

    void *doomed = pipeline_;
    pipeline_ = nullptr;

    if (preview_teardown_thread_.joinable()) preview_teardown_thread_.join();
    preview_teardown_running_.store(true, std::memory_order_release);
    preview_teardown_thread_ = std::thread([this, doomed]() {
        try {
            hr_pl_destroy(doomed);
        } catch (const std::exception &e) {
            hr::log::error(std::string("Preview teardown thread: uncaught exception (") + e.what() + ")");
        } catch (...) {
            hr::log::error("Preview teardown thread: uncaught unknown exception");
        }
        preview_teardown_running_.store(false, std::memory_order_release);
    });
}

void RecordingController::ResetPreviewRetryState() {
    preview_retry_streak_ = 0;
    preview_unavailable_ = false;
    next_preview_retry_ = std::chrono::steady_clock::now();
}

void RecordingController::RefreshPreviewSettings() {
    PreviewCaptureSettings now;
    now.disable_preview = state_.disable_preview;
    now.monitor_id = state_.monitor_id;
    now.capture_mode = state_.capture_mode;
    now.capture_window_title = state_.capture_window_title;
    now.capture_window_hwnd = state_.capture_window_hwnd;
    now.window_capture_method = state_.window_capture_method;
    now.window_capture_area = state_.window_capture_area;
    now.window_title_mode = state_.window_title_mode;
    now.window_match_exe = state_.window_match_exe;
    now.window_match_class = state_.window_match_class;
    now.window_match_title = state_.window_match_title;
    now.window_follow_hwnd = state_.window_follow_hwnd;
    now.window_capture_smart = state_.window_capture_smart;
    now.window_capture_fps_cap = state_.window_capture_fps_cap;
    now.region_x = state_.region_x; now.region_y = state_.region_y;
    now.region_w = state_.region_w; now.region_h = state_.region_h;
    now.target_fps = state_.target_fps;
    now.preview_width = state_.preview_width;
    now.preview_height = state_.preview_height;
    now.preview_quality_pct = state_.preview_quality_pct;

    if (!applied_preview_capture_settings_valid_ || !(now == applied_preview_capture_settings_)) {
        const bool replay_was_on = instant_replay_active_ && !state_.recording;
        if (replay_was_on) DisableInstantReplay();
        TeardownPreview();
        ResetPreviewRetryState();
        bool replay_back = false;
        if (replay_was_on) {
            std::wstring replay_err;
            replay_back = EnableInstantReplay(replay_err);
            if (!replay_back) {
                hr::log::error(NarrowFromWide(L"Instant Replay: couldn't restart after the capture settings changed - " + replay_err));
            }
        }
        if (!replay_back) EnsurePreview();
        // TeardownPreview()/EnsurePreview() are both no-ops while a recording owns pipeline_, so
        // nothing was actually applied in that case.
        if (!state_.recording) {
            applied_preview_capture_settings_ = now;
            applied_preview_capture_settings_valid_ = true;
        }
    }
    if (pipeline_) {
        // Live-apply Target FPS to an idle pipeline (never mid-recording:
        // ffmpeg was already started with the old rate).
        if (!state_.recording) hr_pl_set_fps(pipeline_, state_.target_fps);
        hr_pl_set_preview_fps(pipeline_, state_.preview_fps);
        hr_pl_set_preview_low(pipeline_, preview_low_ ? 1 : 0);
        // Covers the case TeardownPreview()/EnsurePreview() above don't:
        hr_pl_set_preview_needed(pipeline_, PreviewNeededFlag());
    }

    // Picking a different microphone in Settings had no effect until the app was restarted --
    // hr_audio_start() only ever ran once, at Init(), with whatever mic_device_id was set at
    // the time.
    if (!state_.recording && state_.mic_device_id != applied_mic_device_id_) {
        hr_audio_stop(nullptr, nullptr);
        hr_audio_start(1.0f, 1.0f, mic_muted_ ? 1 : 0, sys_muted_ ? 1 : 0,
                        WideFromNarrow(state_.mic_device_id).c_str());
        applied_mic_device_id_ = state_.mic_device_id;
    }
}

// Window open but not in the foreground -> thumbnail capped at 10 fps (see Pipeline::preview_low).
void RecordingController::SetPreviewLow(bool low) {
    preview_low_ = low;
    if (pipeline_) hr_pl_set_preview_low(pipeline_, low ? 1 : 0);
}

void RecordingController::SetPreviewVisible(bool visible) {
    preview_window_visible_ = visible;
    if (state_.recording) {
        // The recording owns the pipeline until Stop(), so it can't be torn
        // down here - but its live-preview thumbnails (a downscale + copy of
        // every Nth frame, plus a repaint request to a window nobody can see)
        if (pipeline_ && !snapshot_forced_preview_)
            hr_pl_set_preview_needed(pipeline_, PreviewNeededFlag());
        return;
    }
    if (visible) {
        // Used to call EnsurePreview() directly here and nothing else.
        ResetPreviewRetryState();
        EnsurePreview();
        // EnsurePreview() returns early when a pipeline is already running
        // (kept alive by Instant Replay, or left over from a recording that
        // ended while the window was hidden) - re-enable its thumbnails.
        if (pipeline_ && !state_.disable_preview) hr_pl_set_preview_needed(pipeline_, 1);
    } else {
        TeardownPreview();
    }
}

bool RecordingController::CaptureSnapshotFrame(std::vector<uint8_t> &out, int &out_w, int &out_h,
                                                int &native_w, int &native_h, bool first_call) {
    // This used to be gated on `first_call` too, so if the very first attempt of an editing
    // session failed to get a pipeline going (EnsurePreview() briefly stuck right after e.g.
    bool just_started = false;
    if (!pipeline_) {
        // EnsurePreview() no-ops when state_.disable_preview is set - this is an explicit "show me
        // a screenshot anyway" request, so start it regardless, same as SetPreviewVisible() would
        // if the setting were off.
        bool was_disabled = state_.disable_preview;
        state_.disable_preview = false;
        EnsurePreview();
        state_.disable_preview = was_disabled;
        just_started = true;
    }
    if (!pipeline_) return false;

    if (state_.disable_preview) {
        hr_pl_set_preview_needed(pipeline_, 1);
        snapshot_forced_preview_ = true;
    }

    const int max_wait_ms = (first_call || just_started || snapshot_forced_preview_) ? 1000 : 0;
    const int step_ms = 25;
    for (int waited = 0; ; waited += step_ms) {
        if (GetPreviewFrame(out, out_w, out_h)) {
            if (!hr_pl_get_native_size(pipeline_, &native_w, &native_h)) {
                native_w = out_w;
                native_h = out_h;
            }
            return true;
        }
        if (waited >= max_wait_ms) return false;
        Sleep(step_ms);
    }
}

void RecordingController::EndSnapshotEditing() {
    if (!state_.disable_preview) { snapshot_forced_preview_ = false; return; }
    // A recording or Instant Replay still owns the pipeline (TeardownPreview()
    if (pipeline_ && (state_.recording || instant_replay_active_)) {
        hr_pl_set_preview_needed(pipeline_, 0);
    } else {
        TeardownPreview();
    }
    snapshot_forced_preview_ = false;
}
