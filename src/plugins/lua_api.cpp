#include "lua_api.h"
#include "lua_engine.h"
#include "../core/input_overlay_registry.h"
#include "../utils/plugin_log.h"
#include "../utils/log_paths.h"
#include "../ui/theme.h"
#include "../ui/recording_controller.h"
#include "../ui/version.h"
#include <windows.h>
#include <wininet.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <string>
#include <cstdio>
#include <cctype>
#include <fstream>
#include <ctime>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <vector>

extern "C" {
    #include "lua.h"
    #include "lauxlib.h"
    #include "lualib.h"
}

#include "../ui/hrc_config.h"
#include "../core/settings_registry.h"
#include "../utils/str_convert.h"

#pragma comment(lib, "wininet.lib")

namespace {

// Retrieves the upvalue every homrec.* function needs: the engine pointer,
// this plugin's id, and its directory (for the plugin store).
struct Upvalues {
    LuaPluginEngine *engine;
    std::string plugin_id;
    std::string plugin_dir;
};

Upvalues *GetUpvalues(lua_State *L) {
    return static_cast<Upvalues *>(lua_touserdata(L, lua_upvalueindex(1)));
}

// Permission check for the plugin.json "permissions" model (todo2.3.md section 4).
enum class Perm { Network, Filesystem, Store };
bool HasPermission(Upvalues *uv, Perm which) {
    const PluginManifest *m = uv->engine->GetManifest(uv->plugin_id);
    if (!m) return true;
    switch (which) {
        case Perm::Network:    return m->permissions.network;
        case Perm::Filesystem: return m->permissions.filesystem;
        case Perm::Store:      return m->permissions.store;
    }
    return true;
}

// Guards homrec.log_to()'s per-file writes - separate from HrPluginLog's
// own internal mutex since this opens whatever file the plugin named,
// not logs\plugins.log itself.
std::mutex &CustomLogMutex() {
    static std::mutex m;
    return m;
}

std::wstring Utf8ToWide(const std::string &s) {
    if (s.empty()) return std::wstring();
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return std::wstring();
    std::wstring w(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), wlen);
    if (!w.empty() && w.back() == L'\0') w.pop_back(); // drop the NUL MultiByteToWideChar counted
    return w;
}

std::string ColorRefToHex(COLORREF c) {
    char buf[8];
    snprintf(buf, sizeof(buf), "#%02x%02x%02x", GetRValue(c), GetGValue(c), GetBValue(c));
    return buf;
}

struct ToastState { std::wstring text; };

LRESULT CALLBACK ToastProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto *st = reinterpret_cast<ToastState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_NCCREATE: {
            auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT r; GetClientRect(hwnd, &r);
            HBRUSH bg = CreateSolidBrush(RGB(30, 30, 46));
            FillRect(hdc, &r, bg);
            DeleteObject(bg);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(205, 214, 244));
            InflateRect(&r, -10, -10);
            DrawTextW(hdc, st->text.c_str(), -1, &r, DT_LEFT | DT_WORDBREAK);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            delete st;
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void ShowToastPopup(const std::string &message, int duration_ms) {
    static bool registered = false;
    static const wchar_t kClass[] = L"HomRecPluginToast";
    if (!registered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = ToastProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClass;
        RegisterClassW(&wc);
        registered = true;
    }
    int wlen = MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, nullptr, 0);
    std::wstring wtext(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, wtext.data(), wlen);

    auto *st = new ToastState{ wtext };
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    const int W = 280, H = 80;
    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kClass, L"",
                                 WS_POPUP | WS_BORDER,
                                 sw - W - 20, sh - H - 60, W, H,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), st);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    SetTimer(hwnd, 1, (UINT)duration_ms, nullptr);
    // Deliberately not pumping a message loop here - this reuses whatever
    // loop is already running (main window's), same as a Tk `after()`
    // toast would piggyback on Tk's own mainloop.
}

int L_show_toast(lua_State *L) {
    const char *msg = luaL_checkstring(L, 1);
    int duration = (int)luaL_optinteger(L, 3, 3000);
    ShowToastPopup(msg, duration);
    return 0;
}

// --- homrec.show_list_window(): title, subtitle, scrollable list, optional "Don't show again" ---
struct ListWindowState {
    std::wstring title, subtitle;
    std::vector<std::wstring> lines;
    std::string plugin_dir, store_key; // no checkbox when store_key is empty
    ThemeColors c;
    HBRUSH bg = nullptr;
    HFONT titleFont = nullptr, textFont = nullptr, boldFont = nullptr;
    int dpi = 96;
    int Px(int v) const { return MulDiv(v, dpi, 96); }
};

LRESULT CALLBACK ListWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          (LONG_PTR)reinterpret_cast<CREATESTRUCTW *>(lParam)->lpCreateParams);
    }
    auto *st = reinterpret_cast<ListWindowState *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);
    switch (msg) {
        case WM_ERASEBKGND: {
            RECT r; GetClientRect(hwnd, &r);
            FillRect((HDC)wParam, &r, st->bg);
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            SetBkMode(hdc, TRANSPARENT);
            HGDIOBJ old = SelectObject(hdc, st->titleFont);
            SetTextColor(hdc, st->c.accent);
            RECT r = { st->Px(16), st->Px(14), st->Px(324), st->Px(50) };
            DrawTextW(hdc, st->title.c_str(), -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(hdc, st->textFont);
            SetTextColor(hdc, st->c.text_secondary);
            r = { st->Px(16), st->Px(52), st->Px(324), st->Px(74) };
            DrawTextW(hdc, st->subtitle.c_str(), -1, &r, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(hdc, old);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_MEASUREITEM:
            reinterpret_cast<MEASUREITEMSTRUCT *>(lParam)->itemHeight = st->Px(22);
            return TRUE;
        case WM_DRAWITEM: {
            auto *d = reinterpret_cast<DRAWITEMSTRUCT *>(lParam);
            FillRect(d->hDC, &d->rcItem, st->bg);
            if (d->itemID >= st->lines.size()) return TRUE;
            std::wstring text = st->lines[d->itemID];
            if (text.empty()) return TRUE;
            bool header = text.back() == L':';
            COLORREF color = st->c.text;
            if (header) {
                color = text == L"Fixed:" ? st->c.success : text == L"Changed:" ? st->c.warning : st->c.accent;
            } else {
                text = L"\u2022  " + text;
            }
            SetBkMode(d->hDC, TRANSPARENT);
            SetTextColor(d->hDC, color);
            HGDIOBJ old = SelectObject(d->hDC, header ? st->boldFont : st->textFont);
            RECT r = d->rcItem;
            if (!header) r.left += st->Px(8);
            DrawTextW(d->hDC, text.c_str(), -1, &r, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
            SelectObject(d->hDC, old);
            return TRUE;
        }
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
            SetBkMode((HDC)wParam, TRANSPARENT);
            SetTextColor((HDC)wParam, st->c.text_secondary);
            return (LRESULT)st->bg;
        case WM_COMMAND:
            if (LOWORD(wParam) == 2 && HIWORD(wParam) == BN_CLICKED) {
                bool checked = SendMessageW((HWND)lParam, BM_GETCHECK, 0, 0) == BST_CHECKED;
                PluginStore::Set(st->plugin_dir, st->store_key, checked ? "0" : "1");
            }
            return 0;
        case WM_TIMER: // delayed show, so the window ends up above the main window at startup
            KillTimer(hwnd, 1);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetForegroundWindow(hwnd);
            SetFocus(GetDlgItem(hwnd, 1)); // mouse wheel scrolls the list
            return 0;
        case WM_NCDESTROY:
            DeleteObject(st->bg);
            DeleteObject(st->titleFont);
            DeleteObject(st->textFont);
            DeleteObject(st->boldFont);
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void ShowListWindow(ListWindowState *st) {
    static const wchar_t kClass[] = L"HomRecPluginList";
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSW wc = {};
    wc.lpfnWndProc = ListWindowProc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassW(&wc); // fails harmlessly after the first call
    if (HWND old = FindWindowW(kClass, nullptr)) DestroyWindow(old);

    HDC screen = GetDC(nullptr);
    st->dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);
    auto font = [&](int height, int weight) {
        return CreateFontW(-st->Px(height), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    st->titleFont = font(24, FW_BOLD);
    st->textFont = font(14, FW_NORMAL);
    st->boldFont = font(15, FW_BOLD);
    st->bg = CreateSolidBrush(st->c.bg);

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT wr = { 0, 0, st->Px(340), st->Px(420) };
    AdjustWindowRect(&wr, style, FALSE);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    HWND hwnd = CreateWindowExW(0, kClass, L"Changelog", style,
                                (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2,
                                w, h, nullptr, nullptr, inst, st);
    if (!hwnd) return;
    BOOL dark = GetRValue(st->c.bg) + GetGValue(st->c.bg) + GetBValue(st->c.bg) < 384;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    HWND list = CreateWindowExW(0, L"LISTBOX", L"",
                                WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_OWNERDRAWFIXED | LBS_NOSEL | LBS_NOINTEGRALHEIGHT,
                                st->Px(16), st->Px(86), st->Px(308), st->Px(st->store_key.empty() ? 318 : 286),
                                hwnd, (HMENU)1, inst, nullptr);
    SetWindowTheme(list, dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    for (size_t i = 0; i < st->lines.size(); ++i) SendMessageW(list, LB_ADDSTRING, 0, (LPARAM)i);

    if (!st->store_key.empty()) {
        HWND box = CreateWindowExW(0, L"BUTTON", L"Don't show again", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   st->Px(16), st->Px(386), st->Px(200), st->Px(22), hwnd, (HMENU)2, inst, nullptr);
        SetWindowTheme(box, L"", L""); // the themed checkbox ignores the text colour
        SendMessageW(box, WM_SETFONT, (WPARAM)st->textFont, FALSE);
        bool off = PluginStore::Get(st->plugin_dir, st->store_key, "1") == "0";
        SendMessageW(box, BM_SETCHECK, off ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    SetTimer(hwnd, 1, 500, nullptr);
}

int L_show_list_window(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *title = luaL_checkstring(L, 1);
    const char *subtitle = luaL_checkstring(L, 2);
    std::string body = luaL_checkstring(L, 3);
    const char *store_key = luaL_optstring(L, 4, "");
    if (*store_key && !HasPermission(uv, Perm::Store)) {
        return luaL_error(L, "store access disabled for this plugin (see permissions in plugin.json)");
    }
    const ThemeColors *c = uv->engine->colors();
    auto *st = new ListWindowState();
    st->title = Utf8ToWide(title);
    st->subtitle = Utf8ToWide(subtitle);
    st->plugin_dir = uv->plugin_dir;
    st->store_key = store_key;
    st->c = c ? *c : GetBuiltinTheme("dark");
    for (size_t start = 0; start < body.size(); ) {
        size_t end = body.find('\n', start);
        if (end == std::string::npos) end = body.size();
        std::string line = body.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        st->lines.push_back(Utf8ToWide(line));
        start = end + 1;
    }
    ShowListWindow(st);
    return 0;
}

int L_app_version(lua_State *L) {
    lua_pushstring(L, HR_APP_VERSION);
    return 1;
}

int L_store_set(lua_State *L) {
    auto *uv = GetUpvalues(L);
    if (!HasPermission(uv, Perm::Store)) {
        return luaL_error(L, "store access disabled for this plugin (see permissions in plugin.json)");
    }
    const char *key = luaL_checkstring(L, 1);
    const char *value = luaL_checkstring(L, 2); // string/number/bool values only, see lua_engine.h's PluginStore note
    PluginStore::Set(uv->plugin_dir, key, value);
    return 0;
}

int L_store_get(lua_State *L) {
    auto *uv = GetUpvalues(L);
    if (!HasPermission(uv, Perm::Store)) {
        return luaL_error(L, "store access disabled for this plugin (see permissions in plugin.json)");
    }
    const char *key = luaL_checkstring(L, 1);
    const char *def = luaL_optstring(L, 2, "");
    std::string v = PluginStore::Get(uv->plugin_dir, key, def);
    lua_pushstring(L, v.c_str());
    return 1;
}

std::string LuaValueToSettingString(lua_State *L, int idx) {
    if (lua_isboolean(L, idx)) return lua_toboolean(L, idx) ? "true" : "false";
    if (lua_isnumber(L, idx)) {
        // lua_tostring would coerce+replace the stack slot in old Lua
        // versions; use snprintf on the numeric value instead so we don't
        // disturb whatever the caller does with the stack afterwards.
        char buf[64];
        snprintf(buf, sizeof(buf), "%.17g", (double)lua_tonumber(L, idx));
        return buf;
    }
    const char *s = lua_tostring(L, idx);
    return s ? s : "";
}

// Pushes `text` onto the Lua stack as whatever native type `kind` implies,
// so homrec.get_setting("countdown") keeps returning a real Lua boolean
// (not the string "1") the way plugins already expect.
void PushSettingValue(lua_State *L, HrSettingsRegistry::Kind kind, const std::string &text) {
    switch (kind) {
        case HrSettingsRegistry::Kind::Bool:
            lua_pushboolean(L, HrToBool(text));
            break;
        case HrSettingsRegistry::Kind::Int:
        case HrSettingsRegistry::Kind::Double:
            lua_pushnumber(L, atof(text.c_str()));
            break;
        default:
            lua_pushstring(L, text.c_str());
            break;
    }
}

int L_settings_get(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *key = luaL_checkstring(L, 1);
    RecordingController *rec = uv->engine->recording_controller();
    if (rec) {
        if (const auto *def = HrSettingsRegistry::Find(key)) {
            PushSettingValue(L, def->kind, def->get(rec->state()));
            return 1;
        }
    }
    // Unknown key: same "just false" fallback the old bool-only version
    // gave a plugin that mistyped a setting name, rather than raising a
    // Lua error and potentially crashing a plugin's whole script over it.
    lua_pushboolean(L, false);
    return 1;
}

int L_settings_set(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    std::string val = LuaValueToSettingString(L, 2);

    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    bool ok = false;
    if (rec) {
        if (const auto *def = HrSettingsRegistry::Find(key)) {
            if (def->set(rec->state(), val)) {
                std::wstring target = HrcConfig::ResolveSettingsPath(rec->state());
                HrcConfig::Save(rec->state(), target);
                if (target != HrcConfig::kDefaultSettingsPath)
                    HrcConfig::Save(rec->state(), HrcConfig::kDefaultSettingsPath);
                ok = true;
            }
        }
    }
    lua_pushboolean(L, ok);
    return 1;
}

int L_get_colors(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const ThemeColors *c = uv->engine->colors();
    lua_newtable(L);
    auto setField = [&](const char *name, COLORREF v) {
        lua_pushstring(L, ColorRefToHex(v).c_str());
        lua_setfield(L, -2, name);
    };
    if (c) {
        setField("bg", c->bg); setField("fg", c->fg); setField("accent", c->accent);
        setField("success", c->success); setField("warning", c->warning); setField("error", c->error);
        setField("surface", c->surface); setField("text", c->text); setField("text_secondary", c->text_secondary);
    }
    return 1;
}

// homrec.plugin_info() -- returns {id=, name=, version=, author=} for the calling plugin
// itself, i.e.
int L_plugin_info(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const PluginManifest *m = uv->engine->GetManifest(uv->plugin_id);
    lua_newtable(L);
    auto setField = [&](const char *name, const std::string &v) {
        lua_pushstring(L, v.c_str());
        lua_setfield(L, -2, name);
    };
    if (m) {
        setField("id", m->id); setField("name", m->name);
        setField("version", m->version); setField("author", m->author);
    }
    return 1;
}

int L_get_ffmpeg(lua_State *L) {
    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    if (rec && !rec->resolved_ffmpeg_path().empty()) {
        int len = WideCharToMultiByte(CP_UTF8, 0, rec->resolved_ffmpeg_path().c_str(), -1, nullptr, 0, nullptr, nullptr);
        std::string s(len, '\0');
        WideCharToMultiByte(CP_UTF8, 0, rec->resolved_ffmpeg_path().c_str(), -1, s.data(), len, nullptr, nullptr);
        lua_pushstring(L, s.c_str());
    } else {
        lua_pushnil(L);
    }
    return 1;
}

int L_emit(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *event = luaL_checkstring(L, 1);
    const char *arg = luaL_optstring(L, 2, "");
    uv->engine->EmitCustomEvent(uv->plugin_id, event, arg);
    return 0;
}

// --- homrec.http_get(url) / homrec.http_post(url, body, content_type?) ----
// Lua's stdlib has no networking; these back onto WinINet (already linked
// for the update checker) since you asked for full network access.
int L_http_get(lua_State *L) {
    auto *uv = GetUpvalues(L);
    if (!HasPermission(uv, Perm::Network)) {
        lua_pushnil(L);
        lua_pushstring(L, "network access disabled for this plugin (see permissions in plugin.json)");
        return 2;
    }
    const char *url = luaL_checkstring(L, 1);
    HINTERNET hInet = InternetOpenA("HomRecPlugin/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hInet) { lua_pushnil(L); lua_pushstring(L, "InternetOpen failed"); return 2; }
    HINTERNET hUrl = InternetOpenUrlA(hInet, url, nullptr, 0, INTERNET_FLAG_RELOAD, 0);
    if (!hUrl) { InternetCloseHandle(hInet); lua_pushnil(L); lua_pushstring(L, "InternetOpenUrl failed"); return 2; }

    std::string body;
    char buf[4096];
    DWORD read = 0;
    while (InternetReadFile(hUrl, buf, sizeof(buf), &read) && read > 0) {
        body.append(buf, read);
    }
    InternetCloseHandle(hUrl);
    InternetCloseHandle(hInet);
    lua_pushstring(L, body.c_str());
    return 1;
}

int L_http_post(lua_State *L) {
    auto *uv = GetUpvalues(L);
    if (!HasPermission(uv, Perm::Network)) {
        lua_pushnil(L);
        lua_pushstring(L, "network access disabled for this plugin (see permissions in plugin.json)");
        return 2;
    }
    const char *url = luaL_checkstring(L, 1);
    const char *body_in = luaL_checkstring(L, 2);
    const char *content_type = luaL_optstring(L, 3, "application/x-www-form-urlencoded");

    URL_COMPONENTSA uc = {};
    char host[256] = {}, path[1024] = {};
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host; uc.dwHostNameLength = sizeof(host);
    uc.lpszUrlPath = path; uc.dwUrlPathLength = sizeof(path);
    if (!InternetCrackUrlA(url, 0, 0, &uc)) {
        lua_pushnil(L); lua_pushstring(L, "invalid URL"); return 2;
    }

    HINTERNET hInet = InternetOpenA("HomRecPlugin/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hInet) { lua_pushnil(L); lua_pushstring(L, "InternetOpen failed"); return 2; }
    HINTERNET hConn = InternetConnectA(hInet, host, uc.nPort, nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConn) { InternetCloseHandle(hInet); lua_pushnil(L); lua_pushstring(L, "InternetConnect failed"); return 2; }
    bool https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    DWORD flags = https ? (INTERNET_FLAG_SECURE | INTERNET_FLAG_RELOAD) : INTERNET_FLAG_RELOAD;
    HINTERNET hReq = HttpOpenRequestA(hConn, "POST", path, nullptr, nullptr, nullptr, flags, 0);
    if (!hReq) {
        InternetCloseHandle(hConn); InternetCloseHandle(hInet);
        lua_pushnil(L); lua_pushstring(L, "HttpOpenRequest failed"); return 2;
    }

    std::string headers = std::string("Content-Type: ") + content_type + "\r\n";
    BOOL ok = HttpSendRequestA(hReq, headers.c_str(), (DWORD)headers.size(),
                               (LPVOID)body_in, (DWORD)strlen(body_in));

    std::string response;
    if (ok) {
        char buf[4096];
        DWORD read = 0;
        while (InternetReadFile(hReq, buf, sizeof(buf), &read) && read > 0) response.append(buf, read);
    }
    InternetCloseHandle(hReq);
    InternetCloseHandle(hConn);
    InternetCloseHandle(hInet);

    if (!ok) { lua_pushnil(L); lua_pushstring(L, "HttpSendRequest failed"); return 2; }
    lua_pushstring(L, response.c_str());
    return 1;
}

std::string JoinPluginPath(const std::string &plugin_dir, const std::string &rel) {
    if (!rel.empty() && (rel[0] == '\\' || rel[0] == '/' || (rel.size() > 1 && rel[1] == ':'))) {
        return rel; // already absolute
    }
    if (plugin_dir.empty()) return rel;
    char last = plugin_dir.back();
    return (last == '\\' || last == '/') ? (plugin_dir + rel) : (plugin_dir + "\\" + rel);
}

int L_register_input_overlay(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *category = luaL_checkstring(L, 1);
    const char *label = luaL_checkstring(L, 2);
    const char *json_rel = luaL_checkstring(L, 3);
    const char *png_rel = luaL_checkstring(L, 4);
    HrInputOverlayRegistry::Add(HrInputOverlaySource{
        category, label,
        JoinPluginPath(uv->plugin_dir, json_rel),
        JoinPluginPath(uv->plugin_dir, png_rel),
    });
    return 0;
}

int L_register_command(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *name = luaL_checkstring(L, 1);
    const char *description = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    uv->engine->RegisterCommand(uv->plugin_id, name, description, ref);
    return 0;
}

int L_register_setting(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *name = luaL_checkstring(L, 1);
    const char *description = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);
    luaL_checktype(L, 4, LUA_TFUNCTION);
    lua_pushvalue(L, 3);
    int get_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 4);
    int set_ref = luaL_ref(L, LUA_REGISTRYINDEX);
    uv->engine->RegisterSetting(uv->plugin_id, name, description, get_ref, set_ref);
    return 0;
}

int L_print(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *text = luaL_checkstring(L, 1);
    if (uv->engine->print_sink) uv->engine->print_sink->push_back(text);
    HrPluginLog::Info(uv->plugin_id, text);
    return 0;
}

int L_log(lua_State *L) {
    auto *uv = GetUpvalues(L);
    const char *text = luaL_checkstring(L, 1);
    const char *level = lua_isstring(L, 2) ? lua_tostring(L, 2) : "INFO";
    HrPluginLog::Write(uv->plugin_id, level, text);
    return 0;
}

int L_log_to(lua_State *L) {
    auto *uv = GetUpvalues(L);
    if (!HasPermission(uv, Perm::Filesystem)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const char *filename = luaL_checkstring(L, 1);
    const char *text = luaL_checkstring(L, 2);
    std::wstring safe_name = HrLogPaths::SanitizeLogFilename(Utf8ToWide(filename));

    std::lock_guard<std::mutex> lock(CustomLogMutex());
    std::wstring full_path = HrLogPaths::LogFilePath(safe_name);
    HrLogPaths::CapFileSize(full_path, 5 * 1024 * 1024);
    std::ofstream f(full_path.c_str(), std::ios::app | std::ios::binary);
    if (!f) { lua_pushboolean(L, 0); return 1; }

    time_t t = time(nullptr);
    tm lt{};
    localtime_s(&lt, &t);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &lt);
    f << "[" << ts << "] [" << uv->plugin_id << "] " << text << "\n";

    lua_pushboolean(L, 1);
    return 1;
}

namespace {
int NextPluginOverlayId() {
    static std::atomic<int> counter{0};
    return counter.fetch_add(1);
}
} // namespace

int L_add_overlay(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    if (!rec) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "no active recording session");
        return 2;
    }

    lua_getfield(L, 1, "type");
    std::string type = lua_isstring(L, -1) ? lua_tostring(L, -1) : "";
    lua_pop(L, 1);
    static const char *kValidTypes[] = {"text", "image", "gif", "webcam"};
    bool valid_type = false;
    for (const char *t : kValidTypes) if (type == t) { valid_type = true; break; }
    if (!valid_type) {
        lua_pushboolean(L, 0);
        lua_pushstring(L, "type must be one of \"text\"/\"image\"/\"gif\"/\"webcam\"");
        return 2;
    }

    auto getInt = [&](const char *name, int def) {
        lua_getfield(L, 1, name);
        int v = lua_isnumber(L, -1) ? (int)lua_tonumber(L, -1) : def;
        lua_pop(L, 1);
        return v;
    };
    auto getStr = [&](const char *name, const char *def) {
        lua_getfield(L, 1, name);
        std::string v = lua_isstring(L, -1) ? lua_tostring(L, -1) : def;
        lua_pop(L, 1);
        return v;
    };
    auto getBool = [&](const char *name, bool def) {
        lua_getfield(L, 1, name);
        bool v = lua_isboolean(L, -1) ? (lua_toboolean(L, -1) != 0) : def;
        lua_pop(L, 1);
        return v;
    };

    OverlayDef ov;
    ov.id = "plugin_ov_" + std::to_string(NextPluginOverlayId());
    ov.type = type;
    ov.x = getInt("x", 40);
    ov.y = getInt("y", 40);
    ov.w = getInt("w", type == "text" ? 200 : 200);
    ov.h = getInt("h", type == "text" ? 60 : 150);
    ov.text = getStr("text", "");
    ov.text_color = getStr("text_color", "#FFFFFF");
    ov.font_family = getStr("font_family", "Segoe UI");
    ov.opacity = getInt("opacity", 100);
    ov.image_path = getStr("image_path", "");
    ov.visible = getBool("visible", true);
    if (type == "webcam") {
        ov.webcam_index = getInt("webcam_index", 0);
        ov.webcam_name = getStr("webcam_name", "");
    }

    rec->state().overlays.insert(rec->state().overlays.begin(), ov);   // top row = in front
    // Same lifecycle hook a hand-added overlay fires (see overlays_dock_panel.h's
    // on_overlay_added, wired in main_frame.cpp) - a plugin-added overlay never goes through
    // that panel, so it's fired directly here instead.
    uv->engine->EmitHook("on_overlay_added");
    lua_pushstring(L, ov.id.c_str());
    return 1;
}

// homrec.remove_overlay(id) -> bool. Works on any overlay by id,
// including ones the user added by hand through the panel, not just
// ones a plugin itself created.
int L_remove_overlay(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    if (!rec) { lua_pushboolean(L, 0); return 1; }
    auto &overlays = rec->state().overlays;
    auto it = std::find_if(overlays.begin(), overlays.end(),
                            [&](const OverlayDef &o) { return o.id == id; });
    if (it == overlays.end()) { lua_pushboolean(L, 0); return 1; }
    overlays.erase(it);
    uv->engine->EmitHook("on_overlay_removed");
    lua_pushboolean(L, 1);
    return 1;
}

int L_move_overlay(lua_State *L) {
    const char *id = luaL_checkstring(L, 1);
    int x = (int)luaL_checknumber(L, 2);
    int y = (int)luaL_checknumber(L, 3);
    bool has_w = lua_isnumber(L, 4);
    bool has_h = lua_isnumber(L, 5);
    int w = has_w ? (int)lua_tonumber(L, 4) : 0;
    int h = has_h ? (int)lua_tonumber(L, 5) : 0;

    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    if (!rec) { lua_pushboolean(L, 0); return 1; }
    auto &overlays = rec->state().overlays;
    auto it = std::find_if(overlays.begin(), overlays.end(),
                            [&](const OverlayDef &o) { return o.id == id; });
    if (it == overlays.end()) { lua_pushboolean(L, 0); return 1; }
    it->x = x; it->y = y;
    if (has_w) it->w = w;
    if (has_h) it->h = h;
    lua_pushboolean(L, 1);
    return 1;
}

int L_list_overlays(lua_State *L) {
    auto *uv = GetUpvalues(L);
    RecordingController *rec = uv->engine->recording_controller();
    lua_newtable(L);
    if (!rec) return 1;
    int i = 1;
    for (const auto &o : rec->state().overlays) {
        lua_newtable(L);
        lua_pushstring(L, o.id.c_str());   lua_setfield(L, -2, "id");
        lua_pushstring(L, o.type.c_str()); lua_setfield(L, -2, "type");
        lua_pushnumber(L, o.x);            lua_setfield(L, -2, "x");
        lua_pushnumber(L, o.y);            lua_setfield(L, -2, "y");
        lua_pushnumber(L, o.w);            lua_setfield(L, -2, "w");
        lua_pushnumber(L, o.h);            lua_setfield(L, -2, "h");
        lua_pushboolean(L, o.visible);     lua_setfield(L, -2, "visible");
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

} // namespace

namespace LuaApi {

void *Install(lua_State *L, LuaPluginEngine *engine, const std::string &plugin_id, const std::string &plugin_dir) {
    auto *uv = new Upvalues{ engine, plugin_id, plugin_dir };

    lua_newtable(L); // homrec table

    auto registerFn = [&](const char *name, lua_CFunction fn) {
        lua_pushlightuserdata(L, uv);
        lua_pushcclosure(L, fn, 1);
        lua_setfield(L, -2, name);
    };

    registerFn("show_toast", L_show_toast);
    registerFn("show_list_window", L_show_list_window);
    registerFn("app_version", L_app_version);
    registerFn("store_set", L_store_set);
    registerFn("store_get", L_store_get);
    registerFn("settings_get", L_settings_get);
    registerFn("settings_set", L_settings_set);
    registerFn("get_colors", L_get_colors);
    registerFn("get_ffmpeg", L_get_ffmpeg);
    registerFn("plugin_info", L_plugin_info);
    registerFn("emit", L_emit);
    registerFn("http_get", L_http_get);
    registerFn("http_post", L_http_post);
    registerFn("register_input_overlay", L_register_input_overlay);
    registerFn("register_command", L_register_command);
    registerFn("register_setting", L_register_setting);
    registerFn("add_overlay", L_add_overlay);
    registerFn("remove_overlay", L_remove_overlay);
    registerFn("move_overlay", L_move_overlay);
    registerFn("list_overlays", L_list_overlays);
    registerFn("print", L_print);
    registerFn("log", L_log);
    registerFn("log_to", L_log_to);

    lua_setglobal(L, "homrec");
    return uv;
}

void Uninstall(void *handle) {
    delete static_cast<Upvalues *>(handle);
}

} // namespace LuaApi
