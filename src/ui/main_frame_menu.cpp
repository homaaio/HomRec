// main_frame_menu.cpp - HomRecMainFrame: BuildMenuBar() and OnMenu().
// Split out of main_frame.cpp; the code is unchanged.
#include "main_frame_internal.h"

void HomRecMainFrame::BuildMenuBar() {
    // Every label below now comes from lang_ instead of being a hardcoded
    // English literal - previously this was the single biggest reason a
    // dropped .hrl only ever retranslated the recording buttons/stats:
    if (wxMenuBar *old = GetMenuBar()) {
        SetMenuBar(nullptr);
        delete old;
    }

    auto *menuBar = new wxMenuBar();

    auto *fileMenu = new wxMenu();
    fileMenu->Append(ID_FILE_OPEN_RECORDINGS, wxString::FromUTF8(lang_.Get("open_recordings")));
    fileMenu->Append(ID_FILE_OPEN_PROGRAM_FILES, wxString::FromUTF8(lang_.Get("open_program_files")));
    // 7th pass: "Select Window / Select Region / Full Desktop" moved into the Layers panel (first row =
    // the capture source; double-click it). The menu ids stay defined (the ctor binds an id range).
    fileMenu->Append(ID_FILE_HIDE_WINDOW, wxString::FromUTF8(lang_.Get("hide_window")));
    fileMenu->AppendSeparator();
    fileMenu->Append(ID_FILE_EXPORT_HRC, wxString::FromUTF8(lang_.Get("export_hrc")));
    fileMenu->Append(ID_FILE_IMPORT_HRC, wxString::FromUTF8(lang_.Get("import_hrc")));
    fileMenu->Append(ID_FILE_IMPORT_HRP, wxString::FromUTF8(lang_.Get("import_hrp")));
    fileMenu->Append(ID_FILE_SET_PRESET, wxString::FromUTF8(lang_.Get("set_preset")));
    fileMenu->AppendSeparator();
    fileMenu->Append(ID_FILE_EXIT, wxString::FromUTF8(lang_.Get("exit")));
    menuBar->Append(fileMenu, wxString::FromUTF8(lang_.Get("file_menu")));

    auto *viewMenu = new wxMenu();
    viewMenu->Append(ID_VIEW_ALWAYS_ON_TOP, wxString::FromUTF8(lang_.Get("always_on_top")));
    viewMenu->Append(ID_VIEW_FULLSCREEN, HrFullscreenMenuText(wxString::FromUTF8(lang_.Get("fullscreen")), state_.hotkey_fullscreen));
    viewMenu->AppendCheckItem(ID_VIEW_OVERLAYS_PANEL, wxString::FromUTF8(lang_.Get("layers_panel")));
    viewMenu->Check(ID_VIEW_OVERLAYS_PANEL, state_.show_overlays_panel);
    viewMenu->AppendCheckItem(ID_VIEW_AUDIO_PANEL, wxString::FromUTF8(lang_.Get("audio_mixer")));
    viewMenu->Check(ID_VIEW_AUDIO_PANEL, state_.show_audio_panel);
    viewMenu->AppendCheckItem(ID_VIEW_SCENES_PANEL, wxString::FromUTF8(lang_.Get("scenes_panel")));
    viewMenu->Check(ID_VIEW_SCENES_PANEL, state_.show_scenes_panel);
    {
        // 2.4: send a panel straight to a side or tear it out into its own window. (You can
        // also just drag a panel's title bar - wxAUI shows where it will dock.)
        auto *moveMenu = new wxMenu();
        const wxString paneNames[4] = { "Controls (Start / Pause)",
                                        wxString::FromUTF8(lang_.Get("audio_mixer")),
                                        wxString::FromUTF8(lang_.Get("layers_panel")),
                                        wxString::FromUTF8(lang_.Get("scenes_panel")) };
        const wxString slotNames[5] = { "Left", "Right", "Top", "Bottom", "Floating window" };
        for (int p = 0; p < 4; ++p) {
            auto *sub = new wxMenu();
            for (int sl = 0; sl < 5; ++sl) sub->Append(ID_VIEW_DOCK_FIRST + p * 8 + sl, slotNames[sl]);
            moveMenu->AppendSubMenu(sub, paneNames[p]);
        }
        viewMenu->AppendSubMenu(moveMenu, "Move panel to");
        viewMenu->AppendCheckItem(ID_VIEW_LOCK_UI, "Lock layout");
        viewMenu->Check(ID_VIEW_LOCK_UI, state_.ui_locked);
        viewMenu->Append(ID_VIEW_RESET_LAYOUT, "Reset layout");
    }
    viewMenu->AppendSeparator();
    viewMenu->Append(ID_VIEW_PC_ANALYTICS, wxString::FromUTF8(lang_.Get("pc_analytics")));
    viewMenu->Append(ID_VIEW_LOG, wxString::FromUTF8(lang_.Get("show_log")));
    menuBar->Append(viewMenu, wxString::FromUTF8(lang_.Get("view_menu")));

    // // Quick FPS presets. The "ultra"/"turbo"/"balanced"/"eco" strings (each
    // // naming its own target FPS - see language.cpp) and AppState::

    auto *themeMenu = new wxMenu();
    themeMenu->Append(ID_THEME_DARK, wxString::FromUTF8(lang_.Get("dark")));
    themeMenu->Append(ID_THEME_LIGHT, wxString::FromUTF8(lang_.Get("light")));
    auto *settingsMenu = new wxMenu();
    settingsMenu->Append(ID_SETTINGS_OPEN, wxString::FromUTF8(lang_.Get("preferences")));
    // "Overlays..." (ID_OVERLAYS_MANAGE, the full editor window) removed --
    // the OverlaysDockPanel (View > Overlays Panel) is now the only way to
    // manage overlays; see overlays_dock_panel.h's header comment for why.
    settingsMenu->AppendSubMenu(themeMenu, wxString::FromUTF8(lang_.Get("theme")));
    menuBar->Append(settingsMenu, wxString::FromUTF8(lang_.Get("settings_menu")));

    auto *helpMenu = new wxMenu();
    helpMenu->Append(ID_HELP_CHECK_UPDATES, wxString::FromUTF8(lang_.Get("check_updates")));
    helpMenu->Append(ID_HELP_CONSOLE, wxString::FromUTF8(lang_.Get("console")) + "\tCtrl+Shift+T");
    helpMenu->Append(ID_HELP_WELCOME, wxString::FromUTF8(lang_.Get("show_welcome")));
    helpMenu->Append(ID_HELP_ABOUT, wxString::FromUTF8(lang_.Get("about")));
    menuBar->Append(helpMenu, wxString::FromUTF8(lang_.Get("help_menu")));

    SetMenuBar(menuBar);
}

void HomRecMainFrame::OnMenu(wxCommandEvent &evt) {
    const int menu_id = evt.GetId();
    if (menu_id >= ID_VIEW_DOCK_FIRST && menu_id <= ID_VIEW_DOCK_LAST) {
        static const char *const kPaneNames[4] = { "controls", "audio", "overlays", "scenes" };
        const int p = (menu_id - ID_VIEW_DOCK_FIRST) / 8, sl = (menu_id - ID_VIEW_DOCK_FIRST) % 8;
        if (p >= 0 && p < 4 && sl >= 0 && sl <= kDockFloat) DockPaneTo(kPaneNames[p], (DockSlot)sl);
        return;
    }
    switch (menu_id) {
        case ID_VIEW_LOCK_UI:
            state_.ui_locked = !state_.ui_locked;
            ApplyUiLock();
            if (auto *mb = GetMenuBar()) mb->Check(ID_VIEW_LOCK_UI, state_.ui_locked);
            PersistSettings();
            break;
        case ID_VIEW_RESET_LAYOUT: ResetDockLayout(); break;
        case ID_FILE_EXIT: Close(true); break;
        case ID_FILE_OPEN_RECORDINGS:
            OpenRecordingsFolder();
            break;
        case ID_FILE_OPEN_PROGRAM_FILES:
            OpenProgramFilesFolder();
            break;
        case ID_FILE_HIDE_WINDOW:
            ShowHideWindowDialog(GetHWND(), wxGetInstance(), state_);
            break;
        case ID_FILE_EXPORT_HRC: {
            wxFileDialog dlg(this, "Export Settings", wxEmptyString, "homrec_config.hrc",
                              "HomRec Config (*.hrc)|*.hrc", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
            if (dlg.ShowModal() == wxID_OK) {
                std::wstring wpath = dlg.GetPath().ToStdWstring();
                std::string logPath = dlg.GetPath().ToUTF8().data();
                if (HrcConfig::Save(state_, wpath)) {
                    hr::log::info("Exported settings to " + logPath);
                } else {
                    hr::log::error("Failed to export settings to " + logPath);
                    wxMessageBox("Couldn't write that file.", "Export Settings", wxOK | wxICON_ERROR, this);
                }
            }
            break;
        }
        case ID_FILE_IMPORT_HRC: {
            wxFileDialog dlg(this, "Import Settings", wxEmptyString, wxEmptyString,
                              "HomRec Config (*.hrc)|*.hrc|All files (*.*)|*.*", wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() == wxID_OK) {
                std::wstring wpath = dlg.GetPath().ToStdWstring();
                std::string logPath = dlg.GetPath().ToUTF8().data();
                if (HrcConfig::Load(state_, wpath)) {
                    hr::log::info("Imported settings from " + logPath);
                    ApplyThemeColours();
                    ApplyLanguageText();
                    if (hotkey_handle_) { hr_hk_stop(hotkey_handle_); hr_hk_destroy(hotkey_handle_); hotkey_handle_ = nullptr; }
                    SetupHotkeys();
                    wxMessageBox("Settings imported.", "Import Settings", wxOK | wxICON_INFORMATION, this);
                } else {
                    hr::log::error("Failed to import settings from " + logPath);
                    wxMessageBox("Couldn't read that file.", "Import Settings", wxOK | wxICON_ERROR, this);
                }
            }
            break;
        }
        case ID_FILE_SET_PRESET: {
            if (ShowPresetDialog(this, state_, theme_, lang_)) {
                ApplyThemeColours();
                ApplyLanguageText();
                if (hotkey_handle_) { hr_hk_stop(hotkey_handle_); hr_hk_destroy(hotkey_handle_); hotkey_handle_ = nullptr; }
                SetupHotkeys();
                RestartLevelMeterTimer();
                if (rec_raw_) rec_raw_->RefreshPreviewSettings();
            }
            break;
        }
        case ID_FILE_IMPORT_HRP:
            ImportHrpPlugin();
            break;
        case ID_VIEW_ALWAYS_ON_TOP: {
            long style = GetWindowStyleFlag();
            SetWindowStyleFlag(style ^ wxSTAY_ON_TOP);
            break;
        }
        case ID_VIEW_FULLSCREEN: ToggleFullscreenNative(); break;
        case ID_VIEW_OVERLAYS_PANEL:
            SetPaneShown("overlays", !state_.show_overlays_panel, true);
            break;
        case ID_VIEW_AUDIO_PANEL:
            SetPaneShown("audio", !state_.show_audio_panel, true);
            break;
        case ID_VIEW_SCENES_PANEL:
            SetPaneShown("scenes", !state_.show_scenes_panel, true);
            break;
        case ID_VIEW_PC_ANALYTICS: ShowPcAnalyticsDialog(GetHWND(), wxGetInstance(), state_.output_folder); break;
        case ID_VIEW_LOG: ShowLogViewerDialog(GetHWND(), wxGetInstance()); break;
        case ID_THEME_DARK:
            state_.current_theme = "dark"; theme_ = GetBuiltinTheme("dark"); ApplyThemeColours();
            PersistSettings();
            break;
        case ID_THEME_LIGHT:
            state_.current_theme = "light"; theme_ = GetBuiltinTheme("light"); ApplyThemeColours();
            PersistSettings();
            break;
        // case ID_PERF_ULTRA:
        // case ID_PERF_TURBO:
        // case ID_PERF_BALANCED:
        case ID_SETTINGS_OPEN:
            if (ShowSettingsDialog(this, state_, theme_, lang_, rec_raw_) && rec_raw_) {
                lang_ = LanguageTable::Load(state_.current_language, "Assets\\L");
                ApplyLanguageText();

                rec_raw_->RefreshPreviewSettings();
                if (preview_panel_ && preview_panel_->InSnapshotMode() && !state_.disable_preview) {
                    preview_panel_->ExitSnapshotMode();
                }
                if (rec_raw_) rec_raw_->EndSnapshotEditing();
            }
            // Hotkeys live on a tab of this same dialog - re-apply them in
            // case they changed, same as the old (now-removed) "Advanced
            // Settings" entry used to do.
            if (hotkey_handle_) { hr_hk_stop(hotkey_handle_); hr_hk_destroy(hotkey_handle_); hotkey_handle_ = nullptr; }
            SetupHotkeys();
            // Level meter refresh rate (Settings > Audio) also lives on this dialog - resync the timer
            // so a change takes effect immediately instead of only after a restart.
            RestartLevelMeterTimer();
            // 2.4: mixer layout and "lock panel layout" are on that dialog too.
            if (audio_panel_) audio_panel_->ApplyMeterStyle();
            ApplyUiLock();
            if (auto *mb = GetMenuBar()) mb->Check(ID_VIEW_LOCK_UI, state_.ui_locked);
            // Instant Replay's on/off checkbox and buffer-size spinner also
            // live on this dialog - apply whichever way it changed. Calling
            // both Enable/Disable unconditionally is harmless either way:
            if (rec_) {
                if (state_.instant_replay_enabled) {
                    std::wstring err;
                    if (!rec_->EnableInstantReplay(err)) {
                        wxMessageBox(wxString(err.c_str()), "HomRec", wxOK | wxICON_WARNING, this);
                    }
                } else {
                    rec_->DisableInstantReplay();
                }
            }
            break;
        // ID_OVERLAYS_MANAGE removed along with overlay_manager.cpp's
        // ShowOverlayManager() -- see overlays_dock_panel.h.
        case ID_HELP_CHECK_UPDATES:
            OnCheckForUpdates();
            break;
        case ID_HELP_CONSOLE:
            // console_ is always non-null by this point now (constructed at startup so
            // cfg/autoexec.cfg has somewhere to print to - see plugins_->LoadAll() above) - this null-
            // check is just defensive leftover from when construction was fully lazy.
            if (!console_) console_ = std::make_unique<ConsoleWindow>(state_, rec_.get(), GetHWND(), plugins_.get());
            console_->Show(wxGetInstance());
            break;
        case ID_HELP_WELCOME: ShowWelcomeDialog(GetHWND(), wxGetInstance(), state_); break;
        case ID_HELP_ABOUT:
            wxMessageBox("HomRec " HR_APP_VERSION, "About", wxOK, this);
            break;
        default: break;
    }
}
