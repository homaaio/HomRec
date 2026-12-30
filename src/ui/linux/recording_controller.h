// recording_controller.h - RecordingController on Linux.
//
// The Windows RecordingController (ui/recording_controller.h) drives DXGI / WASAPI / ffmpeg. Here
// ffmpeg's x11grab does the capture and encoding (platform/linux/x11/x11_record.h): video only,
// whole X screen. No sound, preview, pause or Test Recording yet (plan-linux.md, phases 2-5).
#pragma once

#include "../app_state.h"
#include "../../platform/paths.h"
#include "../../platform/platform.h"
#include "../../platform/process_backend.h"
#include "../../platform/linux/x11/x11_record.h"
#include "../../utils/str_convert.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <sys/stat.h>

class RecordingController {
public:
    explicit RecordingController(AppState &state) : state_(state) {}

    static const wchar_t *Unavailable() { return L"Test recording is not available on Linux yet."; }

    // Active = from Start() until ffmpeg has exited (includes the time it needs to close the file).
    bool IsActive() const { return proc_ != nullptr; }
    bool IsStopping() const { return stop_wanted_; }
    const std::string &OutputPath() const { return out_; }
    double ElapsedSec() const {
        return std::chrono::duration<double>(Clock::now() - t0_).count();
    }

    bool Start(std::wstring &error_out) {
        namespace hp = hr::platform;
        if (IsActive()) return false;
        std::string why;
        if (hp::DetectDisplayServer() == hp::DisplayServer::Wayland) {
            error_out = L"Recording on Wayland is not available yet (X11 session only).";
            return false;
        }
        if (!hp::X11GrabAvailable(&why)) { error_out = HrWide(why); return false; }

        hp::X11RecordOptions o;
        o.display     = std::getenv("DISPLAY");
        o.fps         = state_.target_fps > 0 ? state_.target_fps : 30;
        o.draw_cursor = state_.cursor_enabled;
        o.preset      = state_.enc_preset.empty() ? "ultrafast" : state_.enc_preset;
        // Same quality -> CRF mapping as the libx264 branch of hr_build_codec_args_ex (core/tools.cpp).
        const int crf = 34 - (int)((state_.quality / 100.0) * 11);
        o.crf         = crf < 23 ? 23 : (crf > 34 ? 34 : crf);
        if (state_.resolution_mode == ResolutionMode::Absolute) {
            o.scale = std::to_string(state_.resolution_w & ~1) + ":" + std::to_string(state_.resolution_h & ~1);
        } else if (state_.scale_factor < 0.999 || state_.scale_factor > 1.001) {
            const std::string f = std::to_string((int)(state_.scale_factor * 100.0 + 0.5));
            o.scale = "trunc(iw*" + f + "/200)*2:trunc(ih*" + f + "/200)*2";
        }

        hp::EnsureDir(state_.output_folder);
        char stamp[32];
        const time_t now = time(nullptr);
        struct tm lt;
        localtime_r(&now, &lt);
        std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &lt);
        // "Both" records the .mkv only for now.
        const char *ext = state_.video_format == VideoFormat::Mp4 ? ".mp4" : ".mkv";
        const std::string base = state_.output_folder + "/HomRec_" + stamp;
        o.output = base + ext;
        struct stat st;
        for (int n = 2; ::stat(o.output.c_str(), &st) == 0; ++n)   // two recordings within one second
            o.output = base + "_" + std::to_string(n) + ext;

        hp::EnsureDir(hp::LogDir());
        hp::SpawnSpec spec;
        spec.exe         = hp::FindFfmpeg();
        spec.args        = hp::BuildX11GrabArgs(o);
        spec.stderr_path = hp::LogDir() + "/ffmpeg_x11grab.log";
        spec.stop_with_parent = true;     // UI thread
        auto proc = hp::CreateChildProcess();
        std::string err;
        if (!proc->Start(spec, &err)) { error_out = HrWide("Cannot start ffmpeg: " + err); return false; }
        proc_ = std::move(proc);
        out_ = o.output;
        t0_ = Clock::now();
        stop_wanted_ = stop_sent_ = false;
        return true;
    }

    // Asks for a stop; Poll() reports when the file is finished.
    void Stop() { if (IsActive()) stop_wanted_ = true; }

    // Call regularly while IsActive(). Returns true once, when ffmpeg has ended; *ok says whether
    // the file was saved (otherwise see ffmpeg_x11grab.log).
    bool Poll(bool *ok) {
        if (!IsActive()) return false;
        struct stat st;
        if (stop_wanted_ && !stop_sent_ &&
            // ffmpeg must have installed its signal handler; the output file shows that it has.
            (::stat(out_.c_str(), &st) == 0 || ElapsedSec() >= 5.0)) {
            proc_->RequestStop();
            stop_sent_ = true;
            stop_at_ = Clock::now();
        }
        bool killed = false;
        if (!proc_->Wait(0)) {
            if (!stop_sent_ || Clock::now() - stop_at_ < std::chrono::seconds(10)) return false;
            proc_->Kill();
            killed = true;
        }
        const int code = proc_->ExitCode();
        // ffmpeg answers a stop signal with exit code 255 even though the file is complete.
        *ok = !killed && (code == 0 || (stop_sent_ && code == 255)) &&
              ::stat(out_.c_str(), &st) == 0 && st.st_size > 0;
        proc_.reset();
        stop_wanted_ = stop_sent_ = false;
        return true;
    }

    // Settings > Video > "Test Recording" (the button stays disabled while there is no controller).
    struct QuickTestResult {
        double avg_fps = 0.0;
        long long frames = 0;
        long long drops = 0;
        int width = 0, height = 0;
        std::string encoder_used;
        bool overloaded = false;
    };
    bool StartQuickTest(const std::string &, const std::string &, int, std::wstring &error_out) {
        error_out = Unavailable();
        return false;
    }
    bool PollQuickTest() { return false; }
    QuickTestResult FinishQuickTest() { return QuickTestResult(); }

private:
    using Clock = std::chrono::steady_clock;

    AppState &state_;
    std::unique_ptr<hr::platform::IChildProcess> proc_;
    std::string out_;
    Clock::time_point t0_, stop_at_;
    bool stop_wanted_ = false, stop_sent_ = false;
};
