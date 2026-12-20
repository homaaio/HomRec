#include "settings_registry.h"
#include "../utils/str_convert.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace {

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

// Small helpers so the table below reads as "field, key, section" instead
// of a wall of repeated lambda boilerplate for the common cases.
using Def = HrSettingsRegistry::SettingDef;

Def StrField(std::string key, std::string section, std::string AppState::*field,
             std::vector<std::string> aliases = {}, bool sensitive = false) {
    Def d;
    d.key = std::move(key);
    d.section = std::move(section);
    d.aliases = std::move(aliases);
    d.kind = HrSettingsRegistry::Kind::String;
    d.sensitive = sensitive;
    d.get = [field](const AppState &s) { return s.*field; };
    d.set = [field](AppState &s, const std::string &v) { s.*field = v; return true; };
    return d;
}

Def IntField(std::string key, std::string section, int AppState::*field,
             std::vector<std::string> aliases = {}) {
    Def d;
    d.key = std::move(key);
    d.section = std::move(section);
    d.aliases = std::move(aliases);
    d.kind = HrSettingsRegistry::Kind::Int;
    d.get = [field](const AppState &s) { return std::to_string(s.*field); };
    d.set = [field](AppState &s, const std::string &v) {
        if (v.empty()) return false;
        s.*field = atoi(v.c_str());
        return true;
    };
    return d;
}

Def DblField(std::string key, std::string section, double AppState::*field,
             std::vector<std::string> aliases = {}) {
    Def d;
    d.key = std::move(key);
    d.section = std::move(section);
    d.aliases = std::move(aliases);
    d.kind = HrSettingsRegistry::Kind::Double;
    d.get = [field](const AppState &s) { return std::to_string(s.*field); };
    d.set = [field](AppState &s, const std::string &v) {
        if (v.empty()) return false;
        s.*field = atof(v.c_str());
        return true;
    };
    return d;
}

Def BoolField(std::string key, std::string section, bool AppState::*field,
              std::vector<std::string> aliases = {}) {
    Def d;
    d.key = std::move(key);
    d.section = std::move(section);
    d.aliases = std::move(aliases);
    d.kind = HrSettingsRegistry::Kind::Bool;
    d.get = [field](const AppState &s) { return HrFromBool(s.*field); };
    d.set = [field](AppState &s, const std::string &v) { s.*field = HrToBool(v); return true; };
    return d;
}

} // namespace

namespace HrSettingsRegistry {

const std::vector<SettingDef> &All() {
    static const std::vector<SettingDef> kAll = [] {
        std::vector<SettingDef> v;

        // -- [identity] --------------------------------------------------
        v.push_back(StrField("language", "identity", &AppState::current_language));
        v.push_back(StrField("theme", "identity", &AppState::current_theme));
        v.push_back(StrField("ui_font", "identity", &AppState::ui_font));
        v.push_back(DblField("ui_scale", "identity", &AppState::ui_scale));

        // -- [storage] --
        v.push_back(StrField("settings_path", "storage", &AppState::settings_path));

        // -- [window] ------------------------------------------------------
        v.push_back(IntField("window_w", "window", &AppState::window_w));
        v.push_back(IntField("window_h", "window", &AppState::window_h));

        // -- [capture] -------------------------------------------------------
        v.push_back(StrField("output_folder", "capture", &AppState::output_folder));
        v.push_back(IntField("quality", "capture", &AppState::quality));
        v.push_back(IntField("target_fps", "capture", &AppState::target_fps));
        v.push_back(DblField("scale_factor", "capture", &AppState::scale_factor));
        {
            Def d;
            d.key = "resolution_mode"; d.section = "capture";
            d.kind = HrSettingsRegistry::Kind::Enum;
            d.get = [](const AppState &s) { return HrResolutionModeToStr(s.resolution_mode); };
            d.set = [](AppState &s, const std::string &v) { s.resolution_mode = HrResolutionModeFromStr(v); return true; };
            v.push_back(d);
        }
        v.push_back(IntField("resolution_w", "capture", &AppState::resolution_w));
        v.push_back(IntField("resolution_h", "capture", &AppState::resolution_h));
        {
            Def d;
            d.key = "recording_mode"; d.section = "capture";
            d.kind = HrSettingsRegistry::Kind::Enum;
            d.get = [](const AppState &s) { return HrRecordingModeToStr(s.recording_mode); };
            d.set = [](AppState &s, const std::string &v) { s.recording_mode = HrRecordingModeFromStr(v); return true; };
            v.push_back(d);
        }
        v.push_back(BoolField("show_summary", "capture", &AppState::show_summary));
        v.push_back(IntField("monitor_id", "capture", &AppState::monitor_id));
        {
            Def d;
            d.key = "capture_mode"; d.section = "capture";
            d.kind = HrSettingsRegistry::Kind::Enum;
            d.get = [](const AppState &s) { return HrCaptureModeToStr(s.capture_mode); };
            d.set = [](AppState &s, const std::string &v) { s.capture_mode = HrCaptureModeFromStr(v); return true; };
            v.push_back(d);
        }
        v.push_back(BoolField("desktop_visible", "capture", &AppState::desktop_visible));
        // 3.1: the Desktop (main) layer - deleted / position / size / locks / name (see app_state.h)
        v.push_back(BoolField("desktop_present", "capture", &AppState::desktop_present));
        v.push_back(IntField("desktop_x", "capture", &AppState::desktop_x));
        v.push_back(IntField("desktop_y", "capture", &AppState::desktop_y));
        v.push_back(IntField("desktop_w", "capture", &AppState::desktop_w));
        v.push_back(IntField("desktop_h", "capture", &AppState::desktop_h));
        v.push_back(BoolField("desktop_locked", "capture", &AppState::desktop_locked));
        v.push_back(BoolField("desktop_lock_aspect", "capture", &AppState::desktop_lock_aspect));
        v.push_back(StrField("desktop_name", "capture", &AppState::desktop_name));
        v.push_back(StrField("capture_window_title", "capture", &AppState::capture_window_title));
        // 2.4: how a selected window is captured / which part of it (see app_state.h)
        v.push_back(StrField("window_capture_method", "capture", &AppState::window_capture_method));
        v.push_back(StrField("window_capture_area", "capture", &AppState::window_capture_area));
        // 7th pass: capture source (Layers panel > Capture source...) - how the window is found again,
        // smart mode, FPS cap of the exact per-window capture (see app_state.h).
        v.push_back(StrField("capture_window_exe", "capture", &AppState::capture_window_exe));
        v.push_back(StrField("capture_window_class", "capture", &AppState::capture_window_class));
        v.push_back(BoolField("window_match_exe", "capture", &AppState::window_match_exe));
        v.push_back(BoolField("window_match_class", "capture", &AppState::window_match_class));
        v.push_back(BoolField("window_match_title", "capture", &AppState::window_match_title));
        v.push_back(StrField("window_title_mode", "capture", &AppState::window_title_mode));
        v.push_back(BoolField("window_follow_hwnd", "capture", &AppState::window_follow_hwnd));
        v.push_back(BoolField("window_capture_smart", "capture", &AppState::window_capture_smart));
        v.push_back(IntField("window_capture_fps_cap", "capture", &AppState::window_capture_fps_cap));
        v.push_back(IntField("region_x", "capture", &AppState::region_x));
        v.push_back(IntField("region_y", "capture", &AppState::region_y));
        v.push_back(IntField("region_w", "capture", &AppState::region_w));
        v.push_back(IntField("region_h", "capture", &AppState::region_h));
        v.push_back(IntField("preview_width", "capture", &AppState::preview_width));
        v.push_back(IntField("preview_height", "capture", &AppState::preview_height));
        v.push_back(IntField("preview_quality_pct", "capture", &AppState::preview_quality_pct));
        v.push_back(IntField("preview_fps", "capture", &AppState::preview_fps));
        v.push_back(BoolField("disable_preview", "capture", &AppState::disable_preview));
        v.push_back(BoolField("game_mode", "capture", &AppState::game_mode));

        // -- [video] ---------------------------------------------------------
        v.push_back(StrField("video_codec", "video", &AppState::video_codec));
        v.push_back(StrField("hw_accel", "video", &AppState::hw_accel));
        v.push_back(StrField("enc_preset", "video", &AppState::enc_preset));
        v.push_back(StrField("nvenc_preset", "video", &AppState::nvenc_preset));
        v.push_back(IntField("enc_crf", "video", &AppState::enc_crf));
        v.push_back(StrField("custom_ffmpeg_args", "video", &AppState::custom_ffmpeg_args, {}, /*sensitive=*/true));
        v.push_back(StrField("pix_fmt", "video", &AppState::pix_fmt));
        v.push_back(BoolField("gpu_convert", "video", &AppState::gpu_convert));
        v.push_back(BoolField("gpu_overlay", "video", &AppState::gpu_overlay, {"gpu_overlays"}));
        v.push_back(BoolField("skip_static_frames", "video", &AppState::skip_static_frames, {"vfr_pipe"}));
        v.push_back(BoolField("gpu_capture_ddagrab", "video", &AppState::gpu_capture_ddagrab));
        v.push_back(BoolField("ddagrab_pause", "video", &AppState::ddagrab_pause));
        v.push_back(BoolField("ddagrab_overlays", "video", &AppState::ddagrab_overlays));
        v.push_back(BoolField("mf_encoder", "video", &AppState::mf_encoder, {"media_foundation"}));
        v.push_back(BoolField("mf_gpu_texture", "video", &AppState::mf_gpu_texture));
        v.push_back(BoolField("game_friendly_priority", "video", &AppState::game_friendly_priority,
                              {"game_priority"}));
        v.push_back(BoolField("qsv_low_power", "video", &AppState::qsv_low_power, {"low_power"}));
        v.push_back(BoolField("gpu_low_priority", "video", &AppState::gpu_low_priority, {"low_gpu_priority"}));
        v.push_back(BoolField("crash_safe", "video", &AppState::crash_safe));
        v.push_back(IntField("flush_sec", "video", &AppState::flush_sec));
        {
            Def d;
            d.key = "video_format"; d.section = "video";
            d.kind = HrSettingsRegistry::Kind::Enum;
            d.get = [](const AppState &s) { return HrVideoFormatToStr(s.video_format); };
            d.set = [](AppState &s, const std::string &v) { s.video_format = HrVideoFormatFromStr(v); return true; };
            v.push_back(d);
        }

        // -- [audio] ---------------------------------------------------------
        // Registered here (not next to the [video] encoder switches) so the writer emits one
        // [audio] block instead of splitting [video]/[audio] into two blocks each.
        v.push_back(BoolField("inproc_audio", "audio", &AppState::inproc_audio, {"live_audio"}));
        v.push_back(IntField("audio_sample_rate", "audio", &AppState::audio_sample_rate));
        v.push_back(StrField("audio_aac_bitrate", "audio", &AppState::audio_aac_bitrate));
        v.push_back(IntField("audio_out_channels", "audio", &AppState::audio_out_channels));
        v.push_back(BoolField("separate_audio_mp3", "audio", &AppState::separate_audio_mp3));
        v.push_back(IntField("level_meter_fps", "audio", &AppState::level_meter_fps));
        v.push_back(StrField("mic_device_id", "audio", &AppState::mic_device_id));
        // 2.4: "horizontal" | "vertical" level-meter / fader layout of the Audio Mixer
        v.push_back(StrField("audio_meter_style", "audio", &AppState::audio_meter_style));
        v.push_back(BoolField("audio_mic_removed", "audio", &AppState::audio_mic_removed));
        v.push_back(BoolField("audio_sys_removed", "audio", &AppState::audio_sys_removed));

        // -- [hotkeys] -------------------------------------------------------
        v.push_back(StrField("hotkey_start_stop", "hotkeys", &AppState::hotkey_start_stop));
        v.push_back(StrField("hotkey_pause", "hotkeys", &AppState::hotkey_pause));
        v.push_back(StrField("hotkey_fullscreen", "hotkeys", &AppState::hotkey_fullscreen));
        v.push_back(StrField("hotkey_save_replay", "hotkeys", &AppState::hotkey_save_replay));

        // -- [recording_extra] -------------------------------------------------
        v.push_back(StrField("filename_template", "recording_extra", &AppState::filename_template));
        v.push_back(IntField("auto_stop_min", "recording_extra", &AppState::auto_stop_min));
        v.push_back(IntField("replay_buffer_sec", "recording_extra", &AppState::replay_buffer_sec));
        v.push_back(BoolField("replay_in_ram", "recording_extra", &AppState::replay_in_ram, {"replay_ram"}));
        v.push_back(IntField("replay_ram_mb", "recording_extra", &AppState::replay_ram_mb));
        v.push_back(BoolField("instant_replay_enabled", "recording_extra", &AppState::instant_replay_enabled));
        v.push_back(StrField("active_preset_name", "recording_extra", &AppState::active_preset_name));
        v.push_back(StrField("auto_capture_exe", "recording_extra", &AppState::auto_capture_exe));
        v.push_back(BoolField("scheduled_start_enabled", "recording_extra", &AppState::scheduled_start_enabled));
        v.push_back(StrField("scheduled_start_time", "recording_extra", &AppState::scheduled_start_time));
        v.push_back(BoolField("auto_pause_on_silence", "recording_extra", &AppState::auto_pause_on_silence));
        v.push_back(DblField("silence_threshold_db", "recording_extra", &AppState::silence_threshold_db));
        v.push_back(IntField("silence_duration_sec", "recording_extra", &AppState::silence_duration_sec));
        v.push_back(BoolField("auto_pause_on_idle", "recording_extra", &AppState::auto_pause_on_idle,
                              {"action_detection", "record_on_motion"}));
        v.push_back(IntField("idle_duration_sec", "recording_extra", &AppState::idle_duration_sec));
        v.push_back(DblField("idle_threshold_pct", "recording_extra", &AppState::idle_threshold_pct));
        v.push_back(BoolField("post_record_hook_enabled", "recording_extra", &AppState::post_record_hook_enabled));
        {
            Def d;
            d.key = "post_record_hook_type"; d.section = "recording_extra";
            d.kind = HrSettingsRegistry::Kind::Enum;
            d.get = [](const AppState &s) { return HrPostRecordHookTypeToStr(s.post_record_hook_type); };
            d.set = [](AppState &s, const std::string &v) { s.post_record_hook_type = HrPostRecordHookTypeFromStr(v); return true; };
            v.push_back(d);
        }
        v.push_back(StrField("post_record_hook_path", "recording_extra", &AppState::post_record_hook_path, {}, /*sensitive=*/true));

        // -- [ui_toggles] ------------------------------------------------------
        v.push_back(BoolField("always_on_top", "ui_toggles", &AppState::always_on_top));
        // alias: lua_api.cpp's old plugin-facing name was "minimize_tray".
        v.push_back(BoolField("minimize_to_tray", "ui_toggles", &AppState::minimize_to_tray, {"minimize_tray"}));
        // alias: old plugin-facing name was "countdown".
        v.push_back(BoolField("countdown_enabled", "ui_toggles", &AppState::countdown_enabled, {"countdown"}));
        // alias: old plugin-facing name was "timestamp".
        v.push_back(BoolField("timestamp_enabled", "ui_toggles", &AppState::timestamp_enabled, {"timestamp"}));
        // alias: old plugin-facing name was "cursor".
        v.push_back(BoolField("cursor_enabled", "ui_toggles", &AppState::cursor_enabled, {"cursor"}));
        v.push_back(BoolField("show_audio_panel", "ui_toggles", &AppState::show_audio_panel));
        v.push_back(BoolField("show_overlays_panel", "ui_toggles", &AppState::show_overlays_panel));
        v.push_back(BoolField("show_scenes_panel", "ui_toggles", &AppState::show_scenes_panel));
        v.push_back(BoolField("show_update_button", "ui_toggles", &AppState::show_update_button, {"update_button"}));
        v.push_back(BoolField("notify_sound", "ui_toggles", &AppState::notify_sound));
        v.push_back(BoolField("notify_flash", "ui_toggles", &AppState::notify_flash));
        v.push_back(BoolField("hint_no_overlay", "ui_toggles", &AppState::hint_no_overlay));
        v.push_back(BoolField("console_hom_log", "ui_toggles", &AppState::console_hom_log, {"hom_log"}));
        v.push_back(BoolField("console_history_save", "ui_toggles", &AppState::console_history_save, {"history_save"}));
        v.push_back(BoolField("cmd_sound", "ui_toggles", &AppState::cmd_sound, {"cmd-sound"}));
        v.push_back(BoolField("ui_locked", "ui_toggles", &AppState::ui_locked, {"lock_ui", "ui_lock"}));
        v.push_back(StrField("ui_layout", "ui_toggles", &AppState::ui_layout));

        // -- [security] --------------------------------------------------------
        v.push_back(BoolField("system_logging_enabled", "security", &AppState::system_logging_enabled));
        v.push_back(BoolField("plugin_logging_enabled", "security", &AppState::plugin_logging_enabled));
        v.push_back(BoolField("wgc_logging_enabled", "security", &AppState::wgc_logging_enabled));

        v.push_back(BoolField("desktop_shortcut_enabled", "system", &AppState::desktop_shortcut_enabled));
        v.push_back(StrField("desktop_shortcut_path", "system", &AppState::desktop_shortcut_path));
        v.push_back(BoolField("autostart_enabled", "system", &AppState::autostart_enabled));

        return v;
    }();
    return kAll;
}

const SettingDef *Find(const std::string &key) {
    std::string k = ToLowerAscii(key);
    for (const auto &def : All()) {
        if (def.key == k) return &def;
        for (const auto &alias : def.aliases) {
            if (alias == k) return &def;
        }
    }
    return nullptr;
}

} // namespace HrSettingsRegistry
