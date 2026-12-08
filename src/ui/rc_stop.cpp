// rc_stop.cpp - RecordingController: Stop() / StopAsync() / StopFinalizeTail() and the post-record hook.
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

void RecordingController::Stop() {
    // Old synchronous behavior, kept for callers that genuinely want to block until
    // everything's done (e.g.
    StopAsync(nullptr);
    if (finalize_thread_.joinable()) finalize_thread_.join();
}

void RecordingController::StopAsync(std::function<void()> on_done) {
    if (!state_.recording || finalizing_) return;
    finalizing_ = true;
    StopIdleProbe(false);          // the screen probe lives only while a recording runs (waits <= ~100 ms)
    if (finalize_thread_.joinable()) finalize_thread_.join();

    // If we're keeping the pipeline alive afterward for continued live preview, don't call
    // hr_pl_stop() here - that joins the capture thread, which would freeze the preview the
    // moment Stop() runs instead of leaving it live.
    bool keep_for_preview = pipeline_ && !state_.disable_preview;

    // Sample the real recording time NOW. The finalize thread below spends seconds (up to ~30 s)
    // waiting for ffmpeg and mixing audio while hr_ctl is still in RECORDING state, so reading
    // elapsed_seconds() there returned "recording time + finalize time" - which made short
    // recordings look "too long" for their video and got them wrongly slow-motion-stretched
    // by hr_merge_av(), and inflated the duration shown in the summary.
    const double recorded_sec = elapsed_seconds();

    // hr_pl_stop() itself waits (with a timeout) for the capture thread and then the writer
    // thread to each signal that they've actually stopped - up to ~1s per thread, by design
    // (see its own comment in pipeline.cpp).
    hr_ff_stop_graceful(ffproc_);

    finalize_thread_ = std::thread([this, keep_for_preview, recorded_sec, on_done]() {
    // Everything below (stopping the pipeline, mixing/merging audio, the mkv->mp4 copy) is not time-critical, and the
    // user is usually back in the game by now: keep this thread out of the game's way.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    // The live mixer hands its last audio to the encoder BEFORE the video side is ended (the in-process
    // encoder is finalized by the pipeline's writer thread when the recording segment closes below, and ffmpeg only
    // opens its audio input after the video input is done).
    hr::log::info("Recording: Stop - ending the live audio mixer.");
    StopLiveAudio();
    hr::log::info("Recording: Stop - closing the recording segment.");
    if (ddagrab_active_) {
        // ffmpeg captured by itself (no pipe was ever attached to this recording), so there is no
        // recording segment to close; the graceful "q" sent above is all it needs.
        if (!keep_for_preview) hr_pl_stop(pipeline_);
    } else if (!keep_for_preview) {
        // hr_pl_stop() abandons whatever is still queued for ffmpeg (the writer thread's loop ends
        // as soon as writer_running goes false), so the last <=8 queued frames - and the timeline
        // slots they carry for a static screen - were lost from the end of every recording made
        // with the live preview disabled. Close the segment first (the writer drains the queue
        // and closes ffmpeg's stdin), exactly like the preview-on path does, then stop the threads.
        if (pipeline_) hr_pl_end_recording_segment(pipeline_, 3000);
        hr::log::info("Recording: Stop - stopping the capture and writer threads.");
        hr_pl_stop(pipeline_);
    } else {
        // (recordings always took ~30s to "finalize" and came out
        // corrupt whenever preview was left on - see
        // hr_pl_end_recording_segment()'s comment for the full story):
        hr_pl_end_recording_segment(pipeline_, 3000);
    }
    hr::log::info("Recording: Stop - segment closed, finishing the encoder.");
    FinishPipelineAfterStop(keep_for_preview);
    StopFinalizeTail(keep_for_preview, recorded_sec);
    finalizing_ = false;
    if (on_done) on_done();
    });
}

void RecordingController::FinishPipelineAfterStop(bool keep_for_preview) {
    // Stop while paused left the pipeline (and audio) paused. With the
    // live preview on the pipeline is kept alive, so the preview froze and the NEXT
    // recording reused a paused pipeline and captured nothing.
    if (pipeline_) hr_pl_pause(pipeline_, 0);
    hr_audio_pause(0);
    // In-process encoder: the writer thread detaches it by itself when the segment ends; this only matters when
    // that timed out (the encoder object stays alive until StopFinalizeTail() ends and destroys it).
    if (pipeline_ && mfenc_) hr_pl_set_mf_sink(pipeline_, nullptr, 0);
    if (pipeline_) hr_pl_set_priority_boost(pipeline_, 0);
    // Back to the normal GPU class once the recording is over (live preview / idle capture are cheap).
    if (gpu_self_lowered_) {
        hr_gpu_sched_set_process(nullptr, 2);
        gpu_self_lowered_ = false;
    }

    if (instant_replay_enabled_) {
        std::wstring resume_err;
        if (StartInstantReplayEncoder(resume_err)) {
            instant_replay_active_ = true;
            hr::log::info("Instant Replay: resumed buffering after the recording stopped.");
        } else {
            hr::log::error(NarrowFromWide(L"Instant Replay: failed to resume after the recording stopped - " + resume_err));
            if (keep_for_preview) hr_pl_set_recording(pipeline_, /*active=*/0, /*pipe_fd=*/0);
            else if (pipeline_) { hr_pl_destroy(pipeline_); pipeline_ = nullptr; }
        }
    } else if (keep_for_preview) {
        hr_pl_set_recording(pipeline_, /*active=*/0, /*pipe_fd=*/0);
    } else if (pipeline_) {
        hr_pl_destroy(pipeline_);
        pipeline_ = nullptr;
    }
}

void RecordingController::StopFinalizeTail(bool /*keep_for_preview*/, double recorded_sec) {
    // Where does the wait after Stop go? One summary line at the end of this function (homrec.log).
    const auto fin_t0 = std::chrono::steady_clock::now();
    auto fin_lap = fin_t0;
    auto fin_ms = [&fin_lap]() {
        const auto now = std::chrono::steady_clock::now();
        const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now - fin_lap).count();
        fin_lap = now;
        return ms;
    };
    long long ms_ffwait = 0, ms_audio = 0, ms_merge = 0, ms_mp3 = 0, ms_mp4 = 0;
    // This recording's audio went to the encoder live - there are no WAVs to mix and nothing to merge.
    const bool live_rec = live_audio_rate_ > 0;

    JoinPendingInstantReplayStop();

    if (mfenc_) {
        // In-process encoder: the pipeline's writer thread ended it when the recording segment closed (see
        // hr_pl_end_recording_segment() above); this call only matters if that never happened (segment-close
        // timeout) and is a no-op otherwise. Then wait for the file to be finalized (moov atom written).
        hr_mf_end(mfenc_, 0);
        int mw = hr_mf_wait(mfenc_, 10000);
        if (mw == -1) {
            hr::log::warn("Recording: the Media Foundation encoder is still finalizing the output after 10s -- "
                        "waiting longer before giving up.");
            mw = hr_mf_wait(mfenc_, 20000);
        }
        if (mw == -1) {
            hr::log::error("Recording: the Media Foundation encoder didn't finish after 30s total -- the output "
                         "file may be incomplete/corrupt.");
        } else if (mw == -2 || hr_mf_failed(mfenc_)) {
            char err[256] = {};
            hr_mf_last_error(mfenc_, err, (int)sizeof(err));
            hr::log::error(std::string("Recording: the Media Foundation encoder reported an error: ") +
                         (err[0] ? err : "unknown") + " -- the output file may be incomplete/corrupt.");
        } else {
            hr::log::info("Recording: Media Foundation encoder finished (" +
                        std::to_string((long long)hr_mf_frames_written(mfenc_)) + " frames written).");
        }
    }
    // ffmpeg reads the tail of the audio pipe once its video input has ended (the segment is closed by now).
    FinishAudioSink();
    // This used to be hr_ff_wait(ffproc_, 3000) -- a flat 3 second budget for ffmpeg to
    // receive EOF on stdin, flush libx264's internal frame buffer, and write the moov atom
    // (mp4) / cues (mkv) that make the file actually playable.
    if (hr_ff_wait(ffproc_, 10000) != 0 && hr_ff_is_running(ffproc_)) {
        hr::log::warn("Recording: ffmpeg is still finalizing the output after 10s "
                    "(large/long recording, or the machine is under heavy load) -- "
                    "waiting longer before giving up.");
        if (hr_ff_wait(ffproc_, 20000) != 0 && hr_ff_is_running(ffproc_)) {
            hr::log::error("Recording: ffmpeg didn't finish on its own after 30s total -- "
                        "force-stopping it now. The output file may be incomplete/corrupt.");
            // The message above used to be all that happened: ffmpeg kept running (and kept the
            // output file open) while the audio was merged into / remuxed from that very file.
            hr_ff_kill(ffproc_);
        }
    }
    ms_ffwait = fin_ms();

    // The overlay feeder is only a helper of the ffmpeg that just ended; and a recording that was paused
    // consists of several ffmpeg pieces, joined now (stream copy) so everything below sees ONE finished file.
    DestroyOverlayFeed();
    bool ddagrab_joined = false;
    if (ddagrab_active_ && !ddagrab_extra_segs_.empty()) ddagrab_joined = JoinDdagrabSegments();
    ddagrab_gap_ = false;

    // mic/system audio were captured into separate temp WAVs (unless muted); mix them into one
    // file, then remux that into the finished video via hr_merge_av, the native fast path used
    // when no custom bitrate/extra ffmpeg args are set.
    std::string base = NarrowFromWide(current_output_path_);
    size_t dot = base.find_last_of('.');
    std::string stem = (dot == std::string::npos) ? base : base.substr(0, dot);
    std::string mic_wav = stem + "_mic_tmp.wav";
    std::string sys_wav = stem + "_sys.wav";
    std::string audio_wav = stem + "_audio.wav";

    bool want_mic = !mic_muted_;
    bool want_sys = !sys_muted_;
    int audio_result = live_rec ? 0
                                : hr_audio_capture_to_wav(want_mic ? mic_wav.c_str() : nullptr,
                                                          want_sys ? sys_wav.c_str() : nullptr);
    // Incremental streaming (see hr_audio_reset_buffers()) always opens both
    // WAVs at Start(), so a channel that's muted here still left a silent
    // file behind - remove it so no stray *_mic_tmp.wav/_sys.wav remains.
    if (!want_mic) RemoveFileUtf8(mic_wav);
    if (!want_sys) RemoveFileUtf8(sys_wav);
    bool mic_written = want_mic && (audio_result & 0x1) && hr_path_exists(mic_wav.c_str());
    bool sys_written = want_sys && (audio_result & 0x2) && hr_path_exists(sys_wav.c_str());

    bool have_audio_file = false;
    if (mic_written && sys_written) {
        // The two raw tracks are only deleted once the mixed file really exists and isn't a stub: a
        // "successful" mix of unreadable inputs used to leave an empty file and no source audio.
        if (hr_audio_mix_wav(mic_wav.c_str(), sys_wav.c_str(), audio_wav.c_str()) == 0 &&
            hr_file_size_mb(audio_wav.c_str()) > 0.01f) {
            RemoveFileUtf8(mic_wav);
            RemoveFileUtf8(sys_wav);
            have_audio_file = true;
        } else {
            // Mixing failed - fall back to whichever single track exists (mic preferred). The other
            // track is KEPT next to the recording, not deleted.
            RemoveFileUtf8(audio_wav);
            hr::log::error("Recording: couldn't mix the microphone and system audio -- keeping '" + sys_wav +
                         "' (system audio) next to the recording.");
            RenameFileUtf8(mic_wav, audio_wav);
            have_audio_file = true;
        }
    } else if (mic_written) {
        RenameFileUtf8(mic_wav, audio_wav);
        have_audio_file = true;
    } else if (sys_written) {
        RenameFileUtf8(sys_wav, audio_wav);
        have_audio_file = true;
    }

    // 2.4 - extra Audio Mixer channels (another mic, a browser / window, audio files):
    // finish their WAVs and fold them into the audio track with the streaming mixer.
    if (!live_rec && state_.audio_out_channels > 0) {
        std::vector<char> xbuf(32768, '\0');
        const int xn = hr_audio_extra_collect(xbuf.data(), (int)xbuf.size());
        if (xn > 0) {
            const std::string extras(xbuf.data());
            std::string inputs = have_audio_file ? (audio_wav + "|" + extras) : extras;
            const std::string mixed = stem + "_audiomix.wav";
            if (hr_audio_mix_wav_list(inputs.c_str(), mixed.c_str()) == 0) {
                if (have_audio_file) RemoveFileUtf8(audio_wav);
                RenameFileUtf8(mixed, audio_wav);
                have_audio_file = true;
            } else {
                hr::log::warn("Recording: couldn't mix the extra audio sources into the recording.");
                RemoveFileUtf8(mixed);
            }
            // The per-channel temp files are no longer needed either way.
            size_t from = 0;
            while (from <= extras.size()) {
                size_t bar = extras.find('|', from);
                std::string one = extras.substr(from, bar == std::string::npos ? std::string::npos : bar - from);
                if (!one.empty()) RemoveFileUtf8(one);
                if (bar == std::string::npos) break;
                from = bar + 1;
            }
        }
    }

    ms_audio = fin_ms();

    bool merged = false;
    bool mp4_done_in_merge = false;   // "Both": the .mp4 copy was written by the merge pass itself
    const std::string mp4_path_both = stem + ".mp4";
    if (have_audio_file && state_.audio_out_channels > 0 && ffmpeg_found_ &&
        hr_path_exists(base.c_str())) {
        const double merge_elapsed = (crash_video_elapsed_sec_ > 0.0) ? 0.0 : recorded_sec;
        const bool want_mp4_now = state_.video_format == VideoFormat::Both;
        const std::wstring mp4_w = WideFromNarrow(mp4_path_both);
        int mp4_flag = 0;
        merged = hr_merge_av_ex(ffmpeg_path_.c_str(), current_output_path_.c_str(),
                                 WideFromNarrow(audio_wav).c_str(),
                                 merge_elapsed,
                                 av_start_skew_sec_,
                                 want_mp4_now ? mp4_w.c_str() : nullptr,
                                 &mp4_flag) != 0;
        mp4_done_in_merge = merged && mp4_flag != 0;
        if (!merged) {
            hr::log::error("Recording: merging the captured audio into the video failed -- "
                        "keeping '" + audio_wav + "' next to the (silent) video instead "
                        "of losing the audio entirely.");
        }
    } else if (have_audio_file) {
        hr::log::warn("Recording: audio was captured but not merged into the video "
                    "(ffmpeg wasn't found, or audio is disabled) -- keeping '" +
                    audio_wav + "' next to the video.");
    }

    ms_merge = fin_ms();

    // "Also save audio as a separate MP3" (Settings) was persisted (see hrc_config.cpp) and
    // shown in the dialog, but nothing anywhere ever read state_.separate_audio_mp3 or
    // produced an .mp3 -- the checkbox did nothing at all.
    if (live_rec) {
        // The sound is already inside the video: the separate MP3 is cut out of the finished file (no WAV exists).
        if (state_.separate_audio_mp3 && ffmpeg_found_ && hr_path_exists(base.c_str())) {
            const std::string mp3_path = stem + ".mp3";
            if (hr_export_mp3(ffmpeg_path_.c_str(), WideFromNarrow(base).c_str(),
                              WideFromNarrow(mp3_path).c_str())) {
                hr::log::info("Recording: separate audio saved -> " + mp3_path);
            } else {
                hr::log::warn("Recording: couldn't export a separate MP3 from the recording.");
            }
        }
    } else if (merged) {
        if (state_.separate_audio_mp3 && ffmpeg_found_) {
            std::string mp3_path = stem + ".mp3";
            if (hr_export_mp3(ffmpeg_path_.c_str(), WideFromNarrow(audio_wav).c_str(),
                               WideFromNarrow(mp3_path).c_str())) {
                RemoveFileUtf8(audio_wav);
            } else {
                hr::log::warn("Recording: couldn't export a separate MP3 -- leaving '" +
                            audio_wav + "' (WAV) instead.");
            }
        } else {
            RemoveFileUtf8(audio_wav);
        }
    }

    ms_mp3 = fin_ms();

    // 2.4 - Container "mp4 + mkv": the recording itself was written as .mkv;
    // stream-copy an .mp4 next to it now that audio is merged (no re-encode). When audio was merged
    // in the same pass as the .mp4 (see hr_merge_av_ex above) there is nothing left to copy.
    if (state_.video_format == VideoFormat::Both && mp4_done_in_merge) {
        hr::log::info("Recording: also saved an .mp4 copy (same pass as the audio merge) -> " + mp4_path_both);
    } else if (state_.video_format == VideoFormat::Both && ffmpeg_found_ && hr_path_exists(base.c_str())) {
        const std::string mp4_path = stem + ".mp4";
        if (hr_remux_copy(ffmpeg_path_.c_str(), WideFromNarrow(base).c_str(),
                           WideFromNarrow(mp4_path).c_str())) {
            hr::log::info("Recording: also saved an .mp4 copy -> " + mp4_path);
        } else {
            hr::log::warn("Recording: couldn't create the .mp4 copy - the .mkv is intact.");
        }
    }
    ms_mp4 = fin_ms();
    hr::log::info("Recording: finalize took " +
                std::to_string((long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - fin_t0).count()) +
                " ms (encoder flush " + std::to_string(ms_ffwait) + ", audio files/mix " + std::to_string(ms_audio) +
                ", A/V merge " + std::to_string(ms_merge) + ", mp3 " + std::to_string(ms_mp3) +
                ", mp4 copy " + std::to_string(ms_mp4) + ").");

    // hr_ctl_stop()'s return value is "elapsed seconds for final summary" per its own doc
    // comment, but this used to be called as a bare statement that threw the result away.
    // hr_ctl_stop() still has to run (it flips the session back to IDLE), but its return value now
    // includes the finalize time - the duration sampled at Stop is the real one.
    const double ctl_elapsed = hr_ctl_stop(ctl_);
    last_duration_sec_ = recorded_sec > 0.0 ? recorded_sec : ctl_elapsed;
    last_output_path_ = current_output_path_;
    last_output_size_mb_ = mfenc_ ? hr_mf_output_size_mb(mfenc_)
                                  : (ffproc_ ? hr_ff_output_size_mb(ffproc_) : 0.0);
    if (ddagrab_joined) last_output_size_mb_ = hr_file_size_mb(NarrowFromWide(current_output_path_).c_str());

    hr_ff_destroy(ffproc_);
    ffproc_ = nullptr;
    if (mfenc_) { hr_mf_destroy(mfenc_); mfenc_ = nullptr; }
    live_audio_rate_ = 0;

    state_.recording = false;
    state_.paused = false;
    overloaded_ = false;
    overload_streak_ = 0;
    HrMarkerClear(last_output_path_);
    hr::log::info("Recording stopped -> " + base);

    RunPostRecordHook(last_output_path_);
}

void RecordingController::RunPostRecordHook(const std::wstring &output_path) {
    if (!state_.post_record_hook_enabled) return;
    if (state_.post_record_hook_type == AppState::PostRecordHookType::None) return;
    if (output_path.empty() || !hr_path_exists(NarrowFromWide(output_path).c_str())) {
        hr::log::warn("Recording: post-record hook skipped - no finished output file to act on.");
        return;
    }

    switch (state_.post_record_hook_type) {
    case AppState::PostRecordHookType::OpenFolder: {
        std::wstring folder = WideFromNarrow(state_.output_folder);
        HINSTANCE r = ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)r <= 32) {
            hr::log::error("Recording: post-record hook couldn't open the output folder.");
        }
        break;
    }
    case AppState::PostRecordHookType::Move: {
        std::wstring dest_dir = WideFromNarrow(state_.post_record_hook_path);
        if (dest_dir.empty()) {
            hr::log::warn("Recording: post-record hook is set to \"move\" but no destination folder is configured.");
            break;
        }
        // Best-effort create - same tolerant approach hr_make_output_dir()
        // takes for output_folder itself (already-exists is not an error).
        CreateDirectoryW(dest_dir.c_str(), nullptr);
        size_t slash = output_path.find_last_of(L"\\/");
        std::wstring filename = (slash == std::wstring::npos) ? output_path : output_path.substr(slash + 1);
        if (!dest_dir.empty() && dest_dir.back() != L'\\' && dest_dir.back() != L'/') dest_dir += L'\\';
        std::wstring dest_path = dest_dir + filename;
        if (!MoveFileExW(output_path.c_str(), dest_path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED)) {
            hr::log::error("Recording: post-record hook couldn't move the output file to " +
                         NarrowFromWide(dest_dir));
        } else {
            hr::log::info("Recording: post-record hook moved the output file to " + NarrowFromWide(dest_dir));
        }
        break;
    }
    case AppState::PostRecordHookType::Script: {
        std::wstring script = WideFromNarrow(state_.post_record_hook_path);
        if (script.empty()) {
            hr::log::warn("Recording: post-record hook is set to \"script\" but no script path is configured.");
            break;
        }
        // Fire-and-forget: quoted script path, then the finished file's full path as argv[1], same
        // convention as passing a file to handle on a command line generally.
        std::wstring cmdline = L"\"" + script + L"\" \"" + output_path + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> buf(cmdline.begin(), cmdline.end());
        buf.push_back(L'\0');
        if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                            0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            hr::log::info("Recording: post-record hook launched " + NarrowFromWide(script));
        } else {
            hr::log::error("Recording: post-record hook couldn't launch " + NarrowFromWide(script) +
                         " (error " + std::to_string(GetLastError()) + ")");
        }
        break;
    }
    default:
        break;
    }
}
