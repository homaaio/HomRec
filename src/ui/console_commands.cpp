// console_commands.cpp - ConsoleWindow: the built-in commands (version, echo, log, preset, ls, clip, ...).
#include "console_window_internal.h"

// --- commands ---------------------------------------------------------------

void ConsoleWindow::CmdVersion(const std::wstring &) {
    PrintInfo(L"HomRec v" HR_APP_VERSION_W L" (developer console)");
}

// Bare version number, no "HomRec v"/"(developer console)" decoration - for
// scripting/copy-pasting the number itself (e.g.
void ConsoleWindow::CmdVer(const std::wstring &) {
    PrintInfo(HR_APP_VERSION_W);
}

void ConsoleWindow::CmdPing(const std::wstring &) {
    PrintOk(L"pong");
}

void ConsoleWindow::CmdEcho(const std::wstring &raw) {
    size_t sp = raw.find(L' ');
    std::wstring rest = sp == std::wstring::npos ? L"" : Trim(raw.substr(sp + 1));
    // Strip a leading --ok/--warn/--err flag (in any position at the start)
    // and print with the matching icon, matching commands.md's documented
    // `echo [--ok|--warn|--err] <text>` form.
    auto strip = [&](const std::wstring &flag) -> bool {
        if (rest.compare(0, flag.size(), flag) == 0 &&
            (rest.size() == flag.size() || rest[flag.size()] == L' ')) {
            rest = Trim(rest.substr(flag.size()));
            return true;
        }
        return false;
    };
    if (strip(L"--ok"))        PrintOk(rest);
    else if (strip(L"--warn")) PrintWarn(rest);
    else if (strip(L"--err"))  PrintErr(rest);
    else Print(rest);
}

void ConsoleWindow::CmdClear(const std::wstring &) {
    SetWindowTextW(output_, L"");
    prompt_visible_ = false;
    progress_active_ = false;
}

void ConsoleWindow::CmdEnv(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, rest;
    iss >> cmd;
    std::getline(iss, rest);
    rest = Trim(rest);
    if (rest.empty()) {
        if (env_vars_.empty()) { PrintInfo(L"(no session env vars set)"); return; }
        for (const auto &kv : env_vars_) PrintInfo(kv.first + L"=" + kv.second);
        return;
    }
    size_t eq = rest.find(L'=');
    if (eq == std::wstring::npos) {
        auto it = env_vars_.find(rest);
        PrintInfo(rest + L"=" + (it != env_vars_.end() ? it->second : L"(unset)"));
    } else {
        std::wstring key = rest.substr(0, eq), val = rest.substr(eq + 1);
        env_vars_[key] = val;
        PrintOk(L"set " + key + L"=" + val);
    }
}

void ConsoleWindow::CmdAlias(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, rest;
    iss >> cmd;
    std::getline(iss, rest);
    rest = Trim(rest);
    if (rest.empty()) {
        if (aliases_.empty()) { PrintInfo(L"(no aliases defined)"); return; }
        for (const auto &kv : aliases_) PrintInfo(kv.first + L" -> " + kv.second);
        return;
    }
    size_t eq = rest.find(L'=');
    if (eq == std::wstring::npos) { PrintWarn(L"alias: usage is `alias name=target`"); return; }
    std::wstring name = Trim(rest.substr(0, eq)), target = Trim(rest.substr(eq + 1));
    std::transform(name.begin(), name.end(), name.begin(), ::towlower);
    aliases_[name] = target;
    PrintOk(L"alias " + name + L" -> " + target);
}

void ConsoleWindow::CmdHistory(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, arg, extra;
    iss >> cmd >> arg >> extra;
    std::transform(arg.begin(), arg.end(), arg.begin(), ::towlower);
    if (!extra.empty()) { PrintWarn(L"usage: history   |   history clear"); return; }
    if (arg == L"clear" || arg == L"-c" || arg == L"--clear") {
        size_t n = history_.size();
        ClearHistory();
        PrintOk(L"history cleared (" + std::to_wstring(n) + (n == 1 ? L" entry)" : L" entries)"));
        return;
    }
    if (!arg.empty()) { PrintWarn(L"usage: history   |   history clear"); return; }
    if (history_.empty()) { PrintInfo(L"(no history yet)"); return; }
    for (size_t i = 0; i < history_.size(); ++i) {
        Print(std::to_wstring(i + 1) + L"  " + history_[i]);
    }
}

void ConsoleWindow::CmdInfo(const std::wstring &) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    MEMORYSTATUSEX ms = { sizeof(ms) };
    GlobalMemoryStatusEx(&ms);
    PrintInfo(L"CPU cores: " + std::to_wstring(si.dwNumberOfProcessors));
    PrintInfo(L"RAM: " + std::to_wstring(ms.ullTotalPhys / (1024 * 1024)) + L" MB total, " +
              std::to_wstring(ms.dwMemoryLoad) + L"% used");
    PrintInfo(L"FFmpeg: " + std::wstring(rec_ && rec_->ffmpeg_found() ? L"found" : L"NOT found"));
    if (rec_) {
        const std::wstring &hw = rec_->resolved_hw_encoder();
        PrintInfo(hw.empty()
            ? L"GPU encoder: none found. Software encoding is heavier on CPU; "
              L"see homrec.log's startup lines for why the GPU probe failed."
            : L"GPU encoder: " + hw + L" is available (used only if chosen in Settings > Video > Codec).");
    }
}

void ConsoleWindow::CmdStatus(const std::wstring &) {
    if (!rec_) { PrintInfo(L"status: n/a"); return; }
    if (state_.recording) {
        PrintInfo((state_.paused ? L"PAUSED" : L"RECORDING") + std::wstring(L" - ") +
                  rec_->elapsed_formatted() + L", frame " + std::to_wstring(rec_->frame_count()));
    } else {
        PrintInfo(L"idle");
    }
}

// bookmark [label] - appends "<elapsed>[<TAB>label]" to <recording file>.bookmarks.txt. Elapsed is recording time
// (pauses excluded), i.e. the position in the video. Bind it to a key via Settings > Hotkeys > Add Hotkey.
void ConsoleWindow::CmdBookmark(const std::wstring &raw) {
    if (!rec_ || !state_.recording) { PrintWarn(L"bookmark: not recording"); return; }
    const std::wstring path = rec_->current_output_path();
    if (path.empty()) { PrintWarn(L"bookmark: no recording file yet"); return; }
    const std::wstring elapsed = rec_->elapsed_formatted();
    const std::wstring label = Trim(RestAfterCommand(raw));
    std::string line = NarrowFromWide(elapsed);
    if (!label.empty()) line += "\t" + NarrowFromWide(label);
    line += "\r\n";
    FILE *f = _wfopen((path + L".bookmarks.txt").c_str(), L"ab");
    if (!f) { PrintWarn(L"bookmark: couldn't write " + path + L".bookmarks.txt"); return; }
    const bool ok = fwrite(line.data(), 1, line.size(), f) == line.size();
    if (fclose(f) != 0 || !ok) { PrintWarn(L"bookmark: write failed"); return; }
    PrintOk(L"bookmark @ " + elapsed + (label.empty() ? L"" : L"  " + label));
}

void ConsoleWindow::CmdLog(const std::wstring &raw) {
    std::wstring log_path = HrLogPaths::LogFilePath(L"homrec.log");

    size_t sp = raw.find(L' ');
    std::wstring rest = sp == std::wstring::npos ? L"" : Trim(raw.substr(sp + 1));
    std::wstring first_word = rest;
    size_t sp2 = rest.find(L' ');
    if (sp2 != std::wstring::npos) first_word = rest.substr(0, sp2);

    if (rest.empty()) {
        // Used to append an empty "[console] " line and say "logged".
        PrintWarn(L"usage: log <message>  |  log -- <message>  |  log clear [flags]  |  log open");
        return;
    }

    if (first_word == L"clear") {
        // Truncate rather than delete -- matches rm's convention of being
        // the only command family that actually removes files; "clear"
        // reads as "empty it out", not "get rid of the log file itself".
        //
        //   log clear                 homrec.log only (as before)
        //   log clear --pc            logs\pc.log
        //   log clear --plugins       logs\plugins.log
        //   log clear --wgc           logs\wgc.log
        //   log clear --ffmpeg        logs\ffmpeg_ddagrab.log (+ its progress file)
        //   log clear --all | -a      every *.log in the logs folder (incl. plugins' own custom logs)
        // Flags can be combined: "log clear --pc --plugins" (homrec.log is added by --homrec).
        std::vector<std::wstring> flags;
        {
            std::wistringstream fs(rest);
            std::wstring w;
            fs >> w;   // "clear"
            while (fs >> w) {
                std::transform(w.begin(), w.end(), w.begin(), ::towlower);
                flags.push_back(w);
            }
        }
        bool all = false;
        std::vector<std::wstring> targets;
        auto add_target = [&](const wchar_t *name) {
            if (std::find(targets.begin(), targets.end(), name) == targets.end()) targets.push_back(name);
        };
        for (const auto &fl : flags) {
            if (fl == L"--all" || fl == L"-a" || fl == L"all") all = true;
            else if (fl == L"--homrec" || fl == L"--main" || fl == L"-m") add_target(L"homrec.log");
            else if (fl == L"--pc" || fl == L"-p") add_target(L"pc.log");
            else if (fl == L"--plugins" || fl == L"--plugin") add_target(L"plugins.log");
            else if (fl == L"--wgc" || fl == L"-w") add_target(L"wgc.log");
            else if (fl == L"--ffmpeg" || fl == L"-f") { add_target(L"ffmpeg_ddagrab.log"); add_target(L"ffmpeg_ddagrab_progress.txt"); }
            else {
                PrintWarn(L"log clear: unknown flag '" + fl + L"'");
                PrintInfo(L"usage: log clear [--all | --homrec --pc --plugins --wgc --ffmpeg]   (no flag = homrec.log only)");
                return;
            }
        }
        if (all) {
            std::vector<std::wstring> done;
            const int n = HrLogPaths::TruncateAllLogs(&done);
            PrintOk(L"cleared " + std::to_wstring(n) + (n == 1 ? L" log file" : L" log files") + L" in " + HrLogPaths::LogsDir());
            for (const auto &d : done) PrintInfo(L"  " + d);
            return;
        }
        if (targets.empty()) targets.push_back(L"homrec.log");
        for (const auto &t : targets) {
            const std::wstring p = HrLogPaths::LogFilePath(t);
            switch (HrLogPaths::TruncateLogFile(p)) {
                case 1:  PrintOk(L"log cleared (" + p + L")"); break;
                case 0:  PrintInfo(t + L": nothing to clear (file doesn't exist yet)"); break;
                default: PrintErr(L"couldn't open " + p + L" for writing"); break;
            }
        }
        return;
    }
    if (first_word == L"open") {
        if (rest.size() > first_word.size()) { PrintWarn(L"usage: log open   (takes no arguments)"); return; }
        HINSTANCE r = ShellExecuteW(main_window_, L"open", log_path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((INT_PTR)r > 32) PrintOk(L"opened " + log_path);
        else PrintErr(L"couldn't open " + log_path + L" (no default text editor associated with .log?)");
        return;
    }

    // "log -- <text>" logs <text> verbatim, even when it starts with '-'.
    if (first_word == L"--") {
        rest = (sp2 == std::wstring::npos) ? std::wstring() : Trim(rest.substr(sp2 + 1));
        if (rest.empty()) { PrintWarn(L"usage: log -- <message>"); return; }
    } else if (first_word[0] == L'-') {
        // "log --asasasasa" used to be written to homrec.log as if it were a message.
        PrintWarn(L"log: unknown option '" + first_word + L"'");
        PrintInfo(L"usage: log <message>  |  log -- <message>  |  log clear [flags]  |  log open");
        return;
    }

    // Anything else: the original behaviour, log `rest` as a message.
    std::wofstream f(log_path.c_str(), std::ios::app);
    f << L"[console] " << rest << L"\n";
    PrintOk(L"logged");
}

void ConsoleWindow::CmdHide(const std::wstring &) {
    if (main_window_) ShowWindow(main_window_, SW_HIDE);
    PrintOk(L"main window hidden - use the tray icon to restore it");
}

void ConsoleWindow::CmdHrc(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, sub, path;
    iss >> cmd >> sub;
    std::getline(iss, path);
    path = Trim(path);
    if (path.empty()) path = GetBaseDir() + L"\\homrec_config.hrc";

    if (sub == L"save") {
        if (HrcConfig::Save(state_, path)) PrintOk(L"saved settings to " + path);
        else PrintErr(L"couldn't write " + path);
    } else if (sub == L"load") {
        if (HrcConfig::Load(state_, path, /*allow_sensitive_fields=*/!sec_core_)) {
            PrintOk(L"loaded settings from " + path + L" (restart may be needed for some fields to take effect)");
            if (sec_core_) PrintInfo(L"(sensitive fields like custom_ffmpeg_args/post_record_hook_path were skipped - \"sec 0\" first to allow them)");
        }
        else PrintErr(L"couldn't read " + path);
    } else {
        PrintWarn(L"usage: hrc save [path] | hrc load [path]  (default path: homrec_config.hrc next to the exe)");
    }
}

void ConsoleWindow::CmdPreset(const std::wstring &raw) {
    static const wchar_t kPresetsDir[] = L"presets";

    std::wistringstream iss(raw);
    std::wstring cmd, name, extra;
    iss >> cmd >> name >> extra;
    if (!extra.empty()) {
        PrintWarn(L"usage: preset <name>  (one name, no extra arguments; a bare \"preset\" lists them)");
        return;
    }

    std::vector<std::wstring> names;
    std::error_code ec;
    if (std::filesystem::exists(kPresetsDir, ec) && std::filesystem::is_directory(kPresetsDir, ec)) {
        for (const auto &entry : std::filesystem::directory_iterator(kPresetsDir, ec)) {
            if (ec) break;
            if (entry.is_regular_file() && entry.path().extension() == L".hrc") {
                names.push_back(entry.path().stem().wstring());
            }
        }
    }
    std::sort(names.begin(), names.end());

    if (name.empty()) {
        PrintInfo(L"active preset: " + WideFromNarrow(state_.active_preset_name));
        if (names.empty()) {
            PrintInfo(L"no presets in .\\presets\\ yet - use File > Set Preset... > Save Current As... to add one");
        } else {
            std::wstring list = L"available: main";
            for (const auto &n : names) list += L", " + n;
            PrintInfo(list);
        }
        PrintInfo(L"usage: preset <name>  (or \"preset main\"/\"preset default\" for homrec.hrc)");
        return;
    }

    std::wstring lname = name;
    std::transform(lname.begin(), lname.end(), lname.begin(), ::towlower);

    std::wstring target_path;
    bool is_main = (lname == L"main" || lname == L"default" || lname == L"homrec");
    if (is_main) {
        target_path = HrcConfig::ResolveSettingsPath(state_);
    } else {
        // Case-insensitive match against the enumerated presets - so
        // "preset Stream" finds "Stream.hrc" without the person needing
        // to get the exact case right.
        for (const auto &n : names) {
            std::wstring ln = n;
            std::transform(ln.begin(), ln.end(), ln.begin(), ::towlower);
            if (ln == lname) { target_path = std::wstring(kPresetsDir) + L"\\" + n + L".hrc"; break; }
        }
        if (target_path.empty()) {
            PrintErr(L"no preset named \"" + name + L"\" in .\\presets\\ (try a bare \"preset\" to list them)");
            return;
        }
    }

    if (!HrcConfig::Load(state_, target_path, /*allow_sensitive_fields=*/!sec_core_)) {
        PrintErr(L"couldn't read " + target_path);
        return;
    }
    if (!is_main) {
        // Re-save as the active config, same as preset_dialog.cpp's
        // DoSwitch(), so the switch survives a restart.
        std::wstring active_path = HrcConfig::ResolveSettingsPath(state_);
        if (!HrcConfig::Save(state_, active_path)) {
            PrintWarn(L"switched in-session but couldn't persist to the active config file");
        }
    }
    state_.active_preset_name = is_main ? "default" : NarrowFromWide(name);
    PrintOk(L"switched to preset \"" + name + L"\" (restart may be needed for some fields to take effect)");
}

void ConsoleWindow::CmdSetHrc(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, path, flag, extra;
    iss >> cmd >> path >> flag >> extra;

    if (path.empty() || !extra.empty()) {
        PrintWarn(L"usage: sethrc <path> <1|true|0|false>  (e.g. \"sethrc homrec.hrc 1\" as the "
                   L"first line of cfg/config.cfg to seed it from an .hrc profile - see commands.md)");
        return;
    }
    bool enable = (flag == L"1" || flag == L"true" || flag == L"yes");
    const bool disable = (flag.empty() || flag == L"0" || flag == L"false" || flag == L"no");
    if (!enable && !disable) {
        PrintWarn(L"sethrc: '" + flag + L"' isn't a valid flag - use 1/true or 0/false");
        return;
    }
    if (!enable) {
        PrintInfo(L"sethrc " + path + L": flag not set (1/true) - nothing imported");
        return;
    }

    if (HrcConfig::Load(state_, path, /*allow_sensitive_fields=*/!sec_core_)) {
        PrintOk(L"sethrc: merged settings from " + path + L" into the running config");
        if (sec_core_) {
            // Only worth a note if the file actually had one to skip -
            // otherwise every "sethrc" call prints a warning nobody asked
            // about (see hrc_config.cpp's own comment on this parameter).
            std::wifstream probe(path.c_str());
            std::wstring line;
            bool file_sets_ffmpeg_args = false;
            while (std::getline(probe, line)) {
                if (line.rfind(L"custom_ffmpeg_args=", 0) == 0) { file_sets_ffmpeg_args = true; break; }
            }
            if (file_sets_ffmpeg_args)
                PrintWarn(L"custom_ffmpeg_args in " + path + L" was NOT imported (sec fuse is on - "
                           L"run \"sec 0\" first if this file is trusted)");
        }
    } else {
        PrintErr(L"sethrc: couldn't read " + path);
    }
}

void ConsoleWindow::CmdClip(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, sub;
    iss >> cmd >> sub;

    if (sub == L"--copy") {
        std::wstring rest;
        std::getline(iss, rest);
        rest = Trim(rest);
        // Strip one layer of surrounding quotes, matching how the other
        // commands here treat a quoted text argument.
        if (rest.size() >= 2 && rest.front() == L'"' && rest.back() == L'"')
            rest = rest.substr(1, rest.size() - 2);
        if (!OpenClipboard(hwnd_)) { PrintErr(L"couldn't open the clipboard"); return; }
        EmptyClipboard();
        size_t bytes = (rest.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            memcpy(GlobalLock(hMem), rest.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        }
        CloseClipboard();
        PrintOk(L"copied to clipboard");
    } else if (sub == L"--paste") {
        { std::wstring extra; iss >> extra; if (!extra.empty()) { PrintWarn(L"usage: clip --paste   (takes no arguments)"); return; } }
        if (!OpenClipboard(hwnd_)) { PrintErr(L"couldn't open the clipboard"); return; }
        HANDLE hData = GetClipboardData(CF_UNICODETEXT);
        if (hData) {
            wchar_t *text = static_cast<wchar_t *>(GlobalLock(hData));
            if (text) { Print(text); GlobalUnlock(hData); }
        } else {
            PrintInfo(L"(clipboard has no text)");
        }
        CloseClipboard();
    } else if (sub == L"--clear") {
        { std::wstring extra; iss >> extra; if (!extra.empty()) { PrintWarn(L"usage: clip --clear   (takes no arguments)"); return; } }
        if (!OpenClipboard(hwnd_)) { PrintErr(L"couldn't open the clipboard"); return; }
        EmptyClipboard();
        CloseClipboard();
        PrintOk(L"clipboard cleared");
    } else {
        PrintWarn(L"usage: clip --copy \"text\" | clip --paste | clip --clear");
    }
}

void ConsoleWindow::CmdRepeat(const std::wstring &raw) {
    std::wstring count_str = ConsoleParse::ParseNamed(raw, L"count");
    std::wistringstream iss(raw);
    std::wstring cmd;
    iss >> cmd;
    std::wstring rest;
    std::getline(iss, rest);
    rest = Trim(rest);
    int count = count_str.empty() ? 0 : _wtoi(count_str.c_str());
    // Strip the "--count=N" token itself out of the command to run.
    size_t hashPos = rest.find(L"--count=");
    if (hashPos != std::wstring::npos) {
        size_t end = rest.find(L' ', hashPos);
        rest = Trim(rest.substr(0, hashPos) + (end == std::wstring::npos ? L"" : rest.substr(end)));
    }
    if (count <= 0 || rest.empty()) {
        PrintWarn(L"usage: repeat --count=N <command>");
        return;
    }
    if (count > 1000) {
        PrintWarn(L"repeat: capped at 1000 iterations (asked for " + std::to_wstring(count) + L")");
        count = 1000;
    }
    for (int i = 0; i < count; ++i) RunCommand(rest);
}

void ConsoleWindow::CmdBatch(const std::wstring &raw) {
    size_t sp = raw.find(L' ');
    std::wstring rest = sp == std::wstring::npos ? L"" : raw.substr(sp + 1);
    bool stop_on_error = false;
    for (auto flag : {std::wstring(L" -x"), std::wstring(L" --stop-on-error")}) {
        size_t pos = rest.find(flag);
        if (pos != std::wstring::npos) { rest.erase(pos, flag.size()); stop_on_error = true; }
    }
    // Split on "&&", same separator commands.md documents for batch.
    std::vector<std::wstring> steps;
    size_t start = 0;
    while (true) {
        size_t pos = rest.find(L"&&", start);
        std::wstring step = Trim(pos == std::wstring::npos ? rest.substr(start) : rest.substr(start, pos - start));
        if (!step.empty()) steps.push_back(step);
        if (pos == std::wstring::npos) break;
        start = pos + 2;
    }
    if (steps.empty()) { PrintWarn(L"usage: batch <cmd1> && <cmd2> && ... [-x]"); return; }
    for (const auto &step : steps) {
        RunCommand(step);
        // NOTE: stop_on_error is honored only loosely here - most Cmd* handlers print their own
        // error but don't yet return a pass/fail status RunCommand could check.
        (void)stop_on_error;
    }
}

void ConsoleWindow::CmdLs(const std::wstring &raw) {
    // `ls <path>` / `ls -a` list the FILESYSTEM (commands/ls.cpp): "ls ." is the HomRec
    // folder, "ls plugins/bter.hrp" the contents of a .hrp plugin package.
    const HrCmdLs::Args args = HrCmdLs::Parse(raw);
    if (HrCmdLs::WantsFilesystem(args)) {
        const std::vector<HrCmdLs::Line> lines = HrCmdLs::Run(args, GetBaseDir());
        using HrCmdLs::Kind;
        size_t i = 0;
        while (i < lines.size()) {
            const Kind k = lines[i].kind;
            if (k == Kind::Header) { PrintInfo(lines[i].text); ++i; continue; }
            if (k == Kind::Warn)   { PrintWarn(lines[i].text); ++i; continue; }
            if (k == Kind::Err)    { PrintErr(lines[i].text);  ++i; continue; }
            // Dir / File / Note rows: one control update per run of same-kind
            // rows instead of one per row (a folder with hundreds of entries
            // used to be hundreds of EM_REPLACESEL round trips).
            std::wstring block;
            size_t j = i;
            for (; j < lines.size() && lines[j].kind == k; ++j) {
                if (j > i) block += L"\r\n";
                block += lines[j].text;
            }
            Print(block, k == Kind::Dir ? kColPrompt : (k == Kind::File ? kColText : kColInfo));
            i = j;
        }
        return;
    }

    // Windows/rules/AE objects aren't ported (they'd need the registry
    // subsystem described at the top of console_window.h) - this lists
    // the parts of "the registry" that DO exist natively in this port:
    bool wantAliases = raw.find(L"--aliases") != std::wstring::npos;
    bool wantEnv = raw.find(L"--env") != std::wstring::npos;
    bool showAll = !wantAliases && !wantEnv;

    if (showAll || wantAliases) {
        PrintInfo(L"-- aliases (" + std::to_wstring(aliases_.size()) + L") --");
        for (const auto &kv : aliases_) PrintInfo(L"  " + kv.first + L" -> " + kv.second);
    }
    if (showAll || wantEnv) {
        PrintInfo(L"-- env vars (" + std::to_wstring(env_vars_.size()) + L") --");
        for (const auto &kv : env_vars_) PrintInfo(L"  " + kv.first + L"=" + kv.second);
    }
    if (showAll) {
        PrintInfo(L"(windows/rules/ae objects aren't in this native port yet)");
        PrintInfo(L"tip: \"ls .\" lists the HomRec folder, \"ls plugins/<name>.hrp\" a plugin package (ls --help)");
    }
}

void ConsoleWindow::CmdPwd(const std::wstring &) {
    PrintInfo(GetBaseDir());
}

// `whoami` - a real shell reports the OS account; here that's less useful than confirming
// which console/build is answering (handy after `inwid hom update` swaps hom.exe, or when
// a bug report needs the exact version string).
void ConsoleWindow::CmdWhoami(const std::wstring &) {
    PrintInfo(L"homrec-console v" HR_APP_VERSION_W);
}
