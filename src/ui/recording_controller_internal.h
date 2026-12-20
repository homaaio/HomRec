// recording_controller_internal.h - private to recording_controller.cpp and rc_*.cpp (the
// RecordingController implementation is split across those files). Not for use by other code.
// Helpers shared by more than one of those files, moved here unchanged from recording_controller.cpp;
// the only edit is `inline` so that every including .cpp can have them without unused-function warnings.
#pragma once

#include "recording_controller.h"
#include "window_picker_dialog.h"  // HR_ResolveCaptureWindow()
#include "../core/wgc_capture.h"      // 2.4: HrWgcSupported()/HrWgcProbeWindow()
#include "../utils/log.h"
#include "../utils/wgc_log.h"      // 7th pass: logs\wgc.log
#include "../utils/log_paths.h"    // logs\ffmpeg_ddagrab.log (+ progress file)
#include "../core/overlay_render.h"
#include "../utils/str_convert.h"   // HrVideoFormatExt() (2.4 container choice)
#include "../core/mf_encoder.h"      // in-process Media Foundation encoder (AppState::mf_encoder)
#include <cstdlib>                    // atoi() - AAC bitrate setting
#include <windows.h>  // Sleep() - CaptureSnapshotFrame()'s short wait for the first frame; also
                      // QueryFullProcessImageNameA (kernel32) - ResolveCaptureAppName()'s {app} lookup
#include <shellapi.h> // ShellExecuteW - RunPostRecordHook()'s "open_folder" mode
#include <vector>
#include <thread>
#include <exception>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <fstream>
#include <cstdio>     // FILE / _wfopen - SaveReplay()'s concat list
#include <functional>  // Start()'s Instant Replay resume-on-failure guard

extern "C" {
    // tools.cpp (wide-string API)
    int hr_check_ffmpeg(const wchar_t *hint, wchar_t *out, int out_len);
    int hr_probe_gpu(const wchar_t *ffpath, wchar_t *out_enc, int out_len);
    int hr_probe_encoder(const wchar_t *ffpath, const wchar_t *encoder, wchar_t *reason, int reason_len);
    int hr_probe_ddagrab(const wchar_t *ffpath);
    int hr_build_codec_args(const wchar_t *codec, int quality, int fps, int cpu_count,
                             wchar_t *out_buf, int buf_chars, const wchar_t *preset_override);
    int hr_build_codec_args_ex(const wchar_t *codec, int quality, int fps, int cpu_count,
                                int enc_w, int enc_h,
                                wchar_t *out_buf, int buf_chars, const wchar_t *preset_override,
                                const wchar_t *nvenc_preset);
    int hr_merge_av(const wchar_t *ffpath, const wchar_t *video_file, const wchar_t *audio_file,
                     double real_elapsed_sec, double av_start_skew_sec);
    // Same as hr_merge_av, plus (mp4_copy_path != null) writes the .mp4 copy in the same ffmpeg pass.
    int hr_merge_av_ex(const wchar_t *ffpath, const wchar_t *video_file, const wchar_t *audio_file,
                        double real_elapsed_sec, double av_start_skew_sec,
                        const wchar_t *mp4_copy_path, int *mp4_done);
    int hr_export_mp3(const wchar_t *ffpath, const wchar_t *wav_path, const wchar_t *mp3_path);
    int hr_concat_segments(const wchar_t *ffpath, const wchar_t *list_path, const wchar_t *out_path);
    // 2.4
    int hr_remux_copy(const wchar_t *ffpath, const wchar_t *in_path, const wchar_t *out_path);
    int hr_decode_audio_to_wav(const wchar_t *ffpath, const wchar_t *in_path, const wchar_t *wav_path);

    // ui_utils.cpp (narrow-string API - see README audit note: the core
    // is split between wide- and narrow-string exports depending on which
    // file it landed in; this class just calls each the way it expects).
    void hr_filename_from_template(const char *tmpl, const char *folder, const char *app_name, char *out, int out_len,
                                    const char *preset_name);
    void hr_filename_from_template_ex(const char *tmpl, const char *folder, const char *app_name, char *out, int out_len,
                                       const char *preset_name, const char *ext);
    int hr_make_output_dir(const char *path);
    int hr_path_exists(const char *path);
    float hr_file_size_mb(const char *path);
    int hr_get_free_disk_mb(const char *path, uint64_t *out_free_mb);

    // display_info.cpp
    void *hr_di_create();
    void hr_di_destroy(void *handle);
    void hr_di_refresh(void *handle);
    int hr_di_count(void *handle);
    int hr_di_get(void *handle, int index, int *x, int *y, int *w, int *h, float *dpi);
    int hr_di_primary(void *handle, int *x, int *y, int *w, int *h, float *dpi);

    // dxgi_capture.cpp - ResolveCaptureSize() maps the chosen monitor
    // (EnumDisplayMonitors order, see display_info.cpp) onto the DXGI
    // output index that actually duplicates that same monitor.
    int hr_dx_output_count(int adapter_idx);
    int hr_dx_output_desc(int adapter_idx, int output_idx, int *out_x, int *out_y,
                           int *out_w, int *out_h, char *name_buf, int name_buf_len);
    int hr_dx_output_adapter(int output_idx, unsigned int *vendor_id, char *name_buf, int name_buf_len);

    // capture_ctl.cpp
    void *hr_ctl_create();
    void hr_ctl_destroy(void *handle);
    void hr_ctl_set_callbacks(void *handle, void (*state_cb)(int), void (*stats_cb)(double, double, int));
    void hr_ctl_set_output_path(void *handle, const char *path);
    int hr_ctl_start(void *handle);
    double hr_ctl_stop(void *handle);
    int hr_ctl_pause_toggle(void *handle);
    int hr_ctl_get_state(const void *handle);
    double hr_ctl_get_elapsed_sec(const void *handle);
    int hr_ctl_get_frame_count(const void *handle);
    void hr_ctl_update_stats(void *handle, long long file_bytes);
    int hr_ctl_format_elapsed(const void *handle, char *buf, int buf_len);

    // pipeline.cpp
    void *hr_pl_create(int w, int h, int fps, intptr_t pipe_fd, int pv_w, int pv_h, int output_idx);
    // 2.4: one window via Windows.Graphics.Capture (nullptr if it can't be captured that way)
    void *hr_pl_create_window(int w, int h, int fps, intptr_t pipe_fd, int pv_w, int pv_h,
                              void *hwnd, int client_only, int draw_cursor, int smart, int fps_cap);
    // 7th pass: follow another window handle without rebuilding the pipeline / what the source is doing now
    int hr_pl_window_retarget(void *handle, void *hwnd);
    int hr_pl_window_mode(void *handle);
    void hr_pl_destroy(void *handle);
    int hr_pl_start(void *handle);
    void hr_pl_stop(void *handle);
    void hr_pl_pause(void *handle, int flag);
    int hr_pl_get_preview(void *handle, unsigned char *out_rgb, int *out_w, int *out_h);
    int hr_pl_get_preview_ex(void *handle, unsigned char *out_rgb, size_t out_cap,
                              int *out_w, int *out_h, int *out_native_w, int *out_native_h,
                              uint64_t *seq_io);
    uint64_t hr_pl_get_preview_seq(void *handle);
    int hr_pl_get_native_size(void *handle, int *out_w, int *out_h);
    void hr_pl_set_recording(void *handle, int active, intptr_t pipe_fd);
    void hr_pl_set_timestamped_pipe(void *handle, int fps);
    void hr_pl_set_mf_sink(void *handle, void *mf, int use_textures);
    void *hr_pl_get_d3d_device(void *handle);
    void hr_dx_set_mt_protect(int enabled);   // dxgi_capture.cpp
    void hr_pl_set_priority_boost(void *handle, int flag);
    void hr_pl_stats(void *handle, long long *out_frames, long long *out_drops, double *out_fps);
    void hr_pl_set_overlays(void *handle, const HrOverlayDesc *items, int count);
    void hr_pl_set_include_cursor(void *handle, int flag);
    void hr_pl_set_capture_rect(void *handle, int x, int y, int w, int h);
    void hr_pl_set_output_size(void *handle, int w, int h);
    void hr_pl_set_output_pixfmt(void *handle, int nv12);
    void hr_pl_set_gpu_convert(void *handle, int enabled);
    void hr_pl_set_gpu_overlay(void *handle, int enabled);
    void hr_pl_set_preview_fps(void *handle, int fps);
    void hr_pl_set_preview_size(void *handle, int pw, int ph);
    void hr_pl_set_fps(void *handle, int fps);
    void hr_pl_set_preview_needed(void *handle, int enabled);
    void hr_pl_set_preview_low(void *handle, int low);
    int hr_pl_end_recording_segment(void *handle, int timeout_ms);

    // ffmpeg_runner.cpp
    void *hr_ff_create();
    // ddagrab + overlays (ffmpeg_runner.cpp / overlay_feed.cpp)
    void hr_ff_set_overlay_input(void *handle, int w, int h, int fps);
    int hr_ff_overlay_pipe_active(const void *handle);
    intptr_t hr_ff_take_overlay_pipe(void *handle);
    void *hr_ovf_create(intptr_t pipe_handle, int w, int h, int fps);
    void hr_ovf_set_overlays(void *handle, const HrOverlayDesc *items, int count);
    void hr_ovf_set_current_fps(void *handle, double fps);
    int hr_ovf_state(const void *handle);
    void hr_ovf_destroy(void *handle);
    void hr_ff_destroy(void *handle);
    void hr_ff_set_ffmpeg_path(void *h, const char *path);
    void hr_ff_set_output_path(void *h, const char *path);
    void hr_ff_set_codec_args(void *h, const char *args);
    void hr_ff_set_extra_output_args(void *h, const char *args);
    void hr_ff_set_video_params(void *h, int w, int h2, int fps);
    void hr_ff_set_output_size(void *h, int out_w, int out_h);
    void hr_ff_set_pipe_input(void *h, int enable);
    void hr_ff_set_normal_priority(void *h, int enable);
    void hr_ff_set_flush_ms(void *h, int ms);   // crash-safe muxing (AppState::crash_safe), 0 = off
    // Opt-in (AppState::gpu_low_priority): ffmpeg child one GPU scheduling class below normal
    void hr_ff_set_gpu_low_priority(void *h, int enable);
    int  hr_ff_gpu_priority_applied(const void *h);
    // dxgi_capture.cpp: GPU scheduling class of a process (nullptr = HomRec itself), 0 idle / 1 below normal / 2 normal
    int  hr_gpu_sched_set_process(void *hProcess, int level);
    long hr_gpu_sched_last_status();   // NTSTATUS of the last hr_gpu_sched_set_process() call
    // dxgi_capture.cpp: screen activity probe for AppState::auto_pause_on_idle (own thread + own duplication;
    // started only while that option is on). read() = 1 while the probe can tell, 0 = unknown (treat as active).
    void *hr_dx_activity_start(int adapter_idx, int output_idx);
    void  hr_dx_activity_set_rect(void *h, int x, int y, int w, int h2);
    int   hr_dx_activity_read(void *h, unsigned long long *changed_px, unsigned long long *area_px);
    int   hr_dx_activity_diag(void *h, char *buf, int buf_len);   // which adapter/output, or which call failed (HRESULT)
    void  hr_dx_activity_stop(void *h);
    void hr_ff_set_gpu_capture(void *h, int enable, int output_idx, int off_x, int off_y,
                                int w, int h2, int draw_mouse);
    int hr_ff_start(void *handle);
    void hr_ff_set_capture_stdout(void *h, int enable);   // (hr_ff_read_stdout() is declared in replay_ram.h)
    intptr_t hr_ff_get_stdin_handle(void *handle);
    int hr_ff_stop_graceful(void *handle);
    int hr_ff_wait(void *handle, int timeout_ms);
    int hr_ff_is_running(const void *handle);
    double hr_ff_output_size_mb(const void *handle);
    // ddagrab diagnostics (ffmpeg_runner.cpp): stderr log, live frame count, exit code
    void hr_ff_set_diag_paths(void *h, const char *log_path, const char *progress_path);
    long long hr_ff_progress_frames(const void *handle);
    int hr_ff_read_log_tail(const void *handle, char *buf, int buf_len);
    int hr_ff_exit_code(const void *handle);
    void hr_ff_kill(void *handle);

    // audio.cpp
    int hr_audio_init();
    int hr_audio_start(float mic_vol, float sys_vol, int mic_mute, int sys_mute, const wchar_t *mic_device_id);
    void hr_audio_set_max_buffer_sec(int seconds);
    int hr_audio_snapshot_to_wav(const char *mic_wav_path, const char *sys_wav_path);
    // The newest window_ms only (0 = the whole rolling buffer)
    int hr_audio_snapshot_to_wav_ex(const char *mic_wav_path, const char *sys_wav_path, int window_ms);
    int hr_audio_stop(const char *mic_wav_path, const char *sys_wav_path);
    void hr_audio_set_volumes(float mic_vol, float sys_vol, int mic_mute, int sys_mute);
    void hr_audio_get_levels(int *out_mic, int *out_sys);
    void hr_audio_pause(int paused);
    void hr_audio_reset_buffers(const char *mic_wav_path, const char *sys_wav_path);
    void hr_audio_flush_buffered();
    int hr_audio_capture_to_wav(const char *mic_wav_path, const char *sys_wav_path);
    int hr_audio_mix_wav(const char *mic_path, const char *sys_path, const char *out_path);
    // 2.4 - extra Audio Mixer channels (another mic / browser / window / audio file)
    int  hr_audio_mix_wav_list(const char *inputs, const char *out_path);
    int  hr_audio_extra_add(int kind, const wchar_t *target, unsigned long pid, float vol, int mute);
    void hr_audio_extra_remove(int id);
    void hr_audio_extra_set_volume(int id, float vol, int mute);
    int  hr_audio_extra_level(int id);
    int  hr_audio_extra_status(int id);
    void hr_audio_extra_begin(const char *stem);
    int  hr_audio_extra_collect(char *out, int cap);
    void hr_audio_extra_shutdown();

    // In-process audio (audio.cpp / audio_pipe.cpp / ffmpeg_runner.cpp)
    int  hr_audio_live_prepare();
    int  hr_audio_live_start(void (*sink)(void *, const int16_t *, size_t), void *user, int out_rate, int head_ms);
    long long hr_audio_live_stop();
    int  hr_audio_live_active();
    void hr_audio_extra_begin_live();
    void hr_audio_extra_end_live();
    void hr_ff_set_audio_pipe(void *h, int rate_hz, int kbps);
    int  hr_ff_audio_pipe_active(const void *h);
    intptr_t hr_ff_take_audio_pipe(void *h);
    void *hr_apipe_open(intptr_t pipe_handle, int rate_hz);
    void hr_apipe_write(void *user, const int16_t *stereo, size_t frames);
    void hr_apipe_end_input(void *h);
    int  hr_apipe_finish(void *h, int timeout_ms);
    int  hr_apipe_failed(const void *h);
    int  hr_apipe_connected(const void *h);
    long long hr_apipe_frames_in(const void *h);
    void hr_apipe_destroy(void *h);
}

#include <cstdio> // remove()/rename() for temp WAV cleanup in Stop()

namespace {
// Shown when no ffmpeg.exe turns up. Says how to get one without leaving the program:
// 'hom' is bundled with HomRec and knows where the HomRec folder is.
constexpr const wchar_t *kFfmpegMissingMsg =
    L"FFmpeg not found.\n\n"
    L"Install the build made for HomRec: open the console (Ctrl+Shift+T) and run\n"
    L"    inwid hom install ffmpeg-hr\n\n"
    L"Or put ffmpeg.exe in the ffmpeg folder next to hr.exe.";

inline std::string NarrowFromWide(const std::wstring &w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), len, nullptr, nullptr);
    if (!s.empty() && s.back() == '\0') s.pop_back();
    return s;
}
inline std::wstring WideFromNarrow(const std::string &s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    if (!w.empty() && w.back() == L'\0') w.pop_back();
    return w;
}

// Std::remove()/std::rename() take an ANSI-codepage path on Windows, but every path in
// this file is UTF-8 - so a temp WAV inside an output folder with non-ASCII characters
// (e.g.
inline bool RemoveFileUtf8(const std::string &p) {
    return DeleteFileW(WideFromNarrow(p).c_str()) != 0;
}
inline bool RenameFileUtf8(const std::string &from, const std::string &to) {
    return MoveFileExW(WideFromNarrow(from).c_str(), WideFromNarrow(to).c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != 0;
}

// Crash-safe saving: ms between flushes to disk (AppState::flush_sec, 1..10), 0 = off.
inline int HrFlushMs(const AppState &st) {
    if (!st.crash_safe) return 0;
    const int s = st.flush_sec < 1 ? 1 : (st.flush_sec > 10 ? 10 : st.flush_sec);
    return s * 1000;
}

// "<video>.hrrec" sits next to a recording while it is being written and is removed after a clean stop.
// One left over at the next start means the app died mid-recording (see HrRecoverCrashed).
inline std::wstring HrMarkerPath(const std::wstring &video) { return video + L".hrrec"; }
inline void HrMarkerSet(const std::wstring &video) {
    HANDLE h = CreateFileW(HrMarkerPath(video).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}
inline void HrMarkerClear(const std::wstring &video) { DeleteFileW(HrMarkerPath(video).c_str()); }

inline void DeleteReplayDir(const std::wstring &dir) {
    if (dir.empty()) return;
    WIN32_FIND_DATAW fd;
    std::wstring pattern = dir + L"*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring name(fd.cFileName);
            if (name == L"." || name == L"..") continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue; // not expected; skip defensively
            DeleteFileW((dir + name).c_str());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir.c_str());
}
}

// One line with the "weak PC" switches that are really in effect for THIS recording. The benchmark run "(c) with
// gpu_low_priority=0" still logged "GPU priority lowered", i.e. it ran with the setting ON and the A/B test compared
// two identical runs - this line makes such a mix-up visible in homrec.log at a glance.
// How the capture pipeline feeds ffmpeg's stdin: 1 = raw frames, every timeline slot is written in full;
// 2 = timestamped (NUT) frames - a frame is only sent when the picture changed and ffmpeg repeats the previous one
// (AppState::skip_static_frames). Custom ffmpeg args that touch the filter chain / frame rate keep the raw pipe,
// because the timestamped pipe adds its own `-vf fps=...`.
static inline int HrPipeInputMode(const AppState &st) {
    if (!st.skip_static_frames) return 1;
    const std::string c = " " + st.custom_ffmpeg_args + " ";
    static const char *const kConflicts[] = {" -vf ", " -vf=", "-filter", " -r ", "-fps_mode", "-vsync", " -f nut"};
    for (const char *k : kConflicts)
        if (c.find(k) != std::string::npos) return 1;
    return 2;
}

// AAC bitrate (kbps) from Settings > Audio ("192k", "192", ...); 160 when it is empty or nonsense.
static inline int HrAacKbps(const std::string &s) {
    const int v = std::atoi(s.c_str());
    return (v >= 32 && v <= 512) ? v : 160;
}

// Custom ffmpeg arguments that choose streams / audio codecs would fight with the audio input and the -map the
// in-process audio path adds: such a recording keeps the old WAV + merge way.
static inline bool HrCustomArgsTouchAudio(const AppState &st) {
    if (st.custom_ffmpeg_args.empty()) return false;
    const std::string c = " " + st.custom_ffmpeg_args + " ";
    static const char *const kConflicts[] = {" -map", " -c:a", " -acodec", " -an ", " -b:a", " -i ", "-filter_complex", "-lavfi"};
    for (const char *k : kConflicts)
        if (c.find(k) != std::string::npos) return true;
    return false;
}

static inline std::string HrLowImpactFlagsLine(const AppState &st) {
    auto onoff = [](bool v) { return v ? "ON" : "off"; };
    return std::string("Recording: weak-PC switches in effect: gpu_low_priority=") + onoff(st.gpu_low_priority) +
           ", game_friendly_priority=" + onoff(st.game_friendly_priority) +
           ", qsv_low_power=" + onoff(st.qsv_low_power) +
           ", gpu_convert=" + onoff(st.gpu_convert) +
           ", gpu_overlay=" + onoff(st.gpu_overlay) +
           ", inproc_audio=" + onoff(st.inproc_audio) +
           ", skip_static_frames=" + onoff(HrPipeInputMode(st) == 2) +
           ", ddagrab=" + onoff(st.gpu_capture_ddagrab) + ".";
}

// Result of the immediate GPU-priority call on the ffmpeg child. A refusal right after CreateProcess is normal (the
// child has not opened its GPU yet) - ffmpeg_runner.cpp keeps retrying in the background and logs the final outcome.
static inline void HrLogFfmpegGpuPriorityStart(bool applied_now) {
    if (applied_now) {
        hr::log::info("Recording: ffmpeg GPU priority lowered (below normal) - the game gets the GPU first.");
        return;
    }
    char st_hex[16];
    std::snprintf(st_hex, sizeof(st_hex), "0x%08lX", (unsigned long)hr_gpu_sched_last_status());
    hr::log::info(std::string("Recording: ffmpeg GPU priority not accepted right after launch (NTSTATUS ") + st_hex +
                ") - retrying in the background for up to 8 s; the result follows in this log.");
}

// Turns ffmpeg's exit code into something a person can act on. A GUI app has no console, so
// "exit code -1073741819" alone tells the user nothing (see LogFfmpegDeathDetails()).
static inline std::string DescribeFfmpegExit(int code) {
    switch (code) {
    case -13:   // EACCES
        return "EACCES: no access to the output file or folder. Pick a folder inside your "
               "profile (Settings > Output folder), e.g. C:\\Users\\<you>\\Videos.";
    case -2:    // ENOENT
        return "ENOENT: file or folder not found. Create the output folder, or check that "
               "ffmpeg.exe is next to the HomRec executable.";
    case -22:   // EINVAL
        return "EINVAL: ffmpeg rejected an argument. Switch the codec to libx264 and clear "
               "Custom ffmpeg args.";
    case -28:   // ENOSPC
        return "ENOSPC: the disk is full.";
    case -32:   // EPIPE
        return "EPIPE: ffmpeg stopped reading frames - see the last ffmpeg output above.";
    case -40:   // ENOSYS
        return "ENOSYS: the hardware encoder is unavailable. NVENC needs NVIDIA driver 570.0+ "
               "(update the driver); QSV/AMF need matching hardware - or use libx264.";
    case -1073741819:   // 0xC0000005
        return "0xC0000005: access violation. Update the graphics driver, or switch to libx264.";
    case -1073741515:   // 0xC0000135
        return "0xC0000135: a DLL is missing next to ffmpeg.exe. Use a full ffmpeg build with "
               "its bin folder.";
    case -1073741795:   // 0xC000001D
        return "0xC000001D: this CPU does not support the instructions in this ffmpeg build.";
    default:
        return "";
    }
}

// Writes the reason an ffmpeg process died into homrec.log: its exit code plus the last lines of
// its stderr (only the full-GPU/ddagrab ffmpeg has a stderr log - see hr_ff_set_diag_paths()).
// A GUI app has no console, so before this the reason was simply lost.
static inline void LogFfmpegDeathDetails(void *ff, const std::string &what) {
    const int code = hr_ff_exit_code(ff);
    std::string msg = what + " - ffmpeg exit code " + std::to_string(code);
    std::string hint = DescribeFfmpegExit(code);
    char buf[4096] = {};
    const int n = hr_ff_read_log_tail(ff, buf, (int)sizeof(buf));
    if (n > 0) {
        std::string raw(buf, (size_t)n);
        for (char &c : raw) if (c == '\r') c = '\n';
        std::vector<std::string> lines;
        size_t from = 0;
        while (from < raw.size()) {
            size_t nl = raw.find('\n', from);
            std::string ln = raw.substr(from, nl == std::string::npos ? std::string::npos : nl - from);
            if (!ln.empty()) lines.push_back(ln);
            if (nl == std::string::npos) break;
            from = nl + 1;
        }
        // The exit code is only a guess (-2 prints as ENOENT even when NVENC failed to open), so when
        // ffmpeg's own stderr names a cause, that line is reported as the cause and replaces the hint.
        static const char *const kCauseMarkers[] = {
            "OpenEncodeSessionEx failed", "Driver does not support the required nvenc API version",
            "Cannot load nv", "No capable devices found", "InitializeEncoder failed",
            "Error while opening encoder", "Could not open encoder", "Error initializing output stream"
        };
        std::string cause;
        for (const std::string &ln : lines) {
            for (const char *m : kCauseMarkers) {
                if (ln.find(m) == std::string::npos) continue;
                if (!cause.empty()) cause += " | ";
                cause += ln;
                break;
            }
        }
        if (!cause.empty()) { msg += "; cause from ffmpeg: " + cause; hint.clear(); }
        const size_t keep = 10;
        const size_t first = lines.size() > keep ? lines.size() - keep : 0;
        msg += "; last ffmpeg output (logs\\ffmpeg_ddagrab.log): ";
        for (size_t i = first; i < lines.size(); ++i) {
            if (i > first) msg += " | ";
            msg += lines[i];
        }
    }
    if (!hint.empty()) msg += " - " + hint;
    hr::log::error(msg);
}
