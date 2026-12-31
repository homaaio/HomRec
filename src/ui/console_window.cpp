// console_window.cpp - ConsoleWindow: the window itself, output, history and command dispatch.
// The command implementations are in console_commands.cpp, console_hom.cpp and console_system.cpp.
#include "console_window_internal.h"

namespace {

// Console output sizing: Print() trims scrollback once the text passes
// kOutputKeepChars; kOutputHardLimitChars is the control's own cap (set once
// in OnCreate) and is deliberately far above it.
constexpr int kOutputKeepChars      = 1000000;
constexpr int kOutputHardLimitChars = 4000000;
constexpr size_t kInputMaxChars     = 1023;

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

enum { IDC_CONSOLE_OUTPUT = 9002 };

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
        case WM_SETFOCUS:
            if (output_) SetFocus(output_);
            return 0;
        case WM_CTLCOLORSTATIC: { // only the plain-EDIT fallback; RichEdit sets its own colors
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

            if (hom_cancel_ || res.restore_failed) {
                // "^C" is already on screen / RestoreHomExe() already printed why.
            } else if (!res.started) {
                PrintErr(L"hom: couldn't start " + res.hom_path);
            } else if (res.idle_timeout) {
                PrintErr(L"hom: no output for 30s - killed (network hang?)");
            } else if (res.code != 0) {
                PrintWarn(L"hom: exited with code " + std::to_wstring(res.code));
            }
            ShowPrompt();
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
    SetFocus(output_);
    ScrollToBottom();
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

    output_proc_ = (WNDPROC)GetWindowLongPtrW(output_, GWLP_WNDPROC);
    SetWindowLongPtrW(output_, GWLP_USERDATA, (LONG_PTR)this);
    SetWindowLongPtrW(output_, GWLP_WNDPROC, (LONG_PTR)TermProcThunk);
    LoadHistory();
    ShowPrompt();
}

void ConsoleWindow::OnSize(int w, int h) {
    if (output_) SetWindowPos(output_, nullptr, 8, 8, w - 16, h - 16, SWP_NOZORDER);
}

void ConsoleWindow::OnCommand(int, int, HWND) {}

void ConsoleWindow::Print(const std::wstring &line, COLORREF color) {
    progress_active_ = false;   // anything printed ends a rewritten progress line
    const bool redraw_prompt = prompt_visible_;   // output goes above the line being typed
    HidePrompt();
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

    if (redraw_prompt) ShowPrompt();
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

// --- terminal input -----------------------------------------------------------
// The control is read-only: everything on screen is put there by this class, so paste, cut, undo and
// drag-and-drop can't change the scrollback. The line being typed is kept in line_ and drawn after "$ ".
// Everything here runs from window messages; there are no timers or polling.

LRESULT CALLBACK ConsoleWindow::TermProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *self = reinterpret_cast<ConsoleWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_WANTARROWS;
        case WM_KEYDOWN:
            if (self->OnTermKey(wParam)) return 0;
            break;
        case WM_CHAR: // control characters are handled (or ignored) in OnTermKey()
            if (wParam >= 0x20 && wParam != 0x7F) self->InsertInput(std::wstring(1, (wchar_t)wParam));
            return 0;
        case WM_PASTE:
            self->Paste();
            return 0;
        case WM_RBUTTONUP: // as in a Windows terminal: copy the selection, otherwise paste
            if (!self->CopySelection()) self->Paste();
            return 0;
    }
    return CallWindowProcW(self->output_proc_, hwnd, msg, wParam, lParam);
}

bool ConsoleWindow::OnTermKey(WPARAM vk) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0; // AltGr is Ctrl+Alt
    const bool shift = GetKeyState(VK_SHIFT) < 0;

    if (ctrl && (vk == 'C' || vk == VK_INSERT)) {
        if (!CopySelection() && vk == 'C') Interrupt();
        return true;
    }
    if ((ctrl && vk == 'V') || (shift && vk == VK_INSERT)) { Paste(); return true; }

    // Not accepting input, or Shift is selecting text: the read-only control only moves around.
    if (!prompt_visible_ || (shift && vk != VK_RETURN && vk != VK_BACK)) return false;

    // One character left/right of i, keeping surrogate pairs together.
    auto left = [&](size_t i) {
        if (i == 0) return i;
        return (i >= 2 && IS_LOW_SURROGATE(line_[i - 1])) ? i - 2 : i - 1;
    };
    auto right = [&](size_t i) {
        if (i >= line_.size()) return i;
        return (i + 1 < line_.size() && IS_HIGH_SURROGATE(line_[i])) ? i + 2 : i + 1;
    };
    auto word_left = [&](size_t i) {
        while (i > 0 && line_[i - 1] == L' ') --i;
        while (i > 0 && line_[i - 1] != L' ') --i;
        return i;
    };
    auto word_right = [&](size_t i) {
        while (i < line_.size() && line_[i] != L' ') ++i;
        while (i < line_.size() && line_[i] == L' ') ++i;
        return i;
    };

    switch (vk) {
        case VK_RETURN: Submit(); return true;
        case VK_BACK: {
            const size_t from = ctrl ? word_left(cur_) : left(cur_);
            line_.erase(from, cur_ - from);
            cur_ = from;
            break;
        }
        case VK_DELETE: line_.erase(cur_, right(cur_) - cur_); break;
        case VK_LEFT:   cur_ = ctrl ? word_left(cur_) : left(cur_); break;
        case VK_RIGHT:  cur_ = ctrl ? word_right(cur_) : right(cur_); break;
        case VK_HOME:   if (ctrl) return false; cur_ = 0; break;
        case VK_END:    if (ctrl) return false; cur_ = line_.size(); break;
        case VK_UP:     if (ctrl) return false; HistoryStep(-1); return true;
        case VK_DOWN:   if (ctrl) return false; HistoryStep(+1); return true;
        case 'U':       if (!ctrl) return false; line_.erase(0, cur_); cur_ = 0; break;
        case 'L':       // clear the screen, keep the line being typed
            if (!ctrl) return false;
            SetWindowTextW(output_, L"");
            prompt_visible_ = false;
            ShowPrompt();
            return true;
        default: return false;
    }
    RenderInput();
    return true;
}

LONG ConsoleWindow::EndPos() {
    // Asked from the control: RichEdit counts a line break as one character, GetWindowTextLength as two.
    DWORD a = 0, b = 0;
    SendMessageW(output_, EM_SETSEL, 0x7FFFFFFF, 0x7FFFFFFF);
    SendMessageW(output_, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    return (LONG)a;
}

void ConsoleWindow::ReplaceRange(LONG from, LONG to, const std::wstring &text, COLORREF color) {
    SendMessageW(output_, EM_HIDESELECTION, TRUE, 0);   // keeps the replaced range from flashing as selected
    SendMessageW(output_, EM_SETSEL, (WPARAM)from, (LPARAM)to);
    if (rich_edit_) {
        CHARFORMAT2W cf{};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_COLOR;
        cf.crTextColor = color;
        SendMessageW(output_, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    }
    SendMessageW(output_, EM_REPLACESEL, FALSE, (LPARAM)text.c_str());
    SendMessageW(output_, EM_HIDESELECTION, FALSE, 0);
}

void ConsoleWindow::ShowPrompt() {
    if (!output_ || prompt_visible_ || exec_depth_ > 0 || hom_busy_.load()) return;
    progress_active_ = false;
    prompt_pos_ = EndPos();
    ReplaceRange(prompt_pos_, prompt_pos_, prompt_pos_ > 0 ? L"\r\n$ " : L"$ ", kColPrompt);
    input_pos_ = EndPos();
    prompt_visible_ = true;
    RenderInput();
}

void ConsoleWindow::HidePrompt() {
    if (!prompt_visible_) return;
    ReplaceRange(prompt_pos_, EndPos(), L"", kColText);
    prompt_visible_ = false;
}

void ConsoleWindow::RenderInput() {
    ReplaceRange(input_pos_, EndPos(), line_, kColText);
    ScrollToBottom();
    const LONG caret = input_pos_ + (LONG)cur_;
    SendMessageW(output_, EM_SETSEL, (WPARAM)caret, (LPARAM)caret);
}

void ConsoleWindow::InsertInput(const std::wstring &text) {
    if (!prompt_visible_ || line_.size() >= kInputMaxChars) return;
    const std::wstring add = text.substr(0, kInputMaxChars - line_.size());
    line_.insert(cur_, add);
    cur_ += add.size();
    // Half of a surrogate pair is drawn together with its other half.
    if (!add.empty() && !IS_HIGH_SURROGATE(add.back())) RenderInput();
}

void ConsoleWindow::Paste() {
    if (!prompt_visible_ || !OpenClipboard(hwnd_)) return;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t *p = static_cast<const wchar_t *>(GlobalLock(data))) {
            std::wstring s(p, wcscspn(p, L"\r\n")); // first line only, so pasting never runs anything
            std::replace(s.begin(), s.end(), L'\t', L' ');
            InsertInput(s);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
}

bool ConsoleWindow::CopySelection() {
    DWORD a = 0, b = 0;
    SendMessageW(output_, EM_GETSEL, (WPARAM)&a, (LPARAM)&b);
    if (a == b) return false;
    SendMessageW(output_, WM_COPY, 0, 0);
    // Drop the selection, so that the next Ctrl+C interrupts.
    const LONG caret = prompt_visible_ ? input_pos_ + (LONG)cur_ : EndPos();
    SendMessageW(output_, EM_SETSEL, (WPARAM)caret, (LPARAM)caret);
    return true;
}

void ConsoleWindow::HistoryStep(int dir) {
    const int n = (int)history_.size();
    const int pos = std::clamp(history_pos_ + dir, 0, n);
    if (pos == history_pos_) return;
    if (history_pos_ == n) history_draft_ = line_;
    history_pos_ = pos;
    line_ = pos == n ? history_draft_ : history_[(size_t)pos];
    cur_ = line_.size();
    RenderInput();
}

void ConsoleWindow::Submit() {
    const std::wstring cmd = Trim(line_);
    prompt_visible_ = false;            // "$ <line>" stays in the scrollback as typed
    line_.clear();
    cur_ = 0;
    history_pos_ = (int)history_.size();
    if (state_.cmd_sound) MessageBeep(MB_OK);
    if (cmd.empty()) { ShowPrompt(); return; }
    RememberCommand(cmd);
    RunSingleCommand(cmd, /*confirmed=*/false);
    // Keys pressed while the command held the UI thread are dropped, not typed afterwards.
    MSG msg;
    while (PeekMessageW(&msg, output_, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE)) {}
}

void ConsoleWindow::Interrupt() {
    if (hom_busy_.load()) {
        if (!hom_cancel_.exchange(true)) Print(L"^C");   // kWmHomDone brings the prompt back
    } else if (prompt_visible_) {
        const LONG end = EndPos();
        ReplaceRange(end, end, L"^C", kColText);
        prompt_visible_ = false;
        line_.clear();
        cur_ = 0;
        history_pos_ = (int)history_.size();
        ShowPrompt();
    }
}

void ConsoleWindow::RunSingleCommand(const std::wstring &raw, bool confirmed) {
    ++exec_depth_;
    RunCommand(raw, confirmed);
    --exec_depth_;
    ShowPrompt();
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
    ++exec_depth_;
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
    --exec_depth_;
    ShowPrompt();
    return ran;
}
