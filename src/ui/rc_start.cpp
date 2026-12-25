// rc_start.cpp - RecordingController: Start() and the ddagrab spawn/start helpers.
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

namespace {
constexpr uint64_t kMinFreeDiskMb = 200;
}

// One ffmpeg ddagrab process writing `out_path` (the whole recording, or one piece after a Pause).
void *RecordingController::SpawnDdagrabFfmpeg(const std::wstring &out_path, bool overlay, bool &died, bool &capturing) {
    died = false;
    capturing = false;
    void *ff = hr_ff_create();
    if (!ff) return nullptr;
    const int ov_fps = state_.target_fps > 0 && state_.target_fps < 15 ? state_.target_fps : 15;
    hr_ff_set_ffmpeg_path(ff, NarrowFromWide(ffmpeg_path_).c_str());
    hr_ff_set_output_path(ff, NarrowFromWide(out_path).c_str());
    hr_ff_set_codec_args(ff, NarrowFromWide(ddagrab_codec_args_).c_str());
    hr_ff_set_flush_ms(ff, HrFlushMs(state_));
    hr_ff_set_normal_priority(ff, state_.game_friendly_priority ? 1 : 0);
    hr_ff_set_gpu_low_priority(ff, state_.gpu_low_priority ? 1 : 0);
    hr_ff_set_video_params(ff, ddagrab_src_w_, ddagrab_src_h_, state_.target_fps);
    hr_ff_set_gpu_capture(ff, /*enable=*/1, capture_output_idx_,
                          crop_x_, crop_y_, crop_w_, crop_h_,
                          state_.cursor_enabled ? 1 : 0);
    if (overlay) hr_ff_set_overlay_input(ff, ddagrab_src_w_, ddagrab_src_h_, ov_fps);
    // ffmpeg's stderr + a -progress file (live frame count for the FPS readout).
    {
        const std::string ff_log  = NarrowFromWide(HrLogPaths::LogFilePath(L"ffmpeg_ddagrab.log"));
        const std::string ff_prog = NarrowFromWide(HrLogPaths::LogFilePath(L"ffmpeg_ddagrab_progress.txt"));
        RemoveFileUtf8(ff_prog);   // a stale file must not report old frame counts
        hr_ff_set_diag_paths(ff, ff_log.c_str(), ff_prog.c_str());
    }
    if (hr_ff_start(ff) != 0) {
        hr::log::warn("Recording: couldn't launch ffmpeg for ddagrab capture.");
        hr_ff_destroy(ff);
        return nullptr;
    }
    if (overlay) {
        // ffmpeg opens the overlay pipe while it initialises and waits for the first picture, so the feeder has to
        // be running right away (it connects, then sends two pictures at once).
        const intptr_t pipe = hr_ff_overlay_pipe_active(ff) ? hr_ff_take_overlay_pipe(ff) : 0;
        ovfeed_ = pipe ? hr_ovf_create(pipe, ddagrab_src_w_, ddagrab_src_h_, ov_fps) : nullptr;
        if (!ovfeed_) {
            if (pipe) CloseHandle(reinterpret_cast<HANDLE>(pipe));   // hr_ovf_create() did not take it
            hr::log::warn("Recording: the ddagrab overlay feed could not be set up.");
            hr_ff_kill(ff);
            hr_ff_destroy(ff);
            RemoveFileUtf8(NarrowFromWide(out_path));
            return nullptr;
        }
        if (last_overlays_sent_valid_)
            hr_ovf_set_overlays(ovfeed_, last_overlays_sent_.empty() ? nullptr : last_overlays_sent_.data(),
                                (int)last_overlays_sent_.size());
    }
    hr::log::info(HrLowImpactFlagsLine(state_));
    if (state_.gpu_low_priority)
        HrLogFfmpegGpuPriorityStart(hr_ff_gpu_priority_applied(ff) != 0);

    // ffmpeg writes the container header only once the first captured frame has gone through
    // the filter graph and the encoder is initialised, so "the output file has content" ==
    // "capture is really running".
    const std::string out_narrow = NarrowFromWide(out_path);
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
        if (!hr_ff_is_running(ff)) { died = true; break; }
        if (hr_file_size_mb(out_narrow.c_str()) > 0.0f) { capturing = true; break; }
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(3000)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    if (died) {
        LogFfmpegDeathDetails(ff, "Recording: ffmpeg exited while starting ddagrab capture");
        DestroyOverlayFeed();
        hr_ff_destroy(ff);
        RemoveFileUtf8(out_narrow);
        return nullptr;
    }
    return ff;
}

bool RecordingController::TryStartDdagrab(const std::wstring &codec_args, bool codec_is_hw,
                                          std::chrono::steady_clock::time_point &t_video_go) {
    if (!state_.gpu_capture_ddagrab) return false;

    if (codec_is_hw) {
        unsigned int encoder_vendor = 0;
        const char *encoder_name = nullptr;
        const char *vendor_name = nullptr;
        if (codec_args.find(L"nvenc") != std::wstring::npos) {
            encoder_vendor = 0x10DE; encoder_name = "nvenc"; vendor_name = "NVIDIA";
        } else if (codec_args.find(L"amf") != std::wstring::npos) {
            encoder_vendor = 0x1002; encoder_name = "amf"; vendor_name = "AMD";
        } else if (codec_args.find(L"qsv") != std::wstring::npos) {
            encoder_vendor = 0x8086; encoder_name = "qsv"; vendor_name = "Intel";
        }
        unsigned int display_vendor = 0;
        char adapter_name[256] = {};
        if (encoder_vendor &&
            hr_dx_output_adapter(capture_output_idx_, &display_vendor, adapter_name, (int)sizeof(adapter_name)) &&
            display_vendor && display_vendor != encoder_vendor) {
            hr::log::info(std::string("Recording: display is on ") + adapter_name + " while " + encoder_name +
                        " runs on " + vendor_name + " -> using the normal capture pipeline.");
            return false;
        }
    }

    const int src_w = (crop_w_ > 0) ? crop_w_ : capture_w_;
    const int src_h = (crop_h_ > 0) ? crop_h_ : capture_h_;
    bool any_overlay = false;
    for (const auto &o : state_.overlays)
        if (o.visible && o.w > 0 && o.h > 0) { any_overlay = true; break; }
    if (!state_.DesktopIsPlain()) any_overlay = true;  // a hidden / deleted / moved Desktop layer needs the CPU pipeline (ddagrab can't blank or move it)

    // Overlays through ffmpeg are an opt-in and have their own preconditions; anything else keeps using the
    // normal pipeline.
    const char *overlay_why = nullptr;
    bool overlay_mode = false;
    if (any_overlay) {
        if (!state_.ddagrab_overlays)        overlay_why = "overlays/plugins are active and need the CPU pipeline (ddagrab_overlays=1 would draw them through ffmpeg)";
        else if (!state_.DesktopIsPlain())   overlay_why = "a hidden, deleted or moved Desktop layer needs the CPU pipeline";
        else if (!pipeline_)                 overlay_why = "the overlay feed needs the preview pipeline (the live preview is off)";
        else if (codec_args.find(L"qsv") != std::wstring::npos)
                                             overlay_why = "ddagrab overlays work with NVENC / AMF only";
        else {
            for (const auto &o : state_.overlays)
                if (o.visible && o.w > 0 && o.h > 0 && (o.type == "region" || o.type == "window")) {
                    overlay_why = "region / window layers need the CPU pipeline";
                    break;
                }
        }
        overlay_mode = (overlay_why == nullptr);
    }

    const char *why = nullptr;
    if (!ffmpeg_found_)                                   why = "ffmpeg not found";
    else if (ddagrab_blocked_)                            why = "it already failed mid-recording in this session (a game changing the display mode?)";
    else if (!codec_is_hw)                                why = "a software encoder is selected (ddagrab needs nvenc/qsv/amf)";
    else if (state_.capture_mode == CaptureMode::Window)  why = "window capture follows a moving window";
    else if (any_overlay && !overlay_mode)                why = overlay_why;
    else if (state_.auto_pause_on_silence)                why = "auto-pause on silence needs the pipeline's pause";
    else if (state_.auto_pause_on_idle)                   why = "auto-pause on idle needs the pipeline's pause";
    else if (src_w <= 0 || src_h <= 0 ||
             output_w_ != src_w || output_h_ != src_h)    why = "the output resolution differs from the captured size";
    else if (state_.custom_ffmpeg_args.find("-vf") != std::string::npos ||
             state_.custom_ffmpeg_args.find("-filter") != std::string::npos)
                                                          why = "custom ffmpeg filters";
    if (!why) {
        if (ddagrab_probe_ == 0)
            ddagrab_probe_ = hr_probe_ddagrab(ffmpeg_path_.c_str()) ? 1 : 2;
        if (ddagrab_probe_ == 2) why = "this ffmpeg build has no ddagrab filter (needs ffmpeg 6.0+)";
    }
    if (why) {
        hr::log::info(std::string("Recording: full-GPU (ddagrab) capture not used - ") + why +
                    " -> using the normal capture pipeline.");
        return false;
    }

    ddagrab_src_w_ = src_w;
    ddagrab_src_h_ = src_h;
    ddagrab_codec_args_ = codec_args;
    ddagrab_extra_segs_.clear();
    ddagrab_frame_base_ = 0;
    ddagrab_done_mb_ = 0.0;
    ddagrab_seg_seq_ = 0;
    ddagrab_gap_ = false;
    DestroyOverlayFeed();
    if (overlay_mode) SyncOverlays();   // make last_overlays_sent_ current before the feeder takes its first copy

    bool died = false, capturing = false;
    void *ff = SpawnDdagrabFfmpeg(current_output_path_, overlay_mode, died, capturing);
    if (!ff) {
        hr::log::warn(died ? "Recording: ffmpeg exited while starting ddagrab capture (unsupported on this "
                           "GPU/driver/ffmpeg build?) -> falling back to the normal capture pipeline."
                         : "Recording: ddagrab capture could not start -> using the normal capture pipeline.");
        return false;
    }
    if (!capturing) {
        hr::log::warn("Recording: ddagrab capture is still initialising after 3s - continuing; "
                    "a failure from here on is reported like any ffmpeg crash.");
    }

    ffproc_ = ff;
    ddagrab_overlay_ = overlay_mode;
    t_video_go = std::chrono::steady_clock::now();
    ddagrab_pause_warned_ = false;
    hr::log::info(std::string("Recording: full-GPU capture + encode via ffmpeg ddagrab") +
                (overlay_mode ? " with HomRec overlays blended by ffmpeg (system-memory blend)" : " (HomRec overlays/plugins unavailable)") +
                (state_.ddagrab_pause ? ", Pause supported (piece-wise)." : ", Pause unavailable."));
    return true;
}

bool RecordingController::Start(std::wstring &error_out) {
    if (state_.recording) { error_out = L"Already recording."; return false; }
    if (finalizing_) { error_out = L"The previous recording is still being saved - try again in a moment."; return false; }
    if (finalize_thread_.joinable()) finalize_thread_.join();

    // 2.4.2: Start() runs on the UI thread, so every millisecond spent in here is a frozen window.
    // Per-phase timing, written to homrec.log as ONE line when Start() returns (any way it returns),
    // so a "the UI freezes for 10-20 s when I press Record" report shows exactly which step it was.
    struct StartPhaseTimer {
        using Clock = std::chrono::steady_clock;
        Clock::time_point t0 = Clock::now(), last = t0;
        std::string line;
        bool preview_off = false;
        void mark(const char *name) {
            const auto now = Clock::now();
            const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count();
            last = now;
            if (ms >= 5) line += std::string(" ") + name + "=" + std::to_string(ms) + "ms";
        }
        ~StartPhaseTimer() {
            const long long total = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            const std::string msg = std::string("Recording: Start() took ") + std::to_string(total) +
                                    " ms on the UI thread (preview " + (preview_off ? "off" : "on") + ")" +
                                    (line.empty() ? std::string() : std::string(" -") + line);
            if (total >= 1000) hr::log::warn(msg); else hr::log::info(msg);
        }
    } start_timer;
    start_timer.preview_off = state_.disable_preview;

    if (!CheckCaptureTarget(error_out)) return false;

    // Instant Replay gets paused just below, and only Stop()
    // ever resumed it - so ANY failed Start() (ffmpeg missing, low disk,
    // encoder/pipeline failed to start...) left Instant Replay silently dead.
    struct StartFailGuard {
        std::function<void()> resume;
        bool armed = true;
        ~StartFailGuard() { if (armed && resume) resume(); }
    } start_guard;

    if (instant_replay_active_) {
        StopInstantReplayEncoderAsync();
        instant_replay_active_ = false;
        hr::log::info("Instant Replay: paused for a manual recording.");
        start_guard.resume = [this]() {
            if (!instant_replay_enabled_ || state_.recording) return;
            JoinPendingInstantReplayStop();
            std::wstring e;
            if (EnableInstantReplay(e)) {
                hr::log::info("Instant Replay: resumed after the recording failed to start.");
            } else {
                hr::log::error(NarrowFromWide(L"Instant Replay: failed to resume after a failed start - " + e));
            }
        };
    }

    if (!hr_path_exists(state_.output_folder.c_str())) {
        if (!hr_make_output_dir(state_.output_folder.c_str())) {
            error_out = L"Output folder doesn't exist and couldn't be created.";
            hr::log::error("Start failed: output folder missing/uncreatable: " + state_.output_folder);
            return false;
        }
    }
    if (!ffmpeg_found_) {
        error_out = kFfmpegMissingMsg;
        hr::log::error("Start failed: ffmpeg not found");
        return false;
    }

    // hr_get_free_disk_mb() (ui_utils.cpp) existed already but nothing ever called it - a
    // recording would happily start on an almost-full drive and just die (ffmpeg write
    // failure) partway through instead of being refused up front.
    uint64_t free_mb = 0;
    if (hr_get_free_disk_mb(state_.output_folder.c_str(), &free_mb) && free_mb < kMinFreeDiskMb) {
        error_out = L"Not enough free disk space on the output drive (" +
                    std::to_wstring(free_mb) + L" MB free, need at least " +
                    std::to_wstring(kMinFreeDiskMb) + L" MB).";
        hr::log::error("Start failed: low disk space (" + std::to_string(free_mb) + " MB free)");
        return false;
    }

    start_timer.mark("checks+disk");
    current_output_path_ = BuildOutputPath();

    int prev_w = capture_w_, prev_h = capture_h_;
    ResolveCaptureSize();
    start_timer.mark("resolve_size");

    // The codec chosen in Settings is used as is.
    std::wstring codec = WideFromNarrow(state_.video_codec);
    std::wstring codec_args = BuildCodecArgs(codec);
    bool codec_is_hw = (codec != L"libx264" && codec != L"libx265");
    current_codec_is_hw_ = codec_is_hw;   // PollStats()'s early-crash fallback needs to know
    hr::log::info("Recording: encoding with " + NarrowFromWide(codec) +
                (codec_is_hw ? " (hardware)" : " (software)"));
    // The in-process encoder shares the capture device with its own threads: every capture device created from
    // now on is made multithread-protected (a device already in use is never switched - see dxgi_capture.cpp).
    hr_dx_set_mt_protect((state_.mf_encoder && state_.mf_gpu_texture) ? 1 : 0);

    // ---- optional full-GPU path: ffmpeg's own "ddagrab" capture ------------- Settings >
    // Video > GPU acceleration.
    ddagrab_active_ = false;
    live_audio_ = false;          // decided below, per recording
    live_audio_rate_ = 0;
    crash_was_ddagrab_ = false;
    crash_needs_codec_fallback_ = false;
    codec_retried_ = false;
    crash_video_elapsed_sec_ = 0.0;
    ddagrab_last_frames_ = -1;
    current_fps_ = 0.0;
    std::chrono::steady_clock::time_point t_video_go{};
    const bool ddagrab_started = TryStartDdagrab(codec_args, codec_is_hw, t_video_go);
    start_timer.mark("ddagrab_probe/start");
    if (ddagrab_started) {
        ddagrab_active_ = true;
        // A preview-only pipeline may keep running for the live preview, but it
        // must not be attached to a recording (nothing to pipe into).
        JoinPendingInstantReplayStop();
        if (pipeline_) {
            hr_pl_pause(pipeline_, 0);
            hr_pl_set_recording(pipeline_, /*active=*/0, /*pipe_fd=*/0);
            hr_pl_set_preview_fps(pipeline_, state_.preview_fps);
            hr_pl_set_preview_low(pipeline_, preview_low_ ? 1 : 0);
            hr_pl_set_preview_needed(pipeline_, PreviewNeededFlag());
        }
    } else {
        // In-process Media Foundation encoder instead of an ffmpeg process + pipe (see mf_encoder.h). ffmpeg is
        // then only needed afterwards, to merge the audio.
        const bool use_mf = MfEncoderWanted(codec, codec_is_hw);
        // Mix the audio while recording and give it to the encoder live (no WAV files, no merge after Stop).
        // Needs at least one capture stream; the Media Foundation path needs no ffmpeg at all, the ffmpeg path needs
        // an ffmpeg command line without custom stream / audio options.
        if (state_.inproc_audio && state_.audio_out_channels > 0 && (use_mf || !HrCustomArgsTouchAudio(state_)))
            live_audio_rate_ = hr_audio_live_prepare();
        // Non-zero "pipe" token for the pipeline in MF mode: it is never opened or closed, it only marks the
        // recording segment as open (see hr_pl_set_mf_sink()).
        constexpr intptr_t kMfPipeToken = 1;
        intptr_t ff_stdin = use_mf ? kMfPipeToken : 0;
        if (!use_mf) {
        ffproc_ = hr_ff_create();
        hr_ff_set_ffmpeg_path(ffproc_, NarrowFromWide(ffmpeg_path_).c_str());
        hr_ff_set_output_path(ffproc_, NarrowFromWide(current_output_path_).c_str());
        hr_ff_set_codec_args(ffproc_, NarrowFromWide(codec_args).c_str());
        hr_ff_set_flush_ms(ffproc_, HrFlushMs(state_));
        hr_ff_set_normal_priority(ffproc_, state_.game_friendly_priority ? 1 : 0);
        hr_ff_set_gpu_low_priority(ffproc_, state_.gpu_low_priority ? 1 : 0);
        int pipe_w = output_w_;
        int pipe_h = output_h_;
        hr_ff_set_video_params(ffproc_, pipe_w, pipe_h, state_.target_fps);
        hr_ff_set_output_size(ffproc_, pipe_w, pipe_h);
        hr_ff_set_pipe_input(ffproc_, HrPipeInputMode(state_));
        if (live_audio_rate_ > 0)
            hr_ff_set_audio_pipe(ffproc_, live_audio_rate_, HrAacKbps(state_.audio_aac_bitrate));
        // Keeps ffmpeg's reason for LogFfmpegDeathDetails() if it dies mid-recording.
        hr_ff_set_diag_paths(ffproc_, NarrowFromWide(HrLogPaths::LogFilePath(L"ffmpeg_pipe.log")).c_str(), "");

        if (hr_ff_start(ffproc_) != 0) {
            error_out = L"Failed to start the ffmpeg process.";
            hr::log::error("Start failed: ffmpeg process didn't start");
            hr_ff_destroy(ffproc_);
            ffproc_ = nullptr;
            return false;
        }
        start_timer.mark("ffmpeg_launch");
        // The audio pipe could not be created: this recording merges its audio after Stop, as before.
        if (live_audio_rate_ > 0 && !hr_ff_audio_pipe_active(ffproc_)) live_audio_rate_ = 0;
        hr::log::info(HrLowImpactFlagsLine(state_));
        if (state_.gpu_low_priority)
            HrLogFfmpegGpuPriorityStart(hr_ff_gpu_priority_applied(ffproc_) != 0);

        // The pipeline writes captured frames straight into ffmpeg's stdin pipe, so it needs the
        // real write-end HANDLE ffmpeg was launched with - not a placeholder.
        ff_stdin = hr_ff_get_stdin_handle(ffproc_);
        if (ff_stdin == 0) {
            error_out = L"Failed to start the ffmpeg process.";
            hr::log::error("Start failed: ffmpeg stdin pipe handle unavailable");
            hr_ff_kill(ffproc_);
            hr_ff_destroy(ffproc_);
            ffproc_ = nullptr;
            return false;
        }
        }   // !use_mf

        // Pipeline handles the actual DXGI capture + frame conversion + piping
        // frames into ffmpeg's stdin. pv_w/pv_h come from AppState's preview
        // panel size (set by main_window on layout).
        bool reused_preview_pipeline = false;
        // With the GPU-texture path the capture device must be one that was created multithread-protected; a
        // preview pipeline created before that was switched on is rebuilt once (window capture has no such device).
        const bool mf_needs_shared_device = use_mf && state_.mf_gpu_texture && !use_wgc_;
        if (pipeline_ && capture_w_ == prev_w && capture_h_ == prev_h &&
            pipeline_output_idx_ == capture_output_idx_ && PipelineMatchesTarget() &&
            (!mf_needs_shared_device || hr_pl_get_d3d_device(pipeline_) != nullptr)) {
            hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
            hr_pl_set_output_size(pipeline_, output_w_, output_h_);
            // The pixel format used to be set only AFTER recording had already been switched on, so
            // the very first frame(s) of a recording that reused the preview pipeline could go out in
            // the previous encoder's chroma layout (NV12 vs I420).
            hr_pl_pause(pipeline_, 0);
            hr_pl_set_output_pixfmt(pipeline_, codec_is_hw ? 1 : 0);
            // A reused preview pipeline keeps whatever fps it was created with, but ffmpeg above was
            // just told state_.target_fps - if they differ (e.g.
            hr_pl_set_fps(pipeline_, state_.target_fps);
            hr_pl_set_timestamped_pipe(pipeline_, (use_mf || HrPipeInputMode(state_) == 2) ? state_.target_fps : 0);
            if (use_mf && !StartMfEncoder()) {
                // Could not start: record this one with ffmpeg and do not try the in-process encoder again
                // this session. The pipeline is not recording yet, so there is nothing to undo.
                mf_blocked_ = true;
                return Start(error_out);
            }
            hr_pl_set_recording(pipeline_, /*active=*/1, ff_stdin);
            reused_preview_pipeline = true;
        } else {
            JoinPendingInstantReplayStop();
            start_timer.mark("join_replay_stop");
            if (pipeline_) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
            start_timer.mark("destroy_old_pipeline");
            // See JoinPendingPreviewTeardown()'s comment (recording_controller.h) - without this,
            // starting a recording shortly after preview was torn down (e.g.
            JoinPendingPreviewTeardown();
            start_timer.mark("join_preview_teardown");
            int pvw = 0, pvh = 0;
            ScaledPreviewSize(pvw, pvh);
            pipeline_ = CreatePipelineForTarget(use_mf ? 0 : ff_stdin, pvw, pvh);   // MF: not recording until the encoder is attached
            start_timer.mark("create_pipeline");
            pipeline_output_idx_ = capture_output_idx_;
            last_overlays_sent_valid_ = false;
        }
        // Must be set every Start() (not only on fresh pipeline creation) -
        // a reused preview pipeline may have been left in the opposite format
        // by a previous recording that used a different encoder.
        if (pipeline_) hr_pl_set_output_pixfmt(pipeline_, codec_is_hw ? 1 : 0);
        bool pipeline_started = reused_preview_pipeline;
        if (pipeline_ && !reused_preview_pipeline) {
            hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
            hr_pl_set_output_size(pipeline_, output_w_, output_h_);
            pipeline_started = hr_pl_start(pipeline_) != 0;
            start_timer.mark("pipeline_start");
        }
        if (pipeline_) {
            hr_pl_set_preview_fps(pipeline_, state_.preview_fps);
            hr_pl_set_preview_low(pipeline_, preview_low_ ? 1 : 0);
            hr_pl_set_preview_needed(pipeline_, PreviewNeededFlag());
            hr_pl_set_include_cursor(pipeline_, (state_.cursor_enabled && state_.DesktopIsPlain()) ? 1 : 0);
            hr_pl_set_gpu_convert(pipeline_, state_.gpu_convert ? 1 : 0);
            hr_pl_set_gpu_overlay(pipeline_, state_.gpu_overlay ? 1 : 0);
        }
        if (!pipeline_ || !pipeline_started) {
            // CreatePipelineForTarget() sets wgc_disabled_ when Windows.Graphics.Capture could not be
            // started for this window.
            const bool retry_with_crop = !pipeline_ && use_wgc_ && wgc_disabled_;
            hr::log::error("Start failed: capture pipeline didn't start");
            hr_ff_kill(ffproc_);
            hr_ff_destroy(ffproc_);
            ffproc_ = nullptr;
            if (pipeline_) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
            else if (!use_mf && ff_stdin != 0 && ff_stdin != -1) {
                // No pipeline was ever created, so nothing owns ffmpeg's stdin write end (the
                // ffmpeg runner deliberately leaves it to the pipeline) - close it here instead
                // of leaking one pipe handle per failed Start().
                CloseHandle(reinterpret_cast<HANDLE>(ff_stdin));
            }
            if (retry_with_crop) {
                hr::log::warn("Window capture: Windows.Graphics.Capture couldn't start for this window - "
                            "retrying the recording with the screen-crop method (anything on top of the "
                            "window will be recorded too).");
                return Start(error_out);
            }
            error_out = L"Failed to start the capture pipeline.";
            return false;
        }

        hr_pl_set_timestamped_pipe(pipeline_, (use_mf || HrPipeInputMode(state_) == 2) ? state_.target_fps : 0);
        if (use_mf && !reused_preview_pipeline && !StartMfEncoder()) {
            // Could not start: drop this pipeline and record again through ffmpeg (this session only).
            mf_blocked_ = true;
            hr_pl_destroy(pipeline_);
            pipeline_ = nullptr;
            return Start(error_out);
        }
        hr_pl_set_recording(pipeline_, /*active=*/1, ff_stdin);
        t_video_go = std::chrono::steady_clock::now();
        if (use_mf) hr::log::info("Recording: in-process Media Foundation encoder (no ffmpeg process for the video).");

        hr_pl_set_priority_boost(pipeline_, state_.game_friendly_priority ? 0 : 1);
        if (state_.game_friendly_priority)
            hr::log::info("Recording: game-friendly priority is on (encoder at normal priority, "
                        "capture threads not boosted).");
        // Opt-in: the capture thread's D3D11 work (desktop copy, video-processor blit, NV12 readback copy)
        // runs in THIS process, so lower its GPU class too. Restored in FinishPipelineAfterStop().
        if (state_.gpu_low_priority && !gpu_self_lowered_) {
            gpu_self_lowered_ = hr_gpu_sched_set_process(nullptr, 1) != 0;
            if (gpu_self_lowered_) {
                hr::log::info("Recording: HomRec capture GPU priority lowered (below normal).");
            } else {
                char st_hex[16];
                std::snprintf(st_hex, sizeof(st_hex), "0x%08lX", (unsigned long)hr_gpu_sched_last_status());
                hr::log::info(std::string("Recording: HomRec capture GPU priority could NOT be lowered (NTSTATUS ") + st_hex +
                            ", driver/Windows refused).");
            }
        }
    }

    if (state_.audio_out_channels > 0) {
        hr_audio_set_max_buffer_sec(0);
        hr_audio_pause(0); // never start with audio left paused by a previous recording
        std::string audio_base = NarrowFromWide(current_output_path_);
        size_t audio_dot = audio_base.find_last_of('.');
        std::string audio_stem = (audio_dot == std::string::npos) ? audio_base : audio_base.substr(0, audio_dot);
        bool live_started = false;
        if (live_audio_rate_ > 0) {
            // No WAV files. The audio timeline starts at the buffer reset below; the video started
            // `skew` earlier, so that much silence goes in front (same measurement the merge step used).
            hr_audio_reset_buffers(nullptr, nullptr);
            hr_audio_set_volumes(mic_vol_, sys_vol_, mic_muted_ ? 1 : 0, sys_muted_ ? 1 : 0);
            hr_audio_extra_begin_live();
            const auto t_audio_go = std::chrono::steady_clock::now();
            av_start_skew_sec_ = std::chrono::duration<double>(t_audio_go - t_video_go).count();
            live_started = StartLiveAudio((int)std::lround(av_start_skew_sec_ * 1000.0));
            if (live_started)
                hr::log::info("Recording: measured video/audio start skew = " + std::to_string(av_start_skew_sec_) +
                            "s (put in front of the audio as silence)");
        }
        if (!live_started) {
            std::string mic_wav_path = audio_stem + "_mic_tmp.wav";
            std::string sys_wav_path = audio_stem + "_sys.wav";
            hr_audio_reset_buffers(mic_wav_path.c_str(), sys_wav_path.c_str());
            hr_audio_set_volumes(mic_vol_, sys_vol_, mic_muted_ ? 1 : 0, sys_muted_ ? 1 : 0);
            hr_audio_extra_begin(audio_stem.c_str());   // 2.4: extra mixer channels start collecting too
            const auto t_audio_go = std::chrono::steady_clock::now();
            av_start_skew_sec_ = std::chrono::duration<double>(t_audio_go - t_video_go).count();
            hr::log::info("Recording: measured video/audio start skew = " +
                        std::to_string(av_start_skew_sec_) + "s (applied at merge time)");
        }
    } else {
        av_start_skew_sec_ = 0.0;
    }

    start_timer.mark("audio_begin");
    hr_ctl_set_output_path(ctl_, NarrowFromWide(current_output_path_).c_str());
    hr_ctl_start(ctl_);
    HrMarkerSet(current_output_path_);

    start_guard.armed = false; // recording is really running now
    state_.recording = true;
    state_.paused = false;
    state_.frame_count = 0;
    last_drops_seen_ = 0;
    overload_streak_ = 0;
    overloaded_ = false;
    last_loud_time_ = std::chrono::steady_clock::now();
    auto_paused_by_silence_ = false;
    auto_paused_by_idle_ = false;
    idle_start_tried_ = false;     // PollIdle() starts the screen probe on its first tick, if the option is on
    idle_live_logged_ = false;
    hr::log::info("Recording started -> " + NarrowFromWide(current_output_path_) +
                " (" + std::to_string(output_w_) + "x" + std::to_string(output_h_) +
                " @ " + std::to_string(state_.target_fps) + "fps, captured at " +
                std::to_string(capture_w_) + "x" + std::to_string(capture_h_) + ")");
    return true;
}
