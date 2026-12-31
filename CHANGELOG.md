welcome to changelog :D

[Version 3.1.8] - 2027-01-04

### Added

- **[Linux] Sound in recordings (`hr` and `homrec start`):** one source through ffmpeg's PulseAudio input (PipeWire
  through `pipewire-pulse`): desktop audio, or the microphone when desktop audio is off or missing. `homrec start` has
  `--mic` and `--no-audio`. Mic and desktop are not mixed yet. An idle sound server can delay the start of the capture
  by up to 2 s; the `hr` clock and `--seconds` count from the real start, and `hr` shows "Starting..." until then.
- **[Linux] Start / Stop in the `hr` window (X11 only):** records the whole X screen through ffmpeg
  `x11grab`. Uses the FPS, quality, encoder preset, resolution, cursor, output folder and format settings ("mp4 + mkv"
  writes the `.mkv` only) and the Start/Stop hotkey. No pause, preview, countdown or monitor choice yet.

### Fixed

- **[Linux] `hr` did not compile** (`console.cpp`: `Lower` resolved to `wxWindow::Lower`; `main_frame.cpp`: missing
  `wx/dcbuffer.h`).
- **[Linux] `scripts/linux/build.sh` started an unlimited number of compile jobs** and ran out of memory on a 1-core,
  3 GB machine; it now uses `nproc`.
- **[Linux] ffmpeg kept recording after `hr` or `homrec start` was killed;** it now gets SIGINT when the parent dies.

### Changed

- **The `.mp4` copy of "mp4 + mkv" recordings no longer uses `+faststart`**, so ffmpeg writes it once instead of
  twice. Offline test (ffmpeg 6.1.1, Linux, ext4, 363 MB mkv, 5 runs each, fsync included): bytes written
  727 -> 363 MB, median time 626 -> 536 ms. Windows 11, SSD, 325 MB mp4, 2 warm runs each: 367-370 ms with faststart,
  268-311 ms without. The index (`moov`) is now at the end of the
  file, which matters for a web server that cannot serve byte ranges.

### Fixed
- **Writer state is logged when a segment's pipe is not closed in time:** queued frame count and whether the writer
  thread has exited.

[Version 3.1.7] - 2026-12-29

### Changed

- **The developer console works as a terminal:** one text surface with a `$ ` prompt.
  No input while a command is running, Ctrl+C stops a running `hom` command or drops the typed
  line, Ctrl+L clears the screen, Ctrl+U deletes to the start of the line, right click copies or pastes.
- **Default NVENC preset is p2, was p4** (`nvenc_preset`). Same offline test with a gameplay clip at quality 70:
  encoder utilisation 17.5 -> 10.7 % at the same video clock, file 14.22 -> 14.72 MB, SSIM 0.97496 -> 0.97473.
  At quality 100: 17.8 -> 11.3 %, 23.64 -> 24.30 MB, SSIM 0.97776 -> 0.97755. In HomRec itself (120 s at 1080p60,
  quality 100, same clip on screen, preset forced by config, one run each): GPU Encode 41.6 -> 29.0 %, file
  10.2 -> 10.8 MB, CPU and process memory about the same; video clock not recorded. A saved `nvenc_preset=p4`
  overrides the new default. hevc_nvenc and av1_nvenc were not measured.

### Added

- **Update button:** label in the bottom bar that runs the same flow as Help > Check for Updates. New setting `show_update_button` (default true, alias update_button).

### Fixed
- **Paused ddagrab recordings were not joined:** `hr_concat_segments()` returns 1 on success, but
  `JoinDdagrabSegments()` treated a non-zero result as failure, deleted the joined file and kept only the first piece
  as the output (the others stayed next to it as `.partN` files).
- **Fixed time limits on whole-file jobs:** MP3 export (120 s), `.mp4` copy (10 min) and audio decode (5 min) now add
  500 ms per MB of input, up to 6 h. Joining pieces is limited to 30 min instead of 3 min.
- **No ffmpeg error text for normal recordings:** only the full-GPU (ddagrab) ffmpeg had a stderr log. The pipe
  recording's ffmpeg now writes warnings and errors to `logs/ffmpeg_pipe.log`, and its last lines appear in
  `homrec.log` if it dies mid-recording.
- **h264_nvenc, static screen:** the `fps` filter now runs after `hwupload`, so duplicated frames are not uploaded
  again. Offline ffmpeg test on an RTX 3050 Ti Laptop (10 s 1080p60, input at 2 fps, median of 2 runs): ffmpeg peak
  memory 296 -> 187 MB, CPU time 1.35 -> 0.23 s, same output size. Moving input: same size and SSIM. Not measured in
  the app.
- **Writer thread start/stop race:** the thread no longer sets its "running" flag again after it starts.
- **Conversion worker pool:** a first job smaller than 640x480 no longer leaves the pool single-threaded afterwards.
- **Auto-pause on idle never paused on any PC:** the screen was watched by a second desktop duplication of the same
  monitor, opened next to the capture's own. Windows allows one duplication per monitor and process, so it failed with
  `DuplicateOutput failed 0x80070057` (E_INVALIDARG) and the log said `no screen signal from the probe` once a minute.
  Seen in a user's log: one Intel UHD 600 laptop, 0x80070057 on every recording for a month. The changed-area count now
  happens inside the capture (`dx_acquire`) on the frames it receives anyway, and while the recording is paused the
  capture thread keeps receiving and discarding frames (`hr_dx_activity_drain`) so the screen waking up is noticed.
  The old probe thread and `hr_dx_activity_start/stop/diag` are removed. The log line now shows how many frames were
  counted and how many came without change rectangles. Window capture (Windows.Graphics.Capture) and full-GPU
  (ddagrab) capture are still not supported, as before.

[Version 3.1.6] - 2026-12-20

### Added
- **Plugin hook arguments:** `on_recording_stop(path)` and `on_replay_saved(path)` now provide the saved file path to plugins.

### Fixed
- **CLI recording settings:** `homrec start` never applied "Cursor", "GPU colour conversion" and "GPU overlays" to the
  capture pipeline; they were only set by the main window's preview timer, which the CLI does not have. The pipeline
  defaults (cursor off, GPU conversion off) were used whatever `homrec.hrc` said. `Start()` now applies the three values
  once right after the pipeline is created, the same expressions `SyncOverlays()` uses. Found by reading the code after
  a load test never logged the gpu_convert line.
  are not comparable with later ones (`config_sha256` is the same, behaviour is not).
  - **Link error `undefined reference to hr_dx_output_adapter`:** the function was declared and called (the "display is on a
  different GPU than the encoder" check in `TryStartDdagrab`) but not defined anywhere in the source. Added it to
  `src/core/dxgi_capture.cpp`: it returns the vendor id and name of the first adapter that has the given DXGI output.
  Not checked: not linked or run yet; the behaviour is my reading of the call site, not tested on a hybrid-GPU PC.
- **Fixed auto-pause for multi-GPU setups:** the idle screen probe now checks the requested adapter/output, then
  searches other adapters for the monitor at the same desktop position. Reported on a laptop with an external monitor.
- **Linux recording reliability:** Install signal handlers before starting ffmpeg and wait up to 5 s for its output file
  before stopping it, preventing orphaned recordings and incomplete MP4s on Ctrl+C or short `--seconds` runs.
  `--fps` and `--seconds` now reject non-integers and values outside the `int` range. Verified with Xvfb: five
  1-second recordings are playable, Ctrl+C saves cleanly with no leftover ffmpeg, and six invalid inputs return clear
  errors.
- internal: `scripts/tests/test_x11_record.cpp` now waits for the output file before sending SIGINT, avoiding a cold-start
  race. All 11 Linux test suites pass with ASan and UBSan.

### Changed
- **h264_nvenc recordings use the D3D11 input path:** when an NVIDIA adapter is present, the NV12 frames are
  uploaded to it (`d3d11va`, `hwupload`) instead of the CUDA input path. Live 120 s static + TF2 test: ffmpeg
  peak WS 198/214 -> 105/110 MB, private 327/345 -> 214/217 MB, same args otherwise, 1x speed, colour tags
  `tv`/`smpte170m` (now also primaries/transfer). A one-frame preflight falls back to the previous CUDA args if
  the device/encoder combination fails. hevc_nvenc/av1_nvenc and ddagrab are unchanged. See `logs/perf/phase3/report.md`.
- **Load test: GPU counters per adapter (`tools/perf_sample.ps1`, `tools/perf_test.py`):** every GPU Engine counter
  instance name contains the adapter's `<luid>_<phys_N>`, so the sampler now repeats the `homrec_gpu`, `ffmpeg_gpu`,
  `app_gpu` and `proc_gpu_encode` sums once per adapter and appends columns such as
  `homrec_gpu_luid_0x00000000_0x0000aa2a_phys_0` after the existing ones, which keep their names and meaning. The
  LUID → adapter name / vendor / "drives the desktop" map is read from DXGI at start-up (PowerShell cannot call DXGI
  COM methods itself, so the calls are in a small C# type compiled by `Add-Type`), written next to the CSV as
  `<name>.adapters.json`, and copied into `run.json` as `gpu_adapters` together with per-adapter average / p95 / max
  statistics. Checked in one 60 s `h264_nvenc` run on the development laptop: all of homrec's GPU counters were on the
  Intel UHD adapter that drives `\\.\DISPLAY1` (23.25 % average), all of ffmpeg's on the RTX 3050 Ti that has no
  outputs (71.9 %), the Microsoft Basic Render Driver stayed at 0, and the existing columns keep their names, order
  and meaning. Runs recorded before this change have no per-adapter columns and no `gpu_adapters` in `run.json`.
- internal: added a Windows CI workflow (`windows-ci.yml`), `CMakePresets.json`, `.clang-format` and `.editorconfig`;
  `LUA_LIB_DIR` falls back to the MSYS2 `lib` folder when `C:/lua54/lib` does not exist. No user-visible change.
- internal: `HrLog::Info/Warn/Error/Write` renamed to `hr::log::info/warn/error/write` (314 call sites in 24 files); the old
  names remain as forwarding inline functions in `utils/log.h` until open branches have moved. Log output is unchanged.
  Checked: the Linux-buildable sources compile and all 11 `scripts/linux/test.sh` suites pass.
- internal: `docs/smth.html` (the "Page Not Available" page) renamed to `docs/404.html`; removed the unused `ID_AUDIO_CLOSE`.
- internal: `src/ui/recording_controller.cpp` (3642 lines) split into `recording_controller.cpp` plus `rc_start.cpp`, `rc_stop.cpp`,
  `rc_preview.cpp`, `rc_replay.cpp`, `rc_overlays.cpp`, `rc_capture_size.cpp`; the helpers they share are in the private
  `recording_controller_internal.h` (moved unchanged, `inline` added). No logic change, no user-visible change.
  Checked: every original line appears once in the new files, each member function is defined once, braces balance.
- internal: `src/ui/main_frame.cpp` (3216 lines) split into `main_frame.cpp` plus `main_frame_preview.cpp` (PreviewPanel),
  `main_frame_menu.cpp` (BuildMenuBar, OnMenu) and `main_frame_recording.cpp` (DoStart/DoStop/OnRecordingFinalized and
  neighbours); shared includes and two helpers are in the private `main_frame_internal.h`. The hotkey code was NOT split out:
  it shares `g_frame` and the `EVT_*` event types with the constructor. No logic change, no user-visible change.
  Checked: every original line appears once in the new files, each member function is defined once, braces balance.
    
- internal: `src/core/pipeline.cpp` (2836 lines) split into `pipeline.cpp` (the `hr_pl_*` C API), `pipeline_writer.cpp`
  (`Pipeline::write_pipe`, `writer_loop`, `update_preview`) and `pipeline_capture.cpp` (`Pipeline::capture_loop`); the `Pipeline`
  struct and the helpers they share are in the private `pipeline_internal.h` (moved unchanged; `inline` in place of `static`,
  and the four member functions are declared in the struct and defined out of line). No logic change, no user-visible change.
- internal: `src/ui/console_window.cpp` (1933 lines) split into `console_window.cpp` (window, output, history, command dispatch),
  `console_commands.cpp` (the built-in commands), `console_hom.cpp` (`hom` and its output queue) and `console_system.cpp`
  (`sec`/`secui`/`secp`, `rmsystemfiles`, `rmselfapp`). Helpers used by more than one file are in the private
  `console_window_internal.h` (`inline`); helpers used by one file moved into that file. No logic change.
  Checked: every original line appears once (only the `inline` edits and file headers are new), the four files compile with
  x86_64-w64-mingw32-g++ 13.2 (`-Wall -Wextra`) with only the `MEMORYSTATUSEX`/`STARTUPINFOW` initializer warnings the old file had.
- internal: `src/core/audio_extra.inc` is now a real `audio_extra.cpp` instead of being `#include`d into `audio.cpp`. The WAV helpers,
  `WasapiStream` and the device lookup moved from the top of `audio.cpp` to the private `audio_internal.h`; the `hrx::Extra` struct,
  its list/mutex/recording flag and `find_extra_locked()` to `audio_extra.h` (`inline` in place of `static`). `extra_on_pause()` and
  `extra_flush()` lost `static` and are declared in `audio_extra.h`. No logic change.
  Checked: every original line appears once (plus the intended edits), both files compile with no warnings (same as before),
  `audio.o` needs exactly `extra_on_pause`, `extra_flush` and `hr_audio_extra_end_live` from `audio_extra.o`, no duplicate
  definitions.

[Version 3.1.5] - 2026-11-28

### Changed
- **ddagrab failure log:** when the ddagrab ffmpeg dies, `homrec.log` now prints the line(s) from ffmpeg's own stderr that
  name the cause (e.g. `OpenEncodeSessionEx failed`) as `cause from ffmpeg: ...`. The generic hint chosen from the exit
  code (for -2 it said "ENOENT: create the output folder / check ffmpeg.exe") is only printed when no such line is found,
  because the exit code alone proved misleading when NVENC failed to open. The list of recognised lines is a guess from
  ffmpeg's usual NVENC messages. Tried against a real failing NVENC start (`OpenEncodeSessionEx failed: no encode
  device`): the cause line is printed and the ENOENT hint is gone.
- **gpu_convert log:** when `gpu_convert` is ON but the GPU colour-conversion path is not used, the capture log now says
  why, once per recording (`GPU colour conversion is ON in settings but not used: ...`): window capture, an overlay that
  needs the BGRA frame, a software encoder (I420), or an unusable capture/encode size. Log line only; the behaviour is
  unchanged. Not seen firing yet: in `homrec` (CLI) recordings the setting never reached the pipeline (fixed
  in 3.1.6), so those load tests show 0 "GPU NV12 frames" whatever the config says.
- **Load test (`tools/perf_test.py`, `tools/perf_sample.ps1`):** `run.json` now records `fps` (target_fps from the .hrc) and
  `pipeline` (`ddagrab`, `fallback`, `mixed` or `unknown`, read from the homrec log). `summary.md` and the console say
  "NOT COMPARABLE" and print no deltas when fps or pipeline differ or cannot be verified (older runs have neither field),
  or when `config_sha256` differs; `--allow-config-diff` keeps the comparison for a run that tests a config change.
  `samples.csv` has new columns `homrec_gpu`, `ffmpeg_gpu`, `app_gpu`, `proc_gpu_encode`: GPU engine utilisation summed over
  the engine instances of those processes only, shown in the summary as homrec/ffmpeg GPU next to the system-wide figures.
  Checked in one 300 s run on Windows: `homrec_gpu`, `ffmpeg_gpu` and `proc_gpu_encode` are filled; `app_gpu` is 0 while
  `hr.exe` is not running.

### Fixed
- **ffmpeg memory with NVENC:** with the same `homrec.hrc`, the ffmpeg process held about 300 MB while recording
  (about 175 MB in 3.1.2; `hr.exe` itself was unchanged at about 22 MB). The cause is B-frames in the NVENC mode
  `p5 / tune hq / vbr` (`src/core/tools.cpp`). `-bf 0` is now added to the NVENC encoder arguments. Measured with
  ffmpeg 8.0.1 on its own (synthetic 1080p60 source, same arguments otherwise): 326 MB with B-frames, 198 MB with
  `-bf 0`. Measured inside HomRec (300 s load test, 1080p60, h264_nvenc): process memory avg 365.88 MB -> 240.99 MB (-124.89 MB),
  B-frames in the file 13404 of 18073 -> 0 of 18042; the two runs differ in config and desktop activity. Without B-frames the encoder compresses somewhat less
  efficiently; the effect on file size and on GPU load was not measured.

[Version 3.1.4] - 2026-11-25

## Fixed
- **Output folder:** on a first start the default folder `recordings` was not created and Start failed with "Output folder
  doesn't exist and couldn't be created" (the relative path was passed to a call that needs a full path). It is now
  resolved to a full path first. Not yet built or tested.
- **Capture failure log:** when the capture pipeline cannot start, the log now also lists every DXGI adapter with its
  outputs (`DXGI layout ...`). Diagnostics only; the 0x887A0004 failure itself is not fixed.

[Version 3.1.3] - 2026-11-23

### Changed
- **Full-GPU capture (ddagrab)** is now ON by default (`gpu_capture_ddagrab=1`). Plain recordings with a hardware
  encoder are captured and encoded inside ffmpeg instead of HomRec's own pipeline. Anything it cannot do
  (overlays, plugins, pause on silence, window capture, reduced resolution, a software encoder, an ffmpeg
  without ddagrab) still uses the normal pipeline automatically. An existing saved setting is kept.

### Fixed
- **Capture on PCs with two GPUs:** if Windows answered "unsupported" (0x887A0004) for the first graphics adapter, HomRec
  gave up with "Failed to start the capture pipeline". It now retries on any other adapter that lists the same monitor
  (e.g. the Intel iGPU that actually drives it). **Not tested on a hybrid-GPU PC.**
- **Window size on scaled displays:** the main window and Settings used fixed pixel sizes, so on a 4K screen with Windows
  scaling above 100% they opened small with cut-off content. Their sizes are now scaled to the display and limited to
  the screen work area. Not yet tested on a high-DPI screen; other dialogs still use fixed pixel sizes.

[Version 3.1.2] - 2026-11-18

### Added
- **Console:** `bookmark [label]` writes the elapsed recording time (pauses excluded) and the label to
  `<recording file>.bookmarks.txt` while recording. Bind it to a key with Settings > Hotkeys > Add Hotkey.
- **Recording:** `auto_capture_exe` (for example `cs2.exe`; empty = off) starts a recording when that program
  launches and stops it when it exits. Only a recording started this way is stopped. A program that is already
  running when HomRec starts (or the key is set) does not start a recording. Checked every ~2 s.
- **Game mode:** `game_mode` (default on). While Windows reports a fullscreen app in front, the live preview is
  suspended and rebuilt afterwards. Set `game_mode = 0` to keep the preview running.
- **Settings:** the previous good `homrec.hrc` is kept as `homrec.hrc.bak`; if `homrec.hrc` cannot be read (empty or
  damaged after a crash), the `.bak` is loaded instead.

### Changed
- **Idle / tray:** with the window hidden or minimised and nothing recording (Instant Replay off), HomRec asks Windows
  to run it in power-saving (EcoQoS) mode. The mode is cleared when the window is shown and when a recording starts.
- **Idle / tray:** the schedule timer runs only while a scheduled start is enabled; the statistics and preview timers
  tick every 2 s / 0.5 s instead of 0.5 s / 0.1 s while the window is hidden and nothing is recording.
- **Idle:** the preview is suspended while the display is off or the session is locked, and rebuilt on wake / unlock.
- **Idle:** the 1 ms system timer is requested only while a recording is running; the preview-only pipeline no longer
  holds it.
- **Updater:** the installer is downloaded only from github.com, and when the release lists a SHA-256 for the file it
  must match before the installer is started.
- **Plugins:** importing a `.hrp` extracts it on a background thread instead of the window thread. The hidden helper
  command used for the encoder probe is stopped after 30 s instead of waiting without a limit.

### Fixed
- **Settings:** `homrec.hrc` is written to a temporary file and then swapped in, and write errors are reported. A crash,
  power loss or full disk during a save no longer leaves an empty settings file.
- **Preview:** after returning from a fullscreen game, the window thread no longer waits for the old preview capture
  to shut down before building the new one (a possible cause of the Alt-Tab freeze; not confirmed by a test).
- **Preview:** a hidden window no longer rebuilds the preview capture in the background.
- **Recording:** "Record only when something happens" no longer counts redraws inside HomRec's own windows (the
  recording timer and level meters ticking every second kept the screen "active" and the recording never paused).
  Not tested on Windows yet. The log now says once a minute why it is not pausing (measured rate, or no screen signal).

[Version 3.1.1] - 2026-11-15

### Added
- **Recording:** "Record only when something happens" (Settings > Advanced; keys `auto_pause_on_idle`,
  `idle_duration_sec`, `idle_threshold_pct`). The recording is paused after the screen has stayed still for the set
  time and continues by itself when the picture changes. It is the same pause as the hotkey, so the still time is left
  out of the file. Off by default.
- **Recording:** the screen is judged from the areas Windows reports as redrawn, averaged over one second. Pointer
  movement alone does not count. Every doubt is resolved towards recording: when the signal is missing, nothing is
  paused, and a recording paused by this feature continues if the signal is lost. A pause made by hand is never undone.
- **Recording:** window and region capture watch only the recorded part of the monitor. Each pause and resume is logged
  with the measured change rate, which helps to tune `idle_threshold_pct`.
- **Docs:** new page `docs/hr/idle-pause.md`.
- **Tests:** `test_idle_detect` (the pause / resume decisions) and a settings-registry test for the new keys.

### Changed
- **Recording:** the codec chosen in Settings > Video & Codec is used exactly as set. `libx264` is no longer replaced
  by a GPU encoder found by the startup probe (`HW accel` = `auto`); the probe now only reports what it found. This
  applies to recordings, the replay buffer and Test Recording. If you relied on `libx264` + `auto` to get GPU
  encoding, select your GPU encoder (for example `h264_nvenc`) in `Codec`.
- **Status bar:** when the startup probe finds no hardware encoder, or the hardware encoder you selected does not work,
  the status bar shows a notice with a "How to choose a codec" link to the codecs guide. The codec is never changed.
- **Live preview:** a new frame is painted at once instead of waiting for the next idle repaint.
- **Console:** the encoder info line reports the GPU probe result instead of the encoder in use.

### Fixed
- **Welcome screen:** the links on the last page use the repository's real name (`HomRec`), and the Documentation
  button opens the documentation index instead of the website root (Windows and Linux).
  
### Notes
- With the option off nothing runs: no thread, no extra screen capture. With it on, a second desktop duplication of the
  recorded monitor and one thread exist while a recording is running; no pixels are copied or read.
- Not available with Windows.Graphics.Capture window capture or full-GPU (ddagrab) capture (a log line says so), and
  not in the `homrec` terminal tool.

[Version 3.1.0] - 2026-11-13
Terminal control, a fully editable Desktop layer, and more predictable encoder fallback.

### Added
- **Command-line tool:** first-run setup (also `homrec setup`) asks which config to use, where to save recordings, and
  the video format and FPS. It is offered once, in a real console, in English or Russian.
- **Command-line tool:** `homrec overlay list | add | set | show | hide | remove | edit` manages the active scene's
  overlays from the terminal, including an interactive editor. It uses the same scene files as the HomRec window.
- **Command-line tool:** `homrec` with no arguments in a console opens a small menu (start / overlays / setup).
- **Command-line tool:** CLI logs are written to `logs/cli`.
- **Layers:** the main Desktop layer can be deleted from its right-click menu. The canvas then stays blank until it is
  restored with "+" > "Desktop capture".
- **Layers:** the main layer now behaves like any other layer: move, resize, nudge, hide/show, rename, change its
  capture source, center it, lock it, keep its proportions, fill the whole picture, or delete it. It remains the
  backmost layer and cannot be moved up/down or duplicated. It starts locked, so existing layouts behave as before.
- **Layers:** main-layer position, size, name and lock state are saved and available to `config` / cfg scripts.
- **Layers:** clicking a layer in the Live Preview opens its context menu when the click does not turn into a drag.
  This also works for locked overlays.
- **Audio:** the Microphone settings window has a level meter under the device list. During Test it shows the live
  input; during playback it shows the level of the recorded sound.

### Changed
- **Command-line tool:** `homrec start` now loads the active scene's overlays, like the HomRec window. The start panel
  and status line were refreshed; the status line is redrawn only when its text changes.
- **Command-line tool:** `homrec config change` keeps the other keys in `cfg/homrec_cli.cfg`.
- **Live Preview:** clicking an empty area clears the selection and its frame. The frame and resize handles are drawn
  only around the selected layer, and only its handles can be grabbed. With Preview off (editing a screenshot),
  overlays keep their frames as before.
- **Live Preview:** moving or resizing starts after the pointer has moved 4 pixels, so a click does not nudge the
  layer. Add, delete, Move up and Move down clear the Preview selection.
- **Interface:** the Scenes panel buttons now follow the Layers layout - one row on top, "+" on the left, up/down on
  the right. The delete button was removed; deletion stays in the right-click menu and on the Del key.
- **Interface:** the "Preview: ON/OFF" button was removed from the preview header. Use the right-click menu instead.
- **Encoders:** HomRec no longer switches to libx264 silently. A hardware encoder that fails the startup test stays
  selected and is reported as not working. If it fails in the first seconds of a recording, the recording stops with
  an error instead of restarting in a new libx264 file. `HW accel = auto` still chooses a working GPU encoder when
  `Codec` is libx264, and falls back to libx264 when none works.
- **hom:** moved to its own repository, `github.com/homaaio/hom`, now version 0.6.1. Its source, official package list
  and plugins moved there; `hom.exe` now comes from that repository's releases.
- **hom:** `hom restore` downloads `hom.exe` from the new repository, and `hom repo` settings no longer affect it. The
  console now also requires the `inwid` prefix for `hom set`, `hom install --run` and `hom install --to`.
- **Live Preview:** the preview now follows the Preview FPS setting above 20. The preview timer was fixed at 20 Hz,
  and without a recording the capture ran at the slower of the recording fps and Preview FPS. Up to Preview FPS 20
  nothing changes. During a recording the preview still cannot exceed the recording fps.
- **Live Preview:** switching the preview off releases the preview panel's frame buffers and cached bitmap; they are
  created again when it is switched back on.

### Documentation
- `docs/hr/codecs.md`: which encoder HomRec uses and when, how to keep full control, the relevant log lines, and why
  NVENC may fail.
- `docs/hr/troubleshooting-recording.md`: ffmpeg exit codes, encoder choice by GPU, manual encoder tests, what to
  include in a bug report, and the NVENC driver requirement (570.0 or newer).

### For developers
- `tools/build.py`: build menu (all / hr / homrec / tests / bench / clean / nolto / package). Full output goes to
  `logs/build/`.
- `tools/perf_test.py` and `tools/perf_sample.ps1`: record for N minutes while sampling CPU, GPU, disk and memory,
  then compare with the previous run.
- Lua 5.4 headers are bundled in `lua54`; CMake and `tools/homrec_build.py` use them by default. `LUA_INCLUDE_DIR`
  can still override this.

[Version 3.0.3] - 2026-11-07

### Added
- Crash-safe saving (settings `crash_safe`, default on, and `flush_sec`, default 2, range 1-10; terminal / cfg / .hrc).
  ffmpeg writes .mp4 as fragmented MP4 (a fragment about every `flush_sec` s, only appended) and .mkv with clusters
  of that length; the in-process Media Foundation encoder writes fragmented MP4. A crash or power loss keeps what was
  written up to the last fragment. Not measured yet: the fragment length of the Media Foundation writer, and the
  effect on frame drops with a slow disk.
- Recovery at the next start: a recording that was not stopped cleanly (a `<file>.hrrec` marker is left next to it) is
  stream-copied to `<file>_recovered.mp4` in the background; the original is not touched.

[Version 3.0.2] - 2026-11-03
Less CPU per frame: overlays, the Live Preview, window/crop capture and the converted-picture copies.

### Changed
- Overlay blending (text / image / gif / webcam / input layers on the CPU path) uses SSE4.1 / AVX2, picked at run
  time like the colour converters, and skips fully transparent and fully opaque runs. Output is bit-identical to the
  old per-pixel loop.
- Live Preview thumbnail: SSE4.1 sampler (about 2x faster for any pane size). The same picture as before.
- Window / crop capture: the crop rectangle is converted, scaled and previewed in place instead of being copied row by
  row into a work buffer every tick. A copy is only made while overlays are drawn on the CPU.
- The converted picture is shared with the writer thread instead of being copied: an unchanged screen re-sends the
  same buffer (no 3 MB copy), a partly changed one only copies and converts the rows that changed. The cursor is drawn
  on a private copy and only the rows it touches are repaired afterwards.
- Partial conversion now also works with scaling (Settings > Resolution) and with window/crop capture: only the dirty
  rows are downscaled and converted. A change outside the crop rectangle re-sends the previous picture.
- GPU colour conversion tooltip: it is on by default and engages by itself with a hardware encoder; overlays are
  blended on the GPU too.
- Linux build: -O3, per-function sections with --gc-sections and LTO, like the Windows targets.
- Layer order: the higher a layer is in the Layers list, the more in front it is drawn (it used to be the other
  way round). New layers (any type, also from plugins) are added at the top of the list; a window/region capture
  migrated from an old settings file goes to the bottom, under the other layers. The Live Preview picks the
  frontmost layer under the mouse by the same rule. "Move up" / "Move down" in the row menu follow it too.
  Saved profiles / .hrc files keep their list order, so overlapping layers in old layouts are stacked the other
  way round than before.
- The shape and color of the panels used to select settings sections are now darker.

### Fixed
- Edit Overlay (input-overlay layers): the settings preview now draws the keyboard/mouse layout from the layout .json
  and spritesheet, placed the same way as the live overlay, instead of stretching the whole spritesheet. The preview
  also refreshes when a new .json is chosen.
- Edit Overlay: the "Browse…" buttons, the dialog title, the hint text and the "No screenshot yet" message showed
  mojibake for the ellipsis and dash characters; they are now decoded as UTF-8.
- Capture source (Desktop): the dialog opened too small, with the monitor preview cut off and a scrollbar. It now sizes
  itself to its content instead of the old 260 px minimum.
- Capture source (Desktop): the monitor list showed mojibake for the dash ("Monitor 1 вЂ” 1600x900"); the dash is now
  written as a Unicode escape, so it displays correctly.
- Settings: the "Video & Codec" tab title showed two ampersands ("Video && Codec"); it now shows one.
- Settings > Audio: on the first visit the labels and some number boxes were missing or tiny until another tab was
  opened and Audio again. Each tab is now laid out once when the dialog is created, and the Channels / Level meter
  number boxes have a fixed width. (Not yet confirmed in a build.)

### Build
- The Makefile is gone: CMake is the only build system. CMakeLists.txt now sets C++17 globally, writes hr.exe /
  hom.exe / homrec.exe to the repo root as before (-DHR_EXE_IN_ROOT=OFF to keep them in build/), and links hr.map.
  Build: cmake -S . -B build -G "MinGW Makefiles" && cmake --build build -j  (single target: --target hr|hom|homrec).
- -DHOMREC_BUILD_TESTS=ON builds the unit tests (ctest --test-dir build) and the bench target on Windows too
  (cmake/Tests.cmake, shared with the Linux build).
- tools/homrec_build.py, README, installer notes, docs and code comments point at CMake instead of make.

### Added
- Crash-safe saving (settings `crash_safe`, default on, and `flush_sec`, default 2, range 1-10; terminal / cfg / .hrc).
  ffmpeg writes .mp4 as fragmented MP4 (a fragment about every `flush_sec` s, only appended) and .mkv with clusters
  of that length; the in-process Media Foundation encoder writes fragmented MP4. A crash or power loss keeps what was
  written up to the last fragment. Not measured yet: the fragment length of the Media Foundation writer, and the
  effect on frame drops with a slow disk.
- Recovery at the next start: a recording that was not stopped cleanly (a `<file>.hrrec` marker is left next to it) is
  stream-copied to `<file>_recovered.mp4` in the background; the original is not touched.
- src/core/pic_pool.h (+ scripts/tests/test_pic_pool.cpp): the shared picture pool and the dirty-row mapping.
- encoder_helpers.c: hr_blend_bgra(), hr_bgra_to_thumb(), hr_bgra_to_nv12_band_s() / hr_bgra_to_yuv420p_band_s()
  (converters with a row pitch). New tests for all of them (SIMD vs scalar vs the old code).
- Bench: scripts/tests/bench.cpp times overlay scaling and blending, the preview thumbnail, crop conversion and
  picture copies, old vs new in one run; tools/bench_compare.py prints that table
  (python tools/bench_compare.py run.txt), compares two runs with a geometric mean, and --fail-above PCT for scripts.
- Layers panel: "up" / "down" buttons on the right of the "+" button move the selected layer one row up or
  down. The Desktop row is not affected (the buttons do nothing while it is selected).

[Version 3.0.1] - 2026-11-01
Fix for Help > Check for Updates in a portable copy, a sharper Live Preview, and two small interface fixes.

### Fixed
- A portable (unzipped) copy: the update was downloaded, HomRec closed, but nothing changed in its folder. The
  installer does not know that folder and put a second copy into its default directory. HomRec now looks for
  unins000.exe next to hr.exe; without it the update is not started, and the release page is offered instead.
- Live Preview looked blocky even at 100% quality (the Windows logo turned into a square). When the preview pane size
  did not divide the screen size evenly, each preview pixel was copied from a single screen pixel, so fine detail was
  lost. Now every preview pixel averages up to 4x4 screen pixels, on both the normal and the GPU path, and the preview
  pane scales the picture with averaging instead of nearest neighbour. Slightly more CPU per preview frame.
- Desktop layer: the monitor icon's stand and base were off-centre, so the bottom looked uneven. The icon is now drawn
  pixel-exact and symmetric.

### Changed
- The STATUS block (heading, dot and text) is gone from the Controls pane - the bottom bar already showed it. The bottom
  bar now looks exactly like that block did (same dot size, font and colours) and shows the same text: Ready,
  Recording, Paused, Saving..., Starting in N..., warnings. It no longer shows "Recording - 00:00:12" or "Processing...".
- Audio Mixer: the "..." button is a small 22x22 square with three dots drawn in its centre. In the vertical layout it
  moved from under Mute to the top-right corner of the card, level with the icon.

[Version 3.0] - 2026-10-31
The performance release: recording and Instant Replay put much less load on the CPU and the disk, the sound is
mixed while you record (no waiting for it after Stop), and very long recordings are no longer lost.

### In short
- Instant Replay keeps its buffer in RAM instead of temp files on disk.
- The recording's audio is mixed and encoded live - no WAV files, no merge pass after Stop.
- Overlays are blended on the GPU.
- New opt-in in-process hardware encoder (Media Foundation) - no ffmpeg process for the video.
- ddagrab recordings can be paused, and (opt-in) get overlays.
- Recordings longer than ~6 hours no longer come out empty.

### Added
- Instant Replay in RAM (`replay_in_ram`, default ON; `replay_ram_mb`, default 1024). Saving no longer stops the
  encoder, so a second Save works at once. Used for buffers up to 300 s with H.264 / HEVC; anything else uses the old
  segment files. When the memory cap is hit the oldest part goes first (a shorter replay, logged on Save).
- ddagrab: Pause and Resume (`ddagrab_pause`, default ON). Pieces are joined on Stop without re-encoding; a recording
  that is never paused is still one file.
- ddagrab: overlays (`ddagrab_overlays`, default OFF, NVENC / AMF only). Frames have to leave the GPU for this, so on
  a weak PC the normal pipeline with GPU overlays is usually cheaper.
- In-process audio (`inproc_audio`, default ON): mic, system sound and every Audio Mixer channel are mixed live and
  muxed by the encoder. Settings > Audio "AAC bitrate" is now honoured (the old merge always used 128k). Not used for
  ddagrab, Instant Replay or custom ffmpeg args; if it cannot start, the old WAV + merge path is used and the reason is
  logged.
- In-process hardware encoder (`mf_encoder`, default OFF; `mf_gpu_texture`, default ON): H.264 on NVENC / QSV / AMF,
  .mp4 only. Anything else, or any failure to start, uses ffmpeg as before.
- Audio Mixer: the built-in Microphone and Desktop Audio sources can be removed and added back.
- Console: `log clear` takes `--pc`, `--plugins`, `--wgc`, `--ffmpeg`, `--homrec`, `--all`; `cmd_sound` turns the
  console beep on (default off).
- homrec.log: recording lengths before the merge, "finalize took" and "Audio sync" lines.
- pc.log: `cpu_total` and `mem_total` (hr.exe + all ffmpeg.exe together, as Task Manager shows them).

### Changed
- Overlays are blended on the GPU (`gpu_overlay`, default ON; `gpu_overlay=0` forces the CPU). A scaled output
  (Settings > Resolution) no longer disables the GPU path while overlays are on.
- A static screen no longer writes duplicate frames (`skip_static_frames`, default ON).
- Encoder presets retuned: NVENC p1 / ull / constqp, QSV veryfast, AMF speed, x264 ultrafast.
- "Save audio as MP3" cuts the MP3 out of the finished video.
- "mp4 + mkv" recordings write the .mp4 copy in the same pass as the audio merge.
- A muted channel now records silence while it is muted, instead of the track being dropped if it was muted at Stop.
- Instant Replay's audio keeps buffering after a recording ends.
- Console commands refuse stray arguments and invalid values with a usage message (`sec banana` no longer counts as
  "on").
- Controls pane: the big "HomRec" caption is gone, Start / Pause sit closer to the top.
- Desktop layer window is compact and shows a screenshot of the chosen monitor.

### Performance
- AVX2 colour converter (1080p: 1.8 ms -> 1.05 ms per frame vs SSE4.1), picked at run time.
- Fewer copies per frame: no extra NV12 copy on the GPU path, the pointer is blended straight into the encoded frame.
- Audio buffers no longer allocate per chunk.
- Cheaper preview thumbnail.

### Fixed
- Recordings longer than ~6.2 h (6.8 h at 44.1 kHz) came out as 0 seconds and the recording was lost. A short or
  damaged audio track can no longer cut the video or replace the recording. Builds before 3.0: keep recordings under
  about 6 hours, or mute both audio channels.
- Audio drifting behind the video after a CPU spike.
- Instant Replay audio running several seconds ahead of the picture once the buffer was full.
- Preview frozen after Stop, after Pause and at Start.
- The timer kept running after Stop.
- F11 turned HomRec fullscreen while another program had focus. Fullscreen now only reacts while HomRec is focused.
- Mouse wheel over a number box or drop-down in Settings and the capture-source / overlay-editor dialogs changed its
  value.
- Console beeped on every Enter.
- pc.log showed CPU usage divided by the core count twice.

[Version 2.4.2] - 2026-10-21
Version bump, plus diagnostics for the "UI freezes for 10-20 s when recording starts with the preview off" report.

### Changed
- Version is now 2.4.2 (src/ui/version.h - the single source of truth; the title bar, About box,
  update check and tools/homrec_build.py all read it from there).
- Source cleanup: long explanatory comments in the C/C++ sources, headers, Python tools, Makefile and
  CMakeLists.txt were removed or cut down to 1-3 lines. Code itself is unchanged.

### Added
- homrec.log: every recording start now writes one line, "Recording: Start() took N ms on the UI thread
  (preview on/off) - <phase>=<ms> ...", listing every phase that took 5 ms or more (disk check, size
  resolve, ddagrab probe, ffmpeg launch, replay-stop join, old-pipeline destroy, preview-teardown join,
  pipeline create/start, audio begin). It is a warning when the whole start took 1 s or longer. Start()
  runs on the UI thread, so this shows exactly which step freezes the window. (src/ui/recording_controller.cpp)

[Version 2.4.1] - 2026-10-21
Games record smoother on weak PCs, `hom` learns to use forks and mirrors, and the in-app console
finally answers back.

### In short
- Recording a game that changes its display mode no longer costs you ~35% of your FPS.
- Three opt-in "weak PC" switches (Settings > Video) let the recorder step out of the game's way.
- `hom` in the in-app console prints its answers again - `hom --version` used to be dead silent.
- `hom` can download from forks and mirrors (`hom repo ...`) and shows a real progress bar.
- pc.log now shows what ffmpeg costs, not only what HomRec itself costs.

### Added
- Recording games on weak PCs: three opt-in switches, all OFF by default, so nothing changes unless
  you turn them on. Find them in Settings > Video ("Recording games on weak PCs"), in the .hrc
  [video] section, or from the console with `inwid <key> <0|1>`. They are saved in profiles and
  included in "Reset to defaults". Made to be A/B tested with the pc.log cpu_ffmpeg field and your
  in-game FPS:
    * game_friendly_priority (alias game_priority): ffmpeg starts at NORMAL instead of ABOVE_NORMAL
      priority and the capture/writer threads are not boosted to HIGHEST, so a game on a 2-core CPU
      keeps its CPU time slices. (ffmpeg_runner.cpp hr_ff_set_normal_priority(),
      recording_controller.cpp)
    * qsv_low_power (alias low_power): adds "-low_power 1" to the auto-built Intel QSV arguments
      (fixed-function VDENC encoder instead of the iGPU shader units the game is using; Gen9+).
      Ignored when custom_ffmpeg_args is set.
    * gpu_low_priority (alias low_gpu_priority): HomRec's capture and the ffmpeg encoder run one GPU
      scheduling class below normal, so on an integrated GPU shared with the game, the game's frames
      are scheduled first. No administrator rights needed. Trade-off: when the GPU is 100% busy the
      recording can drop frames - if homrec.log says "Recording overloaded", switch it off again.
      A freshly started ffmpeg often refuses the change for a moment (it has not opened the GPU yet),
      so it is retried in the background for up to 8 s and the outcome is written to the log.
      HomRec's own priority goes back to normal when the recording stops.
      (dxgi_capture.cpp, ffmpeg_runner.cpp, recording_controller.cpp, settings_dialog.cpp)
- homrec.log: every recording start now writes one line, "Recording: weak-PC switches in effect:
  ...", listing which of those switches (plus gpu_convert and ddagrab) are really on - so a log can
  never be mistaken for a run with different settings. (src/ui/recording_controller.cpp)
- hom 0.5.3 - forks and mirrors: `hom repo [list]`, `hom repo add <name> <url|owner/repo[@branch]>`,
  `hom repo set <name>`, `hom repo remove <name>`. The list lives in cfg\hom_repos.cfg (plain text,
  hand-editable; "official" is built in and can't be removed). Only https:// is accepted, because hom
  downloads an executable from that place. Used by install, upgrade, search, show, list --upgradable,
  ping and update, and whenever a non-official repo is in use the first line of output says so.
  (tools/hom/hom.cpp, tools/hom/hom_common.h)
- hom: download progress bar for install / upgrade / update, e.g.
  `[#########-----------]  45%  1.5 / 3.4 MB  ~4s`. Redrawn in place in a terminal; choose with
  `--progress=bar|lines|none` (any command); piped output gets none. In the in-app console it is
  one live line.
- In-app console: a deleted hom.exe repairs itself - any `hom` command downloads it again from the
  active repo first (with the progress bar) and then runs your command. `inwid hom restore` (alias
  repair) does the same on purpose and replaces a broken hom.exe. `hom repo add/set/remove` and
  `hom restore` need the `inwid` prefix, like `hom update`.
- New setting console_hom_log (alias hom_log, off by default): prints "hom: running ..." before
  every `hom` command. Off because hom now draws its own progress bar. (console_window.cpp)

### Fixed
- In-app console: `hom --version` (and every other `hom` command) printed nothing. hom's output
  reaches HomRec through a pipe, where each line ends in "\r\n"; the line splitter cut at that last
  "\r" and kept what came after it - an empty string - so every line was thrown away and only the
  console's own messages (like "hom: exited with code 1") got through. It now removes the "\r\n"
  ending first and only then handles "\r"-redrawn progress lines. Blank lines are kept too, so the
  usage text keeps its layout. (src/ui/console_window.cpp RunCapturedProcess())
- `hom --help` / `-h` / `help` wrote the usage text to the error stream. It now goes to normal
  output (so `hom --help | more` works); usage shown because of a typo still goes to the error
  stream. (tools/hom/hom.cpp PrintUsage())
- The console view could stop in the middle of hom's output after a burst of lines; it now always
  scrolls to the bottom. (src/ui/console_window.cpp ScrollToBottom())
- Game FPS dropped ~35% when a game changed the display mode after Start: the GPU colour-conversion
  path was switched off for the rest of the recording because the new desktop size no longer matched
  the size recording started at, so every frame took the CPU path (full BGRA readback + CPU stretch
  + CPU BGRA->NV12; log: "full readbacks 2289, GPU NV12 frames 57"). The D3D11 video processor now
  scales the new desktop onto the unchanged encoder frame (crop rectangle and mouse pointer are
  mapped to the new desktop space). (src/core/pipeline.cpp)
- A runtime GPU-path error no longer disables the GPU path for the whole recording: it is retried up
  to 3 times, 3 s apart. (src/core/pipeline.cpp)

### Changed
- logs\pc.log now shows what the child ffmpeg.exe processes cost: new field
  cpu_ffmpeg=<cpu%>(<N>proc,<MB>MB) ("none" when no ffmpeg runs, "n/a" on the first sample).
  Before, cpu_proc/mem_proc only covered hr.exe, so the encoder - the real cost of a recording - was
  invisible. Same 0-100 whole-CPU scale as cpu_proc and cpu_sys. Direct children of hr.exe whose exe
  name contains "ffmpeg" are summed (recording, preview, replay buffer). (src/utils/pc_log.cpp)
- CPU fallback stretch (display mode differs from recording size) is faster: column lookup table +
  row reuse instead of per-pixel float math. (src/core/dxgi_capture.cpp)

[Version 2.4.0] - 2026-10-16
Window capture, MKV, dockable panels, Audio Mixer, Layers panel, Capture source window.
(First built 2026-10-05; this entry also contains everything done up to 2026-10-16.)

### Added
- Capture source window (src/ui/capture_source_dialog.*): pick what is recorded - the whole desktop
  (and which monitor), one window, or a region. For a window: how it is found again (program / class /
  title - exact, starts with, contains), "keep following the same window while its title changes"
  (browser tabs), "Test: find it now", whole window or content area only, smart mode, fps limit and a
  "try native Windows capture again" button. Works on a copy - nothing changes until OK.
  Replaces File > Select Window / Select Region / Full Desktop (their enum ids are kept).
- Layers panel (was "Overlays", src/ui/overlays_dock_panel.*): the first row is the capture source
  (pinned). Overlays below it are drawn bottom-over-top. Eye icon (hide/show) and lock icon per row,
  double-click = settings, context menu (Hide/Show, Rename, Edit, Duplicate, Move, Center, Lock,
  Keep proportions, Delete), keys Enter / F2 / Space. The list is rebuilt without losing selection or scroll.
- Overlays: Shift while resizing keeps proportions; moving close to the middle snaps to the exact
  center with a guide line (Alt = no snap); per-overlay "Lock position and size" and "Keep proportions"
  (saved in .hrc). Shared helpers in src/ui/overlay_geometry.h (header-only, unit-tested).
- Window capture backends (src/core/wgc_capture.cpp):
    * PrintWindow backend (plain Win32/GDI, no WinRT): records ONE window; windows on top of it, the
      taskbar and HomRec itself are not in the picture. Same API as the WGC source.
    * Native Windows.Graphics.Capture is tried first (contained, see Fixed); if it faults, times out
      or is refused, PrintWindow is used instead of the screen crop.
    * SMART mode: while the window is not covered, a cheap crop of the desktop duplication is used,
      otherwise the exact PrintWindow picture. Static pictures are detected by a cheap hash and reported
      as "no new frame". Optional fps cap (window_capture_fps_cap).
    * hr_pl_window_retarget() re-aims a RUNNING window source without restarting the recording.
- MKV output: Settings > Video > Container = MP4 / MKV / Both (video_format). hr_remux_copy() stream-copies
  .mkv -> .mp4 (+faststart) for "Both" and after Save Replay.
- Dockable panels (wxAUI, like OBS): Controls, Audio Mixer and Layers can be docked on any side or
  floated; layout is saved (ui_layout) and restored; View > Move panel to..., Reset layout, Lock layout
  (ui_locked / lock_ui).
- Audio Mixer rebuilt as scrollable channel cards (horizontal or OBS-style vertical strips,
  audio_meter_style) and "+ Add source": another microphone, a browser, a program's / window's sound
  (WASAPI per-process loopback, Windows 10 2004+) or an audio file. Mute / volume / rename / reconnect /
  remove per source; offline sources reconnect by themselves. Sources stream to disk (flat RAM).
  New streaming N-way mixer hr_audio_mix_wav_list(); [audio_sources] section in .hrc.
- Console command `ls` (src/commands/ls.*): `ls .`, `ls <folder>`, `ls plugins/x.hrp` (lists the inside
  of a plugin package without extracting it), `ls -a`. Bare `ls`, `ls --aliases`, `ls --env` are unchanged.
  Capped at 2000 rows / 20000 scanned entries.
- Logs and diagnostics:
    * logs\wgc.log (Settings > Security > "Window capture logging", wgc_logging_enabled, default on).
    * logs\ffmpeg_ddagrab.log + logs\ffmpeg_ddagrab_progress.txt for the full-GPU path; exit code and the
      last ffmpeg lines go to homrec.log when ffmpeg dies (hr_ff_set_diag_paths, hr_ff_progress_frames,
      hr_ff_read_log_tail, hr_ff_exit_code).
    * Crash handler writes the fault (code, read/write/execute, address, module+offset) and up to 24
      stack lines. hr.exe is linked with -Wl,-Map=hr.map (git-ignored): keep the map of every release.
    * "UI: ..." / "Audio Mixer: ..." log lines around the window picker and add/remove source.
- New saved settings (old .hrc files load unchanged): capture_window_exe / _class, window_match_exe /
  _class / _title, window_title_mode, window_follow_hwnd, window_capture_smart, window_capture_fps_cap,
  window_capture_method (screen | wgc), window_capture_area (window | client), wgc_logging_enabled,
  video_format, ui_locked, audio_meter_style; per overlay: locked, lock_aspect, opacity, font_family.
- ~70 new language keys (layers_*, src_*, ctx_*, ...). They are not in kLangRequiredKeys, so old .hrl
  files keep loading; English (and a built-in Russian table for ru*) is used for missing ones.
- PNG icon loader (src/ui/icons.*) for overlay / mixer icons; a missing file falls back to a text glyph.
  Searches next to the exe, 3 parent folders and the current directory; logs what it searched.
- Added the preview FPS readout helper RecordingController::preview_pipeline_fps().

### Changed
- Source tree reorganised (no behaviour change): src/hr_*.* moved into src/core, src/utils and src/ui and the
  "hr_" prefix dropped; ffmpeg/hr_ffmpeg_runner.cpp -> ffmpeg/ffmpeg_runner.cpp. Includes, Makefile and
  CMakeLists.txt updated.
- Windows.Graphics.Capture is OPT-IN again (window_capture_method defaults to "screen"; only "wgc" enables it;
  legacy "crop" / "auto" mean "screen"). A native crash cannot be caught, and defaulting to WGC crashed the
  first Start. The crash sentinel stays.
- Window targets are described by program + class + title + a "follow the same HWND" flag; a lost window is
  searched again (all enabled criteria) and the running source re-aimed. Odd / mismatching canvas sizes are
  detected before the first frame; the "input reset" hack only runs while the window is in the foreground.
- File menu no longer has Select Window / Select Region / Full Desktop; the Capture source dialog is refused
  while recording; after OK the preview pipeline is refreshed. Monitor choice and "Window capture" moved from
  Settings to the Capture source window.
- When the encoded video is shorter than real time, hr_merge_av() now stream-copies it and rescales the
  timestamps with the setts filter instead of re-encoding the whole video with libx264 (falls back to the old
  command if ffmpeg refuses).
- hr_audio_mix_wav() goes through the streaming mixer for 16-bit stereo files (was ~3x the track size in RAM).
- Overlay panel "+" button uses a plain "+" in a larger font; "Add source" is a small button; mixer cards are
  compact; the Overlays pane no longer has two close buttons.
- Console output control: the ~32K character limit is raised; the oldest quarter is trimmed after 1M characters.
- Makefile / CMakeLists.txt: + capture_source_dialog, wgc_log, wxAUI library.

### Fixed
- Recording a game with ddagrab (Garry's Mod): when the ddagrab ffmpeg dies mid-recording (the game changed the
  display mode), HomRec now saves the part recorded so far, switches ddagrab off for the session
  (RecordingController::ddagrab_blocked_, the setting itself is NOT changed) and starts a NEW recording with the
  normal pipeline. A crash of the normal pipeline's ffmpeg still stops with a message.
- After an ffmpeg death the finalize step used the wall-clock time up to Stop, so the short video was stretched
  into slow motion; it now uses the recording time at the moment ffmpeg died.
- FPS readout in the preview header was never visible (empty auto-sized label): now a fixed-width label updated by
  UpdatePreviewFpsLabel() (recording = real fps, idle with preview = preview capture rate, otherwise a dash).
  During a ddagrab recording the fps is taken from ffmpeg's own frame counter instead of showing 0.0.
- Window recording crash (DEP fault "hr.exe base - 0x40000000" in WGC Init(), five crash dumps, exact call never
  proven): the whole of WGC Init() now runs on its own short-lived MTA thread guarded by a vectored exception
  handler. A contained fault or timeout switches WGC off until restart and PrintWindow takes over. Half-built
  WinRT objects are abandoned on purpose. Step breadcrumbs ("jumped to an invalid address ... in step 'x'")
  and a note when Windows compatibility shims (AcLayers) are active go to the log. wgc_guard.flag carries a
  generation marker so a flag left by an older build is deleted at start.
- Window selection: HrWgcProbeWindow() no longer activates WinRT on the UI thread; WGC contexts are shared_ptr
  with a per-context mutex (SetCursor vs. Teardown race).
- wx use-after-free crashes: the Audio Mixer card list was deleted from inside the click handler of a button in
  it (now destroyed from the event loop); OverlaysDockPanel had no destructor while its subclassed LISTBOX
  outlived it (added ~OverlaysDockPanel, null-safe subclass proc); hand-rolled Win32 dialogs re-enable their
  owner BEFORE destroying themselves (new src/ui/modal_util.h); window picker null-ctx guards.
- hr_audio_extra_add(): a C++ exception could cross the extern "C" boundary = instant crash; now caught.
- "Recording one window records the whole screen": see the window backends above. PNG icons never loaded because
  wxInitAllImageHandlers() was missing; added at startup.
- Overlay opacity and font were never saved/loaded (opacity 0 came back as 100).
- An overlay at opacity 0 still forced the CPU path and was rendered every frame; HrOverlayDrawsAnything()
  (visible, size > 0, opacity > 0) is now the single definition.
- Overlays could end up under the preview when it was resized (handle rect not clipped, resize not clamped);
  now clipped/clamped, and an overlay outside a smaller canvas is shown as a stub at the edge.
- Purple/pink pixels around the cursor: the pointer is now rendered on black and on white to get exact per-pixel
  alpha (XOR "invert" cursors are detected too).
- Preview: pane resize flashed "Preview loading..." (pv_ready cleared) and pv_w/pv_h were read without the lock.
- stopwatch.cpp: timeEndPeriod() now uses the same value as timeBeginPeriod().
- wxWidgets alert "wxEXPAND overrides alignment flags" in audio_panel.cpp; slider white frames in the mixer.
- tools/homrec_build.py: extract_release_notes() ignored its version argument and always exported the FIRST
  section of CHANGELOG.txt; it now looks for "[Version <version>]".
- src/ui/main_frame.cpp: the doc comment of OnCaptureTargetChanged() had ended up above UpdatePreviewFpsLabel();
  moved back (comment only).

### Performance
- Overlays no longer push the whole recording onto the CPU path: ApplyNv12() blends only the overlay
  rectangles into the finished NV12 frame (GPU path stays on). Scaled output with overlays still uses the CPU path.
- Input overlays: virtual keys resolved once per load; an unchanged frame reuses the last finished layer.
- The preview thumbnail is produced by the pipeline at the size of the preview pane
  (RecordingController::SetPreviewViewSize()), no more per-frame wxImage::Scale() on the UI thread.
- OnStatsTimer / SetStatusState() / StatusDot::SetColor() only touch widgets whose value changed.
- nv_deliver(): two memcpy calls instead of ~1620 row copies when RowPitch == width. Cursor bitmap cache refresh
  100 ms -> 2 s. Window source: no per-frame memset of the canvas.

### Housekeeping
- CHANGELOG.txt rewritten for readability (grouped Added / Changed / Fixed, short bullets, duplicate 1.6.4
  entry removed, 2.4.0 crash passes merged into the 2.4.0 section). The original text is kept unchanged in
  docs/changelog_archive_original.txt.
- Not built and not referenced anywhere (dead code, left in place): src/ui/advanced_settings_dialog.*,
  src/ui/overlay_placement_dialog.* (superseded by the Layers panel / overlay editor). Safe to delete.

### Known issues
- Native WGC still faults at CreateForWindow on the tested PC (cause not found); it is not re-armed
  automatically - only by the button in the Capture source window.
- A window recording costs more CPU than a desktop recording (PrintWindow has no GPU zero-copy path).
- Extra mixer sources are not in Instant Replay. An elevated (admin) window can't be captured by a
  non-elevated HomRec. A minimised window produces no new frames.
- Only syntax-checked in the dev sandbox (no Windows toolchain); see the release checklist and test on a real PC.


[Version 2.3.3] - 2026-10-01
Two rounds of capture work: first less CPU, then less impact on the FPS of the recorded game.

### Added
- Unchanged frames are skipped: DXGI pointer-only updates (LastPresentTime == 0 and AccumulatedFrames == 0)
  are released immediately and reported as "nothing new" instead of an 8 MB copy + conversion.
- Dirty-rectangle readback: only the changed region is copied GPU -> staging -> RAM (a full copy is forced every
  120 changed frames as a safety net). Partial YUV re-conversion of only the changed rows (NV12 and I420;
  byte-identical to a full conversion, covered by scripts/tests/test_encoder_helpers.cpp).
- Settings > Video > "GPU colour conversion" (gpu_convert, default ON): GPU scaling + BGRA -> NV12 (BT.601
  limited) through the D3D11 Video Processor with a hardware encoder and no visible overlay. Falls back to the
  CPU path by itself (and back) when an overlay appears.
- Settings > Video > "Full-GPU capture via ffmpeg ddagrab" (gpu_capture_ddagrab, default OFF): ffmpeg 6.0+ captures
  and encodes on the GPU (no pipe, no readback). Used only when no HomRec overlay/plugin is needed (hardware
  encoder, no visible overlay, not window capture, no auto-pause, output size == capture size, no custom -vf).
  Otherwise, or if ffmpeg has no ddagrab / dies in the first seconds, the normal pipeline is used. Pause is
  unavailable in this mode.
- "Capture stats" line in the log when a pipeline ends (DXGI frames, skipped, partial/full readbacks, GPU NV12
  frames, partial conversions).

### Changed
- Video processor created with D3D11_VIDEO_USAGE_OPTIMAL_SPEED (rebuilt with the old value if the driver refuses).
- Capture and pipe-writer threads run at ABOVE_NORMAL instead of HIGHEST while the GPU colour path is active
  (Pipeline::light_cpu_path); the CPU path keeps HIGHEST.
- The "Cursor" setting no longer defeats the static-screen shortcut; hidden / zero-size overlays no longer force
  the CPU path.
- Version bumped to 2.3.3.

### Fixed
- GPU scheduling priority of the capture device was forced to 7 (max); elevated HomRec pre-empted the game's GPU
  work. Now normal (kCaptureGpuPriority = 0).
- While recording with HomRec minimized to the tray, the pipeline kept downscaling a preview nobody could see
  (new preview_window_visible_ and PreviewNeededFlag()).
- The last change before the screen went quiet was never delivered (frame delivery is one call behind); a timeout
  or pointer-only update now flushes it.
- A frame queued while overlays were active could be re-sent as the static picture after they went away.
- hr_dx_set_output_size() now forgets the caller's buffer (no incremental patch of a re-allocated buffer).

### Notes
- DXGI Desktop Duplication makes Windows composite game frames through the DWM (no Independent Flip), costing some
  FPS in borderless/windowed games. Only a game-hook or Windows.Graphics.Capture backend avoids that.
- If FPS is unchanged, check the "Capture stats" line: "GPU NV12 frames" = 0 means an overlay or a software
  encoder forced the CPU path.


[Version 2.3.2] - 2026-09-28

### Fixed
- Manual recordings kept the whole mic/system PCM track in RAM until Stop (~20 MB/min); WAV is now streamed to
  disk (wav_stream_open/append/close).
- RefreshPreviewSettings() marked settings "applied" even when a running recording prevented the rebuild, so the
  change was lost; Target FPS is now also applied live to an idle pipeline.

### Changed
- hr_audio_reset_buffers(mic_path, sys_path) opens the streams; nullptr keeps Instant Replay's in-RAM ring buffer.

### Added
- hr_audio_flush_buffered() drains the buffers to disk.


[Version 2.3.1] - 2026-09-27

### Fixed
- Null-pointer crash (0xC0000005) a few seconds after "DXGI capture lost ... resetting": hr_dx_reset() released the
  old duplication, a failed re-acquire left it null and hr_dx_capture() called AcquireNextFrame() on it.
  hr_dx_capture() now returns HR_DX_LOST; capture_loop() logs a failed reset once.
- Stop took ~30 s and left a corrupt video with the audio as a separate .wav: hr_pl_end_recording_segment() waited
  only 3 s for the writer thread and then CLEARED the pending-close flag, so ffmpeg never got its EOF. The flag
  now stays armed (logged as "still waiting in the background").
- The live "capture fps" stat could show the idle preview rate for up to a second after starting a recording; the
  averaging window is now reset on the idle <-> recording pacing switch.


[Version 2.3] - 2026-09-26

- Changed (overlays): the row context menu's "Edit Parameters..." (a
  sequence of raw text-entry popups - one for text/image path/webcam
  device, then opacity, then a font picker for text overlays) and
  "Position Overlays..." (a separate full-screen window that dragged
  every overlay at once against a screenshot, no per-overlay settings)
  are now a single "Edit Overlay..." window per overlay: a screenshot-
  backed canvas at top shows that one overlay - rendered with an actual
  preview of its content (text/image/gif/webcam label/input-overlay
  spritesheet), not a bare rectangle - and can be dragged/resized right
  there, with all of that overlay's own settings (name, visibility,
  opacity, and whatever its type needs: text/font/color, image/gif file,
  webcam device, or layout+spritesheet files) laid out below using the
  same themed controls (LabeledSlider, wxColourPickerCtrl, etc.)
  settings_dialog.cpp's tabs use, instead of a chain of plain message-box
  prompts. Nothing is written to state.overlays or disk until Save is
  clicked; Cancel/[X] discards the whole edit, same contract the old
  "Position Overlays..." window had. New src/ui/overlay_editor_dialog.h/
  .cpp; the now-fully-replaced overlay_placement_dialog.h/.cpp were
  deleted; overlays_dock_panel.h/.cpp, main_frame.cpp updated to match.

- Fixed: File > Select Window... capture recorded a dead, frozen crop of
  the DESKTOP at wherever the window happened to be sitting when you
  pressed Start, for the entire rest of the recording - drag the window, or
  switch away to something else entirely, and the exact same screen-space
  rectangle kept getting recorded regardless (in effect, an unlabeled
  region capture, not a window capture). Caused by the target window's
  rect only ever being resolved once, at Start()/EnsurePreview() time - a
  known, documented limitation in hr_pipeline.cpp, never actually
  implemented. RecordingController now re-resolves the picked window's live
  HWND + rect on every SyncOverlays() tick (~20/s, same cadence overlays and
  the cursor setting already sync at) and re-applies the crop via the
  existing hr_pl_set_capture_rect() whenever it moved or was resized,
  instead of only once. Output pipe dimensions are left untouched (already
  locked in with ffmpeg at Start()), so a resized window keeps recording -
  just stretched/squashed to fit if its aspect ratio changed - rather than
  breaking the pipe. If the window closes/minimizes or gets dragged onto a
  different monitor than the one actually being duplicated, the last good
  crop is kept and a single warning is logged instead of blanking the
  recording or spamming the log. Region capture is intentionally untouched
  - a fixed area is the whole point of that mode. recording_controller.cpp/.h.

- Fixed: window/region capture could still record the whole screen on multi-
  monitor setups. ResolveCaptureSize() passed the monitor's index in
  hr_display_info's list (EnumDisplayMonitors, primary first) straight to DXGI
  as an output index, but DXGI numbers outputs differently - so DXGI could
  duplicate a different monitor than the one the crop was computed for. The
  crop then didn't fit the frame, capture_loop() silently turned cropping off,
  and the whole desktop was scaled into the window-sized output. The DXGI
  output is now found by matching desktop coordinates (this also fixes
  Settings > Monitor picking the wrong display), the pipeline clamps an
  out-of-range crop instead of dropping it (logged once as a warning), and
  Start() logs "Capture target (...)" with the resolved rect/monitor/crop.
  EnableInstantReplay() also re-applies crop/output size to a reused pipeline.
  recording_controller.cpp, hr_pipeline.cpp.

- Fixed: picking a window in File > Select Window... could still record the whole
  desktop. The window was re-found at Start() by exact title only, so any title
  change since picking it (browser tab, "*Untitled", unread counters) silently fell
  back to full-desktop capture. AppState now remembers the picked HWND
  (capture_window_hwnd, runtime-only) and HR_ResolveCaptureWindow() tries it first,
  then exact title, then case-insensitive title. A minimized picked window is now
  treated as unavailable. Start()/EnableInstantReplay() now REFUSE to start with a
  clear message (RecordingController::CheckCaptureTarget()) when the chosen window
  or region is gone/minimized/off-screen, instead of quietly recording everything.
  File > Select Window.../Select Region... now also refresh the live preview
  (PreviewCaptureSettings tracks the HWND + region rect) and persist the choice.
  window_picker_dialog.cpp/.h, recording_controller.cpp/.h, main_frame.cpp/.h,
  app_state.h.

- Added (settings/commands, todo2.3.md section 3): filename-template tokens
  extended - {hh}/{min}/{sec} (zero-padded), {preset} (active preset name),
  and a flexible {date:FMT} strftime-style token (e.g. "{date:%d.%m.%Y}"),
  resolving the open syntax question in favor of the flexible single-token
  form. hr_ui_utils.cpp/recording_controller.cpp.

- Added: console command `preset <name>` (and bare `preset` to list what's
  available) - switches presets the same way File > Set Preset... does,
  without opening that dialog; gated behind "inwid" like any other settings
  write. AppState::active_preset_name tracks the currently active one (also
  updated by the dialog itself) for both this and the new {preset} filename
  token above. console_window.cpp/.h, preset_dialog.cpp.

- Added: Audio Mixer level meter now shows OBS-style color zones (green /
  yellow ~-20..-9 dBFS / red - the clipping zone) instead of a smooth
  gradient with no fixed meaning to any given shade, plus a static marker
  at the clipping-zone boundary that's visible even while quiet. Thresholds
  derived from hr_audio_rms_int16's level<->dBFS mapping. audio_panel.cpp.

- Added: arbitrary screen-region capture (File > Select Region... - a
  full-screen click-drag overlay), alongside the existing Desktop/Window
  modes. Generalized RecordingController::ResolveCaptureSize()'s
  crop-to-target-rect logic (previously Window-only) to work the same way
  for a region; new AppState::region_x/y/w/h. window_picker_dialog.cpp/.h,
  recording_controller.cpp, app_state.h, hr_str_convert.h,
  hr_settings_registry.cpp, language.cpp (new "select_region" string).

- Added: scheduled recording start (a "HH:MM" local time, separate from the
  existing auto-stop-after-N-minutes) - AppState::scheduled_start_enabled/
  _time, checked once a second by a new HomRecMainFrame::OnScheduleTimer().

- Added: auto-pause/resume recording on microphone silence -
  AppState::auto_pause_on_silence/silence_threshold_db/silence_duration_sec,
  checked in RecordingController::PollStats() against the same
  level<->dBFS mapping the audio-mixer zones above use.

- Added: "hook after recording" - AppState::post_record_hook_enabled/_type
  (script / move / open_folder) /_path, run once StopFinalizeTail() has a
  finished output file (RecordingController::RunPostRecordHook()). "script"
  launches the configured program with the finished file's path as argv[1]
  (fire-and-forget); "move" relocates the file (drive-crossing safe);
  "open_folder" opens output_folder, same as the existing button.

  (Scheduled start / auto-pause-on-silence / the post-record hook are all
  wired end-to-end and persist via HrSettingsRegistry, so they're usable
  today via console `<key> <value>` or by hand-editing homrec.hrc; none of
  the three has a Settings-dialog UI yet - left for a follow-up pass.)

- Added (plugins, todo2.3.md section 4): two more Lua lifecycle hooks,
  on_overlay_added/on_overlay_removed (on_recording_start/_stop/
  _replay_saved already existed) - fired from both OverlaysDockPanel's
  own Add*/RemoveAt() methods and the new Lua overlay API below.
  overlays_dock_panel.cpp/.h, main_frame.cpp.

- Added: Lua overlay-management API - homrec.add_overlay(props),
  remove_overlay(id), move_overlay(id, x, y[, w, h]), list_overlays() - so
  a plugin can add/remove/reposition overlays programmatically instead of
  only being able to react to ones a person added by hand. lua_api.cpp.

- Added: plugin.json permission model - an optional "permissions" object
  ({"network":, "filesystem":, "store":}, all default true for backward
  compatibility with every plugin shipped before this existed) gating
  homrec.http_get()/http_post() (network), homrec.log_to() (filesystem),
  and homrec.store_get()/store_set() (store). Denied permissions are logged
  at load time. lua_engine.h/.cpp (manifest parsing), lua_api.cpp
  (enforcement).

- Added (overlays, todo2.3.md section 1): dynamic tokens in text-overlay
  content - {fps} (live measured capture rate), {time} (HH:MM:SS),
  {date} (YYYY-MM-DD) - a live clock/counter baked into the recording
  itself. The existing per-overlay render cache now keys off the expanded
  text rather than the literal template, so a token overlay only actually
  re-renders when its displayed value changes (e.g. once a second for
  {time}), not every frame. hr_overlay_render.h/.cpp, hr_pipeline.cpp.

  (Section 1's remaining items - a standalone overlay-settings window,
  text-outline/webcam-chroma-key rendering, 4-corner resize handles, a
  separate "hide edit borders" preview toggle, screen-corner anchors, and
  a per-overlay show/hide hotkey - are still open for a follow-up pass.)

- Fixed (perf, game FPS while recording with "Cursor" enabled):
  hr_composite_cursor() (hr_ui_utils.cpp) runs on the capture thread for
  every captured frame, up to the full recording fps. It used to redo the
  entire GDI rasterization pipeline every single call - GetIconInfo(),
  CreateCompatibleDC/CreateDIBSection, DrawIconEx, then a blocking
  GdiFlush() (stalls the thread until the GDI batch queue drains), then
  tore all of it back down with DeleteObject x4 and DeleteDC/ReleaseDC -
  to redraw the same handful of pixels almost every time, since the
  cursor's shape only actually changes when its HCURSOR handle changes
  (or, rarely, on an animated .ani cursor's own cadence), never on every
  frame. That's ~8 kernel-mode GDI calls plus a synchronous flush per
  frame competing for CPU with the very game being recorded. Now caches
  the rasterized cursor bitmap (with real per-pixel alpha, resolved once,
  instead of a chroma key compared on every composite) keyed on the
  cursor handle, and only re-runs the GDI pipeline when the handle has
  changed or a 100ms refresh interval has elapsed (covers animated
  cursors); every other frame just blits the cached bitmap - plain memory
  access, no GDI objects created/destroyed, no GdiFlush. Also fixes a
  smaller pre-existing waste where the old code still called
  GetIconInfo()/DeleteObject every frame even when the cursor was
  entirely off the captured area.

- Fixed (merge with a parallel batch of fixes that had drifted out of
  this file - re-applied and documented here): five independent bugfixes
  that existed in one tree's code but not the other's, none previously
  recorded in this changelog:
    * Instant Replay leaked its entire %TEMP%\HomRec_replay\<N>\ segment
      folder on every StartInstantReplayEncoder() call (every enable AND
      every Save Replay) - nothing ever deleted the previous run's
      seg_*.mp4 files. New DeleteReplayDir() now cleans up the old
      folder from the destructor, DisableInstantReplay(), and both the
      empty-buffer and normal-completion paths of SaveReplay() (careful
      to skip deletion when a failed audio merge leaves a last-resort
      .wav behind for recovery). recording_controller.cpp.
    * WASAPI capture's Start() (hr_audio.cpp) leaked the partially-
      acquired device/client/mix_fmt/data_event/capture handles (plus
      device's extra AddRef()) on every early-return failure path
      instead of releasing them - exercisable repeatedly via Settings'
      device-preview path. Every failure branch now calls the existing
      close() before returning.
    * ConsoleWindow's destructor never released the HFONT it created in
      OnCreate() and handed to its controls via WM_SETFONT - a small
      per-process GDI handle leak. console_window.cpp.
    * The "Select Window to Record" picker's thumbnail pass called
      PrintWindow() on every visible top-level window with no timeout;
      a single hung/not-responding app anywhere on the desktop froze the
      whole picker before it even appeared. Now checks IsHungAppWindow()
      first and falls through to the existing icon-based fallback.
      window_picker_dialog.cpp.
    * hr_profile_io.cpp's gzip decompression-bomb / integer-overflow cap
      (kMaxDecompressedBytes, 64MB) on custom .hrc/.hrl loading had been
      lost in one tree - a corrupt or hostile profile/language file could
      once again make _gz_decompress() allocate without bound. Cap
      reinstated.

- Fixed (data corruption, profile/language JSON round-trip): hr_profile_io.cpp's
  hand-rolled JSON reader (_jget_str()) unescaped "\\n" and "\\r" wrong - it
  just dropped the backslash and copied the following letter as-is, so a
  saved string containing an actual newline or carriage return (which
  _jesc(), the writer right above it, correctly escapes to the two
  characters "\n"/"\r") came back from disk with a literal 'n' or 'r'
  baked into the value instead of the original line break, on every
  load. \" and \\ happened to reconstruct correctly by the same "just
  copy the next character" logic (both collapse to themselves), which is
  presumably why this went unnoticed - only the two escapes that don't
  survive a verbatim copy were broken. Reworked to actually map each
  escape back to its real character (mirrors the equivalent parser in
  hr_input_overlay.cpp, which already did this correctly).

- Fixed (perf, game FPS while recording with a software encoder): ffmpeg
  was always launched with ABOVE_NORMAL_PRIORITY_CLASS, including on the
  libx264/libx265 path. hr_build_codec_args_ex() (hr_tools.cpp) sizes
  -threads to (logical cores - 2), and Yuv420pWorkerPool (hr_pipeline.cpp)
  separately reserves 2 cores for its own conversion workers - both do
  this specifically to leave the game headroom, on the assumption that the
  threads they're yielding to run at normal priority. Giving ffmpeg's
  whole process an above-normal priority class silently broke that
  assumption: every x264 encoder thread then outranked the game for CPU
  time regardless of the "-threads" math, eating back exactly the
  headroom both reservations were trying to preserve - part of the
  remaining game-FPS gap against OBS on CPU-encode setups.
  hr_ffmpeg_runner.cpp: _launch_win() now only requests
  ABOVE_NORMAL_PRIORITY_CLASS for the GPU-bound encoders (nvenc/qsv/amf),
  where it's harmless (those threads mostly wait on the GPU) and keeps
  the encode from being starved; the CPU-bound libx264/libx265 path now
  launches at plain NORMAL_PRIORITY_CLASS so it competes for CPU on equal
  footing with everything else instead of ahead of it.

- Fixed: pausing a recording never actually paused the audio - hr_audio_pause()
  existed and worked (WASAPI capture keeps running and discards samples while
  set) but nothing called it, so the mic/system audio kept recording straight
  through a pause while the video timeline froze; everything after a pause
  played back out of sync by however long the pause lasted. TogglePause() now
  calls hr_audio_pause() alongside hr_pl_pause(). Resuming also resets the
  silence-auto-pause timer, since the silence that built up while paused used
  to make auto-pause re-trigger the instant you resumed. recording_controller.cpp.

- Fixed: stopping a recording while it was paused left the kept-alive preview
  pipeline (and audio) permanently paused - the live preview froze until the
  next Start(), and if that reused the same pipeline (same size/monitor) it
  captured nothing at all. FinishPipelineAfterStop() now clears both flags.
  Also, Start()'s own pipeline-reuse branch was setting the output pixel
  format AFTER switching recording on, so the very first frame(s) of a reused-
  pipeline recording could go out in the wrong chroma layout (NV12 vs I420) -
  reordered. recording_controller.cpp.

- Fixed: Instant Replay could be silently killed several ways and never come
  back on its own:
    * Any failed Start() (ffmpeg missing, low disk, the pipeline/encoder
      failing to start...) paused Instant Replay first and only ever resumed
      it from Stop() - so a failed Start() left it dead until manually
      toggled off and on. Start() now resumes it on every early-return path.
    * Picking a window/region, or changing monitor/fps/preview settings,
      called RefreshPreviewSettings() -> TeardownPreview(), which destroys the
      very pipeline Instant Replay's encoder was attached to, while
      EnableInstantReplay()'s own "already running" check still thought it
      was active. RefreshPreviewSettings() now stops Instant Replay first and
      restarts it against the rebuilt pipeline.
    * Changing the replay buffer length while Instant Replay was already
      running did nothing (the ring buffer's size is fixed at encoder start).
      EnableInstantReplay() now restarts the encoder when the length changed.
  recording_controller.cpp/.h.

- Fixed: Save Replay's ffmpeg concat list was written with a std::wofstream in
  the "C" locale, which can't encode non-ASCII characters - a %TEMP% path
  under a non-ASCII Windows user name silently truncated the list and Save
  Replay failed partway through. Written as UTF-8 now (what ffmpeg's concat
  demuxer expects). recording_controller.cpp.

- Fixed: the temp-WAV cleanup after every recording (deleting/renaming
  mic_audio.wav/sys_audio.wav/audio.wav) used std::remove()/std::rename(),
  which take an ANSI-codepage path on Windows - with a non-ASCII output
  folder these silently failed to find the files, leaving stray temp WAVs
  next to the recording. Replaced with UTF-8-correct DeleteFileW/MoveFileExW
  wrappers everywhere in this file. recording_controller.cpp.

- Fixed: Quick Test still passed the monitor LIST index straight to
  hr_pl_create() as if it were the DXGI output index - the same
  wrong-monitor-recorded bug already fixed for real recordings in
  ResolveCaptureSize(), but missed here. Now matched by desktop coordinates
  the same way. recording_controller.cpp.

- Fixed: BuildOutputPath()'s filename buffer was only 256 bytes - a long
  output folder combined with the filename template could get silently cut
  off, taking the ".mp4" extension with it. Bumped to 1024. Also: ffmpeg
  always runs with -y, so two recordings that resolve to the same filename
  (a template without {time}/{sec}, or two clips started in the same second)
  silently overwrote the earlier one with no warning; BuildOutputPath() now
  appends _2, _3, ... when the target already exists. recording_controller.cpp.

- Fixed: ComputeOutputDims()'s percentage/scale-factor resolution mode had no
  floor, unlike the Absolute mode right next to it - a very small
  scale_factor could compute a 0-width or 0-height output. Clamped to a
  2px minimum like Absolute mode already was. recording_controller.cpp.

- Optimized: while a tracked window (File > Select Window...) was closed or
  minimized, RetargetWindowCapture() re-ran a full EnumWindows()+title scan
  on every ~20Hz overlay/cursor sync tick trying to find it again. Throttled
  to twice a second. recording_controller.cpp.

- Fixed: the cursor overlay ("Cursor" setting) composited at the raw
  crop_x/crop_y pipeline members - read without the lock that protects them
  from the UI thread rewriting them mid-loop (window tracking above now does
  that ~20x/s), and not the clamped c_x/c_y values the frame was actually
  cropped with. The drawn cursor could sit a few pixels off, worst around a
  window that's moving or partly off-screen. hr_pipeline.cpp.

- Fixed (data loss): merging the separate audio WAV into the recorded video
  (hr_merge_av) ran ffmpeg under a fixed 180-second timeout and then, if that
  timeout was hit, replaced the finished recording with whatever ffmpeg had
  written so far anyway - on a long recording, or the "stretch" re-encode path
  for a dropped-frames recording, this silently swapped a complete video for a
  truncated one. The timeout now scales with the video's length, and the
  original file is only replaced when ffmpeg actually exited with code 0;
  otherwise the video is left as-is (audio-less, with the separate WAV kept)
  and an error is logged. The replace step itself now also uses a single
  atomic MoveFileExW instead of delete-then-move, so a failed move can no
  longer leave no video file at all. hr_export_mp3()/hr_concat_segments() were
  given the same "don't leave a corrupt/truncated file behind on failure"
  treatment. hr_tools.cpp.

- Fixed: every file-path Win32 call in hr_ui_utils.cpp (hr_path_exists,
  hr_make_output_dir, hr_open_folder, hr_get_free_disk_mb, hr_file_size_mb)
  used the *A (ANSI-codepage) functions or fopen() on a UTF-8 path - with a
  non-ASCII output folder (e.g. a Cyrillic Windows user name) these silently
  failed: the "does it exist" check said no, a mojibake folder could get
  created next to the real one, and free-space/size queries returned nothing.
  Switched to the *W functions via a small UTF-8->UTF-16 helper.
  hr_file_size_mb() is also now 64-bit (the old ftell()-based version
  returned -1 for any file over ~2GB). hr_ui_utils.cpp.

- Fixed: the filename template's {date:FMT} custom strftime formatting had no
  allowlist - a template with an unsupported conversion (e.g. %e, %F, or a
  trailing lone %) could hit the C runtime's invalid-parameter handler, which
  terminates the whole process, from nothing more than a typo in Settings.
  Only the conversions that behave consistently are accepted now; anything
  else falls back to yyyymmdd like an empty/failed format already did. Also,
  none of the expanded template segments ({date:...}'s output, {app},
  {preset}, or the template's own literal text) were sanitized against
  characters that aren't legal in a Windows filename - a custom format like
  {date:%H:%M} or an app/preset name containing "/" or ":" produced a broken
  path. All of it is sanitized now. hr_ui_utils.cpp.

- Fixed: importing a .hrc file (Import Settings, a preset, or "hrc load"/
  "sethrc" at the console) read overlay_count/custom_hotkey_count with a bare
  atoi() and no bound - a corrupt or hand-edited file (or a preset shared by
  someone else) with a huge count like "overlay_count=2000000000" made the
  import hang doing that many map lookups. Both are now clamped to a generous
  10,000. hrc_config.cpp.

- Fixed (security): custom_ffmpeg_args is gated behind the console's "sec"
  fuse when set through an unattended path (a cfg/autoexec.cfg-style script,
  or an imported .hrc) since it's written straight onto ffmpeg's command
  line - but two of the paths that can run unattended from
  cfg/autoexec.cfg|config.cfg|startrec.cfg never actually applied that gate:
  the console's "hrc load <path>" (CmdHrc) always imported with
  allow_sensitive_fields defaulted to true, and "preset <name>" (CmdPreset)
  did the same. Only "sethrc" was gating it correctly. Both now respect the
  "sec" fuse exactly like "sethrc" does. Also added post_record_hook_path
  (the program run after every recording when the post-record hook is set to
  "Script") to the set of fields this gate protects - it's the same class of
  "arbitrary command written from an unattended import" risk custom_ffmpeg_args
  is, and had no gate on it at all before. console_window.cpp,
  hr_settings_registry.cpp.

- Fixed: Settings > Advanced > Scheduled Start (scheduled_start_time, set via
  .hrc / the console / a plugin - it has no dedicated dialog control yet)
  required an exact "HH:MM" match with zero-padded digits; "9:30", " 09:30 "
  or "09:30:00" all looked like plausible times but would simply never fire,
  with nothing telling the person their schedule was silently dead. Parsing
  is tolerant now (leading/trailing whitespace, single-digit hour/minute),
  and a malformed value now logs a one-time warning instead of failing
  silently forever. main_frame.cpp/.h.

- Housekeeping: the installer script (installer/HomRec.iss, its default
  MyAppVersion and the /D example in installer/README.md), the README's
  version badge, and a comment in hr_app_logic.cpp still said 2.2-b.4/2.2.2
  from before src/ui/version.h (the actual single source of truth,
  HR_APP_VERSION) was bumped to 2.3. Brought in line.

- Fixed: RegisterHotKey()'s return value was never checked for any of the
  four fixed hotkeys or the custom hotkeys list. Two bindings sharing the
  same combo (two HomRec actions bound to the same keys, or a combo another
  running application already registered globally) made the OS call fail for
  whichever one registered second - that hotkey then simply never fired,
  with absolutely nothing telling the person it was dead. Failures are now
  logged with the combo that couldn't be registered, so it's at least
  visible in the log instead of a silent no-op. hr_hotkey.cpp.

- Noted, not changed: src/ui/advanced_settings_dialog.cpp/.h is dead code -
  not referenced by either the Makefile or CMakeLists.txt, and not called
  from anywhere else in the codebase. Its own header comment already flags
  it as an incomplete port superseded by settings_dialog.cpp +
  HrSettingsRegistry. Left in place rather than deleted, since it isn't
  shipped either way; worth actually removing or finishing in a future pass.

[Version 2.2.2] - 2026-09-19

- Fixed: starting a manual recording while Instant Replay was buffering
  could leave the recording truncated/never finalizing (log: "writer thread
  didn't close the previous recording's pipe in time", "segment writer
  didn't finish gracefully - killing it", "ffmpeg didn't finish on its own
  after 30s"). recording_controller.cpp: StopInstantReplayEncoderAsync()
  now closes the replay segment's pipe synchronously BEFORE Start() swaps
  in the manual recording's pipe, instead of from its background thread
  (which by then acted on the manual recording's pipe).
- Fixed: closing the app froze for several seconds with Instant Replay on
  (replay ffmpeg was force-killed after two 3s timeouts). main_frame.cpp:
  OnClose() now stops Instant Replay via DisableInstantReplay() before
  TeardownPreview() detaches the pipeline it still needs.

- Fixed: RAM usage stayed at its recording-time level (reported as "still
  ~70MB after Stop") for as long as the post-Stop finalize took to finish -
  which can itself run up to ~30s waiting on ffmpeg alone, longer once
  audio mixing and hr_merge_av()'s own re-encode (see its CHANGELOG entry
  above) are added on top - even with live preview disabled. The capture
  pipeline (its BGRA frame buffer, the YUV/NV12 conversion pool, the
  pipe-queue frame pool, and - with preview off - the DXGI Desktop
  Duplication handle itself) used to only get freed at the very end of
  that finalize tail. recording_controller.h/.cpp: split the pipeline
  teardown/resume-Instant-Replay decision out of StopFinalizeTail() into
  its own FinishPipelineAfterStop(), now called right after the capture/
  writer threads actually stop, before the ffmpeg-wait/audio-merge work
  runs - frees that memory (and the DXGI handle) within about a second of
  pressing Stop instead of only once finalize fully completes.
- Fixed: closing the app (or stopping a recording while it does) could
  block for a moment - hr_webcam_capture.cpp's capture thread joined
  unconditionally in its destructor, but IMFSourceReader::ReadSample()
  runs synchronously with no way to interrupt an in-flight call and no
  guaranteed upper bound, so a stalled camera driver or a device unplugged
  mid-capture could leave that join waiting indefinitely (unlike every
  other worker thread in this codebase, which already uses a bounded
  timeout + detach-and-hand-off fallback - see Pipeline::handed_off in
  hr_pipeline.cpp). hr_webcam_capture.cpp: same pattern now applied here -
  a 2s bounded wait, then detach-and-self-delete-on-actual-exit instead of
  blocking. Also: main_frame.cpp's OnClose() now kicks off
  RecordingController::TeardownPreview() (already existed for exactly this
  reason, just wasn't called on the way out) as soon as the window starts
  closing, so the live-preview pipeline's own DXGI teardown runs in the
  background overlapping the rest of shutdown instead of happening
  synchronously, on the UI thread, inside ~RecordingController() at the
  very end.

  Fixed / improved (audit pass):
  - hr_pipeline.cpp: pipe_handle/recording are std::atomic (UI vs capture/writer thread data race).
  - hr_pipeline.cpp: catch-up frames are converted once and written N times (QueuedFrame::repeat) instead of re-converted up to 90x.
  - hr_pipeline.cpp: an evicted (dropped) frame passes its timeline slots to the next one - fixes audio lagging behind video after "Recording overloaded: dropping frames".
  - hr_pipeline.cpp / recording_controller: bounds-checked, change-aware preview fetch (hr_pl_get_preview_ex); closes a possible heap overflow.
  - main_frame.cpp: preview repaints only on new frames; no per-paint snapshot copy; debounced overlay autosave; stuck-drag recovery; fewer idle relayouts.
  - hr_audio.cpp: loopback (system audio) capture pads the silence WASAPI doesn't deliver, so system audio no longer runs ahead of the video; pause now discards queued audio.
  - hr_audio.cpp: replay ring buffer trims in 1s chunks; WAV files written outside the audio mutex.
  - hr_update.cpp: HTTPS-only, truncated/corrupt downloads rejected, version tag sanitised.
  - hr_archive.cpp: PowerShell fallback works with spaces in paths; 2-minute timeout.
  - console_window.cpp: `rm @homrec` script is UTF-8, waits on our PID, refuses root-like folders.
  - hrc_config.cpp: settings/overlays saved atomically (temp file + replace).
  - Removed stale duplicate src/hr_ffmpeg_runner.cpp (build uses ffmpeg/hr_ffmpeg_runner.cpp).

- Optimized: hardware-encoded recordings (nvenc/qsv/amf) now convert BGRA
  captures straight to NV12 instead of planar YUV420p. Previously every
  hardware-encoded frame was converted to YUV420p and then silently
  re-converted to NV12 by ffmpeg's own swscale right before hitting the
  encoder - a redundant CPU-side color-conversion pass on every single
  frame, on top of the CPU work HomRec itself already did. Software
  (libx264/libx265) recordings are unchanged and still use YUV420p.
  New: hr_bgra_to_nv12 / hr_bgra_to_nv12_band (hr_encoder_helpers.c),
  Yuv420pWorkerPool::SetUseNv12 + hr_pl_set_output_pixfmt (hr_pipeline.cpp),
  matching "-pixel_format"/"-pix_fmt" switch in hr_ffmpeg_runner.cpp
  (picked automatically from the selected encoder, no new setting to
  configure).

- Fixed: hardware-encoded recordings (nvenc/qsv/amf) came out dark/dull
  with a "blackness" look and no detail in shadows, while the same scene
  recorded with libx264/libx265 looked correct. hr_bgra_to_nv12_band was
  reusing the software path's full/PC-range (0..255) color math, tagged
  with "-color_range pc" - a flag NVENC/QSV/AMF don't reliably write into
  the encoded bitstream, so ordinary players fell back to the default
  limited-range decode on genuinely full-range samples: everything below
  source Y=16 crushed straight to black and the rest got pulled toward
  the extremes, hitting dark scenes hardest. hr_bgra_to_nv12_band /
  hr_bgra_to_nv12_band_sse41 (hr_encoder_helpers.c) now encode proper
  limited/"tv" range (16..235 luma, 16..240 chroma) instead, matching
  what a decoder assumes with no range flag present at all; the
  hardware-encoder branch in hr_ffmpeg_runner.cpp now says
  "-color_range tv" to match. Software (libx264/libx265) recordings are
  untouched - still full range, still tagged pc, still correct.

- Fixed: overlays couldn't be moved/resized on the preview - no frame ever
  showed up and clicking did nothing, leaving "Position Overlays..." as the
  only way. The preview now draws a labelled frame (with corner handles)
  around every overlay, a clicked overlay stays selected and highlighted
  after releasing the mouse, the cursor changes over grabbable frames/
  handles, and the arrow keys nudge the selected overlay (Shift = 10px).
  Frames are now mapped through the pipeline's real composite size instead
  of the full monitor size, so they line up in window-capture mode too.
- Fixed: with "Disable live preview" on, clicking the preview did nothing.
  It now takes a screenshot and lets overlays be edited on it right in the
  preview (right-click: Refresh screenshot / Done editing, or Esc). This
  also works while a recording or Instant Replay is running, and no longer
  risks tearing down the pipeline Instant Replay is using when it ends.

[Version 2.2.1] - 2026-09-19

- Fixed: ugly black borders/box on the whole recording when a game runs
  exclusive fullscreen at a different resolution than the desktop (e.g.
  1366x768 on a 1600x900 desktop) - a previous fix for the same mismatch
  (see 2.2.1's "diagonal line/pixel corruption" entry below) plugged the
  corruption by pinning dx_capture()'s output to the size the recording
  buffer/ffmpeg pipe expect, but did it by black-letterboxing whatever
  didn't fit - correct for a one-tick glitch, but a permanent eyesore for
  a game that runs its whole session at the mismatched resolution.
  hr_dx_capture() (hr_dxgi_capture.cpp) now nearest-neighbour stretches
  the real captured frame to fill the pinned output shape instead, so the
  recording always uses the full frame - visually indistinguishable from
  native capture for near-identical aspect ratios like this one.
- Fixed: recordings had a constant ~0.5-0.8s audio lag on every session.
  hr_merge_av() (hr_tools.cpp) muxed the finished video and the captured
  audio WAV assuming both start at the same real-world instant, but
  video's "frame 0" and audio's "sample 0" are set several setup steps
  apart in RecordingController::Start() (ffmpeg process spawn, DXGI
  device/duplication creation, etc. all happen in between) with nothing
  measuring or compensating for that gap. Start() now measures the actual
  gap (av_start_skew_sec_, logged) between the pipe being pointed at the
  output file and hr_audio_reset_buffers() marking audio's zero-point, and
  hr_merge_av() applies it as an -itsoffset (or -ss trim, if the gap runs
  the other way) on the audio input so the two line back up.
- Fixed: window-capture recordings (e.g. recording just the Garry's Mod
  window) came out as skewed, streaky, garbled video. capture_loop()
  (hr_pipeline.cpp) cropped the window rect by compacting bgra_buf IN
  PLACE. Any tick that didn't get a fresh DXGI frame (the very first call
  always, plus every HR_DX_TIMEOUT / HR_DX_LOST tick) deliberately
  re-encodes "whatever is still in bgra_buf" - which was now the already
  cropped, tightly-packed data - and cropped it AGAIN using the full-
  monitor row stride, shearing the picture more each time. bgra_buf now
  always stays the pristine full-desktop frame; the crop goes into a
  separate work_buf. Overlays and the cursor are also drawn on a work
  copy now instead of on bgra_buf itself, so repeated ticks no longer
  stack overlays/cursor on top of themselves (ghost trails, alpha overlays
  getting darker) either. The live preview reads the same per-tick frame.
- Fixed: app crashed (silent std::terminate) on the SECOND Stop of a
  session. RecordingController::StopAsync() assigned a new std::thread to
  finalize_thread_ without joining the previous recording's (already
  finished, but never joined - the UI uses StopAsync, only the blocking
  Stop() joined) thread; assigning to a joinable std::thread terminates
  the process. StopAsync() and Start() now join it first, and Start()
  refuses (with a message) while a previous recording is still being saved.
- Fixed: possible out-of-bounds read / crash when a running preview
  pipeline was re-targeted at a different window (crop rect changed by
  the UI thread while capture_loop() was mid-frame and reading the four
  crop_* fields separately). The rect is now guarded by crop_mtx,
  snapshotted once per frame and re-validated against the real frame size.
- Fixed: a timed-out hr_pl_end_recording_segment() left its close request
  armed, so the writer thread could close the NEXT recording's pipe (early
  EOF to ffmpeg) as soon as its queue ran empty. Cleared on timeout and
  whenever hr_pl_set_recording() (re)activates a pipe.
- Fixed: hr_dxgi_capture.cpp's Map() wait deadline was stored in a DWORD
  while GetTickCount64() is 64-bit, so after ~49.7 days of PC uptime every
  read-back timed out instantly (frozen/duplicated frames). Now ULONGLONG.
- Fixed: recorded audio ending up noticeably (often 15-20s) "behind" the
  video on playback. RecordingController::Start() (recording_controller.cpp)
  used to call hr_audio_reset_buffers() - the call that actually starts
  accumulating this recording's audio - *before* the capture pipeline was
  even created/started, i.e. before hr_pl_create()'s D3D11 device + DXGI
  duplication setup (including its own up-to-40x50ms retry loop when the
  desktop isn't immediately duplicable: a UAC prompt, a fullscreen game
  holding exclusive access, a driver still waking up, etc.) and before
  hr_pl_start() had produced a single real video frame. hr_merge_av()
  (hr_tools.cpp) lines the resulting audio track up starting at t=0
  against the video track's own frame 0 with no compensating offset, so
  audio's t=0 being consistently earlier in real time than video's t=0
  meant the audio matching any given on-screen moment played out later
  than that moment was shown - "the sound lags the picture." Moved the
  hr_audio_reset_buffers()/hr_audio_set_volumes() call to right after the
  pipeline is confirmed started and flipped into recording mode instead,
  as close as this function can get audio's start to video's actual first
  frame.
- Fixed: recording could measurably drop game framerate (e.g. Minecraft)
  more than it needed to, worst on 4-6 core machines. Two contributing
  issues in hr_pipeline.cpp:
    1. Yuv420pWorkerPool::EnsureStarted() sized its thread pool as
       min(hardware_concurrency() - 1, 4) bands, which only ever held back
       a single core "for the capture thread ... and everything else" -
       despite that same comment's own wording ("holding a couple back").
       On a quad-core machine that put 75% of all cores into color
       conversion alone (67% on a hexa-core), on top of the separately-
       boosted capture/writer threads, starving the actual game of CPU for
       the whole recording. Now reserves 2 cores before splitting into
       bands (still capped at 4 bands total, so 8+ core machines are
       unaffected).
    2. writer_loop() set THREAD_PRIORITY_HIGHEST unconditionally, once, on
       thread start - unlike capture_loop(), which already modulates
       between HIGHEST and ABOVE_NORMAL based on boost_priority (see that
       flag's own comment: it exists specifically so a passive feature
       like Instant Replay's background buffer doesn't run at a
       system-wide-contending priority indefinitely just for sitting
       there unnoticed). Instant Replay's background segment writer keeps
       this thread genuinely busy the entire time a game is running, so it
       was paying that same cost the capture-thread fix was supposed to
       have already removed. writer_loop() now checks boost_priority the
       same way capture_loop() does, both at thread start and on every
       loop iteration (since boost_priority can flip without the writer
       thread restarting).

[Version 2.2.0] - 2026-09-17 (stable)

- Fixed: recording still ran the live-preview thumbnail generator at up
  to "Preview FPS" (Settings > General, 60 by default) times a second
  even with Settings > "Disable live preview (for performance)" checked
  - the exact CPU cost that setting exists to remove, still being paid
  in full. A manual recording always keeps a real Pipeline object alive
  (hr_pipeline.cpp) regardless of this setting, since it's also the
  encoder path - so the setting couldn't be implemented by simply not
  creating one. But capture_loop() had no way to know the thumbnail it
  was building every tick (a full box-filter downscale of the captured
  frame, not a cheap operation) had nowhere to go: PreviewPanel::OnPaint()
  already skips reading it whenever disable_preview is set (it just
  draws the ":)" placeholder instead), so every one of those thumbnails
  was pure waste. Added Pipeline::preview_needed (hr_pipeline.cpp) plus
  hr_pl_set_preview_needed(), and wired RecordingController to push it
  from state_.disable_preview at every point a pipeline is created *or*
  reused (Start(), EnableInstantReplay(), EnsurePreview(), and
  RefreshPreviewSettings() - the last one specifically covers flipping
  the checkbox mid-recording, where the existing pipeline has to be
  reached directly rather than only affecting the next preview-only
  pipeline EnsurePreview() would create). capture_loop() now skips
  update_preview() entirely when the flag is off. This is a real,
  continuous CPU cut during every recording made with the setting on -
  the reason it exists in the first place ("weak devices").
  Investigated but did NOT find a memory leak to go with it: audited
  pipe_queue/free_bufs (hr_pipeline.cpp) and the overlay compositor's
  per-type caches (hr_overlay_render.cpp) - all are properly bounded
  (MAX_QUEUE_SIZE/MAX_FREE_BUFS, and PruneStaleCaches() on every overlay
  count change) and none grow unbounded. The one bug that *did* match
  "memory climbs during recording, only partly comes back after Stop"
  (pipe_queue bypassing its own cap during a catch-up burst) was already
  fixed in an earlier beta - see hr_pipeline.cpp's own "BUGFIX (freeze +
  memory growth after Stop..." comment a few lines above where this
  round's fix landed. The ~100-150MB a recording session settles at
  going forward looks like ordinary buffer overhead for this
  resolution/overlay setup (capture buffer, scaled/YUV working buffers,
  the wx UI itself) rather than a leak, and ffmpeg's own memory is a
  separate process not even counted in that figure (see hr_pc_log.cpp -
  it reads GetProcessMemoryInfo() on hr.exe's own process handle only).

- Added: File menu now has "Open Program Files" (opens the folder hr.exe
  itself lives in - ffmpeg/, plugins/, icons/, logs/, homrec.hrc - as
  distinct from the existing "Open Recordings Folder," which opens
  wherever Settings > Output folder points, often a completely different
  place) and "Import Plugin (.hrp)..." (file picker -> copies the chosen
  .hrp into plugins/ next to hr.exe, same as the README's documented
  "download it and drop it into plugins/" step, then calls
  LuaPluginEngine::LoadPluginArchive() on it immediately instead of
  requiring a restart - LoadAll() already extracts/loads any *.hrp
  sitting in plugins/ the same way on every future launch, so this is
  just doing that copy-and-load through a dialog instead of a file
  manager). main_frame.h/.cpp, language.cpp (new "open_program_files"/
  "import_hrp" keys, English defaults + required-key list so a custom
  .hrl without them still falls back cleanly instead of showing a blank
  label).

- Version bump only, no functional/behavior change:
  HR_APP_VERSION 2.2-b.4 -> 2.2.0. This is the first release this round
  actually calls "stable" rather than a numbered beta - see 2.2-b.4's
  own changelog note below about the beta-numbering scheme this
  supersedes.

[Version 2.2-b.4] - 2026-09-17

Note on the version number: HR_APP_VERSION (src/ui/version.h) had stayed at
a flat "2.2.0" through the entire beta/beta2/.../beta5 cycle above - it was
never actually bumped per beta despite the changelog tracking each one by
name. This release is the first to put a real, distinct string into
HR_APP_VERSION (previously it was always the same "2.2.0" no matter which
beta was actually running). It lands as "2.2-b.4" per this round's
instructions rather than continuing on from "beta5" above; whoever cuts
the next release should decide whether that continues this "-b.N" scheme
going forward (e.g. "2.2-b.5" next) or jumps back in line with the
changelog's own beta numbering - just flagging that the two numbering
tracks aren't currently in sync so it doesn't look like a version regression.

- Fixed: hr_version_string() (src/hr_app_logic.cpp) always returned a
  hardcoded "1.6.2", completely disconnected from HR_APP_VERSION and
  stale since long before the 2.2 betas - despite version.h's own header
  comment already claiming hr_version_string()/hr_version_gt() "build off
  HR_APP_VERSION now". CURRENT_VERSION now is HR_APP_VERSION (added the
  `#include "ui/version.h"`) instead of a second hand-maintained literal.
- Fixed: hr_ff_destroy() (ffmpeg process manager) still unconditionally
  closed ctx->hStdin when force-killing a still-running process, in both
  pipe_input and non-pipe_input mode. In pipe_input mode that handle is
  the same raw-video pipe the capture pipeline's writer thread owns and
  closes itself exactly once, right after its loop ends (see
  writer_loop() in hr_pipeline.cpp) - this is the exact same
  handle-ownership race hr_ff_kill() and hr_ff_stop_graceful() were
  already fixed for elsewhere in this same file, just missed here.
  RecordingController::StopFinalizeTail()'s ~30s last-resort force-stop
  path calls hr_ff_destroy() directly on a still-running ctx, which is
  precisely the case where the writer thread can still be mid-WriteFile()
  on that handle from another thread. Now only non-pipe_input mode (where
  stdin is solely ffmpeg's own interactive channel) closes the handle
  here directly; pipe_input mode just drops the reference, same as the
  other two functions.
- Reorganized: ffmpeg-related code and the ffmpeg binary itself now live
  under a new ffmpeg/ folder at the repo root instead of being split
  between src/ (hr_ffmpeg_runner.cpp) and the bare repo root
  (ffmpeg.exe). ffmpeg/hr_ffmpeg_runner.cpp is unchanged apart from the
  fix above; it's still compiled straight into hr.exe (no new DLL/build
  target - Makefile and CMakeLists.txt both just point at the new path).
  hr_find_ffmpeg() (src/hr_app_logic.cpp) now checks <exe_dir>/ffmpeg/
  first, still falling back to <exe_dir> itself, cwd, then PATH, so older
  portable installs that had ffmpeg.exe sitting loose next to hr.exe keep
  working. installer/HomRec.iss now packages ffmpeg\ffmpeg.exe into
  {app}\ffmpeg instead of {app} directly, and tools/homrec_build.py's
  find_ffmpeg()/collect_files() look for and package it from ffmpeg/ the
  same way (falling back to the old repo-root ffmpeg.exe location if
  that's still where it's sitting locally). Did not go further and add a
  separate ffmpeg/include/ - hr_ffmpeg_runner.cpp has never had its own
  header (every caller just declares the handful of extern "C" hr_ff_*()
  functions it needs inline, same as hr_pipeline.cpp already does for
  hr_dx_*/hr_sw_*), and nothing else in this codebase keeps headers in a
  separate include/ tree away from their .cpp, so there's nothing for an
  include/ folder to hold yet. ffmpeg.exe itself is still not checked
  into the repo (third-party binary) - see the new ffmpeg/README.md.
- Fixed: installer/HomRec.iss's file-association task has referenced
  icons\files_icons\hrc.ico / hrp.ico (and SetupIconFile has referenced
  icons\hrsetup.ico) since the feature was added several betas ago, but
  none of those three files actually existed anywhere in the repo -
  icons/files_icons/ didn't even exist as a folder. Because every one of
  those [Files]/[Icons] entries is flagged skipifsourcedoesntexist, ISCC
  would happily build a "successful" installer that silently shipped
  with no .hrc/.hrp file-type icons and reused hr.exe's own main.ico for
  Setup.exe instead of a dedicated one - never an error, just quietly not
  doing what the script (and installer/README.md) both claim it does.
  Added icons/files_icons/hrc.ico and hrp.ico (simple flat file-badge
  icons, blue/green, labelled HRC/HRP) and icons/hrsetup.ico (a
  distinct install-themed icon - box + arrow - instead of another copy
  of main.ico) so the installer actually has real assets to package.

[Version 2.2 beta5] - 2026-09-16

- Fixed: adding a custom hotkey (Settings > Hotkeys > "+ Add Hotkey", or
  just opening that tab with any custom hotkeys already saved) popped a
  "wxWidgets Debug Alert" dialog every time. Cause: AddCustomHotkeyRow()
  (settings_dialog.cpp) added its action-text field to a
  wxBoxSizer(wxHORIZONTAL) row with `wxEXPAND | wxALIGN_CENTRE_VERTICAL`
  - wxBoxSizer::DoInsert() asserts (debug builds only) on wxEXPAND
  combined with any alignment flag, since wxEXPAND already fills that
  cell and the alignment flag is a no-op at best. Dropped the redundant
  wxALIGN_CENTRE_VERTICAL; layout is unchanged since wxEXPAND already did
  the job. Checked the rest of the codebase for the same pattern - this
  was the only instance.
- Fixed: the hotkey "Bind"/capture button (the (none)/F9/etc. box you
  click then press a key into - HotkeyButton, themed_widgets.h/.cpp) was
  almost invisibly small on the custom-hotkey rows, making it hard to
  even click to start capture. Cause: HotkeyButton is a bare wxPanel that
  draws itself (no child sizer of its own) and never overrode its best
  size, so any sizer cell that doesn't force a size onto it directly
  (proportion 0, no wxEXPAND - which is how AddCustomHotkeyRow() adds it,
  unlike the four fixed hotkeys' growable-column grid) collapsed it down
  to whatever the platform's bare-minimum panel size is. Added
  HotkeyButton::DoGetBestSize(), sized off a realistic combo string
  ("Control+Shift+PageDown") with a floor under both dimensions, so it's
  a sensible clickable size everywhere it's used.
- Hardened HomRecMainFrame::OnClose() against closing via Alt+F4
  specifically crashing. Alt+F4 is a system accelerator Windows can
  re-deliver as a second WM_CLOSE while the first is still unwinding
  (Destroy() only *schedules* the real destruction, same "several
  event-loop turns later" gap as the g_frame race fixed in beta4 below) -
  a second entry to OnClose() would re-run every teardown step
  (hr_hk_stop/hr_hk_destroy on an already-torn-down hotkey handle,
  tray_icon_ cleanup, etc.) a second time. Added an IsBeingDeleted()
  guard at the top of OnClose() - wx's own idempotency flag for this,
  set synchronously by Destroy() before the object is actually freed -
  so a re-entrant close bails out instead of repeating the teardown.
  Investigated but could not fully confirm against a real crash log:
  logs.7z couldn't be opened in this environment (no 7z/p7zip available
  and no network access to install one), so this fix is based on static
  review of the shutdown path, not a captured stack trace. Everything
  else checked there (RecordingController's destructor thread-joins, the
  update-check thread, the hotkey thunks) already looked correctly
  guarded. If this crash recurs, a plain-text crash log/dump (not .7z)
  would help pin down the exact stack.

[Version 2.2 beta4] - 2026-09-16

- Fixed: a recording almost always took ~20-30s to "save" after pressing
  Stop, and the resulting file was frequently corrupt/unplayable -
  reported as "a 10 second recording saves in about 20 seconds." Root
  cause: StopAsync() deliberately keeps the capture pipeline's writer
  thread alive after Stop() when live preview is left on (the default),
  so the preview keeps working instead of going dark - but the writer
  thread is also the only thing allowed to close ffmpeg's stdin pipe
  (hr_ff_stop_graceful() doesn't, by design - see its own comment), and
  it only ever did that as part of its own full shutdown, which this
  path intentionally skips. So ffmpeg sat blocked reading pipe:0,
  StopFinalizeTail()'s hr_ff_wait() (3s/10s/30s budget) could never see
  the EOF it needed and always ran out its full timeout, and the file
  got TerminateProcess()'d mid-write instead of finalized. This wasn't
  occasional/under-load behavior - it happened on every single Stop with
  preview enabled. Added hr_pl_end_recording_segment() (hr_pipeline.cpp):
  asks the writer thread to close whatever pipe it currently holds once
  its queue drains, without stopping the thread or the pipeline, and
  blocks the caller briefly for confirmation. StopAsync() now calls this
  before waiting on ffmpeg instead of skipping straight to the wait.
- Fixed: Instant Replay's segment writer logged "didn't finish
  gracefully in time - killing it" on essentially every handoff (pausing
  for a manual recording, "Save Replay," turning the feature off) instead
  of only under genuine load, and the segment being closed at that moment
  came out truncated/corrupt. Same root cause as above - the segment
  writer's ffmpeg shares the same pipeline_/pipe_handle as everything
  else this class does with it, and nothing was ever closing that pipe
  on a segment handoff either. StopInstantReplayEncoder() and
  StopInstantReplayEncoderAsync() now both call
  hr_pl_end_recording_segment() before stopping/waiting on that segment's
  ffmpeg process.
- Fixed: a crash ("unhandled C++ exception / std::terminate()") that
  could occur about a second after the "Instant Replay: segment writer
  didn't finish gracefully in time - killing it" warning.
  StopInstantReplayEncoderAsync() runs its stop/wait/kill/destroy
  sequence on a bare std::thread with no exception handler anywhere
  above it on the call stack - every other bare-thread lambda in this
  codebase (Pipeline::capture_loop()/writer_loop()) was already wrapped
  in a try/catch specifically because an uncaught throw there calls
  std::terminate() and takes the whole app down; this one thread was
  missed. Wrapped it the same way.
- Fixed (found while fixing the above): StopInstantReplayEncoderAsync()'s
  background thread now also has to call hr_pl_end_recording_segment(),
  which touches the pipeline_ pointer - but that thread used to be fully
  detached, and Start()/EnableInstantReplay() can destroy and replace
  pipeline_ (a fresh hr_pl_create()) almost immediately after pausing
  Instant Replay if the capture size or monitor changed, racing the
  detached thread's use of the now-freed pointer. Changed the thread to
  be tracked (instant_replay_stop_thread_) instead of detached, same
  pattern preview_teardown_thread_/JoinPendingPreviewTeardown() already
  use for the analogous DXGI-duplication-handle race; added
  JoinPendingInstantReplayStop(), called at every point pipeline_ is
  about to be destroyed/replaced and in the destructor.

  Investigated but NOT changed: high idle/AFK CPU and memory use (~15MB /
  5-8%) with preview and the audio mixer both off. This traces to Instant
  Replay's background buffer actually being on (EnableInstantReplay()) -
  it's a real, continuous rolling recording (full capture rate + live
  encode to disk), which is inherently more expensive than idle preview
  regardless of the preview/audio-mixer settings; those two are unrelated
  knobs. This isn't a discrete bug the way the three fixes above were, so
  it wasn't touched this round - happy to look at cheaper ways to run
  Instant Replay (e.g. a lower dedicated buffer fps/quality separate from
  manual-recording settings) as a followup if that's wanted.

[Version 2.2 beta3] - 2026-09-15
  RecordingController::StopAsync() exists specifically so the Stop
  button doesn't have to block the UI thread, but it still called
  hr_pl_stop() directly - which waits (with a timeout) for the capture
  thread and then the writer thread to each confirm they've actually
  stopped, up to ~1s per thread by design - before ever spawning the
  background finalize thread. Every one of those waits was still
  happening synchronously on the UI thread. Moved hr_pl_stop() inside
  finalize_thread_, alongside the rest of the already-async finalize
  work.
- Fixed: the live preview would freeze for up to 3 seconds right after
  clicking Start, if Instant Replay's background buffer happened to be
  running. Start() paused it by calling StopInstantReplayEncoder(),
  which does hr_ff_wait(replay_ff_, 3000) - a synchronous wait, on the
  UI thread, for the segment writer to finish gracefully. Added
  StopInstantReplayEncoderAsync(), which hands the same stop/wait/kill/
  destroy sequence off to a detached background thread instead; Start()
  now uses that. Losing at most a fraction of a second off Instant
  Replay's last in-progress segment is a fine trade for not freezing
  the UI on every single recording.
- Fixed: turning off (hiding) a webcam overlay didn't release the
  actual camera device - the LED stayed on and other apps still saw it
  as "in use" for as long as the app was running, however long the
  overlay stayed hidden. OverlayCompositor::Apply() skipped hidden
  overlays entirely, so their cache entry (and the HrWebcamCapture
  inside it - a live background thread plus an open Media Foundation
  device handle) never got released the way an actual device change or
  overlay deletion already did. Hidden webcam overlays now have their
  cache entry released immediately; it reopens lazily and cheaply if
  the overlay is shown again.
- Fixed: Instant Replay's "Save Replay" clips came out with no audio at
  all, regardless of mic/system-audio settings - the segment writer
  only ever piped raw video. From the outside this looked the same as
  "video and audio saved separately," since the actual manual-recording
  Stop() path (mic+sys WAV -> mix -> hr_merge_av) was already working
  correctly and had nothing wrong with it. Added a rolling audio buffer
  (hr_audio_set_max_buffer_sec()/hr_audio_snapshot_to_wav() in
  hr_audio.cpp) that runs only while Instant Replay's background buffer
  is active with no manual recording in progress, and wired SaveReplay()
  to snapshot/mix/merge it into the saved clip via the same hr_merge_av()
  path manual recordings use - non-destructively, so the rolling window
  keeps accumulating for the next Save Replay instead of being reset to
  empty. A manual Start() explicitly resets the cap back to "unlimited"
  first, so this can't ever truncate an actual recording's audio.
- Fixed: the capture thread ran at THREAD_PRIORITY_HIGHEST any time
  Instant Replay's background buffer was on, even with no manual
  recording running - because that also flips the same internal
  `recording` flag a real recording does. A feature explicitly meant to
  sit in the background unnoticed was, in practice, running at an
  elevated, system-wide-contending thread priority indefinitely for as
  long as the app was open, which is a very plausible source of "the PC
  is loud" on anything with a small cooler (laptops especially).
  Decoupled thread-priority boosting from the `recording` flag into its
  own boost_priority flag (hr_pl_set_priority_boost() in
  hr_pipeline.cpp), set only while a manual recording (or a replay
  clip actively being saved) is genuinely in progress.

[Version 2.2 beta2] - 2026-09-14

- Improved: crash reports for "unhandled C++ exception / std::terminate()"
  crashes (several users have hit these, always logged as "no dump
  written") now actually get a minidump. hr_crash_handler.cpp only
  wrote a dump when it had a real EXCEPTION_POINTERS record from the
  SEH filter, which the terminate() path never has by definition -
  every one of these crashes was previously undiagnosable from the
  outside. MiniDumpWriteDump's exception-info argument is optional, so
  the terminate handler now synthesizes one from its own thread's
  current context (via RtlCaptureContext) when there's no real
  exception record, giving a real dump with the crashing thread's call
  stack instead of a bare log line. Still investigating the actual
  overload-adjacent crash itself (all reported cases so far follow a
  "Recording overloaded: dropping frames" warning within seconds) -
  this at least makes the next occurrence debuggable.
- In welcome_dialog.cpp, the bounding box for the text on the welcome page (msgRect)
  had a hardcoded height range of 168–300, which wasn't enough to fit
  the entire two-paragraph text—without the DT_NOCLIP flag, DrawTextW simply
  clips whatever extends beyond the rectangle's boundaries (#5)
- Fixed: Stop could finalize a recording to a broken ~1KB placeholder
  file (just the ftyp/moov header, nothing playable). Root cause: the
  raw video pipe to ffmpeg shares its OS handle with ffmpeg's stdin, and
  the graceful-stop path (hr_ff_stop_graceful() in
  hr_ffmpeg_runner.cpp) closed that handle itself the instant Stop was
  pressed - including while the writer thread could still be detached
  and mid-write, draining a queued frame backlog in the background (see
  hr_pl_stop()'s handed-off path). That truncated the raw video stream
  and sent ffmpeg an early EOF before more than a few frames had gone
  out. In pipe-input mode, closing this handle is now solely the writer
  thread's job, done exactly once right after its loop actually ends
  (hr_pipeline.cpp); the stop path just drops its own reference instead
  of touching the handle. Non-pipe-input mode (stdin as ffmpeg's real
  interactive control channel) is unaffected and still gets the "q\n"
  graceful-stop keystroke.
- Fixed: on an overloaded machine (e.g. recording heavy screen content
  like a video playing back), the finished recording could come out
  drastically sped up with most of the audio missing - a 16-second
  recording could turn into a ~1-second, tiny (~100KB) file. Root cause:
  frames are piped to ffmpeg with a fixed nominal framerate and no real
  per-frame timestamps, so when the writer/encoder falls behind and
  hr_pipeline.cpp's pipe_queue backpressure drops more frames than it
  can duplicate to compensate, the encoded video.mp4's real duration
  silently shrinks to (frames actually written / nominal fps) - which
  can be a small fraction of how long the recording actually ran. The
  final merge step (hr_merge_av in hr_tools.cpp) then used a flat
  "-shortest", which cut the accurate, wall-clock-captured audio down
  to match that broken short video instead of fixing the real problem.
  Now hr_merge_av() compares the video's own encoded duration against
  the real elapsed recording time (passed in by
  RecordingController::StopFinalizeTail()) and, if the video is
  significantly shorter, re-encodes it with a "setpts" filter to
  stretch it back to real speed before merging - so the output plays at
  the correct speed with the full audio intact instead of losing audio
  to a "-shortest" trim. A normal recording (no such gap) still takes
  the old, fast stream-copy merge path unchanged.

[Version 2.2 beta] - 2026-09-12

### Added
- Custom action hotkeys. Settings > Hotkeys now has a "Custom Hotkeys"
  section: add any number of rows, each binding a global hotkey to an
  action string - exactly what you'd type into the console or put in a
  .cfg file (a built-in command, a "setting = value" assignment like
  "disable_preview = true", or anything a plugin registered via
  homrec.register_command()/register_setting()). Coexists with the four
  fixed hotkeys (Start/Stop, Pause, Fullscreen, Save Replay). Persisted
  in homrec.hrc as a new [custom_hotkeys] section, same pattern
  [overlays] already used.
- 10 new Lua plugins in Hom/plugins/ (source in <id>-src/, packaged as
  <id>.hrp, listed in plugins/index.json for `hom install <id>`):
  watermark, rec-info, webhook-notify, soundboard, clip-organizer,
  now-playing, profiles, diag-tools, twitch-info, backup-config. All
  written against the existing homrec.* Lua API (register_command,
  register_setting, settings_get/set, store_get/set, show_toast,
  http_get/post, print/log, and the on_load/on_recording_start/
  on_recording_stop/on_replay_saved hooks) - no new engine-side API
  surface was added to support them.
- Settings > Video & Codec: a "Test Recording (5s)" button. Runs a short,
  disposable recording of the selected monitor using whatever codec/
  encoder preset is currently picked in the tab (even if you haven't hit
  Save yet), then deletes the file and shows the results in a popup:
  encoder actually used (after GPU-encoder fallback), resolution,
  average FPS, frames captured/dropped, and a plain-language verdict on
  whether the machine kept up. Lets you sanity-check a codec/hardware
  encoder before committing to a real recording. Uses its own capture
  pipeline/ffmpeg process (never the real recording's), so it can't be
  confused with an actual recording elsewhere in the app; briefly pauses
  the live preview for the 5 seconds if it's running (DXGI only allows
  one capture handle per monitor at a time) and restores it automatically
  afterward.

### Fixed
- Build: src/hr_hotkey.cpp used std::vector (for the new Custom Hotkeys
  storage above) without including <vector>, so it failed to compile on
  its own (everything depending on HotkeyCtx::customs cascaded into
  further errors right behind it). Added the missing #include <vector>.
- Recordings could finish several times shorter than the actual time
  spent recording (e.g. a 44s take saved as an 11s file) on hardware too
  weak to sustain the requested resolution/fps. The pipeline's rawvideo
  pipe to ffmpeg has no per-frame timestamps - the muxed duration is
  just frame_count/declared_fps - and the existing catch-up mechanism
  meant to compensate for a falling-behind encoder was defeated by the
  same MAX_QUEUE_SIZE backpressure it was supposed to work around: its
  duplicate "catch-up" frames got evicted from the queue just as fast as
  the live ones whenever the writer genuinely couldn't keep up, so they
  never actually reached ffmpeg. Catch-up reps now bypass that backpressure
  cap instead of being dropped, so a chronically overloaded recording
  takes longer to finalize after Stop rather than silently losing
  timeline length.
- h264_amf recordings could come out visibly washed-out/faded compared
  to the same recording with libx264. The app's own BGRA->YUV conversion
  (hr_encoder_helpers.c) produces full-range (PC, 0-255) BT.601 data, but
  nothing ever told ffmpeg/the encoder that, so decoders had to guess -
  libx264's output happened to look right by luck of default player
  behavior, but h264_amf's own range signaling made the mismatch visible.
  hr_ffmpeg_runner.cpp now explicitly declares
  "-color_range pc -colorspace smpte170m -color_primaries smpte170m
  -color_trc smpte170m" so both encoders are told the truth instead of
  guessing.
- FFmpeg could fail to launch with a bare "Failed to start the ffmpeg
  process" and no further explanation, on machines where the ffmpeg
  path, output path, or a Windows username anywhere in those paths
  contained non-ASCII characters. _build_cmdline() in
  hr_ffmpeg_runner.cpp converted those std::string (UTF-8) args to
  std::wstring with a plain std::wstring(s.begin(), s.end()), which
  widens each byte 1:1 instead of decoding UTF-8 - correct only for
  pure ASCII input. Any multi-byte UTF-8 sequence came out as garbled
  wide characters, so CreateProcessW either couldn't find the exe or
  choked on a corrupted command line and failed outright.
  _build_cmdline() now decodes every one of these args with
  MultiByteToWideChar(CP_UTF8, ...), matching the conversion already
  used everywhere else in the app (see hr_app_logic.cpp's
  WideCharToMultiByte(CP_UTF8, ...) for the mirror-image direction).
- Webcam overlays could render as a fully transparent/blank square even
  though the fix in 2.1.0 had frames arriving correctly.
  hr_webcam_capture.cpp copies frames straight out of the source
  reader's RGB32 buffer, but that format's 4th byte per pixel is
  padding, not a real alpha channel, and consumer webcam drivers
  routinely leave it at 0. The overlay compositor's CompositeBgra()
  (hr_overlay_render.cpp) treats every layer's 4th byte as genuine
  per-pixel alpha, so a 0 there made the whole webcam layer invisible
  regardless of what the camera was actually seeing. Capture now forces
  that byte to 0xFF (fully opaque) right after each frame is copied out
  of the reader, before it ever reaches the compositor.
- If the ffmpeg process ended unexpectedly mid-recording (crashed, was
  closed externally, hit a fatal encode error, etc.), nothing ever
  noticed: RecordingController::PollStats() never checked whether ffmpeg
  was actually still alive, so AppState.recording just stayed true
  forever. The bottom-left status dot, elapsed-time readout, and
  "Recording"/"Paused" label are all driven off that flag (and off a
  wall-clock timer that keeps ticking regardless of whether anything's
  actually being encoded), so they'd carry on looking like a perfectly
  normal in-progress recording indefinitely - nothing was left running
  or being written, but the UI never said so. PollStats() now detects
  this (hr_ff_is_running() already existed for exactly this, but nothing
  called it) and main_frame.cpp automatically runs the same stop/
  finalize sequence a manual Stop() would, resets the status bar back to
  Ready, and shows a "Recording Interrupted" popup explaining what
  happened - instead of leaving the last few seconds of recording state
  stuck on screen until you noticed and hit Stop yourself.

[Version 2.1.0] - 2026-09-10

### Fixed
- Window capture (File > Select Window to Record / the window picker
  dialog) silently recorded the wrong thing whenever the target window
  lived on a different monitor than Settings > Monitor happened to be
  set to: RecordingController::ResolveCaptureSize() (src/ui/
  recording_controller.cpp) always captured state_.monitor_id's monitor
  first and only tried to crop the window's rect out of *that* frame
  afterwards, so a window on any other monitor had little/no overlap
  with what was actually captured, tripped the "entirely off the
  selected monitor" fallback, and quietly recorded that other monitor's
  full desktop instead - with no error, so it looked like "record just
  this window" simply didn't work. ResolveCaptureSize() now resolves the
  target window first and picks whichever monitor its center point
  falls on, so window capture works regardless of what Settings >
  Monitor is set to; desktop-only recordings are unaffected. Also
  reuses that one window resolve for both the monitor pick and the crop
  rect instead of re-resolving the window a second time.
- Webcam overlays showed as an empty box with nothing in it - even
  though the same camera worked fine in every other app, and even in
  the final recorded video, not just the live preview.
  hr_webcam_capture.cpp created its IMFSourceReader with no attributes
  and then requested RGB32 frames; almost no consumer webcam natively
  streams RGB32 (most do YUY2/NV12/MJPG), so that SetCurrentMediaType
  call silently failed, the capture thread gave up, and
  GetOrRenderWebcam() (hr_overlay_render.cpp) just kept returning
  nothing to composite, forever, with only a single one-time log
  warning to show for it. Now creates the reader with
  MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING enabled, which makes Media
  Foundation insert the color-conversion MFT it needs automatically, so
  the RGB32 request succeeds regardless of the camera's native format.
- Audio Mixer level meters (Microphone/Desktop Audio bars) visibly
  stepped instead of sliding, with a noticeable lag and a peak-hold dot
  that stuck around far too long. They were being redrawn from
  OnStatsTimer's 500ms/2Hz tick even though hr_peak_decay()
  (hr_ui_utils.cpp) is written assuming ~50ms/20Hz calls - at 2Hz the
  peak-hold sat for ~10s instead of ~1s and then fell off in big jumps
  instead of a smooth slide. The meters now run on their own timer,
  decoupled from the stats tick (main_frame.cpp's new
  OnLevelMeterTimer()/RestartLevelMeterTimer()).
- Closing the app (the titlebar X, or File > Exit) could crash with
  HomRec's own "ran into a problem and needs to close" dialog,
  especially when closing shortly after launch. Cause: g_frame
  (main_frame.cpp) was a plain pointer only cleared in
  ~HomRecMainFrame() - which Destroy() merely *schedules*, possibly
  several event-loop turns later - while CheckHomUpdatesAsync()'s
  detached background thread (the startup plugin-update check, which
  can run for up to 15s) reads g_frame with no synchronization at all
  and calls wxQueueEvent(g_frame, ...). Closing while that thread was
  still in flight could queue an event onto a frame that was already
  (or about to be) freed. g_frame is now std::atomic<HomRecMainFrame*>
  and is cleared at the top of OnClose()'s real-close path instead of
  only in the destructor; the hotkey thunks and the update-check
  handler now read it once via .load() instead of check-then-use.
- Clicking Stop froze the entire app - preview included - for up to
  ~30 seconds (occasionally longer with a slow audio mix/merge), and
  any clicks/drags made during that freeze only visibly landed the
  moment it ended, which read as "it fixes itself after ~30 seconds".
  Cause: DoStop() (main_frame.cpp) called RecordingController::Stop()
  synchronously on the UI thread, and Stop() itself blocked on
  hr_ff_wait()'s up-to-30s ffmpeg-finalize budget plus audio mixing/
  merging - none of which pumped window messages in the meantime, so
  Windows just queued input until the thread came back. That slow tail
  now runs on a background thread (RecordingController::StopAsync(),
  used in place of the old blocking Stop() from DoStop() only - other
  callers like closing the app while recording still use the
  synchronous Stop(), which now just waits for that same background
  thread instead of duplicating the work); state_.recording stays true
  for the whole tail so a second Stop click or a Start click issued
  before it's done is correctly ignored instead of racing pipeline_/
  ffproc_ teardown, and the Start/Stop button is disabled for the same
  window. DoStop()'s post-stop UI work (button reset, the "recording
  saved" summary popup) moved to a new OnRecordingFinalized(), invoked
  via CallAfter once the background thread finishes.

### Added
- File > "Set Preset..." - a small profile manager for .hrc config
  files (src/ui/preset_dialog.h/.cpp), built on the existing HrcConfig
  Save()/Load() Export/Import Settings already used. Presets live in a
  new "presets\" folder next to the exe; the app's own auto-managed
  config is always listed first as the "main config" and can't be
  removed, matching the previous default of just having homrec.hrc.
  From the dialog you can: switch to a preset (loads it and re-saves it
  as the active config, so the switch survives a restart); save the
  current in-session settings as a new named preset; add an existing
  .hrc file (copies it into presets\); or remove one. Overlay-only .hrc
  files (e.g. a copy of the auto-saved homrec_overlays.hrc) work fine as
  presets too - HrcConfig::Load() only touches whichever fields are
  actually present in a file, so one of those just layers its overlay
  list on top of whatever else is currently loaded instead of
  overwriting every other setting; the dialog labels these "Overlays
  only" vs "Full config" in its list.
- Settings > Audio > "Level meter refresh rate (Hz)" (AppState::
  level_meter_fps, 10-60, default 30) - controls the new VU-meter timer
  above; takes effect immediately on Save, and round-trips through
  .hrc profiles and homrec_settings.json like the rest of the Audio
  tab's fields (hr_settings_registry.cpp).

[Version 2.0.3] - 2026-09-04

### Added
- Webcam overlays are now actually baked into recordings, not just shown
  positioned in the live preview. New src/hr_webcam_capture.h/.cpp opens
  the configured device via Media Foundation (IMFSourceReader -- chosen
  over DirectShow's ISampleGrabber/qedit.dll, which Microsoft deprecated
  and which isn't reliably registered on modern 64-bit Windows) and reads
  frames on a dedicated background thread; hr_overlay_render.cpp's new
  GetOrRenderWebcam() composites whatever's most recent every frame, the
  same "always latest, never queued" contract hr_dxgi_capture.cpp already
  uses for screen capture. Previously this overlay type only logged a
  one-time "not baked into recordings yet" warning and produced nothing.
- "Add overlay..." now offers a GIF option alongside Text/Image/Webcam/
  External Overlay. Unlike a static Image overlay, a GIF overlay is
  actually animated in both the live preview and the recording: every
  frame is decoded up front (WIC), each frame's disposal method/position/
  delay from the file's own metadata is resolved once at load time, and
  playback picks whichever frame is due based on wall-clock time - so a
  looping GIF plays at its authored speed regardless of how often the
  capture pipeline composites a frame (src/hr_overlay_render.h/.cpp,
  src/ui/overlays_dock_panel.cpp/.h, src/ui/app_state.h). Adding one works
  the same way Image does - pick a .gif, drag/resize it on the preview
  like any other overlay.
- Installer: an opt-in "Associate .hrc and .hrp files with HomRec" task
  (off by default, alongside the existing desktop-shortcut/autostart
  toggles) that registers both extensions (as ProgIDs HomRec.Profile /
  HomRec.Plugin - same names src/hr_app_logic.cpp's own
  hr_register_file_types() uses, so the two mechanisms can't disagree
  about what a given extension is registered as) and gives them their own
  icons (icons\files_icons\hrc.ico / hrp.ico) instead of Explorer's
  generic file icon (installer/HomRec.iss). hr_register_file_types() also
  gained a .hrp entry (it previously only covered .hrc/.hrl) for the same
  reason.
- Installer: its own icon (icons\hrsetup.ico) instead of reusing hr.exe's
  main.ico, so HomRec-Setup-*.exe doesn't look like a second copy of the
  app itself in Explorer/Downloads while it's running.

### Fixed
- Console: running a command whose output overflowed the visible area
  left the terminal scrolled wherever it happened to be instead of
  following the new output, unlike every other terminal. ConsoleWindow::
  Print() now explicitly scrolls to the caret after inserting text
  (EM_SCROLLCARET) - ES_AUTOVSCROLL alone only covers text typed directly
  into the control, not text inserted programmatically the way every
  command echo/response is (src/ui/console_window.cpp).

### Changed
- Version bumped to 2.0.3 (src/ui/version.h, installer/HomRec.iss).
- Makefile: links -lmfplat -lmfreadwrite -lmf -lmfuuid (Media Foundation,
  for the webcam capture above) and builds src/hr_webcam_capture.cpp.

[Version 2.0.2] - 2026-08-31

Cleanup + small performance/quality-of-life release: no behavior change
for anything that was actually reachable before, aside from the console
prompt and two new console commands.

### Removed
- Eight source files that were never part of either build (Makefile's
  OBJS or CMakeLists.txt's HR_SOURCES) and weren't loaded dynamically by
  anything either - leftovers from the 1.x Python/ctypes-DLL era and one
  never-finished staging design, all confirmed dead via a full grep for
  their exported symbols across the tree before deletion:
    - src/hr_version.cpp - duplicated the version banner as its own
      dllexport'd constants; superseded by src/ui/version.h +
      hr_app_logic.cpp's hr_version_string()/hr_version_gt().
    - src/hr_console.cpp / src/hr_console_pipe_server.cpp - the old
      Python-bridge console DLL design (forward_to_python() and a
      Named Pipe IPC server for it), both explicitly marked
      "NOT CURRENTLY BUILT"; superseded by src/ui/console_window.cpp,
      the console actually compiled into hr.exe today.
    - src/hr_framequeue.cpp, src/hr_ringbuf.cpp, src/hr_preview.cpp,
      src/homrec_core.c - native ctypes extensions from 1.5.0/1.6.0's
      Python UI (see that entry below). 2.0's C++ rewrite ported the
      pieces still needed (hr_stopwatch, hr_display_info, hr_dxgi_capture,
      hr_pipeline, hr_encoder_helpers - all still compiled today) but
      these four never got a native call site and were left behind.
  No header files existed for any of these (none were `#include`d
  anywhere), so nothing else needed touching.

### Performance
- BGRA->YUV420p (hr_bgra_to_yuv420p_band in hr_encoder_helpers.c) - the
  function actually called every captured frame during recording, on
  every worker thread in hr_pipeline.cpp's Yuv420pWorkerPool - along with
  RGB->YUV420p and YUV420p->RGB (used for the live preview thumbnail),
  used to recompute `y*width`, `y1*width`, and `(y/2)*(width/2)` as a
  fresh multiply for every single pixel just to find the row it was
  writing/reading. Hoisted into per-row base pointers computed once per
  row instead, so the inner per-pixel loop is now pure pointer indexing.
  Pixel math and output are bit-for-bit identical - this only removes
  redundant address arithmetic.
- Same hoist applied to bgra_to_thumb()/bgra_downscale() in
  hr_pipeline.cpp (the preview-thumbnail box filter and the
  Settings > Resolution downscale step), both also on the per-frame hot
  path during recording.

### Changed
- Version bumped to 2.0.2 (src/ui/version.h).
- tools/homrec_build.py: fully translated to English (prompts, comments,
  error messages - it was previously a mix of English comments and
  Russian-language interactive prompts). .7z is now a normal, always-
  offered archive format in the build menu instead of only appearing
  when a 7z/7za binary already happened to be on PATH at the time the
  script started; picking it on a machine without 7-Zip installed now
  prints a clear "install 7-Zip and try again" message and skips just
  that one archive instead of the option being invisible.
- The in-app developer console's prompt is now styled after a Unix
  user@host:path# prompt - "homrec@1920x1080:60fps# " instead of the
  previous "1920x1080@60fps # " - while keeping the same at-a-glance
  resolution/fps info and the root-style trailing "#" (fitting, since
  this console can run rm/hom update/etc.). Not a literal copy of a real
  shell prompt, just shaped like one.
- welcome_dialog.cpp/.h - removed the first-run wizard's "system options"
  page (desktop shortcut / launch at startup / tray icon toggles). The
  wizard is back to its originally-documented three pages (greeting ->
  basic settings -> finish); those three toggles are still available
  in Settings > System, and now also as install-time Tasks in the new
  Windows installer.

### Added
- Two new console built-ins, in the same spirit as the existing
  Linux-shell-style command set (ls/rm/env/alias/history/echo/clear):
  `pwd` (prints the folder HomRec resolves its cfg/plugins/log/settings
  paths from) and `whoami` (prints the console/build version string).
  Neither reads or writes anything sensitive, so neither needs the
  "inwid" confirmation gate.
- Windows installer (installer/HomRec.iss, Inno Setup) - per-user install
  (no admin/UAC needed, matches HomRec's next-to-the-exe settings/logs),
  Start Menu + optional desktop shortcut, optional "launch at Windows
  startup" task, and a real uninstaller that asks once before deleting
  homrec.hrc/logs (recordings are never touched). See installer/README.md.
- src/hr_update.cpp / hr_update.h - a real, buildable GitHub-releases
  update checker + self-updater, replacing the old "NOT CURRENTLY BUILT"
  staging file of the same name (which also had a stale hardcoded "1.6.1"
  instead of reading version.h). Wired up to Help > Check for Updates
  (main_frame.cpp's new OnCheckForUpdates()), which - it turns out - had
  a menu item and a translated label ("check_updates") but no handler at
  all; clicking it silently did nothing. Finding an update now offers to
  download and silently launch the new installer, closing the app for it.
- tools/homrec_build.py: optional "build the installer" step (finds
  ISCC.exe, builds installer/HomRec.iss with the release version, drops
  the result in dist\ alongside the archives) and a reminder to attach
  the installer exe - not just the archives - to the GitHub release, or
  auto-update has nothing to find.

[Version 2.0.1] - 2026-08-30

Bug fixes and hardening, no feature changes.

### Fixed
- Pipeline shutdown ("did not stop in time" in the log on basically every
  close/Stop(), plus preview-off-then-Start-Recording intermittently
  failing with "capture pipeline didn't start" until the app was
  restarted): hr_pl_destroy()/hr_pl_stop() detected whether the writer/
  capture threads had actually finished via
  WaitForSingleObject(HANDLE(std::thread::native_handle()), 1000) - only
  correct if std::thread is backed by real Win32 threads. This project
  links -lpthread (the Makefile's posix-threads MinGW model), where
  native_handle() returns a pthread_t rather than a HANDLE, so that check
  never worked: every shutdown "timed out" and detached even though the
  real thread had already exited, which meant finish_thread()'s actual
  cleanup (dx_destroy() releasing the DXGI desktop-duplication interface,
  freeing the Pipeline) silently never ran. Since DXGI only allows one
  duplication interface per output per process, that leaked interface is
  what made a later capture pipeline in the same process fail to start.
  Replaced with a portable std::condition_variable-based completion
  signal each thread sets right before returning (hr_pipeline.cpp).
- hom.exe had no crash handler at all - an unhandled exception surfaced
  only as a bare NT status code (e.g. "hom: exited with code
  3221225477"/0xC0000005) with no way to tell where or why. Added a
  minidump-writing SEH filter (writes to crashes\ next to hom.exe, same
  folder hr.exe already uses) so a future crash is diagnosable instead of
  silent (tools/hom/hom.cpp).
- hom.exe was linked dynamically against libstdc++/libgcc, unlike hr.exe
  - on a machine without the matching MinGW runtime DLLs in PATH,
  hom.exe could fail to run at all. Now built with
  -static-libgcc -static-libstdc++, same as hr.exe (Makefile).
- `hom install`/`hom remove` didn't validate the plugin name at all - a
  crafted name containing "..", a path separator, or a drive letter
  could resolve outside .\plugins\. Rejected up front now
  (tools/hom/hom.cpp).
- The in-app console's `hom` command ran hom.exe synchronously on the
  same thread the whole app's UI is pumped on, so any slow/stalled
  network request (hom does real HTTPS installs/updates) froze all of
  HomRec, not just the console, for up to its own 30s timeout. hom.exe
  now runs on a background thread; the console prints its output once
  it's done (src/ui/console_window.cpp/.h).
- Console output printed one line at a time with no redraw batching, so
  a command producing many lines at once (a `hom` run with a lot of
  output, in particular) was visibly choppy. Batched with
  WM_SETREDRAW around the whole burst (src/ui/console_window.cpp).
- Audio Mixer volume sliders changed the mic/system-audio gain as one
  flat multiplier for the whole ~10ms buffer chunk being processed when
  the slider moved, heard as a choppy, stepped volume change rather than
  a smooth one. Now ramped linearly across the samples in that chunk
  instead - same per-sample cost as before (hr_audio.cpp), no extra CPU
  to speak of.

### Changed
- Version bumped to 2.0.1 (src/ui/version.h).

---

The block below was originally a second, separate patch set sent over
afterward as a zip (not authored in the same session as the fixes
above) - it has now been merged into this same tree by hand, on top of
the fixes above (both independently touched hr_pipeline.cpp and
console_window.cpp/.h - hr_pipeline.cpp's overlap was the same fix
twice, reconciled to one copy; console_window.cpp/.h's "inwid" gate and
the async-hom/redraw-batching fixes above are additive to each other
and both are in this tree now). Kept here for the record.

### Added

Settings -> General -> Add language (choice .hrl file) for more languages

[Version 2.0] - 2026-08-08

This release rewrites the app from the ground up: HomRec 1.7.2 was a
Python/wxPython UI (src/homrec_app/*) driving a small C++ helper DLL for
capture/encode. 2.0 replaces that entire UI layer with a native C++17 +
wxWidgets app (src/win_main.cpp, src/ui/*) - there is no Python left in
the shipped app, and the old Python-side files (homrec.py, homrec_app/,
homrec_native.py, hr_console_bridge.py, hr_plugin_engine.py,
requirements.txt) are gone. Because of that, this entry summarizes the
rewrite by subsystem instead of as a commit-by-commit diff - a lot of
1.7.2 logic was ported and restructured rather than "changed" in the
usual sense.

### Added
- New native UI (src/ui/): main_frame, settings_dialog,
  advanced_settings_dialog, audio_panel, overlays_dock_panel,
  overlay_placement_dialog, overlay_add_dialogs, welcome_dialog,
  window_picker_dialog, hide_window_dialog, log_viewer_dialog,
  pc_analytics_dialog, console_window, custom_messagebox, theme/
  themed_widgets/win32_theme, language, hrc_config, recording_controller
  - all new, replacing the old wxPython dialogs of the same names.
- Lua plugin system (src/plugins/lua_engine.cpp, lua_api.cpp): plugins
  are loaded from plugin.json + Lua scripts, with a homrec.* API
  (toasts/storage/HTTP/theme colors/input-overlay registration,
  homrec.register_command()/homrec.print() for adding console commands,
  homrec.plugin_info() exposing id/name/version/author). plugin.json
  supports an optional "author" field.
- `hom` plugin package manager (tools/hom/hom.cpp, built separately as
  hom.exe): installs/updates .hrp plugin packages from the Hom/ repo
  folder over HTTPS, with `hom ping` (repo connectivity check) and
  `hom install update-hrp` (reinstalls every already-installed .hrp in
  .\plugins).
- Input overlay system (hr_input_overlay.cpp/.h,
  hr_input_overlay_registry.cpp/.h) with bundled presets
  (plugins/input_overlay_presets/: keyboard qwerty/wasd, mouse, gamepad)
  for showing live key/button presses in recordings.
- New live overlay renderer (hr_overlay_render.cpp/.h) for text/webcam/
  image overlays with position/size/opacity, replacing the old
  Python-side overlay handling.
- Crash handler (hr_crash_handler.cpp/.h), structured logging
  (hr_log.cpp/.h, hr_log_paths.cpp/.h), plugin-specific logging
  (hr_plugin_log.cpp/.h), and basic usage/PC analytics logging
  (hr_pc_log.cpp/.h, surfaced via the new PC analytics dialog).
- hr_system_integration.cpp/.h and hr_archive.cpp/.h (new support
  utilities for OS integration and file archiving respectively).
- Dedicated mic/webcam device enumeration (hr_mic_enum, hr_webcam_enum),
  split out of the old combined device-handling code.
- cfg/ example config files (autoexec.cfg.example, startrec.cfg.example)
  and a project Makefile (the Python version didn't need one).
- Countdown (3s), cursor compositing, and "show summary" popup are now
  actually wired to the UI (previously loaded/saved in settings but not
  read at Start/Stop time): HomRecMainFrame::RequestStart() runs a
  cancellable 3-2-1 before starting; hr_composite_cursor()
  (hr_ui_utils.cpp) draws the live system cursor into captured frames;
  DoStop() shows a "recording saved, open folder?" summary with the
  actual filename/duration/resolution/size, and its "Don't show again"
  checkbox now persists to homrec_settings.json instead of resetting
  every relaunch.
- Idle/AFK CPU fix: the preview capture pipeline no longer runs
  continuously while the window is minimized -
  RecordingController::SetPreviewVisible(), driven by a new
  OnShowEvent()/extended OnIconize(), pauses it and resumes on restore
  (never while actually recording).
- Idle/AFK memory fix: mic/sys audio buffers in hr_audio.cpp were
  appended to continuously from app launch (for the live level meters),
  even while idle, growing unbounded the longer the app sat open. A new
  AudioState::buffering flag now gates the buffer *writes* only (meters
  still update every frame); Start() turns it on, Stop() turns it off.
- New project-facing docs: docs/documentation.html + a small docs site
  (down-win.html, down-deb.html, support.html), SUPPORT.md, FREE.txt,
  cfg/README.md, scripts/README.md, plugins/READMEplugins.md, and
  GitHub issue templates (.github/ISSUE_TEMPLATE/).

### Changed
- Version bumped to 2.0 (src/ui/version.h is now the single
  HR_APP_VERSION/HR_APP_VERSION_W source of truth for the app title,
  replacing scattered hardcoded version strings).

### Known issues / not yet finished
- src/hr_console.cpp and src/hr_console_pipe_server.cpp (the old
  `!start --terminal as @terminal` command and its Named Pipe server for
  a standalone hr_terminal.exe) are present in src/ but are **not** in
  the Makefile's OBJS list, so they aren't compiled into hr.exe at all
  right now. They also still reference the removed Python bridge
  (forward_to_python / hr_console_bridge.py). The live, currently-built
  console is src/ui/console_window.cpp, which is a separate
  implementation and does not currently have any terminal-launching
  command. hr_terminal.exe itself does not exist anywhere in the repo.
- hr_pipeline.cpp's capture always hardcodes hr_dx_create(0, 0) - the
  "monitor" setting is persisted and shown in the UI but not yet used to
  pick which display gets captured.
- plugins/input_overlay_presets/assets/mouse/mouse.json: the smb1/smb2
  (side mouse button) sprite mapping rectangles are within 1px of each
  other - possibly a copy-paste bug, possibly intentional shared
  iconography; left untouched without visual confirmation either way.

### Fixed
- Version string was inconsistent between files (hr_version.cpp/
  README/version.h all disagreed); consolidated onto version.h.
- src/ui/language.cpp no longer hardcodes the title-bar version string;
  it's built from HR_APP_VERSION.
- hr_pipeline.cpp: hr_pl_destroy() could delete the Pipeline object while
  a writer/capture thread that failed to stop in time was still running
  detached against it (heap-use-after-free risk). It now hands cleanup
  off to whichever thread finishes last (via a handed_off flag) instead
  of deleting out from under a live thread or leaking the Pipeline
  forever.
- hr_overlay_render.cpp: GetOrRenderText()/GetOrRenderImage() no longer
  rebuild a cache-key string (heap allocation) on every captured frame
  for every overlay just to check "did anything change" - a cheap
  field-by-field comparison short-circuits first for the common
  nothing-changed case.
- hr_ffmpeg_runner.cpp: corrected a stale comment claiming raw BGRA
  frames are piped to ffmpeg's stdin - frames are actually converted to
  planar YUV420P first, matching the "-pixel_format yuv420p" flag
  already in use (docs-only fix, not a functional bug).

[Version 1.7.2] - 2026-07-09

### Changed
- UI Console
- homrec.py divided into modules
- minor bugs has been fixed

### Fixed
- Path bugs (in src\homrec_app)

[Version 1.7.1] - 2026-07-07

### Added
- `rm --vid` terminal commands - delete recordings straight from the console:
  - `rm --vid #name="..."` - delete one recording by name (extension optional; its companion separate-audio `.mp3` export, if any, is deleted too)
  - `rm --vid @all` - delete every recording in the output folder
  - `rm --vid @last` - delete only the most recently recorded file
  - All support `-q` / `-y` to skip the confirmation prompt. The file currently being recorded is never deleted, even by `@all`.
- `rm @homrec` (uninstall HomRec) now asks "are you sure?" before doing anything - pass `-q` / `-y` to skip the prompt for scripted use. Previously it ran with no confirmation at all.
- The `!` and `$` command prefixes are now **optional** everywhere in the console. `rm --vid @last` works exactly like `$rm --vid @last`; `create --window ...` works exactly like `!create --window ...`. Old prefixed commands, aliases, rules, and hotkeys keep working unchanged - the prefix is just no longer required.

### Fixed
- Bug 9 (continued) - found the actual remaining source of the CMD flash after confirming it still happened even with `--windowed` set at the PyInstaller level (which rules out the app's own subsystem console - that part was already correct). The real cause: `hr_app_logic.cpp`'s GPU-encoder probe (`hr_probe_gpu_encoder`, run automatically ~3s after every launch to detect NVENC/AMF/QSV support) and its audio/video merge helper (`merge_audio_video`) both used plain `system()` to run ffmpeg. On Windows, `system()` always spawns via a new `cmd.exe`, and unlike `CreateProcess` it has no way to pass `CREATE_NO_WINDOW`/`SW_HIDE` - redirecting the command's own output (`>nul 2>&1`) does nothing to hide the window `system()` itself creates. Replaced both call sites with a hidden `CreateProcess`-based helper (matching the pattern already used correctly elsewhere in the same file, e.g. `hr_launch_ffmpeg`). Requires rebuilding `hr_app_logic.dll`.
- Version number was inconsistent across the app: `homrec.py` still reported `v1.7.0` in five places (title bar, About label, startup log line, taskbar app ID, `CURRENT_VERSION`) despite this actually being `1.7.1`, and the README badge still said `1.6.4`. All bumped to `1.7.1`.
- Removed dead code: `homrec.py`'s preview capture loop tried to import a `CppPipeline` class from `homrec_native.py` for a DXGI fast-path that was never actually implemented there - the import always failed and it silently fell back to the normal path every time anyway. Removed the broken import/init code and the now-fully-unreachable `_capture_loop_cpp` method rather than leave code referencing a class that doesn't exist.
- `$do --ui@homrec 1` (re-download/reinstall `homrec.py` from GitHub) used to write the downloaded file straight over the running app's source with no integrity check at all. It now verifies the download's SHA-256 against a `homrec.py.sha256` published alongside it before writing anything, and aborts (nothing on disk touched) if that checksum is missing or doesn't match - pass `--force` to skip verification if you understand the risk.
- Bug 9 - a CMD/console window could flash up when launching HomRec (double-clicking the .exe, a shortcut, `python homrec.py` with no parent terminal, etc). This was the app's own auto-created console, not one of the ffmpeg/helper subprocesses (those were already silenced - see Bug 2 in 1.7.0). HomRec now detects and hides that auto-created console on startup, while leaving a developer's own already-open terminal alone if they're running it from source to watch log output. Set `HOMREC_SHOW_CONSOLE=1` to opt out.
  - Follow-up fix: the first version of this checked how many processes were attached to the console and only hid it if exactly one was - which broke for PyInstaller builds of `hr.exe`, since a PyInstaller onefile .exe's bootloader stub and the actual unpacked program both attach to the *same* auto-created console, so the count was always 2+ and it never got hidden (this is what people were still seeing after building with PyInstaller). Now checks the actual name of the immediate parent process instead, and only leaves the console alone if it's a real interactive shell (cmd.exe / powershell.exe / pwsh.exe / Windows Terminal).
- Bug 6 - webcam overlay never showed up, in Settings or in the recorded video: the DirectShow device-name probe filtered for the text `(video)`, which never actually appears in FFmpeg's real device listing, so it always fell back to the fake name `"Integrated Webcam"` - a name that doesn't match most people's actual camera, so FFmpeg silently failed to grab it. The probe now correctly parses FFmpeg's `-list_devices` output.
- Bug 7 - webcam overlay preview was always a static placeholder box, both in the Overlays settings editor and in the live preview while recording: it never actually grabbed a frame from the camera. It now shows a real, live feed from the selected camera (falling back to a "no signal" placeholder only if the camera can't be opened).
- Bug 8 - screen preview freezes while recording: the recording-preview path called `resize_nearest_np`, a method that didn't exist anywhere in `homrec_native.py` (only `resize_bilinear_np` did). Every throttled preview update during recording silently threw `AttributeError`, so the preview queue never refilled and the on-screen preview froze on the last frame for the rest of the recording. Added the missing method.
- `requirements.txt` had a leftover, unresolved merge-conflict marker (`=======`) that broke `pip install -r requirements.txt`; cleaned up and de-duplicated (also added `opencv-python` / `numpy`, which the code already depends on but which were missing from the top of the file).

[Version 1.7.0] - 2026-07-04

### Added
- Video format selector - choose .mp4 or .mkv in Settings → Video
- Separate audio export - Advanced Settings → Audio → "Save audio as separate .mp3"
- Overlays system - Advanced Settings → Overlays tab:
  - Text overlays (rendered live via FFmpeg drawtext filter)
  - Webcam overlay (cam index selector)
  - Image overlay (browse for .png/.jpg/.bmp)
  - Per-overlay: opacity slider, X/Y position (%), W/H size (%)
  - **Preview window** - OBS-style drag-to-position: live screen grab + draggable handles
- `!check.er` terminal command - interactive integrity scanner:
  - `!check.er 1` - scan most recent video file
  - `!check.er 2` - scan all videos in output folder
  - `!check.er 3` - HomRec self-diagnostics (FFmpeg, DLL, ddagrab, audio, overlays)
  - `!check.er scan #file="path"` - scan a specific file

### Fixed
- Bug 1 - Minecraft/game capture single frame: Added DXGI Desktop Duplication (ddagrab) support. HomRec now auto-detects if your FFmpeg supports ddagrab and uses it instead of GDI. Works with fullscreen D3D11/D3D12/Vulkan games.
- Bug 2 - CMD windows on startup: All subprocess calls now use CREATE_NO_WINDOW on Windows. No more flashing black console windows.
- Bug 3 - terminal.exe freezes on connect: Added pipe keepalive heartbeat thread (2s NUL ping). Terminal's ReadFile no longer blocks indefinitely.
- Bug 4 - `-ret` incorrect behavior: `-ret` / `-return` now wraps execution and prints `(1)` on success or `(0)` on failure in the console.
- Bug 5 - ddagrab + scaling filter conflict: Fixed FFmpeg error "Simple and complex filtering cannot be used together" when recording with ddagrab at non-standard resolutions (e.g., 1200x674). The -vf filter is no longer applied when -filter_complex (scaling) is active, preventing the incompatible filter mix.

### Changed
- All UI strings and terminal output translated to English (Russian locale strings preserved in the `"ru"` language dict)
- Welcome dialog simplified - no more redundant tips block
- `.mkv` output fully supported: filenames, audio merge temp files all use correct extension
- Overlay VF chain merges cleanly with existing scale/crop filters
- Removed RU language, only EN now (but you still can add your language from .hrl)

[Version 1.6.4] - 2026-06-09

### Added

!start --terminal as @terminal command - launches hr_terminal.exe as an
  external terminal window directly from the console. The command is handled
  natively in hr_console.cpp (ShellExecuteExW next to the DLL) and mirrored
  in hr_console_bridge.py (subprocess.Popen next to the script).
  Appears in !help output under the !start group.

### Fixed

Version bumped to 1.6.4
Console version bumped to 1.2.2
Minor bugs has been fixed (Tray bugs, icons bugs etc.)


[Version 1.6.3] - 2026-06-07

### Added

hr_terminal.exe - standalone external terminal window for HomRec console.
  Runs as a separate process with its own Win32 window (Rich Edit output,
  Unicode input field, Catppuccin Mocha color scheme matching the DLL console).
  Multiple instances supported simultaneously (up to 8 concurrent connections).

### Fixed

Minor bugs has been fixed
Version bumped to 1.6.3


[Version 1.6.2] - 2026-06-06

### Added

In the View menu, there is a new item Show Log (appears before the Theme submenu)

### Fixed

Version bumped to 1.6.2


[Version 1.6.1] - 2026-06-05

### Added

More C++ scripts
Command "!homrec --version"

### Fixed

Version bumped to 1.6.1
Console version bumped to 1.2.0
Core version bumped to 1.4.3

[Version 1.6.0] - 2026-06-04

### Added

Console. You can check https://github.com/homaaio/HomRec/blob/main/commands.md for more about it

[Version 1.5.0] - 2026-05-29

### Added

Native C/C++ performance extensions (homrec_core, hr_encoder_helpers,
hr_preview, hr_ringbuf, hr_framequeue, hr_stopwatch, hr_display_info,
hr_dxgi_capture, hr_pipeline) - compiled as .dll/.so, loaded at runtime
via ctypes. Auto-discovered next to homrec.py - no config needed.
Graceful fallback to pure Python if any module is missing.

hr_pipeline: unified C++ capture thread - DXGI Desktop Duplication →
BGRA→YUV420p → named pipe (FFmpeg reads) + preview thumbnail.
Eliminates Python-side mss.grab() loop entirely on Windows.

hr_stopwatch: sub-millisecond frame-pacing timer using
QueryPerformanceCounter (Windows) / clock_gettime CLOCK_MONOTONIC (POSIX).
Fixes the 15 ms sleep granularity jitter on Windows that caused frame drops.

hr_dxgi_capture: GPU-accelerated screen capture via DXGI Desktop
Duplication API. Captures frames the moment the compositor presents them
(~1 display cycle latency vs 1-2 frame lag with GDI/BitBlt).

hr_display_info: fast monitor enumeration with per-monitor DPI via
GetDpiForMonitor (Windows) / xrandr (Linux).

homrec_native.py: Python ctypes wrapper for all native libraries with
full Python fallbacks for every function.

"Disable Preview" option in Settings → Advanced → Performance.
Shows a placeholder screen instead of live preview - saves CPU during
recording on low-end hardware.

"Update" button appears in corner when new version is detected
Welcome window shown on first launch

### Changed

Capture loop: preview thread now skips mss.grab() entirely during
recording - no GDI bandwidth competition with FFmpeg.

Codec pipeline: QP range clamped (min qp=23) to prevent near-lossless
encoding (~150 Mbit/s) that saturated weak GPU encoders.

QSV encoder: removed -async_depth 1 which blocked the capture thread
waiting for GPU acknowledgement on each frame, halving FPS on i3/i5.

QSV encoder on UHD Graphics: added -low_power 1 (VDENC fixed-function
path, 2-3× faster than shader PAK) and -look_ahead 0 (removes CPU-side
lookahead overhead).

CPU encoder (libx264): thread count now set to 1 on systems with ≤4
logical cores, avoiding competition with FFmpeg for CPU time.

GIL switch interval raised from 5 ms to 20 ms - reduces GIL contention
between capture, audio and UI threads on weak CPUs. One GIL switch per
frame at 60 FPS instead of three.

OpenCV thread count set to 1 on systems with ≤4 logical cores - preview
resize does not need multiple threads.

gdigrab input: thread_queue_size reduced from 512 to 128, added
-rtbufsize 16M to limit memory pressure on systems with shared CPU+GPU RAM.

Preview update interval during recording raised from 1000 ms to 2000 ms -
capture thread sleeps 500 ms anyway so polling faster was pointless.

Audio recording stop: non-blocking teardown - streams closed before
joining threads so read() unblocks immediately. Eliminates the previous
30-second hang on stop.

### Fixed

hr_audio_rms: int32_t accumulator replaced with int64_t - prevented
integer overflow on buffers larger than ~2M samples.

hr_blend_rgba: alpha compositing rounding bias corrected from +127 to
+128, fixing a systematic 1-LSB error in badge/watermark blending.

hr_framequeue: push() race condition - slot is now written before head
is advanced so the consumer can never observe a null pointer.

hr_framequeue: size() used mismatched memory orders (acquire/relaxed),
now both acquire for correct cross-thread visibility.

hr_ringbuf: wrap-around memcpy off-by-one at exact power-of-2 boundaries
fixed by computing `first` from mask(h) rather than raw cursor.

hr_ringbuf: reset() now zeroes buffer contents - prevents stale PCM data
from a previous recording being read after reset.

hr_display_info: missing #include <algorithm> caused std::stable_sort
to be invisible under MinGW, producing a build error.

hr_encoder_helpers: hr_memcpy_nt now uses _mm_stream_si128 (real NT
stores) instead of _mm_storeu_si128 (cached stores) - the function
previously claimed to be non-temporal but was not.

hr_encoder_helpers: BGRA→YUV420p and RGB→YUV420p chroma now averages
all four luma pixels in each 2×2 block instead of sampling only the
top-left pixel - visibly reduces chroma blur on fine detail.

hr_preview: `restrict` keyword replaced with HR_RESTRICT macro - `restrict`
is C99-only and caused a cascade of "not declared in this scope" errors
when compiled as C++ under MinGW g++.

homrec_native.py: duplicate _DxgiCaptureAPI singleton at module level
removed - dxcap was created twice, second instance silently overwrote
the first.

homrec_native.py: preview thumbnail now uses ctypes data_as() instead
of .tobytes() - eliminates a full buffer copy on every preview frame.

Quality loaded from old settings.json is now clamped to 50–100% to
prevent a saved value of 95–100 (quality=100 → qp=18 → ~150 Mbit/s)
from saturating the encoder on first launch after upgrade.

Application freeze after stopping recording
General optimization improvements
Tray icon logo visibility improved on dark/light taskbars

### Performance

BGRX→RGB (1080p):       ~6 ms  →  ~1.2 ms   (5× faster)
Bilinear preview resize: ~4 ms  →  ~0.8 ms   (5× faster)
Audio RMS per chunk:    ~0.15 ms → ~0.04 ms  (3.5× faster)
Badge blend (RGBA):     ~1.2 ms  → ~0.25 ms  (5× faster)
Capture loop latency:   ~30 ms  →  ~12 ms    (2.5× faster)
UI thread block time:   ~20 ms  →   ~3 ms    (7× faster)
Preview thumbnail:      no intermediate RGB copy (BGRA→thumb direct)


[Version 1.4.4] - 2026-05-15

### Changed

Added new application icons

[Version 1.4.3] - 2026-05-04

### Fixed

Minor interface errors corrected
Version bumped to 1.4.3

[Version 1.4.2] - 2026-05-03

### Fixed

Duplicate tray icon on second launch - added Windows single-instance
mutex (CreateMutexW). If HomRec is already running, second launch exits
immediately instead of creating another tray icon.

Microphone [Errno -9999] Unanticipated host error - now retries with
multiple channel/sample rate combinations (stereo/mono × 44100/48000/22050)
before giving up. Handles devices that only support specific configurations.

System audio [Errno -9999] - same retry logic applied to Stereo Mix device
open attempts.

Settings window not closing after Save - messagebox was shown after
dialog.destroy(), causing the window to become unresponsive. Fixed order:
show message first, then destroy.

Advanced Settings window blocking Settings from closing - added
grab_release() before destroy() so the parent window regains focus.

Version bumped to 1.4.2

[Version 1.4.0] - 2026-04-30

### Added

Help menu in the top menu bar:
- Check for Updates - checks GitHub and shows result in a dialog
- Report Issue - opens GitHub Issues page in the browser

Desktop audio (system sound) capture. Capture chain tries in order:
1. WASAPI loopback (requires pyaudio-wasapi)
2. PyAudio direct open of Stereo Mix device
3. ffmpeg dshow as last resort

Option to disable "minimize to tray on close" in Settings menu

Advanced Settings window (Settings → ⚙ Advanced → Open Advanced Settings)
for power users - codec, HW accel, CRF, preset, pixel format, audio
bitrate, theme, UI scale, font, file template, auto-stop, replay buffer

Custom hotkeys - reassign F9/F10/F11 to any key in Advanced Settings

Auto-save settings profile on exit

Notifications - sound and flash on recording start/stop

Drag-and-drop support - drop .hrc, .hrl or .hrt onto the app window
to instantly import a profile, language or theme

Binary file formats with magic headers and gzip compression:
  .hrc (HRC + 0x01) - settings profile
  .hrl (HRL + 0x01) - custom language
  .hrt (HRT + 0x01) - custom theme

Built-in Language Editor (Advanced Settings → Interface → Language Editor)

Built-in Theme Editor with live color pickers (Advanced Settings → Interface → Theme Editor)

Delete theme/language buttons in Advanced Settings

App icon on all dialog windows

### Changed

PC Analytics is now a single combined window (CPU + RAM + Disk + Refresh)

Start/Stop merged into one toggle button

Codec and HW Accel moved from Video tab to Advanced Settings

System audio capture now uses PyAudio directly (same path as microphone)
instead of spawning a separate ffmpeg process

### Fixed

Stereo Mix not detected on Russian Windows - UTF-8/cp1251 encoding fix

System audio WAV not closed - ffmpeg dshow missing newline after stop signal

WAV written with wrong channel count for mono devices

Fallback to devices[0] removed - was recording mic twice

check_updates missing from English language dict - KeyError on startup

Volume condition vol != 2.0 → vol != 1.0

stop_audio_recording returned None in mic-only mode - merge was skipped

merge_audio_video swallowed all exceptions silently

Codec duplicated in Video tab and Advanced Settings

PC Analytics missing app icon

[Version 1.3.2] - 2026-04-23

### Added

System tray - minimises to tray on close
Start/stop from tray menu
Window capture (Settings → Capture Source → Select Window)
Auto update check on startup

### Fixed

Microphone stops after first recording
2nd+ recordings corrupted
Video faster than real time
Audio desync on long recordings and after pause
FFmpeg not found when running as .exe

### Performance

~30% less CPU during capture
Preview uses fast resampling while recording

[Version 1.3.1] - 2026-04-23

### Changed

Updated app icons
Reduced .exe size by ~2x

[Version 1.3.0] - 2026-04-22

### Added

Logging system - events written to homrec.log

### Fixed

FFmpeg not found in .exe builds

[Version 1.2.0] - 2026-03-21

### Added

Separate volume controls for mic and desktop audio
PC Analytics (requires psutil)
Multi-language support (English + Russian)
Always on top, Fullscreen F11
Monitor selection, custom output folder
Hotkeys F9 / F10 / F11

### Changed

Complete UI redesign (Catppuccin-inspired)
Tabbed settings dialog
Rewritten audio recording system

### Fixed

Audio desync, frame drops, settings not saving, crash without mic,
memory leaks, pause issues, thread safety

### Performance

~30% less CPU, stable FPS, throttled preview, precise timing