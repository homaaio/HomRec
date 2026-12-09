// Pipeline::update_preview (live-preview thumbnail). Moved unchanged out of pipeline.cpp.
#include "pipeline_internal.h"

void Pipeline::update_preview() {
        std::lock_guard<std::mutex> lock(pv_mtx);   // also guards pv_w/pv_h (hr_pl_set_preview_size)
        int tw = pv_w, th = pv_h;
        if (eff_w > 0 && eff_h > 0) {
            float ar = (float)eff_w / (float)eff_h;
            if (tw > (int)(th * ar)) tw = (int)(th * ar);
            else                      th = (int)(tw / ar);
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
        pv_ready =    true;
        pv_seq.store(g_pv_seq_counter.fetch_add(1, std::memory_order_relaxed) + 1,
                     std::memory_order_release);
}
