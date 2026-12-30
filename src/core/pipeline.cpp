// pipeline.cpp - the C API of the capture pipeline (hr_pl_*). The Pipeline struct is in pipeline_internal.h,
// its writer thread in pipeline_writer.cpp, its capture thread in pipeline_capture.cpp.
#include "pipeline_internal.h"

// ============================================================================
// Exported API
// ============================================================================

HR_EXPORT void* hr_pl_create(int w, int h, int fps,
                               intptr_t pipe_fd, int pv_w, int pv_h, int output_idx) {
#ifndef _WIN32
    (void)w; (void)h; (void)fps; (void)pipe_fd; (void)pv_w; (void)pv_h; (void)output_idx;
    return nullptr;
#else
    if (!ensure_libs()) return nullptr;
    if (output_idx < 0) output_idx = 0; // defensive - callers pass a resolved 0-based index

    auto* pl = new Pipeline();
    pl->src_w       = w;
    pl->src_h       = h;
    pl->eff_w       = w;   // no crop yet -- see hr_pl_set_capture_rect()
    pl->eff_h       = h;
    pl->fps         = fps;
    pl->pv_w        = pv_w;
    pl->pv_h        = pv_h;
    pl->pipe_handle.store(pipe_fd, std::memory_order_release);
    pl->recording.store(pipe_fd != 0 && pipe_fd != -1, std::memory_order_release);

    pl->dx_ctx = g_libs.dx_create(0, output_idx);
    if (!pl->dx_ctx) {
        // This used to just say "returned null" with no way to tell which of the "common causes"
        // it actually was - now logs the real HRESULT (hex, so it's directly greppable against the
        // DXGI/WinError docs) alongside the guess.
        char hres_buf[32];
        std::snprintf(hres_buf, sizeof(hres_buf), "0x%08lX", g_libs.dx_last_error ? g_libs.dx_last_error() : 0ul);
        hr::log::error(std::string("Pipeline create failed: dx_create() returned null, HRESULT ") + hres_buf +
                     " (DXGI desktop duplication init failed -- common causes: running over RDP/a virtual "
                     "display, a just-changed display mode, or insufficient permissions)");
        // Which adapters/outputs DXGI lists - tells a hybrid-GPU/virtual-display case from a plain refusal.
        {
            std::string lay;
            const int na = hr_dx_adapter_count();
            for (int ai = 0; ai < na; ++ai) {
                const int no = hr_dx_output_count(ai);
                lay += " adapter" + std::to_string(ai) + "(outputs=" + std::to_string(no) + ")";
                for (int oi = 0; oi < no; ++oi) {
                    int ox = 0, oy = 0, ow = 0, oh = 0; char nm[64] = {};
                    if (hr_dx_output_desc(ai, oi, &ox, &oy, &ow, &oh, nm, sizeof(nm)))
                        lay += " [" + std::string(nm) + " " + std::to_string(ow) + "x" + std::to_string(oh) +
                               "@" + std::to_string(ox) + "," + std::to_string(oy) + "]";
                }
            }
            hr::log::error("DXGI layout (requested output " + std::to_string(output_idx) + "):" + lay);
        }
        delete pl; return nullptr;
    }
    // Matches dx_create(0, output_idx) above - needed so
    // hr_composite_cursor() can translate GetCursorInfo()'s virtual-
    // desktop coordinates into this capture buffer's local coordinates.
    {
        int ox = 0, oy = 0, ow = 0, oh = 0;
        if (hr_dx_output_desc(0, output_idx, &ox, &oy, &ow, &oh, nullptr, 0)) {
            pl->cap_origin_x = ox;
            pl->cap_origin_y = oy;
        }
    }

    pl->sw_ctx = g_libs.sw_create();
    if (!pl->sw_ctx) {
        hr::log::error("Pipeline create failed: sw_create() (frame pacing/stopwatch) returned null");
        g_libs.dx_destroy(pl->dx_ctx); delete pl; return nullptr;
    }

    return pl;
#endif
}

// hr_pl_create_window  (2.4)
HR_EXPORT void* hr_pl_create_window(int w, int h, int fps, intptr_t pipe_fd, int pv_w, int pv_h,
                                    void* hwnd, int client_only, int draw_cursor,
                                    int smart, int fps_cap) {
#ifndef _WIN32
    (void)w; (void)h; (void)fps; (void)pipe_fd; (void)pv_w; (void)pv_h; (void)hwnd; (void)client_only; (void)draw_cursor;
    (void)smart; (void)fps_cap;
    return nullptr;
#else
    if (!ensure_libs() || !hwnd) return nullptr;
    HrWgcOptions wopt;
    wopt.smart   = smart != 0;
    wopt.fps_cap = fps_cap < 0 ? 0 : fps_cap;
    void* src = HrWgcCreate(static_cast<HWND>(hwnd), w, h, client_only != 0, draw_cursor != 0, &wopt);
    if (!src) return nullptr;

    auto* pl = new Pipeline();
    pl->src_w       = w & ~1;
    pl->src_h       = h & ~1;
    pl->eff_w       = pl->src_w;
    pl->eff_h       = pl->src_h;
    pl->fps         = fps;
    pl->pv_w        = pv_w;
    pl->pv_h        = pv_h;
    pl->pipe_handle.store(pipe_fd, std::memory_order_release);
    pl->recording.store(pipe_fd != 0 && pipe_fd != -1, std::memory_order_release);
    pl->dx_ctx   = src;
    pl->wgc_mode = true;
    pl->cap_origin_x = pl->cap_origin_y = 0;

    pl->sw_ctx = g_libs.sw_create();
    if (!pl->sw_ctx) {
        hr::log::error("Pipeline create failed: sw_create() (frame pacing/stopwatch) returned null");
        HrWgcDestroy(src);
        delete pl;
        return nullptr;
    }
    return pl;
#endif
}

// hr_pl_window_retarget  (7th pass)
HR_EXPORT int hr_pl_window_retarget(void* handle, void* hwnd) {
    if (!handle || !hwnd) return 0;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    if (!pl->wgc_mode || !pl->dx_ctx) return 0;
    return HrWgcSetTarget(pl->dx_ctx, static_cast<HWND>(hwnd)) ? 1 : 0;
#else
    return 0;
#endif
}

/*  hr_pl_window_mode  (7th pass)
    What the window source is doing: 0 = not a window pipeline, 1 = native Windows.Graphics.Capture,
    2 = exact window capture (PrintWindow), 3 = smart mode reading the (cheap) screen duplication. */
HR_EXPORT int hr_pl_window_mode(void* handle) {
    if (!handle) return 0;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    if (!pl->wgc_mode || !pl->dx_ctx) return 0;
    return HrWgcMode(pl->dx_ctx);
#else
    return 0;
#endif
}

HR_EXPORT void hr_pl_destroy(void* handle) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);

    // Stop all threads
    pl->writer_running.store(false, std::memory_order_relaxed);
    pl->pipe_queue_cv.notify_all();
    pl->running.store(false, std::memory_order_relaxed);

    // Both worker threads capture the raw `pl` pointer, so if either one is still running
    // after we give up waiting, force-detaching it and then deleting `pl` below would leave
    // that thread touching freed memory the next time it wakes up.
    bool leak_pl = false;

    if (pl->writer_thread.joinable()) {
        bool finished;
        {
            std::unique_lock<std::mutex> lk(pl->finish_mtx);
            finished = pl->finish_cv.wait_for(lk, std::chrono::milliseconds(1000),
                [pl] { return pl->writer_thread_done.load(std::memory_order_acquire); });
        }
        if (finished) {
            pl->writer_thread.join();
        } else {
            // Force detach if stuck.
            hr::log::error("Pipeline destroy: writer thread did not stop in time - handing off cleanup to it instead of leaking Pipeline forever");
            bool was_off = false;
            if (pl->handed_off.compare_exchange_strong(was_off, true, std::memory_order_release))
                g_handed_off_pipelines.fetch_add(1, std::memory_order_acq_rel);
            pl->writer_thread.detach();
            leak_pl = true;
        }
    }

    // Wait for capture thread with timeout - see the writer-thread branch
    // above for why this uses finish_cv instead of native_handle().
    if (pl->capture_thread.joinable()) {
        bool finished;
        {
            std::unique_lock<std::mutex> lk(pl->finish_mtx);
            finished = pl->finish_cv.wait_for(lk, std::chrono::milliseconds(1000),
                [pl] { return pl->capture_thread_done.load(std::memory_order_acquire); });
        }
        if (finished) {
            pl->capture_thread.join();
        } else {
            // Force detach if stuck - see the writer-thread branch above
            // for why handed_off is set right here rather than afterward.
            hr::log::error("Pipeline destroy: capture thread did not stop in time - handing off cleanup to it instead of leaking Pipeline forever");
            bool was_off = false;
            if (pl->handed_off.compare_exchange_strong(was_off, true, std::memory_order_release))
                g_handed_off_pipelines.fetch_add(1, std::memory_order_acq_rel);
            pl->capture_thread.detach();
            leak_pl = true;
        }
    }

    if (pl->handed_off.load(std::memory_order_acquire)) leak_pl = true;

    if (leak_pl) return;

    // Clear remaining queue to free memory
    {
        std::lock_guard<std::mutex> lock(pl->pipe_queue_mtx);
        while (!pl->pipe_queue.empty()) {
            pl->pipe_queue.pop();
        }
    }
    {
        std::lock_guard<std::mutex> lock(pl->free_bufs_mtx);
        while (!pl->free_bufs.empty()) {
            pl->free_bufs.pop();
        }
    }

    // Cleanup resources
    // The writer thread closes the pipe on its way out. If it never ran (pipeline created but never
    // started) the handle is still open here - close it so ffmpeg's stdin write end isn't leaked.
    {
        const intptr_t ph = pl->pipe_handle.exchange(0, std::memory_order_acq_rel);
        if (ph != 0 && ph != -1 && ph != Pipeline::kMfPipeToken) CloseHandle(reinterpret_cast<HANDLE>(ph));
    }
    if (pl->dx_ctx && g_libs.dx_destroy) g_libs.dx_destroy(pl->dx_ctx);
    if (pl->sw_ctx && g_libs.sw_destroy) g_libs.sw_destroy(pl->sw_ctx);
    if (pl->write_evt) { CloseHandle(pl->write_evt); pl->write_evt = nullptr; }
    delete pl;
#endif
}

HR_EXPORT int hr_pl_wait_all_detached(int timeout_ms) {
#ifdef _WIN32
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (g_handed_off_pipelines.load(std::memory_order_acquire) > 0) {
        if (std::chrono::steady_clock::now() >= deadline) return 0;
        Sleep(20);
    }
    return 1;
#else
    (void)timeout_ms;
    return 1;
#endif
}

HR_EXPORT int hr_pl_start(void* handle) {
    if (!handle) return 0;
#ifndef _WIN32
    return 0;
#else
    auto* pl = static_cast<Pipeline*>(handle);

    int real_w = pl->src_w, real_h = pl->src_h;
    if (g_libs.dx_get_size) g_libs.dx_get_size(pl->dx_ctx, &real_w, &real_h);
    constexpr int kMaxReasonableDim = 16384;
    if (real_w > 0 && real_h > 0 &&
        real_w <= kMaxReasonableDim && real_h <= kMaxReasonableDim) {
        pl->src_w = real_w; pl->src_h = real_h;
    } else if (real_w > kMaxReasonableDim || real_h > kMaxReasonableDim) {
        hr::log::warn("Pipeline start: dx_get_size() returned an unreasonable size (" +
                    std::to_string(real_w) + "x" + std::to_string(real_h) +
                    ") -- ignoring it and keeping the previous " +
                    std::to_string(pl->src_w) + "x" + std::to_string(pl->src_h));
    }

    // bgra_buf is allocated lazily: the GPU NV12 path never reads it, so a
    // pure GPU-path recording must not pay for a full-desktop BGRA buffer.
    if (g_libs.dx_set_output_size) g_libs.dx_set_output_size(pl->dx_ctx, pl->src_w, pl->src_h);

    // Pre-allocate preview buffer
    int tw = pl->pv_w, th = pl->pv_h;
    if (pl->src_w > 0 && pl->src_h > 0) {
        float ar = (float)pl->src_w / (float)pl->src_h;
        if (tw > (int)(th * ar)) tw = (int)(th * ar);
        else                      th = (int)(tw / ar);
    }
    pl->pv_buf.resize((size_t)(std::max(tw & ~1, 2)) * std::max(th & ~1, 2) * 3);

    // Start writer thread first
    pl->writer_running.store(true, std::memory_order_relaxed);
    pl->writer_thread = std::thread([pl]() { pl->writer_loop(); });

    // Start capture thread
    pl->running.store(true, std::memory_order_relaxed);
    pl->capture_thread = std::thread([pl]() { pl->capture_loop(); });

    return 1;
#endif
}

HR_EXPORT void hr_pl_stop(void* handle) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);

    // Signal stop
    pl->running.store(false, std::memory_order_relaxed);
    pl->writer_running.store(false, std::memory_order_relaxed);
    pl->pipe_queue_cv.notify_all();

    if (pl->capture_thread.joinable()) {
        bool finished;
        {
            std::unique_lock<std::mutex> lk(pl->finish_mtx);
            finished = pl->finish_cv.wait_for(lk, std::chrono::milliseconds(1000),
                [pl] { return pl->capture_thread_done.load(std::memory_order_acquire); });
        }
        if (finished) {
            pl->capture_thread.join();
        } else {
            hr::log::error("Pipeline stop: capture thread did not stop in time - handing off "
                         "cleanup to it instead of leaking Pipeline forever");
            bool was_off = false;
            if (pl->handed_off.compare_exchange_strong(was_off, true, std::memory_order_release))
                g_handed_off_pipelines.fetch_add(1, std::memory_order_acq_rel);
            pl->capture_thread.detach();
        }
    }

    // Wait for writer thread with timeout - same reasoning as above.
    if (pl->writer_thread.joinable()) {
        bool finished;
        {
            std::unique_lock<std::mutex> lk(pl->finish_mtx);
            finished = pl->finish_cv.wait_for(lk, std::chrono::milliseconds(1000),
                [pl] { return pl->writer_thread_done.load(std::memory_order_acquire); });
        }
        if (finished) {
            pl->writer_thread.join();
        } else {
            hr::log::error("Pipeline stop: writer thread did not stop in time - handing off "
                         "cleanup to it instead of leaking Pipeline forever");
            bool was_off = false;
            if (pl->handed_off.compare_exchange_strong(was_off, true, std::memory_order_release))
                g_handed_off_pipelines.fetch_add(1, std::memory_order_acq_rel);
            pl->writer_thread.detach();
        }
    }

    if (pl->handed_off.load(std::memory_order_acquire)) return;

    // Clear queue
    {
        std::lock_guard<std::mutex> lock(pl->pipe_queue_mtx);
        while (!pl->pipe_queue.empty()) {
            pl->pipe_queue.pop();
        }
    }
#endif
}

HR_EXPORT void hr_pl_pause(void* handle, int flag) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->paused.store(flag != 0, std::memory_order_relaxed);
#endif
}

// auto_pause_on_idle: the screen-change counter lives in the DXGI capture (not available for WGC window capture)
HR_EXPORT void hr_pl_activity_enable(void* handle, int on) {
    if (!handle) return;
#ifdef _WIN32
    auto *pl = static_cast<Pipeline*>(handle);
    if (pl->wgc_mode || !pl->dx_ctx) return;
    hr_dx_activity_enable(pl->dx_ctx, on);
    pl->activity_watch.store(on != 0, std::memory_order_relaxed);
#else
    (void)on;
#endif
}

HR_EXPORT void hr_pl_activity_set_rect(void* handle, int x, int y, int w, int h) {
    if (!handle) return;
#ifdef _WIN32
    auto *pl = static_cast<Pipeline*>(handle);
    if (pl->wgc_mode || !pl->dx_ctx) return;
    hr_dx_activity_set_rect(pl->dx_ctx, x, y, w, h);
#else
    (void)x; (void)y; (void)w; (void)h;
#endif
}

HR_EXPORT int hr_pl_activity_read(void* handle, unsigned long long *changed_px, unsigned long long *area_px,
                                  unsigned long long *frames, unsigned long long *nometa_frames) {
    if (changed_px)    *changed_px = 0;
    if (area_px)       *area_px = 0;
    if (frames)        *frames = 0;
    if (nometa_frames) *nometa_frames = 0;
    if (!handle) return 0;
#ifdef _WIN32
    auto *pl = static_cast<Pipeline*>(handle);
    if (pl->wgc_mode || !pl->dx_ctx) return 0;
    return hr_dx_activity_read(pl->dx_ctx, changed_px, area_px, frames, nometa_frames);
#else
    return 0;
#endif
}

// "Cursor" setting - see hr_composite_cursor()'s comment for what this
// actually does. Safe to flip at any time (preview or recording); takes
// effect on the next captured frame.
HR_EXPORT void hr_pl_set_include_cursor(void* handle, int flag) {
    if (!handle) return;
#ifdef _WIN32
    auto *pl = static_cast<Pipeline*>(handle);
    if (pl->wgc_mode) {
        // Windows.Graphics.Capture draws the cursor into the window's own picture (and only
        // when it is over that window); the pipeline's desktop-coordinate compositor stays off.
        HrWgcSetCursor(pl->dx_ctx, flag != 0);
        return;
    }
    pl->include_cursor.store(flag != 0, std::memory_order_relaxed);
#endif
}

// Window-capture crop rect, in pixels relative to the captured monitor's own frame (i.e.
HR_EXPORT void hr_pl_set_capture_rect(void* handle, int x, int y, int w, int h) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    int cx = 0, cy = 0, cw = 0, ch = 0;   // 0/0/0/0 == "no crop"
    if (w > 0 && h > 0) {
        // Clamp to the monitor frame - a window that's partially off-screen
        // (dragged half onto another monitor, etc.) must not make the crop
        // step in capture_loop() read outside bgra_buf.
        if (x < 0) { w += x; x = 0; }
        if (y < 0) { h += y; y = 0; }
        if (x + w > pl->src_w) w = pl->src_w - x;
        if (y + h > pl->src_h) h = pl->src_h - y;
        if (w % 2) w--;
        if (h % 2) h--;
        if (w > 0 && h > 0) { cx = x; cy = y; cw = w; ch = h; }
    }
    std::lock_guard<std::mutex> lk(pl->crop_mtx);
    pl->crop_x = cx; pl->crop_y = cy; pl->crop_w = cw; pl->crop_h = ch;
#endif
}

// Settings > Resolution - the final encoded size (see ComputeOutputDims()
HR_EXPORT void hr_pl_set_output_size(void* handle, int w, int h) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    if (w > 0 && (w % 2)) w--;
    if (h > 0 && (h % 2)) h--;
    pl->out_w.store(w > 0 ? w : 0, std::memory_order_relaxed);
    pl->out_h.store(h > 0 ? h : 0, std::memory_order_relaxed);
#endif
}

HR_EXPORT void hr_pl_set_output_pixfmt(void* handle, int nv12) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->yuv_pool.SetUseNv12(nv12 != 0);
#endif
}

// Settings > Video > "GPU colour conversion": lets the capture loop use the D3D11 video
// processor (BGRA->NV12 + scale on the GPU) whenever recording with NV12 output and
// nothing has to be composited on the CPU.
HR_EXPORT void hr_pl_set_gpu_convert(void* handle, int enabled) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->gpu_convert.store(enabled != 0, std::memory_order_relaxed);
#else
    (void)enabled;
#endif
}

// Setting gpu_overlay: overlays are blended on the GPU, before the NV12 conversion, whenever the GPU
// colour-conversion path is used. 0 = always composite them on the CPU like before. Safe to change while running.
HR_EXPORT void hr_pl_set_gpu_overlay(void* handle, int enabled) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->gpu_overlay.store(enabled != 0, std::memory_order_relaxed);
#else
    (void)enabled;
#endif
}

// Timestamped pipe (Settings: skip_static_frames). fps > 0: from the next hr_pl_set_recording(.., 1, ..)
// on, frames are written to the pipe inside a NUT stream (1/fps time base) and a frame is only sent
// when the picture changed; ffmpeg must be started with hr_ff_set_pipe_input(h, 2) and the same fps.
// fps <= 0: the classic raw pipe where every timeline slot is written as a full frame. Call BEFORE
// hr_pl_set_recording(.., 1, ..); it is not meant to be changed while a recording is running.
HR_EXPORT void hr_pl_set_timestamped_pipe(void* handle, int fps) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->ts_fps.store(fps > 0 ? fps : 0, std::memory_order_relaxed);
#else
    (void)fps;
#endif
}

// In-process encoder (mf_encoder.cpp). mf != null: from now on the writer thread submits the recording's
// frames to that encoder instead of writing them to a pipe. Call it BEFORE hr_pl_set_recording(.., 1, token)
// with any non-zero, non-(-1) token as the "pipe" (it is never opened or closed), and only together with
// hr_pl_set_timestamped_pipe(fps > 0): the encoder is driven by timeline slots. use_textures != 0 lets the
// capture thread pass finished NV12 GPU textures straight in (no read-back) while nothing is drawn on the
// picture by the CPU. The writer thread detaches the sink itself when the segment ends; mf == null detaches it
// right away. The caller keeps ownership of `mf` (destroy it after the segment has ended).
HR_EXPORT void hr_pl_set_mf_sink(void* handle, void* mf, int use_textures) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    pl->mf_tex_ok.store(mf != nullptr && use_textures != 0, std::memory_order_release);
    pl->mf_sink.store(mf, std::memory_order_release);
#else
    (void)mf; (void)use_textures;
#endif
}

// The D3D11 device this pipeline captures with, for building the in-process encoder on the same device.
// null in window-capture (WGC) mode, or when the device was not created multithread-protected - see
// hr_dx_set_mt_protect(). No reference is added; valid until the pipeline is destroyed.
HR_EXPORT void* hr_pl_get_d3d_device(void* handle) {
    if (!handle) return nullptr;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    if (pl->wgc_mode || !pl->dx_ctx) return nullptr;
    return hr_dx_get_d3d_device(pl->dx_ctx);
#else
    return nullptr;
#endif
}

HR_EXPORT void hr_pl_set_recording(void* handle, int active, intptr_t pipe_fd) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    // A close request that timed out earlier (see hr_pl_end_recording_segment())
    if (active != 0) {
        pl->pending_close_requested.store(false, std::memory_order_release);
        // A frame the capture thread queued just after the previous segment's pipe was closed (it can
        // be mid-iteration when end_recording_segment() flips `recording`) would otherwise be written
        // into the NEXT recording's pipe - at the old size, if the resolution changed in between,
        // which shifts every following frame of the raw stream. Start every segment on an empty queue.
        // Only when the target pipe actually changes, so a repeated call with the same handle can't
        // throw away frames that are legitimately queued.
        if (pl->pipe_handle.load(std::memory_order_acquire) != pipe_fd) {
            std::lock_guard<std::mutex> lock(pl->pipe_queue_mtx);
            std::queue<Pipeline::QueuedFrame>().swap(pl->pipe_queue);
        }
    }
    pl->pipe_handle.store(pipe_fd, std::memory_order_release);
    pl->recording.store((active != 0) && (pipe_fd != 0) && (pipe_fd != -1), std::memory_order_release);
    // YUV conversion buffers are lazily sized from the free-list pool.
#endif
}

// (a manual recording, or an Instant Replay segment, never finalizes on its own whenever
// the pipeline stays alive afterward - i.e.
HR_EXPORT int hr_pl_end_recording_segment(void* handle, int timeout_ms) {
    if (!handle) return 1;
#ifndef _WIN32
    return 1;
#else
    auto* pl = static_cast<Pipeline*>(handle);
    {
        const intptr_t ph = pl->pipe_handle.load(std::memory_order_acquire);
        if (ph == 0 || ph == -1) return 1; // nothing to close
    }
    pl->recording.store(false, std::memory_order_release); // stop the capture thread queuing more frames for this segment
    pl->pending_close_done.store(false, std::memory_order_relaxed);
    pl->pending_close_requested.store(true, std::memory_order_release);
    pl->pipe_queue_cv.notify_all(); // wake the writer thread now instead of its next 10ms poll
    std::unique_lock<std::mutex> lk(pl->finish_mtx);
    bool done = pl->finish_cv.wait_for(lk, std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 3000),
        [pl] { return pl->pending_close_done.load(std::memory_order_acquire); });
    if (!done) {
        std::unique_lock<std::mutex> q(pl->pipe_queue_mtx, std::try_to_lock);
        hr::log::warn("Pipeline: writer state: queued frames = " +
                    (q.owns_lock() ? std::to_string(pl->pipe_queue.size()) : std::string("unknown (queue locked)")) +
                    ", writer thread exited = " + (pl->writer_thread_done.load() ? "yes" : "no"));
        hr::log::warn("Pipeline: writer thread didn't close the previous recording's pipe in time "
                    "(it may be stuck writing) - the ffmpeg process for it likely won't finalize cleanly yet, "
                    "still waiting for it in the background.");
        // (recordings always took the full ~30s "still finalizing" / "force-stopping" path above
        // AND still came out corrupt - every single time the writer thread had any backlog left to
        // drain at Stop, e.g.
    }
    return done ? 1 : 0;
#endif
}

// See Pipeline::boost_priority's own comment.
HR_EXPORT void hr_pl_set_priority_boost(void* handle, int flag) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->boost_priority.store(flag != 0, std::memory_order_relaxed);
#endif
}

HR_EXPORT int hr_pl_get_preview(void* handle, uint8_t* out_rgb,
                                  int* out_w, int* out_h) {
    if (!handle || !out_rgb || !out_w || !out_h) return 0;
#ifndef _WIN32
    return 0;
#else
    auto* pl = static_cast<Pipeline*>(handle);
    std::lock_guard<std::mutex> lock(pl->pv_mtx);
    if (!pl->pv_ready || pl->pv_buf.empty()) return 0;
    *out_w = pl->pv_actual_w;
    *out_h = pl->pv_actual_h;
    memcpy(out_rgb, pl->pv_buf.data(), pl->pv_buf.size());
    return 1;
#endif
}

// Bounds-checked, change-aware replacement for hr_pl_get_preview().
HR_EXPORT int hr_pl_get_preview_ex(void* handle, uint8_t* out_rgb, size_t out_cap,
                                    int* out_w, int* out_h,
                                    int* out_native_w, int* out_native_h,
                                    uint64_t* seq_io) {
    if (!handle || !out_rgb || !out_w || !out_h) return 0;
#ifndef _WIN32
    (void)out_cap; (void)out_native_w; (void)out_native_h; (void)seq_io;
    return 0;
#else
    auto* pl = static_cast<Pipeline*>(handle);
    std::lock_guard<std::mutex> lock(pl->pv_mtx);
    if (!pl->pv_ready || pl->pv_buf.empty()) return 0;
    const uint64_t cur = pl->pv_seq.load(std::memory_order_acquire);
    if (seq_io && *seq_io == cur) return 2;
    if (pl->pv_buf.size() > out_cap) return 0;
    *out_w = pl->pv_actual_w;
    *out_h = pl->pv_actual_h;
    if (out_native_w) *out_native_w = pl->pv_native_w;
    if (out_native_h) *out_native_h = pl->pv_native_h;
    memcpy(out_rgb, pl->pv_buf.data(), pl->pv_buf.size());
    if (seq_io) *seq_io = cur;
    return 1;
#endif
}

// Lock-free "did the thumbnail change?" probe for the UI's paint timer.
// 0 until the first thumbnail exists.
HR_EXPORT uint64_t hr_pl_get_preview_seq(void* handle) {
    if (!handle) return 0;
#ifndef _WIN32
    return 0;
#else
    return static_cast<Pipeline*>(handle)->pv_seq.load(std::memory_order_acquire);
#endif
}

// Native (full-resolution, pre-thumbnail-downscale) size the most recent
// hr_pl_get_preview() thumbnail was generated from -- i.e.
HR_EXPORT int hr_pl_get_native_size(void* handle, int* out_w, int* out_h) {
    if (!handle || !out_w || !out_h) return 0;
#ifndef _WIN32
    return 0;
#else
    auto* pl = static_cast<Pipeline*>(handle);
    std::lock_guard<std::mutex> lock(pl->pv_mtx);
    if (!pl->pv_ready || pl->pv_native_w <= 0 || pl->pv_native_h <= 0) return 0;
    *out_w = pl->pv_native_w;
    *out_h = pl->pv_native_h;
    return 1;
#endif
}

HR_EXPORT void hr_pl_stats(void* handle,
                             int64_t* out_frames, int64_t* out_drops,
                             double* out_fps) {
#ifdef _WIN32
    if (!handle) return;
    auto* pl = static_cast<Pipeline*>(handle);
    if (out_frames) *out_frames = pl->frames_captured.load(std::memory_order_relaxed);
    if (out_drops)  *out_drops  = pl->frames_stalled .load(std::memory_order_relaxed);
    if (out_fps)    *out_fps    = pl->fps_actual      .load(std::memory_order_relaxed);
#else
    if (out_frames) *out_frames = 0;
    if (out_drops)  *out_drops  = 0;
    if (out_fps)    *out_fps    = 0.0;
#endif
}

HR_EXPORT void hr_pl_set_overlays(void* handle, const HrOverlayDesc* items, int count) {
    auto* pl = reinterpret_cast<Pipeline*>(handle);
    if (!pl) return;
    std::lock_guard<std::mutex> lock(pl->overlays_mtx);

    // This used to fetch_add() the generation counter on every single call, regardless of
    // whether the list actually changed.
    bool changed;
    if (!items || count <= 0) {
        changed = !pl->overlays.empty();
        pl->overlays.clear();
    } else {
        changed = pl->overlays.size() != (size_t)count ||
                  std::memcmp(pl->overlays.data(), items, sizeof(HrOverlayDesc) * (size_t)count) != 0;
        pl->overlays.assign(items, items + count);
    }
    if (changed) {
        pl->overlays_gen.fetch_add(1, std::memory_order_relaxed);
    }
}

HR_EXPORT void hr_pl_set_fps(void* handle, int fps) {
    if (!handle || fps <= 0) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->fps = fps;
#endif
}

HR_EXPORT void hr_pl_set_preview_size(void* handle, int pw, int ph) {
    if (!handle || pw <= 0 || ph <= 0) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    std::lock_guard<std::mutex> lock(pl->pv_mtx);
    pl->pv_w    = pw;
    pl->pv_h    = ph;
#endif
}

// Settings > General "Preview FPS" - how often the live preview thumbnail is refreshed.
HR_EXPORT void hr_pl_set_preview_fps(void* handle, int fps) {
    if (!handle || fps <= 0) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->preview_fps.store(fps, std::memory_order_relaxed);
#endif
}

// See Pipeline::preview_low. low=1 while the HomRec window is not the foreground window.
HR_EXPORT void hr_pl_set_preview_low(void* handle, int low) {
    if (!handle) return;
#ifdef _WIN32
    static_cast<Pipeline*>(handle)->preview_low.store(low != 0, std::memory_order_relaxed);
#else
    (void)low;
#endif
}

// See Pipeline::preview_needed's own comment. Call with enabled=0 whenever
// nothing is going to read hr_pl_get_preview() for this pipeline (Settings
// > "Disable live preview" is on) so capture_loop() skips update_preview()
HR_EXPORT void hr_pl_set_preview_needed(void* handle, int enabled) {
    if (!handle) return;
#ifdef _WIN32
    auto* pl = static_cast<Pipeline*>(handle);
    pl->preview_needed.store(enabled != 0, std::memory_order_relaxed);
    if (!enabled) {
        // update_preview() allocates it again on the next refresh.
        std::lock_guard<std::mutex> lock(pl->pv_mtx);
        std::vector<uint8_t>().swap(pl->pv_buf);
    }
#endif
}
