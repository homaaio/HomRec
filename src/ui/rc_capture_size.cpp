// rc_capture_size.cpp - RecordingController: ResolveCaptureSize().
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

void RecordingController::ResolveCaptureSize() {
    // Fresh target (or a fresh Start()/EnsurePreview() on the same one) -
    // don't let a warning already shown for a *previous* recording's lost
    // window suppress the first warning a new one legitimately earns.
    window_track_lost_warned_ = false;

    void *di = hr_di_create();
    hr_di_refresh(di);
    int mx = 0, my = 0, mw = 1920, mh = 1080;
    float dpi = 96.0f;
    int idx = state_.monitor_id > 0 ? state_.monitor_id - 1 : 0;

    // Unified "crop target" rect in virtual-desktop coordinates, resolved
    // once, and used below for BOTH which monitor to capture and where to
    // crop it - for either Window capture (from the live window's RECT)
    RECT target_rect{};
    bool have_target = false;
    bool is_window = WindowTargetDefined();
    bool is_region = (state_.capture_mode == CaptureMode::Region && state_.region_w > 0 && state_.region_h > 0);
    hr::log::info("Capture target resolve: mode=" + HrCaptureModeToStr(state_.capture_mode) + ", window='" +
                state_.capture_window_title + "' (" + state_.capture_window_exe + " / " + state_.capture_window_class +
                "), hwnd=" + std::to_string((unsigned long long)(uintptr_t)state_.capture_window_hwnd));

    HWND capture_hwnd = nullptr;
    if (is_window) {
        have_target = ResolveWindowTarget(capture_hwnd, target_rect);
    } else if (is_region) {
        target_rect.left = state_.region_x;
        target_rect.top = state_.region_y;
        target_rect.right = state_.region_x + state_.region_w;
        target_rect.bottom = state_.region_y + state_.region_h;
        have_target = true;
    }

    use_wgc_ = false;
    wgc_hwnd_ = nullptr;
    // Changing the method in Settings gives WGC a fresh chance after an earlier failure.
    if (wgc_method_seen_ != state_.window_capture_method) {
        wgc_method_seen_ = state_.window_capture_method;
        wgc_disabled_ = false;
    }
    // WGC is OPT-IN (window_capture_method = "wgc", Settings > General > Window capture).
    if (is_window && have_target && capture_hwnd && state_.WindowCaptureWantsWgc() && !wgc_disabled_) {
        int ww = 0, wh = 0;
        if (HrWgcSupported() && HrWgcProbeWindow(capture_hwnd) &&
            HrWgcQueryWindowSize(capture_hwnd, state_.window_capture_area == "client", &ww, &wh) &&
            ww >= 16 && wh >= 16) {
            hr_di_destroy(di);
            use_wgc_ = true;
            wgc_hwnd_ = capture_hwnd;
            capture_output_idx_ = 0;
            capture_w_ = std::min(ww, 16384) & ~1;
            capture_h_ = std::min(wh, 16384) & ~1;
            crop_x_ = crop_y_ = crop_w_ = crop_h_ = 0;
            ComputeOutputDims(capture_w_, capture_h_, output_w_, output_h_);
            hr::log::info("Capture target (window): recording the window itself (Windows.Graphics.Capture) at " +
                        std::to_string(capture_w_) + "x" + std::to_string(capture_h_) + ", output " +
                        std::to_string(output_w_) + "x" + std::to_string(output_h_));
            HrWgcLog::Note("Window capture: recording the window itself, canvas " + std::to_string(capture_w_) + "x" +
                           std::to_string(capture_h_) + ", output " + std::to_string(output_w_) + "x" +
                           std::to_string(output_h_) + ", area=" + state_.window_capture_area +
                           ", smart=" + (state_.window_capture_smart ? "on" : "off") +
                           ", fps cap=" + std::to_string(state_.window_capture_fps_cap));
            return;
        }
        hr::log::warn("Window capture: Windows.Graphics.Capture isn't usable for this window "
                    "(unsupported Windows version, crash guard tripped, or Windows refused this window) - "
                    "using the SCREEN CROP instead: anything on top of the window will be recorded too.");
        HrWgcLog::Warn("Window capture: the window source can't be used for this window (unsupported Windows, crash "
                       "guard, or the window was refused / is smaller than 16x16) - using the screen crop.");
    } else if (is_window && have_target && !state_.WindowCaptureWantsWgc()) {
        hr::log::info("Window capture: using the screen-crop method (the default; Windows.Graphics.Capture is "
                    "opt-in in Settings) - anything on top of the window will be recorded too.");
    }

    if (have_target) {
        int tcx = (target_rect.left + target_rect.right) / 2;
        int tcy = (target_rect.top + target_rect.bottom) / 2;
        int count = hr_di_count(di);
        for (int i = 0; i < count; ++i) {
            int tx = 0, ty = 0, tw = 0, th = 0; float td = 96.0f;
            if (!hr_di_get(di, i, &tx, &ty, &tw, &th, &td)) continue;
            if (tcx >= tx && tcx < tx + tw && tcy >= ty && tcy < ty + th) {
                idx = i;
                break;
            }
        }
    }

    // Resolve real capture resolution from the selected monitor
    // (hr_di_get is 0-based, hence the state_.monitor_id -1 above).
    if (!hr_di_get(di, idx, &mx, &my, &mw, &mh, &dpi)) {
        idx = 0; // fell back to primary just below - keep the DXGI output index in sync with it
        hr_di_primary(di, &mx, &my, &mw, &mh, &dpi); // fall back to primary if the index is out of range
    }
    hr_di_destroy(di);
    capture_output_idx_ = idx;
    state_.monitor_left = mx;
    state_.monitor_top = my;

    {
        const int dx_count = hr_dx_output_count(0);
        for (int i = 0; i < dx_count; ++i) {
            int ox = 0, oy = 0, ow = 0, oh = 0;
            if (!hr_dx_output_desc(0, i, &ox, &oy, &ow, &oh, nullptr, 0)) continue;
            if (ox == mx && oy == my && ow == mw && oh == mh) {
                if (i != idx) {
                    hr::log::info("Capture: monitor list index " + std::to_string(idx) +
                                " is DXGI output " + std::to_string(i) + " (orderings differ).");
                }
                capture_output_idx_ = i;
                break;
            }
        }
    }

    capture_w_ = mw;
    capture_h_ = mh;
    if (capture_w_ % 2) capture_w_--;
    if (capture_h_ % 2) capture_h_--;

    ComputeOutputDims(mw, mh, output_w_, output_h_);

    crop_x_ = crop_y_ = crop_w_ = crop_h_ = 0;
    if (is_window || is_region) {
        if (have_target) {
            RECT r = target_rect;
            // Target rect is in virtual-desktop coordinates; crop_x_/y_ need to be relative to the
            // captured monitor's own frame (monitor_left/top, set above), matching what bgra_buf
            // actually holds.
            int wx = r.left - mx, wy = r.top - my;
            int ww = r.right - r.left, wh = r.bottom - r.top;
            // Clamp to the monitor bounds - hr_pl_set_capture_rect() also clamps defensively, but
            // doing it here too means output_w_/ output_h_ (computed from ww/wh below) reflect the
            // actual clamped crop size, not the pre-clamp one.
            if (wx < 0) { ww += wx; wx = 0; }
            if (wy < 0) { wh += wy; wy = 0; }
            if (wx + ww > capture_w_) ww = capture_w_ - wx;
            if (wy + wh > capture_h_) wh = capture_h_ - wy;
            if (ww % 2) ww--;
            if (wh % 2) wh--;

            if (ww > 0 && wh > 0) {
                crop_x_ = wx; crop_y_ = wy; crop_w_ = ww; crop_h_ = wh;
                ComputeOutputDims(ww, wh, output_w_, output_h_);
                hr::log::info(std::string("Capture target (") + (is_window ? "window" : "region") +
                            "): screen rect " + std::to_string(r.left) + "," + std::to_string(r.top) +
                            " -> " + std::to_string(r.right) + "," + std::to_string(r.bottom) +
                            " on monitor at " + std::to_string(mx) + "," + std::to_string(my) + " " +
                            std::to_string(mw) + "x" + std::to_string(mh) + " (DXGI output " +
                            std::to_string(capture_output_idx_) + ") -> crop " +
                            std::to_string(ww) + "x" + std::to_string(wh) + " at " +
                            std::to_string(wx) + "," + std::to_string(wy) + ", output " +
                            std::to_string(output_w_) + "x" + std::to_string(output_h_));
            } else if (is_window) {
                hr::log::warn("Window capture: '" + WindowTargetLabel() +
                            "' is entirely off the selected monitor - falling back to full desktop.");
            } else {
                hr::log::warn("Region capture: the selected region is entirely off the selected "
                            "monitor - falling back to full desktop.");
            }
        } else if (is_window) {
            // Window was closed/renamed since being picked, or isn't on screen anymore.
            hr::log::warn("Window capture: couldn't find the window '" +
                        WindowTargetLabel() + "' - falling back to full desktop.");
        }
        // is_region with !have_target can't happen (is_region already
        // requires region_w/h > 0, and have_target is unconditionally set
        // true for it above).
    }
}
