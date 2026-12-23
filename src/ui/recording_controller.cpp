#include "recording_controller_internal.h"

namespace {
// Runs once at startup on its own thread (never while recording): every recording that still has a marker
// is stream-copied into "<name>_recovered.mp4" (no re-encode). The original file is never touched.
void HrRecoverCrashed(std::wstring folder, std::wstring ffmpeg) {
    if (folder.empty()) return;
    if (folder.back() != L'\\' && folder.back() != L'/') folder += L'\\';
    std::vector<std::wstring> markers;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"*.hrrec").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) markers.push_back(folder + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    for (const std::wstring &m : markers) {
        const std::wstring video = m.substr(0, m.size() - 6);   // strip ".hrrec"
        WIN32_FILE_ATTRIBUTE_DATA ad{};
        const bool has_data = GetFileAttributesExW(video.c_str(), GetFileExInfoStandard, &ad) &&
                              (ad.nFileSizeHigh > 0 || ad.nFileSizeLow > 0);
        DeleteFileW(m.c_str());   // one try per crash, whatever the outcome
        if (!has_data) continue;
        const size_t dot = video.find_last_of(L'.');
        const std::wstring out = (dot == std::wstring::npos ? video : video.substr(0, dot)) + L"_recovered.mp4";
        if (ffmpeg.empty()) {
            hr::log::warn("Recovery: ffmpeg not found - the interrupted recording is left as it is: " + NarrowFromWide(video));
        } else if (hr_remux_copy(ffmpeg.c_str(), video.c_str(), out.c_str())) {
            hr::log::info("Recovery: interrupted recording saved -> " + NarrowFromWide(out));
        } else {
            hr::log::warn("Recovery: could not repair " + NarrowFromWide(video) +
                        " (a classic .mp4 without its end is not readable) - the file is left as it is.");
        }
    }
}
}

RecordingController::RecordingController(AppState &state) : state_(state) {
    ctl_ = hr_ctl_create();
}

RecordingController::~RecordingController() {
    if (state_.recording) Stop();
    if (finalize_thread_.joinable()) finalize_thread_.join();
    StopIdleProbe(false);
    if (instant_replay_active_) {
        StopInstantReplayEncoder();
        DeleteReplayDir(replay_dir_); // see DeleteReplayDir()'s comment
    }
    JoinPendingInstantReplayStop();
    JoinPendingPreviewTeardown();
    if (ctl_) hr_ctl_destroy(ctl_);
    DestroyOverlayFeed();
    if (ffproc_) hr_ff_destroy(ffproc_);
    if (pipeline_) hr_pl_destroy(pipeline_);
    if (live_audio_) { hr_audio_live_stop(); live_audio_ = false; }
    if (apipe_) { hr_apipe_destroy(apipe_); apipe_ = nullptr; }
    if (mfenc_) { hr_mf_destroy(mfenc_); mfenc_ = nullptr; }
    hr_audio_extra_shutdown();   // 2.4: extra mixer channels (their threads must stop before the streams go)
    hr_audio_stop(nullptr, nullptr);
}

// True for the GPU encoder names HomRec offers in Settings > Video > Codec.
static bool HrIsHardwareCodecName(const std::string &codec) {
    return codec.find("nvenc") != std::string::npos ||
           codec.find("qsv")   != std::string::npos ||
           codec.find("amf")   != std::string::npos;
}
void RecordingController::Initialize() {
    // Capture devices created from now on (the live-preview pipeline included) can be shared with the in-process
    // encoder - see Start() / dxgi_capture.cpp.
    hr_dx_set_mt_protect((state_.mf_encoder && state_.mf_gpu_texture) ? 1 : 0);
    wchar_t path_buf[MAX_PATH] = {};
    ffmpeg_found_ = hr_check_ffmpeg(state_.ffmpeg_path.empty() ? nullptr : WideFromNarrow(state_.ffmpeg_path).c_str(),
                                    path_buf, MAX_PATH) != 0;
    if (ffmpeg_found_) {
        ffmpeg_path_ = path_buf;
        state_.ffmpeg_path = NarrowFromWide(ffmpeg_path_);

        wchar_t enc_buf[64] = {};
        if (state_.hw_accel == "auto") {
            if (hr_probe_gpu(ffmpeg_path_.c_str(), enc_buf, 64)) {
                hw_encoder_ = enc_buf;
                hr::log::info("Startup: GPU encoder available (" + NarrowFromWide(hw_encoder_) +
                            ") -- it is used only if it is selected in Settings > Video > Codec.");
            } else {
                no_hw_encoder_found_ = true;
                hr::log::info("Startup: no working GPU encoder found (nvenc/qsv/amf all failed "
                            "to probe) -- software encoding is heavier on CPU. If you have a GPU "
                            "that should support one of those, check its drivers and that this "
                            "ffmpeg build was compiled with that encoder.");
            }
        }
        // A hardware encoder picked explicitly in Settings > Video > Codec was never checked before
        // the first recording: a driver without NVENC, a missing AMF runtime or an ffmpeg build
        // without that encoder then just crashed on the first frame. Probe it now, once.
        if (HrIsHardwareCodecName(state_.video_codec)) {
            const std::wstring want = WideFromNarrow(state_.video_codec);
            wchar_t why[256] = {};
            if (!hr_probe_encoder(ffmpeg_path_.c_str(), want.c_str(), why, 256)) {
                const std::string why_utf8 = NarrowFromWide(why);
                hr::log::warn("Startup: " + state_.video_codec + " does not work on this system (" +
                            (why_utf8.empty() ? std::string("probe failed") : why_utf8) +
                            ") -- the codec stays as chosen (no automatic switch to libx264). "
                            "Update the GPU driver or pick another encoder in Settings > Video.");
                codec_fallback_note_ = L"The hardware encoder " + want +
                                       L" does not work on this system \u2014 pick another encoder in Settings > Video.";
            } else {
                hr::log::info("Startup: hardware encoder available (" + state_.video_codec + ").");
            }
        }
    }
    // A recording that was cut short by a crash is repaired now, off the UI thread and before any new recording.
    std::thread(HrRecoverCrashed, WideFromNarrow(state_.output_folder), ffmpeg_found_ ? ffmpeg_path_ : std::wstring()).detach();
    hr_audio_init();
    hr_audio_start(1.0f, 1.0f, 0, 0, WideFromNarrow(state_.mic_device_id).c_str());
    applied_mic_device_id_ = state_.mic_device_id;
}

// Target bitrate (kbps) for the in-process encoder, from the same bits-per-pixel curve the QSV path already uses
// (the other hardware encoders get a constant QP from ffmpeg; Media Foundation takes a bitrate instead).
static int HrMfBitrateKbps(int w, int h, int fps, int quality) {
    const int q = quality < 0 ? 0 : (quality > 100 ? 100 : quality);
    const double bpp = 0.04 + 0.14 * (q / 100.0);
    long long kbps = (long long)((double)w * h * (fps > 0 ? fps : 30) * bpp / 1000.0);
    if (kbps < 1500)  kbps = 1500;
    if (kbps > 60000) kbps = 60000;
    return (int)kbps;
}

bool RecordingController::MfEncoderWanted(const std::wstring &codec, bool codec_is_hw) const {
    if (!state_.mf_encoder || mf_blocked_ || !codec_is_hw) return false;
    // Only the H.264 hardware encoders (h264_nvenc / h264_qsv / h264_amf): HEVC/AV1 in an MP4 written by
    // Media Foundation depends on codec extensions that are not always installed.
    if (codec.compare(0, 5, L"h264_") != 0) return false;
    // The Media Foundation file writer produces .mp4 only; custom ffmpeg args are meant for ffmpeg.
    if (state_.video_format != VideoFormat::Mp4) return false;
    if (!state_.custom_ffmpeg_args.empty()) return false;
    return true;
}

// Creates the Media Foundation encoder for current_output_path_ and attaches it to pipeline_ (the pipeline is
// not recording yet). On failure everything is released again and false is returned.
bool RecordingController::StartMfEncoder() {
    if (!pipeline_) return false;
    mfenc_ = hr_mf_create();
    if (!mfenc_) {
        hr::log::warn("Recording: Media Foundation could not be initialised - using ffmpeg.");
        return false;
    }
    const int kbps = HrMfBitrateKbps(output_w_, output_h_, state_.target_fps, state_.quality);
    bool ok = hr_mf_configure(mfenc_, NarrowFromWide(current_output_path_).c_str(),
                              output_w_, output_h_, state_.target_fps, kbps) != 0;
    void *dev = nullptr;
    if (ok && state_.mf_gpu_texture) dev = hr_pl_get_d3d_device(pipeline_);
    // AAC stream in the same .mp4 writer (the audio mixer feeds it live).
    if (ok && live_audio_rate_ > 0) hr_mf_audio_configure(mfenc_, live_audio_rate_, HrAacKbps(state_.audio_aac_bitrate));
    if (ok) hr_mf_set_fragmented(mfenc_, HrFlushMs(state_) > 0 ? 1 : 0);
    if (ok) ok = hr_mf_start(mfenc_, dev, dev ? 1 : 0) != 0;
    if (!ok) {
        char err[256] = {};
        hr_mf_last_error(mfenc_, err, (int)sizeof(err));
        hr::log::warn(std::string("Recording: the in-process (Media Foundation) encoder could not start: ") +
                    (err[0] ? err : "unknown error") + " - using the ffmpeg encoder instead.");
        hr_mf_destroy(mfenc_);
        mfenc_ = nullptr;
        RemoveFileUtf8(NarrowFromWide(current_output_path_));   // a half-created empty .mp4 must not stay behind
        return false;
    }
    if (live_audio_rate_ > 0 && !hr_mf_audio_enabled(mfenc_)) {
        live_audio_rate_ = 0;   // no AAC encoder here: the audio is merged after Stop (needs ffmpeg), the video is fine
        hr::log::warn("Recording: the Media Foundation writer has no AAC audio stream - audio will be merged after Stop.");
    }
    hr_pl_set_mf_sink(pipeline_, mfenc_, hr_mf_textures_enabled(mfenc_));
    return true;
}

// Builds the sink for the encoder of THIS recording and starts the live mixer. Called right after the audio
// buffers were reset (the audio timeline starts there); head_ms = how much later than the video's start that was.
bool RecordingController::StartLiveAudio(int head_ms) {
    live_audio_ = false;
    void (*fn)(void *, const int16_t *, size_t) = nullptr;
    void *user = nullptr;
    if (mfenc_) {
        if (hr_mf_audio_enabled(mfenc_)) { fn = hr_mf_write_audio; user = mfenc_; }
    } else if (ffproc_ && hr_ff_audio_pipe_active(ffproc_)) {
        const intptr_t ph = hr_ff_take_audio_pipe(ffproc_);
        if (ph) {
            apipe_ = hr_apipe_open(ph, live_audio_rate_);
            if (!apipe_) CloseHandle(reinterpret_cast<HANDLE>(ph));
        }
        if (apipe_) { fn = hr_apipe_write; user = apipe_; }
    }
    if (fn && hr_audio_live_start(fn, user, live_audio_rate_, head_ms) != 0) {
        live_audio_ = true;
        hr::log::info(std::string("Recording: audio is mixed live (") + std::to_string(live_audio_rate_) + " Hz) and " +
                    (mfenc_ ? "written as AAC by the in-process encoder" : "muxed by ffmpeg over a pipe") +
                    " - no temp WAV files, no merge after Stop.");
        return true;
    }
    // Nothing started. An ffmpeg that was launched with the audio input must still see its end (EOF), otherwise it
    // would wait for audio forever: the sink (if it exists) closes the pipe by itself once told there is no more.
    if (apipe_) hr_apipe_end_input(apipe_);
    hr_audio_extra_end_live();
    live_audio_rate_ = 0;
    hr::log::warn("Recording: the live audio mixer could not start - audio will be merged after Stop instead.");
    return false;
}

void RecordingController::StopLiveAudio() {
    if (live_audio_) {
        const long long frames = hr_audio_live_stop();    // mixes the last buffered audio into the sink
        live_audio_ = false;
        hr::log::info("Recording: live audio ended (" + std::to_string(frames) + " frames mixed" +
                    (live_audio_rate_ > 0 ? ", " + std::to_string((double)frames / live_audio_rate_) + " s" : std::string()) + ").");
    }
    if (apipe_) hr_apipe_end_input(apipe_);
}

void RecordingController::FinishAudioSink() {
    if (!apipe_) return;
    const bool ff_alive = ffproc_ && hr_ff_is_running(ffproc_);
    const bool ok = hr_apipe_finish(apipe_, ff_alive ? 10000 : 500) != 0;
    if (!ok)
        hr::log::warn("Recording: the audio did not reach ffmpeg completely (ffmpeg stopped reading it) - the end of the "
                    "recording's sound may be missing.");
    hr_apipe_destroy(apipe_);
    apipe_ = nullptr;
}

std::wstring RecordingController::BuildCodecArgs(const std::wstring &codec) {
    if (!state_.custom_ffmpeg_args.empty()) {
        return L"-c:v " + codec + L" " + WideFromNarrow(state_.custom_ffmpeg_args);
    }

    wchar_t buf[512] = {};
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    // state_.enc_preset (the "Encoder preset" dropdown, same tab)
    std::wstring preset = WideFromNarrow(state_.enc_preset);
    std::wstring nv_preset = WideFromNarrow(state_.nvenc_preset);
    hr_build_codec_args_ex(codec.c_str(), state_.quality, state_.target_fps,
                            (int)si.dwNumberOfProcessors, output_w_, output_h_,
                            buf, 512, preset.c_str(), nv_preset.c_str());
    std::wstring args = buf;
    // Opt-in (AppState::qsv_low_power): fixed-function VDENC encoding for Intel QSV. Only touches
    // the auto-built args - custom_ffmpeg_args (returned above) is used verbatim.
    if (state_.qsv_low_power && codec.find(L"qsv") != std::wstring::npos &&
        args.find(L"-low_power") == std::wstring::npos) {
        args += L" -low_power 1";
        hr::log::info("Recording: Intel QSV low-power (VDENC) encoding requested (-low_power 1).");
    }
    return args;
}

bool RecordingController::WindowTargetDefined() const {
    return state_.capture_mode == CaptureMode::Window &&
           (!state_.capture_window_title.empty() || !state_.capture_window_exe.empty() ||
            !state_.capture_window_class.empty());
}

std::string RecordingController::WindowTargetLabel() const {
    if (!state_.capture_window_title.empty()) return state_.capture_window_title;
    if (!state_.capture_window_exe.empty()) return state_.capture_window_exe;
    return state_.capture_window_class;
}

bool RecordingController::ResolveWindowTarget(HWND &hwnd, RECT &rect) const {
    std::string how;
    const bool ok = HR_ResolveCaptureWindowFromState(state_, hwnd, rect, &how);
    // One line per CHANGE of route (the resolver runs several times a second): "same window handle" ->
    // "matched exe class (search)" -> "not found" tells the whole story of a lost / re-found window.
    const std::string route = ok ? how : std::string("not found");
    if (route != window_route_logged_) {
        window_route_logged_ = route;
        HrWgcLog::Info("Window target '" + WindowTargetLabel() + "': " + route);
    }
    return ok;
}

int RecordingController::WindowSourceMode() const {
    return pipeline_ ? hr_pl_window_mode(pipeline_) : 0;
}

// Resolves the {app} filename-template placeholder - see the header
// comment on the declaration for what this falls back to and why.
std::string RecordingController::ResolveCaptureAppName() const {
    if (state_.capture_mode == CaptureMode::Region) return "Region";
    if (!WindowTargetDefined()) {
        return "Desktop";
    }

    HWND hwnd = nullptr;
    RECT r{};
    if (!ResolveWindowTarget(hwnd, r) || !hwnd) {
        return "Desktop"; // window's gone (closed) - fall back rather than emit "{app}" literally
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return "Desktop";

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return "Desktop";

    char path[MAX_PATH] = {};
    DWORD path_len = MAX_PATH;
    bool ok = QueryFullProcessImageNameA(hProc, 0, path, &path_len) != 0;
    CloseHandle(hProc);
    if (!ok) return "Desktop";

    // path -> just the base name, no directory, no ".exe" - "notepad.exe"
    // at "C:\Windows\notepad.exe" becomes "notepad".
    std::string name = path;
    size_t slash = name.find_last_of("\\/");
    if (slash != std::string::npos) name = name.substr(slash + 1);
    if (name.size() > 4) {
        std::string ext = name.substr(name.size() - 4);
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (ext == ".exe") name = name.substr(0, name.size() - 4);
    }

    // Filenames can't contain \ / : * ? " < > | on Windows - a process
    // name shouldn't ever contain these, but a well-behaved fallback
    // beats a failed hr_ff_start() over one that theoretically could.
    for (char &c : name) {
        if (strchr("\\/:*?\"<>|", c)) c = '_';
    }
    return name.empty() ? "Desktop" : name;
}

std::wstring RecordingController::BuildOutputPath() {
    // Was a 256-byte buffer - a long output folder + template
    // got silently cut off, taking the ".mp4" extension with it.
    char buf[1024] = {};
    std::string app_name = ResolveCaptureAppName();
    // 2.4: the container comes from Settings > Video > Container (mp4 / mkv /
    // both). "both" records to .mkv and remuxes an .mp4 copy at the end.
    hr_filename_from_template_ex(state_.filename_template.c_str(), state_.output_folder.c_str(),
                                  app_name.c_str(), buf, (int)sizeof(buf), state_.active_preset_name.c_str(),
                                  HrVideoFormatExt(state_.video_format));
    std::wstring path = WideFromNarrow(buf);

    // Ffmpeg is always run with -y, so a template that isn't
    // unique per recording (e.g. "{app}_{date}", or two clips in the same
    // minute with "{hh}-{min}") silently overwrote the earlier file.
    const bool both_fmt = state_.video_format == VideoFormat::Both;
    auto taken = [both_fmt](const std::wstring &p) {
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        if (!both_fmt) return false;
        const size_t d = p.find_last_of(L'.');
        if (d == std::wstring::npos) return false;
        return GetFileAttributesW((p.substr(0, d) + L".mp4").c_str()) != INVALID_FILE_ATTRIBUTES;
    };
    if (taken(path)) {
        const size_t dot = path.find_last_of(L'.');
        const size_t sep = path.find_last_of(L"\\/");
        const bool has_ext = dot != std::wstring::npos && (sep == std::wstring::npos || dot > sep);
        const std::wstring stem = has_ext ? path.substr(0, dot) : path;
        const std::wstring ext = has_ext ? path.substr(dot) : std::wstring();
        for (int n = 2; n < 10000; ++n) {
            std::wstring cand = stem + L"_" + std::to_wstring(n) + ext;
            if (!taken(cand)) { path = cand; break; }
        }
    }
    return path;
}

void RecordingController::ScaledPreviewSize(int &out_w, int &out_h) const {
    int pct = state_.preview_quality_pct;
    if (pct < 10) pct = 10;
    if (pct > 100) pct = 100;
    out_w = (state_.preview_width * pct) / 100;
    out_h = (state_.preview_height * pct) / 100;
    if (out_w < 2) out_w = 2;
    if (out_h < 2) out_h = 2;
}

// Settings > Resolution: turns a source size (the full monitor, or the cropped window rect
// in window-capture mode) into the desired *output* size, honoring ResolutionMode::Percent
// (scale_factor, e.g.
void RecordingController::ComputeOutputDims(int src_w, int src_h, int &out_w, int &out_h) const {
    if (state_.resolution_mode == ResolutionMode::Absolute) {
        out_w = state_.resolution_w;
        out_h = state_.resolution_h;
        if (out_w > src_w) out_w = src_w;
        if (out_h > src_h) out_h = src_h;
        if (out_w < 2) out_w = 2;
        if (out_h < 2) out_h = 2;
    } else {
        out_w = (int)(src_w * state_.scale_factor);
        out_h = (int)(src_h * state_.scale_factor);
    }
    if (out_w % 2) out_w--;
    if (out_h % 2) out_h--;
    // Percent mode had no floor (a tiny/zero scale_factor gave a
    // 0x0 output); Absolute mode already clamped to 2.
    if (out_w < 2) out_w = 2;
    if (out_h < 2) out_h = 2;
}

bool RecordingController::CheckCaptureTarget(std::wstring &error_out) const {
    if (WindowTargetDefined()) {
        HWND hwnd = nullptr;
        RECT r{};
        if (!ResolveWindowTarget(hwnd, r)) {
            error_out = L"The window you selected (\"" + WideFromNarrow(WindowTargetLabel()) +
                        L"\") is closed, hidden or minimized, so it can't be recorded.\n\n"
                        L"Restore it, or pick another one in the Layers panel (double-click the first row, "
                        L"\"Capture source...\") - or switch that layer to the full desktop - and start "
                        L"recording again.";
            hr::log::error("Start refused: selected window '" + WindowTargetLabel() +
                         "' not found/minimized - not falling back to full-desktop capture.");
            return false;
        }
        if (!MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
            error_out = L"The window you selected is not on any screen right now, so it can't be recorded.\n\n"
                        L"Move it onto a screen, or pick another one in the Layers panel "
                        L"(\"Capture source...\").";
            hr::log::error("Start refused: selected window '" + WindowTargetLabel() +
                         "' is entirely off-screen - not falling back to full-desktop capture.");
            return false;
        }
    } else if (state_.capture_mode == CaptureMode::Region && state_.region_w > 0 && state_.region_h > 0) {
        RECT r{state_.region_x, state_.region_y,
               state_.region_x + state_.region_w, state_.region_y + state_.region_h};
        if (!MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
            error_out = L"The region you selected is no longer on any screen (a monitor may have been "
                        L"disconnected), so it can't be recorded.\n\nChoose the region again in the Layers panel "
                        L"(\"Capture source...\").";
            hr::log::error("Start refused: selected region is entirely off-screen - not falling back to "
                         "full-desktop capture.");
            return false;
        }
    }
    return true;
}

// Creates the capture pipeline for whatever ResolveCaptureSize() decided: the window source
// (Windows.Graphics.Capture) or the monitor duplication. Records which one it made so a later
// Start() only reuses a pipeline that matches the CURRENT target.
void *RecordingController::CreatePipelineForTarget(intptr_t pipe_fd, int pvw, int pvh) {
    void *pl = nullptr;
    if (use_wgc_ && wgc_hwnd_) {
        pl = hr_pl_create_window(capture_w_, capture_h_, state_.target_fps, pipe_fd, pvw, pvh,
                                 wgc_hwnd_, state_.window_capture_area == "client" ? 1 : 0,
                                 state_.cursor_enabled ? 1 : 0,
                                 state_.window_capture_smart ? 1 : 0, state_.window_capture_fps_cap);
        if (!pl) {
            // Don't keep retrying a source that just failed: from now on this session uses the crop.
            wgc_disabled_ = true;
            hr::log::error("Window capture: couldn't start Windows.Graphics.Capture for this window - "
                         "falling back to the screen crop.");
            if (pipe_fd == 0) {
                // Preview-only pipeline: nothing downstream (ffmpeg) depends on the size yet, so
                // re-resolve the target as a screen crop and build that right away.
                ResolveCaptureSize();
                if (!use_wgc_)
                    pl = hr_pl_create(capture_w_, capture_h_, state_.target_fps, pipe_fd, pvw, pvh, capture_output_idx_);
            }
            // A recording (pipe_fd != 0) can't switch mid-way - ffmpeg was already told the output
            // size - so Start() reports it and the next press of Start uses the crop.
        }
    } else {
        pl = hr_pl_create(capture_w_, capture_h_, state_.target_fps, pipe_fd, pvw, pvh, capture_output_idx_);
    }
    pipeline_wgc_ = (pl != nullptr) && use_wgc_;
    pipeline_wgc_hwnd_ = pipeline_wgc_ ? wgc_hwnd_ : nullptr;
    // A brand-new pipeline starts with the generic thumbnail size; re-apply the pane size the
    // UI last reported so the preview doesn't need a CPU rescale after a pipeline rebuild.
    if (pl && pv_view_w_ >= 64 && pv_view_h_ >= 64) {
        int mw = 0, mh = 0;
        ScaledPreviewSize(mw, mh);
        hr_pl_set_preview_size(pl, std::min(pv_view_w_, mw) & ~1, std::min(pv_view_h_, mh) & ~1);
    }
    return pl;
}

// ---- Pause / Resume of a ddagrab recording --------------------------------------------------------------
void RecordingController::DdagrabPause() {
    // The clocks stop at the click; ffmpeg needs a moment to close its piece.
    const int new_state = hr_ctl_pause_toggle(ctl_);
    state_.paused = (new_state == 2 /* HR_STATE_PAUSED */);
    hr_audio_pause(1);
    ddagrab_gap_ = true;          // BEFORE ffmpeg ends: PollStats must not call that a crash
    const long long fr = ffproc_ ? hr_ff_progress_frames(ffproc_) : -1;
    hr_ff_stop_graceful(ffproc_);   // 'q': the piece gets its index / trailer
    if (hr_ff_wait(ffproc_, 10000) != 0 && hr_ff_is_running(ffproc_)) {
        hr::log::error("Recording: ffmpeg didn't close the piece within 10s of Pause - killing it (this piece may be damaged).");
        hr_ff_kill(ffproc_);
    }
    DestroyOverlayFeed();
    const long long fr_end = ffproc_ ? hr_ff_progress_frames(ffproc_) : -1;
    ddagrab_frame_base_ += (fr_end > fr ? fr_end : (fr > 0 ? fr : 0));
    ddagrab_done_mb_ += ffproc_ ? hr_ff_output_size_mb(ffproc_) : 0.0;
    ddagrab_last_frames_ = -1;
    hr::log::info("Recording paused (ddagrab: piece " + std::to_string(ddagrab_extra_segs_.size() + 1) + " closed)");
}

void RecordingController::DdagrabResume() {
    // Every piece gets the SAME container as the first one: ffmpeg's concat demuxer mis-times a join of mp4 + mkv
    // pieces (checked with ffmpeg 6.1: 9 s of frames came out as 2.98 s), but joins same-container pieces exactly.
    std::wstring seg = current_output_path_;
    std::wstring ext = L".mkv";
    const size_t dot = seg.find_last_of(L'.');
    if (dot != std::wstring::npos && (seg.find_last_of(L"\\/") == std::wstring::npos || dot > seg.find_last_of(L"\\/"))) {
        ext = seg.substr(dot);
        seg.resize(dot);
    }
    seg += L".part" + std::to_wstring(++ddagrab_seg_seq_) + ext;

    if (ddagrab_overlay_ && pipeline_) SyncOverlays();
    bool died = false, capturing = false;
    void *ff = SpawnDdagrabFfmpeg(seg, ddagrab_overlay_, died, capturing);
    if (!ff) {
        hr::log::error("Recording: ffmpeg couldn't be restarted after the Pause - stopping the recording "
                     "with what was captured so far.");
        crash_was_ddagrab_ = false;               // no automatic restart of a recording the user paused
        crash_video_elapsed_sec_ = elapsed_seconds();
        crashed_ = true;                          // the UI stops + finalizes (the closed pieces are joined)
        return;
    }
    ddagrab_extra_segs_.push_back(seg);
    if (ffproc_) hr_ff_destroy(ffproc_);          // the closed piece's handle
    ffproc_ = ff;
    ddagrab_gap_ = false;
    // Video is capturing again: now the clocks and the audio go on, so audio and picture stay together.
    const int new_state = hr_ctl_pause_toggle(ctl_);
    state_.paused = (new_state == 2);
    hr_audio_pause(0);
    last_loud_time_ = std::chrono::steady_clock::now();
    hr::log::info("Recording resumed (ddagrab: piece " + std::to_string(ddagrab_extra_segs_.size() + 1) + " started)");
}

// Joins the first piece (current_output_path_) and the pieces made after Pauses into current_output_path_. Stream copy
// (no re-encode); on any failure everything stays where it is and false is returned.
bool RecordingController::JoinDdagrabSegments() {
    if (ddagrab_extra_segs_.empty()) return true;
    std::wstring stem = current_output_path_;
    std::wstring ext;
    const size_t dot = stem.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > stem.find_last_of(L"\\/")) { ext = stem.substr(dot); stem.resize(dot); }
    const std::wstring list_path   = stem + L".parts.txt";
    const std::wstring joined_path = stem + L".joined" + ext;

    std::string list = "ffconcat version 1.0\n";
    auto add = [&](const std::wstring &p) {
        std::string n = NarrowFromWide(p);
        std::string esc;
        for (char c : n) { if (c == '\'') esc += "'\\''"; else esc += c; }
        list += "file '" + esc + "'\n";
    };
    add(current_output_path_);
    for (const auto &sp : ddagrab_extra_segs_) add(sp);
    bool wrote = false;
    if (FILE *f = _wfopen(list_path.c_str(), L"wb")) {
        wrote = std::fwrite(list.data(), 1, list.size(), f) == list.size();
        if (std::fclose(f) != 0) wrote = false;
    }
    if (!wrote) {
        hr::log::error("Recording: couldn't write the list of recording pieces - they are left next to the output.");
        return false;
    }
    hr::log::info("Recording: joining " + std::to_string(ddagrab_extra_segs_.size() + 1) + " ddagrab pieces (stream copy)...");
    const int rc = hr_concat_segments(ffmpeg_path_.c_str(), list_path.c_str(), joined_path.c_str());
    if (rc == 0 || !hr_path_exists(NarrowFromWide(joined_path).c_str()) ||
        hr_file_size_mb(NarrowFromWide(joined_path).c_str()) <= 0.0f) {
        hr::log::error("Recording: joining the pieces failed - the first piece stays as the output and the other pieces "
                     "(<name>.partN.<ext>) are kept next to it.");
        RemoveFileUtf8(NarrowFromWide(joined_path));
        RemoveFileUtf8(NarrowFromWide(list_path));
        return false;
    }
    if (!MoveFileExW(joined_path.c_str(), current_output_path_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        hr::log::error("Recording: couldn't replace the output with the joined file - it is kept as " +
                     NarrowFromWide(joined_path));
        RemoveFileUtf8(NarrowFromWide(list_path));
        return false;
    }
    RemoveFileUtf8(NarrowFromWide(list_path));
    for (const auto &sp : ddagrab_extra_segs_) RemoveFileUtf8(NarrowFromWide(sp));
    ddagrab_extra_segs_.clear();
    return true;
}

void RecordingController::TogglePause() {
    if (!state_.recording) return;
    if (ddagrab_active_) {
        // ffmpeg owns the capture in this mode and cannot be paused (pausing only the audio would desynchronize
        // the recording). Pause closes the current ffmpeg piece, Resume starts the next one, Stop joins them.
        if (!state_.ddagrab_pause) {
            if (!ddagrab_pause_warned_) {
                ddagrab_pause_warned_ = true;
                hr::log::warn("Pause is switched off for full-GPU (ddagrab) recordings (ddagrab_pause=0) -- "
                            "turn off \"Full-GPU capture via ffmpeg ddagrab\" in Settings > Video "
                            "to be able to pause.");
            }
            return;
        }
        if (finalizing_ || !ffproc_) return;
        if (!state_.paused) DdagrabPause(); else DdagrabResume();
        return;
    }
    int new_state = hr_ctl_pause_toggle(ctl_);
    state_.paused = (new_state == 2 /* HR_STATE_PAUSED */);
    if (pipeline_) hr_pl_pause(pipeline_, state_.paused ? 1 : 0);
    // Audio was never paused (hr_audio_pause() was declared but not called anywhere), so it
    // kept recording while the video timeline stood still and everything after a pause was out
    // of sync by the pause length.
    hr_audio_pause(state_.paused ? 1 : 0);
    // Resuming counts as "just heard something" - otherwise the silence that
    // built up while paused made auto-pause fire again immediately.
    if (!state_.paused) {
        last_loud_time_ = std::chrono::steady_clock::now();
        // Same for the still-screen timer: it counts from the moment the recording goes on again.
        idle_det_.Reset(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    hr::log::info(state_.paused ? "Recording paused" : "Recording resumed");
}

void RecordingController::PollStats() {
    if (!state_.recording) return;
    if (mfenc_ && !finalizing_ && hr_mf_failed(mfenc_)) {
        char err[256] = {};
        hr_mf_last_error(mfenc_, err, (int)sizeof(err));
        hr::log::error(std::string("Recording: the in-process (Media Foundation) encoder stopped mid-recording: ") +
                     (err[0] ? err : "unknown error") + " - flagging this as a crash so the UI can stop and "
                     "finalize what was captured.");
        mf_blocked_ = true;   // the next recording uses ffmpeg
        crash_was_ddagrab_ = false;
        crash_video_elapsed_sec_ = elapsed_seconds();
        crashed_ = true;
        return;
    }
    if (ffproc_ && !finalizing_ && !ddagrab_gap_ && !hr_ff_is_running(ffproc_)) {
        hr::log::error("Recording: the ffmpeg process ended unexpectedly mid-recording "
                     "(crashed, was closed externally, or hit a fatal error) - flagging "
                     "this as a crash so the UI can stop and finalize what was captured.");
        crash_was_ddagrab_ = ddagrab_active_;
        crash_video_elapsed_sec_ = elapsed_seconds();   // so the finalize step doesn't "stretch" a short video
        LogFfmpegDeathDetails(ffproc_, ddagrab_active_
            ? "Recording: the full-GPU (ddagrab) ffmpeg died mid-recording"
            : "Recording: the ffmpeg encoder died mid-recording");
        if (ddagrab_active_) {
            // ddagrab can't follow a display mode change (a game switching to its own fullscreen
            // resolution, alt-tab out of it, ...). Don't use it again this session: the UI restarts
            // the recording right away and the normal pipeline stretches frames to a fixed size.
            ddagrab_blocked_ = true;
            hr::log::warn("Recording: full-GPU (ddagrab) capture is switched off for the rest of this "
                        "session - the next recording uses the normal capture pipeline.");
        }
        crashed_ = true;
        return;
    }

    long long frames = 0, drops = 0;
    double fps = 0.0;
    if (ddagrab_active_) {
        // ffmpeg captures by itself: HomRec's pipeline sees no frames, so the number comes from
        // ffmpeg's own -progress file (frames encoded per second, over >= 1 s windows).
        const long long fr = ffproc_ ? hr_ff_progress_frames(ffproc_) : -1;
        if (fr >= 0) {
            const auto now = std::chrono::steady_clock::now();
            if (ddagrab_last_frames_ < 0) {
                ddagrab_last_frames_ = fr;
                ddagrab_last_frames_t_ = now;
            } else {
                const double dt = std::chrono::duration<double>(now - ddagrab_last_frames_t_).count();
                if (dt >= 1.0) {
                    current_fps_ = (double)(fr - ddagrab_last_frames_) / dt;
                    ddagrab_last_frames_ = fr;
                    ddagrab_last_frames_t_ = now;
                }
            }
            state_.frame_count = (long)(ddagrab_frame_base_ + fr);
        }
        if (ovfeed_) hr_ovf_set_current_fps(ovfeed_, current_fps_);   // for text overlays that show the FPS
        // The overlay feeder ended while ffmpeg still runs (nothing breaks - ffmpeg holds the last overlay
        // picture - but the overlays stop updating). Say so once.
        if (ovfeed_ && !ddagrab_gap_ && hr_ovf_state(ovfeed_) < 0 && hr_ff_is_running(ffproc_)) {
            hr::log::warn("Recording: the ddagrab overlay feed stopped - overlays keep showing their last picture.");
            DestroyOverlayFeed();
        }
    } else {
        if (pipeline_) hr_pl_stats(pipeline_, &frames, &drops, &fps);
        state_.frame_count = (long)frames;
        current_fps_ = fps;
    }

    // Overload warning: a few consecutive ticks of new drops while actually recording (not
    // paused) means the capture/encode pipeline can't keep up in real time, as opposed to one
    // stray drop under a momentary hiccup.
    long long drops_delta = drops - last_drops_seen_;
    last_drops_seen_ = drops;
    const bool in_warmup = elapsed_seconds() < 4.0;
    if (!state_.paused && !in_warmup && drops_delta > 0) {
        if (overload_streak_ < 3) ++overload_streak_;
    } else {
        overload_streak_ = 0;
    }
    bool now_overloaded = overload_streak_ >= 3;
    if (now_overloaded != overloaded_) {
        overloaded_ = now_overloaded;
        if (overloaded_) {
            hr::log::warn("Recording overloaded: dropping frames -- system can't keep up "
                        "with capture/encode in real time.");
        }
    }

    double size_mb = mfenc_ ? hr_mf_output_size_mb(mfenc_) : (ffproc_ ? hr_ff_output_size_mb(ffproc_) : 0.0);
    if (ddagrab_active_) size_mb += ddagrab_done_mb_;      // + the pieces closed by Pause
    hr_ctl_update_stats(ctl_, (long long)(size_mb * 1024.0 * 1024.0));

    hr_audio_get_levels(&mic_level_, &sys_level_);

    // Drain buffered mic/system PCM to the incremental WAV streams so RAM
    // use stays flat for the whole recording (see audio.cpp
    // hr_audio_flush_buffered()). Cheap no-op when no stream is open.
    if (!finalizing_) hr_audio_flush_buffered();

    // Auto-pause/resume on mic silence (todo2.3.md section 3).
    if (state_.auto_pause_on_silence && !mic_muted_) {
        double threshold_rms = 32768.0 * std::pow(10.0, state_.silence_threshold_db / 20.0);
        int threshold_level = (int)(threshold_rms / 150.0);
        auto now = std::chrono::steady_clock::now();
        if (mic_level_ >= threshold_level) {
            last_loud_time_ = now;
            if (auto_paused_by_silence_ && state_.paused) {
                TogglePause();
                auto_paused_by_silence_ = false;
                hr::log::info("Recording: mic is active again - auto-resumed.");
            }
        } else if (!state_.paused) {
            double quiet_for = std::chrono::duration<double>(now - last_loud_time_).count();
            if (quiet_for >= (double)state_.silence_duration_sec) {
                TogglePause();
                auto_paused_by_silence_ = true;
                hr::log::info("Recording: mic has been silent for " +
                            std::to_string(state_.silence_duration_sec) + "s - auto-paused.");
            }
        }
    }

    // Auto-pause while the screen is still (off by default: with the option off this is one bool test).
    if (!finalizing_) PollIdle();
}

// Seconds on a clock that never goes backwards - the idle detector's time base.
static double HrIdleNowSec() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::string HrIdleFmt(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return buf;
}

void RecordingController::StopIdleProbe(bool resume_if_paused) {
    if (idle_probe_) {
        hr_dx_activity_stop(idle_probe_);
        idle_probe_ = nullptr;
    }
    // Switching the option off while we hold the recording paused must not leave it paused for good.
    if (resume_if_paused && auto_paused_by_idle_ && state_.paused) {
        TogglePause();
        hr::log::info("Recording: auto-pause on idle was switched off - recording continues.");
    }
    auto_paused_by_idle_ = false;
}

// "Record only when something happens": called from PollStats (every 500 ms) while a recording runs. Pauses the
// recording after the screen has been still for idle_duration_sec and continues it as soon as the picture
// changes. Whenever the screen signal is missing the recording simply goes on (see core/idle_detect.h).
void RecordingController::PollIdle() {
    if (!state_.auto_pause_on_idle) {
        // The normal case. Nothing runs; only clean up if the option was switched off during a recording.
        if (idle_probe_ || auto_paused_by_idle_) StopIdleProbe(/*resume_if_paused=*/true);
        idle_start_tried_ = false;
        idle_live_logged_ = false;
        return;
    }

    if (!idle_probe_) {
        if (idle_start_tried_) return;                 // already attempted for this recording
        idle_start_tried_ = true;
        if (ddagrab_active_) {
            hr::log::info("Recording: auto-pause on idle needs the normal capture pipeline; this recording uses full-GPU "
                        "(ddagrab) capture, so it applies from the next recording.");
            return;
        }
        if (use_wgc_) {
            hr::log::info("Recording: auto-pause on idle is not available for window capture through Windows.Graphics."
                        "Capture - the recording is not paused automatically.");
            return;
        }
        idle_probe_ = hr_dx_activity_start(0, capture_output_idx_);
        if (!idle_probe_) {
            hr::log::warn("Recording: auto-pause on idle could not start its screen probe - the recording is not "
                        "paused automatically.");
            return;
        }
        HrIdle::Config c0;
        c0.threshold_pct = state_.idle_threshold_pct;
        c0.idle_sec = (double)state_.idle_duration_sec;
        idle_det_.SetConfig(c0);
        idle_det_.Reset(HrIdleNowSec());
        // The first status line (rate, or why there is no signal) comes 3 s after the start, then once a minute.
        // It used to fire on the very first tick, before the probe had opened its duplication.
        idle_last_log_sec_ = HrIdleNowSec() - 57.0;
        hr::log::info("Recording: auto-pause on idle is on - pauses after " + std::to_string((int)idle_det_.config().idle_sec) +
                    " s without screen changes (counts as activity: more than " +
                    HrIdleFmt(idle_det_.config().threshold_pct) + " % of the recorded area changing per second).");
        return;     // the probe needs a moment to deliver its first reading
    }

    // Settings can change during a recording (console, Settings dialog): follow them.
    HrIdle::Config c;
    c.threshold_pct = state_.idle_threshold_pct;
    c.idle_sec = (double)state_.idle_duration_sec;
    idle_det_.SetConfig(c);

    // Window / region capture: only the recorded part of the monitor counts. crop_w_ == 0 = the whole monitor.
    hr_dx_activity_set_rect(idle_probe_, crop_x_, crop_y_, crop_w_, crop_h_);

    unsigned long long changed = 0, area = 0;
    const bool live = hr_dx_activity_read(idle_probe_, &changed, &area) != 0;
    const double now = HrIdleNowSec();

    // Once per recording: which adapter / output the probe ended up on (on a PC with two GPUs it can differ from
    // the one the capture was first asked for).
    if (live && !idle_live_logged_) {
        idle_live_logged_ = true;
        char dbuf[320] = {0};
        hr_dx_activity_diag(idle_probe_, dbuf, (int)sizeof(dbuf));
        hr::log::info(std::string("Recording: auto-pause on idle - the screen probe is running") +
                    (dbuf[0] ? std::string(" (") + dbuf + ")" : std::string()) + ".");
    }

    // The user resumed by hand while we had paused: that pause is over, start counting from now.
    if (auto_paused_by_idle_ && !state_.paused) {
        auto_paused_by_idle_ = false;
        idle_det_.Reset(now);
    }
    // A pause the user made by hand stays as it is; the still-screen timer restarts when they resume (TogglePause).
    if (state_.paused && !auto_paused_by_idle_) return;

    const bool paused_by_us = auto_paused_by_idle_ && state_.paused;
    const HrIdle::Action act = idle_det_.Update(now, changed, area, live, paused_by_us);
    const double rate = idle_det_.rate_pct();      // read now: TogglePause() restarts the detector
    switch (act) {
        case HrIdle::Action::Pause:
            if (!state_.paused) {
                TogglePause();
                if (state_.paused) {
                    auto_paused_by_idle_ = true;
                    hr::log::info("Recording: the screen has been still for " + std::to_string((int)idle_det_.config().idle_sec) +
                                " s (" + HrIdleFmt(rate) + " % of the area changing per second, limit " +
                                HrIdleFmt(idle_det_.config().threshold_pct) + " %) - auto-paused.");
                }
            }
            break;
        case HrIdle::Action::Resume:
            if (auto_paused_by_idle_ && state_.paused) {
                TogglePause();
                if (live)
                    hr::log::info("Recording: the screen is changing again (" + HrIdleFmt(rate) +
                                " % of the area per second) - auto-resumed.");
                else
                    hr::log::warn("Recording: auto-pause on idle lost its screen signal (display mode change, secure "
                                "desktop, GPU reset) - recording continues; it pauses again once the signal is back "
                                "and the screen is still.");
            }
            auto_paused_by_idle_ = false;
            break;
        case HrIdle::Action::None:
            // Why it is NOT pausing: one line a minute with the measured rate (the log was silent before).
            if (!state_.paused && now - idle_last_log_sec_ >= 60.0) {
                idle_last_log_sec_ = now;
                if (live && idle_det_.rate_known() && rate >= idle_det_.config().threshold_pct)
                    hr::log::info("Recording: auto-pause on idle - the screen is active: " + HrIdleFmt(rate) +
                                " % of the area changing per second (limit " + HrIdleFmt(idle_det_.config().threshold_pct) + " %).");
                else if (!live) {
                    char dbuf[320] = {0};
                    hr_dx_activity_diag(idle_probe_, dbuf, (int)sizeof(dbuf));
                    hr::log::info(std::string("Recording: auto-pause on idle - no screen signal from the probe, so it does not pause") +
                                (dbuf[0] ? std::string(" (") + dbuf + ")" : std::string()) + ".");
                }
            }
            break;
    }
}

bool RecordingController::StartQuickTest(const std::string &codec_in, const std::string &preset,
                                          int duration_sec, std::wstring &error_out) {
    if (state_.recording) {
        error_out = L"Can't run a test while a recording is already in progress.";
        return false;
    }
    if (qt_running_) {
        error_out = L"A test is already running.";
        return false;
    }
    if (!ffmpeg_found_) {
        error_out = kFfmpegMissingMsg;
        return false;
    }

    void *di = hr_di_create();
    hr_di_refresh(di);
    int mx = 0, my = 0, mw = 1920, mh = 1080;
    float dpi = 96.0f;
    int idx = state_.monitor_id > 0 ? state_.monitor_id - 1 : 0;
    if (!hr_di_get(di, idx, &mx, &my, &mw, &mh, &dpi)) {
        idx = 0;
        hr_di_primary(di, &mx, &my, &mw, &mh, &dpi);
    }
    hr_di_destroy(di);
    // `idx` indexes the monitor LIST, but hr_pl_create() wants the
    // DXGI output index; the two only agree by luck. Match by desktop coordinates
    // like ResolveCaptureSize() does, otherwise the test records another monitor.
    {
        const int dx_count = hr_dx_output_count(0);
        for (int i = 0; i < dx_count; ++i) {
            int ox = 0, oy = 0, ow = 0, oh = 0;
            if (!hr_dx_output_desc(0, i, &ox, &oy, &ow, &oh, nullptr, 0)) continue;
            if (ox == mx && oy == my && ow == mw && oh == mh) { idx = i; break; }
        }
    }
    if (mw <= 0 || mh <= 0) { mw = 1920; mh = 1080; }
    if (mw % 2) mw--;
    if (mh % 2) mh--;
    qt_w_ = mw;
    qt_h_ = mh;

    // DXGI Desktop Duplication only allows one active duplication handle per monitor at a time
    // - if the live preview is currently capturing this same monitor, creating a second
    // pipeline for the test would just fail.
    qt_preview_was_torn_down_ = (pipeline_ != nullptr);
    TeardownPreview();
    JoinPendingPreviewTeardown();

    wchar_t tmp_dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp_dir);
    qt_output_path_ = std::wstring(tmp_dir) + L"homrec_test_" +
                       std::to_wstring(GetTickCount()) + L".mp4";

    std::wstring codec = WideFromNarrow(codec_in);
    qt_encoder_used_ = NarrowFromWide(codec);
    bool codec_is_hw = (codec != L"libx264" && codec != L"libx265");

    std::wstring codec_args;
    if (!state_.custom_ffmpeg_args.empty()) {
        codec_args = L"-c:v " + codec + L" " + WideFromNarrow(state_.custom_ffmpeg_args);
    } else {
        wchar_t buf[512] = {};
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        std::wstring wpreset = WideFromNarrow(preset);
        std::wstring w_nv_preset = WideFromNarrow(state_.nvenc_preset);
        hr_build_codec_args_ex(codec.c_str(), state_.quality, state_.target_fps,
                                (int)si.dwNumberOfProcessors, mw, mh,
                                buf, 512, wpreset.c_str(), w_nv_preset.c_str());
        codec_args = buf;
    }

    qt_ffproc_ = hr_ff_create();
    hr_ff_set_ffmpeg_path(qt_ffproc_, NarrowFromWide(ffmpeg_path_).c_str());
    hr_ff_set_output_path(qt_ffproc_, NarrowFromWide(qt_output_path_).c_str());
    hr_ff_set_codec_args(qt_ffproc_, NarrowFromWide(codec_args).c_str());
    hr_ff_set_video_params(qt_ffproc_, mw, mh, state_.target_fps);
    hr_ff_set_output_size(qt_ffproc_, mw, mh);
    hr_ff_set_pipe_input(qt_ffproc_, 1);
    if (hr_ff_start(qt_ffproc_) != 0) {
        error_out = L"Failed to start the ffmpeg process for the test.";
        hr::log::error("Quick test: ffmpeg process didn't start");
        hr_ff_destroy(qt_ffproc_);
        qt_ffproc_ = nullptr;
        if (qt_preview_was_torn_down_) EnsurePreview();
        return false;
    }

    intptr_t ff_stdin = hr_ff_get_stdin_handle(qt_ffproc_);
    if (ff_stdin == 0) {
        error_out = L"Failed to start the ffmpeg process for the test.";
        hr::log::error("Quick test: ffmpeg stdin pipe handle unavailable");
        hr_ff_kill(qt_ffproc_);
        hr_ff_destroy(qt_ffproc_);
        qt_ffproc_ = nullptr;
        if (qt_preview_was_torn_down_) EnsurePreview();
        return false;
    }

    qt_pipeline_ = hr_pl_create(mw, mh, state_.target_fps, ff_stdin, 0, 0, idx);
    if (!qt_pipeline_ || !hr_pl_start(qt_pipeline_)) {
        error_out = L"Failed to start the capture pipeline for the test.";
        hr::log::error("Quick test: capture pipeline didn't start");
        hr_ff_kill(qt_ffproc_);
        hr_ff_destroy(qt_ffproc_);
        qt_ffproc_ = nullptr;
        if (qt_pipeline_) { hr_pl_destroy(qt_pipeline_); qt_pipeline_ = nullptr; }
        if (qt_preview_was_torn_down_) EnsurePreview();
        return false;
    }
    hr_pl_set_output_pixfmt(qt_pipeline_, codec_is_hw ? 1 : 0);
    hr_pl_set_timestamped_pipe(qt_pipeline_, 0);   // benchmark: must measure real, unskipped frames
    hr_pl_set_recording(qt_pipeline_, /*active=*/1, ff_stdin);

    qt_fps_sum_ = 0.0;
    qt_fps_samples_ = 0;
    qt_last_drops_ = 0;
    qt_overload_streak_ = 0;
    qt_overloaded_ = false;
    qt_frames_ = 0;
    qt_drops_ = 0;
    if (duration_sec < 1) duration_sec = 1;
    qt_end_time_ = std::chrono::steady_clock::now() + std::chrono::seconds(duration_sec);
    qt_running_ = true;
    hr::log::info("Quick test: recording " + std::to_string(duration_sec) + "s at " +
                std::to_string(mw) + "x" + std::to_string(mh) + " with " +
                NarrowFromWide(codec));
    return true;
}

bool RecordingController::PollQuickTest() {
    if (!qt_running_) return false;

    long long frames = 0, drops = 0;
    double fps = 0.0;
    if (qt_pipeline_) hr_pl_stats(qt_pipeline_, &frames, &drops, &fps);
    qt_frames_ = frames;
    qt_drops_ = drops;
    if (fps > 0.0) { qt_fps_sum_ += fps; ++qt_fps_samples_; }

    long long delta = drops - qt_last_drops_;
    qt_last_drops_ = drops;
    if (delta > 0) {
        if (qt_overload_streak_ < 3) ++qt_overload_streak_;
    } else {
        qt_overload_streak_ = 0;
    }
    if (qt_overload_streak_ >= 3) qt_overloaded_ = true;

    if (std::chrono::steady_clock::now() >= qt_end_time_) {
        qt_running_ = false;
        return false;
    }
    return true;
}

RecordingController::QuickTestResult RecordingController::FinishQuickTest() {
    QuickTestResult result;
    result.width = qt_w_;
    result.height = qt_h_;
    result.frames = qt_frames_;
    result.drops = qt_drops_;
    result.avg_fps = qt_fps_samples_ > 0 ? qt_fps_sum_ / qt_fps_samples_ : 0.0;
    result.encoder_used = qt_encoder_used_;

    // qt_overloaded_ (PollQuickTest) only fires on a *sustained* rise -- three consecutive
    // 200ms polls where the drop count went up.
    const bool ratio_bad = result.frames > 0 &&
        (double)result.drops / (double)result.frames > 0.15;
    result.overloaded = qt_overloaded_ || ratio_bad;

    if (qt_pipeline_) {
        hr_pl_stop(qt_pipeline_);
        hr_pl_destroy(qt_pipeline_);
        qt_pipeline_ = nullptr;
    }
    if (qt_ffproc_) {
        // Same generous wait Stop()'s finalize tail gives a real recording (see
        // StopFinalizeTail()'s comment) would be overkill for a few seconds of test footage that's
        // about to be deleted anyway - a shorter budget before force-stopping is fine here.
        hr_ff_stop_graceful(qt_ffproc_);
        if (hr_ff_wait(qt_ffproc_, 5000) != 0) {
            hr::log::warn("Quick test: ffmpeg didn't finish on its own after 5s - stopping it.");
        }
        hr_ff_destroy(qt_ffproc_);
        qt_ffproc_ = nullptr;
    }
    // Disposable by design - it was never meant to be kept, regardless
    // of whether it finalized cleanly.
    if (!qt_output_path_.empty()) {
        DeleteFileW(qt_output_path_.c_str());
        qt_output_path_.clear();
    }
    qt_running_ = false;

    if (qt_preview_was_torn_down_) {
        qt_preview_was_torn_down_ = false;
        EnsurePreview();
    }
    return result;
}

double RecordingController::preview_pipeline_fps() const {
    if (!pipeline_) return 0.0;
    long long frames = 0, drops = 0;
    double fps = 0.0;
    hr_pl_stats(pipeline_, &frames, &drops, &fps);
    return fps;
}

double RecordingController::elapsed_seconds() const {
    return hr_ctl_get_elapsed_sec(ctl_);
}

std::wstring RecordingController::elapsed_formatted() const {
    char buf[16] = {};
    hr_ctl_format_elapsed(ctl_, buf, 16);
    return WideFromNarrow(buf);
}

double RecordingController::output_size_mb() const {
    if (mfenc_) return hr_mf_output_size_mb(mfenc_);
    return (ffproc_ ? hr_ff_output_size_mb(ffproc_) : 0.0) + (ddagrab_active_ ? ddagrab_done_mb_ : 0.0);
}

std::wstring RecordingController::last_duration_formatted() const {
    int total = (int)last_duration_sec_;
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    wchar_t buf[16];
    swprintf(buf, 16, L"%02d:%02d:%02d", h, m, s);
    return std::wstring(buf);
}

int RecordingController::frame_count() const {
    return hr_ctl_get_frame_count(ctl_);
}
