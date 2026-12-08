// rc_overlays.cpp - RecordingController: overlay feed / SyncOverlays() / window-layer resolve / RetargetWindowCapture().
// Split out of recording_controller.cpp; the code is unchanged.
#include "recording_controller_internal.h"

void RecordingController::RetargetWindowCapture() {
    if (!pipeline_) return;
    // Region's whole point is a fixed area of the screen - it must NOT
    // track anything, so this only ever applies to Window mode.
    if (!WindowTargetDefined()) return;
    // OPTIMIZATION (2.3): while the tracked window is gone, every ~20 Hz overlay
    // tick used to run a full EnumWindows()+title scan. Retry twice a second.
    // 7th pass: a window source (which never needs a crop rect) only checks four times a second.
    const auto now_tp = std::chrono::steady_clock::now();
    if ((window_track_lost_warned_ || pipeline_wgc_) && now_tp < next_window_retarget_) return;

    HWND hwnd = nullptr;
    RECT r{};
    if (!ResolveWindowTarget(hwnd, r)) {
        if (!window_track_lost_warned_) {
            window_track_lost_warned_ = true;
            hr::log::warn("Window capture: '" + WindowTargetLabel() +
                        "' is no longer available (closed or minimized) - keeping the last "
                        "captured picture until it's back.");
            HrWgcLog::Warn("Window target '" + WindowTargetLabel() + "' lost (closed / minimized / not matching any more) "
                           "- the last picture is kept, looking for it twice a second.");
        }
        next_window_retarget_ = now_tp + std::chrono::milliseconds(500);
        return;
    }
    // (ResolveWindowTarget already remembered the exact HWND in state_ - a retitled window (a browser
    // tab, an app's "*Unsaved" marker) keeps tracking the SAME window as long as "follow the window" is on.)

    // 7th pass: the source records a window by itself - nothing to crop, but when the program replaced its
    // window (new main window, the old handle is gone) the source has to be pointed at the new one.
    if (pipeline_wgc_) {
        next_window_retarget_ = now_tp + std::chrono::milliseconds(250);
        if (window_track_lost_warned_) {
            window_track_lost_warned_ = false;
            HrWgcLog::Note("Window target '" + WindowTargetLabel() + "' is back.");
        }
        if (hwnd != pipeline_wgc_hwnd_) {
            if (hr_pl_window_retarget(pipeline_, hwnd)) {
                HrWgcLog::Note("Window source follows the window to handle " +
                               std::to_string((unsigned long long)(uintptr_t)hwnd) + " ('" +
                               HR_WindowTitleUtf8(hwnd) + "').");
                pipeline_wgc_hwnd_ = hwnd;
                wgc_hwnd_ = hwnd;
                window_follow_failed_warned_ = false;
            } else if (!window_follow_failed_warned_) {
                window_follow_failed_warned_ = true;
                HrWgcLog::Warn("The window source cannot follow to another window handle (native "
                               "Windows.Graphics.Capture is bound to its window) - restart the recording to use the new one.");
            }
        }
        return;
    }

    int wx = r.left - state_.monitor_left, wy = r.top - state_.monitor_top;
    int ww = r.right - r.left, wh = r.bottom - r.top;
    if (wx < 0) { ww += wx; wx = 0; }
    if (wy < 0) { wh += wy; wy = 0; }
    if (wx + ww > capture_w_) ww = capture_w_ - wx;
    if (wy + wh > capture_h_) wh = capture_h_ - wy;
    if (ww % 2) ww--;
    if (wh % 2) wh--;

    if (ww <= 0 || wh <= 0) {
        if (!window_track_lost_warned_) {
            window_track_lost_warned_ = true;
            hr::log::warn("Window capture: '" + WindowTargetLabel() +
                        "' moved off the monitor being recorded - keeping the last "
                        "captured position until it's back on it.");
        }
        return;
    }
    window_track_lost_warned_ = false;

    if (wx == crop_x_ && wy == crop_y_ && ww == crop_w_ && wh == crop_h_) return; // hasn't moved/resized

    crop_x_ = wx; crop_y_ = wy; crop_w_ = ww; crop_h_ = wh;
    hr_pl_set_capture_rect(pipeline_, crop_x_, crop_y_, crop_w_, crop_h_);
}

void RecordingController::DestroyOverlayFeed() {
    if (ovfeed_) { hr_ovf_destroy(ovfeed_); ovfeed_ = nullptr; }
}

void RecordingController::SyncOverlays() {
    if (!pipeline_) {
        // pipeline - this retry is only for the idle/preview-only case.
        if (!state_.disable_preview && !state_.recording && preview_window_visible_) {   // hidden/suspended: don't rebuild the preview
            auto now = std::chrono::steady_clock::now();
            if (now >= next_preview_retry_) {
                int backoff_s = kPreviewRetryBaseSeconds;
                if (preview_retry_streak_ >= kPreviewRetryBackoffAfter) {
                    int shift = preview_retry_streak_ - kPreviewRetryBackoffAfter;
                    if (shift > 8) shift = 8; // avoid overflowing the left-shift below
                    int64_t scaled = (int64_t)kPreviewRetryBaseSeconds << shift;
                    backoff_s = (int)std::min<int64_t>(scaled, kPreviewRetryMaxSeconds);
                }
                next_preview_retry_ = now + std::chrono::seconds(backoff_s);
                EnsurePreview();
            }
        }
        return;
    }
    RetargetWindowCapture();

    // "Cursor" setting - cheap atomic store, fine to re-apply every tick rather than needing
    // its own change-tracking like the overlay list below (which is expensive enough per-tick
    // to be worth skipping when unchanged).
    // (The pointer is blended at its screen position, so it is left out while the Desktop layer is moved / resized.)
    hr_pl_set_include_cursor(pipeline_, (state_.cursor_enabled && state_.DesktopIsPlain()) ? 1 : 0);
    // GPU colour conversion (Settings > Video): only ever takes effect for NV12
    // output, i.e. hardware encoders - the capture loop checks that itself.
    hr_pl_set_gpu_convert(pipeline_, state_.gpu_convert ? 1 : 0);
    // Overlays blended on the GPU when the GPU path is in use (falls back to the CPU by itself).
    hr_pl_set_gpu_overlay(pipeline_, state_.gpu_overlay ? 1 : 0);

    // "#RRGGBB" -> (r,g,b); falls back to white on anything malformed
    // (missing '#', wrong length, non-hex digits) so a bad/empty value never
    // renders invisible black-on-black text.
    auto parseHexColor = [](const std::string &hex, unsigned char &r, unsigned char &g, unsigned char &b) {
        r = g = b = 255;
        if (hex.size() != 7 || hex[0] != '#') return;
        auto nyb = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int digits[6];
        for (int i = 0; i < 6; ++i) {
            digits[i] = nyb(hex[1 + i]);
            if (digits[i] < 0) return; // non-hex character -> keep the white fallback
        }
        r = (unsigned char)((digits[0] << 4) | digits[1]);
        g = (unsigned char)((digits[2] << 4) | digits[3]);
        b = (unsigned char)((digits[4] << 4) | digits[5]);
    };

    // Rebuilt into a member scratch vector (capacity is kept between ticks)
    std::vector<HrOverlayDesc> &descs = overlays_scratch_;
    descs.clear();
    descs.reserve(state_.overlays.size());
    for (auto &ov : state_.overlays) {
        HrOverlayDesc d{};
        std::strncpy(d.type, ov.type.c_str(), sizeof(d.type) - 1);
        if (ov.type == "region") {
            // monitor-relative pixels of the rectangle that is cut out of the captured monitor picture
            d.src_x = ov.rx - state_.monitor_left;
            d.src_y = ov.ry - state_.monitor_top;
            d.src_w = ov.rw;
            d.src_h = ov.rh;
        } else if (ov.type == "window") {
            ResolveWindowLayer(ov, d);
        }
        std::strncpy(d.text, ov.text.c_str(), sizeof(d.text) - 1);
        std::strncpy(d.image_path, ov.image_path.c_str(), sizeof(d.image_path) - 1);
        std::strncpy(d.input_json_path, ov.input_json_path.c_str(), sizeof(d.input_json_path) - 1);
        std::strncpy(d.input_png_path, ov.input_png_path.c_str(), sizeof(d.input_png_path) - 1);
        std::strncpy(d.webcam_name, ov.webcam_name.c_str(), sizeof(d.webcam_name) - 1);
        d.webcam_index = ov.webcam_index;
        d.x = ov.x; d.y = ov.y; d.w = ov.w; d.h = ov.h;
        d.visible = ov.visible ? 1 : 0;
        parseHexColor(ov.text_color, d.text_r, d.text_g, d.text_b);
        std::strncpy(d.font_name, ov.font_family.c_str(), sizeof(d.font_name) - 1);
        // ov.opacity is 0-100 (the UI slider's own units); HrOverlayDesc
        // wants 0-255 (what CompositeBgra actually multiplies alpha by).
        int pct = ov.opacity < 0 ? 0 : (ov.opacity > 100 ? 100 : ov.opacity);
        d.opacity = (unsigned char)((pct * 255 + 50) / 100);
        descs.push_back(d);
    }
    // The Desktop (main) layer when it is not the plain full-canvas picture. Appended at the END on purpose: the
    // compositor keeps its per-layer caches (webcams, GIFs...) by list position, and these entries must not shift
    // everyone else's. They are the backmost layers (the list is drawn from its end).
    //   closed eye / deleted : the picture is blanked ("desktop_hidden").
    //   moved / resized      : blanked, then the whole monitor picture is drawn again as a "region" layer into the
    //                          Desktop layer's rectangle (the compositor cuts it from the untouched capture).
    if (!state_.DesktopIsPlain()) {
        const int cw = capture_w_ > 0 ? capture_w_ : 1;
        const int ch = capture_h_ > 0 ? capture_h_ : 1;
        if (state_.DesktopShown() && state_.DesktopMoved()) {
            HrOverlayDesc d{};
            std::strncpy(d.type, "region", sizeof(d.type) - 1);
            d.src_x = 0; d.src_y = 0; d.src_w = cw; d.src_h = ch;
            d.x = state_.desktop_x; d.y = state_.desktop_y;
            d.w = state_.desktop_w; d.h = state_.desktop_h;
            d.visible = 1;
            d.opacity = 255;
            descs.push_back(d);
        }
        HrOverlayDesc d{};
        std::strncpy(d.type, "desktop_hidden", sizeof(d.type) - 1);
        d.visible = 1;
        d.w = cw;
        d.h = ch;
        d.opacity = 255;
        descs.push_back(d);
    }

    // SyncOverlays() runs on every preview timer tick (continuously, not just while
    // recording/dragging), but the overlay list itself only actually changes on a real
    // add/remove/drag/resize/edit.
    bool same = last_overlays_sent_valid_ &&
                last_overlays_sent_.size() == descs.size() &&
                (descs.empty() ||
                 std::memcmp(last_overlays_sent_.data(), descs.data(),
                             sizeof(HrOverlayDesc) * descs.size()) == 0);
    if (same) return;

    hr_pl_set_overlays(pipeline_, descs.empty() ? nullptr : descs.data(), (int)descs.size());
    last_overlays_sent_.swap(descs); // descs (== overlays_scratch_) keeps the old buffer for reuse
    last_overlays_sent_valid_ = true;
    // a ddagrab recording blends the same overlays through ffmpeg; its feeder gets the same list.
    if (ovfeed_)
        hr_ovf_set_overlays(ovfeed_, last_overlays_sent_.empty() ? nullptr : last_overlays_sent_.data(),
                            (int)last_overlays_sent_.size());
}

void RecordingController::ResolveWindowLayer(OverlayDef &ov, HrOverlayDesc &d) {
    if (!ov.visible) return;                       // a hidden layer is not followed
    LayerResolveState &st = layer_resolve_[ov.id];
    const auto now = std::chrono::steady_clock::now();
    if (now >= st.next) {
        HWND hw = nullptr;
        RECT r{};
        std::string how;
        if (HR_ResolveWindowTarget(HrWindowTargetFromLayer(ov), hw, r, &how) && hw) {
            st.found = true;
            st.rect = r;
            if (hw != ov.win_hwnd) {
                ov.win_hwnd = hw;
                if (ov.win_exe.empty()) ov.win_exe = HR_WindowExeName(hw);
                if (ov.win_class.empty()) ov.win_class = HR_WindowClassName(hw);
                const std::string msg = "Window layer '" + ov.id + "': now showing '" + HR_WindowTitleUtf8(hw) +
                                        "' (" + HR_WindowExeName(hw) + " / " + HR_WindowClassName(hw) +
                                        "), found by: " + how;
                if (msg != st.logged) { st.logged = msg; HrWgcLog::Info(msg); }
            }
            st.next = now + std::chrono::milliseconds(33);
        } else {
            st.found = false;
            if (ov.win_hwnd && !IsWindow(ov.win_hwnd)) ov.win_hwnd = nullptr;
            st.next = now + std::chrono::milliseconds(1000);   // searching = enumerating every window
        }
    }
    if (!st.found) return;                         // d.src_w == 0 -> the compositor draws nothing
    d.src_x = (int)st.rect.left - state_.monitor_left;
    d.src_y = (int)st.rect.top - state_.monitor_top;
    d.src_w = (int)(st.rect.right - st.rect.left);
    d.src_h = (int)(st.rect.bottom - st.rect.top);
    d.win_client_only = ov.win_area == "client" ? 1 : 0;
    d.win_fps_cap = ov.win_fps_cap;
    if (ov.win_method == "wgc" && ov.win_hwnd && HrWgcSupported()) {
        d.win_method = 1;
        d.hwnd = (long long)(intptr_t)ov.win_hwnd;
    }
}
