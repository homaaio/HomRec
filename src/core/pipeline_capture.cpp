// pipeline_capture.cpp - Pipeline::capture_loop(), the capture thread.
// Part of the Pipeline implementation; see pipeline_internal.h.
#include "pipeline_internal.h"

// -------------------------------------------------------------------------
// Main capture loop
// -------------------------------------------------------------------------
void Pipeline::capture_loop() {
#ifdef _WIN32
    // WIC (used by overlay_render.cpp to decode image overlays)
    // requires COM on the calling thread. Harmless if overlays are
    // never used -- CoUninitialize() below just undoes this.
    bool com_inited = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    // Start at a moderate priority; bumped to TIME_CRITICAL only while
    // actually recording (see the dynamic adjustment in the loop below).
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#if defined(HR_HAS_SET_THREAD_DESC)
    typedef HRESULT (WINAPI *PFN_SET_THREAD_DESC)(HANDLE, PCWSTR);
    static PFN_SET_THREAD_DESC set_thread_desc =
        (PFN_SET_THREAD_DESC)GetProcAddress(
            GetModuleHandleW(L"KernelBase.dll"), "SetThreadDescription");
    if (set_thread_desc) {
        set_thread_desc(GetCurrentThread(), L"HomRec Capture");
    }
#endif
#endif
    auto compute_frame_ns_recording = [&]() -> int64_t {
        const int f = fps.load(std::memory_order_relaxed);
        return (f > 0) ? (1'000'000'000LL / f) : (1'000'000'000LL / 30);
    };
    int64_t frame_ns_recording = compute_frame_ns_recording();
    auto compute_frame_ns_idle = [&]() {
        int want_fps = preview_fps.load(std::memory_order_relaxed);
        if (preview_low.load(std::memory_order_relaxed) && want_fps > kPreviewLowFps) want_fps = kPreviewLowFps;
        if (want_fps < 1) want_fps = 1;
        return (int64_t)(1'000'000'000LL / want_fps);
    };
    int64_t frame_ns_idle = compute_frame_ns_idle();
    bool was_recording = recording.load(std::memory_order_acquire);
    if (was_recording && sw_ctx && g_libs.sw_fine_timer) g_libs.sw_fine_timer(sw_ctx, 1);
    // Start at the pace matching the CURRENT mode.
    int64_t frame_ns = was_recording ? frame_ns_recording : frame_ns_idle;
    bool was_boosted = boost_priority.load(std::memory_order_relaxed);
    bool thread_is_high_prio = was_boosted;   // mirrors the SetThreadPriority() just below
    yuv_pool.SetBoost(was_boosted);
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), boost_priority.load(std::memory_order_relaxed)
                                              ? THREAD_PRIORITY_HIGHEST
                                              : THREAD_PRIORITY_ABOVE_NORMAL);
#endif

    int64_t last_preview_ns = 0;

    // timeout_ms = 2/3 frame (was 1/2) → fewer TIMEOUT drops
    int timeout_ms = static_cast<int>(frame_ns * 2 / 3'000'000LL);
    if (timeout_ms < 8)  timeout_ms = 8;
    if (timeout_ms > 33) timeout_ms = 33;

    int64_t fps_acc_frames = 0, fps_acc_start_ns = 0;

#ifdef _WIN32
    if (sw_ctx && g_libs.sw_start) { g_libs.sw_start(sw_ctx); last_preview_ns = 0; }  // the clock restarts at 0: a preview stamp from the OLD clock would freeze the preview until the new one caught up
#endif
    int64_t next_frame_ns = frame_ns;

    // OPT: see overlays_gen's declaration -- this snapshot is only
    // refreshed (under overlays_mtx) when the generation counter has
    // actually moved, instead of every single captured frame.
    std::vector<HrOverlayDesc> overlays_snapshot;
    // True only if some overlay would actually be DRAWN (same visibility/size test
    // OverlayCompositor::Apply() uses).
    bool overlays_active = false;
    // 8th pass: some overlay reads / blanks the captured monitor picture (region / window / hidden
    // Desktop layer) - that picture only exists as BGRA on the CPU, so no GPU colour conversion.
    bool overlays_need_base = false;
    uint64_t last_overlays_gen = (uint64_t)-1; // sentinel: forces the first copy below
    bool warned_bad_crop = false;              // see the crop clamp below - log it once, not per frame

    // The whole loop below now runs inside a try/catch.
    struct CursorSig {
        int vis = 0, x = 0, y = 0;
        unsigned long long handle = 0;
        int64_t bucket = -1;
        bool operator==(const CursorSig &o) const {
            return vis == o.vis && x == o.x && y == o.y && handle == o.handle && bucket == o.bucket;
        }
    };
    auto read_cursor_sig = [&]() -> CursorSig {
        CursorSig sg;
#ifdef _WIN32
        hr_cursor_state(&sg.vis, &sg.x, &sg.y, &sg.handle);
#endif
        sg.bucket = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
        return sg;
    };
    CursorSig gpu_emit_sig;      // pointer state baked into the last GPU-path frame we queued
    bool gpu_emit_valid = false; // the picture at the back of the queue came from the GPU path
    // CPU path: the pool's picture is the converted picture WITHOUT the pointer (it is blended into a
    // private copy), so what the last queued frame shows is tracked separately.
    CursorSig cpu_emit_sig;
    bool cpu_emit_valid = false;
    int  cpu_emit_w = 0, cpu_emit_h = 0;

    // ---- timestamped pipe bookkeeping (capture thread only) ----
    // Every recording tick owns one slot on the constant-fps timeline (plus the catch-up slots
    // when the loop ran late). A picture that changed is queued with its slot; an unchanged tick
    // queues nothing and ffmpeg repeats the previous picture across the gap.
    int64_t ts_next_slot = 0;
    bool    ts_have_frame = false;   // at least one picture was queued in this recording
    auto ts_on = [&]() -> bool {
        return ts_fps.load(std::memory_order_relaxed) > 0 && recording.load(std::memory_order_acquire);
    };
    auto ts_take_slot = [&](int extra) -> int64_t {
        // The picture is "now": the `extra` slots the loop was late by still show the previous one.
        const int64_t pts = ts_next_slot + extra;
        ts_next_slot = pts + 1;
        ts_end_slot.store(ts_next_slot, std::memory_order_release);
        return pts;
    };
    bool preview_suppressed = false;   // GPU zero-copy hand-over moved the buffer the preview reads
    bool tex_pv_tick = false;          // this tick hands GPU textures to the encoder: the thumbnail needs its own read-back

    // Make the frame at the back of the queue last `1 + extra` slots longer.
    auto try_merge_last = [&](int extra) -> bool {
        std::lock_guard<std::mutex> lock(pipe_queue_mtx);
        if (pipe_queue.empty()) return false;
        int r = pipe_queue.back().repeat + 1 + extra;
        pipe_queue.back().repeat = std::min(r, 240);
        return true;
    };
    // Conversion writes into a buffer recycled from the free-list (filled by
    // the writer thread once it's done with a frame) - no per-frame heap
    // allocation.
    auto take_free_buf = [&](size_t needed) -> std::vector<uint8_t> {
        std::vector<uint8_t> b;
        {
            std::lock_guard<std::mutex> lock(free_bufs_mtx);
            if (!free_bufs.empty()) {
                b = std::move(free_bufs.front());
                free_bufs.pop();
            }
        }
        if (b.size() != needed) b.resize(needed);
        return b;
    };
    // Hand a finished frame to the writer thread (moved, not copied). `qf` carries the picture (owned or shared).
    auto enqueue_qf = [&](QueuedFrame qf, int extra_slots_, int64_t pts) {
        std::vector<uint8_t> dropped;  // popped outside free_bufs_mtx to avoid nested locks
        int carried_repeat = 0;        // timeline slots owned by an evicted entry
        {
            std::lock_guard<std::mutex> lock(pipe_queue_mtx);

            // Backpressure: the queue is capped at MAX_QUEUE_SIZE entries.
            if (pipe_queue.size() >= MAX_QUEUE_SIZE) {
                dropped = std::move(pipe_queue.front().data);
                // Raw pipe: the evicted picture's slots move to the new one. Timestamped pipe: its
                // slots are simply covered by the picture before it (ffmpeg fills the gap).
                carried_repeat = (pts < 0) ? pipe_queue.front().repeat : 0;
                pipe_queue.pop();      // an evicted shared picture just drops its reference here
                frames_dropped.fetch_add(1, std::memory_order_relaxed);
                frames_stalled.fetch_add(1, std::memory_order_relaxed);
            }

            qf.repeat = (pts < 0) ? std::min(1 + extra_slots_ + carried_repeat, 240) : 1;
            qf.pts    = pts;
            pipe_queue.push(std::move(qf));
            pipe_queue_cv.notify_one();
        }

        if (!dropped.empty()) {
            std::lock_guard<std::mutex> lock(free_bufs_mtx);
            if (free_bufs.size() < MAX_FREE_BUFS)
                free_bufs.push(std::move(dropped));
        }
    };
    auto enqueue_frame = [&](std::vector<uint8_t> &yuv_frame, int extra_slots_,
                             int fw, int fh, bool fnv12, int64_t pts) {
        QueuedFrame qf;
        qf.data = std::move(yuv_frame);
        qf.w = fw; qf.h = fh; qf.nv12 = fnv12;
        enqueue_qf(std::move(qf), extra_slots_, pts);
    };
    // Same for a picture shared with the PicPool: nothing is copied, the writer reads it in place.
    auto enqueue_pic = [&](PicPool::Buf pic, int extra_slots_, int fw, int fh, bool fnv12, int64_t pts) {
        QueuedFrame qf;
        qf.sh = std::move(pic);
        qf.w = fw; qf.h = fh; qf.nv12 = fnv12;
        enqueue_qf(std::move(qf), extra_slots_, pts);
    };

    // Texture twin of enqueue_frame(): the queue entry owns one reference to the NV12 texture.
    auto enqueue_tex = [&](void *tex_ptr, int fw, int fh, int64_t pts) {
        std::vector<uint8_t> dropped;
        {
            std::lock_guard<std::mutex> lock(pipe_queue_mtx);
            if (pipe_queue.size() >= MAX_QUEUE_SIZE) {
                dropped = std::move(pipe_queue.front().data);
                pipe_queue.pop();            // an evicted texture entry releases its reference here
                frames_dropped.fetch_add(1, std::memory_order_relaxed);
                frames_stalled.fetch_add(1, std::memory_order_relaxed);
            }
            QueuedFrame qf;
            qf.tex    = TexRef(tex_ptr);
            qf.repeat = 1;
            qf.pts    = pts;
            qf.w = fw; qf.h = fh; qf.nv12 = true;
            pipe_queue.push(std::move(qf));
            pipe_queue_cv.notify_one();
        }
        if (!dropped.empty()) {
            std::lock_guard<std::mutex> lock(free_bufs_mtx);
            if (free_bufs.size() < MAX_FREE_BUFS) free_bufs.push(std::move(dropped));
        }
    };

    // ---- stall diagnostics ------------------------------------------------- A benchmark of
    // a game with the recorder running showed a 0.1 FPS minimum that the logs could not
    // attribute to anything.
    using hitch_clock = std::chrono::steady_clock;
    hitch_clock::time_point hitch_last_tick{};
    bool   hitch_last_valid = false;
    int    hitch_count = 0, hitch_logged = 0;
    double hitch_worst_ms = 0.0, last_cap_ms = 0.0;
    // Where the previous tick spent its time (benchmark logs: a 6 s hitch of which the DXGI reset was only 2.5 s):
    // everything before the capture call (GPU path size/enable checks), the DXGI reset, and - by subtraction - the rest.
    double last_prep_ms = 0.0, last_reset_ms = 0.0;
    // Idle release: drop recycled CPU frame buffers after 5 s without a new picture
    // (static desktop). take_free_buf()/enqueue_* reallocate them on demand.
    hitch_clock::time_point last_new_picture = hitch_clock::now();
    bool idle_bufs_released = false;
    bool gpu_buf_released = false;   // nv12_buf freed idle; re-created/redrawn from desk_tex on demand

    // Preview tick (Preview FPS setting). A lambda so the GPU zero-copy branch can run it BEFORE it
    // hands nv12_buf over to the writer - the thumbnail reads that buffer.
    auto preview_due = [&](int64_t &now_ns) -> bool {
#ifdef _WIN32
        now_ns = (sw_ctx && g_libs.sw_elapsed_ns)
                      ? g_libs.sw_elapsed_ns(sw_ctx)
                      : next_frame_ns; // fallback: still monotonic
        int want_fps = preview_fps.load(std::memory_order_relaxed);
        if (preview_low.load(std::memory_order_relaxed) && want_fps > kPreviewLowFps) want_fps = kPreviewLowFps;
        if (want_fps < 1) want_fps = 1;
        int64_t preview_interval_ns = 1'000'000'000LL / want_fps;
        return preview_needed.load(std::memory_order_relaxed) &&
               now_ns - last_preview_ns >= preview_interval_ns;
#else
        (void)now_ns;
        return false;
#endif
    };
    auto preview_if_due = [&]() {
#ifdef _WIN32
        int64_t now_ns = 0;
        if (!preview_suppressed && preview_due(now_ns)) {
            last_preview_ns = now_ns;
            if (tex_pv_tick) {
                // Texture path: nothing was read back for the encoder, so fetch the thumbnail source
                // separately (small, async, at preview rate - see hr_dx_nv12_preview()).
                if (hr_dx_nv12_preview(dx_ctx, nv12_buf.data(), 1)) {
                    frame_nv12 = nv12_buf.data();
                    update_preview();
                }
            } else {
                update_preview();
            }
        }
#endif
    };

    try {
    while (running.load(std::memory_order_relaxed)) {
        preview_suppressed = false;
        tex_pv_tick = false;
        if (paused.load(std::memory_order_relaxed)) {
            hitch_last_valid = false;   // a pause is not a stall
#ifdef _WIN32
            // auto_pause_on_idle: keep taking and discarding frames, or the screen waking up is never noticed
            if (activity_watch.load(std::memory_order_relaxed) && !wgc_mode && dx_ctx)
                hr_dx_activity_drain(dx_ctx, 20);
            else
#endif
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            fps_acc_frames = 0; fps_acc_start_ns = 0;   // same stale-clock problem for the measured-fps stat
#ifdef _WIN32
            if (sw_ctx && g_libs.sw_start) { g_libs.sw_start(sw_ctx); last_preview_ns = 0; }  // the clock restarts at 0: a preview stamp from the OLD clock would freeze the preview until the new one caught up
#endif
            next_frame_ns = frame_ns;
            continue;
        }

        // Recording can start/stop mid-flight on this same pipeline now (see
        // hr_pl_set_recording()/RecordingController's preview reuse) - react to that instead of
        // only sizing pacing/ priority once when the thread was first created.
        {
            const bool is_recording_now = recording.load(std::memory_order_acquire);
            // Live-apply Target FPS / Preview FPS changes (cheap atomic
            // loads) even when the recording state itself didn't flip.
            {
                const int64_t new_rec_ns = compute_frame_ns_recording();
                if (new_rec_ns != frame_ns_recording) {
                    frame_ns_recording = new_rec_ns;
                    next_frame_ns = 0; // resync pacing to the new cadence
                }
                frame_ns_idle = compute_frame_ns_idle();
                const int64_t want_ns = is_recording_now ? frame_ns_recording : frame_ns_idle;
                if (want_ns != frame_ns) {
                    frame_ns = want_ns;
                    next_frame_ns = 0;
                }
            }
            if (is_recording_now != was_recording) {
                was_recording = is_recording_now;
                if (sw_ctx && g_libs.sw_fine_timer) g_libs.sw_fine_timer(sw_ctx, is_recording_now ? 1 : 0);   // 1 ms system timer only while recording
                if (!is_recording_now && hitch_count > 0) {
                    hr::log::info("Capture hitches this recording: " + std::to_string(hitch_count) +
                                " (worst " + std::to_string((long long)hitch_worst_ms) + " ms between two capture ticks)");
                }
                hitch_count = 0; hitch_logged = 0; hitch_worst_ms = 0.0; hitch_last_valid = false;
                pic_pool.Drop();          // pixel format / size may differ next recording
                cpu_emit_valid = false;
                gpu_emit_valid = false;
                ts_next_slot = 0;         // a new recording starts a new timeline
                ts_have_frame = false;
                ts_end_slot.store(0, std::memory_order_release);
                gpu_buf_released = false;
                gpu_fail_count = 0;       // a new recording gets a fresh GPU-path retry budget
                if (gpu_fail_transient) { gpu_failed = false; gpu_fail_transient = false; }
                if (!is_recording_now) frame_ns_idle = compute_frame_ns_idle();
                frame_ns = is_recording_now ? frame_ns_recording : frame_ns_idle;
                next_frame_ns = 0; // resync pacing to "now" rather than an old cadence
                // fps_acc_frames/fps_acc_start_ns (the
                // "measured actual capture fps" stat shown in the UI)
                fps_acc_frames = 0;
                fps_acc_start_ns = 0;
#ifdef _WIN32
                if (sw_ctx && g_libs.sw_start) { g_libs.sw_start(sw_ctx); last_preview_ns = 0; }  // the clock restarts at 0: a preview stamp from the OLD clock would freeze the preview until the new one caught up
#endif
            }
        }

        {
            const auto t_now = hitch_clock::now();
            if (hitch_last_valid && was_recording) {
                const double gap_ms = std::chrono::duration<double, std::milli>(t_now - hitch_last_tick).count();
                const double limit_ms = std::max(250.0, (double)frame_ns / 1e6 * 6.0);
                if (gap_ms > limit_ms) {
                    ++hitch_count;
                    if (gap_ms > hitch_worst_ms) hitch_worst_ms = gap_ms;
                    if (hitch_logged < 15) {
                        ++hitch_logged;
                        hr::log::warn("Capture hitch: " + std::to_string((long long)gap_ms) +
                                    " ms between two capture ticks (expected ~" +
                                    std::to_string((long long)(frame_ns / 1000000)) + " ms); the capture call before it took " +
                                    std::to_string((long long)last_cap_ms) + " ms" +
                                    (logged_lost_ ? ", DXGI capture was lost at that time" : "") +
                                    " [that tick: " + std::to_string((long long)last_prep_ms) + " ms before the capture call, " +
                                    std::to_string((long long)last_reset_ms) + " ms DXGI reset, " +
                                    std::to_string((long long)std::max(0.0, gap_ms - last_prep_ms - last_cap_ms - last_reset_ms)) +
                                    " ms after it (convert/queue/pacing)]" +
                                    (hitch_logged == 15 ? " (further hitches are only counted)" : ""));
                    }
                }
            }
            hitch_last_tick = t_now;
            hitch_last_valid = true;
        }

#ifdef _WIN32
        bool want_boost = boost_priority.load(std::memory_order_relaxed);
        const bool want_high_prio = want_boost && !light_cpu_path.load(std::memory_order_relaxed);
        if (want_boost != was_boosted) {
            was_boosted = want_boost;
            yuv_pool.SetBoost(want_boost);
        }
        if (want_high_prio != thread_is_high_prio) {
            thread_is_high_prio = want_high_prio;
            SetThreadPriority(GetCurrentThread(), want_high_prio
                                  ? THREAD_PRIORITY_HIGHEST
                                  : THREAD_PRIORITY_ABOVE_NORMAL);
        }
#endif

#ifdef _WIN32
        if (sw_ctx && g_libs.sw_sleep_until) {
            for (;;) {
                int64_t now_ns = g_libs.sw_elapsed_ns ? g_libs.sw_elapsed_ns(sw_ctx) : next_frame_ns;
                int64_t remaining = next_frame_ns - now_ns;
                if (remaining <= 15'000'000LL) {
                    g_libs.sw_sleep_until(sw_ctx, next_frame_ns);
                    break;
                }
                if (!running.load(std::memory_order_relaxed)) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
        } else {
            std::this_thread::sleep_for(std::chrono::nanoseconds(frame_ns));
        }
#else
        std::this_thread::sleep_for(std::chrono::nanoseconds(frame_ns));
#endif
        next_frame_ns += frame_ns;

        if (!running.load(std::memory_order_relaxed)) break;

        // Overlay list: refreshed here (once per overlay-config change, see
        // overlays_gen) rather than after the capture, because whether any
        // overlay is active decides which capture path this tick can use.
        {
            uint64_t gen = overlays_gen.load(std::memory_order_relaxed);
            if (gen != last_overlays_gen) {
                std::lock_guard<std::mutex> lock(overlays_mtx);
                overlays_snapshot = overlays;
                last_overlays_gen = gen;
                overlays_active = false;
                overlays_need_base = false;
                for (const auto &o : overlays_snapshot) {
                    if (HrOverlayDrawsAnything(o)) overlays_active = true;
                    if (HrOverlayNeedsBgraBase(o)) overlays_need_base = true;
                }
                if (!overlays_active) overlay_compositor.ReleaseLiveSources();
            }
        }

        int c_x, c_y, c_w, c_h;
        {
            std::lock_guard<std::mutex> crop_lk(crop_mtx);
            c_x = crop_x; c_y = crop_y; c_w = crop_w; c_h = crop_h;
        }
        // If a crop was requested but doesn't fit the frame DXGI is actually delivering (e.g.
        if (c_w > 0 && c_h > 0 &&
            (c_x < 0 || c_y < 0 || c_x + c_w > src_w || c_y + c_h > src_h)) {
            if (!warned_bad_crop) {
                warned_bad_crop = true;
                hr::log::warn("Capture crop " + std::to_string(c_w) + "x" + std::to_string(c_h) + " at " +
                            std::to_string(c_x) + "," + std::to_string(c_y) +
                            " doesn't fit the captured frame " + std::to_string(src_w) + "x" +
                            std::to_string(src_h) + " - clamping it (wrong monitor/size resolved?).");
            }
            if (c_x < 0) { c_w += c_x; c_x = 0; }
            if (c_y < 0) { c_h += c_y; c_y = 0; }
            if (c_x + c_w > src_w) c_w = src_w - c_x;
            if (c_y + c_h > src_h) c_h = src_h - c_y;
            c_w &= ~1; c_h &= ~1;
        }
        const bool do_crop = c_w > 0 && c_h > 0 && c_x >= 0 && c_y >= 0 &&
                             c_x + c_w <= src_w && c_y + c_h <= src_h;

        bool gpu_tick = false;
        bool tex_tick = false;           // GPU path, and the picture goes to the in-process encoder as a texture
        TexRef tex_hold;                 // the texture of this tick (released at the end of the iteration if unused)
        int  gpu_enc_w = 0, gpu_enc_h = 0;
        // Source rectangle in the DESKTOP's CURRENT pixel space (see the mode-change
        // note below) and the size of the region it covers - used for the capture
        // call and for placing the mouse pointer.
        int  gpu_sl = 0, gpu_st = 0, gpu_sr = 0, gpu_sb = 0;
#ifdef _WIN32
        // A GPU error that may be transient (display mode switch, driver hiccup) is
        // retried a few times instead of giving up for the whole recording.
        if (gpu_failed && gpu_fail_transient && gpu_fail_count < 3 &&
            std::chrono::steady_clock::now() >= gpu_retry_at) {
            gpu_failed = false;
            gpu_fail_transient = false;
        }
        std::string gpu_off_why;   // why gpu_convert (ON) is not used on this tick; logged once below
        if (gpu_convert.load(std::memory_order_relaxed) && !gpu_failed) {
            if (wgc_mode) gpu_off_why = "window capture (WGC) does not use it";
            else if (overlays_need_base) gpu_off_why = "an overlay needs the BGRA base frame (CPU compositing)";
            else if (!yuv_pool.IsNv12()) gpu_off_why = "the encoder takes I420 (software encoder), not NV12";
            else if (!g_libs.dx_get_size) gpu_off_why = "the capture library has no size query";
        }
        if (!gpu_failed && !wgc_mode && !overlays_need_base && gpu_convert.load(std::memory_order_relaxed) &&
            recording.load(std::memory_order_acquire) && yuv_pool.IsNv12() &&
            g_libs.dx_get_size) {
            int real_w = 0, real_h = 0;
            g_libs.dx_get_size(dx_ctx, &real_w, &real_h);
            const int src_rw = do_crop ? c_w : src_w;
            const int src_rh = do_crop ? c_h : src_h;
            const int rq_w = out_w.load(std::memory_order_relaxed);
            const int rq_h = out_h.load(std::memory_order_relaxed);
            gpu_enc_w = (rq_w > 0) ? rq_w : src_rw;
            gpu_enc_h = (rq_h > 0) ? rq_h : src_rh;
            // Overlays are blended into the finished NV12 frame (OverlayCompositor::ApplyNv12), which
            // only works when that frame is the same size as the space overlay coordinates live in (no
            // GPU downscale).
            // With GPU overlays the layers are drawn BEFORE the video processor scales the picture,
            // so a scaled output no longer blocks the GPU path; only the CPU compositor needs equal sizes.
            const bool gpu_ov_possible = overlays_active && gpu_overlay.load(std::memory_order_relaxed) &&
                                         !gpu_ov_failed_;
            const bool ov_blocks_gpu = overlays_active && !gpu_ov_possible &&
                                       (gpu_enc_w != src_rw || gpu_enc_h != src_rh);
            // DISPLAY MODE CHANGED MID-RECORDING (typical: a game switches the desktop to its own
            // resolution right after Start): the buffers and the encoder were sized for src_w x src_h,
            // but DXGI now delivers real_w x real_h.
            const bool size_changed = (real_w != src_w || real_h != src_h);
            if (!ov_blocks_gpu &&
                real_w > 0 && real_h > 0 && src_w > 0 && src_h > 0 &&
                src_rw > 0 && src_rh > 0 &&
                gpu_enc_w >= 2 && gpu_enc_h >= 2 && !(gpu_enc_w & 1) && !(gpu_enc_h & 1)) {
                if (!size_changed) {
                    gpu_sl = do_crop ? c_x : 0;           gpu_st = do_crop ? c_y : 0;
                    gpu_sr = do_crop ? c_x + c_w : src_w; gpu_sb = do_crop ? c_y + c_h : src_h;
                } else {
                    auto mx = [&](int v) { return (int)(((long long)v * real_w) / src_w); };
                    auto my = [&](int v) { return (int)(((long long)v * real_h) / src_h); };
                    gpu_sl = do_crop ? mx(c_x) : 0;           gpu_st = do_crop ? my(c_y) : 0;
                    gpu_sr = do_crop ? mx(c_x + c_w) : real_w; gpu_sb = do_crop ? my(c_y + c_h) : real_h;
                    if (gpu_sr > real_w) gpu_sr = real_w;
                    if (gpu_sb > real_h) gpu_sb = real_h;
                    if (gpu_sr - gpu_sl < 2 || gpu_sb - gpu_st < 2) {
                        gpu_sl = 0; gpu_st = 0; gpu_sr = real_w; gpu_sb = real_h;
                    }
                    if (!logged_gpu_scale_) {
                        logged_gpu_scale_ = true;
                        hr::log::info("GPU path: desktop is now " + std::to_string(real_w) + "x" + std::to_string(real_h) +
                                    " (recording was started at " + std::to_string(src_w) + "x" + std::to_string(src_h) +
                                    ") - the video processor scales it to " + std::to_string(gpu_enc_w) + "x" +
                                    std::to_string(gpu_enc_h) + " on the GPU (no CPU fallback).");
                    }
                }
                if (!size_changed) logged_gpu_scale_ = false;
                if (!hr_dx_gpu_enable(dx_ctx, gpu_enc_w, gpu_enc_h,
                                      bgra_buf.empty() ? nullptr : bgra_buf.data())) {
                    gpu_failed = true;
                    hr::log::warn("GPU colour conversion unavailable on this adapter (D3D11 video "
                                "processor cannot do BGRA->NV12) -- using the CPU converter.");
                } else if (hr_dx_gpu_ready(dx_ctx)) {
                    const size_t nv_need = (size_t)gpu_enc_w * gpu_enc_h * 3 / 2;
                    if (nv12_buf.size() != nv_need && !gpu_buf_released)
                        { nv12_buf.assign(nv_need, 0); nv12_valid = false; nv12_clean = false; }
                    gpu_tick = true;
                }
            } else {
                if (ov_blocks_gpu)
                    gpu_off_why = "CPU-composited overlays need the output to be the same size as the capture area";
                else
                    gpu_off_why = "capture/encode size is invalid or odd (" + std::to_string(src_rw) + "x" + std::to_string(src_rh) +
                                  " -> " + std::to_string(gpu_enc_w) + "x" + std::to_string(gpu_enc_h) + ")";
            }
        }
        if (!gpu_off_why.empty() && !logged_gpu_off_ && recording.load(std::memory_order_acquire)) {
            logged_gpu_off_ = true;
            hr::log::info("GPU colour conversion is ON in settings but not used: " + gpu_off_why + ".");
        }
#endif

        // Capture
#ifdef _WIN32
        // Tell the priority logic (this thread, next iteration, and the
        // writer thread) whether this tick is on the cheap GPU path.
        if (light_cpu_path.load(std::memory_order_relaxed) != gpu_tick)
            light_cpu_path.store(gpu_tick, std::memory_order_relaxed);
        if (!g_libs.dx_capture) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        // ====== overlays blended on the GPU ======
        // The layers go to the DXGI context now; the capture below draws them onto the desktop copy
        // before the video processor converts it (no CPU ApplyNv12 pass, no per-frame blending work).
        bool gpu_ov_tick = false;
        if (!wgc_mode && dx_ctx) {
            if (gpu_tick && overlays_active && !gpu_ov_failed_ && gpu_overlay.load(std::memory_order_relaxed)) {
                bool collected = false;
                try {
                    overlay_compositor.CollectGpuLayers(overlays_snapshot,
                                                        fps_actual.load(std::memory_order_relaxed), gpu_layers_);
                    collected = true;
                } catch (const std::exception &e) {
                    hr::log::error(std::string("Overlay layer collection threw (") + e.what() + ") -- using the CPU compositor.");
                } catch (...) {
                    hr::log::error("Overlay layer collection threw an unknown exception -- using the CPU compositor.");
                }
                if (collected) {
                    int real_w = 0, real_h = 0;
                    g_libs.dx_get_size(dx_ctx, &real_w, &real_h);
                    // Overlay coordinates live in the (cropped) frame of the size recording started at;
                    // the desktop texture is real_w x real_h (different only after a display mode change).
                    const double fx = (src_w > 0 && real_w > 0) ? (double)real_w / src_w : 1.0;
                    const double fy = (src_h > 0 && real_h > 0) ? (double)real_h / src_h : 1.0;
                    for (auto &g : gpu_layers_) {
                        g.dst_x = gpu_sl + (int)std::lround(g.dst_x * fx);
                        g.dst_y = gpu_st + (int)std::lround(g.dst_y * fy);
                        g.dst_w = std::max(1, (int)std::lround(g.dst_w * fx));
                        g.dst_h = std::max(1, (int)std::lround(g.dst_h * fy));
                    }
                    if (hr_dx_gpu_overlay_set(dx_ctx, gpu_layers_.data(), (int)gpu_layers_.size())) {
                        gpu_ov_tick = true;
                        gpu_ov_pushed_ = !gpu_layers_.empty();
                        if (!logged_gpu_ov_) {
                            logged_gpu_ov_ = true;
                            hr::log::info("Overlays: blended on the GPU (" + std::to_string(gpu_layers_.size()) +
                                        " layer(s), before the NV12 conversion) - no CPU compositing per frame.");
                        }
                    }
                }
                if (!gpu_ov_tick) {
                    // Not available (no shader compiler / driver refusal / error): from now on the CPU
                    // compositor draws them. This tick is skipped so the GPU-path conditions above are
                    // re-evaluated with the overlays on the CPU (they need the unscaled frame size).
                    gpu_ov_failed_ = true;
                    gpu_ov_pushed_ = false;
                    hr_dx_gpu_overlay_set(dx_ctx, nullptr, 0);
                    hr::log::warn("GPU overlay blending unavailable - overlays are composited on the CPU instead.");
                    continue;
                }
            } else if (gpu_ov_pushed_) {
                hr_dx_gpu_overlay_set(dx_ctx, nullptr, 0);     // overlays gone / CPU tick: clear the GPU list
                gpu_ov_pushed_ = false;
            }
        }
        // Overlays that still have to be drawn by the CPU on this tick's picture.
        const bool ov_cpu_tick = overlays_active && !gpu_ov_tick;

        // The idle release dropped nv12_buf; overlays or preview appeared meanwhile, so bring the
        // clean GPU picture back from desk_tex (the redrawn frame then feeds overlay/preview as usual).
        if (gpu_tick && gpu_buf_released && nv12_buf.empty() &&
            (overlays_active || preview_needed.load(std::memory_order_relaxed))) {
            nv12_buf.assign((size_t)gpu_enc_w * gpu_enc_h * 3 / 2, 0);
            gpu_buf_released = false;
            nv12_clean = false;
            hr_dx_nv12_invalidate(dx_ctx);
        }

        // In-process encoder with GPU textures: only while nothing has to be drawn on the picture by the CPU
        // (pointer / overlays), otherwise the picture is read back as before.
        tex_tick = gpu_tick && !wgc_mode && mf_sink.load(std::memory_order_acquire) != nullptr &&
                   mf_tex_ok.load(std::memory_order_acquire) && !ov_cpu_tick &&
                   !include_cursor.load(std::memory_order_relaxed) && ts_on();
        int ret;
        const auto t_cap0 = hitch_clock::now();
        last_prep_ms  = std::chrono::duration<double, std::milli>(t_cap0 - hitch_last_tick).count();
        last_reset_ms = 0.0;
        if (gpu_tick) {
            if (tex_tick) {
                void *tex_new = nullptr;
                ret = hr_dx_capture_nv12_tex(dx_ctx, timeout_ms, gpu_sl, gpu_st, gpu_sr, gpu_sb, &tex_new);
                if (tex_new) tex_hold = TexRef(tex_new);
            } else {
                ret = hr_dx_capture_nv12(dx_ctx, nv12_buf.empty() ? nullptr : nv12_buf.data(),
                                         timeout_ms, gpu_sl, gpu_st, gpu_sr, gpu_sb);
                if (ret == HR_DX_NEED_OUT) {
                    // Probe found a new picture / redraw need: allocate the read-back buffer and
                    // fetch the picture (from desk_tex) now.
                    nv12_buf.assign((size_t)gpu_enc_w * gpu_enc_h * 3 / 2, 0);
                    gpu_buf_released = false;
                    ret = hr_dx_capture_nv12(dx_ctx, nv12_buf.data(), timeout_ms,
                                             gpu_sl, gpu_st, gpu_sr, gpu_sb);
                    if (ret != HR_DX_OK) nv12_valid = false;
                }
            }
            if (ret == HR_DX_ERROR) {
                // Not fatal for the pipeline: stop using the GPU path and let
                // the classic one (which resyncs from the GPU-side desktop copy)
                ++gpu_fail_count;
                gpu_failed = true;
                gpu_fail_transient = true;
                gpu_retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                hr::log::warn(std::string("GPU colour conversion failed at runtime -- falling back to the CPU converter") +
                            (gpu_fail_count < 3 ? " (will retry the GPU path in 3 s)." : " for the rest of this recording."));
                continue;
            }
        } else {
            const size_t bgra_need = (size_t)src_w * src_h * 4;
            if (bgra_buf.size() != bgra_need) bgra_buf.resize(bgra_need);
            ret = g_libs.dx_capture(dx_ctx, bgra_buf.data(), timeout_ms);
        }
#else
        int ret = HR_DX_ERROR;
#endif
#ifdef _WIN32
        last_cap_ms = std::chrono::duration<double, std::milli>(hitch_clock::now() - t_cap0).count();
#endif
        if (ret == HR_DX_TIMEOUT) {
            // A timeout here does NOT mean capture failed -- DXGI's AcquireNextFrame() times out by
            // design whenever the desktop simply hasn't changed since the last frame (e.g.
            frames_dropped.fetch_add(1, std::memory_order_relaxed);
            logged_lost_ = false;
            // Deliberately NOT `continue`-ing here (see comment above) -- fall through to the shared
            // capture-success path below, which will re-convert/re-queue whatever's still in bgra_buf
            // from the last real frame.
        } else if (ret == HR_DX_LOST) {
            if (!logged_lost_) {
                hr::log::warn(wgc_mode ? "Window capture lost (GPU reset) -- resetting"
                                     : "DXGI capture lost (display mode change, UAC prompt, or GPU reset) -- resetting");
                logged_lost_ = true;
            }
#ifdef _WIN32
            auto now = std::chrono::steady_clock::now();
            if (g_libs.dx_reset && now >= next_reset_attempt_) {
                // CRASHFIX: this return value used to be thrown away ("whether or not that succeeded" -
                // see below), so a reset that failed to re-acquire the duplication interface (e.g.
                const auto t_reset0 = hitch_clock::now();
                int reset_ok = g_libs.dx_reset(dx_ctx);
                const double reset_ms = std::chrono::duration<double, std::milli>(hitch_clock::now() - t_reset0).count();
                last_reset_ms = reset_ms;
                if (reset_ms >= 100.0)
                    hr::log::warn("DXGI reset took " + std::to_string((long long)reset_ms) + " ms (" +
                                (reset_ok ? "ok" : "failed") + ") - the capture thread was busy that long.");
                if (!reset_ok) {
                    if (!logged_reset_fail_) {
                        hr::log::warn("DXGI reset failed (capture surface still unavailable - "
                                    "common right after the mode change that caused the loss, "
                                    "e.g. a game briefly holding exclusive fullscreen) -- will "
                                    "keep retrying once a second.");
                        logged_reset_fail_ = true;
                    }
                } else {
                    logged_reset_fail_ = false;
                }
                // Don't try again for a full second regardless of the outcome above - if it failed, back-
                // to-back retries just burn GPU/driver time neither of us can spare.
                next_reset_attempt_ = now + std::chrono::seconds(1);
            }
#endif
            frames_dropped.fetch_add(1, std::memory_order_relaxed);
        } else if (ret != HR_DX_OK) {
            hr::log::error("Capture pipeline stopped: dx_capture() returned a fatal error (ret=" + std::to_string(ret) + ")");
            running.store(false);
            break;
        } else {
            logged_lost_ = false;
            last_new_picture = hitch_clock::now();
            idle_bufs_released = false;
        }
        if (!idle_bufs_released &&
            hitch_clock::now() - last_new_picture >= std::chrono::seconds(5)) {
            std::lock_guard<std::mutex> lock(free_bufs_mtx);
            while (!free_bufs.empty()) free_bufs.pop();
            idle_bufs_released = true;
        }
        if (gpu_tick && !tex_tick && !gpu_buf_released && !overlays_active &&
            !preview_needed.load(std::memory_order_relaxed) &&
            nv12_buf.size() == (size_t)gpu_enc_w * gpu_enc_h * 3 / 2 &&
            hitch_clock::now() - last_new_picture >= std::chrono::seconds(5)) {
            // The GPU path can redraw the last picture from desk_tex when needed (probe/retry or
            // hr_dx_nv12_invalidate), so the persistent CPU read-back buffer is released while idle.
            std::vector<uint8_t>().swap(nv12_buf);
            gpu_buf_released = true;
            nv12_clean = false;
        }

        // ====== WINDOW CROP (optional) ======
        // See the crop_x/crop_w/eff_w comments on the Pipeline struct.
        int extra_slots = 0;
        if (gpu_tick) {
            // ====== GPU PATH: the frame is already a finished NV12 picture ======
            eff_w = do_crop ? c_w : src_w;
            eff_h = do_crop ? c_h : src_h;
            if (tex_tick) {
                // Texture path: `nv12_valid` only says "a picture was handed to the encoder at least once".
                if (tex_hold.p) nv12_valid = true;
                nv12_clean = false;              // nv12_buf is not a picture here (preview scratch only)
            } else if (ret == HR_DX_OK) { nv12_valid = true; nv12_clean = true; }
            if (!nv12_valid) continue;           // nothing to send yet
            frame_ptr  = nullptr;
            frame_nv12 = tex_tick ? nullptr : nv12_buf.data();   // live preview reads this
            tex_pv_tick = tex_tick;
            nv12_w = gpu_enc_w; nv12_h = gpu_enc_h;
            pic_pool.Drop();                     // classic path's cached picture is now stale
            cpu_emit_valid = false;
#ifdef _WIN32
            if (sw_ctx && g_libs.sw_elapsed_ns) {
                static constexpr int kMaxCatchupFrames = 90;
                int64_t now_ns = g_libs.sw_elapsed_ns(sw_ctx);
                int64_t behind = now_ns - next_frame_ns;
                if (behind > frame_ns) {
                    extra_slots = (int)std::min<int64_t>(behind / frame_ns, kMaxCatchupFrames);
                    next_frame_ns += (int64_t)extra_slots * frame_ns;
                }
            }
#endif
            const bool cur_on = include_cursor.load(std::memory_order_relaxed);
            const CursorSig cur_now = cur_on ? read_cursor_sig() : CursorSig{};
            const size_t needed = (size_t)gpu_enc_w * gpu_enc_h * 3 / 2;
            // Nothing changed on screen AND the pointer looks the same as in the
            // picture already queued -> just hold that picture one slot longer.
            const bool tsm = ts_on();
            const bool cur_same = cur_now == gpu_emit_sig;
            const bool cur_same_shape = cur_now.vis == gpu_emit_sig.vis &&
                cur_now.x == gpu_emit_sig.x && cur_now.y == gpu_emit_sig.y &&
                cur_now.handle == gpu_emit_sig.handle;
            bool merged = false;
            if (tex_tick) {
                merged = !tex_hold.p;             // no new picture: the encoder repeats the previous one
            } else if (ret != HR_DX_OK && gpu_emit_valid && !ov_cpu_tick &&
                (!cur_on || cur_same))
                merged = tsm ? ts_have_frame : try_merge_last(extra_slots);
            else if (ret != HR_DX_OK && nv12_buf.empty() && gpu_emit_valid && !ov_cpu_tick &&
                cur_on && cur_same_shape)
                // Idle-released read-back buffer: only the 100 ms cursor refresh bucket ticked,
                // the pointer itself did not move -> no picture needed (keeps the buffer freed).
                merged = tsm ? ts_have_frame : try_merge_last(extra_slots);
            else if (ret != HR_DX_OK && !nv12_clean && !nv12_buf.empty() && tsm && ts_have_frame)
                merged = true;    // the clean picture went to the writer (see hand_over): keep showing it
            if (!merged && ret != HR_DX_OK && nv12_buf.empty()) {
                // Idle release dropped the read-back buffer and this tick needs a picture (pointer
                // moved / overlay or preview appeared): redraw it from desk_tex and continue below.
                nv12_buf.assign(needed, 0);
                gpu_buf_released = false;
                hr_dx_nv12_invalidate(dx_ctx);
                const int rr = hr_dx_capture_nv12(dx_ctx, nv12_buf.data(), timeout_ms,
                                                  gpu_sl, gpu_st, gpu_sr, gpu_sb);
                if (rr != HR_DX_OK) continue;
                ret = HR_DX_OK;
                nv12_valid = true;
                nv12_clean = true;
                last_new_picture = hitch_clock::now();
                idle_bufs_released = false;
            }
            const int64_t pts = tsm ? ts_take_slot(extra_slots) : -1;
            if (tex_tick && !merged) {
                // Hand the GPU texture itself to the writer thread (ownership moves into the queue).
                void *tp = tex_hold.p;
                tex_hold.p = nullptr;
                enqueue_tex(tp, gpu_enc_w, gpu_enc_h, pts);
                ts_have_frame = true;
            } else if (!merged) {
                std::vector<uint8_t> yuv_frame;
                // Zero-copy hand-over: with nothing to draw on it (no pointer, no overlays) the readback
                // buffer IS the outgoing frame - no 3 MB nv12_buf -> yuv_frame copy. Only with the
                // timestamped pipe: the raw pipe may need to re-send the clean picture on a later static
                // tick, and a handed-over buffer is gone.
                const bool hand_over = tsm && ret == HR_DX_OK && !ov_cpu_tick && !cur_on;
                if (hand_over) {
                    preview_if_due();                 // the thumbnail reads nv12_buf, which leaves now
                    preview_suppressed = true;
                    yuv_frame = std::move(nv12_buf);
                    nv12_buf = take_free_buf(needed); // next readback lands in a recycled buffer
                    nv12_clean = false;
                    frame_nv12 = nullptr;
                } else {
                    yuv_frame = take_free_buf(needed);
                    std::memcpy(yuv_frame.data(), nv12_buf.data(), needed);
                }
#ifdef _WIN32
                if (ov_cpu_tick) {
                    // Same try/catch rationale as the classic path's Apply()
                    // call: this is a bare std::thread, an escaping throw
                    // would terminate the process mid-recording.
                    try {
                        overlay_compositor.ApplyNv12(yuv_frame.data(), gpu_enc_w, gpu_enc_h,
                                                     overlays_snapshot,
                                                     fps_actual.load(std::memory_order_relaxed));
                    } catch (const std::exception &e) {
                        hr::log::error(std::string("Overlay compositing threw (") + e.what() +
                                     ") -- this frame's overlays were skipped, recording continues.");
                    } catch (...) {
                        hr::log::error("Overlay compositing threw an unknown exception -- this frame's "
                                     "overlays were skipped, recording continues.");
                    }
                    // The live preview reads nv12_buf (the clean GPU frame).
                    // With overlays on, hand it a copy that has them baked in
                    // (before the pointer, like the clean frame it replaces)
                    int64_t pv_now_ns = 0;
                    if (preview_due(pv_now_ns)) {
                        if (pv_nv12.size() != needed) pv_nv12.resize(needed);
                        std::memcpy(pv_nv12.data(), yuv_frame.data(), needed);
                        frame_nv12 = pv_nv12.data();
                    } else {
                        // No refresh this tick: no copy, and preview_if_due() must not fall back to the
                        // clean nv12_buf (it has no overlays). It runs again on the next tick.
                        preview_suppressed = true;
                        if (!preview_needed.load(std::memory_order_relaxed) && !pv_nv12.empty())
                            std::vector<uint8_t>().swap(pv_nv12);
                    }
                }
                if (cur_on) {
                    // gpu_s* is the captured rectangle in the desktop's CURRENT pixel space
                    // (equals the old c_x / eff_w values unless the display mode changed).
                    hr_composite_cursor_nv12(yuv_frame.data(), gpu_enc_w, gpu_enc_h,
                                              cap_origin_x + gpu_sl,
                                              cap_origin_y + gpu_st,
                                              (float)gpu_enc_w / (float)std::max(1, gpu_sr - gpu_sl),
                                              (float)gpu_enc_h / (float)std::max(1, gpu_sb - gpu_st));
                }
#endif
                enqueue_frame(yuv_frame, extra_slots, gpu_enc_w, gpu_enc_h, true, pts);
                if (pts >= 0) ts_have_frame = true;
            }
            gpu_emit_valid = true;
            gpu_emit_sig   = cur_now;
            ++st_gpu_ticks;
        } else {
        gpu_emit_valid = false;
        frame_nv12 = nullptr;
        const bool cursor_on_now = include_cursor.load(std::memory_order_relaxed);
        // Sampled BEFORE the pointer is drawn (see CursorSig): if it moves in
        // between, the recorded signature is the older one and the next tick
        // simply re-converts - never the other way round.
        const CursorSig cur_sig_now = cursor_on_now ? read_cursor_sig() : CursorSig{};
        uint8_t* frame = bgra_buf.data();   // what overlays/preview/encode read this tick
        size_t   frame_pitch = (size_t)src_w * 4;   // bytes per row of `frame`
        bool     in_src = true;                     // `frame` still points into the pristine bgra_buf
        if (do_crop) {
            // PERF: the crop rectangle is read IN PLACE (converter / downscaler / thumbnail take a row pitch);
            // it used to be copied row by row into work_buf every tick.
            eff_w = c_w;
            eff_h = c_h;
            frame += ((size_t)c_y * src_w + c_x) * 4;
        } else {
            eff_w = src_w;
            eff_h = src_h;
        }

        // Copy-on-write: overlays draw in place, so while `frame` still points into the pristine bgra_buf
        // (whole frame or crop rectangle) duplicate just the visible rectangle into work_buf first.
        auto ensure_work_copy = [&](uint8_t*& f) {
            if (!in_src) return;
            const size_t row = (size_t)eff_w * 4;
            const size_t need = row * (size_t)eff_h;
            if (work_buf.size() != need) work_buf.resize(need);
            if (frame_pitch == row) {
                std::memcpy(work_buf.data(), f, need);
            } else {
                for (int y = 0; y < eff_h; ++y)
                    std::memcpy(work_buf.data() + (size_t)y * row, f + (size_t)y * frame_pitch, row);
            }
            f = work_buf.data();
            frame_pitch = row;
            in_src = false;
        };

        {
            // (overlays_snapshot itself is refreshed before the capture
            // call above - the GPU path needs to know whether anything
            // has to be composited on the CPU BEFORE choosing a path.)
            if (!overlays_snapshot.empty()) {
                if (overlays_active) ensure_work_copy(frame);   // hidden-only: nothing is drawn, no 8MB copy
                try {
                    // The pristine capture buffer is the source of region / window layers (it is
                    // untouched while `frame` is the work copy of it and nothing was cropped).
                    const uint8_t *pristine = (!do_crop && !in_src) ? bgra_buf.data() : nullptr;
                    overlay_compositor.Apply(frame, eff_w, eff_h, (int)frame_pitch, overlays_snapshot,
                                              fps_actual.load(std::memory_order_relaxed), pristine);
                } catch (const std::exception &e) {
                    hr::log::error(std::string("Overlay compositing threw (") + e.what() +
                                 ") -- this frame's overlays were skipped, recording continues.");
                } catch (...) {
                    hr::log::error("Overlay compositing threw an unknown exception -- this frame's "
                                 "overlays were skipped, recording continues.");
                }
            }
        }

        // ====== CURSOR ("Cursor" setting) ====== The pointer is NOT drawn into this BGRA frame any
        // more: that forced an 8 MB copy of the whole capture buffer every tick and turned every
        // conversion into a full-frame one. It is blended into the converted YUV frame below (after
        // overlays, so it stays on top as before) and onto the preview thumbnail (update_preview()).
        // The origin uses the clamped crop values the frame was actually cropped with (c_x/c_y), not
        // the raw crop_x/crop_y members the UI thread may be rewriting.
        pv_cursor    = cursor_on_now;
        pv_cursor_ox = cap_origin_x + (do_crop ? c_x : 0);
        pv_cursor_oy = cap_origin_y + (do_crop ? c_y : 0);
        frame_ptr = frame;
        frame_stride = frame_pitch;
#ifdef _WIN32
        if (recording.load(std::memory_order_acquire) && sw_ctx && g_libs.sw_elapsed_ns) {
            static constexpr int kMaxCatchupFrames = 90; // ~1.5-3s of duplicate frames, whichever fps
            int64_t now_ns = g_libs.sw_elapsed_ns(sw_ctx);
            int64_t behind = now_ns - next_frame_ns;
            if (behind > frame_ns) {
                extra_slots = (int)std::min<int64_t>(behind / frame_ns, kMaxCatchupFrames);
                next_frame_ns += (int64_t)extra_slots * frame_ns;
            }
        }
#endif

#ifdef _WIN32
        if (recording.load(std::memory_order_acquire) && g_libs.bgra_to_yuv) {
            int req_w = out_w.load(std::memory_order_relaxed);
            int req_h = out_h.load(std::memory_order_relaxed);
            int enc_w = eff_w, enc_h = eff_h;
            const bool scaling = req_w > 0 && req_h > 0 && (req_w != eff_w || req_h != eff_h);
            if (scaling) { enc_w = req_w; enc_h = req_h; }
            const bool overlays_on = overlays_active;
            const bool nv12_out = yuv_pool.IsNv12();

            // The cached picture is a pure function of bgra_buf plus this key. A different key (new size,
            // crop moved, format) or animated overlays make it unusable.
            PicKey key;
            key.src_w = src_w; key.src_h = src_h;
            key.cx = do_crop ? c_x : 0; key.cy = do_crop ? c_y : 0; key.cw = eff_w; key.ch = eff_h;
            key.ow = enc_w; key.oh = enc_h; key.nv12 = nv12_out;
            if (key != pic_key) { pic_pool.Reset(enc_w, enc_h, nv12_out); pic_pool.Drop(); pic_key = key; }
            if (overlays_on) pic_pool.Drop();
            const bool have_pic = pic_pool.Has();

            // PERF: for a fresh DXGI delivery the driver says which rows of bgra_buf changed. Map them through
            // the crop and the scaling to rows of the picture [d0,d1); nothing inside the crop -> d1 <= d0.
            bool rows_known = false;
            int  d0 = 0, d1 = 0;
            if (have_pic && !wgc_mode && ret == HR_DX_OK) {
                int sy0 = 0, sy1 = 0;
                if (hr_dx_get_dirty_rows(dx_ctx, &sy0, &sy1)) {
                    rows_known = true;
                    PicDirtyRows(sy0, sy1, key.cy, eff_h, enc_h, &d0, &d1);   // d1 <= d0: nothing inside the crop changed
                }
            }
            // PERF: nothing changed (static desktop = DXGI timeout, or only rows outside the crop changed) ->
            // the cached picture (pointer-free) is still the right base and is re-sent as it is.
            const bool same_base = have_pic && (ret == HR_DX_TIMEOUT || (rows_known && d1 <= d0));
            // Some rows changed: keep the cached picture and re-convert only those (also when scaling or cropping).
            const bool partial = have_pic && !same_base && rows_known && d1 > d0 && !(d0 == 0 && d1 >= enc_h);
            // ...and the frame we queued last already shows the pointer exactly as it is now.
            const bool same_emit = cpu_emit_valid && cpu_emit_w == enc_w && cpu_emit_h == enc_h &&
                                   (!cursor_on_now || cur_sig_now == cpu_emit_sig);
            const bool tsm = ts_on();
            bool merged_into_queue = false;
            if (same_base && same_emit) {
                // Nothing to send. Timestamped pipe: just let the timeline run (ffmpeg repeats the last
                // picture). Raw pipe: make the frame still waiting in the queue last one slot longer.
                merged_into_queue = tsm ? ts_have_frame : try_merge_last(extra_slots);
            }
            const int64_t pts = tsm ? ts_take_slot(extra_slots) : -1;

            if (!merged_into_queue) {
                PicPool::Buf pic;               // read-only once queued: the writer reads it in place
                bool own_pic = false;           // not the pool's current picture -> may be drawn on directly
                if (same_base) {
                    pic = pic_pool.Cur();       // no copy at all
                } else {
                    const uint8_t *enc_src = frame;
                    size_t enc_pitch = frame_pitch;
                    const int w0 = partial ? d0 : 0, w1 = partial ? d1 : enc_h;   // picture rows written now
                    if (scaling) {
                        const size_t scaled_needed = (size_t)req_w * req_h * 4;
                        if (scaled_buf.size() != scaled_needed) scaled_buf.resize(scaled_needed);
                        // PERF: parallel, and only the rows that are about to be converted.
                        yuv_pool.Downscale(frame, frame_pitch, scaled_buf.data(), eff_w, eff_h, req_w, req_h, w0, w1);
                        enc_src = scaled_buf.data();
                        enc_pitch = (size_t)req_w * 4;
                    }
                    if (partial) {
                        pic = pic_pool.Next(d0, d1);    // = cached picture, rows [d0,d1) are written below
                        yuv_pool.ConvertRows(enc_src, enc_pitch, pic->data(), enc_w, enc_h, d0, d1);
                        ++st_partial_conv;
                    } else {
                        pic = pic_pool.Full();
                        yuv_pool.Convert(enc_src, enc_pitch, pic->data(), enc_w, enc_h);
                    }
                    // It becomes the cached picture for any conversion that depends only on bgra_buf
                    // (no overlays: those animate).
                    if (!overlays_on) pic_pool.Done(pic, w0, w1); else own_pic = true;
                }
                // Pointer: blended into a private copy only, so the cached picture stays clean. Only the rows
                // the pointer touches differ from the cached picture. Scale maps the capture area's pixels
                // onto the encoded size (Settings > Resolution).
                if (cursor_on_now) {
                    PicPool::Buf cpic = own_pic ? pic : pic_pool.Copy();
                    int cr0 = 0, cr1 = 0;
                    hr_composite_cursor_yuv_rows(cpic->data(), enc_w, enc_h,
                                                  cap_origin_x + (do_crop ? c_x : 0),
                                                  cap_origin_y + (do_crop ? c_y : 0),
                                                  (float)enc_w / (float)std::max(1, eff_w),
                                                  (float)enc_h / (float)std::max(1, eff_h),
                                                  nv12_out ? 1 : 0, &cr0, &cr1);
                    if (!own_pic) pic_pool.Taint(cpic, cr0, cr1);
                    pic = std::move(cpic);
                }
                enqueue_pic(std::move(pic), extra_slots, enc_w, enc_h, nv12_out, pts);
                if (pts >= 0) ts_have_frame = true;
            }
            // What the newest queued picture shows (overlays animate, so they never match).
            cpu_emit_valid = !overlays_on;
            cpu_emit_sig = cur_sig_now;
            cpu_emit_w = enc_w; cpu_emit_h = enc_h;
        }
#endif
        }   // else (classic BGRA path)
        frames_captured.fetch_add(1 + extra_slots, std::memory_order_relaxed);
        if (extra_slots > 0) {
            frames_dropped.fetch_add(extra_slots, std::memory_order_relaxed);
            frames_stalled.fetch_add(extra_slots, std::memory_order_relaxed);
        }

        // Preview: dynamic frequency, driven by the Preview FPS setting
        // (see last_preview_ns's declaration above for why time-based).
        preview_if_due();

        // FPS tracking
#ifdef _WIN32
        if (sw_ctx && g_libs.sw_elapsed_ns) {
            int64_t now_ns = g_libs.sw_elapsed_ns(sw_ctx);
            fps_acc_frames++;
            if (fps_acc_start_ns == 0) fps_acc_start_ns = now_ns;
            int64_t acc_ns = now_ns - fps_acc_start_ns;
            if (acc_ns >= 1'000'000'000LL) {
                fps_actual.store(
                    (double)fps_acc_frames * 1e9 / (double)acc_ns,
                    std::memory_order_relaxed);
                fps_acc_frames   = 0;
                fps_acc_start_ns = now_ns;
            }
        }
#endif
    }
    } catch (const std::exception &e) {
        hr::log::error(std::string("Capture thread: uncaught exception (") + e.what() +
                     ") -- this pipeline is stopping instead of crashing the app.");
        running.store(false, std::memory_order_relaxed);
    } catch (...) {
        hr::log::error("Capture thread: uncaught unknown exception -- this pipeline is "
                     "stopping instead of crashing the app.");
        running.store(false, std::memory_order_relaxed);
    }

#ifdef _WIN32
    // One line of capture-efficiency numbers per pipeline lifetime, so it is
    // visible in the log how much work the "skip unchanged"/dirty-rect/GPU
    // paths actually saved (only when something was captured at all).
    if (dx_ctx && !wgc_mode) {
        unsigned long long acq = 0, skp = 0, prt = 0, ful = 0, gpf = 0;
        hr_dx_get_stats(dx_ctx, &acq, &skp, &prt, &ful, &gpf);
        if (acq > 0 || gpf > 0) {
            hr::log::info("Capture stats: DXGI frames " + std::to_string(acq) +
                        ", pointer-only (skipped, no copy) " + std::to_string(skp) +
                        ", partial readbacks " + std::to_string(prt) +
                        ", full readbacks " + std::to_string(ful) +
                        ", GPU NV12 frames " + std::to_string(gpf) +
                        ", partial YUV conversions " + std::to_string((unsigned long long)st_partial_conv) +
                        ", GPU-path ticks " + std::to_string((unsigned long long)st_gpu_ticks));
        }
    }
#endif
    if (hitch_count > 0)
        hr::log::info("Capture hitches before this pipeline stopped: " + std::to_string(hitch_count) +
                    " (worst " + std::to_string((long long)hitch_worst_ms) + " ms between two capture ticks)");
    // Signal writer thread to stop
    writer_running.store(false, std::memory_order_relaxed);
    pipe_queue_cv.notify_all();
#ifdef _WIN32
    if (com_inited) CoUninitialize();
#endif
    // Portable completion signal - see capture_thread_done's declaration
    // (mirrors writer_thread_done above).
    {
        std::lock_guard<std::mutex> lk(finish_mtx);
        capture_thread_done.store(true, std::memory_order_release);
    }
    finish_cv.notify_all();

    finish_thread();
}
