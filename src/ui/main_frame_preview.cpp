// main_frame_preview.cpp - PreviewPanel: the live preview and its overlay editing.
// Split out of main_frame.cpp; the code is unchanged.
#include "main_frame_internal.h"

// ---------------------------------------------------------------------------
// PreviewPanel
// ---------------------------------------------------------------------------
namespace {
// Size (px) of the square resize handles drawn on/hit-tested against each
// overlay frame - big enough to grab comfortably on a scaled-down preview.
constexpr int kOverlayHandle = 10;

// Where an overlay's rectangle lands inside the on-screen preview bitmap.
// `prev` is the bitmap's rect within the panel, sx/sy convert overlay-space
// (native capture) pixels to on-screen pixels.
wxRect OverlayScreenRect(const OverlayDef &ov, const wxRect &prev, double sx, double sy) {
    const int minpx = kOverlayHandle * 2;
    const int rx = prev.GetX() + (int)(ov.x * sx);
    const int ry = prev.GetY() + (int)(ov.y * sy);
    const int rw = std::max(1, (int)(ov.w * sx));
    const int rh = std::max(1, (int)(ov.h * sy));
    wxRect r(rx, ry, rw, rh);
    r.Intersect(prev);
    if (r.IsEmpty() || r.GetWidth() <= 0 || r.GetHeight() <= 0) {
        const int w = std::min(minpx, prev.GetWidth()), h = std::min(minpx, prev.GetHeight());
        const int x = std::clamp(rx, prev.GetX(), prev.GetX() + std::max(0, prev.GetWidth() - w));
        const int y = std::clamp(ry, prev.GetY(), prev.GetY() + std::max(0, prev.GetHeight() - h));
        return wxRect(x, y, w, h);
    }
    if (r.GetWidth() < minpx) {
        const int w = std::min(minpx, prev.GetWidth());
        r.SetX(std::min(r.GetX(), prev.GetX() + prev.GetWidth() - w));
        r.SetWidth(w);
    }
    if (r.GetHeight() < minpx) {
        const int h = std::min(minpx, prev.GetHeight());
        r.SetY(std::min(r.GetY(), prev.GetY() + prev.GetHeight() - h));
        r.SetHeight(h);
    }
    return r;
}
} // namespace

PreviewPanel::PreviewPanel(wxWindow *parent, RecordingController *&rec, AppState &state)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS),
      rec_(rec), state_(state), overlay_save_timer_(this) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    Bind(wxEVT_PAINT, &PreviewPanel::OnPaint, this);
    // See ColorSlider's ctor (themed_widgets.cpp) for why: a buffered paint DC only blits the
    // invalidated strip back to screen on resize, not the whole client area, which can leave
    // stale pixels behind when the window is enlarged.
    Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) { Refresh(true); evt.Skip(); });
    Bind(wxEVT_LEFT_DOWN, &PreviewPanel::OnLeftDown, this);
    Bind(wxEVT_MOTION, &PreviewPanel::OnMouseMove, this);
    Bind(wxEVT_LEFT_UP, &PreviewPanel::OnLeftUp, this);
    Bind(wxEVT_RIGHT_UP, &PreviewPanel::OnRightUp, this);
    Bind(wxEVT_KEY_DOWN, &PreviewPanel::OnKeyDown, this);
    Bind(wxEVT_MOUSE_CAPTURE_LOST, &PreviewPanel::OnCaptureLost, this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) { FlushOverlaySave(); }, overlay_save_timer_.GetId());
}

void PreviewPanel::ScheduleOverlaySave() {
    overlay_save_pending_ = true;
    overlay_save_timer_.StartOnce(400); // restarts on every call = debounce
}

void PreviewPanel::FlushOverlaySave() {
    overlay_save_timer_.Stop();
    if (!overlay_save_pending_) return;
    overlay_save_pending_ = false;
    HrcConfig::SaveActiveOverlays(state_);
    if (desktop_save_pending_) {
        desktop_save_pending_ = false;
        if (on_desktop_changed) on_desktop_changed();
    }
}

// The layer behind `idx`. The Desktop layer is not an OverlayDef (see AppState::desktop_*), so it is rebuilt into a
// proxy on every call: its rectangle is the whole picture until it has been moved or resized.
OverlayDef *PreviewPanel::LayerAt(int idx) const {
    if (idx >= 0) return idx < (int)state_.overlays.size() ? &state_.overlays[(size_t)idx] : nullptr;
    if (idx != kDesktopLayer || !state_.desktop_present) return nullptr;
    int cw = 0, ch = 0;
    if (!GetNativeSize(cw, ch)) return nullptr;
    OverlayDef &d = desktop_proxy_;
    d.type = "desktop";
    d.name = state_.desktop_name.empty() ? "Desktop" : state_.desktop_name;
    d.visible = state_.desktop_visible;
    d.locked = state_.desktop_locked;
    d.lock_aspect = state_.desktop_lock_aspect;
    if (state_.DesktopMoved()) {
        d.x = state_.desktop_x; d.y = state_.desktop_y; d.w = state_.desktop_w; d.h = state_.desktop_h;
    } else {
        d.x = 0; d.y = 0; d.w = cw; d.h = ch;
    }
    return &d;
}

// Copies the proxy of the Desktop layer back after a drag / nudge. A rectangle that is exactly the picture again goes
// back to "plain" (all zero), which keeps the cheap capture paths (no blanking + redraw of the monitor picture).
void PreviewPanel::StoreLayer(int idx) {
    if (idx != kDesktopLayer) return;
    const OverlayDef &d = desktop_proxy_;
    int cw = 0, ch = 0;
    if (GetNativeSize(cw, ch) && d.x == 0 && d.y == 0 && d.w == cw && d.h == ch) {
        state_.desktop_x = state_.desktop_y = state_.desktop_w = state_.desktop_h = 0;
    } else {
        state_.desktop_x = d.x; state_.desktop_y = d.y; state_.desktop_w = d.w; state_.desktop_h = d.h;
    }
    desktop_save_pending_ = true;
}

// Frames are only drawn around the clicked layer (they used to be drawn around every overlay all the time, blue
// when not clicked). On a screenshot (Preview off) the overlays themselves are not in the picture, so there every
// overlay keeps its frame - it is the only sign of where they are.
bool PreviewPanel::FrameShown(int idx) const {
    if (idx == kNoLayer) return false;
    if (idx >= 0 && snapshot_mode_) return true;
    return idx == selected_overlay_index_ || idx == drag_overlay_index_;
}

void PreviewPanel::OpenLayerMenu(int layer, const wxPoint &client_pt) {
    if (!on_layer_menu) return;
    std::string keep_id;
    if (layer >= 0 && layer < (int)state_.overlays.size()) keep_id = state_.overlays[(size_t)layer].id;
    selected_overlay_index_ = layer;       // the frame is there while the menu is open
    Refresh();
    Update();
    on_layer_menu(layer, ClientToScreen(client_pt));
    // The menu may have deleted, moved or renamed the layer: keep the selection on the same one.
    if (layer == kDesktopLayer) {
        selected_overlay_index_ = state_.desktop_present ? kDesktopLayer : kNoLayer;
    } else if (keep_id.empty()) {
        selected_overlay_index_ = layer < (int)state_.overlays.size() ? layer : kNoLayer;
    } else {
        selected_overlay_index_ = kNoLayer;
        for (size_t i = 0; i < state_.overlays.size(); ++i)
            if (state_.overlays[i].id == keep_id) { selected_overlay_index_ = (int)i; break; }
    }
    Refresh();
}

void PreviewPanel::PollRefresh() {
    if (snapshot_mode_) { Refresh(false); return; } // static image; painting is cached and cheap
    if (state_.disable_preview) {
        if ((++idle_ticks_ % 10) == 0) Refresh(false);
        return;
    }
    const uint64_t cur = rec_ ? rec_->PreviewSeq() : 0;
    // Update() paints now: a bare Refresh() leaves the repaint to WM_PAINT, which Windows delivers only when the
    // queue is otherwise empty, so frames were dropped between timer ticks.
    if (cur != pv_seq_ || (cur == 0 && have_frame_)) { Refresh(false); Update(); return; }
    if ((++idle_ticks_ % 10) == 0) Refresh(false);
}

bool PreviewPanel::GetNativeSize(int &w, int &h) const {
    w = h = 0;
    if (snapshot_mode_) {
        w = snapshot_native_w_ > 0 ? snapshot_native_w_ : snapshot_w_;
        h = snapshot_native_h_ > 0 ? snapshot_native_h_ : snapshot_h_;
        return w > 0 && h > 0;
    }
    if (have_frame_ && frame_native_w_ > 0 && frame_native_h_ > 0) {
        w = frame_native_w_;
        h = frame_native_h_;
        return true;
    }
    return rec_ && rec_->GetPreviewNativeSize(w, h) && w > 0 && h > 0;
}

void PreviewPanel::OnPaint(wxPaintEvent &) {
    wxAutoBufferedPaintDC dc(this);

    if (state_.disable_preview && !snapshot_mode_) {
        // Nothing reads these while the preview is off; GetPreviewFrameIfNew() re-grows frame_buf_ when it is back.
        if (!frame_buf_.empty() || !last_frame_buf_.empty() || cached_bmp_.IsOk()) {
            std::vector<uint8_t>().swap(frame_buf_);
            std::vector<uint8_t>().swap(last_frame_buf_);
            cached_bmp_ = wxNullBitmap;
            cache_dirty_ = true;
            pv_seq_ = 0; // so the first frame of a re-created pipeline counts as new even if its sequence number equals the old one
        }
        // Deliberately distinct from the "no frame yet" placeholder below -
        // this is an intentional choice (Settings > Disable live preview),
        // not something that looks broken/waiting.
        wxColour grey(90, 90, 96);
        dc.SetBackground(wxBrush(grey));
        dc.Clear();
        dc.SetTextForeground(wxColour(230, 230, 235));
        wxFont f = GetFont();
        f.SetPointSize(f.GetPointSize() + 6);
        dc.SetFont(f);
        wxString smiley = ":)";
        wxSize ext = dc.GetTextExtent(smiley);
        wxSize cs = GetClientSize();
        int smileyY = (cs.GetHeight() - ext.GetHeight()) / 2;
        dc.DrawText(smiley, (cs.GetWidth() - ext.GetWidth()) / 2, smileyY);

        // Preview being off means there's no live image to drag overlays against - clicking
        // anywhere in this area grabs a one-off screenshot and edits them on that instead (see
        // OnLeftDown() / BeginSnapshotEditing()).
        if (state_.hint_no_overlay) {
            wxFont hintFont = GetFont();
            dc.SetFont(hintFont);
            wxString hint = "Preview is off - click here to move/resize your overlays on a screenshot.";
            wxSize hintExt = dc.GetTextExtent(hint);
            dc.DrawText(hint, (cs.GetWidth() - hintExt.GetWidth()) / 2, smileyY + ext.GetHeight() + 8);
        }
        return;
    }

    dc.SetBackground(wxBrush(GetBackgroundColour()));
    dc.Clear();

    // Where this paint's pixels come from. No per-paint copies any more: the
    // snapshot is read in place, and the live path asks the pipeline for a
    // frame only if its sequence number moved (GetPreviewFrameIfNew).
    const uint8_t *src = nullptr;
    int w = 0, h = 0;
    bool new_frame = false;
    if (snapshot_mode_) {
        w = snapshot_w_; h = snapshot_h_;
        if (w > 0 && h > 0 && snapshot_buf_.size() >= (size_t)w * (size_t)h * 3) {
            src = snapshot_buf_.data();
            new_frame = snapshot_dirty_;
        }
    } else if (rec_) {
        const int r = rec_->GetPreviewFrameIfNew(frame_buf_, frame_w_, frame_h_,
                                                 frame_native_w_, frame_native_h_, pv_seq_);
        if (r == 0) {
            pv_seq_ = 0;
            have_frame_ = false;
        } else {
            have_frame_ = true;
            new_frame = (r == 1);
            if (frame_w_ > 0 && frame_h_ > 0 &&
                frame_buf_.size() >= (size_t)frame_w_ * (size_t)frame_h_ * 3) {
                src = frame_buf_.data();
                w = frame_w_; h = frame_h_;
            }
        }
    }
    if (!src) {
        dc.SetTextForeground(wxColour(150, 150, 160));
        wxFont f = GetFont();
        dc.SetFont(f);
        wxSize ext = dc.GetTextExtent(placeholder_);
        wxSize cs = GetClientSize();
        dc.DrawText(placeholder_, (cs.GetWidth() - ext.GetWidth()) / 2, (cs.GetHeight() - ext.GetHeight()) / 2);
        return;
    }

    // pipeline.cpp's bgra_to_thumb() writes true RGB order (o[0]=r,
    // o[1]=g, o[2]=b - see its BGR->RGB nearest-neighbour fallback branch),
    // so this can go straight into a wxImage with no channel swap.
    wxSize cs = GetClientSize();
    if (cs.GetWidth() > 0 && cs.GetHeight() > 0) {
        const size_t need = (size_t)w * (size_t)h * 3;
        const bool geometry_changed = w != cached_src_w_ || h != cached_src_h_ ||
                                      cs.GetWidth() != cached_panel_w_ ||
                                      cs.GetHeight() != cached_panel_h_;
        bool rescale = cache_dirty_ || !cached_bmp_.IsOk() || geometry_changed;
        // A new sequence number doesn't always mean new pixels (a static
        // desktop republishes the same thumbnail); the byte compare is far
        // cheaper than the bilinear rescale it can avoid.
        if (!rescale && new_frame)
            rescale = last_frame_buf_.size() != need ||
                      std::memcmp(src, last_frame_buf_.data(), need) != 0;

        if (rescale) {
            // Preserve aspect ratio (letterbox/pillarbox) instead of stretching
            // to fill the panel.
            wxImage img(w, h, const_cast<uint8_t *>(src), /*static_data=*/true);
            double scale = std::min((double)cs.GetWidth() / w, (double)cs.GetHeight() / h);
            int dw = std::max(1, (int)(w * scale));
            int dh = std::max(1, (int)(h * scale));
            if (std::abs(dw - w) <= 3 && std::abs(dh - h) <= 3) {
                // The pipeline already produced the thumbnail at the pane's size (see
                // RecordingController::SetPreviewViewSize): no CPU rescale at all.
                cached_bmp_ = wxBitmap(img);
                dw = w; dh = h;
            } else {
                // Thumbnail size differs (capped by the preview-quality setting, or the pane just
                // changed size and the next thumbnail isn't here yet).
                // wxIMAGE_QUALITY_NORMAL is nearest-neighbour; averaging when shrinking keeps small detail.
                wxImage scaled = img.Scale(dw, dh, (dw < w || dh < h) ? wxIMAGE_QUALITY_BOX_AVERAGE
                                                                      : wxIMAGE_QUALITY_BILINEAR);
                cached_bmp_ = wxBitmap(scaled);
            }
            cached_src_w_ = w; cached_src_h_ = h;
            cached_dst_w_ = dw; cached_dst_h_ = dh;
            cached_panel_w_ = cs.GetWidth(); cached_panel_h_ = cs.GetHeight();
            last_frame_buf_.assign(src, src + need);
            cache_dirty_ = false;
        }
        // Ask for a thumbnail at the pane's size (hysteresis: ignore jitter < 8 px).
        if (rec_ && !snapshot_mode_ &&
            (std::abs(cs.GetWidth() - req_pv_w_) >= 8 || std::abs(cs.GetHeight() - req_pv_h_) >= 8)) {
            req_pv_w_ = cs.GetWidth();
            req_pv_h_ = cs.GetHeight();
            rec_->SetPreviewViewSize(req_pv_w_, req_pv_h_);
        }
        if (snapshot_mode_) snapshot_dirty_ = false;
        dc.DrawBitmap(cached_bmp_, (cs.GetWidth() - cached_dst_w_) / 2, (cs.GetHeight() - cached_dst_h_) / 2);
    }

    wxRect prevRect;
    int nw = 0, nh = 0;
    if (GetPreviewRect(prevRect) && GetNativeSize(nw, nh)) {
        double sx = (double)prevRect.GetWidth() / nw;
        double sy = (double)prevRect.GetHeight() / nh;
        if (selected_overlay_index_ >= (int)state_.overlays.size() ||
            (selected_overlay_index_ == kDesktopLayer && !state_.desktop_present))
            selected_overlay_index_ = kNoLayer;

        // Nothing of the frames / labels may be painted outside the picture (see OverlayScreenRect()).
        dc.SetClippingRegion(prevRect);

        // One frame (+ handles + label). `active` = the clicked layer (yellow); the blue ones only exist on a screenshot.
        auto draw_frame = [&](const OverlayDef &ov, bool active) {
            wxRect r = OverlayScreenRect(ov, prevRect, sx, sy);
            wxColour accent = active ? wxColour(255, 210, 90) : wxColour(120, 170, 250);

            // Dark outer line first so the frame stays readable on top of
            // both bright and dark screen content.
            dc.SetBrush(*wxTRANSPARENT_BRUSH);
            dc.SetPen(wxPen(wxColour(0, 0, 0), 1));
            dc.DrawRectangle(r.GetX() - 1, r.GetY() - 1, r.GetWidth() + 2, r.GetHeight() + 2);
            dc.SetPen(wxPen(accent, active ? 2 : 1));
            dc.DrawRectangle(r);

            dc.SetBrush(wxBrush(accent));
            dc.SetPen(wxPen(wxColour(0, 0, 0), 1));
            dc.DrawRectangle(r.GetRight() - kOverlayHandle + 1, r.GetBottom() - kOverlayHandle + 1,
                             kOverlayHandle, kOverlayHandle);
            dc.DrawRectangle(r.GetX(), r.GetY(), kOverlayHandle, kOverlayHandle);

            wxString label = wxString::FromUTF8((ov.name.empty() ? ov.type : ov.name).c_str());
            if (!ov.visible) label += " (hidden)";
            if (ov.locked) label += " (locked)";
            if (!label.empty()) {
                wxSize te = dc.GetTextExtent(label);
                int ty = r.GetY() - prevRect.GetY() >= te.GetHeight() + 2 ? r.GetY() - te.GetHeight() - 2
                                                                          : r.GetY() + kOverlayHandle + 2;
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(wxColour(20, 20, 26)));
                dc.DrawRectangle(r.GetX(), ty, te.GetWidth() + 6, te.GetHeight() + 2);
                dc.SetTextForeground(accent);
                dc.DrawText(label, r.GetX() + 3, ty + 1);
            }
        };

        // The main layer is the backmost one: its frame goes first, the overlays' frames over it.
        if (FrameShown(kDesktopLayer)) {
            if (const OverlayDef *d = LayerAt(kDesktopLayer))
                if (d->visible || snapshot_mode_) draw_frame(*d, true);
        }
        for (int i = (int)state_.overlays.size() - 1; i >= 0; --i) {
            if (!FrameShown(i)) continue;
            const auto &ov = state_.overlays[(size_t)i];
            // In snapshot mode every overlay is shown/draggable, even a hidden one - that's the only
            // way left to reach it when the live preview (where it'd otherwise be temporarily unhidden
            // via Show/Hide) is off.
            if (!ov.visible && !snapshot_mode_) continue;
            draw_frame(ov, i == drag_overlay_index_ || i == selected_overlay_index_);
        }

        // Centre guides while a dragged overlay is snapped to the middle of the picture.
        if (drag_overlay_index_ != kNoLayer && (snap_center_x_ || snap_center_y_)) {
            dc.SetPen(wxPen(wxColour(255, 210, 90), 1, wxPENSTYLE_SHORT_DASH));
            if (snap_center_x_) {
                const int gx = prevRect.GetX() + prevRect.GetWidth() / 2;
                dc.DrawLine(gx, prevRect.GetY(), gx, prevRect.GetBottom());
            }
            if (snap_center_y_) {
                const int gy = prevRect.GetY() + prevRect.GetHeight() / 2;
                dc.DrawLine(prevRect.GetX(), gy, prevRect.GetRight(), gy);
            }
        }
        dc.DestroyClippingRegion();
    }

    if (snapshot_mode_) {
        wxString msg = "Editing overlays on a screenshot - right-click: Refresh / Done (Esc)";
        wxSize te = dc.GetTextExtent(msg);
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(wxColour(20, 20, 26)));
        dc.DrawRectangle(0, 0, te.GetWidth() + 12, te.GetHeight() + 6);
        dc.SetTextForeground(wxColour(255, 210, 90));
        dc.DrawText(msg, 6, 3);
    }
}

bool PreviewPanel::GetPreviewRect(wxRect &out) const {
    if (cached_dst_w_ <= 0 || cached_dst_h_ <= 0) return false;
    wxSize cs = GetClientSize();
    int ox = (cs.GetWidth() - cached_dst_w_) / 2;
    int oy = (cs.GetHeight() - cached_dst_h_) / 2;
    out = wxRect(ox, oy, cached_dst_w_, cached_dst_h_);
    return true;
}

// Topmost layer under (mx,my), or kNoLayer. Earlier entries paint on top of
// later ones, so walk forwards to grab the one the user actually sees; the main (Desktop) layer is the backmost, so
// it is tried last - and only while it is unlocked: a locked main layer is just the background, a click passes
// through it (that is what makes a click on "empty space" deselect).
// `corner` reports whether a resize handle (vs. the plain body) was hit. Handles are only there while the layer's
// frame is drawn (see FrameShown()).
int PreviewPanel::HitTestOverlay(int mx, int my, Corner &corner) const {
    corner = Corner::kNone;
    wxRect prevRect;
    int nw = 0, nh = 0;
    if (!GetPreviewRect(prevRect) || !GetNativeSize(nw, nh)) return kNoLayer;
    double sx = (double)prevRect.GetWidth() / nw;
    double sy = (double)prevRect.GetHeight() / nh;

    auto test = [&](int idx) -> bool {
        const OverlayDef *ov = LayerAt(idx);
        if (!ov) return false;
        if (!ov->visible && !snapshot_mode_) return false;
        wxRect r = OverlayScreenRect(*ov, prevRect, sx, sy);
        if (FrameShown(idx)) {
            wxRect brHandle(r.GetRight() - kOverlayHandle + 1, r.GetBottom() - kOverlayHandle + 1,
                            kOverlayHandle, kOverlayHandle);
            wxRect tlHandle(r.GetX(), r.GetY(), kOverlayHandle, kOverlayHandle);
            if (brHandle.Contains(mx, my))  { corner = Corner::kBottomRight; return true; }
            if (tlHandle.Contains(mx, my))  { corner = Corner::kTopLeft;     return true; }
        }
        if (r.Contains(mx, my))             { corner = Corner::kNone;        return true; }
        return false;
    };

    for (int i = 0; i < (int)state_.overlays.size(); ++i)
        if (test(i)) return i;
    if (state_.desktop_present && !state_.desktop_locked && test(kDesktopLayer)) return kDesktopLayer;
    return kNoLayer;
}

void PreviewPanel::OnLeftDown(wxMouseEvent &evt) {
    SetFocus(); // so the arrow keys / Esc reach OnKeyDown()

    // Preview is off: there's no live picture to grab an overlay on, so a
    // click here starts an edit-on-screenshot session instead (nothing
    // visible happened at all on click before this).
    if (state_.disable_preview && !snapshot_mode_) {
        if (!state_.overlays.empty()) BeginSnapshotEditing();
        evt.Skip();
        return;
    }

    Corner corner = Corner::kNone;
    int hit = HitTestOverlay(evt.GetX(), evt.GetY(), corner);
    const OverlayDef *hit_ov = hit != kNoLayer ? LayerAt(hit) : nullptr;
    if (hit_ov) {
        const OverlayDef &ov = *hit_ov;
        // (a left click only selects / drags; the layer menu is on right-click, see OnRightUp())
        press_layer_ = hit;
        drag_threshold_passed_ = false;
        if (ov.locked) {
            // "Lock position and size" (Layers panel): can be selected, can't be moved or resized.
            selected_overlay_index_ = hit;
            drag_overlay_index_ = kNoLayer;
            drag_corner_ = Corner::kNone;
            Refresh();
            return;
        }
        drag_corner_ = corner;
        drag_overlay_index_ = hit;
        selected_overlay_index_ = hit;
        drag_start_mouse_x_ = evt.GetX();
        drag_start_mouse_y_ = evt.GetY();
        drag_start_ov_x_ = ov.x;
        drag_start_ov_y_ = ov.y;
        drag_start_ov_w_ = ov.w;
        drag_start_ov_h_ = ov.h;
        drag_moved_ = false;
        if (!HasCapture()) CaptureMouse();
        Refresh();
        return;
    }

    // Empty space: nothing is selected any more, so no frame is drawn.
    press_layer_ = kNoLayer;
    if (drag_overlay_index_ != kNoLayer || selected_overlay_index_ != kNoLayer) {
        if (HasCapture()) ReleaseMouse();
        drag_overlay_index_ = kNoLayer;
        selected_overlay_index_ = kNoLayer;
        drag_corner_ = Corner::kNone;
        Refresh();
    }
    evt.Skip();
}

void PreviewPanel::OnMouseMove(wxMouseEvent &evt) {
    // Button released without us ever seeing the LEFT_UP (released over a
    // modal/other window): finish the drag properly instead of leaving it
    // stuck and the position unsaved.
    if (drag_overlay_index_ != kNoLayer && !evt.LeftIsDown()) { press_layer_ = kNoLayer; EndDrag(); }
    if (drag_overlay_index_ == kNoLayer || !evt.LeftIsDown()) {
        // Not dragging - just tell the user what's grabbable here.
        Corner corner = Corner::kNone;
        int hit = (state_.disable_preview && !snapshot_mode_)
                      ? kNoLayer : HitTestOverlay(evt.GetX(), evt.GetY(), corner);
        const OverlayDef *hit_ov = hit != kNoLayer ? LayerAt(hit) : nullptr;
        wxStockCursor cur = wxCURSOR_ARROW;
        if (state_.disable_preview && !snapshot_mode_ && !state_.overlays.empty()) cur = wxCURSOR_HAND;
        else if (hit_ov && hit_ov->locked) cur = wxCURSOR_ARROW;   // locked: nothing to grab
        else if (hit_ov) {
            cur = corner == Corner::kBottomRight ? wxCURSOR_SIZENWSE
                : corner == Corner::kTopLeft     ? wxCURSOR_SIZENWSE
                                                 : wxCURSOR_SIZING;
        }
        SetCursor(wxCursor(cur));
        evt.Skip();
        return;
    }
    OverlayDef *ovp = LayerAt(drag_overlay_index_);
    if (!ovp) { // list changed under us
        drag_overlay_index_ = kNoLayer;
        evt.Skip();
        return;
    }
    // A plain click wobbles a pixel or two: nothing moves until the mouse has gone a few pixels from where it went
    // down (then the layer follows the whole distance). A release before that is a click and opens the menu.
    if (!drag_threshold_passed_) {
        constexpr int kClickSlop = 4;
        if (std::abs(evt.GetX() - drag_start_mouse_x_) <= kClickSlop &&
            std::abs(evt.GetY() - drag_start_mouse_y_) <= kClickSlop) {
            evt.Skip();
            return;
        }
        drag_threshold_passed_ = true;
    }
    wxRect prevRect;
    int cw = 0, ch = 0;
    if (!GetPreviewRect(prevRect) || prevRect.GetWidth() <= 0 || prevRect.GetHeight() <= 0 ||
        !GetNativeSize(cw, ch)) {
        evt.Skip();
        return;
    }
    double sx = (double)prevRect.GetWidth() / cw;
    double sy = (double)prevRect.GetHeight() / ch;

    // Convert the mouse delta from on-screen preview pixels back to real
    // capture-resolution pixels (the space OverlayDef::x/y/w/h -- and the
    // actual recording -- live in), not thumbnail pixels.
    int dx = (int)std::lround((evt.GetX() - drag_start_mouse_x_) / sx);
    int dy = (int)std::lround((evt.GetY() - drag_start_mouse_y_) / sy);

    OverlayDef &ov = *ovp;
    using namespace HrOverlayGeom;
    const Rect start{drag_start_ov_x_, drag_start_ov_y_, drag_start_ov_w_, drag_start_ov_h_};
    // Shift = keep the overlay's proportions (a 500x500 picture can't become 1000x200); an overlay with
    // "Keep proportions" ticked does it without Shift, and Shift then lets go of it.
    const bool keep = KeepAspect(ov.lock_aspect, evt.ShiftDown());
    snap_center_x_ = snap_center_y_ = false;
    if (drag_corner_ == Corner::kBottomRight) {
        // Top-left corner stays put; bottom-right corner follows the mouse.
        const Rect r = ResizeBottomRight(start, dx, dy, cw, ch, keep);
        ov.w = r.w; ov.h = r.h;
    } else if (drag_corner_ == Corner::kTopLeft) {
        // Bottom-right corner stays put; the top-left corner follows the mouse instead.
        const Rect r = ResizeTopLeft(start, dx, dy, cw, ch, keep);
        ov.x = r.x; ov.y = r.y; ov.w = r.w; ov.h = r.h;
    } else {
        Rect r = start;
        r.x += dx; r.y += dy;
        ClampMove(r, cw, ch);
        // Centre snap (hold Alt to move freely): ~8 screen pixels of pull toward the middle of the picture.
        if (!evt.AltDown()) {
            const int thr = std::max(2, (int)std::lround(8.0 / std::min(sx, sy)));
            const Snap sn = SnapToCenter(r, cw, ch, thr);
            snap_center_x_ = sn.x;
            snap_center_y_ = sn.y;
        }
        ov.x = r.x; ov.y = r.y;
    }
    StoreLayer(drag_overlay_index_);     // the main layer lives in AppState::desktop_*, not in the overlay list
    if (dx != 0 || dy != 0) drag_moved_ = true;
    Refresh();
}

void PreviewPanel::EndDrag() {
    if (drag_overlay_index_ == kNoLayer) return;
    if (HasCapture()) ReleaseMouse();
    drag_overlay_index_ = kNoLayer; // selected_overlay_index_ stays - the frame stays highlighted
    drag_corner_ = Corner::kNone;
    snap_center_x_ = snap_center_y_ = false;
    if (drag_moved_) {
        drag_moved_ = false;
        overlay_save_pending_ = true;
        FlushOverlaySave();
    }
    Refresh();
}

void PreviewPanel::OnLeftUp(wxMouseEvent &evt) {
    press_layer_ = kNoLayer;
    EndDrag();
    evt.Skip();
}

// Right-click on the preview: Preview off / on (the old "Preview: ON/OFF" header button), plus, while
// editing on a screenshot, Refresh (re-take it) / Done.
void PreviewPanel::OnRightUp(wxMouseEvent &evt) {
    if (!(state_.disable_preview && !snapshot_mode_)) {
        Corner corner = Corner::kNone;
        const int hit = HitTestOverlay(evt.GetX(), evt.GetY(), corner);
        if (hit >= 0 && LayerAt(hit)) { OpenLayerMenu(hit, evt.GetPosition()); return; }
    }
    wxMenu menu;
    if (snapshot_mode_) {
        menu.Append(wxID_REFRESH, "Refresh screenshot");
        menu.Append(wxID_CLOSE, "Done editing\tEsc");
        menu.AppendSeparator();
    }
    menu.Append(ID_PREVIEW_TOGGLE_BTN, state_.disable_preview ? "Preview on" : "Preview off");
    int id = GetPopupMenuSelectionFromUser(menu);
    if (id == wxID_REFRESH) RefreshSnapshot();
    else if (id == wxID_CLOSE) EndSnapshotEditingSession();
    else if (id == ID_PREVIEW_TOGGLE_BTN) {
        // The frame handles this id (wxEVT_BUTTON -> ToggleLivePreview()); a command event goes up to it.
        wxCommandEvent toggle(wxEVT_BUTTON, ID_PREVIEW_TOGGLE_BTN);
        toggle.SetEventObject(this);
        wxPostEvent(this, toggle);
    }
}

void PreviewPanel::OnKeyDown(wxKeyEvent &evt) {
    int key = evt.GetKeyCode();
    if (key == WXK_ESCAPE && snapshot_mode_) {
        EndSnapshotEditingSession();
        return;
    }
    // Arrow keys nudge the selected overlay by 1 native pixel (10 with
    // Shift) - precise placement that's fiddly to do with the mouse on a
    // scaled-down preview.
    bool arrow = key == WXK_LEFT || key == WXK_RIGHT || key == WXK_UP || key == WXK_DOWN;
    OverlayDef *sel_ov = (arrow && selected_overlay_index_ != kNoLayer && drag_overlay_index_ == kNoLayer)
                             ? LayerAt(selected_overlay_index_) : nullptr;
    if (sel_ov) {
        int cw = 0, ch = 0;
        if (GetNativeSize(cw, ch)) {
            int step = evt.ShiftDown() ? 10 : 1;
            OverlayDef &ov = *sel_ov;
            if (ov.locked) return;      // "Lock position and size"
            if (key == WXK_LEFT)  ov.x -= step;
            if (key == WXK_RIGHT) ov.x += step;
            if (key == WXK_UP)    ov.y -= step;
            if (key == WXK_DOWN)  ov.y += step;
            ov.x = std::clamp(ov.x, 0, std::max(0, cw - ov.w));
            ov.y = std::clamp(ov.y, 0, std::max(0, ch - ov.h));
            StoreLayer(selected_overlay_index_);
            ScheduleOverlaySave(); // debounced - a held arrow key repeats ~30x/sec
            Refresh();
            return;
        }
    }
    evt.Skip();
}

void PreviewPanel::OnCaptureLost(wxMouseCaptureLostEvent &) {
    drag_overlay_index_ = kNoLayer;
    press_layer_ = kNoLayer;
    drag_corner_ = Corner::kNone;
    snap_center_x_ = snap_center_y_ = false;
    Refresh();
}

// Preview is off: grab one screenshot and edit overlays on it, right here in
// the preview area. Ends with Esc / right-click > Done editing.
bool PreviewPanel::BeginSnapshotEditing() {
    if (!rec_) return false;
    std::vector<uint8_t> buf;
    int w = 0, h = 0, nw = 0, nh = 0;
    if (!rec_->CaptureSnapshotFrame(buf, w, h, nw, nh, /*first_call=*/true)) {
        rec_->EndSnapshotEditing();
        wxMessageBox("Couldn't capture a screenshot to edit overlays against - try again in a moment.",
                     "HomRec", wxOK | wxICON_WARNING, this);
        return false;
    }
    EnterSnapshotMode(buf, w, h, nw, nh);
    return true;
}

void PreviewPanel::RefreshSnapshot() {
    if (!rec_ || !snapshot_mode_) return;
    std::vector<uint8_t> buf;
    int w = 0, h = 0, nw = 0, nh = 0;
    if (rec_->CaptureSnapshotFrame(buf, w, h, nw, nh, /*first_call=*/false)) {
        UpdateSnapshotFrame(buf, w, h, nw, nh);
    }
}

void PreviewPanel::EndSnapshotEditingSession() {
    if (!snapshot_mode_) return;
    ExitSnapshotMode();
    // Lets the temporary preview pipeline CaptureSnapshotFrame() started go
    // away again if Disable live preview is still on.
    if (rec_) rec_->EndSnapshotEditing();
}

void PreviewPanel::EnterSnapshotMode(const std::vector<uint8_t> &buf, int w, int h,
                                     int native_w, int native_h) {
    snapshot_mode_ = true;
    UpdateSnapshotFrame(buf, w, h, native_w, native_h);
}

void PreviewPanel::UpdateSnapshotFrame(const std::vector<uint8_t> &buf, int w, int h,
                                       int native_w, int native_h) {
    snapshot_buf_ = buf;
    snapshot_w_ = w;
    snapshot_h_ = h;
    snapshot_native_w_ = native_w;
    snapshot_native_h_ = native_h;
    snapshot_dirty_ = true;
    cache_dirty_ = true;
    pv_seq_ = 0; // live frame must be re-fetched when snapshot mode ends
    Refresh();
}

void PreviewPanel::ExitSnapshotMode() {
    if (HasCapture()) ReleaseMouse();
    snapshot_mode_ = false;
    snapshot_buf_.clear();
    snapshot_w_ = snapshot_h_ = 0;
    snapshot_native_w_ = snapshot_native_h_ = 0;
    snapshot_dirty_ = false;
    cache_dirty_ = true;
    pv_seq_ = 0;
    FlushOverlaySave();
    drag_overlay_index_ = kNoLayer;
    selected_overlay_index_ = kNoLayer;
    press_layer_ = kNoLayer;
    drag_corner_ = Corner::kNone;
    SetCursor(wxCursor(wxCURSOR_ARROW));
    Refresh();
}
