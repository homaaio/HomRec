// console_window_internal.h - private to console_window.cpp, console_commands.cpp, console_hom.cpp and
// console_system.cpp (the ConsoleWindow implementation is split across those files). Not for use by other code.
// The includes and the helpers used by more than one of them are moved unchanged from console_window.cpp;
// the only edit is `inline` on the helpers.
#pragma once

#include "console_window.h"
#include "version.h"
#include "recording_controller.h"
#include "win32_theme.h"
#include "hrc_config.h"
#include "../plugins/lua_engine.h"
#include "../commands/ls.h"
#include "../utils/log_paths.h"
#include "../core/settings_registry.h"
#include "../utils/update.h"
#include <sstream>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <filesystem>
#include <vector>
#include <cmath>
#include <cwchar>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>       // reader thread in RunCapturedProcess() (CmdHom)
#include <richedit.h>   // CHARFORMAT2W / EM_SETCHARFORMAT / EM_SETBKGNDCOLOR
#include <uxtheme.h>    // SetWindowTheme (dark scrollbars, Win10 1809+)
namespace {

inline std::wstring Trim(const std::wstring &s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

// UTF-16 -> UTF-8, for handing command text to the Lua plugin layer
// (DispatchCommand()/homrec.register_command()), which speaks narrow
// UTF-8 strings throughout, same as the rest of the Lua API.
inline std::string NarrowFromWide(const std::wstring &w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(len > 0 ? len - 1 : 0, '\0');
    if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), len, nullptr, nullptr);
    return s;
}

inline std::wstring WideFromNarrow(const std::string &s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
    return w;
}

// Everything after the command word, trimmed ("" when the line is just the command).
// Used to reject stray arguments on commands that take none ("clear asdf" must not clear).
inline std::wstring RestAfterCommand(const std::wstring &raw) {
    size_t i = raw.find_first_not_of(L" \t\r\n");
    if (i == std::wstring::npos) return L"";
    size_t j = raw.find_first_of(L" \t\r\n", i);
    if (j == std::wstring::npos) return L"";
    return Trim(raw.substr(j));
}

inline std::wstring GetBaseDir() {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring full = path;
    size_t pos = full.find_last_of(L"\\/");
    return pos == std::wstring::npos ? full : full.substr(0, pos);
}

} // namespace
