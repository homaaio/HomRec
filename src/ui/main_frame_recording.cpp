// main_frame_recording.cpp - HomRecMainFrame: DoStart / DoStop / HandleRecordingCrashed / OnRecordingFinalized / DoPause / DoSaveReplay.
// Split out of main_frame.cpp; the code is unchanged.
#include "main_frame_internal.h"

void HomRecMainFrame::DoStart() {
    if (audio_panel_) {
        rec_->SetAudioLevels(audio_panel_->mic_volume(), audio_panel_->sys_volume(),
                              audio_panel_->mic_muted(), audio_panel_->sys_muted());
    }
    std::wstring err;
    stop_pending_ = false;
    if (!rec_->Start(err)) {
        wxMessageBox(wxString(err.c_str()), "HomRec", wxOK | wxICON_WARNING, this);
        return;
    }
    UpdatePowerThrottle();
    stats_timer_.Start(500);                    // may have been slowed while hidden and idle (OnStatsTimer)
    preview_timer_.Start(PreviewTimerMs());
    ws_trim_at_ = GetTickCount64() + 6000;   // after the encoder has opened and start-up allocations settled
    start_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("stop")));
    start_color_btn_->SetColours(FromColorref(theme_.error), FromColorref(theme_.bg));
    pause_color_btn_->Enable2(true);
    SetStatusState(wxString::FromUTF8(lang_.Get("recording")), theme_.success);
    if (plugins_) plugins_->EmitHook("on_recording_start");
    // cfg/startrec.cfg: same RunCfgFile() autoexec.cfg already uses at startup, just re-
    // triggered on every new recording instead of once at launch.
    if (console_) console_->RunCfgFile(L"startrec");
}

void HomRecMainFrame::DoStop() {
    auto_started_ = false;    // a manual stop ends the auto-started state too
    stop_pending_ = true;     // OnStatsTimer must not keep ticking the Time label while finalizing
    SetStatusState(wxString::FromUTF8("Saving\u2026"), theme_.warning);
    if (time_lbl_) time_lbl_->SetLabel("00:00:00");
    start_color_btn_->Enable2(false);
    pause_color_btn_->Enable2(false);
    Update();

    rec_->StopAsync([this]() {
        // Running on RecordingController's background finalize thread -
        // every line below touches wx widgets, so it all has to get back
        // to the UI thread first.
        CallAfter([this]() { OnRecordingFinalized(); });
    });
}

void HomRecMainFrame::HandleRecordingCrashed() {
    hr::log::error("Recording: stopping after the ffmpeg process ended unexpectedly.");

    // Same UI-side sequence DoStop() runs - the status dot/time/file label otherwise stay
    // stuck on whatever they last showed (see rec_-> crashed()'s doc comment for why that used
    // to happen forever, not just until the next tick).
    stop_pending_ = true;
    SetStatusState(wxString::FromUTF8("Saving\u2026"), theme_.warning);
    if (time_lbl_) time_lbl_->SetLabel("00:00:00");
    start_color_btn_->Enable2(false);
    pause_color_btn_->Enable2(false);
    Update();

    recording_crashed_pending_notice_ = true;
    recording_restart_after_crash_ = rec_ && rec_->crash_was_ddagrab();
    recording_codec_fallback_restart_ = rec_ && !recording_restart_after_crash_ &&
                                        rec_->crash_needs_codec_fallback();
    rec_->StopAsync([this]() {
        CallAfter([this]() { OnRecordingFinalized(); });
    });
}

void HomRecMainFrame::OnRecordingFinalized() {
    stop_pending_ = false;
    ws_trim_at_ = GetTickCount64() + 3000;   // give back the recording's buffers once the file is closed
    start_color_btn_->Enable2(true);
    start_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("start")));
    start_color_btn_->SetColours(FromColorref(theme_.success), FromColorref(theme_.bg));
    pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("pause")));
    pause_color_btn_->SetColours(FromColorref(theme_.warning), FromColorref(theme_.bg));
    pause_color_btn_->Enable2(false);
    SetStatusState(wxString::FromUTF8(lang_.Get("ready")), theme_.text_secondary);
    if (plugins_) {
        const std::string out = wxString(rec_->last_output_path().c_str()).ToUTF8().data();
        plugins_->EmitHook("on_recording_stop", out.empty() ? nullptr : out.c_str());
    }

    // Came from HandleRecordingCrashed() rather than a normal DoStop() - let the user know
    // *why* recording just stopped on its own instead of silently landing back on Ready as if
    // they'd clicked Stop themselves.
    if (recording_crashed_pending_notice_) {
        recording_crashed_pending_notice_ = false;
        if (recording_codec_fallback_restart_) {
            // The hardware encoder died in the first seconds - retry this recording once with
            // libx264 instead of leaving the user with a crash (RecordingController's
            // crash_needs_codec_fallback()).
            recording_codec_fallback_restart_ = false;
            hr::log::warn("Recording: the hardware encoder stopped in the first seconds - the part captured so "
                        "far was saved; continuing in a NEW file with software libx264.");
            rec_->ForceSoftwareEncoder();
            CallAfter([this]() {
                if (state_.recording) return;
                DoStart();
                if (state_.recording)
                    SetStatusState(wxString::FromUTF8("\u26A0 Hardware encoder failed \u2014 recording continues "
                                                      "with software libx264"),
                                   theme_.warning);
            });
            return;   // no summary popup in between
        }
        if (recording_restart_after_crash_) {
            // Full-GPU (ddagrab) capture died - typically because a game switched the display mode (or
            // went fullscreen) while recording.
            recording_restart_after_crash_ = false;
            hr::log::warn("Recording: full-GPU capture stopped (display mode change?) - the part captured so far "
                        "was saved; continuing in a NEW file with the normal capture pipeline.");
            if (state_.gpu_capture_ddagrab) {
                state_.gpu_capture_ddagrab = false;
                PersistSettings();
                hr::log::warn("Settings: 'Full-GPU capture via ffmpeg ddagrab' was switched OFF and saved, because it "
                            "cannot follow a display mode change (games). Tick it again in Settings > Video to retry.");
            }
            CallAfter([this]() {
                if (state_.recording) return;
                DoStart();
                if (state_.recording)
                    SetStatusState(wxString::FromUTF8("\u26A0 Full-GPU capture stopped (display mode changed) \u2014 "
                                                      "recording continues in a new file"),
                                   theme_.warning);
            });
            return;   // no summary popup in between
        }
        wxMessageBox(
            wxString::FromUTF8(
                "Recording stopped unexpectedly \u2014 the encoder process ended on its "
                "own (it may have crashed, been closed externally, or hit a fatal "
                "error).\n\nWhatever was captured up to that point has been finalized "
                "and saved."),
            "HomRec - Recording Interrupted", wxOK | wxICON_WARNING, this);
    }

    // "Show summary" setting: the "recording saved, open folder?" popup.
    if (state_.show_summary && !summary_dont_show_again_ && !state_.output_folder.empty()) {
        std::wstring path = rec_->last_output_path();
        std::wstring filename = path;
        size_t slash = filename.find_last_of(L"\\/");
        if (slash != std::wstring::npos) filename = filename.substr(slash + 1);
        if (filename.empty()) filename = L"(unknown file)";

        wchar_t sizebuf[32];
        swprintf(sizebuf, 32, L"%.1f MB", rec_->last_output_size_mb());

        std::wstring info = filename + L"\r\n\r\n" +
            L"Duration: " + rec_->last_duration_formatted() + L"\r\n" +
            L"Resolution: " + std::to_wstring(rec_->output_width()) + L"x" +
                std::to_wstring(rec_->output_height()) + L"\r\n" +
            L"Size: " + sizebuf + L"\r\n" +
            L"Saved to: " + WideFromNarrow(state_.output_folder);

        bool dont_show = summary_dont_show_again_;
        hr::log::info("UI: recording summary box opened");
        bool open_folder = ShowCustomMessageBox(
            GetHWND(), wxGetInstance(), theme_,
            WideFromNarrow(lang_.Get("recording_saved")),
            filename,
            info, dont_show);
        summary_dont_show_again_ = dont_show;

        if (dont_show) {
            state_.show_summary = false;
            PersistSettings();
        }

        if (open_folder) OpenRecordingsFolder();
    }
}

void HomRecMainFrame::DoPause() {
    if (!state_.recording) return;
    rec_->TogglePause();
    if (state_.paused) {
        pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("resume")));
        pause_color_btn_->SetColours(FromColorref(theme_.success), FromColorref(theme_.bg));
        SetStatusState(wxString::FromUTF8(lang_.Get("paused")), theme_.warning);
    } else {
        pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("pause")));
        pause_color_btn_->SetColours(FromColorref(theme_.warning), FromColorref(theme_.bg));
        SetStatusState(wxString::FromUTF8(lang_.Get("recording")), theme_.success);
    }
}

void HomRecMainFrame::DoSaveReplay() {
    if (!rec_->instant_replay_active()) {
        SetStatusState(wxString::FromUTF8("Instant Replay isn't running right now"), theme_.warning);
        return;
    }
    std::wstring err, saved_path;
    if (!rec_->SaveReplay(err, &saved_path)) {
        wxMessageBox(wxString(err.c_str()), "HomRec", wxOK | wxICON_WARNING, this);
        return;
    }
    std::wstring filename = saved_path;
    size_t slash = filename.find_last_of(L"\\/");
    if (slash != std::wstring::npos) filename = filename.substr(slash + 1);
    if (file_lbl_) file_lbl_->SetLabel(wxString::FromUTF8("Replay saved: ") + wxString(filename.c_str()));
    if (plugins_) {
        const std::string out = wxString(saved_path.c_str()).ToUTF8().data();
        plugins_->EmitHook("on_replay_saved", out.empty() ? nullptr : out.c_str());
    }
}
