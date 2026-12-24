// pipeline_internal.h - private to pipeline.cpp, pipeline_writer.cpp and pipeline_capture.cpp (the Pipeline
// implementation is split across those files). Not for use by other code.
// Everything below is moved unchanged from pipeline.cpp; the only edits are `inline` in place of `static` on
// the helpers and globals (so every including .cpp can have them) and the out-of-line member declarations.
#pragma once

// NOMINMAX must come before any Windows header to avoid min/max macro conflicts
#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #define NOMINMAX
  #define HR_EXPORT extern "C" __declspec(dllexport)
  #include <windows.h>
  #include <objbase.h>  // CoInitializeEx / CoUninitialize / COINIT_MULTITHREADED
  // SetThreadDescription requires Win10 1607+ SDK; guard for older MinGW
  #if defined(NTDDI_WIN10_RS1) || (_WIN32_WINNT >= 0x0A00)
    #include <processthreadsapi.h>
    #define HR_HAS_SET_THREAD_DESC 1
  #endif
#else
  #define HR_EXPORT extern "C" __attribute__((visibility("default")))
  #include <unistd.h>
#endif

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <atomic>
#include <thread>
#include <mutex>
#include <vector>
#include <chrono>
#include <algorithm>
#include <queue>
#include <condition_variable>
#include <string>
#include <cstdio>
#include <exception>
#include <functional>
#include "../utils/log.h"
#include "overlay_render.h"
#include "wgc_capture.h"   // 2.4: Windows.Graphics.Capture window source
#include "nut_mux.h"       // timestamped pipe to ffmpeg (see hr_pl_set_timestamped_pipe)
#include "mf_encoder.h"   // in-process hardware encoder (see hr_pl_set_mf_sink)
#include "pic_pool.h"     // converted pictures shared with the writer (no per-frame 3 MB copies)

static constexpr int HR_DX_OK      =  0;
static constexpr int HR_DX_TIMEOUT =  1;
static constexpr int HR_DX_LOST    =  2;
static constexpr int HR_DX_NEED_OUT = 3;
static constexpr int HR_DX_ERROR   = -1;

// ---------------------------------------------------------------------------
// Dynamic loader for helper DLLs
// ---------------------------------------------------------------------------

// PATCHED for static linking (see INTEGRATION_NOTES.md "internal DLL loading" finding):
// this used to LoadLibraryW/GetProcAddress hr_dxgi_capture.dll / hr_encoder_helpers.dll /
// hr_stopwatch.dll by filename at runtime.
#ifdef _WIN32
extern "C" {
    void *hr_dx_create(int adapter_idx, int output_idx);
    void  hr_dx_destroy(void *handle);
    int   hr_dx_get_size(void *handle, int *out_w, int *out_h);
    int   hr_dx_capture(void *handle, uint8_t *out_bgra, int timeout_ms);
    int   hr_dx_reset(void *handle);
    void  hr_dx_set_output_size(void *handle, int w, int h);
    int   hr_dx_output_desc(int adapter_idx, int output_idx, int *out_x, int *out_y,
                             int *out_w, int *out_h, char *name_buf, int name_buf_len);
    unsigned long hr_dx_last_error(void);
    int   hr_dx_adapter_count(void);
    int   hr_dx_output_count(int adapter_idx);
    void  hr_composite_cursor(uint8_t *bgra, int width, int height, int origin_x, int origin_y);
    void  hr_composite_cursor_nv12(uint8_t *nv12, int width, int height, int origin_x, int origin_y,
                                    float scale_x, float scale_y);
    void  hr_composite_cursor_yuv(uint8_t *yuv, int width, int height, int origin_x, int origin_y,
                                   float scale_x, float scale_y, int nv12);
    void  hr_composite_cursor_yuv_rows(uint8_t *yuv, int width, int height, int origin_x, int origin_y,
                                        float scale_x, float scale_y, int nv12, int *row0, int *row1);
    void  hr_composite_cursor_rgb24(uint8_t *rgb, int width, int height, int origin_x, int origin_y,
                                     float scale_x, float scale_y);
    int   hr_cursor_state(int *visible, int *x, int *y, unsigned long long *handle);
    int   hr_dx_get_dirty_rows(void *handle, int *y0, int *y1);
    void  hr_dx_get_stats(void *handle, unsigned long long *acquired, unsigned long long *skipped,
                           unsigned long long *partial, unsigned long long *full,
                           unsigned long long *gpu_frames);
    int   hr_dx_gpu_enable(void *handle, int out_w, int out_h, const uint8_t *cur_bgra);
    int   hr_dx_gpu_ready(void *handle);
    int   hr_dx_capture_nv12(void *handle, uint8_t *out_nv12, int timeout_ms,
                              int src_l, int src_t, int src_r, int src_b);
    void  hr_dx_nv12_invalidate(void *handle);
    // In-process (Media Foundation) encoder hand-off - see dxgi_capture.cpp (hr_mf_* come from mf_encoder.h).
    void *hr_dx_get_d3d_device(void *handle);
    int   hr_dx_capture_nv12_tex(void *handle, int timeout_ms, int src_l, int src_t, int src_r, int src_b,
                                  void **out_tex);
    int   hr_dx_nv12_preview(void *handle, uint8_t *out_nv12, int queue_new);
    // auto_pause_on_idle: screen-activity counter
    void  hr_dx_activity_enable(void *handle, int on);
    void  hr_dx_activity_set_rect(void *handle, int x, int y, int w, int h);
    int   hr_dx_activity_read(void *handle, unsigned long long *changed_px, unsigned long long *area_px,
                               unsigned long long *frames, unsigned long long *nometa_frames);
    int   hr_dx_activity_drain(void *handle, int timeout_ms);
    // Overlay layers blended on the GPU (dxgi_capture.cpp / gpu_overlay.cpp)
    int   hr_dx_gpu_overlay_set(void *handle, const HrGpuLayer *layers, int count);
    void  hr_bgra_to_yuv420p(const uint8_t *bgra, uint8_t *yuv, int w, int h);
    void  hr_bgra_to_yuv420p_band(const uint8_t *bgra, uint8_t *yuv, int w, int h, int y0, int y1);
    void  hr_bgra_to_nv12_band(const uint8_t *bgra, uint8_t *yuv, int w, int h, int y0, int y1);
    // Same, reading the BGRA picture with a row pitch (a crop rectangle is converted in place, no copy first).
    void  hr_bgra_to_yuv420p_band_s(const uint8_t *bgra, size_t stride, uint8_t *yuv, int w, int h, int y0, int y1);
    void  hr_bgra_to_nv12_band_s(const uint8_t *bgra, size_t stride, uint8_t *yuv, int w, int h, int y0, int y1);
    void *hr_sw_create();
    void  hr_sw_destroy(void *handle);
    void  hr_sw_set_fine_timer(void *handle, int on);
    void  hr_sw_start(void *handle);
    void  hr_sw_sleep_until_ns(void *handle, int64_t target_ns);
    int64_t hr_sw_elapsed_ns(void *handle);
}

// 2.4 - the DXGI duplication source and the Windows.Graphics.Capture window source share one
// create / capture / size / reset / destroy shape. These wrappers pick the right one from the
// handle itself, so every existing g_libs.dx_* call site in this file keeps working untouched.
inline void PlDxDestroy(void *h) { if (HrWgcIsHandle(h)) HrWgcDestroy(h); else hr_dx_destroy(h); }
inline int  PlDxCapture(void *h, uint8_t *buf, int timeout_ms) {
    return HrWgcIsHandle(h) ? HrWgcCapture(h, buf, timeout_ms) : hr_dx_capture(h, buf, timeout_ms);
}
inline int  PlDxGetSize(void *h, int *w, int *hh) {
    return HrWgcIsHandle(h) ? HrWgcGetSize(h, w, hh) : hr_dx_get_size(h, w, hh);
}
inline int  PlDxReset(void *h) { return HrWgcIsHandle(h) ? HrWgcReset(h) : hr_dx_reset(h); }
inline void PlDxSetOutputSize(void *h, int w, int hh) {
    if (HrWgcIsHandle(h)) return;     // the window canvas has a fixed size
    hr_dx_set_output_size(h, w, hh);
}

struct LibHandles {
    bool loaded = false;

    void *(*dx_create)(int, int)                       = &hr_dx_create;
    void  (*dx_destroy)(void*)                          = &PlDxDestroy;
    int   (*dx_capture)(void*, uint8_t*, int)           = &PlDxCapture;
    int   (*dx_get_size)(void*, int*, int*)             = &PlDxGetSize;
    int   (*dx_reset)(void*)                            = &PlDxReset;
    void  (*dx_set_output_size)(void*, int, int)        = &PlDxSetOutputSize;
    unsigned long (*dx_last_error)(void)                = &hr_dx_last_error;
    void  (*bgra_to_yuv)(const uint8_t*, uint8_t*, int, int) = &hr_bgra_to_yuv420p;
    void *(*sw_create)()                                = &hr_sw_create;
    void  (*sw_destroy)(void*)                          = &hr_sw_destroy;
    void  (*sw_fine_timer)(void*, int)                  = &hr_sw_set_fine_timer;
    void  (*sw_start)(void*)                            = &hr_sw_start;
    void  (*sw_sleep_until)(void*, int64_t)             = &hr_sw_sleep_until_ns;
    int64_t (*sw_elapsed_ns)(void*)                     = &hr_sw_elapsed_ns;

    bool load(const wchar_t* /*base_dir*/) {
        loaded = true; // all statically linked - nothing can fail to "load" anymore
        return loaded;
    }
};

inline LibHandles g_libs;
inline bool g_libs_done = false;
inline std::mutex g_libs_mutex;

inline bool ensure_libs() {
    std::lock_guard<std::mutex> lk(g_libs_mutex);
    if (g_libs_done) return g_libs.loaded;
    g_libs_done = true;
    g_libs.load(nullptr);
    return g_libs.loaded;
}

inline void bgra_downscale_band(const uint8_t* __restrict src, size_t src_stride,
                                 uint8_t*       __restrict dst,
                                 int sw, int sh, int dw, int dh,
                                 int dy0, int dy1);

// Generic scanline-band worker pool.

class Yuv420pWorkerPool {
public:
    ~Yuv420pWorkerPool() { Stop(); }

    void SetUseNv12(bool nv12) {
        convert_band_ = nv12 ? &hr_bgra_to_nv12_band_s : &hr_bgra_to_yuv420p_band_s;
    }

    // PERF: the capture thread (HIGHEST while recording) blocks in Convert()
    void SetBoost(bool boost) { boost_.store(boost, std::memory_order_relaxed); }

    void Stop() {
        if (threads_.empty()) return;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            stop_ = true;
        }
        cv_start_.notify_all();
        for (auto &t : threads_) if (t.joinable()) t.join();
        threads_.clear();
    }

    // Splits [0,total_rows) into worker_count()+1 bands (rounded up to a multiple of row_align
    // - 2 for YUV's chroma-paired rows, 1 for anything else) and blocks until every worker-
    // owned band AND the caller's own last band have run fn(y0,y1).
    template <class Fn>
    void RunBanded(long long total_pixels_hint, int total_rows, int row_align, Fn &&fn) {
        EnsureStarted(total_pixels_hint);
        int n = (int)threads_.size();
        if (n == 0) {
            fn(0, total_rows);
            return;
        }
        int n_bands = n + 1;
        int band_h = (total_rows / n_bands) + 1;
        if (row_align > 1) band_h = (band_h + (row_align - 1)) & ~(row_align - 1);
        if (band_h < row_align) band_h = row_align;

        {
            std::lock_guard<std::mutex> lk(mtx_);
            job_        = std::function<void(int, int)>(std::forward<Fn>(fn));
            total_rows_ = total_rows;
            band_h_     = band_h;
            pending_    = n;
            ++round_;
        }
        cv_start_.notify_all();

        // Main/calling thread does the last band itself, same as before.
        int y0 = band_h * n;
        if (y0 < total_rows) job_(y0, total_rows);

        std::unique_lock<std::mutex> lk(mtx_);
        cv_done_.wait(lk, [this] { return pending_ == 0; });
    }

    // `stride` = bytes between rows of the BGRA picture (w*4 when packed; the big frame's pitch when `bgra`
    // points at a crop rectangle inside it).
    void Convert(const uint8_t *bgra, size_t stride, uint8_t *yuv, int w, int h) {
        auto band_fn = convert_band_;
        RunBanded((long long)w * h, h, 2,
                  [bgra, stride, yuv, w, h, band_fn](int y0, int y1) {
                      band_fn(bgra, stride, yuv, w, h, y0, y1);
                  });
    }

    // Parallel replacement for the old single-threaded bgra_downscale() -
    // banded by DESTINATION row (each output row is fully independent, no
    // chroma-pairing constraint, hence row_align=1). See bgra_downscale_band()
    void ConvertRows(const uint8_t *bgra, size_t stride, uint8_t *yuv, int w, int h, int y0, int y1) {
        if (y1 <= y0) return;
        auto band_fn = convert_band_;
        RunBanded((long long)w * (y1 - y0), y1 - y0, 2,
                  [bgra, stride, yuv, w, h, y0, band_fn](int a, int b) {
                      band_fn(bgra, stride, yuv, w, h, y0 + a, y0 + b);
                  });
    }

    bool IsNv12() const { return convert_band_ == &hr_bgra_to_nv12_band_s; }

    // Output rows [dy0,dy1) only (all rows by default) - a partial update of a scaled picture.
    void Downscale(const uint8_t *src, size_t src_stride, uint8_t *dst, int sw, int sh, int dw, int dh,
                   int dy0 = 0, int dy1 = -1) {
        if (dy1 < 0 || dy1 > dh) dy1 = dh;
        if (dy1 <= dy0) return;
        RunBanded((long long)dw * (dy1 - dy0), dy1 - dy0, 1,
                  [src, src_stride, dst, sw, sh, dw, dh, dy0](int a, int b) {
                      bgra_downscale_band(src, src_stride, dst, sw, sh, dw, dh, dy0 + a, dy0 + b);
                  });
    }

private:
    void EnsureStarted(long long total_pixels) {
        static constexpr long long kMinPixelsForThreads = 640LL * 480LL;
        if (started_ || total_pixels < kMinPixelsForThreads) return;
        started_ = true;
        unsigned hw = std::thread::hardware_concurrency();
        int n_bands = 1;
        if (hw > 1) {
            static constexpr unsigned kReservedCores = 2;
            unsigned usable = (hw > kReservedCores) ? (hw - kReservedCores) : 1;
            n_bands = (int)std::min<unsigned>(usable, 4);
            n_bands = std::max(n_bands, 1);
        }
        int n_workers = n_bands - 1; // main/calling thread does one band itself
        threads_.reserve((size_t)std::max(0, n_workers));
        for (int i = 0; i < n_workers; ++i) threads_.emplace_back([this, i] { WorkerLoop(i); });
    }

    void WorkerLoop(int idx) {
        int seen_round = 0;
        int applied_prio = THREAD_PRIORITY_NORMAL;
        for (;;) {
            std::function<void(int, int)> job;
            int total_rows, band_h;
            {
                std::unique_lock<std::mutex> lk(mtx_);
                cv_start_.wait(lk, [&] { return stop_ || round_ != seen_round; });
                if (stop_) return;
                seen_round = round_;
                // Copy the job (and the small ints alongside it) out while
                // still under the lock, same as the old raw-pointer version
                // did - then run it unlocked below.
                job = job_; total_rows = total_rows_; band_h = band_h_;
            }
            {
                int want = boost_.load(std::memory_order_relaxed) ? THREAD_PRIORITY_HIGHEST
                                                                  : THREAD_PRIORITY_NORMAL;
                if (want != applied_prio) { SetThreadPriority(GetCurrentThread(), want); applied_prio = want; }
            }
            int y0 = band_h * idx;
            int y1 = std::min(total_rows, y0 + band_h);
            if (y0 < y1) job(y0, y1);
            {
                std::lock_guard<std::mutex> lk(mtx_);
                if (--pending_ == 0) cv_done_.notify_one();
            }
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mtx_;
    std::condition_variable cv_start_, cv_done_;
    std::atomic<bool> boost_{false};
    bool stop_ = false;
    bool started_ = false;
    int round_ = 0;
    int pending_ = 0;
    std::function<void(int, int)> job_;
    int total_rows_ = 0, band_h_ = 0;
    void (*convert_band_)(const uint8_t*, size_t, uint8_t*, int, int, int, int) = &hr_bgra_to_yuv420p_band_s;
};
#endif  // _WIN32

// Source indices for thumbnail sampling: for each of `dst` destination pixels, `n` points spread evenly
// across its footprint in a source row/column of length `src` (out[d*n + k] is the k-th sample).
inline void build_thumb_sample_idx(std::vector<int>& out, int dst, int src, int n)
{
    out.resize((size_t)dst * (size_t)n);
    for (int d = 0; d < dst; ++d)
        for (int k = 0; k < n; ++k) {
            int64_t v = ((int64_t)(2 * n * d + 2 * k + 1) * src) / ((int64_t)2 * n * dst);
            out[(size_t)d * n + k] = (int)(v >= src ? src - 1 : v);
        }
}

// ---------------------------------------------------------------------------
// BGRA→thumbnail (box-filter, no intermediate RGB buffer)
// ---------------------------------------------------------------------------
extern "C" void hr_bgra_to_thumb(const uint8_t *bgra, size_t stride, uint8_t *rgb, int sw, int sh, int dw, int dh);

// `stride` = bytes per source row (the big frame's pitch when `bgra` points at a crop rectangle inside it).
// The sampling and the SSE4.1 code live in encoder_helpers.c (hr_bgra_to_thumb).
inline void bgra_to_thumb(const uint8_t* bgra, size_t stride, uint8_t* dst, int sw, int sh, int dw, int dh)
{
    hr_bgra_to_thumb(bgra, stride, dst, sw, sh, dw, dh);
}

// NV12 -> thumbnail (RGB). Luma is averaged over up to 4x4 samples per destination pixel (same idea as
// hr_bgra_to_thumb()'s non-integer path); chroma is already half-resolution, so it is taken at the
// footprint's centre.
inline void nv12_to_thumb(const uint8_t* __restrict nv12,
                           uint8_t*       __restrict dst,
                           int sw, int sh, int dw, int dh)
{
    if (sw <= 1 || sh <= 1 || dw <= 0 || dh <= 0) return;
    const uint8_t* Y  = nv12;
    const uint8_t* UV = nv12 + (size_t)sw * (size_t)sh;
    auto c8 = [](int v) -> uint8_t { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); };
    const int nx = std::min(4, std::max(1, (sw + dw - 1) / dw));
    const int ny = std::min(4, std::max(1, (sh + dh - 1) / dh));
    static thread_local std::vector<int> xs, ys;
    build_thumb_sample_idx(xs, dw, sw, nx);
    build_thumb_sample_idx(ys, dh, sh, ny);
    const int cnt = nx * ny;
    for (int y = 0; y < dh; ++y) {
        const int* yi = &ys[(size_t)y * ny];
        const uint8_t* uvrow = UV + (size_t)(yi[ny / 2] / 2) * sw;
        uint8_t* o = dst + (size_t)y * dw * 3;
        for (int x = 0; x < dw; ++x) {
            const int* xi = &xs[(size_t)x * nx];
            int ysum = 0;
            for (int j = 0; j < ny; ++j) {
                const uint8_t* yrow = Y + (size_t)yi[j] * sw;
                for (int i = 0; i < nx; ++i) ysum += yrow[xi[i]];
            }
            const int yavg = (ysum + cnt / 2) / cnt;
            const int cx = xi[nx / 2] & ~1;
            const int l  = (yavg - 16) * 298;
            const int cb = (int)uvrow[cx + 0] - 128;
            const int cr = (int)uvrow[cx + 1] - 128;
            o[0] = c8((l + 409 * cr + 128) >> 8);
            o[1] = c8((l - 100 * cb - 208 * cr + 128) >> 8);
            o[2] = c8((l + 516 * cb + 128) >> 8);
            o += 3;
        }
    }
}

inline void bgra_downscale_band(const uint8_t* __restrict src, size_t src_stride,
                                 uint8_t*       __restrict dst,
                                 int sw, int sh, int dw, int dh,
                                 int dy0, int dy1)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (dy0 < 0) dy0 = 0;
    if (dy1 > dh) dy1 = dh;
    if (dy0 >= dy1) return;

    if (sw == dw && sh == dh) {
        // Whole-frame identity copy - independent per row, so still just copies this band's rows
        // rather than special-casing a single whole-buffer memcpy (this path can now be entered
        // from several worker threads at once, each with its own [dy0,dy1)).
        std::memcpy(dst + (size_t)dy0 * dw * 4,
                    src + (size_t)dy0 * src_stride,
                    (size_t)(dy1 - dy0) * dw * 4);
        return;
    }

    if ((sw % dw) == 0 && (sh % dh) == 0) {
        int rx = sw / dw, ry = sh / dh;
        int bsz = rx * ry;
        for (int y = dy0; y < dy1; ++y) {
            // same row-base hoist as bgra_to_thumb() above.
            uint8_t* orow = dst + (size_t)y * dw * 4;
            int sy0 = y * ry;
            for (int x = 0; x < dw; ++x) {
                uint32_t b = 0, g = 0, r = 0;
                int sx0 = x * rx;
                for (int by = 0; by < ry; ++by) {
                    const uint8_t* row = src + (size_t)(sy0 + by) * src_stride + (size_t)sx0 * 4;
                    for (int bx = 0; bx < rx; ++bx) {
                        b += row[bx*4+0];
                        g += row[bx*4+1];
                        r += row[bx*4+2];
                    }
                }
                uint8_t* o = orow + (size_t)x * 4;
                o[0] = (uint8_t)(b / (uint32_t)bsz);
                o[1] = (uint8_t)(g / (uint32_t)bsz);
                o[2] = (uint8_t)(r / (uint32_t)bsz);
                o[3] = 255;
            }
        }
    } else {
        // Nearest-neighbour fallback (non-integer ratio, e.g.
        float rx = (float)sw / dw, ry = (float)sh / dh;
        for (int y = dy0; y < dy1; ++y) {
            int sy = (int)(y * ry); if (sy >= sh) sy = sh - 1;
            const uint8_t* srow = src + (size_t)sy * src_stride;
            uint8_t*       orow = dst + (size_t)y  * dw * 4;
            for (int x = 0; x < dw; ++x) {
                int sx = (int)(x * rx); if (sx >= sw) sx = sw - 1;
                const uint8_t* s = srow + (size_t)sx * 4;
                uint8_t*       d = orow + (size_t)x  * 4;
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
            }
        }
    }
}

[[maybe_unused]] inline void bgra_downscale(const uint8_t* __restrict src,
                            uint8_t*       __restrict dst,
                            int sw, int sh, int dw, int dh)
{
    bgra_downscale_band(src, (size_t)sw * 4, dst, sw, sh, dw, dh, 0, dh);
}

// Outstanding "handed-off" Pipelines - see hr_pl_destroy()'s handed_off/
// leak_pl comments below for what this refers to.
inline std::atomic<int> g_handed_off_pipelines{0};

// Process-wide counter behind Pipeline::pv_seq.
inline std::atomic<uint64_t> g_pv_seq_counter{0};

// ---------------------------------------------------------------------------
// Pipeline state
// ---------------------------------------------------------------------------
struct Pipeline {
    int src_w = 0, src_h = 0;
    std::atomic<int> fps{30};
    int pv_w  = 960, pv_h = 540;
    std::atomic<int> preview_fps{15};

    // Whether anything is actually going to consume the live-preview thumbnail this pipeline
    // produces (hr_pl_get_preview()).
    std::atomic<bool> preview_needed{true};

    // The HomRec window is open but not the foreground window: nobody is watching closely, so the
    // thumbnail is capped at kPreviewLowFps (set by the UI through hr_pl_set_preview_low()).
    std::atomic<bool> preview_low{false};
    static constexpr int kPreviewLowFps = 10;

    // pipe_handle and `recording` are written by the UI thread
    // (hr_pl_set_recording()/hr_pl_end_recording_segment()) while the capture and writer
    // threads read - and the writer thread also zeroes - them, with no synchronisation at all.
    std::atomic<intptr_t> pipe_handle{0};
    std::atomic<bool> recording{false};   // pipe open → encode YUV; false → preview only

    std::atomic<bool> boost_priority{false};
    std::atomic<bool> light_cpu_path{false};

    int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
    // Guards the four crop_* fields above: hr_pl_set_capture_rect() runs on the UI thread
    // while capture_loop() may be mid-frame on this pipeline (Start() re-targets an already-
    // running preview pipeline).
    std::mutex crop_mtx;

    // "Effective" frame dimensions for THIS frame: src_w/src_h when crop_w==0, or
    // crop_w/crop_h when a crop rect is active.
    int eff_w = 0, eff_h = 0;

    std::atomic<int> out_w{0}, out_h{0};
    std::vector<uint8_t> scaled_buf;

    void* dx_ctx = nullptr;
    void* sw_ctx = nullptr;
    // 2.4: dx_ctx is a Windows.Graphics.Capture window source (wgc_capture.cpp), not a DXGI
    // duplication. It has no GPU-NV12 path, no dirty rectangles and draws the cursor itself.
    bool  wgc_mode = false;

    Yuv420pWorkerPool yuv_pool;

    // "Cursor" setting: whether to draw the live system cursor into each
    // captured frame (see hr_composite_cursor() in ui_utils.cpp).
    std::atomic<bool> include_cursor{false};
    int cap_origin_x = 0, cap_origin_y = 0;

    std::vector<uint8_t> bgra_buf;  // src_w * src_h * 4 -- ALWAYS the pristine, untouched last full-desktop frame

    // Per-tick work frame (cropped window rect and/or overlays/cursor baked in).
    std::vector<uint8_t> work_buf;
    // Pointer to the frame every downstream step reads this tick:
    // bgra_buf.data() (no crop/overlay/cursor -- zero extra cost) or
    // work_buf.data(). Set each tick in capture_loop(); read by update_preview().
    const uint8_t* frame_ptr = nullptr;
    size_t         frame_stride = 0;          // bytes per row of frame_ptr (a crop is read in place, so not always w*4)
    // The CPU path no longer bakes the pointer into the capture buffer (it is blended into the
    // converted YUV frame), so the live preview stamps it onto its own small thumbnail instead.
    bool pv_cursor = false;
    int  pv_cursor_ox = 0, pv_cursor_oy = 0;   // thumbnail source's top-left on the virtual desktop

    // Overlays configured from the UI (RecordingController pushes the
    // current list in via hr_pl_set_overlays whenever it changes -- drag,
    // resize, or edited through the Overlay Manager dialog).
    std::mutex overlays_mtx;
    std::vector<HrOverlayDesc> overlays;
    OverlayCompositor overlay_compositor;
    // OPT: bumped every time hr_pl_set_overlays() actually changes the list.
    std::atomic<uint64_t> overlays_gen{0};

    // Preview
    std::vector<uint8_t> pv_buf;
    std::mutex           pv_mtx;
    int  pv_actual_w = 0, pv_actual_h = 0;
    int  pv_native_w = 0, pv_native_h = 0;
    bool pv_ready    = false;
    // Bumped (from g_pv_seq_counter, so it is unique across pipelines) every time
    // update_preview() publishes a new thumbnail.
    std::atomic<uint64_t> pv_seq{0};

    std::thread       capture_thread;
    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    // auto_pause_on_idle: while paused, keep taking and discarding frames to notice the screen waking up
    std::atomic<bool> activity_watch{false};

    std::mutex              finish_mtx;
    std::condition_variable finish_cv;
    std::atomic<bool>       writer_thread_done{false};
    std::atomic<bool>       capture_thread_done{false};

    std::atomic<bool>       pending_close_requested{false};
    std::atomic<bool>       pending_close_done{false};

#ifdef _WIN32
    // Manual-reset event for overlapped writes to ffmpeg's stdin pipe - see write_pipe()'s own
    // comment for why this exists.
    HANDLE write_evt = nullptr;
#endif

    // ====== SELF-CLEANUP ON A TIMED-OUT SHUTDOWN ======

    std::atomic<int>  threads_remaining{2};
    std::atomic<bool> handed_off{false};

    void finish_thread() {
        if (threads_remaining.fetch_sub(1, std::memory_order_acq_rel) == 1 &&
            handed_off.load(std::memory_order_acquire)) {
#ifdef _WIN32
            if (dx_ctx && g_libs.dx_destroy) g_libs.dx_destroy(dx_ctx);
            if (sw_ctx && g_libs.sw_destroy) g_libs.sw_destroy(sw_ctx);
            if (write_evt) { CloseHandle(write_evt); write_evt = nullptr; }
#endif
            delete this;
            g_handed_off_pipelines.fetch_sub(1, std::memory_order_acq_rel);
        }
    }
    bool logged_lost_ = false; // edge-trigger for the DX_LOST diagnostic below
    bool logged_reset_fail_ = false; // edge-trigger for the reset-failed diagnostic below
    std::chrono::steady_clock::time_point next_reset_attempt_{};

    std::atomic<int64_t> frames_captured{0};
    std::atomic<int64_t> frames_dropped{0};
    std::atomic<int64_t> frames_stalled{0};
    std::atomic<double>  fps_actual{0.0};

    // ====== FRAME QUEUE FOR ASYNC WRITING ====== One queue entry = one converted YUV frame
    // plus how many consecutive times it must be written to the pipe.
    // A GPU picture travelling through the queue instead of `data` (in-process encoder, texture path):
    // owns one COM reference to an ID3D11Texture2D, released when the frame is consumed or dropped.
    struct TexRef {
        void *p = nullptr;       // IUnknown* of an ID3D11Texture2D (opaque here)
        TexRef() = default;
        explicit TexRef(void *x) : p(x) {}
        TexRef(TexRef &&o) noexcept : p(o.p) { o.p = nullptr; }
        TexRef &operator=(TexRef &&o) noexcept { if (this != &o) { reset(); p = o.p; o.p = nullptr; } return *this; }
        TexRef(const TexRef &) = delete;
        TexRef &operator=(const TexRef &) = delete;
        ~TexRef() { reset(); }
        void reset() {
#ifdef _WIN32
            if (p) static_cast<IUnknown *>(p)->Release();
#endif
            p = nullptr;
        }
    };
    // What the writer thread holds: an owned buffer (recycled through free_bufs) or a read-only picture shared
    // with the capture thread's PicPool.
    struct Pic {
        std::vector<uint8_t> own;
        PicPool::Buf sh;
        const uint8_t *data() const { return sh ? sh->data() : own.data(); }
        size_t size() const { return sh ? sh->size() : own.size(); }
        bool empty() const { return size() == 0; }
        void swap(Pic &o) { own.swap(o.own); sh.swap(o.sh); }
        void clear() { own.clear(); sh.reset(); }
    };
    struct QueuedFrame {
        std::vector<uint8_t> data;
        PicPool::Buf sh;         // shared picture: used instead of `data` when set
        TexRef tex;              // texture path: the picture IS this texture and `data` stays empty
        int repeat = 1;          // raw pipe: how many times the writer sends `data`
        // Timestamped pipe (ts_fps > 0): slot on the constant-fps timeline this picture starts at, or
        // -1 for the raw pipe. `repeat` is always 1 then - ffmpeg fills the gap to the next frame.
        int64_t pts = -1;
        int  w = 0, h = 0;       // size / layout of `data` (needed for the NUT stream header)
        bool nv12 = false;
    };
    // ---- timestamped pipe (static-screen frames are not sent at all) ----
    // > 0: frames go to ffmpeg inside a NUT stream (1/ts_fps time base) with explicit slot numbers
    // instead of as back-to-back raw frames; a frame is only sent when the picture changed.
    // Set by hr_pl_set_timestamped_pipe() BEFORE hr_pl_set_recording(.., 1, ..).
    std::atomic<int>     ts_fps{0};
    // In-process encoder (mf_encoder.cpp). != nullptr: the writer thread submits frames to it instead of
    // writing them to a pipe (pipe_handle then only holds a non-zero token so the rest of the pipeline
    // treats the segment as "open"). Requires the timestamped mode (ts_fps > 0). Cleared by the writer
    // thread when it ends the segment.
    std::atomic<void*>   mf_sink{nullptr};
    // The non-zero "pipe handle" value the controller passes in MF mode (see hr_pl_set_mf_sink()): never a
    // real HANDLE (those are multiples of 4), so the code that closes pipes must skip it.
    static constexpr intptr_t kMfPipeToken = 1;
    // The capture thread may hand finished NV12 GPU textures to mf_sink (no read-back). Cleared when the
    // encoder rejects textures, and only used while nothing is drawn on the picture by the CPU.
    std::atomic<bool>    mf_tex_ok{false};
    // Capture thread -> writer: first timeline slot that has NOT elapsed yet. The writer uses it to
    // finish the stream with the last picture held until the real end, and as a once-a-second
    // heartbeat on a static screen (see writer_loop()).
    std::atomic<int64_t> ts_end_slot{0};
    std::queue<QueuedFrame> pipe_queue;
    std::mutex pipe_queue_mtx;
    std::condition_variable pipe_queue_cv;
    std::thread writer_thread;
    std::atomic<bool> writer_running{false};
    static constexpr size_t MAX_QUEUE_SIZE = 8;  // ~25MB at 1080p NV12. Was 3: any 100ms hiccup in ffmpeg/QSV/disk (or a
                                                  // game stealing the CPU) evicted frames -> "Recording overloaded".
                                                  // Latency is irrelevant when recording to a file.

    // The converted (pointer-free, overlay-free) picture of the current bgra_buf, shared with the writer
    // thread, and what it was made from. Replaces the old per-frame last_yuv copies: an unchanged screen re-sends the same
    // shared buffer, a partly changed one converts just the dirty rows into a recycled buffer (pic_pool.h).
    PicPool pic_pool;
    struct PicKey {                           // everything besides bgra_buf's pixels the picture depends on
        int src_w = 0, src_h = 0, cx = 0, cy = 0, cw = 0, ch = 0, ow = 0, oh = 0;
        bool nv12 = false;
        bool operator==(const PicKey &o) const {
            return src_w == o.src_w && src_h == o.src_h && cx == o.cx && cy == o.cy && cw == o.cw && ch == o.ch &&
                   ow == o.ow && oh == o.oh && nv12 == o.nv12;
        }
        bool operator!=(const PicKey &o) const { return !(*this == o); }
    } pic_key;

    std::atomic<bool> gpu_convert{false};
    // Blend the overlays on the GPU (before the NV12 conversion) instead of on the CPU (ApplyNv12).
    std::atomic<bool> gpu_overlay{true};
    bool gpu_ov_failed_ = false;              // capture thread only: GPU overlays failed -> CPU compositor for good
    bool gpu_ov_pushed_ = false;              // capture thread only: the DXGI context holds a non-empty layer list
    bool logged_gpu_ov_ = false;              // "overlays are drawn on the GPU" logged once
    std::vector<HrGpuLayer> gpu_layers_;      // scratch for OverlayCompositor::CollectGpuLayers()
    bool gpu_failed = false;                  // capture thread only: give up for this pipeline
    bool gpu_fail_transient = false;          // gpu_failed came from a runtime error that is worth retrying
    int  gpu_fail_count = 0;                  // runtime GPU errors so far (retry limit 3)
    std::chrono::steady_clock::time_point gpu_retry_at{};
    bool logged_gpu_scale_ = false;           // "desktop size changed, GPU path scales" logged once
    bool logged_gpu_off_ = false;             // "gpu_convert is ON but the GPU path is not used" logged once
    bool nv12_valid = false;                  // a complete GPU-converted frame has been received at least once
    bool nv12_clean = false;                  // ...and nv12_buf still holds it (false after a zero-copy hand-over to the writer)
    std::vector<uint8_t> nv12_buf;            // latest clean GPU-converted frame
    const uint8_t* frame_nv12 = nullptr;      // set on GPU ticks so update_preview() can use it
    std::vector<uint8_t> pv_nv12;             // GPU ticks with overlays: preview copy that has them baked in
    int  nv12_w = 0, nv12_h = 0;
    uint64_t st_partial_conv = 0, st_gpu_ticks = 0;

    std::queue<std::vector<uint8_t>> free_bufs;
    std::mutex free_bufs_mtx;
    static constexpr size_t MAX_FREE_BUFS = 1;

    // -------------------------------------------------------------------------
    // Write raw bytes to pipe
    // -------------------------------------------------------------------------
    bool write_pipe(const uint8_t* data, size_t total);

    // -------------------------------------------------------------------------
    // Writer thread - consumes frames from queue and writes to pipe
    // -------------------------------------------------------------------------
    void writer_loop();

    // Update preview thumbnail - directly from BGRA, no intermediate RGB copy
    // OPT: устранён bgra_to_rgb_inplace() и буфер rgb_pv
    void update_preview();

    // -------------------------------------------------------------------------
    // Main capture loop
    // -------------------------------------------------------------------------
    void capture_loop();
};
