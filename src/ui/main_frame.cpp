#include "main_frame_internal.h"

// FromColorref/ColorButton/StatusDot moved to themed_widgets.cpp.

// Raw-Win32 OverlaysDockPanel creates real child HWNDs (list/buttons)
class NativeHostPanel : public wxPanel {
public:
    explicit NativeHostPanel(wxWindow *parent) : wxPanel(parent) {}
    std::function<void(HWND, int)> on_hscroll;
    std::function<void(DRAWITEMSTRUCT *)> on_drawitem;
    std::function<void(int)> on_command;

protected:
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override {
        if (nMsg == WM_HSCROLL && on_hscroll) {
            on_hscroll(reinterpret_cast<HWND>(lParam), LOWORD(wParam));
            return 0;
        }
        if (nMsg == WM_DRAWITEM && on_drawitem) {
            on_drawitem(reinterpret_cast<DRAWITEMSTRUCT *>(lParam));
            return TRUE;
        }
        if (nMsg == WM_COMMAND && on_command && HIWORD(wParam) == BN_CLICKED) {
            on_command(LOWORD(wParam));
            return 0;
        }
        if (nMsg == WM_CTLCOLORSTATIC) {
            return HrWin32Theme::ColorStatic(reinterpret_cast<HDC>(wParam));
        }
        if (nMsg == WM_CTLCOLORLISTBOX) {
            return HrWin32Theme::ColorEdit(reinterpret_cast<HDC>(wParam));
        }
        return wxPanel::MSWWindowProc(nMsg, wParam, lParam);
    }
};

namespace {
std::atomic<HomRecMainFrame *> g_frame{nullptr};

constexpr int kOuterPad   = 15;
constexpr int kLeftPanelW = 240;

wxDEFINE_EVENT(EVT_HOTKEY_START_STOP, wxThreadEvent);
wxDEFINE_EVENT(EVT_HOTKEY_PAUSE, wxThreadEvent);
wxDEFINE_EVENT(EVT_HOTKEY_FULLSCREEN, wxThreadEvent);
wxDEFINE_EVENT(EVT_HOTKEY_SAVE_REPLAY, wxThreadEvent);
wxDEFINE_EVENT(EVT_HOTKEY_CUSTOM, wxThreadEvent);
wxDEFINE_EVENT(EVT_HOM_UPDATES_CHECKED, wxThreadEvent);

void HotkeyStartStopThunk() { if (auto *f = g_frame.load()) wxQueueEvent(f, new wxThreadEvent(EVT_HOTKEY_START_STOP)); }
void HotkeyPauseThunk()     { if (auto *f = g_frame.load()) wxQueueEvent(f, new wxThreadEvent(EVT_HOTKEY_PAUSE)); }
void HotkeyFullscreenThunk(){ if (auto *f = g_frame.load()) wxQueueEvent(f, new wxThreadEvent(EVT_HOTKEY_FULLSCREEN)); }
void HotkeySaveReplayThunk(){ if (auto *f = g_frame.load()) wxQueueEvent(f, new wxThreadEvent(EVT_HOTKEY_SAVE_REPLAY)); }

constexpr int kCustomHotkeyBase = 100;
std::vector<std::string> g_custom_hotkey_actions;

void HotkeyCustomThunk(int id) {
    if (auto *f = g_frame.load()) {
        auto *evt = new wxThreadEvent(EVT_HOTKEY_CUSTOM);
        evt->SetInt(id);
        wxQueueEvent(f, evt);
    }
}

class TrayIcon : public wxTaskBarIcon {
public:
    explicit TrayIcon(HomRecMainFrame *frame) : frame_(frame) {}
    wxMenu *CreatePopupMenu() override {
        auto *menu = new wxMenu();
        menu->Append(ID_TRAY_RESTORE, "Restore");
        menu->Append(ID_TRAY_EXIT, "Exit");
        return menu;
    }
private:
    HomRecMainFrame *frame_;
};
} // namespace

// ---------------------------------------------------------------------------
// HomRecMainFrame
// ---------------------------------------------------------------------------
HomRecMainFrame::HomRecMainFrame()
    : wxFrame(nullptr, wxID_ANY, "HomRec", wxDefaultPosition, wxWindow::FromDIP(wxSize(1300, 750), nullptr)),
      countdown_timer_(this), schedule_timer_(this),
      preview_timer_(this), stats_timer_(this), level_meter_timer_(this), restore_topmost_timer_(this) {
    g_frame = this;
    SetIcon(wxIcon("#1", wxBITMAP_TYPE_ICO_RESOURCE));

    std::wstring hrc_path = HrcConfig::kDefaultSettingsPath;
    bool have_hrc = HrcConfig::Load(state_, hrc_path);
    if (have_hrc && !state_.settings_path.empty()) {
        std::wstring custom_path = WideFromNarrow(state_.settings_path);
        if (custom_path != hrc_path) HrcConfig::Load(state_, custom_path);
    }

    if (!have_hrc) {
        void *settings = hr_settings_create();
        if (hr_settings_load(settings, "homrec_settings.json")) {
            const char *folder = hr_settings_get_output_folder(settings);
            state_.output_folder = (folder && folder[0]) ? folder : "recordings";
            state_.quality = hr_settings_get_quality(settings);
            state_.target_fps = hr_settings_get_fps(settings);
            state_.monitor_id = hr_settings_get_monitor(settings);
            state_.scale_factor = hr_settings_get_resolution_pct(settings) / 100.0;
            state_.resolution_mode = hr_settings_get_resolution_mode(settings) != 0
                                          ? ResolutionMode::Absolute : ResolutionMode::Percent;
            state_.resolution_w = hr_settings_get_resolution_w(settings);
            state_.resolution_h = hr_settings_get_resolution_h(settings);
            state_.preview_quality_pct = hr_settings_get_preview_quality_pct(settings);
            state_.preview_fps = hr_settings_get_preview_fps(settings);
            state_.countdown_enabled = hr_settings_get_flag(settings, "countdown") != 0;
            state_.timestamp_enabled = hr_settings_get_flag(settings, "timestamp") != 0;
            state_.cursor_enabled = hr_settings_get_flag(settings, "cursor") != 0;
            state_.show_summary = hr_settings_get_flag(settings, "show_summary") != 0;
            state_.show_overlays_panel = hr_settings_get_flag(settings, "show_overlays_panel") != 0;
            state_.show_audio_panel = hr_settings_get_flag(settings, "show_audio_panel") != 0;
            state_.show_scenes_panel = hr_settings_get_flag(settings, "show_scenes_panel") != 0;
            state_.disable_preview = hr_settings_get_flag(settings, "disable_preview") != 0;
            state_.minimize_to_tray = hr_settings_get_flag(settings, "minimize_tray") != 0;
            state_.hint_no_overlay = hr_settings_get_flag(settings, "hint_no_overlay") != 0;
            state_.system_logging_enabled = hr_settings_get_flag(settings, "system_logging_enabled") != 0;
            state_.plugin_logging_enabled = hr_settings_get_flag(settings, "plugin_logging_enabled") != 0;
            const char *codec = hr_settings_get_codec(settings);
            if (codec && codec[0]) state_.video_codec = codec;
            const char *theme = hr_settings_get_theme(settings);
            if (theme && theme[0]) state_.current_theme = theme;

            // One-time migration: adopt .hrc as the authoritative format
            // from now on, so this branch isn't taken again next launch
            // (have_hrc will be true above once this file exists).
            HrcConfig::Save(state_, hrc_path);
        } else {
            state_.output_folder = "recordings";
            state_.first_launch = true;

            // First-ever launch (no .hrc, no legacy homrec_settings.json):
            char rec_codec[32] = {};
            if (hr_dx_recommend_codec(rec_codec, sizeof(rec_codec))) {
                state_.video_codec = rec_codec;
                hr::log::info(std::string("First launch: auto-selected hardware encoder \"") +
                            rec_codec + "\" (Settings > Video > Codec to change).");
            }
        }
        hr_settings_destroy(settings);
    }

    HrcConfig::LoadScenes(state_);

    // Apply the Security tab's logging toggles immediately at startup -
    // both loggers default to enabled internally, so this is a no-op
    // unless the user had actually turned one off last session.
    HrPcLog::SetEnabled(state_.system_logging_enabled);
    HrPluginLog::SetEnabled(state_.plugin_logging_enabled);
    HrWgcLog::SetEnabled(state_.wgc_logging_enabled);

    lang_ = LanguageTable::Load(state_.current_language, "Assets\\L");
    theme_ = GetBuiltinTheme(state_.current_theme);

    // Sizes are in DIPs so the window follows the Windows display scaling; clamped to the primary work area.
    {
        const wxRect wa = wxDisplay(0u).GetClientArea();
        wxSize mn = FromDIP(wxSize(state_.window_min_w, state_.window_min_h));
        mn.x = std::min(mn.x, wa.width); mn.y = std::min(mn.y, wa.height);
        SetMinSize(mn);
        SetSize(std::min(GetSize().x, wa.width), std::min(GetSize().y, wa.height));
    }

    BuildMenuBar();

    rec_ = std::make_unique<RecordingController>(state_);
    rec_->Initialize();
    rec_raw_ = rec_.get();
    rec_->EnsurePreview();

    auto *root = new wxPanel(this);
    auto *rootSizer = new wxBoxSizer(wxVERTICAL);

    // 2.4: the Controls, Preview, Audio Mixer and Overlays blocks are wxAUI panes inside
    // dock_host_ instead of cells of a fixed sizer (SetupDocking() below places them).
    dock_host_ = new wxPanel(root);
    BuildLeftPanel(dock_host_, nullptr);
    BuildPreviewPanel(dock_host_, nullptr);

    rootSizer->Add(dock_host_, 1, wxEXPAND | wxALL, kOuterPad);
    BuildBottomBar(root, rootSizer);
    root->SetSizer(rootSizer);

    auto *frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(root, 1, wxEXPAND);
    SetSizer(frameSizer);

    ApplyThemeColours();
    SetupDocking();
    ApplyLanguageText();
    SetStatusState(wxString::FromUTF8(lang_.Get("ready")), theme_.text_secondary);
    // The codec is never changed automatically. Say once at startup when the explicitly chosen hardware
    // encoder does not work here, or when no hardware encoder was found at all, with a link to the docs.
    if (rec_ && !rec_->codec_fallback_note().empty())
        ShowCodecHint(wxString(rec_->codec_fallback_note().c_str()));
    else if (rec_ && rec_->no_hw_encoder_found())
        ShowCodecHint(wxString::FromUTF8("No hardware video encoder found \xE2\x80\x94 recording uses the CPU."));
    hr::log::info("HomRec " HR_APP_VERSION " started");

    SetupTrayIcon();
    SetupHotkeys();

    if (state_.instant_replay_enabled) {
        std::wstring err;
        if (!rec_->EnableInstantReplay(err)) {
            hr::log::error(std::string("Instant Replay: failed to start at launch - ") +
                         std::string(err.begin(), err.end()));
        }
    }

    CheckHomUpdatesAsync();

    HrUpdate::CheckForUpdateAsync([](HrUpdate::UpdateInfo info) {
        hr::log::info(std::string("update check: ok=") + (info.checked_ok ? "1" : "0") + " latest=" + info.latest_version +
                      " current=" HR_APP_VERSION " available=" + (info.available ? "1" : "0"));
        if (!info.checked_ok || !info.available) return;
        if (HomRecMainFrame *frame = g_frame.load()) frame->CallAfter([frame]() { frame->update_available_ = true; });
    });

    plugins_ = std::make_unique<LuaPluginEngine>("plugins");
    plugins_->SetContext(rec_.get(), &theme_);
    plugins_->LoadAll();

    console_ = std::make_unique<ConsoleWindow>(state_, rec_.get(), GetHWND(), plugins_.get());
    console_->EnsureCreated(wxGetInstance());
    console_->RunCfgFile(L"autoexec");

    console_->RunCfgFile(L"config");

    Bind(wxEVT_TIMER, &HomRecMainFrame::OnPreviewTimer, this, preview_timer_.GetId());
    Bind(wxEVT_TIMER, &HomRecMainFrame::OnStatsTimer, this, stats_timer_.GetId());
    Bind(wxEVT_TIMER, &HomRecMainFrame::OnLevelMeterTimer, this, level_meter_timer_.GetId());
    Bind(wxEVT_TIMER, &HomRecMainFrame::OnRestoreTopmostTimer, this, restore_topmost_timer_.GetId());
    Bind(wxEVT_TIMER, &HomRecMainFrame::OnCountdownTimer, this, countdown_timer_.GetId());
    Bind(wxEVT_TIMER, &HomRecMainFrame::OnScheduleTimer, this, schedule_timer_.GetId());
    preview_timer_.Start(1000 / 20);
    stats_timer_.Start(500);
    // schedule_timer_ is started by OnStatsTimer() only while a scheduled start is enabled.
    RestartLevelMeterTimer();
    {
        // Display off (GUID_CONSOLE_DISPLAY_STATE) and session lock/unlock; resolved at run time (Vista+/Win8+ APIs).
        static const GUID kConsoleDisplayState = {0x6fe69556, 0x704a, 0x47a0, {0x8f, 0x24, 0xc2, 0x8d, 0x93, 0x6f, 0xda, 0x47}};
        typedef PVOID (WINAPI *RegPowerFn)(HANDLE, const GUID *, DWORD);
        if (RegPowerFn reg = (RegPowerFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "RegisterPowerSettingNotification"))
            power_notify_ = reg(GetHWND(), &kConsoleDisplayState, 0 /* DEVICE_NOTIFY_WINDOW_HANDLE */);
        if (HMODULE wts = LoadLibraryW(L"wtsapi32.dll")) {
            typedef BOOL (WINAPI *WtsRegFn)(HWND, DWORD);
            if (WtsRegFn reg = (WtsRegFn)GetProcAddress(wts, "WTSRegisterSessionNotification"))
                wts_registered_ = reg(GetHWND(), 0 /* NOTIFY_FOR_THIS_SESSION */) != FALSE;
        }
    }

    Bind(wxEVT_MENU, &HomRecMainFrame::OnMenu, this, ID_FILE_OPEN_RECORDINGS, ID_FILE_SELECT_REGION);
    Bind(wxEVT_MENU, &HomRecMainFrame::OnMenu, this, ID_VIEW_SCENES_PANEL, ID_VIEW_DOCK_LAST);
    // wxAuiManagerEvents are not command events: they do not bubble up to the frame, so bind on the manager.
    aui_.Bind(wxEVT_AUI_PANE_CLOSE, &HomRecMainFrame::OnAuiPaneClose, this);
    Bind(wxEVT_CLOSE_WINDOW, &HomRecMainFrame::OnClose, this);
    Bind(wxEVT_ICONIZE, &HomRecMainFrame::OnIconize, this);
    Bind(wxEVT_ACTIVATE, &HomRecMainFrame::OnActivate, this);
    Bind(wxEVT_SHOW, &HomRecMainFrame::OnShowEvent, this);
    Bind(EVT_HOTKEY_START_STOP, &HomRecMainFrame::OnHotkeyEvent, this);
    Bind(EVT_HOTKEY_PAUSE, &HomRecMainFrame::OnHotkeyEvent, this);
    Bind(EVT_HOTKEY_FULLSCREEN, &HomRecMainFrame::OnHotkeyEvent, this);
    Bind(EVT_HOTKEY_SAVE_REPLAY, &HomRecMainFrame::OnHotkeyEvent, this);
    Bind(EVT_HOTKEY_CUSTOM, &HomRecMainFrame::OnHotkeyEvent, this);
    Bind(EVT_HOM_UPDATES_CHECKED, &HomRecMainFrame::OnHomUpdatesChecked, this);

    if (state_.first_launch) {
        ShowWelcomeDialog(GetHWND(), wxGetInstance(), state_);
    }
}

HomRecMainFrame::~HomRecMainFrame() {
    if (power_notify_) {
        typedef BOOL (WINAPI *UnregPowerFn)(PVOID);
        if (UnregPowerFn un = (UnregPowerFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "UnregisterPowerSettingNotification"))
            un(power_notify_);
        power_notify_ = nullptr;
    }
    if (wts_registered_) {
        typedef BOOL (WINAPI *WtsUnregFn)(HWND);
        if (HMODULE wts = GetModuleHandleW(L"wtsapi32.dll"))
            if (WtsUnregFn un = (WtsUnregFn)GetProcAddress(wts, "WTSUnRegisterSessionNotification")) un(GetHWND());
        wts_registered_ = false;
    }
    dock_ready_ = false;   // nothing may touch the (about to be uninitialised) AUI manager after this
    aui_.UnInit();   // 2.4: must happen before dock_host_ and the panes are destroyed
    if (preview_panel_) preview_panel_->FlushOverlaySave(); // children + state_ still alive here
    if (state_.recording && rec_) rec_->Stop();
    ClearAllHiddenCaptureWindows(state_);
    if (hotkey_handle_) {
        hr_hk_stop(hotkey_handle_);
        hr_hk_destroy(hotkey_handle_);
    }
    if (tray_icon_) {
        tray_icon_->RemoveIcon();
        delete tray_icon_;
    }
    if (g_frame == this) g_frame = nullptr;
}

void HomRecMainFrame::PersistSettings() {
    SaveDockLayoutToState();   // 2.4: panel positions travel with every settings write
    std::wstring target = HrcConfig::ResolveSettingsPath(state_);
    HrcConfig::Save(state_, target);
    if (target != HrcConfig::kDefaultSettingsPath) HrcConfig::Save(state_, HrcConfig::kDefaultSettingsPath);
}

namespace {
wxFont SectionFont() { return wxFont(wxFontInfo(11).FaceName("Segoe UI").Bold()); }
wxFont BodyFont()     { return wxFont(wxFontInfo(11).FaceName("Segoe UI")); }
wxFont MonoFont()     { return wxFont(wxFontInfo(11).FaceName("Consolas")); }
} // namespace

void HomRecMainFrame::BuildLeftPanel(wxWindow *parent, wxSizer *parentSizer) {
    (void)parentSizer;   // 2.4: placed by wxAuiManager (SetupDocking), arranged by LayoutControlsPanel
    left_panel_ = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(kLeftPanelW + 30, 520));

    title_lbl_ = new wxStaticText(left_panel_, wxID_ANY, "HomRec", wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    title_lbl_->SetFont(wxFont(wxFontInfo(22).FaceName("Segoe UI").Bold()));

    version_lbl_ = new wxStaticText(left_panel_, wxID_ANY, "v" HR_APP_VERSION, wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    version_lbl_->SetFont(BodyFont());
    // The big "HomRec" caption and the version under it are no longer shown in the Controls pane (the
    // title bar and the bottom bar already carry both). The widgets are kept, hidden and out of every
    // sizer, so the theming code that still touches them keeps working.
    title_lbl_->Hide();
    version_lbl_->Hide();

    start_color_btn_ = new ColorButton(left_panel_, ID_START_BTN, wxString::FromUTF8(lang_.Get("start")));
    start_color_btn_->SetFont(wxFont(wxFontInfo(11).FaceName("Segoe UI").Bold()));
    start_color_btn_->SetMinSize(wxSize(-1, 48));
    Bind(wxEVT_BUTTON, &HomRecMainFrame::OnStartClicked, this, ID_START_BTN);

    pause_color_btn_ = new ColorButton(left_panel_, ID_PAUSE_BTN, wxString::FromUTF8(lang_.Get("pause")));
    pause_color_btn_->SetFont(wxFont(wxFontInfo(10).FaceName("Segoe UI").Bold()));
    pause_color_btn_->SetMinSize(wxSize(-1, 32));
    pause_color_btn_->Enable2(false);
    Bind(wxEVT_BUTTON, &HomRecMainFrame::OnPauseClicked, this, ID_PAUSE_BTN);

    auto makeSection = [&](const wxString &labelText) {
        auto *lbl = new wxStaticText(left_panel_, wxID_ANY, labelText);
        lbl->SetFont(SectionFont());
        return lbl;
    };
    section_time_lbl_ = makeSection(wxString::FromUTF8(lang_.Get("time")));
    time_lbl_ = new wxStaticText(left_panel_, wxID_ANY, "00:00:00", wxDefaultPosition, wxDefaultSize, wxALIGN_CENTRE_HORIZONTAL);
    time_lbl_->SetFont(wxFont(wxFontInfo(24).FaceName("Consolas").Bold()));

    section_stats_lbl_ = makeSection(wxString::FromUTF8(lang_.Get("stats")));
    fps_lbl_ = new wxStaticText(left_panel_, wxID_ANY, "");
    fps_lbl_->SetFont(MonoFont());
    res_lbl_ = new wxStaticText(left_panel_, wxID_ANY, "");
    res_lbl_->SetFont(MonoFont());

    // The panel re-flows by its own shape (see UpdateControlsOrientation()): stacked when it
    // sits in a left/right dock, in a row when it is docked along the top/bottom.
    left_panel_->Bind(wxEVT_SIZE, [this](wxSizeEvent &evt) {
        evt.Skip();
        UpdateControlsOrientation();
    });
    LayoutControlsPanel(false);
}

// Arranges the Controls pane's widgets for a tall (vertical) or wide (horizontal) pane.
// Widgets are created once in BuildLeftPanel(); only the sizers are rebuilt here, so a
// re-flow costs one Layout() and no allocations of widgets.
void HomRecMainFrame::LayoutControlsPanel(bool horizontal) {
    if (!left_panel_ || !title_lbl_) return;
    controls_horizontal_ = horizontal;
    left_panel_->Freeze();
    left_panel_->SetSizer(nullptr);   // deletes the previous sizer tree; the widgets survive

    title_lbl_->SetFont(wxFont(wxFontInfo(horizontal ? 16 : 22).FaceName("Segoe UI").Bold()));
    time_lbl_->SetFont(wxFont(wxFontInfo(horizontal ? 18 : 24).FaceName("Consolas").Bold()));

    if (!horizontal) {
        auto *sizer = new wxBoxSizer(wxVERTICAL);
        // Start / Pause sit near the top of the pane (they used to hang ~120 px down, "halfway down the menu").
        sizer->Add(start_color_btn_, 0, wxEXPAND | wxTOP, 16);
        sizer->Add(pause_color_btn_, 0, wxEXPAND | wxTOP, 4);
        sizer->Add(section_time_lbl_, 0, wxEXPAND | wxTOP, 15);
        sizer->Add(time_lbl_, 0, wxEXPAND | wxTOP, 8);
        sizer->Add(section_stats_lbl_, 0, wxEXPAND | wxTOP, 15);
        sizer->Add(fps_lbl_, 0, wxEXPAND | wxTOP, 4);
        sizer->Add(res_lbl_, 0, wxEXPAND | wxTOP, 2);
        sizer->AddStretchSpacer(1);
        // Left sidebar's inner 15px padx, matching ui_mixin.py's frame padx=15.
        auto *padded = new wxBoxSizer(wxVERTICAL);
        padded->Add(sizer, 1, wxEXPAND | wxLEFT | wxRIGHT, 15);
        left_panel_->SetSizer(padded);
    } else {
        auto *wrap = new wxWrapSizer(wxHORIZONTAL);
        auto *c2 = new wxBoxSizer(wxVERTICAL);
        c2->Add(start_color_btn_, 0, wxEXPAND);
        c2->Add(pause_color_btn_, 0, wxEXPAND | wxTOP, 4);
        c2->SetMinSize(wxSize(170, -1));
        auto *c4 = new wxBoxSizer(wxVERTICAL);
        c4->Add(section_time_lbl_, 0, wxEXPAND);
        c4->Add(time_lbl_, 0, wxEXPAND | wxTOP, 4);
        c4->SetMinSize(wxSize(130, -1));
        auto *c5 = new wxBoxSizer(wxVERTICAL);
        c5->Add(section_stats_lbl_, 0, wxEXPAND);
        c5->Add(fps_lbl_, 0, wxEXPAND | wxTOP, 3);
        c5->Add(res_lbl_, 0, wxEXPAND | wxTOP, 2);
        c5->SetMinSize(wxSize(150, -1));
        wrap->Add(c2, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 28);
        wrap->Add(c4, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 28);
        wrap->Add(c5, 0, wxALIGN_CENTRE_VERTICAL);
        auto *padded = new wxBoxSizer(wxVERTICAL);
        padded->Add(wrap, 1, wxEXPAND | wxALL, 10);
        left_panel_->SetSizer(padded);
    }
    left_panel_->Layout();
    left_panel_->Thaw();
}

void HomRecMainFrame::UpdateControlsOrientation() {
    if (!left_panel_ || !dock_ready_ || controls_reflow_pending_) return;
    const wxSize sz = left_panel_->GetClientSize();
    if (sz.x < 40 || sz.y < 40) return;
    // Hysteresis: a pane has to be clearly wide (or clearly tall) to flip, so the re-flow
    // itself can never make the pane oscillate between the two arrangements.
    const bool want = controls_horizontal_ ? !(sz.x < 400 || sz.x <= sz.y * 1.05)
                                           : (sz.x >= 460 && sz.x > sz.y * 1.35);
    if (want == controls_horizontal_) return;
    controls_reflow_pending_ = true;
    CallAfter([this, want]() {
        controls_reflow_pending_ = false;
        if (!left_panel_ || !dock_ready_) return;
        LayoutControlsPanel(want);
        wxAuiPaneInfo &p = aui_.GetPane("controls");
        if (p.IsOk()) {
            if (want) p.BestSize(wxSize(left_panel_->GetClientSize().x, 118)).MinSize(wxSize(200, 96));
            else      p.BestSize(wxSize(kLeftPanelW + 30, 520)).MinSize(wxSize(kLeftPanelW, 340));
            aui_.Update();
        }
    });
}

void HomRecMainFrame::BuildPreviewPanel(wxWindow *parent, wxSizer *parentSizer) {
    (void)parentSizer;   // 2.4: all four blocks are wxAUI panes (see SetupDocking())

    preview_container_ = new wxPanel(parent);
    auto *pcSizer = new wxBoxSizer(wxVERTICAL);

    preview_header_ = new wxPanel(preview_container_, wxID_ANY, wxDefaultPosition, wxSize(-1, 30));
    auto *headerSizer = new wxBoxSizer(wxHORIZONTAL);
    preview_title_lbl_ = new wxStaticText(preview_header_, wxID_ANY, wxString::FromUTF8("\u25CF ") + wxString::FromUTF8(lang_.Get("live_preview")));
    preview_title_lbl_->SetFont(wxFont(wxFontInfo(9).FaceName("Segoe UI").Bold()));
    headerSizer->Add(preview_title_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, 10);
    headerSizer->AddStretchSpacer(1);
    // On/off switch of the live preview: right-click on the preview (PreviewPanel::OnRightUp posts
    // ID_PREVIEW_TOGGLE_BTN). The choice is still stored in the config as disable_preview.
    Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { ToggleLivePreview(); }, ID_PREVIEW_TOGGLE_BTN);
    // FPS readout.
    preview_fps_lbl_ = new wxStaticText(preview_header_, wxID_ANY,
                                        wxString::FromUTF8(lang_.Get("fps")) + wxString::FromUTF8(" \u2014"),
                                        wxDefaultPosition, wxDefaultSize,
                                        wxST_NO_AUTORESIZE | wxALIGN_RIGHT);
    preview_fps_lbl_->SetFont(wxFont(wxFontInfo(8).FaceName("Segoe UI")));
    {
        const wxSize ext = preview_fps_lbl_->GetTextExtent(wxString::FromUTF8(lang_.Get("fps")) + " 000.0");
        preview_fps_lbl_->SetMinSize(wxSize(ext.x + 16, -1));
    }
    headerSizer->Add(preview_fps_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 10);
    preview_header_->SetSizer(headerSizer);
    pcSizer->Add(preview_header_, 0, wxEXPAND);

    preview_panel_ = new PreviewPanel(preview_container_, rec_raw_, state_);
    // a right-click on a layer in the Preview opens the menu of the Layers panel's right-click; moving the main layer
    // there changes the settings, not the scene file.
    preview_panel_->on_layer_menu = [this](int layer, const wxPoint &pt) {
        if (overlays_panel_) overlays_panel_->ShowLayerMenuAt(layer, POINT{ (LONG)pt.x, (LONG)pt.y });
    };
    preview_panel_->on_desktop_changed = [this]() { PersistSettings(); };
    pcSizer->Add(preview_panel_, 1, wxEXPAND | wxALL, 8);
    preview_container_->SetSizer(pcSizer);

    // Audio Mixer (2.4 rebuild - audio_panel.h). It has no title row / close button of its own
    // any more: the dock pane's caption provides both (OnAuiPaneClose keeps state_ in sync).
    audio_panel_ = std::make_unique<AudioPanel>(parent, state_, *rec_);
    audio_panel_->on_changed = [this]() { PersistSettings(); };
    audio_panel_->on_mic_device_changed = [this]() {
        PersistSettings();
        if (!state_.recording && rec_raw_) rec_raw_->RefreshPreviewSettings();   // re-opens the capture device
    };

    // Overlays dock - still raw Win32 inside a host panel; the host forwards its size to
    // OverlaysDockPanel::Resize() so the list/buttons follow the pane when it is resized.
    overlays_host_ = new NativeHostPanel(parent);
    overlays_host_->SetMinSize(wxSize(170, 120));
    overlays_panel_ = std::make_unique<OverlaysDockPanel>(state_);
    overlays_panel_->Create((HWND)overlays_host_->GetHandle(), wxGetInstance(), 0, 0, 220, 500);
    // One coalesced repaint request: AUI re-parents the host when the pane is floated/docked and
    // its raw Win32 children then stay blank until invalidated - but a window-edge drag fires
    // dozens of size events, and repainting for each of them would just burn CPU.
    auto repaint_pending = std::make_shared<bool>(false);
    auto request_repaint = [this, repaint_pending]() {
        if (*repaint_pending) return;
        *repaint_pending = true;
        overlays_host_->CallAfter([this, repaint_pending]() {
            *repaint_pending = false;
            if (overlays_panel_) overlays_panel_->ForceRepaint();
        });
    };
    overlays_host_->Bind(wxEVT_SIZE, [this, request_repaint](wxSizeEvent &evt) {
        evt.Skip();
        if (overlays_panel_ && overlays_host_) {
            const wxSize cs = overlays_host_->GetClientSize();
            overlays_panel_->Resize(cs.x, cs.y);
            request_repaint();
        }
    });
    overlays_host_->Bind(wxEVT_SHOW, [request_repaint](wxShowEvent &evt) {
        evt.Skip();
        if (evt.IsShown()) request_repaint();
    });
    overlays_host_->on_drawitem = [this](DRAWITEMSTRUCT *dis) {
        if (overlays_panel_) overlays_panel_->HandleDrawItem(dis, state_.current_theme != "light");
    };
    overlays_host_->on_command = [this](int id) {
        if (!overlays_panel_) return;
        overlays_panel_->OnCommand(id);
        if (id == ID_OVDOCK_CLOSE) {
            // OverlaysDockPanel::OnCommand() already cleared the flag and hid its own children;
            // collapse the dock pane too and keep the View menu check in sync.
            SetPaneShown("overlays", false, false);
        }
    };
    // "Edit Overlay..." (row context menu, see overlays_dock_panel.h) - opens the merged
    // position + settings + preview window for that one overlay (overlay_editor_dialog.h).
    overlays_panel_->on_edit_overlay = [this](size_t idx) {
        if (!rec_raw_ || !overlays_panel_ || idx >= state_.overlays.size()) return;
        // 8th pass: window / region layers have their own settings window (what is shown + how it is found)
        if (state_.overlays[idx].type == "window" || state_.overlays[idx].type == "region") {
            OverlayDef &ov = state_.overlays[idx];
            if (ShowLayerSourceDialog(this, state_, ov, theme_, lang_)) {
                // A re-aimed window layer must be looked up again at once, not after the 1 s retry wait.
                rec_raw_->ForgetLayerResolve(ov.id);
                PersistSettings();
            }
            overlays_panel_->Refresh();
            return;
        }
        if (ShowOverlayEditorDialog(this, state_, idx, rec_raw_, theme_)) {
            overlays_panel_->Refresh();
        }
    };
    // The Preview remembers its clicked layer by list position, which an add / delete / reorder shifts - and its frame
    // is only drawn around that layer now - so it forgets it.
    overlays_panel_->on_overlay_added = [this]() {
        if (preview_panel_) preview_panel_->ClearOverlaySelection();
        if (plugins_) plugins_->EmitHook("on_overlay_added");
    };
    overlays_panel_->on_overlay_removed = [this]() {
        if (preview_panel_) preview_panel_->ClearOverlaySelection();
        if (plugins_) plugins_->EmitHook("on_overlay_removed");
    };
    overlays_panel_->on_overlay_order_changed = [this]() { if (preview_panel_) preview_panel_->ClearOverlaySelection(); };
    // 7th pass: the panel is "Layers" - first row = capture source (see overlays_dock_panel.h).
    overlays_panel_->tr = [this](const char *key) { return lang_.Get(key); };
    overlays_panel_->get_canvas_size = [this](int &w, int &h) {
        return rec_raw_ && rec_raw_->GetPreviewNativeSize(w, h) && w > 0 && h > 0;
    };
    overlays_panel_->get_source_mode = [this]() { return rec_raw_ ? rec_raw_->WindowSourceMode() : 0; };
    overlays_panel_->on_edit_source = [this]() { OpenCaptureSourceDialog(); };
    overlays_panel_->on_source_action = [this](int action) { RunSourceAction(action); };
    overlays_panel_->Refresh();    // re-read the row texts now that the language table is wired in
    overlays_panel_->SetVisible(state_.show_overlays_panel);

    BuildScenesPanel(parent);
}

void HomRecMainFrame::BuildScenesPanel(wxWindow *parent) {
    scenes_panel_ = new ScenesPanel(parent, state_);
    scenes_panel_->tr = [this](const char *key) { return lang_.Get(key); };
    scenes_panel_->on_switch    = [this](const std::string &id) { SwitchToScene(id); };
    scenes_panel_->on_new       = [this]() { SceneNew(); };
    scenes_panel_->on_duplicate = [this](const std::string &id) { SceneDuplicate(id); };
    scenes_panel_->on_rename    = [this](const std::string &id) { SceneRename(id); };
    scenes_panel_->on_delete    = [this](const std::string &id) { SceneDelete(id); };
    scenes_panel_->on_move      = [this](const std::string &id, int delta) { SceneMove(id, delta); };
    scenes_panel_->Reload();
}

void HomRecMainFrame::BuildBottomBar(wxWindow *parent, wxSizer *parentSizer) {
    bottom_bar_ = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, 32));
    auto *sizer = new wxBoxSizer(wxHORIZONTAL);

    // Same dot and text as the STATUS row that used to sit in the Controls pane (that row is gone):
    // SetStatusState() drives both, so this bar always shows exactly what that row showed.
    bottom_dot_ = new StatusDot(bottom_bar_, FromColorref(theme_.text_secondary), 14);
    sizer->Add(bottom_dot_, 0, wxALIGN_CENTRE_VERTICAL | wxLEFT, kOuterPad);

    file_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, wxString::FromUTF8(lang_.Get("ready")));
    file_lbl_->SetFont(BodyFont());
    sizer->Add(file_lbl_, 1, wxALIGN_CENTRE_VERTICAL | wxLEFT, 8);

    codec_help_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, "How to choose a codec");
    wxFont link_font = BodyFont();
    link_font.SetUnderlined(true);
    codec_help_lbl_->SetFont(link_font);
    codec_help_lbl_->SetCursor(wxCursor(wxCURSOR_HAND));
    codec_help_lbl_->Bind(wxEVT_LEFT_DOWN, [](wxMouseEvent &) {
        wxLaunchDefaultBrowser("https://github.com/homaaio/HomRec/blob/main/docs/hr/codecs.md");
    });
    codec_help_lbl_->Hide();
    sizer->Add(codec_help_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 10);

    // Empty (and therefore invisible - wxStaticText with no text takes no visible space) until
    // CheckHomUpdatesAsync() finds something to report.
    plugin_updates_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, wxEmptyString);
    plugin_updates_lbl_->SetFont(wxFont(wxFontInfo(9).FaceName("Segoe UI").Bold()));
    plugin_updates_lbl_->SetCursor(wxCursor(wxCURSOR_HAND));
    plugin_updates_lbl_->Bind(wxEVT_LEFT_DOWN, &HomRecMainFrame::OnPluginUpdatesClick, this);
    sizer->Add(plugin_updates_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 10);

    update_btn_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, "Update");
    update_btn_lbl_->SetFont(wxFont(wxFontInfo(9).FaceName("Segoe UI").Bold()));
    update_btn_lbl_->SetCursor(wxCursor(wxCURSOR_HAND));
    update_btn_lbl_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &) { OnCheckForUpdates(); });
    update_btn_lbl_->Hide();   // shown once the startup update check finds a newer version
    sizer->Add(update_btn_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 10);

    made_by_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, wxString::FromUTF8(lang_.Get("made_by")));
    made_by_lbl_->SetFont(wxFont(wxFontInfo(9).FaceName("Segoe UI").Bold()));
    sizer->Add(made_by_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, 10);

    version_bar_lbl_ = new wxStaticText(bottom_bar_, wxID_ANY, "v" HR_APP_VERSION);
    version_bar_lbl_->SetFont(wxFont(wxFontInfo(8).FaceName("Segoe UI")));
    sizer->Add(version_bar_lbl_, 0, wxALIGN_CENTRE_VERTICAL | wxRIGHT, kOuterPad);

    bottom_bar_->SetSizer(sizer);
    parentSizer->Add(bottom_bar_, 0, wxEXPAND);
}

void HomRecMainFrame::ApplyThemeColours() {
    wxColour bg = FromColorref(theme_.bg);
    wxColour surface = FromColorref(theme_.surface);
    wxColour surfaceLight = FromColorref(theme_.surface_light);
    wxColour previewBg = FromColorref(theme_.preview_bg);
    wxColour text = FromColorref(theme_.text);
    wxColour textSecondary = FromColorref(theme_.text_secondary);
    wxColour accent = FromColorref(theme_.accent);

    SetBackgroundColour(bg);
    if (left_panel_) left_panel_->SetBackgroundColour(surface);
    if (preview_container_) preview_container_->SetBackgroundColour(surfaceLight);
    if (preview_header_) preview_header_->SetBackgroundColour(surfaceLight);
    if (preview_panel_) preview_panel_->SetBackgroundColour(previewBg);
    if (bottom_bar_) bottom_bar_->SetBackgroundColour(surface);

    if (title_lbl_) { title_lbl_->SetForegroundColour(accent); title_lbl_->SetBackgroundColour(surface); }
    if (version_lbl_) { version_lbl_->SetForegroundColour(textSecondary); version_lbl_->SetBackgroundColour(surface); }
    if (time_lbl_) { time_lbl_->SetForegroundColour(accent); time_lbl_->SetBackgroundColour(surface); }
    if (fps_lbl_) { fps_lbl_->SetForegroundColour(text); fps_lbl_->SetBackgroundColour(surface); }
    if (res_lbl_) { res_lbl_->SetForegroundColour(text); res_lbl_->SetBackgroundColour(surface); }
    if (preview_title_lbl_) { preview_title_lbl_->SetForegroundColour(accent); preview_title_lbl_->SetBackgroundColour(surfaceLight); }
    if (preview_fps_lbl_) { preview_fps_lbl_->SetForegroundColour(textSecondary); preview_fps_lbl_->SetBackgroundColour(surfaceLight); }
    if (file_lbl_) { file_lbl_->SetForegroundColour(text); file_lbl_->SetBackgroundColour(surface); }
    if (codec_help_lbl_) { codec_help_lbl_->SetForegroundColour(accent); codec_help_lbl_->SetBackgroundColour(surface); }
    if (update_btn_lbl_) { update_btn_lbl_->SetForegroundColour(accent); update_btn_lbl_->SetBackgroundColour(surface); }
    if (made_by_lbl_) { made_by_lbl_->SetForegroundColour(textSecondary); made_by_lbl_->SetBackgroundColour(surface); }
    if (version_bar_lbl_) { version_bar_lbl_->SetForegroundColour(textSecondary); version_bar_lbl_->SetBackgroundColour(surface); }

    if (left_panel_) {
        for (wxWindow *child : left_panel_->GetChildren()) {
            if (auto *st = dynamic_cast<wxStaticText *>(child)) {
                if (st != title_lbl_ && st != version_lbl_ &&
                    st != time_lbl_ && st != fps_lbl_ && st != res_lbl_) {
                    st->SetForegroundColour(accent);
                    st->SetBackgroundColour(surface);
                }
            }
        }
    }

    if (start_color_btn_) start_color_btn_->SetColours(FromColorref(theme_.success), FromColorref(theme_.bg));
    UpdatePreviewToggleButton();
    if (pause_color_btn_) pause_color_btn_->SetColours(FromColorref(theme_.warning), FromColorref(theme_.bg));
    if (audio_panel_) audio_panel_->ApplyTheme(theme_);
    if (scenes_panel_) scenes_panel_->ApplyTheme(theme_, state_.current_theme != "light");
    if (dock_host_) dock_host_->SetBackgroundColour(bg);
    if (dock_ready_) ApplyDockArtColours();

    Refresh(true);
}

// ===========================================================================
// 2.4 - dockable panels (wxAUI)
// ===========================================================================
namespace {
// The AUI perspective string contains '|', ';', '=' and user-language captions. The .hrc
// format is one "key=value" per line, so it is stored hex-encoded.
std::string HexEncodeUtf8(const wxString &w) {
    const wxScopedCharBuffer u = w.utf8_str();
    static const char *d = "0123456789abcdef";
    std::string out;
    out.reserve(u.length() * 2);
    for (size_t i = 0; i < u.length(); ++i) {
        unsigned char c = (unsigned char)u.data()[i];
        out += d[c >> 4];
        out += d[c & 15];
    }
    return out;
}
wxString HexDecodeUtf8(const std::string &h) {
    if (h.empty() || (h.size() & 1)) return wxString();
    std::string raw;
    raw.reserve(h.size() / 2);
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < h.size(); i += 2) {
        int a = val(h[i]), b = val(h[i + 1]);
        if (a < 0 || b < 0) return wxString();
        raw += (char)((a << 4) | b);
    }
    return wxString::FromUTF8(raw.data(), raw.size());
}
} // namespace

void HomRecMainFrame::ApplyDockArtColours() {
    wxAuiDockArt *art = aui_.GetArtProvider();
    if (!art) return;
    const wxColour bg = FromColorref(theme_.bg);
    const wxColour surface = FromColorref(theme_.surface);
    const wxColour surfaceLight = FromColorref(theme_.surface_light);
    const wxColour accent = FromColorref(theme_.accent);
    const wxColour text = FromColorref(theme_.text);
    art->SetColour(wxAUI_DOCKART_BACKGROUND_COLOUR, bg);
    art->SetColour(wxAUI_DOCKART_SASH_COLOUR, bg);
    art->SetColour(wxAUI_DOCKART_BORDER_COLOUR, surfaceLight);
    art->SetColour(wxAUI_DOCKART_GRIPPER_COLOUR, surfaceLight);
    art->SetColour(wxAUI_DOCKART_ACTIVE_CAPTION_COLOUR, surfaceLight);
    art->SetColour(wxAUI_DOCKART_ACTIVE_CAPTION_GRADIENT_COLOUR, surfaceLight);
    art->SetColour(wxAUI_DOCKART_INACTIVE_CAPTION_COLOUR, surface);
    art->SetColour(wxAUI_DOCKART_INACTIVE_CAPTION_GRADIENT_COLOUR, surface);
    art->SetColour(wxAUI_DOCKART_ACTIVE_CAPTION_TEXT_COLOUR, accent);
    art->SetColour(wxAUI_DOCKART_INACTIVE_CAPTION_TEXT_COLOUR, text);
    art->SetMetric(wxAUI_DOCKART_GRADIENT_TYPE, wxAUI_GRADIENT_NONE);
    art->SetMetric(wxAUI_DOCKART_SASH_SIZE, 6);
    art->SetMetric(wxAUI_DOCKART_CAPTION_SIZE, 22);
    art->SetMetric(wxAUI_DOCKART_PANE_BORDER_SIZE, 1);
    aui_.Update();
}

void HomRecMainFrame::SetupDocking() {
    aui_.SetManagedWindow(dock_host_);
    // Transparent-window hint + no live-resize: dragging a panel or a sash only shows an outline
    // and relayouts ONCE on release, so the 20 fps preview isn't re-scaled every mouse move.
    aui_.SetFlags(wxAUI_MGR_ALLOW_FLOATING | wxAUI_MGR_TRANSPARENT_HINT | wxAUI_MGR_NO_VENETIAN_BLINDS_FADE);

    aui_.AddPane(preview_container_, wxAuiPaneInfo().Name("preview").CenterPane().PaneBorder(false)
                                         .MinSize(wxSize(240, 160)));

    aui_.AddPane(left_panel_, wxAuiPaneInfo().Name("controls").Caption("HomRec")
                     .Left().Layer(1).Position(0)
                     .BestSize(wxSize(kLeftPanelW + 30, 520)).MinSize(wxSize(kLeftPanelW, 340))
                     .FloatingSize(wxSize(kLeftPanelW + 50, 580))
                     .Resizable(true).CloseButton(false).MaximizeButton(false).PinButton(false));

    aui_.AddPane(audio_panel_.get(), wxAuiPaneInfo().Name("audio")
                     .Caption(wxString::FromUTF8(lang_.Get("audio_mixer")))
                     .Bottom().Layer(0).Position(0)
                     .BestSize(wxSize(520, 220)).MinSize(wxSize(190, 120))
                     .FloatingSize(wxSize(400, 360))
                     .CloseButton(true).MaximizeButton(false).PinButton(false));

    aui_.AddPane(overlays_host_, wxAuiPaneInfo().Name("overlays")
                     .Caption(wxString::FromUTF8(lang_.Get("layers_panel")))
                     .Right().Layer(1).Position(0)
                     .BestSize(wxSize(250, 500)).MinSize(wxSize(170, 120))
                     .FloatingSize(wxSize(280, 460))
                     .CloseButton(true).MaximizeButton(false).PinButton(false));

    aui_.AddPane(scenes_panel_, wxAuiPaneInfo().Name("scenes")
                     .Caption(wxString::FromUTF8(lang_.Get("scenes_panel")))
                     .Right().Layer(1).Position(1)
                     .BestSize(wxSize(250, 170)).MinSize(wxSize(170, 90))
                     .FloatingSize(wxSize(260, 260))
                     .CloseButton(true).MaximizeButton(false).PinButton(false));

    ApplyDockArtColours();
    default_perspective_ = aui_.SavePerspective();   // the factory layout, "Reset layout" returns here

    if (!state_.ui_layout.empty()) {
        const wxString persp = HexDecodeUtf8(state_.ui_layout);
        if (persp.empty() || !aui_.LoadPerspective(persp, false)) {
            hr::log::warn("Saved panel layout couldn't be restored - using the default layout.");
            aui_.LoadPerspective(default_perspective_, false);
        }
    }

    // The flags in state_ (View menu / the panes' own close buttons) are authoritative for
    // visibility; the preview is always there.
    aui_.GetPane("preview").Show(true);
    aui_.GetPane("controls").Show(true);
    aui_.GetPane("audio").Show(state_.show_audio_panel);
    aui_.GetPane("overlays").Show(state_.show_overlays_panel);
    aui_.GetPane("scenes").Show(state_.show_scenes_panel);

    // A layout saved on another monitor setup could leave a floating panel off-screen.
    const int n_displays = (int)wxDisplay::GetCount();
    for (size_t i = 0; i < aui_.GetAllPanes().GetCount(); ++i) {
        wxAuiPaneInfo &p = aui_.GetAllPanes().Item(i);
        if (!p.IsFloating()) continue;
        bool visible = false;
        for (int d = 0; d < n_displays && !visible; ++d)
            visible = wxDisplay(d).GetClientArea().Contains(p.floating_pos + wxPoint(40, 12));
        if (!visible) p.FloatingPosition(GetScreenPosition() + wxPoint(70 + (int)i * 30, 130));
    }

    ui_lock_applied_ = !state_.ui_locked;   // force ApplyUiLock() to apply (it also calls Update())
    dock_ready_ = true;
    ApplyUiLock();
    controls_horizontal_ = false;           // re-evaluated on the first real size event
    if (left_panel_) UpdateControlsOrientation();
}

// The "controls" pane has CloseButton(false), but when it is floating wx creates a native frame
// whose close box stays visible (and OnAuiPaneClose vetoes it). Dropping WS_SYSMENU removes it.
static void StripControlsFloatCloseBox(wxAuiManager &aui) {
    wxAuiPaneInfo &p = aui.GetPane("controls");
    if (!p.IsOk() || !p.IsFloating() || !p.frame) return;
    HWND h = (HWND)p.frame->GetHWND();
    if (!h) return;
    const LONG_PTR st = GetWindowLongPtr(h, GWL_STYLE);
    if (!(st & WS_SYSMENU)) return;
    SetWindowLongPtr(h, GWL_STYLE, st & ~(LONG_PTR)WS_SYSMENU);
    SetWindowPos(h, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void HomRecMainFrame::ApplyUiLock() {
    if (!dock_ready_) return;
    const bool lock = state_.ui_locked;
    ui_lock_applied_ = lock;
    wxAuiPaneInfoArray &panes = aui_.GetAllPanes();
    for (size_t i = 0; i < panes.GetCount(); ++i) {
        wxAuiPaneInfo &p = panes.Item(i);
        if (p.name == "preview") continue;
        const bool is_controls = (p.name == "controls");
        p.Movable(!lock).Floatable(!lock).Dockable(!lock);
        p.CloseButton(!lock && !is_controls);
        p.Resizable(!lock);
        p.Gripper(false);
    }
    aui_.Update();
    StripControlsFloatCloseBox(aui_);
}

void HomRecMainFrame::SaveDockLayoutToState() {
    if (!dock_ready_) return;
    state_.ui_layout = HexEncodeUtf8(aui_.SavePerspective());
}

void HomRecMainFrame::SetPaneShown(const char *name, bool show, bool persist) {
    if (!dock_ready_) return;
    wxAuiPaneInfo &p = aui_.GetPane(name);
    if (!p.IsOk()) return;
    const std::string n = name;
    if (n == "overlays") {
        state_.show_overlays_panel = show;
        if (overlays_panel_) overlays_panel_->SetVisible(show);
    } else if (n == "audio") {
        state_.show_audio_panel = show;
    } else if (n == "scenes") {
        state_.show_scenes_panel = show;
    }
    p.Show(show);
    aui_.Update();
    if (auto *mb = GetMenuBar()) {
        if (n == "overlays") mb->Check(ID_VIEW_OVERLAYS_PANEL, show);
        else if (n == "audio") mb->Check(ID_VIEW_AUDIO_PANEL, show);
        else if (n == "scenes") mb->Check(ID_VIEW_SCENES_PANEL, show);
    }
    if (persist) PersistSettings();
}

void HomRecMainFrame::OnAuiPaneClose(wxAuiManagerEvent &evt) {
    wxAuiPaneInfo *p = evt.GetPane();
    if (!p) return;
    if (state_.ui_locked || p->name == "controls" || p->name == "preview") {
        evt.Veto();
        return;
    }
    if (p->name == "overlays") {
        state_.show_overlays_panel = false;
        if (auto *mb = GetMenuBar()) mb->Check(ID_VIEW_OVERLAYS_PANEL, false);
    } else if (p->name == "audio") {
        state_.show_audio_panel = false;
        if (auto *mb = GetMenuBar()) mb->Check(ID_VIEW_AUDIO_PANEL, false);
    } else if (p->name == "scenes") {
        state_.show_scenes_panel = false;
        if (auto *mb = GetMenuBar()) mb->Check(ID_VIEW_SCENES_PANEL, false);
    }
    // The pane itself is hidden by the manager right after this handler returns; defer the
    // write so SavePerspective() sees the final (hidden) state.
    CallAfter([this]() { PersistSettings(); });
}

void HomRecMainFrame::DockPaneTo(const char *name, DockSlot slot) {
    if (!dock_ready_) return;
    if (state_.ui_locked) {
        wxMessageBox("The panel layout is locked. Unlock it first (View > Lock layout).", "HomRec",
                     wxOK | wxICON_INFORMATION, this);
        return;
    }
    wxAuiPaneInfo &p = aui_.GetPane(name);
    if (!p.IsOk()) return;
    const std::string n = name;
    if (n == "audio" && !state_.show_audio_panel) SetPaneShown("audio", true, false);
    if (n == "overlays" && !state_.show_overlays_panel) SetPaneShown("overlays", true, false);
    if (n == "scenes" && !state_.show_scenes_panel) SetPaneShown("scenes", true, false);

    p.Show(true);
    switch (slot) {
        case kDockLeft:   p.Dock().Left().Layer(1).Row(0).Position(n == "controls" ? 0 : 1); break;
        case kDockRight:  p.Dock().Right().Layer(1).Row(0).Position(n == "overlays" ? 0 : 1); break;
        case kDockTop:    p.Dock().Top().Layer(1).Row(0).Position(0); break;
        case kDockBottom: p.Dock().Bottom().Layer(0).Row(0).Position(n == "audio" ? 0 : 1); break;
        case kDockFloat:
            p.Float();
            p.FloatingPosition(GetScreenPosition() + wxPoint(90, 140));
            break;
    }
    aui_.Update();
    controls_reflow_pending_ = false;
    PersistSettings();
}

void HomRecMainFrame::ResetDockLayout() {
    if (!dock_ready_) return;
    if (state_.ui_locked) {
        wxMessageBox("The panel layout is locked. Unlock it first (View > Lock layout).", "HomRec",
                     wxOK | wxICON_INFORMATION, this);
        return;
    }
    aui_.LoadPerspective(default_perspective_, false);
    aui_.GetPane("preview").Show(true);
    aui_.GetPane("controls").Show(true);
    aui_.GetPane("audio").Show(state_.show_audio_panel);
    aui_.GetPane("overlays").Show(state_.show_overlays_panel);
    aui_.GetPane("scenes").Show(state_.show_scenes_panel);
    ApplyUiLock();   // re-applies pane flags + Update()
    PersistSettings();
}

void HomRecMainFrame::ApplyLanguageText() {
    std::string title = lang_.Get("app_title");
    if (title.empty()) title = std::string("HomRec v") + HR_APP_VERSION;
    SetTitle(wxString::FromUTF8(title));

    BuildMenuBar();

    if (dock_ready_) {
        // Pane captions (the perspective restored at startup carries the old language's text).
        aui_.GetPane("controls").Caption("HomRec");
        aui_.GetPane("audio").Caption(wxString::FromUTF8(lang_.Get("audio_mixer")));
        aui_.GetPane("overlays").Caption(wxString::FromUTF8(lang_.Get("layers_panel")));
        if (overlays_panel_) overlays_panel_->Refresh();     // row texts (language) - keeps selection and scroll
        aui_.GetPane("scenes").Caption(wxString::FromUTF8(lang_.Get("scenes_panel")));
        if (scenes_panel_) scenes_panel_->Reload();          // tooltips (language)
        aui_.Update();
    }

    if (section_time_lbl_) section_time_lbl_->SetLabel(wxString::FromUTF8(lang_.Get("time")));
    if (section_stats_lbl_) section_stats_lbl_->SetLabel(wxString::FromUTF8(lang_.Get("stats")));

    if (preview_title_lbl_) {
        preview_title_lbl_->SetLabel(wxString::FromUTF8("\u25CF ") + wxString::FromUTF8(lang_.Get("live_preview")));
    }
    if (made_by_lbl_) made_by_lbl_->SetLabel(wxString::FromUTF8(lang_.Get("made_by")));

    if (state_.recording) {
        if (start_color_btn_) start_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("stop")));
        if (state_.paused) {
            if (pause_color_btn_) pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("resume")));
            SetStatusState(wxString::FromUTF8(lang_.Get("paused")), theme_.warning);
        } else {
            if (pause_color_btn_) pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("pause")));
            SetStatusState(wxString::FromUTF8(lang_.Get("recording")), theme_.success);
        }
    } else {
        if (start_color_btn_) start_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("start")));
        if (pause_color_btn_) pause_color_btn_->SetLabelText2(wxString::FromUTF8(lang_.Get("pause")));
        SetStatusState(wxString::FromUTF8(lang_.Get("ready")), theme_.text_secondary);
    }

    // Translated strings vary a lot in length ("STATISTICS" vs "STATS" vs
    // a CJK equivalent), so re-layout rather than leaving controls sized
    // for whatever the previous language's text happened to need.
    if (left_panel_) left_panel_->Layout();
    Layout();
}

void HomRecMainFrame::SetupTrayIcon() {
    tray_icon_ = new TrayIcon(this);
    // "#2" = icons/tray.ico (resource.rc) - a separate, smaller asset from "#1"/main.ico used
    // for the window/taskbar icon.
    tray_icon_->SetIcon(wxIcon("#2", wxBITMAP_TYPE_ICO_RESOURCE), "HomRec");
    tray_icon_->Bind(wxEVT_TASKBAR_LEFT_DCLICK, [this](wxTaskBarIconEvent &) {
        RestoreFromTray();
    });
    tray_icon_->Bind(wxEVT_MENU, [this](wxCommandEvent &) { RestoreFromTray(); }, ID_TRAY_RESTORE);
    tray_icon_->Bind(wxEVT_MENU, [this](wxCommandEvent &) { Close(true); }, ID_TRAY_EXIT);
}

void HomRecMainFrame::RestoreFromTray() {
    if (IsIconized()) Iconize(false);
    Show(true);
    Raise();
    Layout();
}

void HomRecMainFrame::SetupHotkeys() {
    hotkey_handle_ = hr_hk_create();
    hr_hk_set_callbacks(hotkey_handle_, &HotkeyStartStopThunk, &HotkeyPauseThunk, &HotkeyFullscreenThunk, &HotkeySaveReplayThunk);
    hr_hk_set_custom_callback(hotkey_handle_, &HotkeyCustomThunk);
    ConfigureHotkeysFromState();
    if (!hr_hk_start(hotkey_handle_)) {
        wxLogDebug("HomRec: global hotkeys failed to register.");
    }
}

void HomRecMainFrame::ConfigureHotkeysFromState() {
    if (!hotkey_handle_) return;
    hr_hk_configure(hotkey_handle_, state_.hotkey_start_stop.c_str(),
                     state_.hotkey_pause.c_str(), state_.hotkey_fullscreen.c_str(),
                     state_.hotkey_save_replay.c_str());

    // Fullscreen is not a global hotkey any more - re-point the View-menu accelerator instead.
    if (wxMenuBar *mb = GetMenuBar()) {
        if (wxMenuItem *it = mb->FindItem(ID_VIEW_FULLSCREEN))
            it->SetItemLabel(HrFullscreenMenuText(wxString::FromUTF8(lang_.Get("fullscreen")), state_.hotkey_fullscreen));
    }

    // Custom action hotkeys (Settings > Hotkeys > "Add Hotkey").
    hr_hk_clear_custom(hotkey_handle_);
    g_custom_hotkey_actions.clear();
    g_custom_hotkey_actions.reserve(state_.custom_hotkeys.size());
    for (size_t i = 0; i < state_.custom_hotkeys.size(); ++i) {
        const std::string &action = state_.custom_hotkeys[i].first;
        std::string keys;
        for (char c : state_.custom_hotkeys[i].second)
            if (!std::isspace(static_cast<unsigned char>(c))) keys += c; // "Ctrl + B" -> "Ctrl+B"
        g_custom_hotkey_actions.push_back(action);
        hr_hk_add_custom(hotkey_handle_, kCustomHotkeyBase + static_cast<int>(i), keys.c_str());
    }
}

void HomRecMainFrame::SetStatusState(const wxString &text, COLORREF dotColor) {
    // Called every stats tick while the overload warning is up - skip all work when nothing changed.
    if (file_lbl_ && file_lbl_->GetLabel() != text) file_lbl_->SetLabel(text);
    if (bottom_dot_) bottom_dot_->SetColor(FromColorref(dotColor));   // no-op for an unchanged colour
    if (codec_help_lbl_) {
        const bool show = !codec_hint_text_.empty() && text == codec_hint_text_;
        if (codec_help_lbl_->IsShown() != show) {
            codec_help_lbl_->Show(show);
            if (bottom_bar_) bottom_bar_->Layout();
        }
    }
}

void HomRecMainFrame::ShowCodecHint(const wxString &text) {
    codec_hint_text_ = text;
    SetStatusState(text, theme_.warning);
}

void HomRecMainFrame::RequestStart() {
    if (state_.recording) return;

    if (countdown_timer_.IsRunning()) {
        // Clicking Start again mid-countdown cancels it, rather than
        // stacking a second countdown or being ignored silently.
        countdown_timer_.Stop();
        SetStatusState(wxString::FromUTF8(lang_.Get("ready")), theme_.text_secondary);
        return;
    }

    if (!state_.countdown_enabled) {
        DoStart();
        return;
    }

    countdown_remaining_ = 3;
    wxString msg = wxString::Format(wxString::FromUTF8("Starting in %d\u2026"), countdown_remaining_);
    SetStatusState(msg, theme_.warning);
    countdown_timer_.Start(1000);
}

void HomRecMainFrame::OnCountdownTimer(wxTimerEvent &) {
    --countdown_remaining_;
    if (countdown_remaining_ <= 0) {
        countdown_timer_.Stop();
        DoStart();
        return;
    }
    wxString msg = wxString::Format(wxString::FromUTF8("Starting in %d\u2026"), countdown_remaining_);
    SetStatusState(msg, theme_.warning);
}

static bool ParseScheduledTime(const std::string &raw, int &hh, int &mm) {
    size_t i = 0, n = raw.size();
    while (i < n && isspace((unsigned char)raw[i])) ++i;
    size_t j = n;
    while (j > i && isspace((unsigned char)raw[j - 1])) --j;
    const size_t colon = raw.find(':', i);
    if (colon == std::string::npos || colon >= j) return false;
    const std::string h_str = raw.substr(i, colon - i);
    const std::string m_str = raw.substr(colon + 1, j - (colon + 1));
    if (h_str.empty() || h_str.size() > 2 || m_str.empty() || m_str.size() > 2) return false;
    if (!std::all_of(h_str.begin(), h_str.end(), ::isdigit)) return false;
    if (!std::all_of(m_str.begin(), m_str.end(), ::isdigit)) return false;
    hh = atoi(h_str.c_str());
    mm = atoi(m_str.c_str());
    return hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59;
}

void HomRecMainFrame::OnScheduleTimer(wxTimerEvent &) {
    if (!state_.scheduled_start_enabled || state_.scheduled_start_time.empty()) return;
    if (state_.recording) return;

    int target_hh = 0, target_mm = 0;
    if (!ParseScheduledTime(state_.scheduled_start_time, target_hh, target_mm)) {
        if (!schedule_parse_warned_) {
            schedule_parse_warned_ = true;
            hr::log::warn("Recording: scheduled_start_time (\"" + state_.scheduled_start_time +
                        "\") isn't a valid HH:MM time - scheduled start will never fire until it's fixed.");
        }
        return;
    }
    schedule_parse_warned_ = false;

    time_t now = time(nullptr);
    struct tm *lt = localtime(&now);
    if (!lt) return;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", lt->tm_hour, lt->tm_min);
    std::string current_minute = buf;

    char target_buf[8];
    snprintf(target_buf, sizeof(target_buf), "%02d:%02d", target_hh, target_mm);

    // Only fire the instant the current minute first matches the target
    // (schedule_last_matched_minute_ != current_minute) - without this, "12:00" would re-
    // trigger RequestStart() every second for the entire 12:00-12:01 minute.
    if (current_minute == target_buf && current_minute != schedule_last_matched_minute_) {
        schedule_last_matched_minute_ = current_minute;
        hr::log::info("Recording: scheduled start time (" + current_minute + ") reached - starting.");
        RequestStart();
    }
}

namespace {
std::wstring MainFrameExeDir() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring full = path;
    size_t pos = full.find_last_of(L"\\/");
    return pos == std::wstring::npos ? full : full.substr(0, pos);
}

bool RunCapturedProcessForBadge(const std::wstring &cmdline, const std::wstring &cwd,
                                 DWORD timeout_ms, std::wstring *out_text) {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;
    si.dwFlags    = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mut_cmd(cmdline.begin(), cmdline.end());
    mut_cmd.push_back(L'\0');
    if (!CreateProcessW(nullptr, mut_cmd.data(), nullptr, nullptr, TRUE,
                         CREATE_NO_WINDOW, nullptr,
                         cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return false;
    }
    CloseHandle(hWrite);

    std::string raw;
    std::thread reader([&]() {
        char buf[4096];
        DWORD br = 0;
        while (ReadFile(hRead, buf, sizeof(buf) - 1, &br, nullptr) && br) {
            buf[br] = '\0';
            raw += buf;
        }
    });

    DWORD wait = WaitForSingleObject(pi.hProcess, timeout_ms);
    if (wait == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    reader.join();
    CloseHandle(hRead);

    int wl = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), -1, nullptr, 0);
    std::wstring w(wl > 0 ? wl - 1 : 0, L'\0');
    if (wl > 1) MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), -1, w.data(), wl);
    *out_text = w;
    return true;
}
} // namespace

void HomRecMainFrame::CheckHomUpdatesAsync() {
    std::wstring hom_path = MainFrameExeDir() + L"\\hom.exe";
    if (GetFileAttributesW(hom_path.c_str()) == INVALID_FILE_ATTRIBUTES) return;

    std::thread([hom_path]() {
        std::wstring cmdline = L"\"" + hom_path + L"\" list --upgradable";
        std::wstring out;
        if (!RunCapturedProcessForBadge(cmdline, MainFrameExeDir(), 15000, &out)) return;

        int count = 0;
        wxString summary;
        std::wistringstream iss(out);
        std::wstring line;
        while (std::getline(iss, line)) {
            if (line.empty() || line.rfind(L"hom:", 0) == 0) continue;
            if (line.find(L" -> ") == std::wstring::npos) continue;
            ++count;
            if (!summary.empty()) summary += "\n";
            summary += wxString(line.c_str());
        }

        if (HomRecMainFrame *frame = g_frame.load()) {
            auto *evt = new wxThreadEvent(EVT_HOM_UPDATES_CHECKED);
            evt->SetInt(count);
            evt->SetString(summary);
            wxQueueEvent(frame, evt);
        }
    }).detach();
}

void HomRecMainFrame::OnHomUpdatesChecked(wxThreadEvent &evt) {
    int count = evt.GetInt();
    plugin_updates_summary_ = evt.GetString();
    if (!plugin_updates_lbl_) return;
    if (count <= 0) {
        plugin_updates_lbl_->SetLabel(wxEmptyString);
    } else {
        plugin_updates_lbl_->SetLabel(wxString::Format("\u2B06 %d plugin update%s", count, count == 1 ? "" : "s"));
        plugin_updates_lbl_->SetForegroundColour(FromColorref(theme_.success));
    }
    if (bottom_bar_) bottom_bar_->Layout();
}

void HomRecMainFrame::OnPluginUpdatesClick(wxMouseEvent & /*evt*/) {
    wxString body = plugin_updates_summary_.IsEmpty()
        ? wxString("No plugin updates found.")
        : ("Updates available:\n\n" + plugin_updates_summary_ +
           "\n\nRun 'hom upgrade' in the console (or 'inwid hom upgrade' - "
           "upgrade itself doesn't need the prefix, see commands.md) to install them.");
    wxMessageBox(body, "Plugin Updates", wxOK | wxICON_INFORMATION, this);
}

void HomRecMainFrame::ToggleFullscreenNative() {
    fullscreen_ = !fullscreen_;
    ShowFullScreen(fullscreen_, wxFULLSCREEN_NOBORDER | wxFULLSCREEN_NOCAPTION);
}

void HomRecMainFrame::OpenProgramFilesFolder() {
    std::wstring dir = MainFrameExeDir();
    if (dir.empty()) return;

    // Same foreground/topmost handling as OpenRecordingsFolder() above -
    // see its own comment for why both steps are needed.
    AllowSetForegroundWindow(ASFW_ANY);
    bool was_topmost = (GetWindowStyleFlag() & wxSTAY_ON_TOP) != 0;
    if (was_topmost) {
        SetWindowStyleFlag(GetWindowStyleFlag() & ~wxSTAY_ON_TOP);
        pending_restore_topmost_ = true;
        restore_topmost_timer_.StartOnce(1500);
    }

    ShellExecuteW(GetHWND(), L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void HomRecMainFrame::ImportHrpPlugin() {
    // The README's documented install path for a packaged plugin ("download it and drop it
    // into plugins/ as-is, then restart HomRec") requires manually finding the plugins folder
    // and relaunching the app.
    wxFileDialog dlg(this, "Import Plugin (.hrp)", wxEmptyString, wxEmptyString,
                      "HomRec Plugin (*.hrp)|*.hrp|All files (*.*)|*.*",
                      wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dlg.ShowModal() != wxID_OK) return;

    std::string srcPath = dlg.GetPath().ToUTF8().data();

    std::string base = srcPath;
    size_t slash = base.find_last_of("\\/");
    if (slash != std::string::npos) base = base.substr(slash + 1);
    if (base.empty()) base = "plugin";
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos) base = base.substr(0, dot);
    std::string destPath = "plugins\\" + base + ".hrp";

    if (GetFileAttributesA(destPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        wxString msg = wxString::Format(
            "A plugin named \"%s\" is already installed. Overwrite it?",
            wxString::FromUTF8(base.c_str()));
        if (wxMessageBox(msg, "Import Plugin", wxYES_NO | wxICON_QUESTION, this) != wxYES) {
            return;
        }
    }

    if (!CopyFileA(srcPath.c_str(), destPath.c_str(), FALSE)) {
        hr::log::error("Failed to import plugin from " + srcPath);
        wxMessageBox("Couldn't copy that file into the plugins folder.",
                     "Import Plugin", wxOK | wxICON_ERROR, this);
        return;
    }

    hr::log::info("Imported plugin from " + srcPath + " -> " + destPath);
    // Extraction can take up to two minutes in the worst case (tar/PowerShell, see archive.cpp), so it runs on a
    // worker thread; only LoadPlugin() (Lua state) runs back on the UI thread.
    LuaPluginEngine *engine = plugins_.get();
    std::thread([this, engine, destPath]() {
        std::string extracted;
        const bool extracted_ok = engine && engine->ExtractPluginArchive(destPath, extracted);
        CallAfter([this, extracted_ok, extracted]() {
            const bool loaded = extracted_ok && plugins_ && plugins_->LoadPlugin(extracted);
            if (loaded) {
                wxMessageBox("Plugin installed and loaded.", "Import Plugin",
                             wxOK | wxICON_INFORMATION, this);
            } else {
                // Copied fine, but extracting/LoadPlugin() failed (bad plugin.json, missing entry
                // script, on_load() threw, etc.
                wxMessageBox("Plugin copied into the plugins folder, but couldn't be "
                              "loaded right now - check the Console/plugins.log for "
                              "details. It will be tried again the next time HomRec starts.",
                             "Import Plugin", wxOK | wxICON_WARNING, this);
            }
        });
    }).detach();
}

void HomRecMainFrame::OpenRecordingsFolder() {
    if (state_.output_folder.empty()) return;

    AllowSetForegroundWindow(ASFW_ANY);

    // 2.
    bool was_topmost = (GetWindowStyleFlag() & wxSTAY_ON_TOP) != 0;
    if (was_topmost) {
        SetWindowStyleFlag(GetWindowStyleFlag() & ~wxSTAY_ON_TOP);
        pending_restore_topmost_ = true;
        restore_topmost_timer_.StartOnce(1500);
    }

    ShellExecuteA(GetHWND(), "open", state_.output_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void HomRecMainFrame::OnRestoreTopmostTimer(wxTimerEvent &) {
    if (pending_restore_topmost_) {
        pending_restore_topmost_ = false;
        SetWindowStyleFlag(GetWindowStyleFlag() | wxSTAY_ON_TOP);
    }
}

void HomRecMainFrame::OnStartClicked(wxCommandEvent &) { if (state_.recording) DoStop(); else RequestStart(); }
void HomRecMainFrame::OnPauseClicked(wxCommandEvent &) { DoPause(); }

// Called right after the window/region pickers return.
void HomRecMainFrame::UpdatePreviewFpsLabel() {
    if (!preview_fps_lbl_) return;
    wxString txt = wxString::FromUTF8(lang_.Get("fps"));
    if (state_.recording) {
        txt += wxString::Format(" %.1f", rec_ ? rec_->current_fps() : 0.0);
    } else if (!state_.disable_preview && rec_) {
        txt += wxString::Format(" %.1f", rec_->preview_pipeline_fps());
    } else {
        txt += wxString::FromUTF8(" \u2014");
    }
    // Fixed-size label (wxST_NO_AUTORESIZE): no re-layout needed, only repaint when the text changed.
    if (preview_fps_lbl_->GetLabel() != txt) preview_fps_lbl_->SetLabel(txt);
}

static ColorButton *s_theme_seen_btn_ = nullptr;
void HomRecMainFrame::UpdatePreviewToggleButton() {
    if (!preview_toggle_btn_) return;
    const bool on = !state_.disable_preview;
    // Also called from the stats timer (the console / a hotkey action can flip disable_preview too):
    // only repaint when the state or the theme really changed.
    static int s_shown = -1; static std::string s_theme;
    if (s_shown == (on ? 1 : 0) && s_theme == state_.current_theme && s_theme_seen_btn_ == preview_toggle_btn_) return;
    s_shown = on ? 1 : 0; s_theme = state_.current_theme; s_theme_seen_btn_ = preview_toggle_btn_;
    preview_toggle_btn_->SetLabelText2(on ? "Preview: ON" : "Preview: OFF");
    preview_toggle_btn_->SetColours(on ? FromColorref(theme_.success) : FromColorref(theme_.error),
                                    FromColorref(theme_.bg));
}

// Button above the preview. Same effect the Settings checkbox had: RefreshPreviewSettings() rebuilds or
// tears down the preview pipeline (and, mid-recording, only switches the thumbnails on/off).
void HomRecMainFrame::ToggleLivePreview() {
    state_.disable_preview = !state_.disable_preview;
    UpdatePreviewToggleButton();
    if (rec_raw_) rec_raw_->RefreshPreviewSettings();
    // Same as the Settings dialog used to do when the preview came back on: drop the "Apply with
    // preview off" screenshot of an editing session, the live feed is authoritative again.
    if (!state_.disable_preview && preview_panel_ && preview_panel_->InSnapshotMode())
        preview_panel_->ExitSnapshotMode();
    if (state_.disable_preview && rec_raw_) rec_raw_->EndSnapshotEditing();
    if (preview_panel_) preview_panel_->Refresh(false);
    PersistSettings();
}

void HomRecMainFrame::OnCaptureTargetChanged() {
    if (!state_.recording && rec_raw_) rec_raw_->RefreshPreviewSettings();
    PersistSettings();
}

void HomRecMainFrame::OpenCaptureSourceDialog() {
    if (state_.recording) {
        // A running recording keeps the source it was started with (ffmpeg was told the picture size);
        // say so instead of silently doing nothing.
        wxMessageBox(wxString::FromUTF8(lang_.Get("src_busy").c_str()), wxString::FromUTF8(lang_.Get("src_dialog_title").c_str()),
                     wxOK | wxICON_INFORMATION, this);
        return;
    }
    const int live = rec_raw_ ? rec_raw_->WindowSourceMode() : 0;
    hr::log::info("UI: capture source dialog opened");
    const bool changed = ShowCaptureSourceDialog(this, state_, theme_, lang_, live);
    hr::log::info(std::string("UI: capture source dialog closed -> ") + (changed ? "changed" : "unchanged") +
                ", capture_mode=" + HrCaptureModeToStr(state_.capture_mode));
    if (changed) {
        OnCaptureTargetChanged();
        if (overlays_panel_) overlays_panel_->RefreshSourceRow();
    }
}

void HomRecMainFrame::RunSourceAction(int action) {
    switch (action) {
        case OverlaysDockPanel::kSrcToggleDesktop:
            // The Desktop layer's eye. Works during a recording too: SyncOverlays() picks it up on the next
            // tick (no pipeline rebuild needed).
            state_.desktop_visible = !state_.desktop_visible;
            hr::log::info(std::string("Desktop layer: ") + (state_.desktop_visible ? "shown" : "hidden"));
            PersistSettings();
            break;
        default: return;
    }
    if (overlays_panel_) overlays_panel_->RefreshSourceRow();
}

void HomRecMainFrame::SwitchToScene(const std::string &id) {
    if (id == state_.active_scene_id) return;
    if (state_.recording && rec_ && rec_->PlainDdagrabActive()) {
        wxMessageBox("This recording runs on the full-GPU ffmpeg path, which doesn't draw overlays, so a scene switch "
                     "would only change the preview, not the video. Switch scenes before you start recording.",
                     "HomRec", wxOK | wxICON_INFORMATION, this);
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    if (preview_panel_) preview_panel_->FlushOverlaySave();
    if (!HrcConfig::SwitchScene(state_, id)) {
        wxMessageBox("Couldn't switch the scene: its file is missing or can't be read.", "HomRec", wxOK | wxICON_WARNING, this);
        if (scenes_panel_) scenes_panel_->Reload();
        return;
    }
    if (preview_panel_) preview_panel_->ClearOverlaySelection();
    if (overlays_panel_) overlays_panel_->Refresh();
    if (rec_) rec_->SyncOverlays();   // hands the new list to the running pipeline; nothing is restarted
    if (scenes_panel_) scenes_panel_->Reload();
    const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::string name = id;
    for (const auto &sc : state_.scenes) if (sc.id == id) name = sc.name;
    hr::log::info("Scene: switched to \"" + name + "\" in " + std::to_string(ms) +
                " ms (file load + list swap on the UI thread; pictures are decoded afterwards on the capture thread if they are not cached)");
}

void HomRecMainFrame::SceneNew() {
    wxTextEntryDialog dlg(this, "Scene name:", "New scene", "Scene " + wxString::Format("%d", (int)state_.scenes.size() + 1));
    if (dlg.ShowModal() != wxID_OK) return;
    if (preview_panel_) preview_panel_->FlushOverlaySave();
    const std::string nid = HrcConfig::AddScene(state_, dlg.GetValue().ToUTF8().data(), false);
    if (nid.empty()) {
        wxMessageBox("Couldn't create the scene.", "HomRec", wxOK | wxICON_WARNING, this);
        return;
    }
    if (scenes_panel_) scenes_panel_->Reload();
    if (!state_.recording) SwitchToScene(nid);   // while recording, the new scene is only added: picking it changes the video
}

void HomRecMainFrame::SceneDuplicate(const std::string &id) {
    wxString cur;
    for (const auto &sc : state_.scenes) if (sc.id == id) cur = wxString::FromUTF8(sc.name.c_str()) + " 2";
    wxTextEntryDialog dlg(this, "Scene name:", "Duplicate scene", cur);
    if (dlg.ShowModal() != wxID_OK) return;
    if (preview_panel_) preview_panel_->FlushOverlaySave();
    const std::string nid = HrcConfig::CopyScene(state_, id, dlg.GetValue().ToUTF8().data());
    if (nid.empty()) {
        wxMessageBox("Couldn't create the scene.", "HomRec", wxOK | wxICON_WARNING, this);
        return;
    }
    if (scenes_panel_) scenes_panel_->Reload();
    if (!state_.recording) SwitchToScene(nid);
}

void HomRecMainFrame::SceneRename(const std::string &id) {
    wxString cur;
    for (const auto &sc : state_.scenes) if (sc.id == id) cur = wxString::FromUTF8(sc.name.c_str());
    wxTextEntryDialog dlg(this, "Scene name:", "Rename scene", cur);
    if (dlg.ShowModal() != wxID_OK) return;
    HrcConfig::RenameScene(state_, id, dlg.GetValue().ToUTF8().data());
    if (scenes_panel_) scenes_panel_->Reload();
}

void HomRecMainFrame::SceneDelete(const std::string &id) {
    if (id == state_.active_scene_id) {
        wxMessageBox("This scene is in use. Switch to another scene first.", "HomRec", wxOK | wxICON_INFORMATION, this);
        return;
    }
    if (state_.scenes.size() <= 1) return;
    std::string name = id;
    for (const auto &sc : state_.scenes) if (sc.id == id) name = sc.name;
    if (wxMessageBox("Delete the scene \"" + wxString::FromUTF8(name.c_str()) + "\"? Its overlays are lost.",
                     "HomRec", wxYES_NO | wxICON_QUESTION, this) != wxYES) return;
    HrcConfig::DeleteScene(state_, id);
    if (scenes_panel_) scenes_panel_->Reload();
}

void HomRecMainFrame::SceneMove(const std::string &id, int delta) {
    if (!HrcConfig::MoveScene(state_, id, delta)) return;
    if (scenes_panel_) {
        // The selection follows the moved row.
        for (size_t i = 0; i < state_.scenes.size(); ++i) if (state_.scenes[i].id == id) scenes_panel_->Select((int)i);
        scenes_panel_->Reload();
    }
}

// Downloads the update installer on a worker thread while this (UI) thread
// keeps the window alive through a wxProgressDialog: progress bar + Cancel.
static bool DownloadUpdateWithProgress(wxWindow *parent, const HrUpdate::UpdateInfo &info,
                                       std::wstring *installer_path, bool *cancelled) {
    HrUpdate::DownloadState st;
    std::wstring path;
    bool ok = false;
    // `st`, `path` and `ok` live on this stack frame; the worker is always
    // joined below before any of them goes out of scope.
    std::thread worker([&]() { ok = HrUpdate::DownloadInstaller(info, st, &path); });

    {
        wxProgressDialog dlg("Updating HomRec",
                             wxString::Format("Downloading HomRec %s...", wxString::FromUTF8(info.latest_version)),
                             100, parent, wxPD_APP_MODAL | wxPD_CAN_ABORT | wxPD_ELAPSED_TIME);
        while (!st.finished.load()) {
            unsigned long long got = st.received.load(), tot = st.total.load();
            bool keep_going;
            if (tot > 0) {
                int pct = (int)std::min<unsigned long long>(99, got * 100ULL / tot);
                keep_going = dlg.Update(pct, wxString::Format("Downloading HomRec %s...\n%.1f of %.1f MB",
                                         wxString::FromUTF8(info.latest_version), got / 1048576.0, tot / 1048576.0));
            } else {
                // Server didn't send a Content-Length - no percentage to show.
                keep_going = dlg.Pulse(wxString::Format("Downloading HomRec %s...\n%.1f MB",
                                         wxString::FromUTF8(info.latest_version), got / 1048576.0));
            }
            if (!keep_going) st.cancel = true;   // worker notices on its next 8 KB chunk
            wxMilliSleep(50);
        }
    }   // dialog closes here, before the worker is joined / any follow-up message box
    worker.join();

    if (cancelled) *cancelled = st.cancelled.load();
    if (ok && installer_path) *installer_path = path;
    return ok;
}

// Help > Check for Updates.
void HomRecMainFrame::OnCheckForUpdates() {
    static std::atomic<bool> check_running{false};
    if (check_running.exchange(true)) return;

    hr::log::info("Update: checking for updates");
    HrUpdate::CheckForUpdateAsync([this](HrUpdate::UpdateInfo info) {
        CallAfter([this, info]() {
            check_running = false;
            if (!info.checked_ok) {
                hr::log::warn("Update: check failed (network or GitHub response)");
                wxMessageBox("Couldn't check for updates - check your internet connection and try again.",
                             "Check for Updates", wxOK | wxICON_WARNING, this);
                return;
            }
            if (!info.available) {
                hr::log::info("Update: already on the latest version");
                wxMessageBox("You're on the latest version (" HR_APP_VERSION ").",
                             "Check for Updates", wxOK | wxICON_INFORMATION, this);
                return;
            }

            wxString msg = wxString::Format(
                "A new version is available: %s (you have " HR_APP_VERSION ").\n\n",
                wxString::FromUTF8(info.latest_version));
            const bool installed_copy = HrUpdate::IsInstalledCopy();
            if (!info.download_url.empty() && installed_copy) {
                msg += "Download and install it now? HomRec will close to finish updating.";
                int choice = wxMessageBox(msg, "Update Available", wxYES_NO | wxICON_INFORMATION, this);
                if (choice != wxYES) return;

                hr::log::info("Update: downloading " + info.latest_version);
                std::wstring installer;
                bool cancelled = false;
                if (DownloadUpdateWithProgress(this, info, &installer, &cancelled)) {
                    if (HrUpdate::LaunchInstaller(installer)) {
                        hr::log::info("Update: installer started, closing HomRec");
                        Close(true);
                    } else {
                        hr::log::error("Update: downloaded, but couldn't start the installer");
                        wxMessageBox("The update was downloaded but the installer couldn't be started. "
                                     "Try again, or grab it from the release page.",
                                     "Update Available", wxOK | wxICON_ERROR, this);
                    }
                } else if (cancelled) {
                    hr::log::info("Update: download cancelled by user");
                } else {
                    hr::log::warn("Update: download failed");
                    wxMessageBox("Couldn't download the update. Try again later, or grab it from the "
                                 "release page.", "Update Available", wxOK | wxICON_ERROR, this);
                }
            } else {
                if (!installed_copy) {
                    hr::log::info("Update: portable copy (no unins000.exe next to hr.exe), not running the installer");
                    msg += "This is a portable copy, so it can't update itself - download the new archive from the "
                           "release page and unpack it over this folder. Open the page in your browser?";
                } else {
                    msg += "No installer was found in that release - open its page in your browser?";
                }
                int choice = wxMessageBox(msg, "Update Available", wxYES_NO | wxICON_INFORMATION, this);
                if (choice == wxYES && !info.html_url.empty()) {
                    std::wstring urlW = wxString::FromUTF8(info.html_url).ToStdWstring();
                    ShellExecuteW(nullptr, L"open", urlW.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
            }
        });
    });
}

void HomRecMainFrame::OnPreviewTimer(wxTimerEvent &) {
    // SyncOverlays() keeps its 20 Hz pace even when the timer runs faster for a high Preview FPS.
    const unsigned long long now_ms = GetTickCount64();
    if (preview_timer_.GetInterval() >= 50 || now_ms - overlay_sync_at_ >= 45) {
        overlay_sync_at_ = now_ms;
        if (rec_) rec_->SyncOverlays();
    }
    if (preview_panel_) {
        static const wxString kUnavailableText =
            wxString::FromUTF8("Screen capture unavailable \u2014 check you're not on RDP/a "
                                "virtual display, and that the selected monitor is connected.");
        static const wxString kLoadingText("Preview loading...");
        bool unavailable = rec_ && rec_->preview_capture_unavailable();
        preview_panel_->SetPlaceholderText(unavailable ? kUnavailableText : kLoadingText);
        if (!IsIconized()) preview_panel_->PollRefresh(); // repaints only on a new frame
    }
}

static bool IsExeRunning(const std::string &exe_utf8) {
    const std::wstring want = wxString::FromUTF8(exe_utf8.c_str()).ToStdWstring();
    if (want.empty()) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if (_wcsicmp(pe.szExeFile, want.c_str()) == 0) { found = true; break; }
    }
    CloseHandle(snap);
    return found;
}

void HomRecMainFrame::OnStatsTimer(wxTimerEvent &) {
    if (rec_) rec_->PollStats();
    if (dock_ready_) StripControlsFloatCloseBox(aui_);
    const bool show_update = update_available_ && state_.show_update_button;
    if (update_btn_lbl_ && update_btn_lbl_->IsShown() != show_update) {
        update_btn_lbl_->Show(show_update);
        if (bottom_bar_) bottom_bar_->Layout();
    }
    if (tray_icon_ && tray_icon_rec_ != state_.recording) {
        tray_icon_rec_ = state_.recording;
        tray_icon_->SetIcon(wxIcon(tray_icon_rec_ ? "#3" : "#2", wxBITMAP_TYPE_ICO_RESOURCE), "HomRec");
    }
    if (ws_trim_at_ != 0 && GetTickCount64() >= ws_trim_at_) {
        ws_trim_at_ = 0;
        if (!stop_pending_) TrimWorkingSet();
    }
    // Layers panel, first row: shows what is recorded and (window capture) what the recorder is doing
    // right now (smart mode flips between "smart" and "exact"); repaints only when that text changed.
    if (overlays_panel_ && state_.show_overlays_panel) overlays_panel_->RefreshSourceRow();

    // See rec_->crashed()'s doc comment - PollStats() just flagged this, it doesn't stop
    // anything itself (that touches wx UI state, which belongs here, not in
    // RecordingController).
    if (rec_ && rec_->crashed()) {
        rec_->AcknowledgeCrash();
        HandleRecordingCrashed();
        return;
    }

    // Auto-stop (Settings > Advanced, minutes, 0 = off). Counts active recording time only:
    // elapsed_seconds() excludes pauses. DoStop() sets stop_pending_, so this fires once.
    if (state_.recording && !stop_pending_ && state_.auto_stop_min > 0 && rec_ &&
        rec_->elapsed_seconds() >= state_.auto_stop_min * 60.0) {
        hr::log::info("Recording: auto-stop limit (" + std::to_string(state_.auto_stop_min) +
                    " min) reached - stopping.");
        DoStop();
        return;
    }

    {
        const bool want_schedule = state_.scheduled_start_enabled && !state_.scheduled_start_time.empty();
        if (want_schedule != schedule_timer_.IsRunning()) {
            if (want_schedule) schedule_timer_.Start(1000); else schedule_timer_.Stop();
        }
    }
    if (state_.auto_capture_exe.empty()) {
        auto_exe_seeded_ = false; auto_exe_running_ = false;
    } else if (GetTickCount64() >= auto_exe_poll_at_) {
        auto_exe_poll_at_ = GetTickCount64() + 2000;
        const bool running = IsExeRunning(state_.auto_capture_exe);
        if (!auto_exe_seeded_) {
            auto_exe_seeded_ = true;                 // already running when enabled/started: not a launch
            auto_exe_running_ = running;
        } else if (running && !auto_exe_running_) {
            auto_exe_running_ = true;
            if (!state_.recording && !stop_pending_) {
                hr::log::info("Auto-capture: " + state_.auto_capture_exe + " started - starting recording");
                auto_started_ = true;
                RequestStart();
            }
        } else if (!running && auto_exe_running_) {
            auto_exe_running_ = false;
            if (auto_started_ && state_.recording && !stop_pending_) {
                hr::log::info("Auto-capture: " + state_.auto_capture_exe + " exited - stopping recording");
                DoStop();
            }
            auto_started_ = false;
        }
    }
    {
        // Game mode: a fullscreen app in front (QUNS_BUSY = 2, QUNS_RUNNING_D3D_FULL_SCREEN = 3).
        bool fs = false;
        if (state_.game_mode) {
            typedef HRESULT (WINAPI *QueryUserStateFn)(int *);
            static const QueryUserStateFn query = (QueryUserStateFn)GetProcAddress(
                GetModuleHandleW(L"shell32.dll"), "SHQueryUserNotificationState");
            int st = 0;
            if (query && SUCCEEDED(query(&st))) fs = (st == 2 || st == 3);
        }
        if (fs != game_fullscreen_) { game_fullscreen_ = fs; ApplySuspendState(); }
    }
    UpdatePowerThrottle();

    UpdatePreviewToggleButton();
    UpdatePreviewFpsLabel();
    {
        // Hidden and idle: nothing to show or sync, so the tick can be slow.
        const int want_stats_ms = (!ui_visible_ && !state_.recording && !state_.instant_replay_enabled) ? 2000 : 500;
        if (stats_timer_.GetInterval() != want_stats_ms) stats_timer_.Start(want_stats_ms);
    }
    if (preview_timer_.GetInterval() != PreviewTimerMs()) preview_timer_.Start(PreviewTimerMs());   // Preview FPS / preview on-off / window focus changed

    // logs\pc.log - throttles itself internally to ~once every 10s, so
    // piggybacking on this existing 500ms tick (rather than adding a
    // dedicated timer just for this) doesn't mean 500ms-resolution writes.
    HrPcLog::MaybeLogSnapshot(state_.recording, rec_ ? rec_->current_fps() : 0.0,
                               // the codec in use is the one chosen in Settings (h264_nvenc / qsv / amf = hardware)
                               rec_ && (state_.video_codec.find("nvenc") != std::string::npos ||
                                        state_.video_codec.find("qsv")   != std::string::npos ||
                                        state_.video_codec.find("amf")   != std::string::npos),
                               state_.output_folder);

    if (state_.recording && !stop_pending_) {
        // Only touch a label whose text really changed (every SetLabel invalidates + re-fits the
        // control) and only re-layout the Controls pane when something did.
        bool changed = false;
        auto setLabel = [&changed](wxStaticText *w, const wxString &txt) {
            if (w && w->GetLabel() != txt) { w->SetLabel(txt); changed = true; }
        };
        std::wstring elapsed = rec_ ? rec_->elapsed_formatted() : std::wstring(L"00:00:00");
        wxString t(elapsed.c_str());
        setLabel(time_lbl_, t);
        wxString fps = wxString::FromUTF8(lang_.Get("fps")) +
                       wxString::Format(" %.1f", rec_ ? rec_->current_fps() : 0.0);
        setLabel(fps_lbl_, fps);
        wxString res = wxString::FromUTF8(lang_.Get("resolution")) +
                       wxString::Format(" %dx%d", rec_ ? rec_->output_width() : 0,
                                        rec_ ? rec_->output_height() : 0);
        setLabel(res_lbl_, res);
        if (rec_ && rec_->overloaded()) {
            SetStatusState(wxString::FromUTF8("\u26A0 System overloaded \u2014 dropping frames"),
                            theme_.warning);
        }
        if (changed && left_panel_) left_panel_->Layout();
    }
}

void HomRecMainFrame::OnLevelMeterTimer(wxTimerEvent &) {
    if (audio_panel_) audio_panel_->PollLevels();
}

void HomRecMainFrame::RestartLevelMeterTimer() {
    if (!ui_visible_) { level_meter_timer_.Stop(); return; }   // restarted by ApplyVisibilityTimers() when shown
    int fps = state_.level_meter_fps;
    if (fps < 10) fps = 10;
    if (fps > 60) fps = 60;
    level_meter_timer_.Start(1000 / fps);
}

int HomRecMainFrame::PreviewTimerMs() const {
    if (!ui_visible_) return (state_.recording || state_.instant_replay_enabled) ? 100 : 500;   // idle and hidden: no pipeline to sync
    if (state_.disable_preview || !ui_active_) return 50;
    return std::min(50, std::max(16, 1000 / std::max(1, state_.preview_fps)));
}

void HomRecMainFrame::ApplyVisibilityTimers(bool visible) {
    if (ui_visible_ == visible) return;
    ui_visible_ = visible;
    // The preview timer also keeps the overlay list / window-follow crop in sync with the recorder, so it
    // must keep running - just slower while nobody looks at the window.
    preview_timer_.Start(PreviewTimerMs());
    RestartLevelMeterTimer();
    UpdatePowerThrottle();
}

void HomRecMainFrame::UpdatePowerThrottle() {
    const bool want = !ui_visible_ && !state_.recording && !state_.instant_replay_enabled;
    if (want == power_throttled_) return;
    power_throttled_ = want;
    // SetProcessInformation() is Windows 8+; the project targets 0x0601, so resolve it at run time.
    typedef BOOL (WINAPI *SetProcessInformationFn)(HANDLE, int, LPVOID, DWORD);
    static const SetProcessInformationFn set_info = (SetProcessInformationFn)GetProcAddress(
        GetModuleHandleW(L"kernel32.dll"), "SetProcessInformation");
    if (!set_info) return;
    struct { ULONG Version; ULONG ControlMask; ULONG StateMask; } st = { 1, want ? 1u : 0u, want ? 1u : 0u };   // PROCESS_POWER_THROTTLING_EXECUTION_SPEED; masks 0 = back to system-managed
    set_info(GetCurrentProcess(), 4 /* ProcessPowerThrottling */, &st, sizeof(st));
}

void HomRecMainFrame::ApplySuspendState() {
    const bool s = display_off_ || session_locked_ || game_fullscreen_;
    if (s == suspended_) return;
    suspended_ = s;
    const bool visible = !s && IsShown() && !IsIconized();
    if (rec_) rec_->SetPreviewVisible(visible);   // releases the preview's duplication while suspended, rebuilds it on resume
    ApplyVisibilityTimers(visible);
    UpdatePowerThrottle();
}

WXLRESULT HomRecMainFrame::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) {
    constexpr UINT kWmWtsSessionChange = 0x02B1;   // WM_WTSSESSION_CHANGE
    if (nMsg == WM_POWERBROADCAST && wParam == 0x8013 /* PBT_POWERSETTINGCHANGE */ && lParam) {
        struct PowerSetting { GUID guid; DWORD len; UCHAR data[1]; };   // POWERBROADCAST_SETTING
        const PowerSetting *ps = reinterpret_cast<const PowerSetting *>(lParam);
        if (ps->len == sizeof(DWORD)) {
            DWORD v = 0;
            memcpy(&v, ps->data, sizeof(v));
            display_off_ = (v == 0);   // 0 = off, 1 = on, 2 = dimmed
            ApplySuspendState();
        }
    } else if (nMsg == kWmWtsSessionChange) {
        if (wParam == 0x7 /* WTS_SESSION_LOCK */)        { session_locked_ = true;  ApplySuspendState(); }
        else if (wParam == 0x8 /* WTS_SESSION_UNLOCK */) { session_locked_ = false; ApplySuspendState(); }
    }
    return wxFrame::MSWWindowProc(nMsg, wParam, lParam);
}

void HomRecMainFrame::TrimWorkingSet() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

void HomRecMainFrame::OnClose(wxCloseEvent &evt) {
    if (IsBeingDeleted()) { evt.Skip(); return; }

    if (state_.minimize_to_tray && tray_icon_ && evt.CanVeto()) {
        Show(false);
        evt.Veto();
        return;
    }
    // Clear g_frame here, on the real-close path, rather than waiting for ~HomRecMainFrame() -
    // Destroy() below only *schedules* the actual C++ destruction, which can happen several
    // event-loop turns later.
    if (g_frame == this) g_frame = nullptr;
    // (app froze ~3-6s on close while Instant Replay was on - log:
    PersistSettings();   // 2.4: also stores the dock layout
    if (rec_ && rec_->instant_replay_enabled()) rec_->DisableInstantReplay();
    if (rec_) rec_->TeardownPreview();
    if (hotkey_handle_) { hr_hk_stop(hotkey_handle_); hr_hk_destroy(hotkey_handle_); hotkey_handle_ = nullptr; }
    hr::log::info("HomRec closing");
    Destroy();
}

void HomRecMainFrame::OnIconize(wxIconizeEvent &evt) {
    if (evt.IsIconized() && state_.minimize_to_tray) Show(false);
    // Plain minimize (not minimize-to-tray) doesn't Hide() the window, so
    // it never reaches OnShowEvent below - the window is still
    // "shown" as far as wx is concerned, just iconized in the taskbar.
    if (rec_) rec_->SetPreviewVisible(!evt.IsIconized() && !suspended_);
    ApplyVisibilityTimers(!evt.IsIconized() && IsShown() && !suspended_);
    if (evt.IsIconized()) ws_trim_at_ = GetTickCount64() + 3000;   // hidden/minimised: give back the UI's pages
    evt.Skip();
}

void HomRecMainFrame::OnActivate(wxActivateEvent &evt) {
    ui_active_ = evt.GetActive();
    if (rec_) rec_->SetPreviewLow(!evt.GetActive());
    evt.Skip();
}

void HomRecMainFrame::OnShowEvent(wxShowEvent &evt) {
    if (rec_) rec_->SetPreviewVisible(evt.IsShown() && !suspended_);
    ApplyVisibilityTimers(evt.IsShown() && !IsIconized() && !suspended_);
    if (!evt.IsShown()) ws_trim_at_ = GetTickCount64() + 3000;      // hidden to tray: same
    evt.Skip();
}

void HomRecMainFrame::OnHotkeyEvent(wxThreadEvent &evt) {
    wxEventType t = evt.GetEventType();
    if (t == EVT_HOTKEY_START_STOP) { if (state_.recording) DoStop(); else RequestStart(); }
    else if (t == EVT_HOTKEY_PAUSE) { DoPause(); }
    else if (t == EVT_HOTKEY_FULLSCREEN) { ToggleFullscreenNative(); }
    else if (t == EVT_HOTKEY_SAVE_REPLAY) { DoSaveReplay(); }
    else if (t == EVT_HOTKEY_CUSTOM) {
        int idx = evt.GetInt() - kCustomHotkeyBase;
        if (idx >= 0 && idx < static_cast<int>(g_custom_hotkey_actions.size()) && console_) {
            // Run the exact same line a user could type into the console or put in autoexec.cfg -
            // built-in commands, "setting = value" assignments (e.g.
            console_->RunSingleCommand(WideFromNarrow(g_custom_hotkey_actions[idx]), true);
        }
    }
}
