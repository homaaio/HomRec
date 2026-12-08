// rc_replay.cpp - RecordingController: Instant Replay (RAM encoder, SaveReplay).
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

// The RAM buffer is MPEG-TS, which only carries H.264 / HEVC (and MPEG-2 / 4) here.
static bool ReplayRamCodecOk(const std::wstring &codec) {
    std::wstring lc = codec;
    std::transform(lc.begin(), lc.end(), lc.begin(), ::towlower);
    return lc.find(L"264") != std::wstring::npos || lc.find(L"hevc") != std::wstring::npos ||
           lc.find(L"265") != std::wstring::npos;
}

bool RecordingController::StartInstantReplayEncoder(std::wstring &error_out) {
    int buf_sec = state_.replay_buffer_sec > 0 ? state_.replay_buffer_sec : 30;
    replay_applied_buffer_sec_ = buf_sec;
    int wrap = (buf_sec + kReplaySegmentSec - 1) / kReplaySegmentSec + 1;
    if (wrap > 720) wrap = 720;
    if (wrap < 2) wrap = 2;

    std::wstring codec = WideFromNarrow(state_.video_codec);
    std::wstring codec_args = BuildCodecArgs(codec);
    bool codec_is_hw = (codec != L"libx264" && codec != L"libx265");
    const int fps = state_.target_fps > 0 ? state_.target_fps : 30;

    // RAM buffer when it is on, short enough and the codec fits into MPEG-TS; any failure to start it
    // falls through to the segment files below (the old behaviour).
    const bool ram_wanted = state_.replay_in_ram && buf_sec <= kReplayRamMaxSec && ReplayRamCodecOk(codec);

    // Starts the replay ffmpeg (RAM variant or segment-file variant) and checks its stdin pipe. On failure
    // nothing is left behind and `why` says what happened.
    auto launch = [&](bool ram, std::wstring &why) -> bool {
        replay_ff_ = hr_ff_create();
        hr_ff_set_ffmpeg_path(replay_ff_, NarrowFromWide(ffmpeg_path_).c_str());
        hr_ff_set_codec_args(replay_ff_, NarrowFromWide(codec_args).c_str());
        hr_ff_set_video_params(replay_ff_, output_w_, output_h_, state_.target_fps);
        hr_ff_set_output_size(replay_ff_, output_w_, output_h_);
        hr_ff_set_pipe_input(replay_ff_, HrPipeInputMode(state_));
        if (ram) {
            // MPEG-TS on stdout. -g = one GOP per second, so the window can be trimmed in 1 s steps (this overrides a
            // longer -g from the codec args for the replay encoder only); PAT/PMT at every key picture keeps every cut
            // chunk self-contained.
            hr_ff_set_output_path(replay_ff_, "pipe:1");
            hr_ff_set_capture_stdout(replay_ff_, 1);
            hr_ff_set_extra_output_args(replay_ff_, ("-g " + std::to_string(fps) +
                " -f mpegts -muxdelay 0 -muxpreload 0 -flush_packets 1 -mpegts_flags +pat_pmt_at_frames").c_str());
        } else {
            wchar_t tmp[MAX_PATH];
            GetTempPathW(MAX_PATH, tmp);
            std::wstring base_dir = std::wstring(tmp) + L"HomRec_replay\\";
            CreateDirectoryW(base_dir.c_str(), nullptr); // fine if it already exists
            replay_dir_ = base_dir + std::to_wstring(++replay_run_seq_) + L"\\";
            CreateDirectoryW(replay_dir_.c_str(), nullptr);
            hr_ff_set_output_path(replay_ff_, NarrowFromWide(replay_dir_ + L"seg_%03d.mp4").c_str());
            std::string seg_args = "-f segment -segment_time " + std::to_string(kReplaySegmentSec) +
                                    " -segment_wrap " + std::to_string(wrap) + " -reset_timestamps 1";
            hr_ff_set_extra_output_args(replay_ff_, seg_args.c_str());
        }

        if (hr_ff_start(replay_ff_) != 0) {
            why = L"Failed to start the Instant Replay encoder.";
            hr::log::error(ram ? "Instant Replay: ffmpeg (RAM buffer) process didn't start"
                             : "Instant Replay: ffmpeg segment-writer process didn't start");
            hr_ff_destroy(replay_ff_);
            replay_ff_ = nullptr;
            return false;
        }
        intptr_t stdin_h = hr_ff_get_stdin_handle(replay_ff_);
        if (stdin_h == 0) {
            why = L"Failed to start the Instant Replay encoder.";
            hr::log::error("Instant Replay: ffmpeg stdin pipe handle unavailable");
            hr_ff_kill(replay_ff_);
            hr_ff_destroy(replay_ff_);
            replay_ff_ = nullptr;
            return false;
        }
        if (ram) {
            size_t cap = (size_t)(state_.replay_ram_mb < 64 ? 64 : (state_.replay_ram_mb > 16384 ? 16384 : state_.replay_ram_mb)) << 20;
            replay_ram_ = std::make_shared<ReplayRam>(replay_ff_, (double)buf_sec, cap);
            replay_ram_->start();
        }
        hr_pl_set_output_pixfmt(pipeline_, codec_is_hw ? 1 : 0);
        hr_pl_set_timestamped_pipe(pipeline_, HrPipeInputMode(state_) == 2 ? state_.target_fps : 0);
        hr_pl_set_recording(pipeline_, /*active=*/1, stdin_h);
        return true;
    };

    bool started = false;
    replay_ram_.reset();
    if (ram_wanted) {
        std::wstring why;
        started = launch(true, why);
        if (started)
            hr::log::info("Instant Replay: buffer is kept in RAM (MPEG-TS, up to " + std::to_string(state_.replay_ram_mb) + " MB) - no temp files.");
        else
            hr::log::warn("Instant Replay: the RAM buffer could not start - using segment files in %TEMP% instead.");
    } else if (state_.replay_in_ram) {
        hr::log::info(std::string("Instant Replay: RAM buffer not used (") +
                    (buf_sec > kReplayRamMaxSec ? "buffer longer than 300 s" : "codec is not H.264 / HEVC") +
                    ") - segment files in %TEMP%.");
    }
    if (!started && !launch(false, error_out)) return false;

    if (state_.audio_out_channels > 0 && !state_.recording) {
        hr_audio_set_max_buffer_sec(wrap * kReplaySegmentSec);
        hr_audio_reset_buffers(nullptr, nullptr);
        hr_audio_set_volumes(mic_vol_, sys_vol_, mic_muted_ ? 1 : 0, sys_muted_ ? 1 : 0);
    }
    return true;
}

// Stops+destroys replay_ff_ (waiting briefly so its last, currently-open segment gets
// finalized rather than left mid-write) without touching pipeline_ itself - callers decide
// what the pipeline's recording pipe should point at next.
void RecordingController::StopInstantReplayEncoder() {
    if (!replay_ff_) return;
    hr_pl_end_recording_segment(pipeline_, 3000);
    hr_ff_stop_graceful(replay_ff_);
    if (hr_ff_wait(replay_ff_, 3000) != 0 && hr_ff_is_running(replay_ff_)) {
        hr::log::warn("Instant Replay: segment writer didn't finish gracefully in time - killing it.");
        hr_ff_kill(replay_ff_);
    }
    // The process is gone, so its stdout is at end-of-file and the reader ends; it must be joined before the
    // ffmpeg object (which owns the pipe handle) is destroyed. The buffered replay is discarded with it.
    if (replay_ram_) { replay_ram_->join(); replay_ram_.reset(); }
    hr_ff_destroy(replay_ff_);
    replay_ff_ = nullptr;
}

void RecordingController::StopInstantReplayEncoderAsync() {
    if (!replay_ff_) return;
    void *h = replay_ff_;
    replay_ff_ = nullptr;
    std::shared_ptr<ReplayRam> ram = std::move(replay_ram_);   // the stop thread joins its reader
    replay_ram_.reset();
    void *pl = pipeline_;
    // See JoinPendingInstantReplayStop()'s comment (recording_controller.h)
    JoinPendingInstantReplayStop();
    hr_pl_end_recording_segment(pl, 1500);
    instant_replay_stop_thread_ = std::thread([h, ram]() {
        // (std::terminate() crash a moment after "Instant Replay:
        // segment writer didn't finish gracefully in time - killing it"):
        try {
            hr_ff_stop_graceful(h);
            if (hr_ff_wait(h, 3000) != 0 && hr_ff_is_running(h)) {
                hr::log::warn("Instant Replay: segment writer didn't finish gracefully in time - killing it.");
                hr_ff_kill(h);
            }
            if (ram) ram->join();      // before the ffmpeg object (= the pipe handle) goes away
            hr_ff_destroy(h);
        } catch (const std::exception &e) {
            hr::log::error(std::string("Instant Replay: stopping the segment writer threw (") +
                         e.what() + ") -- this pipeline is stopping instead of crashing the app.");
        } catch (...) {
            hr::log::error("Instant Replay: stopping the segment writer threw an unknown exception "
                         "-- this pipeline is stopping instead of crashing the app.");
        }
    });
}

bool RecordingController::EnableInstantReplay(std::wstring &error_out) {
    instant_replay_enabled_ = true;
    if (instant_replay_active_) {
        // Changing the buffer length while Instant Replay was already
        // running was ignored (the ring size is fixed when the encoder starts).
        const int want_sec = state_.replay_buffer_sec > 0 ? state_.replay_buffer_sec : 30;
        if (want_sec == replay_applied_buffer_sec_ || state_.recording) return true; // already running
        hr::log::info("Instant Replay: buffer length changed - restarting the buffer.");
        DisableInstantReplay();
        instant_replay_enabled_ = true;
    }
    if (state_.recording) return true;       // Stop() will start it once the manual recording ends

    if (!ffmpeg_found_) {
        error_out = kFfmpegMissingMsg;
        return false;
    }
    if (!CheckCaptureTarget(error_out)) return false;

    int prev_w = capture_w_, prev_h = capture_h_;
    ResolveCaptureSize();

    if (!pipeline_ || capture_w_ != prev_w || capture_h_ != prev_h ||
        pipeline_output_idx_ != capture_output_idx_ || !PipelineMatchesTarget()) {
        JoinPendingInstantReplayStop();
        if (pipeline_) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
        JoinPendingPreviewTeardown();
        int pvw = 0, pvh = 0;
        ScaledPreviewSize(pvw, pvh);
        pipeline_ = CreatePipelineForTarget(/*pipe_fd=*/0, pvw, pvh);
        pipeline_output_idx_ = capture_output_idx_;
        last_overlays_sent_valid_ = false;
        if (pipeline_) {
            hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
            hr_pl_set_output_size(pipeline_, output_w_, output_h_);
            if (!hr_pl_start(pipeline_)) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
        }
    }
    if (!pipeline_) {
        error_out = L"Failed to start the capture pipeline.";
        return false;
    }
    // The branch above only configures a pipeline it (re)creates.
    hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
    hr_pl_set_output_size(pipeline_, output_w_, output_h_);
    hr_pl_set_preview_fps(pipeline_, state_.preview_fps);
    hr_pl_set_preview_low(pipeline_, preview_low_ ? 1 : 0);
    hr_pl_set_preview_needed(pipeline_, PreviewNeededFlag());

    if (!StartInstantReplayEncoder(error_out)) return false;
    instant_replay_active_ = true;
    hr::log::info("Instant Replay: buffering started (" + std::to_string(state_.replay_buffer_sec) + "s buffer).");
    return true;
}

void RecordingController::DisableInstantReplay() {
    instant_replay_enabled_ = false;
    if (!instant_replay_active_) return;
    StopInstantReplayEncoder();
    // See DeleteReplayDir()'s comment - the feature is fully off now, so
    // this run's segment folder is dead weight, not a buffer anyone will
    // read from again.
    DeleteReplayDir(replay_dir_);
    instant_replay_active_ = false;
    if (pipeline_ && !state_.recording) {
        // See JoinPendingInstantReplayStop()'s comment - belt-and-suspenders
        // in case an earlier pause/resume cycle's async stop thread hasn't
        // actually finished (and been joined) yet.
        JoinPendingInstantReplayStop();
        if (state_.disable_preview) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
        else hr_pl_set_recording(pipeline_, /*active=*/0, /*pipe_fd=*/0);
    }
    // Instant Replay's rolling audio window (see StartInstantReplayEncoder())
    if (!state_.recording) {
        hr_audio_capture_to_wav(nullptr, nullptr); // stop buffering, discard the window
        hr_audio_set_max_buffer_sec(0);
    }
    hr::log::info("Instant Replay: stopped.");
}

// Cuts the replay audio (mic + system, mixed to one WAV) into `dir`. Shared by both Save Replay modes; the body is the
// code SaveReplay() always had, only the window is new (see hr_audio_snapshot_to_wav_ex()).
std::string RecordingController::BuildReplayAudioWav(const std::wstring &dir, int window_ms) {
    std::string mic_wav_a = NarrowFromWide(dir + L"replay_mic_tmp.wav");
    std::string sys_wav_a = NarrowFromWide(dir + L"replay_sys.wav");
    std::string audio_wav_a = NarrowFromWide(dir + L"replay_audio.wav");
    bool want_mic = !mic_muted_;
    bool want_sys = !sys_muted_;
    bool have_replay_audio = false;
    if (state_.audio_out_channels > 0 && (want_mic || want_sys)) {
        int ar = hr_audio_snapshot_to_wav_ex(want_mic ? mic_wav_a.c_str() : nullptr,
                                              want_sys ? sys_wav_a.c_str() : nullptr, window_ms);
        bool mic_written = want_mic && (ar & 0x1) && hr_path_exists(mic_wav_a.c_str());
        bool sys_written = want_sys && (ar & 0x2) && hr_path_exists(sys_wav_a.c_str());
        if (mic_written && sys_written) {
            if (hr_audio_mix_wav(mic_wav_a.c_str(), sys_wav_a.c_str(), audio_wav_a.c_str()) == 0) {
                RemoveFileUtf8(mic_wav_a);
                RemoveFileUtf8(sys_wav_a);
            } else {
                RemoveFileUtf8(sys_wav_a);
                RenameFileUtf8(mic_wav_a, audio_wav_a);
            }
            have_replay_audio = true;
        } else if (mic_written) {
            RenameFileUtf8(mic_wav_a, audio_wav_a);
            have_replay_audio = true;
        } else if (sys_written) {
            RenameFileUtf8(sys_wav_a, audio_wav_a);
            have_replay_audio = true;
        }
    }
    return have_replay_audio ? audio_wav_a : std::string();
}

bool RecordingController::SaveReplay(std::wstring &error_out, std::wstring *out_saved_path) {
    if (!instant_replay_active_ || !replay_ff_) {
        error_out = L"Instant Replay isn't running.";
        return false;
    }
    std::wstring dir_to_read;
    std::wstring restart_err;
    bool restarted = true;
    std::vector<std::wstring> segs;
    int audio_window_ms = 0;

    if (replay_ram_) {
        // ---- RAM buffer. The encoder keeps running (no stop / restart, so the buffer is not emptied and the
        // next Save works at once); what is held in memory is written ONCE, as one MPEG-TS file, and ffmpeg
        // stream-copies it into the output container below.
        double sec = 0.0;
        const std::vector<ReplayRing::Chunk> parts = replay_ram_->ring().snapshot(&sec, /*final_flush=*/false);
        const ReplayRing::Stats st = replay_ram_->ring().stats();
        size_t total = 0;
        for (const auto &c : parts) total += c->size();
        if (parts.empty() || sec < 0.5 || total <= 2 * ReplayRing::kPkt) {
            error_out = L"Instant Replay buffer is empty (nothing captured yet).";
            return false;
        }
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring base_dir = std::wstring(tmp) + L"HomRec_replay\\";
        CreateDirectoryW(base_dir.c_str(), nullptr);
        dir_to_read = base_dir + L"save" + std::to_wstring(++replay_save_seq_) + L"\\";
        CreateDirectoryW(dir_to_read.c_str(), nullptr);
        const std::wstring ts_path = dir_to_read + L"replay_ram.ts";
        bool wrote = false;
        if (FILE *f = _wfopen(ts_path.c_str(), L"wb")) {
            wrote = true;
            for (const auto &c : parts)
                if (std::fwrite(c->data(), 1, c->size(), f) != c->size()) { wrote = false; break; }
            if (std::fclose(f) != 0) wrote = false;
        }
        if (!wrote) {
            error_out = L"Couldn't write the replay buffer to the temp folder (disk full?).";
            hr::log::error("Instant Replay: writing the RAM buffer to " + NarrowFromWide(ts_path) + " failed");
            DeleteReplayDir(dir_to_read);
            return false;
        }
        segs.push_back(ts_path);
        audio_window_ms = (int)(sec * 1000.0);
        hr::log::info("Instant Replay: saving " + std::to_string((int)(total >> 20)) + " MB / " +
                    std::to_string((int)(sec + 0.5)) + " s from the RAM buffer" +
                    (st.capped ? " (the memory cap shortened it below the requested length - raise replay_ram_mb)" : "") + ".");
    } else {
        // ---- Segment files in %TEMP% (the original behaviour).
        dir_to_read = replay_dir_;

        // Stop the current segment writer so its last (possibly still-open)
        StopInstantReplayEncoder();
        restarted = StartInstantReplayEncoder(restart_err);

        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir_to_read + L"seg_*.mp4").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { segs.push_back(dir_to_read + fd.cFileName); } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (segs.empty()) {
            error_out = L"Instant Replay buffer is empty (nothing captured yet).";
            instant_replay_active_ = restarted;
            if (!restarted) hr::log::error(NarrowFromWide(L"Instant Replay: failed to resume buffering - " + restart_err));
            // See DeleteReplayDir()'s comment - dir_to_read's run is over
            // either way (StartInstantReplayEncoder() above already moved
            // replay_dir_ on to a new folder), empty or not.
            DeleteReplayDir(dir_to_read);
            return false;
        }

        // segment_wrap reuses filenames (seg_000 can be newer than seg_005
        // once the writer has wrapped around once), so chronological order
        // has to come from last-write-time, not the filename itself.
        std::sort(segs.begin(), segs.end(), [](const std::wstring &a, const std::wstring &b) {
            auto mtime = [](const std::wstring &p) -> uint64_t {
                WIN32_FILE_ATTRIBUTE_DATA d{};
                if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return 0;
                return (uint64_t(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
            };
            return mtime(a) < mtime(b);
        });

        int buf_sec = state_.replay_buffer_sec > 0 ? state_.replay_buffer_sec : 30;
        int want = (buf_sec + kReplaySegmentSec - 1) / kReplaySegmentSec;
        if (want < 1) want = 1;
        if ((int)segs.size() > want) segs.erase(segs.begin(), segs.end() - want);
    }

    const std::string audio_wav_a = BuildReplayAudioWav(dir_to_read, audio_window_ms);
    const bool have_replay_audio = !audio_wav_a.empty();

    std::wstring list_path = dir_to_read + L"concat_list.txt";
    {
        // This was a std::wofstream in the "C" locale, which can't encode non-ASCII characters - a
        // temp path under a non-ASCII user name cut the list off and Save Replay failed.
        FILE *out = _wfopen(list_path.c_str(), L"wb");
        for (const auto &s : segs) {
            // ffmpeg concat-demuxer lines are single-quoted; escape any
            // literal single quote the format's own way ('\'') - not
            // expected in a temp-folder path, but cheap to handle.
            std::wstring esc = s;
            size_t pos = 0;
            while ((pos = esc.find(L'\'', pos)) != std::wstring::npos) {
                esc.replace(pos, 1, L"'\\''");
                pos += 4;
            }
            if (out) {
                const std::string line = "file '" + NarrowFromWide(esc) + "'\n";
                fwrite(line.data(), 1, line.size(), out);
            }
        }
        if (out) fclose(out);
    }

    current_output_path_ = BuildOutputPath();
    bool ok = hr_concat_segments(ffmpeg_path_.c_str(), list_path.c_str(),
                                  current_output_path_.c_str()) != 0;

    bool keep_dir_for_audio_fallback = false;
    if (ok && have_replay_audio) {
        if (hr_merge_av(ffmpeg_path_.c_str(), current_output_path_.c_str(),
                         WideFromNarrow(audio_wav_a).c_str(), 0.0, 0.0) != 0) {
            RemoveFileUtf8(audio_wav_a);
        } else {
            hr::log::error("Instant Replay: merging the captured audio into the saved replay "
                         "failed -- keeping '" + audio_wav_a + "' next to the (silent) clip "
                         "instead of losing the audio entirely.");
            keep_dir_for_audio_fallback = true;
        }
    }

    if (ok && state_.video_format == VideoFormat::Both) {
        const size_t rd = current_output_path_.find_last_of(L'.');
        if (rd != std::wstring::npos) {
            const std::wstring mp4_copy = current_output_path_.substr(0, rd) + L".mp4";
            if (!hr_remux_copy(ffmpeg_path_.c_str(), current_output_path_.c_str(), mp4_copy.c_str()))
                hr::log::warn("Instant Replay: couldn't create the .mp4 copy - the .mkv is intact.");
        }
    }

    instant_replay_active_ = restarted;
    if (!restarted) {
        hr::log::error(NarrowFromWide(L"Instant Replay: failed to resume buffering after Save Replay - " + restart_err));
    }

    // See DeleteReplayDir()'s comment - dir_to_read's run is over either way
    // (StartInstantReplayEncoder() above already moved replay_dir_ on to a new folder).
    if (!keep_dir_for_audio_fallback) DeleteReplayDir(dir_to_read);

    if (!ok) {
        error_out = L"Couldn't save the replay (ffmpeg concat failed).";
        hr::log::error("Instant Replay: hr_concat_segments failed");
        return false;
    }
    if (out_saved_path) *out_saved_path = current_output_path_;
    hr::log::info("Instant Replay: saved -> " + NarrowFromWide(current_output_path_));
    return true;
}
