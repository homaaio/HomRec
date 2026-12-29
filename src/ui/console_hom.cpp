// console_hom.cpp - ConsoleWindow: the `hom` command (runs hom.exe, hom restore, output queue to the UI thread).
#include "console_window_internal.h"

namespace {

bool FileExists(const std::wstring &p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// Runs `cmdline` as a child process with working directory `cwd` and hands every line of
// its combined stdout+stderr to `on_line` AS IT ARRIVES (on a reader thread - `on_line`
// must be thread-safe).
bool RunCapturedProcess(const std::wstring &cmdline, const std::wstring &cwd,
                         DWORD idle_timeout_ms, DWORD max_total_ms,
                         const std::atomic<bool> &cancel,
                         const std::function<void(const std::wstring &)> &on_line,
                         DWORD *out_code, bool *out_idle_timeout) {
    *out_idle_timeout = false;
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) return false;
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.hStdOutput = hWrite;
    si.hStdError  = hWrite;
    si.dwFlags    = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mut_cmd(cmdline.begin(), cmdline.end());
    mut_cmd.push_back(L'\0');
    if (!CreateProcessW(nullptr, mut_cmd.data(), nullptr, nullptr, TRUE,
                         CREATE_NO_WINDOW, nullptr,
                         cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        return false;
    }
    CloseHandle(hWrite);

    std::atomic<ULONGLONG> last_activity{GetTickCount64()};
    std::thread reader([&]() {
        std::string pending;
        // Cuts complete lines off the front of `pending` (the split is done on
        // raw bytes BEFORE UTF-8 decoding, so a multi-byte character cut in half
        // by a read boundary is never decoded in two pieces).
        auto emit_lines = [&](bool at_eof) {
            for (;;) {
                size_t nl = pending.find('\n');
                std::string line;
                if (nl != std::string::npos) {
                    line = pending.substr(0, nl);
                    pending.erase(0, nl + 1);
                } else if (at_eof || pending.size() > 65536) {
                    if (pending.empty()) return;   // nothing left at EOF - don't invent a blank line
                    line.swap(pending);            // unterminated tail / runaway line without '\n'
                } else {
                    return;
                }
                // 1) Drop the '\r' of a "\r\n" ending FIRST.
                while (!line.empty() && line.back() == '\r') line.pop_back();
                // 2) What is left may be a '\r'-redrawn progress line ("old\rnew"):
                //    keep the part after the last '\r', i.e. what is visible last.
                size_t cr = line.rfind('\r');
                if (cr != std::string::npos) line = line.substr(cr + 1);
                // Blank lines are kept on purpose (hom's usage text uses them).
                on_line(WideFromNarrow(line));
                if (nl == std::string::npos) return;
            }
        };
        char buf[4096];
        DWORD br = 0;
        while (ReadFile(hRead, buf, sizeof(buf), &br, nullptr) && br) {
            last_activity = GetTickCount64();
            pending.append(buf, br);
            emit_lines(false);
        }
        emit_lines(true);
    });

    const ULONGLONG started_at = GetTickCount64();
    bool timed_out = false, killed = false;
    for (;;) {
        if (WaitForSingleObject(pi.hProcess, 200) != WAIT_TIMEOUT) break;
        ULONGLONG now = GetTickCount64();
        if (cancel.load()) {
            killed = true;
        } else if (now - last_activity.load() > idle_timeout_ms || now - started_at > max_total_ms) {
            timed_out = true;
        }
        if (killed || timed_out) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
    }

    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    // The process exiting (naturally, or via TerminateProcess just above)
    // closes its inherited handle to the write end, which is what lets
    // the reader thread's ReadFile loop see EOF and return.
    reader.join();
    CloseHandle(hRead);

    *out_idle_timeout = timed_out;
    *out_code = code;
    return true;
}

// hom lives in its own repo now (github.com/homaaio/hom); `hom restore` downloads hom.exe from its
// latest release. (Same address `hom update` uses, so the two always agree.)
static const char kHomExeUrl[] = "https://github.com/homaaio/hom/releases/latest/download/hom.exe";

static std::string HomFormatBytes(long long b) {
    char buf[32];
    if (b < 0) b = 0;
    if (b < 1024)                std::snprintf(buf, sizeof(buf), "%lld B", b);
    else if (b < 1024LL * 1024)  std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1024.0);
    else                         std::snprintf(buf, sizeof(buf), "%.1f MB", b / (1024.0 * 1024.0));
    return buf;
}

// "[#####---------------]  25%  1.0 / 4.0 MB  ~4s" (same look as the bar hom prints itself)
static std::string HomFormatProgress(int pct, long long received, long long total, int eta_sec) {
    std::string s;
    if (pct >= 0 && total > 0) {
        if (pct > 100) pct = 100;
        const int width = 20;
        int filled = pct * width / 100;
        s += "[";
        s.append((size_t)filled, '#');
        s.append((size_t)(width - filled), '-');
        char buf[32];
        std::snprintf(buf, sizeof(buf), "] %3d%%  ", pct);
        s += buf;
        s += HomFormatBytes(received) + " / " + HomFormatBytes(total);
    } else {
        s += "downloading...  " + HomFormatBytes(received);
    }
    if (eta_sec >= 0) {
        char buf[32];
        if (eta_sec >= 60) std::snprintf(buf, sizeof(buf), "  ~%dm %02ds", eta_sec / 60, eta_sec % 60);
        else               std::snprintf(buf, sizeof(buf), "  ~%ds", eta_sec);
        s += buf;
    }
    return s;
}

// Downloads hom.exe again from the latest hom release to <hom_path>.new and moves it into place.
bool RestoreHomExe(const std::wstring &hom_path, const std::wstring &base_dir,
                   const std::atomic<bool> &cancel,
                   const std::function<void(int, std::wstring)> &push) {
    (void)base_dir;
    const std::wstring url = WideFromNarrow(kHomExeUrl);
    const std::wstring tmp = hom_path + L".new";

    push(1, L"hom: downloading hom.exe from " + url);

    HrUpdate::DownloadState st;
    std::atomic<bool> done{false};
    bool ok = false;
    std::thread dl([&]() {
        ok = HrUpdate::DownloadExeFile(url, tmp, &st);
        done = true;
    });

    const auto t0 = std::chrono::steady_clock::now();
    auto emit = [&](unsigned long long got, unsigned long long total, bool final) {
        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        int pct = total > 0 ? (int)std::min<unsigned long long>(100, got * 100 / total) : -1;
        int eta = -1;
        if (!final && total > 0 && got > 0 && elapsed >= 0.5)
            eta = (int)((double)(total - got) / ((double)got / elapsed) + 0.5);
        std::wostringstream os;
        os << L"@progress " << pct << L" " << got << L" " << total << L" " << eta;
        push(5, os.str());
    };
    while (!done.load()) {
        if (cancel.load()) st.cancel = true;
        Sleep(120);
        emit(st.received.load(), st.total.load(), false);
    }
    dl.join();

    if (!ok) {
        DeleteFileW(tmp.c_str());
        if (!cancel.load()) {
            push(4, L"hom: couldn't download " + url);
            push(1, L"  check your connection, or copy hom.exe next to hr.exe by hand "
                    L"(it is in the portable archive and on github.com/homaaio/hom/releases).");
        }
        return false;
    }
    emit(st.received.load(), st.total.load(), true);
    if (!MoveFileExW(tmp.c_str(), hom_path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DWORD err = GetLastError();
        DeleteFileW(tmp.c_str());
        push(4, L"hom: downloaded hom.exe but couldn't put it in place (error " + std::to_wstring(err) +
                L") - is hom.exe running or is the folder read-only?");
        return false;
    }
    push(2, L"hom.exe restored (" + WideFromNarrow(HomFormatBytes((long long)st.received.load())) + L")");
    return true;
}

} // namespace

void ConsoleWindow::JoinPendingHomThread() {
    if (hom_thread_.joinable()) hom_thread_.join();
}

// Called from hom_thread_ (and RestoreHomExe()): hands one line to the UI thread.
void ConsoleWindow::QueueHomLine(HWND target, HomLineKind kind, std::wstring text) {
    bool need_post = false;
    {
        std::lock_guard<std::mutex> lk(hom_lines_mtx_);
        hom_lines_.push_back({kind, std::move(text)});
        need_post = !hom_lines_pending_;
        hom_lines_pending_ = true;
    }
    if (need_post && target) PostMessageW(target, kWmHomLines, 0, 0);
}

void ConsoleWindow::DrainHomLines() {
    std::deque<HomLine> lines;
    {
        std::lock_guard<std::mutex> lk(hom_lines_mtx_);
        lines.swap(hom_lines_);
        hom_lines_pending_ = false;
    }
    if (lines.empty()) return;

    if (rich_edit_) SendMessageW(output_, WM_SETREDRAW, FALSE, 0);
    for (const HomLine &l : lines) {
        switch (l.kind) {
            case kHomProgress: {
                if (hom_cancel_) break;   // no more progress bars after "^C"
                // "@progress <pct> <received> <total> <eta_sec>" (pct/eta -1 = unknown)
                std::wistringstream is(l.text.substr(9));
                int pct = -1, eta = -1;
                long long got = 0, total = 0;
                is >> pct >> got >> total >> eta;
                SetProgressLine(L"  " + WideFromNarrow(HomFormatProgress(pct, got, total, eta)));
                if (total > 0 && got >= total) EndProgressLine();   // finished - whatever comes next is a new line
                break;
            }
            case kHomInfo: PrintInfo(l.text); break;
            case kHomOk:   PrintOk(l.text);   break;
            case kHomWarn: PrintWarn(l.text); break;
            case kHomErr:  PrintErr(l.text);  break;
            default:       Print(l.text, kColText); break;
        }
    }
    if (rich_edit_) {
        SendMessageW(output_, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(output_, nullptr, FALSE);
    }
    ScrollToBottom();   // after redraw is back on - scrolling while it is off is lost
}

void ConsoleWindow::CmdHom(const std::wstring &raw) {
    // Strip the leading "hom" token itself; everything after it is
    // forwarded to hom.exe verbatim ("hom install input-overlay" ->
    // argv = {"install", "input-overlay"}, same as typing it in a shell).
    std::wstring args;
    size_t sp = raw.find(L' ');
    if (sp != std::wstring::npos) args = Trim(raw.substr(sp + 1));

    std::wstring sub;
    {
        std::wistringstream is(args);
        is >> sub;
        std::transform(sub.begin(), sub.end(), sub.begin(), ::towlower);
    }

    // The UI thread never waits for hom: a second command while one is still
    // running is simply refused.
    if (hom_busy_.load()) {
        PrintWarn(L"hom: the previous hom command is still running - wait for it to finish.");
        return;
    }
    JoinPendingHomThread();

    std::wstring base_dir = GetBaseDir();
    std::wstring hom_path = base_dir + L"\\hom.exe";

    // `hom restore` is handled here, not by hom.exe (which may not exist):
    // it downloads hom.exe again. The same download also happens by itself
    // when hom.exe is missing and any other hom command is typed.
    const bool restore_only = (sub == L"restore" || sub == L"repair");
    const bool need_restore = restore_only || !FileExists(hom_path);

    if (need_restore && !restore_only)
        PrintWarn(L"hom: hom.exe not found in " + base_dir + L" - downloading it again.");

    // --progress=lines: hom reports downloads as "@progress ..." lines which
    // DrainHomLines() draws as one live bar (hom itself would draw '\r' bars
    // only on a real terminal).
    std::wstring cmdline = L"\"" + hom_path + L"\" --progress=lines" + (args.empty() ? L"" : L" " + args);

    // Off by default (console_hom_log): the bar and hom's own first line
    // already say what is happening.
    if (state_.console_hom_log && !restore_only)
        PrintInfo(L"hom: running " + (args.empty() ? std::wstring(L"hom") : L"hom " + args) + L"...");

    HidePrompt(); // no input until kWmHomDone
    hom_busy_ = true;
    hom_cancel_ = false;
    HWND self_hwnd = hwnd_;
    hom_thread_ = std::thread([this, self_hwnd, cmdline, base_dir, hom_path, need_restore, restore_only]() {
        HomResult res;
        res.hom_path = hom_path;
        // self_hwnd, not hwnd_ - hwnd_ itself is only ever touched on the UI
        // thread; reading it from here right as the window might be closing
        // would be a race. The value was captured up front instead.
        auto push = [this, self_hwnd](int kind, std::wstring text) {
            QueueHomLine(self_hwnd, static_cast<HomLineKind>(kind), std::move(text));
        };

        bool ok = true;
        if (need_restore) {
            ok = RestoreHomExe(hom_path, base_dir, hom_cancel_, push);
            res.restore_failed = !ok;
        }
        if (ok && restore_only) {
            res.started = true;
        } else if (ok) {
            // Run with cwd = base_dir so "hom install <name>" writes to <base_dir>\plugins\, the same
            // folder HomRec's own plugin loader reads from.
            DWORD code = 0;
            bool idle = false;
            res.started = RunCapturedProcess(
                cmdline, base_dir, 30000, 15 * 60 * 1000, hom_cancel_,
                [&push](const std::wstring &line) {
                    push(line.rfind(L"@progress ", 0) == 0 ? kHomProgress : kHomPlain, line);
                },
                &code, &idle);
            res.code = code;
            res.idle_timeout = idle;
        }
        {
            std::lock_guard<std::mutex> lk(hom_result_mtx_);
            hom_result_ = std::move(res);
        }
        if (self_hwnd) PostMessageW(self_hwnd, kWmHomDone, 0, 0);
    });
}
