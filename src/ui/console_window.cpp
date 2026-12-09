// console_window.cpp - ConsoleWindow: the window itself, output, history and command dispatch.
// The command implementations are in console_commands.cpp, console_hom.cpp and console_system.cpp.
#include "console_window_internal.h"

extern "C" {
    void *hr_di_create();
    void hr_di_destroy(void *handle);
    void hr_di_refresh(void *handle);
    int hr_di_count(void *handle);
    int hr_di_get(void *handle, int index, int *out_x, int *out_y,
                   int *out_w, int *out_h, float *out_dpi);
}
namespace {

// Console output sizing: Print() trims scrollback once the text passes
// kOutputKeepChars; kOutputHardLimitChars is the control's own cap (set once
// in OnCreate) and is deliberately far above it.
constexpr int kOutputKeepChars      = 1000000;
constexpr int kOutputHardLimitChars = 4000000;

std::wstring ExtractSettingValue(const std::wstring &raw) {
    size_t i = 0;
    while (i < raw.size() && !iswspace(raw[i])) ++i;      // skip the name itself
    while (i < raw.size() && iswspace(raw[i])) ++i;       // skip spaces after it
    if (i < raw.size() && raw[i] == L'=') {
        ++i;
        while (i < raw.size() && iswspace(raw[i])) ++i;   // skip spaces after '='
    }
    return Trim(raw.substr(i));
}

// Should this resolved (post-alias-expansion) command require the
// "inwid" confirmation prefix before RunCommand() actually runs it? See
// the class comment at the top of console_window.h for the concept.
bool CommandNeedsInwid(const std::wstring &cmd, const std::wstring &raw) {
    if (cmd == L"rm") return true;
    if (cmd == L"preset") {
        std::wistringstream iss(raw);
        std::wstring first, name;
        iss >> first >> name;
        return !name.empty();
    }
    if (cmd == L"hom") {
        std::wistringstream iss(raw);
        std::wstring first, sub;
        iss >> first >> sub;
        std::transform(sub.begin(), sub.end(), sub.begin(), ::towlower);
        std::wstring sub2;
        iss >> sub2;
        std::transform(sub2.begin(), sub2.end(), sub2.begin(), ::towlower);
        // "hom repo add/set/remove" decides where packages are downloaded from, so it's
        // gated; "hom repo" / "hom repo list" only reads.
        if (sub == L"repo") {
            return sub2 == L"add" || sub2 == L"set" || sub2 == L"use" ||
                   sub2 == L"remove" || sub2 == L"rm" || sub2 == L"delete";
        }
        // "update" re-downloads and swaps hom.exe itself, "restore" overwrites it;
        // "remove"/"purge"/"autoremove" delete packages; "set" changes where hom installs to;
        // --run starts a downloaded installer and --to writes into any folder.
        if (raw.find(L"--run") != std::wstring::npos || raw.find(L"--to") != std::wstring::npos) return true;
        return sub == L"set" || sub == L"update" || sub == L"remove" || sub == L"uninstall" ||
               sub == L"purge" || sub == L"autoremove" || sub == L"restore" || sub == L"repair";
    }
    return false;
}

enum { IDC_CONSOLE_INPUT = 9001, IDC_CONSOLE_OUTPUT };

} // namespace

// ---------------------------------------------------------------------------
// Parsing helpers - direct ports of _parse_named / _parse_flags.
// ---------------------------------------------------------------------------

namespace ConsoleParse {

std::wstring ParseNamed(const std::wstring &raw, const std::wstring &key) {
    std::wstring needleQ = L"--" + key + L"=\"";
    size_t pos = raw.find(needleQ);
    if (pos != std::wstring::npos) {
        size_t start = pos + needleQ.size();
        size_t end = raw.find(L'"', start);
        if (end != std::wstring::npos) return raw.substr(start, end - start);
    }
    std::wstring needleApos = L"--" + key + L"='";
    pos = raw.find(needleApos);
    if (pos != std::wstring::npos) {
        size_t start = pos + needleApos.size();
        size_t end = raw.find(L'\'', start);
        if (end != std::wstring::npos) return raw.substr(start, end - start);
    }
    std::wstring needle = L"--" + key + L"=";
    pos = raw.find(needle);
    if (pos != std::wstring::npos) {
        size_t start = pos + needle.size();
        size_t end = start;
        while (end < raw.size() && raw[end] != L' ' && raw[end] != L'\t' &&
               raw[end] != L'"' && raw[end] != L'\'') {
            ++end;
        }
        if (end > start) return raw.substr(start, end - start);
    }
    return L"";
}

std::set<std::wstring> ParseFlags(const std::wstring &raw) {
    std::set<std::wstring> flags;
    std::wistringstream iss(raw);
    std::wstring tok;
    while (iss >> tok) {
        if (tok.size() > 1 && tok[0] == L'-' && iswalpha(tok[1])) {
            bool allAlpha = true;
            for (size_t i = 1; i < tok.size(); ++i) {
                if (!iswalpha(tok[i])) { allAlpha = false; break; }
            }
            if (allAlpha) flags.insert(tok);
        }
    }
    flags.erase(L"-return");
    flags.erase(L"-ret");
    return flags;
}

} // namespace ConsoleParse

// ---------------------------------------------------------------------------
// ConsoleWindow
// ---------------------------------------------------------------------------

ConsoleWindow::ConsoleWindow(AppState &state, RecordingController *rec, HWND main_window,
                             LuaPluginEngine *plugins)
    : state_(state), rec_(rec), main_window_(main_window), plugins_(plugins) {}

ConsoleWindow::~ConsoleWindow() {
    hom_cancel_ = true; // abort a running download/hom.exe instead of waiting for it
    JoinPendingHomThread();
    if (hwnd_) DestroyWindow(hwnd_);
    if (mono_font_) { DeleteObject(mono_font_); mono_font_ = nullptr; }
}

LRESULT CALLBACK ConsoleWindow::WindowProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ConsoleWindow *self = nullptr;
    if (msg == WM_NCCREATE) {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
        self = reinterpret_cast<ConsoleWindow *>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = reinterpret_cast<ConsoleWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ConsoleWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            OnSize(LOWORD(lParam), HIWORD(lParam));
            return 0;
        case WM_COMMAND:
            OnCommand(LOWORD(wParam), HIWORD(wParam), (HWND)lParam);
            return 0;
        case WM_CLOSE:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case WM_CTLCOLORSTATIC: {
            HDC hdc = (HDC)wParam;
            static HBRUSH blackBrush = (HBRUSH)GetStockObject(BLACK_BRUSH);
            SetBkColor(hdc, RGB(0, 0, 0));
            // Prompt text is the brightest thing in the window - the part
            // of a shell prompt you'd normally see colored - everything
            // else (log output) is plain terminal green.
            SetTextColor(hdc, (HWND)lParam == prompt_ ? kColPrompt : kColOk);
            return (LRESULT)blackBrush;
        }
        case WM_CTLCOLOREDIT: {
            HDC hdc = (HDC)wParam;
            static HBRUSH blackBrush = (HBRUSH)GetStockObject(BLACK_BRUSH);
            SetBkColor(hdc, RGB(0, 0, 0));
            SetTextColor(hdc, kColOk);
            return (LRESULT)blackBrush;
        }
        case kWmHomLines:
            DrainHomLines();
            return 0;
        case kWmHomDone: {
            // Posted by CmdHom()'s background thread as its very last action - see hom_thread_'s
            // declaration.
            DrainHomLines();
            HomResult res;
            { std::lock_guard<std::mutex> lk(hom_result_mtx_); res = hom_result_; }
            if (hom_thread_.joinable()) hom_thread_.join();
            hom_busy_ = false;
            EndProgressLine();

            if (res.restore_failed) {
                // RestoreHomExe() already printed why.
            } else if (!res.started) {
                PrintErr(L"hom: couldn't start " + res.hom_path);
            } else if (res.idle_timeout) {
                PrintErr(L"hom: no output for 30s - killed (network hang?)");
            } else if (res.code != 0) {
                PrintWarn(L"hom: exited with code " + std::to_wstring(res.code));
            }
            ScrollToBottom();
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void ConsoleWindow::EnsureCreated(HINSTANCE hInst) {
    if (hwnd_) return;
    static const wchar_t kClass[] = L"HomRecConsoleWindow";
    WNDCLASSW wc = {};
    wc.lpfnWndProc = WindowProcThunk;
    wc.hInstance = hInst;
    wc.lpszClassName = kClass;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    int x, y, w, h;
    HrWin32Theme::CenteredWindowRect(760, 480, WS_OVERLAPPEDWINDOW, x, y, w, h);
    hwnd_ = CreateWindowExW(0, kClass, L"HomRec Console",
                             WS_OVERLAPPEDWINDOW,
                             x, y, w, h,
                             main_window_, nullptr, hInst, this);
    // Deliberately no ShowWindow() here - CreateWindowExW() without
    // WS_VISIBLE already leaves it hidden, which is the whole point (see
    // this function's header comment).
    HrWin32Theme::ApplyDarkTitleBar(hwnd_);
    OnCreate(hInst);
}

void ConsoleWindow::Show(HINSTANCE hInst) {
    EnsureCreated(hInst);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    RefreshPrompt();
    SetFocus(input_);
}

void ConsoleWindow::RefreshPrompt() {
    if (!prompt_) return;

    int w = 1920, h = 1080;
    void *di = hr_di_create();
    if (di) {
        hr_di_refresh(di);
        int mx = 0, my = 0, mw = 1920, mh = 1080;
        float dpi = 96.0f;
        int idx = state_.monitor_id > 0 ? state_.monitor_id - 1 : 0;
        if (hr_di_get(di, idx, &mx, &my, &mw, &mh, &dpi)) {
            w = mw; h = mh;
        }
        hr_di_destroy(di);
    }
    w = (int)(w * state_.scale_factor);
    h = (int)(h * state_.scale_factor);
    if (w % 2) w--;
    if (h % 2) h--;

    wchar_t buf[64];
    swprintf(buf, 64, L"homrec@%dx%d:%dfps# ", w, h, state_.target_fps);
    SetWindowTextW(prompt_, buf);

    // The prompt/input split used to assume a fixed 160px-wide prompt (see OnSize()'s old
    // hardcoded promptW).
    HDC dc = GetDC(hwnd_);
    HFONT oldFont = mono_font_ ? (HFONT)SelectObject(dc, mono_font_) : nullptr;
    SIZE extent{};
    GetTextExtentPoint32W(dc, buf, (int)wcslen(buf), &extent);
    if (oldFont) SelectObject(dc, oldFont);
    ReleaseDC(hwnd_, dc);

    prompt_width_ = std::clamp((int)extent.cx + 12, 120, 320);

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    OnSize(rc.right - rc.left, rc.bottom - rc.top);
}

void ConsoleWindow::OnCreate(HINSTANCE hInst) {
    // No WS_EX_CLIENTEDGE here - that's the Win32 sunken-3D-bevel look,
    // which is the opposite of what "make it look Linux-terminal-like"
    // means. Flat, flush-with-the-window edges instead.
    static HMODULE richedit_lib = LoadLibraryW(L"Msftedit.dll");
    rich_edit_ = (richedit_lib != nullptr);
    const wchar_t *outputClass = rich_edit_ ? MSFTEDIT_CLASS : L"EDIT";
    DWORD outputStyle = WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL;
    output_ = CreateWindowExW(0, outputClass, L"",
                               outputStyle,
                               8, 8, 740, 380, hwnd_, (HMENU)IDC_CONSOLE_OUTPUT, hInst, nullptr);
    if (rich_edit_) {
        // RichEdit doesn't route through WM_CTLCOLOREDIT/STATIC at all -
        // background is set directly, once, via its own message.
        SendMessageW(output_, EM_SETBKGNDCOLOR, 0, (LPARAM)RGB(0, 0, 0));
        // Dark-mode scrollbar to match the black background - the default light-gray Win32
        // scrollbar next to a black terminal box was one of the more jarring "this looks bad"
        // details.
        SetWindowTheme(output_, L"DarkMode_Explorer", nullptr);
    }

    // Raise the output control's text cap.
    if (rich_edit_) SendMessageW(output_, EM_EXLIMITTEXT, 0, (LPARAM)kOutputHardLimitChars);
    else            SendMessageW(output_, EM_SETLIMITTEXT, (WPARAM)kOutputHardLimitChars, 0);

    HFONT monoFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Consolas");
    mono_font_ = monoFont;
    SendMessageW(output_, WM_SETFONT, (WPARAM)monoFont, TRUE);

    // Static "homrec@1920x1080:60fps# " prompt, à la a Unix user@host:path# shell prompt
    // ending in a root-style "#" - sits immediately left of the input box instead of the input
    // box just being a bare, unlabeled text field.
    prompt_ = CreateWindowExW(0, L"STATIC", L"",
                               WS_CHILD | WS_VISIBLE | SS_LEFT,
                               8, 416, 160, 24, hwnd_, nullptr, hInst, nullptr);
    SendMessageW(prompt_, WM_SETFONT, (WPARAM)monoFont, TRUE);

    input_ = CreateWindowExW(0, L"EDIT", L"",
                              WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                              172, 416, 576, 24, hwnd_, (HMENU)IDC_CONSOLE_INPUT, hInst, nullptr);
    SendMessageW(input_, WM_SETFONT, (WPARAM)monoFont, TRUE);

    RefreshPrompt();

    // Subclass the input box so Enter runs the command and Up/Down walk
    // history - done via a simple WNDPROC swap rather than a separate
    // subclass file, since it's the only control that needs it.
    SetWindowLongPtrW(input_, GWLP_USERDATA, (LONG_PTR)this);
    static WNDPROC origInputProc = nullptr;
    origInputProc = (WNDPROC)GetWindowLongPtrW(input_, GWLP_WNDPROC);
    LoadHistory();
    SetWindowLongPtrW(input_, GWLP_WNDPROC, (LONG_PTR)(+[](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
        auto *self = reinterpret_cast<ConsoleWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_GETDLGCODE) {
            return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS;
        }
        // A single-line EDIT answers the Enter character (WM_CHAR, VK_RETURN) with the Windows "ding".
        // WM_KEYDOWN above already ran the command, so eat the character unless the cmd-sound setting
        // (default false, terminal / cfg only) asks for the sound.
        if (msg == WM_CHAR && (wParam == VK_RETURN || wParam == L'\n') && self && !self->state_.cmd_sound) {
            return 0;
        }
        if (msg == WM_KEYDOWN && self) {
            if (wParam == VK_RETURN) {
                wchar_t buf[1024] = {};
                GetWindowTextW(hwnd, buf, 1024);
                std::wstring cmd = Trim(buf);
                if (!cmd.empty()) {
                    self->RememberCommand(cmd);
                    wchar_t promptBuf[64] = {};
                    GetWindowTextW(self->prompt_, promptBuf, 64);
                    self->Print(std::wstring(promptBuf) + cmd);
                    self->RunCommand(cmd);
                }
                SetWindowTextW(hwnd, L"");
                return 0;
            } else if (wParam == VK_UP) {
                if (!self->history_.empty() && self->history_pos_ > 0) {
                    self->history_pos_--;
                    SetWindowTextW(hwnd, self->history_[(size_t)self->history_pos_].c_str());
                    SendMessageW(hwnd, EM_SETSEL, 0, -1);
                    SendMessageW(hwnd, EM_SETSEL, (WPARAM)-1, -1);
                }
                return 0;
            } else if (wParam == VK_DOWN) {
                if (!self->history_.empty() && self->history_pos_ < (int)self->history_.size() - 1) {
                    self->history_pos_++;
                    SetWindowTextW(hwnd, self->history_[(size_t)self->history_pos_].c_str());
                } else {
                    self->history_pos_ = (int)self->history_.size();
                    SetWindowTextW(hwnd, L"");
                }
                return 0;
            }
        }
        return CallWindowProcW(origInputProc, hwnd, msg, wParam, lParam);
    }));
}

void ConsoleWindow::OnSize(int w, int h) {
    if (output_) SetWindowPos(output_, nullptr, 8, 8, w - 16, h - 64, SWP_NOZORDER);
    int promptW = prompt_ ? prompt_width_ : 0;
    if (prompt_) SetWindowPos(prompt_, nullptr, 8, h - 40, promptW, 24, SWP_NOZORDER);
    if (input_) {
        int inputX = 8 + promptW + 4;
        int inputW = std::max(40, w - 20 - promptW);
        SetWindowPos(input_, nullptr, inputX, h - 40, inputW, 24, SWP_NOZORDER);
    }
}

void ConsoleWindow::OnCommand(int, int, HWND) {}

void ConsoleWindow::Print(const std::wstring &line, COLORREF color) {
    progress_active_ = false;   // anything printed ends a rewritten progress line
    int len = GetWindowTextLengthW(output_);
    if (len > kOutputKeepChars) {
        // Scrollback cap: drop the oldest quarter (cut on a line boundary) so
        // the control's text - and every later GetWindowTextLength/EM_REPLACESEL
        // on it - stays bounded no matter how long the console stays open.
        LRESULT cutLine = SendMessageW(output_, EM_LINEFROMCHAR, (WPARAM)(len / 4), 0);
        LRESULT cut = SendMessageW(output_, EM_LINEINDEX, (WPARAM)(cutLine + 1), 0);
        if (cut > 0 && cut < len) {
            SendMessageW(output_, EM_SETSEL, 0, (LPARAM)cut);
            SendMessageW(output_, EM_REPLACESEL, FALSE, (LPARAM)L"");
            len = GetWindowTextLengthW(output_);
        }
    }
    SendMessageW(output_, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    std::wstring toAppend = (len > 0 ? L"\r\n" : L"") + line;

    if (rich_edit_) {
        // Set the color that new typed/inserted text will use *before*
        // inserting it (EM_SETCHARFORMAT with SCF_SELECTION applies to
        // the zero-length selection at the caret we just set above, i.e.
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_COLOR;
        cf.crTextColor = color;
        SendMessageW(output_, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
    SendMessageW(output_, EM_REPLACESEL, FALSE, (LPARAM)toAppend.c_str());

    ScrollToBottom();
}

void ConsoleWindow::ScrollToBottom() {
    if (!output_) return;
    SendMessageW(output_, EM_SCROLLCARET, 0, 0);
    SendMessageW(output_, WM_VSCROLL, SB_BOTTOM, 0);
}

void ConsoleWindow::SetProgressLine(const std::wstring &text) {
    if (!progress_active_) {
        Print(text, kColInfo);
        progress_active_ = true; // after Print(), which resets it
        return;
    }
    LRESULT lines = SendMessageW(output_, EM_GETLINECOUNT, 0, 0);
    LRESULT start = SendMessageW(output_, EM_LINEINDEX, (WPARAM)(lines > 0 ? lines - 1 : 0), 0);
    if (start < 0) { progress_active_ = false; Print(text, kColInfo); progress_active_ = true; return; }
    SendMessageW(output_, EM_SETSEL, (WPARAM)start, (LPARAM)-1);
    if (rich_edit_) {
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_COLOR;
        cf.crTextColor = kColInfo;
        SendMessageW(output_, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
    SendMessageW(output_, EM_REPLACESEL, FALSE, (LPARAM)text.c_str());
    ScrollToBottom();
}

// --- command history ----------------------------------------------------------

std::wstring ConsoleWindow::HistoryFilePath() const {
    // cfg\console_history.txt. Older builds kept it next to hr.exe: if only that
    // copy exists, move it into cfg/ (best effort; a failed move just means the
    // old history isn't picked up).
    const std::wstring base = GetBaseDir();
    const std::wstring dir  = base + L"\\cfg";
    const std::wstring neu  = dir + L"\\console_history.txt";
    const std::wstring old  = base + L"\\console_history.txt";
    if (GetFileAttributesW(neu.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(old.c_str()) != INVALID_FILE_ATTRIBUTES) {
        CreateDirectoryW(dir.c_str(), nullptr);
        MoveFileW(old.c_str(), neu.c_str());
    }
    return neu;
}

void ConsoleWindow::LoadHistory() {
    history_.clear();
    history_pos_ = 0;
    if (!state_.console_history_save) return;

    std::ifstream f(std::filesystem::path(HistoryFilePath()), std::ios::binary);
    if (!f) return;
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t lines_in_file = 0;
    std::istringstream is(text);
    std::string line;
    while (std::getline(is, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        ++lines_in_file;
        std::wstring w = WideFromNarrow(line);
        if (w.empty()) continue;
        if (!history_.empty() && history_.back() == w) continue;
        history_.push_back(std::move(w));
    }
    if (history_.size() > kHistoryMax)
        history_.erase(history_.begin(), history_.begin() + (history_.size() - kHistoryMax));
    history_pos_ = (int)history_.size();

    // RememberCommand() only ever appends, so the file grows; compact it
    // (rewrite with just what's kept) once it holds noticeably more than that.
    if (lines_in_file > history_.size() + 100) {
        std::ofstream out(std::filesystem::path(HistoryFilePath()), std::ios::binary | std::ios::trunc);
        for (const auto &h : history_) out << NarrowFromWide(h) << "\n";
    }
}

void ConsoleWindow::RememberCommand(const std::wstring &cmd) {
    // Same command twice in a row is stored once (like bash's ignoredups).
    if (history_.empty() || history_.back() != cmd) {
        history_.push_back(cmd);
        if (history_.size() > kHistoryMax)
            history_.erase(history_.begin(), history_.begin() + (history_.size() - kHistoryMax));
        if (state_.console_history_save) {
            CreateDirectoryW((GetBaseDir() + L"\\cfg").c_str(), nullptr);   // cfg/ may not exist yet
            std::ofstream out(std::filesystem::path(HistoryFilePath()), std::ios::binary | std::ios::app);
            if (out) out << NarrowFromWide(cmd) << "\n";   // best effort: a read-only folder just means no persistence
        }
    }
    history_pos_ = (int)history_.size();
}

void ConsoleWindow::ClearHistory() {
    history_.clear();
    history_pos_ = 0;
    DeleteFileW(HistoryFilePath().c_str());
}

void ConsoleWindow::RunCommand(const std::wstring &raw, bool confirmed) {
    std::wistringstream iss(raw);
    std::wstring cmd;
    iss >> cmd;
    if (cmd.empty()) return;

    std::transform(cmd.begin(), cmd.end(), cmd.begin(), ::towlower);

    // Alias expansion (simple one-level substitution of the command word).
    auto aliasIt = aliases_.find(cmd);
    if (aliasIt != aliases_.end()) cmd = aliasIt->second;

    // Hidden "sudo" synonym for "inwid" (deliberately undocumented).
    if (cmd == L"sudo") {
        std::wstring trimmedRaw = Trim(raw);
        size_t sp = trimmedRaw.find_first_of(L" \t");
        std::wstring rest = (sp == std::wstring::npos) ? L"" : Trim(trimmedRaw.substr(sp + 1));
        RunCommand(rest.empty() ? std::wstring(L"inwid") : (L"inwid " + rest), confirmed);
        return;
    }

    if (cmd != L"batch" && raw.find(L"&&") != std::wstring::npos) {
        PrintWarn(L"\"&&\" only chains commands inside \"batch\" - run: batch " + raw);
        return;
    }

    // "inwid <command...>" - the confirmation prefix (see the class comment in
    // console_window.h).
    if (!confirmed && cmd == L"inwid") {
        size_t sp = raw.find(L' ');
        std::wstring rest = (sp == std::wstring::npos) ? L"" : Trim(raw.substr(sp + 1));
        if (!rest.empty()) {
            std::wistringstream riss(rest);
            std::wstring rcmd;
            riss >> rcmd;
            std::transform(rcmd.begin(), rcmd.end(), rcmd.begin(), ::towlower);
            auto rAliasIt = aliases_.find(rcmd);
            if (rAliasIt != aliases_.end()) rcmd = rAliasIt->second;

            bool settingAssignment = !ExtractSettingValue(rest).empty() &&
                                      HrSettingsRegistry::Find(NarrowFromWide(rcmd)) != nullptr;

            // bter's own "inwid" command (bter plugin, pkgs/src/bter/entry.lua in github.com/homaaio/hom's
            // cmd_inwid) only ever recognizes two subcommands of its own:
            bool bterReserved = (rcmd == L"status" || rcmd == L"settings");
            if (CommandNeedsInwid(rcmd, rest) || settingAssignment || !bterReserved) {
                RunCommand(rest, /*confirmed=*/true);
                return;
            }
        }
        // Bare "inwid" (rest.empty()), or "inwid status"/"inwid settings ..." (bterReserved above)
        // - fall through below and dispatch the *original* line starting with "inwid" as an
        // ordinary command word, i.e.
    }

    // Commands that take no arguments: "clear asdf" used to just clear, "ping --x" just pong, etc.
    // Anything typed after the command word is now refused instead of silently ignored.
    {
        static const wchar_t *const kNoArgCommands[] = {
            L"version", L"ver", L"ping", L"clear", L"info",
            L"status", L"hide", L"pwd", L"whoami"
        };
        for (const wchar_t *name : kNoArgCommands) {
            if (cmd != name) continue;
            const std::wstring extra = RestAfterCommand(raw);
            if (!extra.empty()) {
                PrintWarn(cmd + L": takes no arguments (got '" + extra + L"') - not run. usage: " + cmd);
                return;
            }
            break;
        }
    }

    if (cmd == L"version") CmdVersion(raw);
    else if (cmd == L"ver") CmdVer(raw);
    else if (cmd == L"ping") CmdPing(raw);
    else if (cmd == L"echo") CmdEcho(raw);
    else if (cmd == L"clear") CmdClear(raw);
    else if (cmd == L"env") CmdEnv(raw);
    else if (cmd == L"alias") CmdAlias(raw);
    else if (cmd == L"history") CmdHistory(raw);
    else if (cmd == L"info") CmdInfo(raw);
    else if (cmd == L"status") CmdStatus(raw);
    else if (cmd == L"log") CmdLog(raw);
    else if (cmd == L"hide") CmdHide(raw);
    else if (cmd == L"sec") CmdSec(raw);
    else if (cmd == L"secui") CmdSecUi(raw);
    else if (cmd == L"secp") CmdSecP(raw);
    else if (cmd == L"hrc") CmdHrc(raw);
    else if (cmd == L"preset") {
        if (!confirmed && CommandNeedsInwid(cmd, raw)) { RefuseNeedsInwid(raw); return; }
        CmdPreset(raw);
    }
    else if (cmd == L"sethrc") CmdSetHrc(raw);
    else if (cmd == L"clip") CmdClip(raw);
    else if (cmd == L"bookmark") CmdBookmark(raw);
    else if (cmd == L"repeat") CmdRepeat(raw);
    else if (cmd == L"batch") CmdBatch(raw);
    else if (cmd == L"ls") CmdLs(raw);
    else if (cmd == L"pwd") CmdPwd(raw);
    else if (cmd == L"whoami") CmdWhoami(raw);
    else if (cmd == L"hom") {
        if (!confirmed && CommandNeedsInwid(cmd, raw)) { RefuseNeedsInwid(raw); return; }
        CmdHom(raw);
    } else if (cmd == L"rm") {
        if (!confirmed && CommandNeedsInwid(cmd, raw)) { RefuseNeedsInwid(raw); return; }
        // Route the two ported rm forms; anything else under rm (--ui,
        // @ts, bare rm_vid, etc.) isn't implemented yet.
        if (raw.find(L"--system@homrec.files") != std::wstring::npos) CmdRmSystemFiles(raw);
        else if (raw.find(L"@homrec") != std::wstring::npos) CmdRmSelfApp(raw);
        else PrintWarn(L"rm: this form isn't supported yet.");
    } else {
        // Not a built-in - see if a loaded plugin registered this name via
        // homrec.register_command() before giving up on it.
        std::vector<std::string> plugin_cmd_lines;
        if (plugins_ && plugins_->DispatchCommand(NarrowFromWide(cmd), NarrowFromWide(raw), plugin_cmd_lines)) {
            for (const auto &line : plugin_cmd_lines) PrintInfo(WideFromNarrow(line));
        } else if (TryRunSetting(cmd, raw, confirmed)) {
            // Handled - TryRunSetting() already printed its own output.
        } else {
            PrintWarn(L"Unknown command: " + cmd);
        }
    }
}

void ConsoleWindow::RefuseNeedsInwid(const std::wstring &raw) {
    PrintWarn(L"blocked - needs the \"inwid\" confirmation prefix (I Know What I'm Doing). Run: inwid " + raw);
}

bool ConsoleWindow::TryRunSetting(const std::wstring &cmd, const std::wstring &raw, bool confirmed) {
    std::string key = NarrowFromWide(cmd);
    std::wstring wvalue = ExtractSettingValue(raw);
    std::string value = NarrowFromWide(wvalue);

    if (const auto *def = HrSettingsRegistry::Find(key)) {
        if (def->sensitive && !CoreUnlocked()) {
            PrintWarn(WideFromNarrow(def->key) +
                      L": blocked - protected by core security (run \"sec 0\" first if you trust this).");
            return true;
        }
        if (value.empty()) {
            // Bare "<setting>", no value - query, same convention env/
            // alias/sec/secui/secp already use for "show current state".
            PrintInfo(WideFromNarrow(def->key) + L" = " + WideFromNarrow(def->get(state_)));
            return true;
        }
        if (!confirmed) {
            PrintWarn(WideFromNarrow(def->key) +
                      L": blocked - setting a value needs the \"inwid\" confirmation prefix. Run: inwid " + raw);
            return true;
        }
        if (!def->set(state_, value)) {
            PrintWarn(WideFromNarrow(def->key) + L": invalid value '" + wvalue + L"'");
            return true;
        }
        std::wstring target = HrcConfig::ResolveSettingsPath(state_);
        HrcConfig::Save(state_, target);
        if (target != HrcConfig::kDefaultSettingsPath) HrcConfig::Save(state_, HrcConfig::kDefaultSettingsPath);
        PrintOk(WideFromNarrow(def->key) + L" = " + wvalue);
        return true;
    }

    // Not a built-in setting either - last stop before "Unknown command":
    if (plugins_) {
        std::vector<std::string> lines;
        if (plugins_->DispatchSetting(key, value, lines)) {
            for (const auto &line : lines) PrintInfo(WideFromNarrow(line));
            return true;
        }
    }
    return false;
}

int ConsoleWindow::RunCfgFile(const std::wstring &name) {
    std::wstring cfg_dir = GetBaseDir() + L"\\cfg";
    CreateDirectoryW(cfg_dir.c_str(), nullptr);

    std::wstring path = cfg_dir + L"\\" + name + L".cfg";
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return 0;  // not present -- opt-in feature, not an error

    // Lenient decode, same reasoning/fallback as log_viewer_dialog.cpp's ReadLogFileLenient():
    // a .cfg file is something a person hand-edits in whatever text editor they've got, which
    // on Windows still quite often means "ANSI", not UTF-8.
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return 0;

    std::wstring text;
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), (int)bytes.size(), nullptr, 0);
    if (needed <= 0) needed = MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)bytes.size(), nullptr, 0);
    if (needed <= 0) {
        PrintErr(L"cfg/" + name + L".cfg: unable to decode file, skipped.");
        return 0;
    }
    text.resize(needed);
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), (int)bytes.size(), text.data(), needed) <= 0) {
        MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)bytes.size(), text.data(), needed);
    }

    int ran = 0;
    std::wistringstream stream(text);
    std::wstring line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();  // CRLF
        std::wstring trimmed = Trim(line);
        if (trimmed.empty()) continue;
        // "//" (Source/Quake-style cfg convention) and "#" (real Linux
        // shell script comment convention) both work as comment markers,
        // so people can use whichever they're already used to.
        if (trimmed.compare(0, 2, L"//") == 0 || trimmed[0] == L'#') continue;

        RunCommand(trimmed, /*confirmed=*/true);
        ++ran;
    }

    PrintInfo(L"cfg/" + name + L".cfg: ran " + std::to_wstring(ran) +
              (ran == 1 ? L" command." : L" commands."));
    return ran;
}
