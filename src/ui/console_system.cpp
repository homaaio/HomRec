// console_system.cpp - ConsoleWindow: sec / secui / secp and the self-removal commands (rmsystemfiles, rmselfapp).
#include "console_window_internal.h"

namespace {

// Value of an on/off command (sec / secui / secp). Anything that isn't a clear 0/1 is Invalid -
// before, "sec banana" silently counted as "on" and "sec 0 junk" ignored the junk.
enum class SwitchArg { Query, On, Off, Invalid };
SwitchArg ParseSwitchArg(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, val, extra;
    iss >> cmd >> val >> extra;
    if (!extra.empty()) return SwitchArg::Invalid;
    if (val.empty())    return SwitchArg::Query;
    std::transform(val.begin(), val.end(), val.begin(), ::towlower);
    if (val == L"0" || val == L"off" || val == L"false") return SwitchArg::Off;
    if (val == L"1" || val == L"on"  || val == L"true")  return SwitchArg::On;
    return SwitchArg::Invalid;
}

bool RemoveDirRecursive(const std::wstring &path) {
    std::wstring pattern = path + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::wstring name = fd.cFileName;
            if (name == L"." || name == L"..") continue;
            std::wstring full = path + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveDirRecursive(full);
            } else {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(full.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return RemoveDirectoryW(path.c_str()) != 0;
}

bool DirExists(const std::wstring &p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace

void ConsoleWindow::CmdSec(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, val;
    iss >> cmd >> val;
    const SwitchArg arg = ParseSwitchArg(raw);
    if (arg == SwitchArg::Invalid) { PrintWarn(L"usage: sec [0|1]   (no value shows the current state)"); return; }
    if (arg == SwitchArg::Query) { PrintInfo(sec_core_ ? L"1 (protected)" : L"0 (ALL protections disabled)"); return; }
    sec_core_ = (arg == SwitchArg::On);
    PrintWarn(L"sec " + val + L": MASTER fuse " + (sec_core_ ? L"ENABLED" : L"DISABLED (everything unlocked)"));
}

void ConsoleWindow::CmdSecUi(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, val;
    iss >> cmd >> val;
    const SwitchArg arg = ParseSwitchArg(raw);
    if (arg == SwitchArg::Invalid) { PrintWarn(L"usage: secui [0|1]   (no value shows the current state)"); return; }
    if (arg == SwitchArg::Query) { PrintInfo(sec_ui_ ? L"1 (protected)" : L"0 (UI protection disabled)"); return; }
    sec_ui_ = (arg == SwitchArg::On);
    PrintWarn(L"secui " + val + L": UI protection " + (sec_ui_ ? L"ENABLED" : L"DISABLED"));
}

void ConsoleWindow::CmdSecP(const std::wstring &raw) {
    std::wistringstream iss(raw);
    std::wstring cmd, val;
    iss >> cmd >> val;
    const SwitchArg arg = ParseSwitchArg(raw);
    if (arg == SwitchArg::Invalid) { PrintWarn(L"usage: secp [0|1]   (no value shows the current state)"); return; }
    if (arg == SwitchArg::Query) { PrintInfo(sec_plugin_ ? L"1 (protected)" : L"0 (plugin checks disabled)"); return; }
    sec_plugin_ = (arg == SwitchArg::On);
    PrintWarn(L"secp " + val + L": plugin version-check / RAM watchdog " + (sec_plugin_ ? L"ENABLED" : L"DISABLED"));
}

void ConsoleWindow::CmdRmSystemFiles(const std::wstring &raw) {
    std::wstring perm = ConsoleParse::ParseNamed(raw, L"permission");
    if (perm != L"core") { PrintWarn(L"rm --system@homrec.files: requires --permission=core"); return; }
    if (!CoreUnlocked()) {
        PrintWarn(L"rm --system@homrec.files: blocked - core protection is ON. Run `sec 0` first.");
        return;
    }
    // -r required on top of --permission=core + sec 0: this deletes
    // recordings/plugins/logs/cache wholesale, so (like `rm -r`) it needs an explicit "yes,
    // recursively" rather than firing off of --type={...} alone.
    if (!ConsoleParse::ParseFlags(raw).count(L"-r")) {
        PrintWarn(L"rm --system@homrec.files: requires -r to confirm (e.g. `inwid rm --system@homrec.files --permission=core --type={...} -r`).");
        return;
    }

    size_t typePos = raw.find(L"--type={");
    if (typePos == std::wstring::npos) { PrintWarn(L"rm --system@homrec.files: --type={...} not specified"); return; }
    size_t typeEnd = raw.find(L'}', typePos);
    if (typeEnd == std::wstring::npos) { PrintWarn(L"rm --system@homrec.files: malformed --type={...}"); return; }
    std::wstring typesRaw = raw.substr(typePos + 8, typeEnd - typePos - 8);

    std::vector<std::wstring> types;
    std::wistringstream tss(typesRaw);
    std::wstring t;
    while (std::getline(tss, t, L',')) {
        t = Trim(t);
        if (!t.empty()) types.push_back(t);
    }

    std::wstring base = GetBaseDir();
    std::vector<std::wstring> cleared;
    for (const auto &type : types) {
        if (type == L"recordings") {
            std::wstring p = base + L"\\recordings";
            if (DirExists(p) && RemoveDirRecursive(p)) cleared.push_back(type);
        } else if (type == L"plugins") {
            std::wstring p = base + L"\\plugins";
            if (DirExists(p) && RemoveDirRecursive(p)) cleared.push_back(type);
        } else if (type == L"logs") {
            std::wstring p = HrLogPaths::LogsDir();
            if (DirExists(p) && RemoveDirRecursive(p)) cleared.push_back(type);
        } else if (type == L"cache") {
            wchar_t tempPath[MAX_PATH];
            GetTempPathW(MAX_PATH, tempPath);
            std::wstring createDir = base + L"\\create";
            std::wstring pluginTemp = std::wstring(tempPath) + L"homrec_plugins";
            if (DirExists(createDir)) RemoveDirRecursive(createDir);
            if (DirExists(pluginTemp)) RemoveDirRecursive(pluginTemp);
            cleared.push_back(type);
        } else {
            PrintWarn(L"rm --system@homrec.files: unknown --type entry '" + type + L"'");
        }
    }

    std::wstring clearedStr;
    for (size_t i = 0; i < cleared.size(); ++i) clearedStr += (i ? L", " : L"") + cleared[i];
    PrintWarn(L"rm --system@homrec.files: done. Cleared: " + (clearedStr.empty() ? L"(nothing found)" : clearedStr));
}

void ConsoleWindow::CmdRmSelfApp(const std::wstring &raw) {
    if (!CoreUnlocked()) {
        PrintWarn(L"rm @homrec: blocked - core protection is ON. Run `sec 0` first.");
        return;
    }
    auto flags = ConsoleParse::ParseFlags(raw);
    if (!flags.count(L"-r")) {
        PrintWarn(L"rm @homrec: requires -r to confirm (e.g. `inwid rm @homrec -r -y`).");
        return;
    }
    bool quiet = flags.count(L"-q") || flags.count(L"-y");

    if (!quiet) {
        int result = MessageBoxW(hwnd_,
            L"This will permanently uninstall HomRec from this computer once the app closes. "
            L"This cannot be undone.\n\nAre you sure you want to continue?",
            L"Uninstall HomRec", MB_YESNO | MB_ICONWARNING);
        if (result != IDYES) {
            PrintInfo(L"rm @homrec: cancelled");
            return;
        }
    }

    PrintWarn(L"rm @homrec: HomRec will delete itself once this process exits.");
    ScheduleSelfDelete(GetBaseDir());

    if (main_window_) {
        PostMessageW(main_window_, WM_CLOSE, 0, 0);
    }
}

void ConsoleWindow::ScheduleSelfDelete(const std::wstring &base_in) {
    std::wstring base = base_in;
    while (!base.empty() && (base.back() == L'\\' || base.back() == L'/')) base.pop_back();
    size_t seps = (size_t)std::count_if(base.begin(), base.end(),
                                        [](wchar_t c) { return c == L'\\' || c == L'/'; });
    if (base.size() < 4 || seps < 2 ||
        base.find_first_of(L"\"\r\n&|<>^") != std::wstring::npos) {
        PrintErr(L"rm @homrec: refusing to delete '" + base_in +
                 L"' (doesn't look like a dedicated install folder)");
        return;
    }
    // In a .bat file '%' starts variable expansion - double it.
    std::wstring base_bat;
    for (wchar_t c : base) { base_bat += c; if (c == L'%') base_bat += L'%'; }

    wchar_t tempPath[MAX_PATH];
    GetTempPathW(MAX_PATH, tempPath);
    std::wstring batPath = std::wstring(tempPath) + L"homrec_uninstall.bat";

    const DWORD pid = GetCurrentProcessId();
    std::wstring script;
    script += L"@echo off\r\n";
    script += L"chcp 65001 >nul\r\n"; // the file below is UTF-8 (non-ASCII install paths)
    script += L":wait_loop\r\n";
    script += L"tasklist /fi \"PID eq " + std::to_wstring(pid) + L"\" 2>nul | find \"" +
              std::to_wstring(pid) + L"\" >nul\r\n";
    script += L"if not errorlevel 1 (\r\n";
    script += L"  timeout /t 1 /nobreak >nul\r\n";
    script += L"  goto wait_loop\r\n";
    script += L")\r\n";
    script += L"rmdir /s /q \"" + base_bat + L"\"\r\n";
    script += L"(goto) 2>nul & del \"%~f0\"\r\n";

    int n = WideCharToMultiByte(CP_UTF8, 0, script.c_str(), (int)script.size(), nullptr, 0, nullptr, nullptr);
    std::string utf8((size_t)std::max(n, 0), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, 0, script.c_str(), (int)script.size(), utf8.data(), n, nullptr, nullptr);
    {
        std::ofstream f(std::filesystem::path(batPath), std::ios::binary | std::ios::trunc);
        if (!f || utf8.empty()) {
            PrintErr(L"rm @homrec: couldn't write the uninstall script to " + batPath);
            return;
        }
        f.write(utf8.data(), (std::streamsize)utf8.size());
        if (!f) {
            PrintErr(L"rm @homrec: couldn't write the uninstall script to " + batPath);
            return;
        }
    }

    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    std::wstring cmdLine = L"cmd /c start \"\" /min \"" + batPath + L"\"";
    std::vector<wchar_t> cmdLineBuf(cmdLine.begin(), cmdLine.end());
    cmdLineBuf.push_back(L'\0');
    if (CreateProcessW(nullptr, cmdLineBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        PrintOk(L"rm @homrec: uninstall script scheduled at " + batPath);
    } else {
        PrintErr(L"rm @homrec: failed to schedule self-delete (CreateProcess failed)");
    }
}
