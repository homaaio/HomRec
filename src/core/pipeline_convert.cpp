// Thumbnail converters and the BGRA box downscaler used by the preview thread (and, on Windows,
// by Yuv420pWorkerPool). Moved unchanged out of pipeline.cpp; declared in pipeline_internal.h.
#include "pipeline_internal.h"

// Source indices for thumbnail sampling: for each of `dst` destination pixels, `n` points spread evenly
// across its footprint in a source row/column of length `src` (out[d*n + k] is the k-th sample).
static void build_thumb_sample_idx(std::vector<int>& out, int dst, int src, int n)
{
    out.resize((size_t)dst * (size_t)n);
    for (int d = 0; d < dst; ++d)
        for (int k = 0; k < n; ++k) {
            int64_t v = ((int64_t)(2 * n * d + 2 * k + 1) * src) / ((int64_t)2 * n * dst);
            out[(size_t)d * n + k] = (int)(v >= src ? src - 1 : v);
        }
}

// NV12 -> thumbnail (RGB). Luma is averaged over up to 4x4 samples per destination pixel (same idea as
// hr_bgra_to_thumb()'s non-integer path); chroma is already half-resolution, so it is taken at the
// footprint's centre.
void nv12_to_thumb(const uint8_t* __restrict nv12,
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

void bgra_downscale_band(const uint8_t* __restrict src, size_t src_stride,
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

[[maybe_unused]] static void bgra_downscale(const uint8_t* __restrict src,
                            uint8_t*       __restrict dst,
                            int sw, int sh, int dw, int dh)
{
    bgra_downscale_band(src, (size_t)sw * 4, dst, sw, sh, dw, dh, 0, dh);
}
