// pipeline_writer.cpp - Pipeline: the writer thread (frame queue -> ffmpeg pipe) and the preview thumbnail.
// Part of the Pipeline implementation; see pipeline_internal.h.
#include "pipeline_internal.h"

// -------------------------------------------------------------------------
// Write raw bytes to pipe
// -------------------------------------------------------------------------
bool Pipeline::write_pipe(const uint8_t* data, size_t total) {
    const intptr_t ph = pipe_handle.load(std::memory_order_acquire);
    if (ph == 0 || ph == -1) return false;
    size_t written = 0;
#ifdef _WIN32
    HANDLE h = reinterpret_cast<HANDLE>(ph);
    if (!write_evt) write_evt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (written < total) {
        OVERLAPPED ov{};
        ov.hEvent = write_evt;
        ResetEvent(write_evt);
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(total - written, 1u << 20));
        DWORD w = 0;
        BOOL ok = WriteFile(h, data + written, chunk, nullptr, &ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING) return false;

        for (;;) {
            if (GetOverlappedResult(h, &ov, &w, FALSE)) break;
            DWORD err = GetLastError();
            if (err != ERROR_IO_INCOMPLETE) { CancelIoEx(h, &ov); return false; }
            if (!writer_running.load(std::memory_order_relaxed)) {
                CancelIoEx(h, &ov);
                GetOverlappedResult(h, &ov, &w, TRUE); // let the cancel land before reusing ov
                return false;
            }
            WaitForSingleObject(write_evt, 50);
        }
        if (w == 0) return false;
        written += w;
    }
#else
    while (written < total) {
        ssize_t r = ::write(static_cast<int>(ph),
                            data + written, total - written);
        if (r <= 0) return false;
        written += static_cast<size_t>(r);
    }
#endif
    return true;
}

// -------------------------------------------------------------------------
// Writer thread - consumes frames from queue and writes to pipe
// -------------------------------------------------------------------------
void Pipeline::writer_loop() {
#ifdef _WIN32
    bool writer_was_boosted = boost_priority.load(std::memory_order_relaxed) &&
                              !light_cpu_path.load(std::memory_order_relaxed);
    SetThreadPriority(GetCurrentThread(), writer_was_boosted
                                               ? THREAD_PRIORITY_HIGHEST
                                               : THREAD_PRIORITY_ABOVE_NORMAL);
#if defined(HR_HAS_SET_THREAD_DESC)
    typedef HRESULT (WINAPI *PFN_SET_THREAD_DESC)(HANDLE, PCWSTR);
    static PFN_SET_THREAD_DESC set_thread_desc =
        (PFN_SET_THREAD_DESC)GetProcAddress(
            GetModuleHandleW(L"KernelBase.dll"), "SetThreadDescription");
    if (set_thread_desc) {
        set_thread_desc(GetCurrentThread(), L"HomRec Writer");
    }
#endif
#endif

    writer_running.store(true, std::memory_order_relaxed);
    bool logged_write_fail = false;   // edge-trigger for the write-failure diagnostic below
#ifdef _WIN32
    // The in-process encoder (Media Foundation) is called from this thread.
    const bool writer_com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
#endif
    int64_t mf_raw_slot = 0;          // only used if the encoder is fed without timeline slots (never in practice)
    bool    logged_mf_fail = false;

    // ---- timestamped (NUT) pipe state; only touched by this thread ----
    std::vector<uint8_t> nut_prefix;       // sync point + frame header scratch
    Pic nut_last;                          // the picture most recently written (kept for the tail/heartbeat)
    int64_t  nut_last_pts = -1;
    bool     nut_header_done = false;
    intptr_t nut_pipe = 0;                 // the pipe handle the header went to
    auto nut_write = [&](const uint8_t *data, size_t n, int64_t pts) -> bool {
        hrnut::make_frame_prefix(nut_prefix, pts, n);
        return write_pipe(nut_prefix.data(), nut_prefix.size()) && write_pipe(data, n);
    };
    auto nut_reset = [&]() {
        nut_header_done = false;
        nut_last_pts = -1;
        nut_last.clear();
    };
    // Hold the last picture until the end of the timeline: a frame lasts until the next one, so
    // without this the final stretch of a static screen would be cut off at the last change.
    auto nut_finish = [&]() {
        if (nut_header_done && !nut_last.empty() && nut_last_pts >= 0) {
            const int64_t end_slot = ts_end_slot.load(std::memory_order_acquire);
            if (end_slot - 1 > nut_last_pts && nut_write(nut_last.data(), nut_last.size(), end_slot - 1))
                nut_last_pts = end_slot - 1;
        }
        nut_reset();
    };
    // On a static screen nothing is queued, and ffmpeg only emits a frame once it sees the next one.
    // Repeat the last picture about once a second so the encoder / Instant Replay segments never lag
    // further behind than that.
    auto nut_heartbeat_due = [&]() -> bool {
        const int tf = ts_fps.load(std::memory_order_relaxed);
        if (tf <= 0 || !nut_header_done || nut_last.empty() || nut_last_pts < 0) return false;
        if (!recording.load(std::memory_order_relaxed)) return false;
        return ts_end_slot.load(std::memory_order_acquire) - 1 - nut_last_pts >= tf;
    };

    try {
    while (writer_running.load(std::memory_order_relaxed)) {
#ifdef _WIN32
        // See the matching comment above (~line 620) - boost_priority can change independently of
        // this thread's lifetime, so this needs to be checked every iteration, not just once at
        // thread-start, exactly like capture_loop()'s own want_boost check.
        bool writer_want_boost = boost_priority.load(std::memory_order_relaxed) &&
                                 !light_cpu_path.load(std::memory_order_relaxed);
        if (writer_want_boost != writer_was_boosted) {
            writer_was_boosted = writer_want_boost;
            SetThreadPriority(GetCurrentThread(), writer_want_boost
                                  ? THREAD_PRIORITY_HIGHEST
                                  : THREAD_PRIORITY_ABOVE_NORMAL);
        }
#endif
        Pic frame;
        int frame_repeat = 1;
        int64_t frame_pts = -1;
        int  frame_w = 0, frame_h = 0;
        bool frame_nv12 = false;
        bool heartbeat = false;
        TexRef frame_tex;

        {
            std::unique_lock<std::mutex> lock(pipe_queue_mtx);

            // Wait for frames, a shutdown signal or a request to close the pipe. Every one of
            // those is signalled through pipe_queue_cv (enqueue_frame(), hr_pl_stop(),
            // hr_pl_destroy(), hr_pl_end_recording_segment()), so the timeout is only a safety
            // net against a missed wake-up. It used to be 10 ms with a predicate that ignored
            // pending_close_requested: an idle preview-only pipeline woke the writer 100x per
            // second forever, and closing a segment always cost up to a full poll interval.
            pipe_queue_cv.wait_for(lock, std::chrono::milliseconds(50), [this]() {
                return !pipe_queue.empty() ||
                       !writer_running.load(std::memory_order_relaxed) ||
                       pending_close_requested.load(std::memory_order_acquire);
            });

            // Exit if shutting down and queue is empty
            if (!writer_running.load(std::memory_order_relaxed) && pipe_queue.empty()) {
                break;
            }

            if (pipe_queue.empty()) {
                if (pending_close_requested.load(std::memory_order_acquire)) {
                    // In-process encoder: hold the last picture to the end of the timeline and let it
                    // finalize the file in the background (the "pipe" is only a token - nothing to close).
                    void *mf_seg = mf_sink.exchange(nullptr, std::memory_order_acq_rel);
                    if (mf_seg) {
                        hr_mf_end(mf_seg, ts_end_slot.load(std::memory_order_acquire));
                        pipe_handle.exchange(0, std::memory_order_acq_rel);
                        mf_raw_slot = 0;
                    } else {
                    nut_finish();     // timestamped pipe: flush the held tail picture before EOF
                    const intptr_t ph = pipe_handle.exchange(0, std::memory_order_acq_rel);
                    if (ph != 0 && ph != -1 && ph != kMfPipeToken) {
#ifdef _WIN32
                        CloseHandle(reinterpret_cast<HANDLE>(ph));
#else
                        ::close(static_cast<int>(ph));
#endif
                    }
                    }
                    pending_close_requested.store(false, std::memory_order_release);
                    {
                        std::lock_guard<std::mutex> lk(finish_mtx);
                        pending_close_done.store(true, std::memory_order_release);
                    }
                    finish_cv.notify_all();
                }
                if (void *mf_idle_sink = mf_sink.load(std::memory_order_acquire)) {
                    // Keep the encoder's timeline moving on a static screen (re-submits the last picture; no
                    // capture / conversion / copy work behind it).
                    if (recording.load(std::memory_order_relaxed))
                        hr_mf_hold_until(mf_idle_sink, ts_end_slot.load(std::memory_order_acquire) - 1);
                    continue;
                }
                if (!nut_heartbeat_due()) continue;
                heartbeat = true;
            } else {
            // Move frame out of queue (no copy)
            frame.own = std::move(pipe_queue.front().data);
            frame.sh  = std::move(pipe_queue.front().sh);
            frame_repeat = pipe_queue.front().repeat;
            frame_pts = pipe_queue.front().pts;
            frame_w = pipe_queue.front().w;
            frame_h = pipe_queue.front().h;
            frame_nv12 = pipe_queue.front().nv12;
            frame_tex = std::move(pipe_queue.front().tex);
            pipe_queue.pop();
            }
        }

        if (heartbeat) {
            const int64_t hb_pts = ts_end_slot.load(std::memory_order_acquire) - 1;
            if (hb_pts > nut_last_pts && nut_write(nut_last.data(), nut_last.size(), hb_pts))
                nut_last_pts = hb_pts;
            continue;
        }

        // In-process encoder: submit instead of writing to a pipe.
        if (void *mfw = mf_sink.load(std::memory_order_acquire)) {
            if (frame_tex.p || !frame.empty()) {
                int64_t slot = frame_pts;
                if (slot < 0) { slot = mf_raw_slot; mf_raw_slot += std::max(1, frame_repeat); }
                bool ok;
                if (frame_tex.p) {
                    ok = hr_mf_write_texture(mfw, frame_tex.p, slot) != 0;
                    // The encoder refused textures: tell the capture thread to read pictures back instead.
                    if (!ok && !hr_mf_textures_enabled(mfw)) mf_tex_ok.store(false, std::memory_order_release);
                    frame_tex.reset();
                } else {
                    ok = hr_mf_write_sysmem(mfw, frame.data(), frame_w, frame_h, slot) != 0;
                }
                frame.sh.reset();
                if (!frame.own.empty()) {
                    std::lock_guard<std::mutex> lock(free_bufs_mtx);
                    if (free_bufs.size() < MAX_FREE_BUFS) free_bufs.push(std::move(frame.own));
                }
                if (!ok && !logged_mf_fail && recording.load(std::memory_order_relaxed) &&
                    writer_running.load(std::memory_order_relaxed)) {
                    logged_mf_fail = true;
                    hr::log::warn("Writer thread: the in-process encoder did not accept a frame (see the \"MF encoder\" "
                                "lines above) - that picture is skipped.");
                } else if (ok) {
                    logged_mf_fail = false;
                }
            }
            continue;
        }
        frame_tex.reset();   // a texture that arrived after its segment closed: just drop it

        // Write to pipe outside the lock
        if (!frame.empty()) {
            bool ok = true;
            if (frame_pts >= 0) {
                // Timestamped pipe: stream header once per pipe, then one packet per picture.
                const intptr_t cur_pipe = pipe_handle.load(std::memory_order_acquire);
                if (nut_header_done && cur_pipe != nut_pipe) nut_reset();   // a new recording's pipe
                if (!nut_header_done) {
                    const std::vector<uint8_t> hdr = hrnut::make_header(
                        frame_w, frame_h, frame_nv12 ? "NV12" : "I420",
                        ts_fps.load(std::memory_order_relaxed));
                    ok = write_pipe(hdr.data(), hdr.size());
                    nut_header_done = true;       // even on failure: don't re-send into a dead pipe
                    nut_pipe = cur_pipe;
                }
                if (ok) ok = nut_write(frame.data(), frame.size(), frame_pts);
                if (ok) {
                    // keep this picture for the tail / heartbeat; recycle the one it replaces
                    nut_last.swap(frame);
                    nut_last_pts = frame_pts;
                }
            } else {
                for (int rep = 0; rep < frame_repeat && ok; ++rep) {
                    ok = write_pipe(frame.data(), frame.size());
                }
            }

            // Hand the buffer back to the free-list instead of letting
            // it fall out of scope and get freed - the capture thread
            // will reuse it for the next frame (no realloc/memcpy).
            frame.sh.reset();
            if (!frame.own.empty()) {
                std::lock_guard<std::mutex> lock(free_bufs_mtx);
                if (free_bufs.size() < MAX_FREE_BUFS)
                    free_bufs.push(std::move(frame.own));
            }

            // A failed write used to be swallowed without a trace, so "the recording just stops
            // growing" (ffmpeg died / disk full / pipe broken) left nothing in the log.
            if (!ok && !logged_write_fail && recording.load(std::memory_order_relaxed) &&
                writer_running.load(std::memory_order_relaxed)) {
                logged_write_fail = true;
                hr::log::warn("Writer thread: writing a frame to the encoder's stdin pipe failed (the encoder "
                            "process has probably exited, or the disk is full) - frames are being discarded.");
            } else if (ok) {
                logged_write_fail = false;
            }
        }
    }
    } catch (const std::exception &e) {
        hr::log::error(std::string("Writer thread: uncaught exception (") + e.what() +
                     ") -- this pipeline is stopping instead of crashing the app.");
    } catch (...) {
        hr::log::error("Writer thread: uncaught unknown exception -- this pipeline is "
                     "stopping instead of crashing the app.");
    }

    // pipe_handle is the same OS
    // handle as ffmpeg's stdin. hr_ff_stop_graceful() (ffmpeg_runner.cpp)
    if (writer_running.load(std::memory_order_relaxed) == false && nut_header_done) {
        try { nut_finish(); }     // normal shutdown with a pipe still open (not after a crash)
        catch (...) {}
    }
    {
        const intptr_t ph = pipe_handle.exchange(0, std::memory_order_acq_rel);
        void *mf_left = mf_sink.exchange(nullptr, std::memory_order_acq_rel);
        if (mf_left) {
            // The pipeline is stopping with the in-process encoder still open: close the file properly.
            try { hr_mf_end(mf_left, ts_end_slot.load(std::memory_order_acquire)); } catch (...) {}
        } else if (ph != 0 && ph != -1 && ph != kMfPipeToken) {
#ifdef _WIN32
            CloseHandle(reinterpret_cast<HANDLE>(ph));
#else
            ::close(static_cast<int>(ph));
#endif
        }
    }
#ifdef _WIN32
    if (writer_com) CoUninitialize();
#endif

    // Portable completion signal - see writer_thread_done's declaration
    // for why this replaced a WaitForSingleObject-on-native_handle()
    // check on the waiting side.
    {
        std::lock_guard<std::mutex> lk(finish_mtx);
        writer_thread_done.store(true, std::memory_order_release);
    }
    finish_cv.notify_all();

    finish_thread();
}

// Update preview thumbnail - directly from BGRA, no intermediate RGB copy
// OPT: устранён bgra_to_rgb_inplace() и буфер rgb_pv
void Pipeline::update_preview() {
    std::lock_guard<std::mutex> lock(pv_mtx);   // also guards pv_w/pv_h (hr_pl_set_preview_size)
    if (!frame_nv12 && !frame_ptr && bgra_buf.empty()) return;
    int tw = pv_w, th = pv_h;
    if (eff_w > 0 && eff_h > 0) {
        float ar = (float)eff_w / (float)eff_h;
        if (tw > (int)(th * ar)) tw = (int)(th * ar);
        else                     th = (int)(tw / ar);
    }
    tw = std::max(tw & ~1, 2);
    th = std::max(th & ~1, 2);

    size_t pv_sz = (size_t)tw * th * 3;
    if (pv_buf.size() != pv_sz) pv_buf.resize(pv_sz);

    if (frame_nv12 && nv12_w > 0 && nv12_h > 0)
        nv12_to_thumb(frame_nv12, pv_buf.data(), nv12_w, nv12_h, tw, th);
    else {
        bgra_to_thumb(frame_ptr ? frame_ptr : bgra_buf.data(), frame_ptr ? frame_stride : (size_t)eff_w * 4,
                      pv_buf.data(), eff_w, eff_h, tw, th);
#ifdef _WIN32
        if (pv_cursor && eff_w > 0 && eff_h > 0)
            hr_composite_cursor_rgb24(pv_buf.data(), tw, th, pv_cursor_ox, pv_cursor_oy,
                                      (float)tw / (float)eff_w, (float)th / (float)eff_h);
#endif
    }
    pv_actual_w = tw;
    pv_actual_h = th;
    pv_native_w = eff_w;
    pv_native_h = eff_h;
    pv_ready    = true;
    pv_seq.store(g_pv_seq_counter.fetch_add(1, std::memory_order_relaxed) + 1,
                 std::memory_order_release);
}
