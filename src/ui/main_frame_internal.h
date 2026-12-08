// main_frame_internal.h - private to main_frame.cpp and main_frame_*.cpp (the HomRecMainFrame / PreviewPanel
// implementation is split across those files). Not for use by other code.
// Includes and helpers shared by more than one of those files, moved here unchanged from main_frame.cpp;
// the only edit is `inline` so that every including .cpp can have them without unused-function warnings.
#pragma once

#include "main_frame.h"
#include "version.h"
#include "settings_dialog.h"
#include "preset_dialog.h"
// (overlay_manager.h removed - see overlays_dock_panel.h)
#include "welcome_dialog.h"
#include "overlay_editor_dialog.h"
#include "pc_analytics_dialog.h"
#include "log_viewer_dialog.h"
#include "window_picker_dialog.h"
#include "capture_source_dialog.h"
#include "overlay_geometry.h"
#include "hide_window_dialog.h"
#include "custom_messagebox.h"
#include "hrc_config.h"
#include "win32_theme.h"
#include "../utils/log.h"
#include "../utils/str_convert.h"   // HrCaptureModeToStr() for the picker log line
#include "../utils/pc_log.h"
#include "../utils/plugin_log.h"
#include "../utils/wgc_log.h"
#include "../utils/update.h"
#include <chrono>
#include <wx/dcbuffer.h>
#include <wx/accel.h>
#include <wx/msw/private.h>
#include <wx/filedlg.h>
#include <wx/display.h>
#include <wx/wrapsizer.h>
#include <thread>
#include <tlhelp32.h>
#include <atomic>
#include <sstream>
#include <wx/msgdlg.h>
#include <wx/textdlg.h>
#include <wx/progdlg.h>
#include <functional>
#include <algorithm>
#include <string>
#include <cctype>
#include <cstring>
#include <cmath>
#include <ctime>

extern "C" {
    void *hr_hk_create();
    void hr_hk_destroy(void *handle);
    void hr_hk_set_callbacks(void *handle, void (*start_stop)(), void (*pause)(), void (*fullscreen)(), void (*save_replay)());
    void hr_hk_configure(void *handle, const char *start_stop_str, const char *pause_str, const char *fullscreen_str, const char *save_replay_str);
    int hr_hk_start(void *handle);
    void hr_hk_stop(void *handle);
    // Custom action hotkeys - see hotkey.cpp's own doc comment on these.
    void hr_hk_set_custom_callback(void *handle, void (*cb)(int id));
    void hr_hk_clear_custom(void *handle);
    int hr_hk_add_custom(void *handle, int id, const char *keystring);

    void *hr_settings_create();
    void hr_settings_destroy(void *handle);
    int hr_settings_load(void *handle, const char *path);
    const char *hr_settings_get_output_folder(const void *h);
    int hr_settings_get_quality(const void *h);
    int hr_settings_get_fps(const void *h);
    int hr_settings_get_monitor(const void *h);
    int hr_settings_get_resolution_pct(const void *h);
    int hr_settings_get_resolution_mode(const void *h);
    int hr_settings_get_resolution_w(const void *h);
    int hr_settings_get_resolution_h(const void *h);
    int hr_settings_get_preview_quality_pct(const void *h);
    int hr_settings_get_preview_fps(const void *h);
    const char *hr_settings_get_codec(const void *h);
    const char *hr_settings_get_theme(const void *h);
    int hr_settings_get_flag(const void *h, const char *name);
    // The set_*/save side of this API is no longer used here -
    // PersistSettings() (this file) and HrcConfig::Save (hrc_config.h) replace it.

    // dxgi_capture.cpp - one-shot GPU vendor probe, used only on a
    // genuine first launch (see the first_launch branch below) to pick a
    // sane default encoder instead of always defaulting to software libx264.
    int hr_dx_recommend_codec(char *out_buf, int buf_chars);
}

namespace {
// UTF-8 -> UTF-16, for handing lang_.Get()'s narrow strings and
// state_.output_folder to the raw-Win32 dialogs in this file (custom
// messagebox, etc.) that take std::wstring.
inline std::wstring WideFromNarrow(const std::string &s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    return w;
}
}

// "Fullscreen\tF11" style menu text. The fullscreen key is a window-local accelerator (it works
// only while HomRec has focus - it used to be a system-wide hotkey that stole F11 from every
// other program). Spaces are dropped ("Ctrl + F" -> "Ctrl+F"); a binding wx can't parse as an
// accelerator (e.g. one using Win) just leaves the item without a shortcut.
static inline wxString HrFullscreenMenuText(const wxString &label, const std::string &keys) {
    std::string k;
    for (char c : keys)
        if (!std::isspace(static_cast<unsigned char>(c))) k += c;
    if (k.empty()) return label;
    const wxString wk = wxString::FromUTF8(k);
    wxAcceleratorEntry probe;
    if (!probe.FromString(wk)) return label;
    return label + "\t" + wk;
}
