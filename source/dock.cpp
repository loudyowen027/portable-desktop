// Portable Desktop - desktop mode: a glass dock in place of the Windows taskbar.
// Only documented window functions are used: nothing is loaded into other programs and no keys are watched.
#include "dock.h"
#include "tasks.h"
#include "files.h"
#include "desk.h"
#include "glass.h"
#include "live.h"
#include "panel.h"
#include "tray.h"
#include "island.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <propsys.h>
#include <dwmapi.h>
#include <appmodel.h>
#include <math.h>
#include <algorithm>
using std::min; using std::max;
#undef small  // a name that the Windows headers take

#define WM_DOCK_TRAY (WM_APP + 40)
enum { TD_ANIM = 1, TD_TICK, TD_SCAN, TD_WATCH, TD_TRAY, TD_BAR };
static const float GAP = 10, PADX = 12, MAG = 1.42f, UTIL = 28, TRAY = 24;  // TRAY: the room of a tray icon, which is 16 large as in Windows

struct App {
    wstr file, exe, aumid, name;   // file = what is started
    bool pinned = false, args = false, flash = false;
    std::vector<HWND> win;
    int id = 0;
    Surf small, big;               // icon at rest and at its largest
    ULONGLONG hop = 0;             // when it began to bounce
    float x = 0, w = 0, k = 1, mid = 0;  // place on screen, scale, centre at rest
};
struct Win { HWND h; DWORD pid; wstr file, exe, aumid, name; };

static HWND g_dock, g_main;
static HMONITOR g_mon, g_home;    // the screen the dock is on now; the one of the desktop itself
static RECT g_mr;                  // the monitor
static int g_size = 42, g_sized, g_nextId = 1;  // g_sized = the size that the icons and the room for apps were made for
static bool g_magnify = true, g_taken, g_raised, g_hidden;
static uint32_t g_screens;         // the other screens that belong to the desktop, see screenBit()
static int g_wasAuto = -1;         // the taskbar hid by itself before we came
static wstr g_dir;
static std::vector<App> g_apps;
static std::vector<Win> g_wins;    // what is known about each window
static HWND g_front;               // the app window in front
static HWND g_full;                // the app that fills our whole screen
static HWND g_real;                // the taskbar of Windows
static std::vector<HWND> g_hid;    // the taskbars that are away because of us
static std::vector<TrayItem> g_tray;  // tray icons that are always in view
static UINT g_shellMsg, g_taskbarMsg;
static HWINEVENTHOOK g_hookFront, g_hookShow;
static HBITMAP g_bmp; static HDC g_dc; static Surf g_s;  // the dock picture; g_s.p belongs to g_bmp
static Surf g_back;                // blurred background behind the dock
static bool g_over;                // the dock floats on top of an app, which shines through it
static bool g_barTo;     // the dock is a sheet of glass from side to side, and what stands on it shines through
static float g_bar;                // how far it has become that sheet 0..1
static Surf g_seen, g_sheet;       // the lower part of the app as it was last seen; the sheet made of it
static bool g_wide = true;         // pinned: a sheet of glass from side to side; false = it keeps floating
static bool g_autoHide = true;     // slides away as soon as an app needs its place
static bool g_want = true, g_held; // it should be visible; the mouse keeps it there
static Live* g_live; static RECT g_liveAt; static bool g_through; static ULONGLONG g_liveNo;  // moving glass under the dock, always but for the full bar; g_liveNo = when this PC could not do it
static bool g_snap, g_redraw;      // the background is a picture of the apps behind it; something besides its position changed
static float g_shown = 1;          // how far it has slid in 0..1
static int g_menus;                // menus of the dock that are open
static ULONGLONG g_away;           // when the mouse left
static float g_amp, g_mouse = -1;  // how far the icons have grown 0..1; mouse in the dock
static int g_hot = -1, g_down = -1, g_drag = -1;
static Glide g_glow;        // the drop of glass under the mouse, on the right part of the dock
static float g_downX, g_downY;
static int g_trayDrag;             // the id of the tray icon that is being dragged
static bool g_trayOut, g_lure;     // let go now it leaves the dock; one from the panel is above the dock
static bool dragging() { return g_drag >= 0 || g_trayDrag; }
static ULONGLONG g_last;
static wstr g_time, g_date;
static int g_unread, g_rev;           // g_rev counts new pictures of icons
static int g_still; static UINT g_pace; static ULONGLONG g_saw;  // how the sheet of glass follows the app, see barFollow()

// Things in the dock besides apps, as positions: 0 = start, then the apps, then these, then the tray icons (which stand beside U_TRAY).
enum { U_TRAY, U_QUICK, U_CLOCK, U_COUNT };
static const wchar_t* const UNAME[] = { L"More Tray Icons", L"Control Center", L"Calendar and Notifications" };
static float g_ux[U_COUNT + 1], g_x0, g_x1, g_rest0, g_rest1, g_startX, g_startW, g_startK = 1, g_startMid, g_splitX, g_clockW, g_trayX;
static bool g_setup;                  // the settings are open
static bool g_winKey = true;

bool dockOn() { return g_dock != 0; }
HWND dockRaised() { return g_raised ? g_dock : 0; }
static float tight() { return g_autoHide || !g_wide ? 1 : max(.7f, min(1.f, g_size / 42.f)); }  // a small bar takes no more room than it needs
static float padT() { return 8 * tight(); }
static float padB() { return 12 * tight(); }
static float air() { return 6 * tight(); }  // above and below the dock
static float barH() { return g_size + padT() + padB(); }
float dockRoom() { return g_dock ? barH() + 2 * air() : 0; }
static float winH() { return barH() + 2 * air() + g_size * (MAG - 1) + 44; }

static bool peekOpen();            // the previews of the windows of an app
static void peekClose();
static void peekWatch(POINT);

static wstr cls(HWND h) { wchar_t b[128] = L""; GetClassNameW(h, b, 128); return b; }
static bool same(const wstr& a, const wstr& b) { return !_wcsicmp(a.c_str(), b.c_str()); }

// ================================================================ the Windows taskbar
static wstr stateFile(const wstr& dir) { return dir + L"\\taskbar.state"; }
template <class F> static void eachTaskbar(F f) {
    if (HWND t = trayReal()) f(t);
    for (HWND t = 0; (t = FindWindowExW(0, t, L"Shell_SecondaryTrayWnd", 0)) != 0;) f(t);
}
static HMONITOR screenOf(HWND h) { return MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST); }
uint32_t screenBit(HMONITOR m) {  // \\.\DISPLAY2 = 2: Windows keeps these numbers, the handles change
    MONITORINFOEXW mi;
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, &mi)) return 0;
    int n = 0;
    for (const wchar_t* c = mi.szDevice; *c; c++) n = *c >= '0' && *c <= '9' ? n * 10 + *c - '0' : 0;
    return n > 0 ? 1u << min(n - 1, 15) : 0;
}
static bool ours(HMONITOR m) { return m == g_home || (g_screens & screenBit(m)); }
static bool here(HWND h) { return ours(screenOf(h)); }
static UINT_PTR barState(DWORD msg, LPARAM l = 0) {
    APPBARDATA d = { sizeof d };
    d.hWnd = trayReal(); d.lParam = l;
    auto f = SYS("shell32.dll", SHAppBarMessage);
    return f ? f(msg, &d) : 0;
}
static void refit(HMONITOR m) {  // Windows leaves the apps that are maximized already as they were
    MONITORINFO mi = { sizeof mi };
    if (!GetMonitorInfoW(m, &mi)) return;
    static MONITORINFO now;
    static HMONITOR on;
    now = mi; on = m;
    EnumWindows([](HWND h, LPARAM) -> BOOL {
        RECT r;
        if (!IsWindowVisible(h) || !IsZoomed(h) || IsIconic(h) || h == g_main || screenOf(h) != on || !(GetWindowLongPtrW(h, GWL_STYLE) & WS_THICKFRAME) || !GetWindowRect(h, &r)) return TRUE;
        const int f = max(0, min(20, (int)(now.rcWork.left - r.left)));  // its frame lies outside
        const RECT to = { now.rcWork.left - f, now.rcWork.top - f, now.rcWork.right + f, now.rcWork.bottom + f };
        if (!EqualRect(&r, &to)) SetWindowPos(h, 0, to.left, to.top, to.right - to.left, to.bottom - to.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
        return TRUE;
    }, 0);
}
// The room for maximized apps is set for one screen at a time, so the other screens keep theirs.
static void setRoom(HMONITOR m, bool ours, bool bar) {
    MONITORINFO mi = { sizeof mi };
    if (!GetMonitorInfoW(m, &mi)) return;
    const RECT& a = mi.rcMonitor;
    RECT w = mi.rcWork, b = {};
    HWND t = 0;
    eachTaskbar([&](HWND h) { if (!t && screenOf(h) == m) t = h; });
    w.bottom = a.bottom;
    if (t && GetWindowRect(t, &b)) {
        const bool wide = b.right - b.left >= b.bottom - b.top, late = wide ? b.top + b.bottom > a.top + a.bottom : b.left + b.right > a.left + a.right;
        bar &= !ours;
        if (wide && late) w.bottom = bar ? max(a.bottom - (b.bottom - b.top), a.top + 1) : a.bottom;  // it may still be on its way back up
        else if (wide) w.top = bar ? a.top + (b.bottom - b.top) : a.top;
        else if (late) w.right = bar ? a.right - (b.right - b.left) : a.right;
        else w.left = bar ? a.left + (b.right - b.left) : a.left;
    }
    if (ours && !g_autoHide) w.bottom = a.bottom - (LONG)ceilf(dockRoom() * S);
    if (EqualRect(&w, &mi.rcWork) || w.right - w.left < 200 || w.bottom - w.top < 200) return;
    if (!SystemParametersInfoW(SPI_SETWORKAREA, 0, &w, 0)) return;
    DWORD shell = 0;
    if (HWND r = trayReal()) GetWindowThreadProcessId(r, &shell);
    EnumWindows([](HWND h, LPARAM shell) -> BOOL {  // everyone but Explorer, which would answer by putting its own room back
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != (DWORD)shell) SendNotifyMessageW(h, WM_SETTINGCHANGE, SPI_SETWORKAREA, 0);
        return TRUE;
    }, shell);
    refit(m);
}
// Explorer works out the halves and quarters of snapped windows from the room it knows of, and refuses to snap at all when the
// real room is smaller. So the dock also asks it for its room, the way any bar on the edge of a screen does.
struct Claim { HMONITOR mon; HWND wnd; RECT at; };
static std::vector<Claim> g_claims;
static int g_settle;                   // Explorer answers later: that many more times the maximized apps are looked after
// Windows hands these messages to the first Shell_TrayWnd, and that is our own (tray.cpp). Sent by the process that owns it, the
// rectangle never reaches Explorer; sent by any other process it does. So the guard says them for us.
struct Say { DWORD msg; HWND wnd; RECT at; };
static UINT_PTR claimSend(const Say& s, LONG& bottom) {
    APPBARDATA d = { sizeof d };
    d.hWnd = s.wnd; d.uEdge = ABE_BOTTOM; d.rc = s.at; d.uCallbackMessage = WM_APP + 99;
    auto f = SYS("shell32.dll", SHAppBarMessage);
    const UINT_PTR ok = f ? f(s.msg, &d) : 0;
    bottom = d.rc.bottom;
    return ok;
}
static LRESULT CALLBACK guardProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    const COPYDATASTRUCT* c = (const COPYDATASTRUCT*)l;
    if (m != WM_COPYDATA) return DefWindowProcW(h, m, w, l);
    if (!c || c->dwData != 7 || c->cbData != sizeof(Say) || !c->lpData) return 0;
    Say s;
    memcpy(&s, c->lpData, sizeof s);
    LONG bottom = 0;
    return claimSend(s, bottom) ? MAKELRESULT(1, (WORD)(s.at.bottom - bottom)) : 0;  // how far it was pushed up
}
static bool claimSay(DWORD msg, HWND w, RECT& r) {
    const Say s = { msg, w, r };
    COPYDATASTRUCT c = { 7, sizeof s, (void*)&s };
    DWORD_PTR got = 0;
    HWND g = FindWindowExW(HWND_MESSAGE, 0, APP_ID L"Guard", std::to_wstring(GetCurrentProcessId()).c_str());
    if (!g || !SendMessageTimeoutW(g, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 2000, &got) || !got) return false;
    r.bottom -= (short)HIWORD(got);
    return true;
}
static void unclaim(size_t i) {
    RECT r = {};
    claimSay(ABM_REMOVE, g_claims[i].wnd, r);
    DestroyWindow(g_claims[i].wnd);
    g_claims.erase(g_claims.begin() + i);
    g_settle = 3;
}
static void unclaimAll() { while (!g_claims.empty()) unclaim(g_claims.size() - 1); }
static void claim() {
    if (g_wasAuto < 0) return;
    bool all = true;                   // no taskbar is left in use
    eachTaskbar([&](HWND t) { all &= here(t); });
    const bool hide = all || g_wasAuto > 0;  // a taskbar that hides by itself takes no room; the setting counts for every screen
    if (((barState(ABM_GETSTATE) & ABS_AUTOHIDE) != 0) != hide) { barState(ABM_SETSTATE, hide ? ABS_AUTOHIDE : ABS_ALWAYSONTOP); g_settle = 3; return; }  // the taskbar needs a moment to make way: the rest with the next tick
    static std::vector<std::pair<HMONITOR, RECT>> want;
    want.clear();
    EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT* r, LPARAM hide) -> BOOL {
        int h = ours(m) && !g_autoHide ? (int)ceilf(dockRoom() * S) : 0;
        if (h && !hide) eachTaskbar([&](HWND t) { RECT b; if (screenOf(t) == m && GetWindowRect(t, &b) && b.right - b.left >= b.bottom - b.top && b.top + b.bottom > r->top + r->bottom) h -= b.bottom - b.top; });  // Explorer puts us on top of it
        if (h > 0) want.push_back({ m, { r->left, r->bottom - h, r->right, r->bottom } });
        return TRUE;
    }, hide);
    for (size_t i = g_claims.size(); i--;) if (std::none_of(want.begin(), want.end(), [&](auto& w) { return w.first == g_claims[i].mon; })) unclaim(i);
    for (auto& w : want) {
        auto c = std::find_if(g_claims.begin(), g_claims.end(), [&](const Claim& c) { return c.mon == w.first; });
        if (c == g_claims.end()) {
            HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"Static", L"", WS_POPUP, w.second.left, w.second.top, 1, 1, 0, 0, GetModuleHandleW(0), 0);  // never shown
            RECT none = {};
            if (!h) continue;
            if (!claimSay(ABM_NEW, h, none)) { DestroyWindow(h); continue; }
            g_claims.push_back({ w.first, h, {} });
            c = g_claims.end() - 1;
        }
        RECT r = w.second;
        const int h = r.bottom - r.top;
        if (!claimSay(ABM_QUERYPOS, c->wnd, r)) continue;  // the next tick tries again
        r.top = r.bottom - h;
        if (!EqualRect(&r, &c->at)) { RECT to = r; if (claimSay(ABM_SETPOS, c->wnd, to)) c->at = r; g_settle = 3; }
    }
}
static void reserve() {
    if (!g_taken) return;
    claim();
    if (g_settle > 0) { g_settle--; EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM) -> BOOL { if (ours(m)) refit(m); return TRUE; }, 0); }
    EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM) -> BOOL {
        static std::vector<HMONITOR> had;  // a screen without a taskbar of its own gets its room back here
        auto was = std::find(had.begin(), had.end(), m);
        if (ours(m)) { if (was == had.end()) had.push_back(m); setRoom(m, true, false); }
        else if (was != had.end()) { had.erase(was); setRoom(m, false, g_wasAuto <= 0); }
        return TRUE;
    }, 0);
}
static bool covers(HMONITOR m) { return !g_home || ours(m); }  // the guard does not know which screen it was
static void giveBack(int wasAuto) {
    unclaimAll();
    barState(ABM_SETSTATE, wasAuto > 0 ? ABS_AUTOHIDE : ABS_ALWAYSONTOP);  // Windows measures the room anew
    EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM bar) -> BOOL { setRoom(m, false, bar != 0); if (covers(m)) refit(m); return TRUE; }, wasAuto <= 0);
    eachTaskbar([](HWND t) { ShowWindowAsync(t, SW_SHOWNA); });
}
static void repair(const wstr& dir, DWORD of = 0) {  // left behind by a run that ended badly
    std::string s = readFile(stateFile(dir));
    if (s.empty() || (of && strtoul(s.c_str() + 1, 0, 10) != of)) return;
    giveBack(s[0] == '1');
    DeleteFileW(stateFile(dir).c_str());
}
static void hideTaskbar() {
    if (!g_taken) {
        if (!trayReal()) return;  // Windows is still starting: the next tick tries again
        if (g_wasAuto < 0) {
            g_wasAuto = (barState(ABM_GETSTATE) & ABS_AUTOHIDE) != 0;
            CreateDirectoryW(g_dir.c_str(), 0);
            if (!writeFile(stateFile(g_dir), (g_wasAuto ? "1 " : "0 ") + std::to_string(GetCurrentProcessId()))) return;  // without it nobody could undo this later
        }
        g_taken = true;
    }
    eachTaskbar([](HWND t) {
        auto was = std::find(g_hid.begin(), g_hid.end(), t);
        if (here(t)) { if (was == g_hid.end()) g_hid.push_back(t); if (IsWindowVisible(t)) ShowWindowAsync(t, SW_HIDE); }
        else if (was != g_hid.end()) { g_hid.erase(was); setRoom(screenOf(t), false, g_wasAuto <= 0); ShowWindowAsync(t, SW_SHOWNA); }  // that screen is no longer ours
    });
    reserve();
}
void dockEmergency() { if (g_wasAuto >= 0) { giveBack(g_wasAuto); g_wasAuto = -1; DeleteFileW(stateFile(g_dir).c_str()); } }

int dockGuard(DWORD pid, const wstr& dir) {
    WNDCLASSW c = {};
    c.lpfnWndProc = guardProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Guard";
    RegisterClassW(&c);
    HWND w = CreateWindowExW(0, c.lpszClassName, std::to_wstring(pid).c_str(), 0, 0, 0, 0, 0, HWND_MESSAGE, 0, c.hInstance, 0);
    if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        while (MsgWaitForMultipleObjects(1, &p, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) { MSG m; while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) DispatchMessageW(&m); }
        CloseHandle(p);
    }
    if (w) DestroyWindow(w);
    repair(dir, pid);
    return 0;
}
static void startGuard() {
    static bool done;
    if (done) return;
    done = true;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(0, exe, MAX_PATH);
    wstr c = L"\"" + wstr(exe) + L"\" --guard " + std::to_wstring(GetCurrentProcessId());
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe, &c[0], 0, 0, FALSE, 0, 0, 0, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

// ================================================================ what is known about apps
static const PROPERTYKEY KEY_AUMID = { { 0x9F4C2855, 0x9F79, 0x4B39, { 0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3 } }, 5 };
static const GUID IID_Store = { 0x886d8eeb, 0x8cf2, 0x4446, { 0x8d, 0x02, 0xcd, 0xba, 0x1d, 0xbd, 0xcf, 0x99 } };
static const GUID IID_Item = { 0x43826d1e, 0xe718, 0x42ee, { 0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe } };

static wstr aumidOf(IPropertyStore* st) {
    PROPVARIANT v = {};
    wstr o;
    if (SUCCEEDED(st->GetValue(KEY_AUMID, &v)) && v.vt == VT_LPWSTR && v.pwszVal) o = v.pwszVal;
    SYS("ole32.dll", PropVariantClear)(&v);
    return o;
}
static wstr storeName(const wstr& file) {  // name of something in the list of installed apps, empty when it is not there
    auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
    IShellItem* i = 0;
    wstr o;
    if (!parse || FAILED(parse(file.c_str(), 0, IID_Item, (void**)&i)) || !i) return o;
    LPWSTR n = 0;
    if (SUCCEEDED(i->GetDisplayName(SIGDN_NORMALDISPLAY, &n)) && n) { o = n; SYS("ole32.dll", CoTaskMemFree)(n); }
    i->Release();
    return o;
}
static wstr explorerExe() { wchar_t w[MAX_PATH] = L""; GetWindowsDirectoryW(w, MAX_PATH); return wstr(w) + L"\\explorer.exe"; }
static wstr exeName(const wstr& exe) {  // "Mozilla Firefox" rather than "firefox"
    if (same(exe, explorerExe())) return L"File Explorer";
    auto size = SYS("version.dll", GetFileVersionInfoSizeW); auto get = SYS("version.dll", GetFileVersionInfoW); auto ask = SYS("version.dll", VerQueryValueW);
    DWORD z, n = size ? size(exe.c_str(), &z) : 0;
    if (n && get && ask) {
        std::vector<char> b(n);
        struct { WORD lang, page; }* t = 0;
        UINT k = 0;
        if (get(exe.c_str(), 0, n, b.data()) && ask(b.data(), L"\\VarFileInfo\\Translation", (void**)&t, &k) && k >= 4) {
            wchar_t q[64], *v = 0;
            wsprintfW(q, L"\\StringFileInfo\\%04x%04x\\FileDescription", t->lang, t->page);
            if (ask(b.data(), q, (void**)&v, &k) && v && *v && lstrlenW(v) < 60) return v;
        }
    }
    return deskName(exe);
}

static void readLink(const wstr& lnk, App& a) {
    IShellLinkW* l = 0;
    IPersistFile* f = 0;
    if (FAILED(SYS("ole32.dll", CoCreateInstance)(CLSID_ShellLink, 0, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&l)) || !l) return;
    if (SUCCEEDED(l->QueryInterface(IID_IPersistFile, (void**)&f)) && f) {
        if (SUCCEEDED(f->Load(lnk.c_str(), STGM_READ))) {
            wchar_t b[1024] = L"";
            if (l->GetPath(b, 1024, 0, 0) == S_OK) a.exe = b;
            b[0] = 0;
            if (SUCCEEDED(l->GetArguments(b, 1024))) a.args = b[0] != 0;
            IPropertyStore* st = 0;
            if (SUCCEEDED(l->QueryInterface(IID_Store, (void**)&st)) && st) { a.aumid = aumidOf(st); st->Release(); }
        }
        f->Release();
    }
    l->Release();
}

static bool appWindow(HWND h) {  // the windows a taskbar would show
    if (!IsWindowVisible(h) || h == g_main || h == g_dock) return false;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (!(ex & WS_EX_APPWINDOW) && ((ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || GetWindow(h, GW_OWNER))) return false;
    if (!GetWindowTextLengthW(h)) return false;
    DWORD hid = 0;
    auto dwm = SYS("dwmapi.dll", DwmGetWindowAttribute);
    if (dwm && SUCCEEDED(dwm(h, DWMWA_CLOAKED, &hid, sizeof hid)) && hid) return false;  // on another virtual desktop, or a sleeping store app
    wstr c = cls(h);
    return c != L"Progman" && c != L"WorkerW" && c != L"Shell_TrayWnd" && c != L"Shell_SecondaryTrayWnd" && c != L"Windows.UI.Core.CoreWindow";
}

static const Win& known(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    for (auto& w : g_wins) if (w.h == h && w.pid == pid) return w;
    Win w = { h, pid };
    if (auto store = SYS("shell32.dll", SHGetPropertyStoreForWindow)) {
        IPropertyStore* st = 0;
        if (SUCCEEDED(store(h, IID_Store, (void**)&st)) && st) { w.aumid = aumidOf(st); st->Release(); }
    }
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[1024] = L"";
        DWORD n = 1024;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) w.exe = b;
        auto id = SYS("kernel32.dll", GetApplicationUserModelId);
        UINT32 k = 1024;
        if (w.aumid.empty() && id && id(p, &k, b) == ERROR_SUCCESS) w.aumid = b;
        CloseHandle(p);
    }
    if (h == filesWnd()) w.exe = explorerExe();  // the explorer of this app stands with the one of Windows
    if (same(w.exe, explorerExe())) w.aumid.clear();
    if (!w.aumid.empty()) { w.file = L"shell:AppsFolder\\" + w.aumid; w.name = storeName(w.file); }
    if (w.name.empty()) { w.file = w.exe; w.name = w.exe.empty() ? L"App" : exeName(w.exe); }
    g_wins.push_back(w);
    return g_wins.back();
}

static void savePins() {
    std::string o;
    for (auto& a : g_apps) if (a.pinned) o += "pin=" + utf8(a.file) + "\t" + utf8(a.exe) + "\t" + utf8(a.aumid) + "\t" + (a.args ? "1" : "0") + "\t" + utf8(a.name) + "\r\n";
    CreateDirectoryW(g_dir.c_str(), 0);
    writeFile(g_dir + L"\\dock.ini", o.empty() ? "empty\r\n" : o);
}
static bool addPin(const wstr& file, bool copy) {
    App a;
    a.name = deskName(file);
    size_t d = file.rfind(L'.');
    const bool link = d != wstr::npos && same(file.substr(d), L".lnk");
    if (link) readLink(file, a);
    if (link && a.exe.empty() && (same(a.aumid, L"Microsoft.Windows.Explorer") || same(a.name, L"File Explorer"))) { a.aumid.clear(); a.file = a.exe = explorerExe(); copy = false; }
    else a.file = file;
    if (!link && d != wstr::npos && same(file.substr(d), L".exe")) { a.exe = file; a.name = exeName(file); }
    for (auto& b : g_apps) if (b.pinned && (same(b.file, a.file) || (!a.args && !b.args && !a.exe.empty() && same(a.exe, b.exe)))) return false;
    if (copy && link) { DeskItem i; if (!deskMake(file, i)) return false; a.file = i.path; }  // the original may be deleted later
    a.pinned = true;
    a.id = g_nextId++;
    size_t at = 0;
    while (at < g_apps.size() && g_apps[at].pinned) at++;
    g_apps.insert(g_apps.begin() + at, a);
    return true;
}
static void loadPins() {
    static bool done;
    if (done) return;
    done = true;
    std::string s = readFile(g_dir + L"\\dock.ini");
    if (s.empty()) {  // first time: begin with what is pinned to the taskbar
        wchar_t d[MAX_PATH] = L"";
        addPin(explorerExe(), false);
        auto folder = SYS("shell32.dll", SHGetFolderPathW);
        if (folder && folder(0, CSIDL_APPDATA, 0, 0, d) == S_OK) {
            const wstr dir = wstr(d) + L"\\Microsoft\\Internet Explorer\\Quick Launch\\User Pinned\\TaskBar\\";
            wchar_t me[MAX_PATH] = L"";
            GetModuleFileNameW(0, me, MAX_PATH);
            WIN32_FIND_DATAW f;
            HANDLE h = FindFirstFileW((dir + L"*.lnk").c_str(), &f);
            if (h != INVALID_HANDLE_VALUE) {
                do { App t; readLink(dir + f.cFileName, t); if (!same(t.exe, me) && !same(deskName(t.exe), L"Portable Desktop")) addPin(dir + f.cFileName, true); } while (FindNextFileW(h, &f));
                FindClose(h);
            }
        }
        savePins();
        return;
    }
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        std::string l = s.substr(p, e - p);
        p = e + 1;
        while (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.compare(0, 4, "pin=")) continue;
        std::vector<wstr> v(1);
        for (wchar_t c : utf16(l.c_str() + 4)) if (c == L'\t') v.push_back(L""); else v.back() += c;
        if (v.size() < 5 || v[0].empty()) continue;
        App a;
        a.file = v[0]; a.exe = v[1]; a.aumid = v[2]; a.args = v[3] == L"1"; a.name = v[4];
        a.pinned = true; a.id = g_nextId++;
        g_apps.push_back(a);
    }
}

static void freeApp(App& a) { a.small.release(); a.big.release(); }

// ================================================================ which apps are open
static void askIcons(App& a) {
    if (a.file.empty()) return;
    deskAskIcon(g_dock, a.id, a.file, (int)roundf(g_size * S));
    if (g_magnify) deskAskIcon(g_dock, a.id, a.file, (int)roundf(g_size * MAG * S));
}
static void draw();
static void animate() { g_redraw = true; if (!g_last) { g_last = GetTickCount64(); SetTimer(g_dock, TD_ANIM, 10, 0); } }

static void scan() {
    std::vector<HWND> now;
    EnumWindows([](HWND h, LPARAM l) -> BOOL { if (appWindow(h)) ((std::vector<HWND>*)l)->push_back(h); return TRUE; }, (LPARAM)&now);
    g_wins.erase(std::remove_if(g_wins.begin(), g_wins.end(), [](const Win& w) { return !IsWindow(w.h); }), g_wins.end());
    bool changed = false;
    std::vector<std::vector<HWND>> old;
    for (auto& a : g_apps) {
        old.push_back(a.win);
        a.win.erase(std::remove_if(a.win.begin(), a.win.end(), [&](HWND h) { return std::find(now.begin(), now.end(), h) == now.end(); }), a.win.end());
    }
    for (size_t n = now.size(); n--;) {
        HWND h = now[n];
        bool have = false;
        for (auto& a : g_apps) have |= std::find(a.win.begin(), a.win.end(), h) != a.win.end();
        if (have) continue;
        const Win& w = known(h);
        App* to = 0;
        if (!w.aumid.empty()) for (auto& a : g_apps) if (!to && same(a.aumid, w.aumid)) to = &a;
        if (!to && !w.exe.empty() && !same(cls(h), L"ApplicationFrameWindow")) for (auto& a : g_apps) if (!to && !a.args && same(a.exe, w.exe)) to = &a;
        if (!to) {
            App a;
            a.file = w.file; a.exe = w.exe; a.aumid = w.aumid; a.name = w.name; a.id = g_nextId++;
            g_apps.push_back(a);
            to = &g_apps.back();
            old.push_back({});
            askIcons(*to);
        }
        to->win.push_back(h);
        to->hop = 0;
    }
    for (size_t i = 0; i < g_apps.size(); i++) changed |= g_apps[i].win != old[i];
    for (size_t i = g_apps.size(); i--;) if (!g_apps[i].pinned && g_apps[i].win.empty()) { freeApp(g_apps[i]); g_apps.erase(g_apps.begin() + i); changed = true; g_down = g_drag = -1; }
    if (changed) draw();
}

// ================================================================ sliding in and out
static void liveDock();
static void liveUnder() {  // right below the dock
    if (g_live && GetWindow(g_dock, GW_HWNDNEXT) != liveWnd(g_live)) SetWindowPos(liveWnd(g_live), g_dock, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}
static void toTop(UINT flags) {  // above the apps, but behind small companions that are always on top, such as a desktop pet standing there
    HWND after = HWND_TOPMOST;
    DWORD me = GetCurrentProcessId(), pid = 0;
    RECT r;
    int n = 0;
    for (HWND w = GetTopWindow(0); w && n < 500 && (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST); w = GetWindow(w, GW_HWNDNEXT), n++) {
        if (!IsWindowVisible(w) || !GetWindowRect(w, &r) || r.right - r.left < 8 || r.bottom - r.top < 8 || r.right - r.left > 200 * S || r.bottom - r.top > 200 * S) continue;
        GetWindowThreadProcessId(w, &pid);
        if (pid != me && r.right > g_mr.left && r.left < g_mr.right && r.bottom > g_mr.bottom - dockRoom() * S && r.top < g_mr.bottom) after = w;
    }
    SetWindowPos(g_dock, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | flags);
    liveUnder();
}
static bool ahead(HWND h) {  // in front of the desktop: what is behind it covers nothing
    int n = 0;
    for (HWND w = g_main; w && n < 2000; w = GetWindow(w, GW_HWNDPREV), n++) if (w == h) return true;
    return false;
}
static void isles(POINT p);
static bool covered() {  // an app reaches into the place of the dock
    RECT d = { g_mr.left + (LONG)(g_rest0 * S), g_mr.bottom - (LONG)(dockRoom() * S), g_mr.left + (LONG)(g_rest1 * S), g_mr.bottom }, r, both;
    auto dwm = SYS("dwmapi.dll", DwmGetWindowAttribute);
    for (auto& a : g_apps) for (HWND h : a.win) {
        if (IsIconic(h) || !IsWindowVisible(h)) continue;
        if (!dwm || FAILED(dwm(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(h, &r);
        if (h == filesWnd()) InflateRect(&r, -(int)(PANE_EDGE * S), -(int)(PANE_EDGE * S));  // its shadow covers nothing
        if (IntersectRect(&both, &d, &r) && ahead(h)) return true;
    }
    return false;
}
static bool g_side;                // it is about the dock of another screen now, see Side
static void gone() {  // it is out of sight
    if (!g_side) peekClose();
    g_shown = 0; g_amp = 0; g_hot = -1; g_mouse = -1; g_snap = false; g_barTo = g_over = false; g_bar = 0;
    KillTimer(g_dock, TD_BAR);
    g_back.release(); g_seen.release(); g_sheet.release();
    liveClose(g_live); g_through = false; g_liveNo = 0;
    ShowWindow(g_dock, SW_HIDE);
}
static bool fills(HWND f, HMONITOR m, const RECT& a);
static bool shine() {  // looks at the app again; false = nothing has changed
    const int room = (int)ceilf(dockRoom() * S), w = g_mr.right - g_mr.left;
    Surf now;
    now.alloc(g_mr.left, g_mr.bottom - 2 * room, w, room);
    if (!glassScreen(now) || (g_sheet.p && g_seen.p && g_seen.w == w && g_seen.h == room && !memcmp(g_seen.p, now.p, (size_t)w * room * 4))) { now.release(); return false; }
    g_seen.release();
    g_seen = now;
    Surf back;                         // as if the app went on below, upside down so that it joins without a seam
    back.alloc(0, 0, w, room);
    if (g_sheet.w != w || g_sheet.h != room) g_sheet.alloc(0, 0, w, room);
    if (!back.p || !g_sheet.p) { back.release(); return false; }
    for (int y = 0; y < room; y++) memcpy(back.p + (size_t)y * w, now.p + (size_t)(room - 1 - y) * w, (size_t)w * 4);
    blurColor(back, (int)(15 * S));  // lines of text melt into soft light
    memset(g_sheet.p, 0, (size_t)w * room * 4);
    glassSheet(g_sheet, back, -40, 0, w / S + 80, room / S + 40, 0, false, .35f);  // only its upper edge is in view
    const int rim = min(room - 1, (int)ceilf(1.35f * S));  // a line across the whole screen has to be quieter than the edge of a small pane
    for (int y = 0; y < rim; y++) for (int x = 0; x < w; x++) {
        uint32_t& a = g_sheet.p[(size_t)y * w + x];
        const uint32_t b = g_sheet.p[(size_t)rim * w + x];
        a = (a & b) + (((a ^ b) & 0xFEFEFEFE) >> 1);  // half way between the two
    }
    back.release();
    return true;
}
// The dock lies over the app, so what is behind it cannot be read. The strip just above it stands in for that, upside down so that both join.
static bool glance() {  // looks at that strip again; false = nothing has changed
    const int room = (int)ceilf(dockRoom() * S), w = g_mr.right - g_mr.left;
    Surf now;
    now.alloc(g_mr.left, g_mr.bottom - 2 * room, w, room);
    if (!glassScreen(now) || (g_seen.p && g_seen.w == w && g_seen.h == room && !memcmp(g_seen.p, now.p, (size_t)w * room * 4))) { now.release(); return false; }
    g_seen.release();
    g_seen = now;
    g_back.release();
    return true;
}
static bool seeThrough() {  // true = it changed
    if (!g_want || g_hidden) return false;
    const bool to = g_autoHide || !g_wide;
    if (to == g_through) return false;
    g_through = to; g_liveNo = 0;
    return true;
}
static void liveCare() {  // several times a second while the dock is in view
    static ULONGLONG asked;
    const ULONGLONG now = GetTickCount64();
    if (!g_live) {                     // it may have been the battery saver or a remote session: that passes
        if (g_through && g_shown > 0 && now - g_liveNo > 4000) { g_liveNo = 0; liveDock(); if (g_live) { toTop(0); draw(); } }
        return;
    }
    if (g_mouse >= 0 || g_last || g_hot >= 0) { livePace(g_live, 16); return; }
    MONITORINFO mi = { sizeof mi };
    HWND f = GetForegroundWindow();
    const HMONITOR m = f ? screenOf(f) : g_mon;
    LASTINPUTINFO in = { sizeof in };
    const bool game = m != g_mon && f != g_main && GetMonitorInfoW(m, &mi) && fills(f, m, mi.rcMonitor);
    livePace(g_live, game ? 66 : GetLastInputInfo(&in) && GetTickCount() - in.dwTime < 3000 ? 16 : 33);  // for its bent edge; the middle needs nobody
}
static void overLook() {
    if (!g_want || g_hidden) return;   // it keeps its look while it slides away
    const bool to = !g_live && !g_raised && (g_autoHide ? g_over : !g_wide) && covered();
    if (to == g_over) return;
    g_over = to;
    g_seen.release(); g_back.release();
    if (to) { glance(); g_still = 0; g_pace = 40; SetTimer(g_dock, TD_BAR, 40, 0); } else KillTimer(g_dock, TD_BAR);
    seeThrough();
    draw();
}
static void barLook() {
    overLook();
    const bool to = !g_autoHide && g_wide && g_want && !g_hidden;
    if (to == g_barTo) return;
    if (to) shine();
    if (to && !g_sheet.p) return;
    g_barTo = to;
    if (to) SetTimer(g_dock, TD_BAR, 40, 0); else if (!g_over) KillTimer(g_dock, TD_BAR);  // the small dock over an app looks at it too
    animate();
}
static void barFollow() {  // quick while something moves in the app, seldom while it stands still, hardly ever while a game runs on another screen
    if (!g_barTo && !g_over) return;
    const ULONGLONG now = GetTickCount64();
    MONITORINFO mi = { sizeof mi };
    HWND f = GetForegroundWindow();
    const HMONITOR m = f ? screenOf(f) : g_mon;
    const bool game = m != g_mon && f != g_main && GetMonitorInfoW(m, &mi) && fills(f, m, mi.rcMonitor);
    if (game && now - g_saw < 1000) return;
    g_saw = now;
    if (!g_menus && !panelOpen() && !peekOpen()) {  // those lie over the app
        const bool rest = g_hot < 0 && g_mouse < 0 && g_amp <= 0 && g_shown >= 1;  // enlarged icons and names stand in the strip that is looked at
        if (g_barTo ? shine() : rest && glance()) { g_still = 0; draw(); } else g_still++;
    }
    const UINT want = game ? 250 : g_still > 25 ? 100 : 33;
    if (want != g_pace || g_still <= 1) { g_pace = want; SetTimer(g_dock, TD_BAR, want, 0); }
}
static void anim();
static void decide() {
    if (!g_dock) return;
    const bool used = g_held || dragging() || g_menus || panelOpen() || peekOpen() || (g_setup && !g_hidden);  // while it is being set it can be seen
    const bool want = used || (!g_hidden && (!g_autoHide || g_raised || !covered()));
    if (want && !g_want) {
        g_want = true;
        seeThrough();
        if (g_shown <= 0) {
            g_snap = g_autoHide && (g_mon != g_home || (!g_raised && covered()));
            g_back.release();
            draw();
            toTop(SWP_SHOWWINDOW);
        }
        animate();
    } else if (!want && g_want) { g_want = false; animate(); }
    else if (want && g_snap && g_mon == g_home && (g_raised || !covered())) { g_snap = false; g_back.release(); draw(); }
    if (seeThrough()) draw();
    liveUnder();
    liveCare();
    barLook();
}
static void hold(bool on) {
    g_away = 0;
    if (g_held == on) return;
    g_held = on;
    decide();
}
static bool freeMouse() {  // over a full screen app: only when it leaves the pointer to the user, unlike a game that is steered with it
    CURSORINFO c = { sizeof c };
    RECT r, all = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN) };
    all.right = all.left + GetSystemMetrics(SM_CXVIRTUALSCREEN); all.bottom = all.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (!GetCursorInfo(&c) || !(c.flags & CURSOR_SHOWING) || !GetClipCursor(&r) || !EqualRect(&r, &all)) return false;
    QUERY_USER_NOTIFICATION_STATE q = QUNS_ACCEPTS_NOTIFICATIONS;
    auto ask = SYS("shell32.dll", SHQueryUserNotificationState);
    return !ask || FAILED(ask(&q)) || q != QUNS_RUNNING_D3D_FULL_SCREEN;
}
static void place();
static void readTray();
static void moveTo(HMONITOR m) {
    g_want = g_held = false;
    gone();
    g_mon = m;
    g_full = 0; g_hidden = false;
    place();
    if (g_taken) hideTaskbar();
    panelScreen(m);
    readTray();
}
static void follow(POINT p) {  // the mouse is pushed against the bottom of another screen of ours: the dock comes there, as on a Mac
    static int rest;
    MONITORINFO mi = { sizeof mi };
    const HMONITOR m = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    if (m == g_mon || g_held || dragging() || g_menus || panelOpen() || peekOpen() || !ours(m) || !GetMonitorInfoW(m, &mi) || p.y < mi.rcMonitor.bottom - 2 ||
        GetAsyncKeyState(VK_LBUTTON) < 0 || GetAsyncKeyState(VK_RBUTTON) < 0 || !freeMouse()) { rest = 0; return; }
    if (++rest < 3) return;
    rest = 0;
    HWND top = GetAncestor(WindowFromPoint(p), GA_ROOT);
    DWORD pid = 0;
    RECT r;
    GetWindowThreadProcessId(top, &pid);
    if (pid != GetCurrentProcessId() && !IsZoomed(top) && GetWindowRect(top, &r) && r.top <= mi.rcMonitor.top && r.bottom >= mi.rcMonitor.bottom && r.left <= mi.rcMonitor.left && r.right >= mi.rcMonitor.right) return;  // a game or a video there
    moveTo(m);
    hold(true);
}
static void sides(bool now);
static void floors();
static uint32_t floorColor(HMONITOR m);
// The place of the mouse is looked up instead of waiting for it to touch a window: something else may lie over the edge of the screen.
static void watch() {
    static int rest;
    static UINT pace;
    static ULONGLONG looked;
    POINT p;
    GetCursorPos(&p);
    const float x = (p.x - g_mr.left) / S, up = (g_mr.bottom - p.y) / S;
    const bool in = p.x >= g_mr.left && p.x < g_mr.right && p.y >= g_mr.top && p.y < g_mr.bottom, line = in && p.y >= g_mr.bottom - 2;
    const ULONGLONG now = GetTickCount64();
    if (g_held) {
        rest = 0;
        if ((in && (p.y >= g_mr.bottom - 3 || (x > g_x0 - 24 && x < g_x1 + 24 && up < dockRoom() + 8))) || dragging() || g_menus || panelOpen() || peekOpen() || trayMenu(p)) g_away = 0;
        else if (!g_away) g_away = now;
        else if (now - g_away > 240) hold(false);
    } else if (!g_want && line) {
        const bool left = GetAsyncKeyState(VK_LBUTTON) < 0, other = GetAsyncKeyState(VK_RBUTTON) < 0 || GetAsyncKeyState(VK_MBUTTON) < 0;
        const int need = other || (left && (g_hidden || x < g_rest0 || x > g_rest1)) ? 0 : left ? 5 : g_hidden ? 11 : 2;  // left: a file is dragged to the dock
        rest = need ? rest + 1 : 0;
        if (need && rest >= need && (!g_hidden || freeMouse())) { rest = 0; hold(true); }
    } else rest = 0;
    if (g_screens && g_autoHide) follow(p);
    sides(false);
    floors();
    peekWatch(p);
    isles(p);
    if (g_held || g_want || now - looked >= 250) { looked = now; decide(); }
    const UINT want = g_held ? 80 : !g_want || islandUp() ? 60 : g_autoHide ? 250 : 100;
    static HWND of;
    if (want != pace || of != g_dock) { pace = want; of = g_dock; SetTimer(g_dock, TD_WATCH, want, 0); }
}

// ================================================================ in front
static void lowerDesktop() { if (g_raised) { g_raised = false; SendMessageW(g_main, WM_APP_DOCK, DK_LOW, 0); decide(); } }

static void raiseDesktop() {
    g_raised = true;
    g_full = 0; g_hidden = false;
    SendMessageW(g_main, WM_APP_DOCK, DK_TOP, 0);
    if (g_dock) toTop(0);
    decide();
    sides(true);
}
void dockRaise() { if (g_dock) raiseDesktop(); }
static bool fills(HWND f, HMONITOR m, const RECT& a) {  // a game or a video on the whole screen; a maximized window is not that
    RECT r;
    return f != filesWnd() && IsWindowVisible(f) && !IsIconic(f) && screenOf(f) == m && GetWindowRect(f, &r) && r.left <= a.left && r.top <= a.top && r.right >= a.right && r.bottom >= a.bottom && !(IsZoomed(f) && (GetWindowLongPtrW(f, GWL_STYLE) & (WS_CAPTION | WS_THICKFRAME)));
}
static bool fills(HWND f) { return fills(f, g_mon, g_mr); }
static bool winStart(HWND f) {  // the Start or the search of Windows
    static HWND last; static DWORD of; static bool is;
    DWORD pid = 0;
    GetWindowThreadProcessId(f, &pid);
    if (f == last && pid == of) return is;
    last = f; of = pid; is = false;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[1024] = L"";
        DWORD n = 1024;
        if (QueryFullProcessImageNameW(p, 0, b, &n)) { const wchar_t* e = wcsrchr(b, L'\\'); e = e ? e + 1 : b; is = !_wcsicmp(e, L"StartMenuExperienceHost.exe") || !_wcsicmp(e, L"SearchHost.exe"); }
        CloseHandle(p);
    }
    return is;
}
static void toFront(HWND h) {
    if (SetForegroundWindow(h) && GetForegroundWindow() == h) return;
    INPUT i = {};                      // Windows gives the front to who had the last input: a mouse that does not move
    i.type = INPUT_MOUSE;
    SendInput(1, &i, sizeof i);
    SetForegroundWindow(h);
    if (GetForegroundWindow() != h) SwitchToThisWindow(h, TRUE);
}
static void panel(int which, float x);
// The Windows key cannot be taken without listening to the whole keyboard. But its Start comes in front, and ours takes its place.
static void ownStart() {
    if (g_hidden || g_menus || dragging()) return;
    MONITORINFO mi = { sizeof mi };
    if (g_front && IsWindow(g_front) && GetMonitorInfoW(screenOf(g_front), &mi) && fills(g_front, screenOf(g_front), mi.rcMonitor)) return;  // not over a game
    POINT p;
    GetCursorPos(&p);
    const wstr under = cls(GetAncestor(WindowFromPoint(p), GA_ROOT));
    if (GetAsyncKeyState(VK_LBUTTON) < 0 || under == L"Shell_SecondaryTrayWnd" || (under == L"Shell_TrayWnd" && !g_taken)) return;  // clicked in the taskbar of Windows on another screen
    if (panelOpen() == PN_START || GetTickCount64() - panelStartShut() < 400) {  // it was open: the key closes it, as in Windows
        panelClose();
        toFront(!g_raised && g_front && IsWindow(g_front) && !IsIconic(g_front) ? g_front : g_main);
        return;
    }
    panel(PN_START, (g_rest0 + g_rest1) / 2);
    if (HWND h = panelWindow()) toFront(h);
}
void dockWinKey(bool on) { g_winKey = on; }
static void checkFront() {
    static bool started;
    HWND f = GetForegroundWindow();
    if (!f) return;
    if (g_winKey && winStart(f)) { if (!started) { started = true; ownStart(); } return; }
    started = false;
    const wstr c = cls(f);
    if (c == L"Progman" || c == L"WorkerW") {  // Win+D: our desktop takes the place of the Windows one
        POINT p;
        GetCursorPos(&p);
        bool open = false;
        for (auto& a : g_apps) for (HWND h : a.win) open |= !IsIconic(h) && here(h);
        // A click on the Windows desktop of another screen is something else: the apps on ours stay.
        if (ahead(f) || !open || ours(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST))) raiseDesktop();  // also when Windows put its own back on top
        if (g_front) { g_front = 0; draw(); }
        return;
    }
    const bool app = appWindow(f);
    if (app) lowerDesktop();
    if (app && screenOf(f) == g_mon) g_full = f; else if (f == g_main) g_full = 0;  // it keeps our screen while the user is on another one
    if (g_full && (!IsWindow(g_full) || !fills(g_full))) g_full = 0;
    g_hidden = g_full != 0;
    HWND was = g_front;
    if (app) g_front = f; else if (f == g_main) g_front = 0;
    for (auto& a : g_apps) if (a.flash && std::find(a.win.begin(), a.win.end(), f) != a.win.end()) { a.flash = false; was = (HWND)-1; }
    if (was != g_front) {
        draw();
        if (g_front) { const Win w = known(g_front); panelSeen(w.aumid, w.exe, w.name); }
    }
    decide();
}

// ================================================================ the clock in the corner while the dock is away
static bool busy(HMONITOR m, const RECT& r) {  // a game or a video has that screen, also while the user is on another one
    DWORD pid = 0;
    if (HWND f = GetForegroundWindow()) {
        const wstr c = cls(f);
        GetWindowThreadProcessId(f, &pid);
        if (pid != GetCurrentProcessId() && c != L"Progman" && c != L"WorkerW" && fills(f, m, r)) return true;
    }
    for (auto& a : g_apps) for (HWND h : a.win) {
        if (!fills(h, m, r) || !ahead(h)) continue;
        bool under = false;            // another app lies over all of it
        int n = 0;
        for (HWND w = h; !under && (w = GetWindow(w, GW_HWNDPREV)) != 0 && n < 2000; n++) under = IsZoomed(w) && screenOf(w) == m && appWindow(w);
        if (!under) return true;
    }
    return false;
}
struct Side {  // the pinned dock on another screen. All of it is drawn by the same code: its state trades places with that of the dock
    HWND wnd = 0; HMONITOR mon = 0; RECT mr = {};
    HBITMAP bmp = 0; HDC dc = 0; Surf s, back, seen, sheet;
    bool barTo = false, over = false, want = false, held = false, snap = false, redraw = false, hidden = false;
    float bar = 0, shown = 0, amp = 0, mouse = -1, rest0 = 0, rest1 = 0;
    int hot = -1, down = -1, drag = -1, still = 0;
    Glide glow;
    UINT pace = 0;
    ULONGLONG last = 0, saw = 0, looked = 0;
    HWND full = 0;
    Live* live = 0; RECT liveAt = {}; bool through = false; ULONGLONG liveNo = 0;
    uint64_t sig = 0;                  // what it shows
};
static std::vector<Side*> g_sides;
static void trade(Side& o) {
    using std::swap;
    swap(g_dock, o.wnd); swap(g_mon, o.mon); swap(g_mr, o.mr);
    swap(g_bmp, o.bmp); swap(g_dc, o.dc); swap(g_s, o.s); swap(g_back, o.back); swap(g_seen, o.seen); swap(g_sheet, o.sheet);
    swap(g_barTo, o.barTo); swap(g_over, o.over); swap(g_want, o.want); swap(g_held, o.held); swap(g_snap, o.snap); swap(g_redraw, o.redraw); swap(g_hidden, o.hidden);
    swap(g_bar, o.bar); swap(g_shown, o.shown); swap(g_amp, o.amp); swap(g_mouse, o.mouse); swap(g_rest0, o.rest0); swap(g_rest1, o.rest1);
    swap(g_hot, o.hot); swap(g_down, o.down); swap(g_drag, o.drag); swap(g_still, o.still); swap(g_glow, o.glow); swap(g_live, o.live); swap(g_liveAt, o.liveAt); swap(g_through, o.through); swap(g_liveNo, o.liveNo);
    swap(g_pace, o.pace); swap(g_last, o.last); swap(g_saw, o.saw); swap(g_full, o.full);
}
static void layout();
template <class F> static void with(Side& o, F f) { trade(o); g_side = true; f(); g_side = false; trade(o); layout(); }
static uint64_t looks() {  // changes with everything that all docks show
    uint64_t h = 1469598103934665603ull;
    auto add = [&](uint64_t v) { h = (h ^ v) * 1099511628211ull; h ^= h >> 29; };
    for (auto& a : g_apps) { add(a.id); add((a.win.empty() ? 0 : 1) + (a.flash ? 2 : 0) + (a.pinned ? 4 : 0) + (g_front && std::find(a.win.begin(), a.win.end(), g_front) != a.win.end() ? 8 : 0)); }
    for (wchar_t c : g_time + g_date) add(c);
    add(g_unread); add(g_rev); add(g_size); add(g_tray.size());
    return h;
}
static void dropSide(Side* o) {
    HWND w = o->wnd;
    liveClose(o->live);
    if (o->bmp) DeleteObject(o->bmp);
    if (o->dc) DeleteDC(o->dc);
    o->back.release(); o->seen.release(); o->sheet.release();
    delete o;
    DestroyWindow(w);
}
static void dropSides() { std::vector<Side*> all; all.swap(g_sides); for (Side* o : all) dropSide(o); }
static LRESULT CALLBACK sideProc(HWND h, UINT m, WPARAM w, LPARAM l);
static void sides(bool now) {  // the pinned dock stands on every screen of ours, and stays away from games and videos there
    static ULONGLONG listed;
    static std::vector<HMONITOR> mon;
    const ULONGLONG t = GetTickCount64();
    if (!g_dock || g_autoHide || !g_screens) { if (!g_sides.empty()) dropSides(); return; }
    if (now || t - listed >= 1000) {
        listed = t;
        mon.clear();
        EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM) -> BOOL { if (ours(m) && m != g_mon) mon.push_back(m); return TRUE; }, 0);
        for (size_t i = g_sides.size(); i--;) if (std::find(mon.begin(), mon.end(), g_sides[i]->mon) == mon.end()) { Side* o = g_sides[i]; g_sides.erase(g_sides.begin() + i); dropSide(o); }
        for (HMONITOR m : mon) {
            if (std::any_of(g_sides.begin(), g_sides.end(), [&](Side* o) { return o->mon == m; })) continue;
            MONITORINFO mi = { sizeof mi };
            if (!GetMonitorInfoW(m, &mi)) continue;
            WNDCLASSW c = {};
            c.lpfnWndProc = sideProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Side";
            RegisterClassW(&c);
            Side* o = new Side();
            o->mon = m; o->mr = mi.rcMonitor;
            o->wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, c.lpszClassName, L"Dock", WS_POPUP, o->mr.left, o->mr.bottom - 100, 100, 100, 0, 0, c.hInstance, 0);
            if (!o->wnd) { delete o; continue; }
            if (auto drops = SYS("shell32.dll", DragAcceptFiles)) drops(o->wnd, TRUE);
            g_sides.push_back(o);
        }
    }
    const uint64_t sig = looks();
    const bool hop = std::any_of(g_apps.begin(), g_apps.end(), [](const App& a) { return a.hop != 0; });
    for (Side* o : g_sides) {
        const bool look = now || t - o->looked >= 200, other = o->sig != sig;
        if (!look && !other && !hop) continue;
        const bool hide = look ? busy(o->mon, o->mr) : o->hidden;
        if (look) o->looked = t;
        o->sig = sig;
        with(*o, [&] {
            g_hidden = hide;
            if (!hide && !g_want) {
                g_want = true;
                seeThrough();
                if (g_shown <= 0) { g_back.release(); draw(); toTop(SWP_SHOWWINDOW); }
                animate();
            } else if (hide && g_want) { g_want = false; animate(); }
            else if (now && g_want) toTop(0);
            if (g_want && other) draw();
            if (g_want && hop) animate();
            if (seeThrough()) draw();
            liveUnder();
            liveCare();
            barLook();
        });
    }
}
static void takeOver(Side& o) {  // the mouse came to that dock: from now on it is the one that answers, and the other one only shows
    if (g_menus || dragging()) return;
    if (panelOpen()) panelClose();
    peekClose();
    trade(o);
    std::swap(g_dock, o.wnd);          // the windows go across, since much depends on which one is the dock
    o.held = o.redraw = false; o.hot = o.down = o.drag = -1; o.mouse = -1; o.amp = 0;
    g_full = 0; g_hidden = false;
    for (HWND w : { g_dock, o.wnd }) { KillTimer(w, TD_ANIM); KillTimer(w, TD_BAR); }
    g_last = o.last = 0; g_pace = o.pace = 0; g_still = o.still = 0;
    if (g_barTo || g_over) SetTimer(g_dock, TD_BAR, 33, 0);
    if (o.barTo || o.over) SetTimer(o.wnd, TD_BAR, 33, 0);
    draw();
    toTop(SWP_SHOWWINDOW);
    animate();
    with(o, [] { if (g_shown > 0) { draw(); toTop(SWP_SHOWWINDOW); animate(); } else ShowWindow(g_dock, SW_HIDE); });
    panelScreen(g_mon);
    SetTimer(g_dock, TD_TRAY, 100, 0);  // tells the tray icons where they are now
    sides(true);
}
static LRESULT CALLBACK sideProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Side* o = 0;
    for (Side* q : g_sides) if (q->wnd == h) o = q;
    if (o && !g_side) switch (m) {
    case WM_TIMER: with(*o, [&] { if (w == TD_ANIM) anim(); if (w == TD_BAR) barFollow(); }); return 0;
    case WM_MOUSEMOVE: if (!g_menus && !panelOpen() && !peekOpen()) takeOver(*o); return 0;  // what is open on the other screen stays until a click
    case WM_LBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONUP:  // same place in the dock, as both windows look alike
        if (g_menus) return 0;
        takeOver(*o);
        return SendMessageW(g_dock, m, w, l);
    case WM_DROPFILES: return SendMessageW(g_dock, m, w, l);
    }
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (m == WM_SETCURSOR) { SetCursor(LoadCursorW(0, IDC_ARROW)); return TRUE; }
    return DefWindowProcW(h, m, w, l);
}

// ================================================================ the floor beside the floating dock
// A maximized app ends above the floating dock. What is left beside the dock takes the color most of that app has. It is one plain color that stays: a film in the app does not move it.
struct Floor {
    HWND wnd = 0, of = 0; HMONITOR mon = 0; RECT mr = {};
    HBITMAP bmp = 0; HDC dc = 0; uint32_t* bits = 0; int w = 0, h = 0;
    uint32_t color = 0, aim = 0, next = 0;  // what it shows, where that is going, and what may come after it; 0 = not known yet
    std::vector<std::pair<HWND, uint32_t>> knew;  // the colors of the apps before
    ULONGLONG since = 0, saw = 0, nextAt = 0, turned = 0; wstr title; bool up = false, half = false;  // turned = when its title changed: another tab or page
};
static std::vector<Floor*> g_floors;
static uint32_t floorColor(HMONITOR m) { for (Floor* f : g_floors) if (f->mon == m && f->up) return f->color; return 0; }
static void dropFloors() {
    std::vector<Floor*> all;
    all.swap(g_floors);
    for (Floor* f : all) {
        DestroyWindow(f->wnd);
        if (f->dc) DeleteDC(f->dc);
        if (f->bmp) DeleteObject(f->bmp);
        delete f;
    }
}
static LRESULT CALLBACK floorProc(HWND h, UINT m, WPARAM w, LPARAM l) { return m == WM_MOUSEACTIVATE ? MA_NOACTIVATE : DefWindowProcW(h, m, w, l); }
static bool nearly(uint32_t a, uint32_t b, int by) { for (int i = 0; i < 24; i += 8) if (abs((int)(a >> i & 255) - (int)(b >> i & 255)) > by) return false; return true; }
static uint32_t most(std::vector<uint32_t>& p) {  // the color most of it has
    std::vector<int> n(4096, 0);
    auto bin = [](uint32_t c) { return (c >> 12 & 0xF00) | (c >> 8 & 0xF0) | (c >> 4 & 0xF); };
    for (uint32_t c : p) n[bin(c)]++;
    const uint32_t top = (uint32_t)(std::max_element(n.begin(), n.end()) - n.begin());
    std::vector<uint32_t> q;
    uint64_t sum[3] = {};
    for (uint32_t c : p) if (bin(c) == top) { q.push_back(c); for (int i = 0; i < 3; i++) sum[i] += c >> (i * 8) & 255; }
    std::sort(q.begin(), q.end());
    size_t best = 0, at = 0;
    for (size_t a = 0, b; a < q.size(); a = b) { for (b = a; b < q.size() && q[b] == q[a]; b++) {} if (b - a > best) { best = b - a; at = a; } }
    if (best * 3 >= q.size()) return q[at];  // a plain surface: exactly its color
    return 0xFF000000 | (uint32_t)(sum[0] / q.size()) | (uint32_t)(sum[1] / q.size()) << 8 | (uint32_t)(sum[2] / q.size()) << 16;
}
static void floorLook(Floor& f, int top, ULONGLONG now) {
    std::vector<RECT> over;            // what lies over the app
    auto dwm = SYS("dwmapi.dll", DwmGetWindowAttribute);
    int n = 0;
    for (HWND w = f.of; (w = GetWindow(w, GW_HWNDPREV)) != 0 && n < 2000; n++) {
        RECT r;
        DWORD hid = 0;
        if (!IsWindowVisible(w) || IsIconic(w) || w == g_dock || (g_live && w == liveWnd(g_live)) || !GetWindowRect(w, &r) || r.right <= f.mr.left || r.left >= f.mr.right || r.top >= top || r.bottom <= f.mr.top) continue;
        if (std::any_of(g_sides.begin(), g_sides.end(), [&](Side* o) { return w == o->wnd || (o->live && w == liveWnd(o->live)); })) continue;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if ((ex & WS_EX_TRANSPARENT) && (ex & WS_EX_LAYERED)) continue;  // an overlay that is see-through
        if (dwm && SUCCEEDED(dwm(w, DWMWA_CLOAKED, &hid, sizeof hid)) && hid) continue;
        over.push_back(r);
    }
    Surf s;
    s.alloc(f.mr.left, f.mr.top, f.w, top - f.mr.top);
    if (!glassScreen(s)) { s.release(); return; }
    std::vector<uint32_t> p;
    const int step = max(4, (int)(6 * S));
    size_t all = 0;
    for (int y = step / 2; y < s.h; y += step) for (int x = step / 2; x < s.w; x += step) {
        const POINT at = { s.x + x, s.y + y };
        all++;
        if (std::none_of(over.begin(), over.end(), [&](const RECT& r) { return PtInRect(&r, at) != 0; })) p.push_back(s.p[(size_t)y * s.w + x] | 0xFF000000);
    }
    s.release();
    if (p.size() < all / 10 || p.empty()) return;  // too little of it can be seen
    const uint32_t c = most(p);
    auto share = [&](uint32_t of) { size_t k = 0; for (uint32_t q : p) k += nearly(q, of, 8); return (float)k / p.size(); };
    if (f.aim) {                       // it stays, unless the app has really become another color: a dark page after a white one, not a scene of a film
        if (nearly(c, f.aim, 8) || share(f.aim) > .15f || share(c) < .3f) { f.next = 0; return; }
        // A page is exactly one color over large parts, a film never is, except for black: that one has to last.
        const bool flat = std::count(p.begin(), p.end(), c) >= (ptrdiff_t)(p.size() * .3f), turned = now - f.turned < 1500, black = nearly(c, 0, 4);
        if (!f.next || !nearly(c, f.next, 4)) { f.next = c; f.nextAt = now; if (!flat || !turned) return; }
        if (now - f.nextAt < (!flat || (black && !turned) ? 2500u : turned ? 0u : 80u)) return;
    }
    f.aim = c; f.next = 0;
    for (auto& k : f.knew) if (k.first == f.of) { k.second = c; return; }
    if (f.knew.size() >= 16) f.knew.erase(f.knew.begin());
    f.knew.push_back({ f.of, c });
}
static void floorDraw(Floor& f, int top) {
    const int h = f.mr.bottom - top;
    if (!f.bmp || f.h != h) {
        if (f.bmp) DeleteObject(f.bmp);
        if (!f.dc) f.dc = CreateCompatibleDC(0);
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = f.w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        void* bits = 0;
        f.bmp = CreateDIBSection(f.dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
        f.bits = (uint32_t*)bits; f.h = h;
        if (!f.bmp) return;
        SelectObject(f.dc, f.bmp);
    }
    GdiFlush();
    std::fill(f.bits, f.bits + (size_t)h * f.w, f.color);
    POINT at = { f.mr.left, top }, from = { 0, 0 };
    SIZE z = { f.w, h };
    BLENDFUNCTION b = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(f.wnd, 0, &at, &z, f.dc, &from, 0, &b, ULW_ALPHA);
}
static void floorFresh(HMONITOR m) {  // without moving glass the dock shows a picture of what is behind it
    if (m == g_mon) { if (!g_live && !g_over) { g_back.release(); draw(); } return; }
    for (Side* o : g_sides) if (o->mon == m && !o->live && !o->over) with(*o, [] { g_back.release(); draw(); });
}
static void floorCare(Floor& f, ULONGLONG now) {
    HWND of = 0;
    int n = 0;
    if (!g_raised && !busy(f.mon, f.mr)) for (HWND w = GetTopWindow(0); w && w != g_main && n < 2000; w = GetWindow(w, GW_HWNDNEXT), n++) if (IsZoomed(w) && !IsIconic(w) && screenOf(w) == f.mon && appWindow(w)) { of = w; break; }
    if (!of) {
        if (f.up) { f.up = false; ShowWindow(f.wnd, SW_HIDE); floorFresh(f.mon); }
        f.of = 0;
        return;
    }
    MONITORINFO mi = { sizeof mi };
    if (!GetMonitorInfoW(f.mon, &mi)) return;
    const int top = min((int)mi.rcWork.bottom, (int)f.mr.bottom - (int)ceilf(dockRoom() * S));
    bool fresh = false;
    if (of != f.of) {
        f.of = of; f.since = now; f.saw = f.turned = 0; f.aim = f.next = 0; f.title.clear();
        for (auto& k : f.knew) if (k.first == of) { f.aim = f.color = k.second; fresh = true; }
    }
    const HWND g = GetForegroundWindow();
    const HMONITOR on = g ? screenOf(g) : f.mon;
    MONITORINFO gi = { sizeof gi };
    const bool game = on != f.mon && g != g_main && GetMonitorInfoW(on, &gi) && fills(g, on, gi.rcMonitor);
    wchar_t name[256] = L"";
    GetWindowTextW(of, name, 256);     // of another program: Windows knows it, nobody is asked
    if (f.title != name) { if (!f.title.empty()) f.turned = now; f.title = name; }
    LASTINPUTINFO in = { sizeof in };
    const bool busyUser = GetLastInputInfo(&in) && GetTickCount() - in.dwTime < 2000, turned = now - f.turned < 1500;
    const bool dockMoves = f.mon == g_mon && f.aim && (g_last || g_mouse >= 0);  // a look takes as long as a frame
    if (now - f.since >= 250 && !dockMoves && now - f.saw >= (game ? 3000u : turned || (f.next && now - f.nextAt < 300) ? 0u : busyUser ? 250u : 1000u)) { f.saw = now; floorLook(f, top, now); }  // Windows lets it grow into its place first
    if (!f.aim) { if (!f.up) return; }
    else if (f.color != f.aim) {       // one step between
        const uint32_t a = f.color, b = f.aim;
        f.half = f.up && !f.half;
        f.color = f.half ? ((a & b) + (((a ^ b) & 0xFEFEFEFE) >> 1)) | 0xFF000000 : b;
        fresh = true;
    } else f.half = false;
    if (fresh || !f.up || f.h != f.mr.bottom - top) { floorDraw(f, top); fresh = true; }
    if (!f.up || GetWindow(of, GW_HWNDNEXT) != f.wnd) SetWindowPos(f.wnd, of, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);  // right behind the app: windows in front of it stay in front
    f.up = true;
    if (fresh) floorFresh(f.mon);
}
static void floors() {  // ten times a second
    static ULONGLONG listed;
    const ULONGLONG now = GetTickCount64();
    if (!g_dock || g_autoHide || g_wide) { if (!g_floors.empty()) dropFloors(); return; }
    if (g_floors.empty() || now - listed >= 1000) {
        listed = now;
        static std::vector<HMONITOR> mon;
        mon.clear();
        EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM) -> BOOL { if (ours(m)) mon.push_back(m); return TRUE; }, 0);
        bool same = mon.size() == g_floors.size();
        for (size_t i = 0; same && i < mon.size(); i++) {
            MONITORINFO mi = { sizeof mi };
            same = g_floors[i]->mon == mon[i] && GetMonitorInfoW(mon[i], &mi) && EqualRect(&mi.rcMonitor, &g_floors[i]->mr);
        }
        if (!same) {
            dropFloors();
            WNDCLASSW c = {};
            c.lpfnWndProc = floorProc; c.hInstance = GetModuleHandleW(0); c.hCursor = LoadCursorW(0, IDC_ARROW); c.lpszClassName = APP_ID L"Floor";
            RegisterClassW(&c);
            for (HMONITOR m : mon) {
                MONITORINFO mi = { sizeof mi };
                if (!GetMonitorInfoW(m, &mi)) continue;
                const RECT& r = mi.rcMonitor;
                HWND w = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"", WS_POPUP, r.left, r.bottom - 10, r.right - r.left, 10, 0, 0, c.hInstance, 0);
                if (!w) continue;
                Floor* f = new Floor();
                f->wnd = w; f->mon = m; f->mr = r; f->w = r.right - r.left;
                g_floors.push_back(f);
            }
        }
    }
    for (Floor* f : g_floors) floorCare(*f, now);
}
static void isles(POINT p) {
    static ULONGLONG looked;
    static bool was;
    const ULONGLONG now = GetTickCount64();
    if (now - looked >= 200 || was != g_want) {
        looked = now; was = g_want;
        std::vector<HMONITOR> mon;
        std::vector<IslandSpot> spots;
        EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM l) -> BOOL { ((std::vector<HMONITOR>*)l)->push_back(m); return TRUE; }, (LPARAM)&mon);
        for (HMONITOR m : mon) {
            MONITORINFO mi = { sizeof mi };
            if (!ours(m) || !GetMonitorInfoW(m, &mi) || busy(m, mi.rcMonitor)) continue;
            bool here = g_want && m == g_mon;
            RECT d = {};
            for (Side* o : g_sides) if (o->mon == m && o->want) { here = true; d = { o->mr.left + (LONG)(o->rest0 * S), o->mr.bottom - (LONG)((barH() + air()) * S), o->mr.left + (LONG)(o->rest1 * S), o->mr.bottom }; }
            if (here && m == g_mon) d = { g_mr.left + (LONG)(g_rest0 * S), g_mr.bottom - (LONG)((barH() + air()) * S), g_mr.left + (LONG)(g_rest1 * S), g_mr.bottom };
            spots.push_back({ m, mi.rcMonitor, !here, d });
        }
        islandSpots(spots, g_time);
    }
    islandWatch(p);
}
void dockUnread(int n) {
    if (n == g_unread) return;
    g_unread = n;
    islandCount(n);
    if (g_dock) animate();
}
bool dockCovers(const RECT& r) {
    RECT q, both;
    if (g_dock && !g_raised) for (auto& a : g_apps) for (HWND h : a.win) if (IsWindowVisible(h) && !IsIconic(h) && GetWindowRect(h, &q) && IntersectRect(&both, &q, &r) && ahead(h)) return true;
    return false;
}
void dockNote(const Toast& t, bool seen) {
    if (!g_dock) return;
    if (g_front && !g_raised) { const Win w = known(g_front); panelSeen(w.aumid, w.exe, w.name); }  // its app is in front already
    POINT p;
    GetCursorPos(&p);
    const HMONITOR m = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    if ((m != g_home && islandNote(t, m)) || seen) return;
    islandNote(t, g_home);
}
static void CALLBACK onFront(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) { if (g_dock) checkFront(); }
static void CALLBACK onShow(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG, DWORD, DWORD) {
    if (!g_dock || obj != OBJID_WINDOW) return;
    wstr c = cls(h);
    if ((c == L"Shell_TrayWnd" || c == L"Shell_SecondaryTrayWnd") && here(h)) ShowWindowAsync(h, SW_HIDE);
}
static void hookTaskbar() {  // again after Explorer restarts
    if (g_hookShow) UnhookWinEvent(g_hookShow);
    DWORD pid = 0, tid = 0;
    g_real = trayReal();
    if (HWND t = g_real) tid = GetWindowThreadProcessId(t, &pid);
    g_hookShow = pid ? SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, 0, onShow, pid, tid, WINEVENT_OUTOFCONTEXT) : 0;
}

static void focusWin(HWND h) {
    lowerDesktop();
    if (IsIconic(h) && !ShowWindowAsync(h, SW_RESTORE)) {  // an app that runs as administrator, such as Task Manager, takes no orders from us; Windows itself can still switch to it
        SwitchToThisWindow(h, TRUE);
        for (int i = 0; i < 10 && IsIconic(h); i++) Sleep(20);
        if (IsIconic(h) && cls(h) == L"TaskManagerWindow") deskOpen(L"taskmgr.exe", 0);  // opened again it shows the window it has
        return;
    }
    HWND p = GetLastActivePopup(h);
    if (!IsWindowVisible(p)) p = h;
    if (!SetForegroundWindow(p)) SwitchToThisWindow(p, TRUE);
}
static void putAway(HWND h) { if (!PostMessageW(h, WM_SYSCOMMAND, SC_MINIMIZE, 0)) ShowWindowAsync(h, SW_MINIMIZE); }

static void settings() { PostMessageW(g_main, WM_APP_DOCK, DK_SETTINGS, (LPARAM)g_mon); }  // on this screen, over what is there
void dockSetup(bool on) { if (g_setup != on) { g_setup = on; if (g_dock) { decide(); sides(true); } } }
void dockApp(int what, POINT at) { PostMessageW(g_main, WM_APP_DOCK, what, what == DK_SETTINGS ? (LPARAM)MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST) : what == DK_LEAVE); }
// ================================================================ drawing
static void makeBack() {
    if (g_back.p) return;
    const int w = g_mr.right - g_mr.left, h = (int)ceilf(winH() * S);
    g_back.alloc(0, (g_mr.bottom - g_mr.top) - h, w, h);
    if (!g_back.p) return;
    const int room = (int)ceilf(dockRoom() * S);
    if (g_over && (!g_seen.p || g_seen.w != w || g_seen.h != room)) {
        Surf b = g_back;
        g_back = Surf();               // glance() throws the old one away
        glance();
        g_back = b;
    }
    if (g_over && g_seen.p && g_seen.w == w && g_seen.h == room) {
        for (int y = 0; y < h; y++) {
            const int d = h - 1 - y, from = d < room ? d : max(0, 2 * room - 1 - d);
            memcpy(g_back.p + (size_t)y * w, g_seen.p + (size_t)from * w, (size_t)w * 4);
        }
        g_back.x = g_back.y = 0;
        g_back.unclip();
        blurColor(g_back, (int)(9 * S));
        return;
    }
    if (const uint32_t c = g_autoHide || g_wide ? 0 : floorColor(g_mon)) {  // the floor is all there is behind it
        std::fill(g_back.p, g_back.p + (size_t)w * h, c);
        g_back.x = g_back.y = 0;
        g_back.unclip();
        return;
    }
    if (g_snap) { g_back.x = g_mr.left; g_back.y = g_mr.bottom - h; g_snap = glassScreen(g_back); g_back.x = 0; g_back.y = g_mr.bottom - g_mr.top - h; }
    if (!g_snap) { if (g_mon == g_home) dockBehind(g_back); else dockBehindOn(g_back, w, g_mr.bottom - g_mr.top); }
    g_back.x = g_back.y = 0;  // from here on in the pixels of the dock window
    g_back.unclip();
    blurColor(g_back, (int)((g_snap ? 5 : 4) * S));
}

static void stretch(Surf& d, const Surf& s, float X, float Y, float size) {  // device pixels, square picture, two samples each way
    if (!s.p || size < 1) return;
    const float k = s.w / size;
    for (int y = max(0, (int)floorf(Y)); y < min(d.h, (int)ceilf(Y + size)); y++) for (int x = max(0, (int)floorf(X)); x < min(d.w, (int)ceilf(X + size)); x++) {
        float t[4] = {};
        for (int j = 0; j < 4; j++) {
            float u = (x + .25f + .5f * (j & 1) - X) * k - .5f, v = (y + .25f + .5f * (j >> 1) - Y) * k - .5f;
            int iu = (int)floorf(u), iv = (int)floorf(v);
            float fu = u - iu, fv = v - iv;
            for (int q = 0; q < 4; q++) {
                int a = iu + (q & 1), b = iv + (q >> 1);
                if (a < 0 || b < 0 || a >= s.w || b >= s.h) continue;
                uint32_t c = s.p[(size_t)b * s.w + a];
                float w = ((q & 1) ? fu : 1 - fu) * ((q >> 1) ? fv : 1 - fv) * .25f;
                for (int i = 0; i < 4; i++) t[i] += ((c >> (i * 8)) & 255) * w;
            }
        }
        if (t[3] < .5f) continue;
        uint32_t& o = d.p[(size_t)y * d.w + x];
        const float i = 1 - t[3] / 255;
        uint32_t c = 0;
        for (int n = 0; n < 4; n++) c |= (uint32_t)min(255.f, t[n] + ((o >> (n * 8)) & 255) * i + .5f) << (n * 8);
        o = c;
    }
}

static float utilW(int u) {
    if (u == U_CLOCK) return g_clockW;
    return u == U_QUICK ? 38 : UTIL;
}
static float utilsW() { return utilW(U_TRAY) + utilW(U_QUICK) + g_clockW + TRAY * g_tray.size(); }
static float unit() {  // icon size; smaller when there are too many apps for the screen
    float most = (g_mr.right - g_mr.left) / S - 40 - PADX * 2 - (utilsW() + 2 * 17);
    return min((float)g_size, most / (g_apps.size() + 1) - GAP);
}
static TextOpt clockFont(bool top) { TextOpt o; o.size = top ? 13.f : 11.f; o.weight = top ? 600 : 500; o.align = AL_CENTER; return o; }

static void layout() {
    g_clockW = max(textSize(g_time, 200, clockFont(true)).cx, textSize(g_date, 200, clockFont(false)).cx) / S + 18;
    const float b = unit(), cell = b + GAP, utils = utilsW();
    size_t pins = 0;
    while (pins < g_apps.size() && g_apps[pins].pinned) pins++;
    const float split = pins && pins < g_apps.size() ? 17.f : 0;  // a line between what is pinned and what is only open
    const float all = PADX * 2 + cell * (g_apps.size() + 1) + split + 17 + utils;
    const float left = ((g_mr.right - g_mr.left) / S - all) / 2;
    g_rest0 = left; g_rest1 = left + all;
    float x = left + PADX, grow = 0;
    auto grown = [&](float mid) {
        float d = g_mouse < 0 ? 1 : fabsf(g_mouse - mid) / (b * 2.7f);
        return g_magnify && g_amp > 0 && d < 1 ? 1 + (MAG - 1) * g_amp * (cosf(3.14159f * d) + 1) / 2 : 1;
    };
    g_startMid = x + cell / 2; g_startK = grown(g_startMid); g_startW = b * g_startK + GAP; grow += g_startW - cell; x += cell;
    for (auto& a : g_apps) { if (split && &a == &g_apps[pins]) x += split; a.mid = x + cell / 2; a.k = g_drag >= 0 ? 1 : grown(a.mid); a.w = b * a.k + GAP; grow += a.w - cell; x += cell; }
    const float part = g_mouse < 0 ? .5f : max(0.f, min(1.f, (g_mouse - left) / (cell * (g_apps.size() + 1) + split + PADX * 2)));
    x = g_x0 = left - grow * part;
    x += PADX;
    g_startX = x; x += g_startW;
    g_splitX = 0;
    for (auto& a : g_apps) { if (split && &a == &g_apps[pins]) { g_splitX = x + 8; x += split; } a.x = x; x += a.w; }
    x += 17;
    for (int u = 0; u < U_COUNT; u++) { g_ux[u] = x; x += utilW(u); if (u == U_TRAY) { g_trayX = x; x += TRAY * g_tray.size(); } }
    g_ux[U_COUNT] = x;
    g_x1 = x + PADX;
}

static void quickButton(Surf& s, float x, float mid, bool lit, Col ink) {  // on a plate of its own, so that it is found at once
    glassDrop(s, x + 4, mid - 15, 30, 30, 10, lit ? 1.f : 0.f);
    glassIcon(s, IC_SLIDERS, x + 9.5f, mid - 9.5f, 19, { ink.rgb, 1 });
}

static int slid() { const float e = g_shown * g_shown * (3 - 2 * g_shown); return (int)((1 - e) * dockRoom() * S); }
static LiveTile liveTile() { return { g_x0 * S, (float)(g_liveAt.bottom - g_liveAt.top) - (air() + barH()) * S + slid(), (g_x1 - g_x0) * S, barH() * S, 22 * S }; }
static void liveDock() {  // the moving glass comes and goes
    const RECT at = { g_mr.left, g_mr.bottom - (LONG)ceilf(dockRoom() * S), g_mr.right, g_mr.bottom };
    if (g_live && (!g_through || !EqualRect(&at, &g_liveAt))) { liveClose(g_live); if (!g_through) g_back.release(); }
    if (g_live || !g_through || g_liveNo) return;
    g_liveAt = at;
    const LiveTile t = liveTile();
    g_live = liveOpen(at.left, at.top, at.right - at.left, at.bottom - at.top, &t, 1, g_dock);
    g_liveNo = g_live ? 0 : GetTickCount64();
}
static void present() {
    const int off = slid();  // what has slid out is cut off: there may be another screen below
    POINT at = { g_mr.left, g_mr.bottom - g_s.h + off }, from = { 0, 0 };
    SIZE z = { g_s.w, g_s.h - off };
    BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    if (g_live) { const LiveTile t = liveTile(); liveShape(g_live, &t); }
    UpdateLayeredWindow(g_dock, 0, &at, &z, g_dc, &from, 0, &f, ULW_ALPHA);
}
static void draw() {
    if (!g_dock) return;
    layout();
    if (!g_want && g_shown <= 0) return;
    const int w = g_mr.right - g_mr.left, h = (int)ceilf(winH() * S);
    if (!g_bmp || g_s.w != w || g_s.h != h) {
        if (g_bmp) DeleteObject(g_bmp);
        if (!g_dc) g_dc = CreateCompatibleDC(0);
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        void* bits = 0;
        g_bmp = CreateDIBSection(g_dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
        if (!g_bmp) return;
        SelectObject(g_dc, g_bmp);
        g_s.p = (uint32_t*)bits; g_s.x = g_s.y = 0; g_s.w = w; g_s.h = h;
        g_s.unclip();
    }
    GdiFlush();
    memset(g_s.p, 0, (size_t)w * h * 4);
    liveDock();
    if (!g_live) makeBack();
    g_s.shade = glassInk(g_live != 0);
    Surf& s = g_s;
    const float H = h / S, top = H - air() - barH(), base = H - air() - padB(), b = unit(), mid = top + barH() / 2;  // base = the icons stand on it
    const Col ink = { 0xFFFFFF, .95f }, soft = { ink.rgb, .20f };
    if (g_bar < 1) {
        softShadow(s, g_x0, top + 2, g_x1 - g_x0, barH(), 22, 6, .22f);
        if (g_live) glassSmoke(s, g_x0, top, g_x1 - g_x0, barH(), 22, glassDark(), 1.3f);
        else glassSheet(s, g_back, g_x0, top, g_x1 - g_x0, barH(), 22, false, 0);
    }
    if (g_bar > 0) blit(s, g_sheet, 0, h - g_sheet.h, g_bar);

    auto plate = [&](float x, float w_) { glassDrop(s, x, top + 6, w_, barH() - 12, 11, .5f); };
    const int hu = g_hot - 1 - (int)g_apps.size();
    auto button = [&](float x, float z, bool lit) { const float d = z / 42; glassDrop(s, x + z * .04f, base - z * .96f, z * .92f, z * .92f, 10.5f * d, lit ? 1.f : 0.f); };
    {   // it flows from one thing to the next
        const int t = hu - U_COUNT;
        if (hu == U_QUICK) g_glow.aim(g_ux[hu] + 4, mid - 15, 30, 30, 10, hu);
        else if (hu >= 0 && hu < U_COUNT) g_glow.aim(g_ux[hu], top + 6, utilW(hu), barH() - 12, 11, hu);
        else if (hu >= 0 && t < (int)g_tray.size() && g_tray[t].id != g_trayDrag) g_glow.aim(g_trayX + t * TRAY, top + 6, TRAY, barH() - 12, 11, hu);
        else if (g_hot >= 0 && hu < 0 && g_drag < 0) {  // around the icon, and it grows along with it
            const float k = g_hot ? g_apps[g_hot - 1].k : g_startK, x = (g_hot ? g_apps[g_hot - 1].x : g_startX) + GAP / 2, z = b * k;
            g_glow.aim(x - 4, base - z - 4, z + 8, z + 8, 13 * z / 42, hu, true);
        }
        else g_glow.off();
        g_glow.down = hu >= 0 && g_down == g_hot;
        float x, y, w_, h_;
        const bool seen = g_glow.box(x, y, w_, h_);
        if (seen && y < top) {  // what stands out above the dock: a shade, or it would be lost on a white window
            const int keep = s.cy1;
            s.cy1 = min(keep, (int)roundf(top * S));
            softShadow(s, x, y + 1, w_, h_, g_glow.r, 5, .30f * g_glow.a);
            s.cy1 = keep;
        }
        if (seen) glassLens(s, x, y, w_, h_, g_glow.r, hu < 0 ? 1.f : .7f, hu < 0 ? 0.f : 1.f, g_glow.a);  // a grown icon stands over the upper edge of the dock, which must stay straight
    }
    {   // start: a small grid
        const float z = b * g_startK, x = g_startX + GAP / 2, y = base - z, d = z / 42;
        button(x, z, g_hot == 0);
        for (int i = 0; i < 4; i++) roundRect(s, x + (11.5f + (i % 2) * 10.5f) * d, y + (11.5f + (i / 2) * 10.5f) * d, 8.5f * d, 8.5f * d, 2.4f * d, ink);
    }
    const ULONGLONG now = GetTickCount64();
    for (int i = 0; i < (int)g_apps.size(); i++) {
        App& a = g_apps[i];
        const float z = b * a.k, lift = a.hop ? fabsf(sinf((now - a.hop) * 3.14159f / 480)) * b * .34f : 0;
        const float x = (i == g_drag ? g_mouse - z / 2 : a.x + GAP / 2), y = base - z - lift;
        const Surf& pic = a.small.p && fabsf(z * S - a.small.w) < .6f ? a.small : a.big.p ? a.big : a.small;
        if (&pic == &a.small && pic.p && fabsf(z * S - pic.w) < .6f) blit(s, pic, (int)roundf(x * S), (int)roundf(y * S), 1);
        else if (pic.p) stretch(s, pic, x * S, y * S, z * S);
        else {
            roundRect(s, x + 2, y + 2, z - 4, z - 4, 10, { ink.rgb, .16f });
            TextOpt o; o.size = z * .42f; o.weight = 600; o.align = AL_CENTER;
            text(s, a.name.substr(0, 1), x, y + z * .22f, z, ink, o);
        }
        if (a.win.empty()) continue;
        const bool front = g_front && std::find(a.win.begin(), a.win.end(), g_front) != a.win.end();
        const float dw = front ? 14 : 4.5f;
        roundRect(s, x + z / 2 - dw / 2, base + 4, dw, 4, 2, a.flash ? Col{ 0xFB923C, 1 } : front ? Col{ 0x38BDF8, 1 } : Col{ ink.rgb, .75f });
    }
    fillRect(s, g_ux[0] - 9, mid - 14, 1, 28, soft);
    if (g_splitX) fillRect(s, g_splitX, mid - 14, 1.5f, 28, { ink.rgb, .42f });
    for (int u = 0; u < U_COUNT; u++) {
        const float x = g_ux[u], ww = utilW(u);
        if (u == U_QUICK) { quickButton(s, x, mid, panelOpen() == PN_QUICK, ink); continue; }
        if (u == U_TRAY && g_lure) roundRect(s, x, top + 6, ww + TRAY * g_tray.size(), barH() - 12, 11, { 0x0A84FF, .45f });
        if (u == U_TRAY && g_trayDrag && g_trayOut) plate(x, ww);
        if (u == U_TRAY) { const float a = x + ww / 2, q[] = { a - 5, mid + 2.5f, a, mid - 2.5f, a + 5, mid + 2.5f }; line(s, q, 3, false, 1.6f, ink); continue; }
        text(s, g_time, x, mid - 17, ww, ink, clockFont(true));
        text(s, g_date, x, mid + 1, ww, { ink.rgb, .78f }, clockFont(false));
        if (g_unread) circle(s, x + ww - 6, top + 11, 3.6f, 0, { 0x0A84FF, 1 });
    }
    const int ht = hu - U_COUNT;
    for (int i = 0; i < (int)g_tray.size(); i++) {
        const float x = g_trayX + i * TRAY;
        const Surf& pic = g_tray[i].img;
        if (g_tray[i].id == g_trayDrag) continue;  // it is at the mouse
        glassPic(s, pic, (int)roundf((x + TRAY / 2) * S - pic.w / 2.f), (int)roundf(mid * S - pic.h / 2.f));
    }
    if (g_hot >= 0 && ht < (int)g_tray.size() && !dragging() && !g_menus && !panelOpen() && !peekOpen()) {  // name above it
        const int i = g_hot - 1;
        const bool app = i >= 0 && i < (int)g_apps.size();
        const wstr name = g_hot == 0 ? L"Start" : app ? g_apps[i].name : ht >= 0 ? g_tray[ht].tip : UNAME[hu];
        const float cx = g_hot == 0 ? g_startX + g_startW / 2 : app ? g_apps[i].x + g_apps[i].w / 2 : ht >= 0 ? g_trayX + (ht + .5f) * TRAY : g_ux[hu] + utilW(hu) / 2;
        const float up = g_hot == 0 ? base - b * g_startK : app ? base - b * g_apps[i].k : top;
        TextOpt o; o.size = 12; o.weight = 600; o.align = AL_CENTER;
        const float tw = min(320.f, textSize(name, 300, o).cx / S + 24), tx = max(4.f, min((float)w / S - tw - 4, cx - tw / 2)), ty = max(2.f, min(top, up) - 34);
        softShadow(s, tx, ty + 1, tw, 26, 13, 5, .25f);
        if (g_live) glassSmoke(s, tx, ty, tw, 26, 13, .74f, 1.3f);
        else glassSheet(s, g_back, tx, ty, tw, 26, 13, false, 1);
        text(s, name, tx + 8, ty + 4.5f, tw - 16, { ink.rgb, 1 }, o);
    }
    present();
}

static void anim() {
    const ULONGLONG now = GetTickCount64();
    const float dt = min(60.f, (float)(now - g_last)), to = g_mouse >= 0 && g_magnify && g_drag < 0 ? 1.f : 0.f, go = g_want ? 1.f : 0.f;
    g_last = now;
    const float bar = g_barTo ? 1.f : 0.f;
    bool busy = g_amp != to || g_redraw || g_bar != bar || g_glow.moving();
    g_glow.step(dt);
    g_bar = bar > g_bar ? min(bar, g_bar + dt / 120) : max(bar, g_bar - dt / 120);
    const bool slide = g_shown != go;
    g_redraw = false;
    g_amp = to > g_amp ? min(to, g_amp + dt / 130) : max(to, g_amp - dt / 130);
    g_shown = go > g_shown ? min(go, g_shown + dt / 210) : max(go, g_shown - dt / 190);
    if (!g_want && g_shown <= 0) gone();
    for (auto& a : g_apps) if (a.hop) { if (now - a.hop > 480 * (a.win.empty() ? 14 : 2)) { a.hop = 0; g_redraw = true; } busy = true; }
    if (busy) draw(); else if (slide && (g_want || g_shown > 0)) present();
    if (!g_redraw && g_bar == bar && g_amp == to && g_shown == go && (!g_glow.moving() || (!g_want && g_shown <= 0)) && std::none_of(g_apps.begin(), g_apps.end(), [](const App& a) { return a.hop != 0; })) { KillTimer(g_dock, TD_ANIM); g_last = 0; }
}

// ================================================================ mouse
static int hit(float x, float y) {
    const float H = g_s.h / S, top = H - air() - barH();
    if (x < g_x0 || x >= g_x1 || y < top - unit() * (MAG - 1)) return -1;
    if (x >= g_startX && x < g_startX + g_startW) return y >= H - air() - padB() - unit() * g_startK - 4 ? 0 : -1;
    for (int i = 0; i < (int)g_apps.size(); i++) if (x >= g_apps[i].x && x < g_apps[i].x + g_apps[i].w) return y >= H - air() - padB() - unit() * g_apps[i].k - 4 ? i + 1 : -1;
    if (y < top) return -1;
    for (int u = 0; u < U_COUNT; u++) if (x >= g_ux[u] && x < g_ux[u] + utilW(u)) return (int)g_apps.size() + 1 + u;
    if (x >= g_trayX && x < g_trayX + TRAY * g_tray.size()) return (int)g_apps.size() + 1 + U_COUNT + (int)((x - g_trayX) / TRAY);
    return -1;
}

static wstr titleOf(HWND h) { wchar_t t[80] = L""; GetWindowTextW(h, t, 80); return t; }
static void quiet() {  // the name above an icon would show through the glass that opens over it
    if (g_hot < 0 && g_mouse < 0) return;
    g_hot = -1; g_mouse = -1;
    draw();
    if (auto f = SYS("dwmapi.dll", DwmFlush)) f();
    if (g_dock) animate();
}
static int popup(const std::vector<MenuItem>& m, float x) {  // above the dock
    panelClose();
    peekClose();
    g_menus++;
    quiet();
    const int c = glassMenu(m, { g_mr.left + (int)(x * S), g_mr.bottom - (int)((barH() + air() + 8) * S) }, MENU_ABOVE);
    g_menus--;
    if (!g_dock) return 0;
    hold(true);  // until the mouse is found elsewhere
    animate();
    return c;
}
// ================================================================ the windows of an app above its icon, live pictures as on the Windows taskbar
struct Peek : Pane {
    enum { K_WIN = 1, K_END };
    int app = 0;                       // the id of the app
    size_t total = 0;
    std::vector<HWND> win;
    std::vector<HTHUMBNAIL> pic;
    std::vector<wstr> name;
    int per = 1;                       // in one row
    float cw = 0, ch = 0;              // one card
    static constexpr float HEAD = 30, SIDE = 8;
    static App* of(int id) { for (auto& a : g_apps) if (a.id == id) return &a; return 0; }
    void names() { name.clear(); for (HWND h : win) name.push_back(titleOf(h)); }
    bool open(int id) {
        App* a = of(id);
        if (!a || a->win.empty()) return false;
        app = id;
        win = a->win; total = win.size();
        const float room = (g_mr.right - g_mr.left) / S - 40, tall = (g_mr.bottom - g_mr.top) / S * .72f;
        cw = 216;
        for (;; cw -= 12) {            // smaller cards when there are many
            ch = HEAD + (cw - 2 * SIDE) * .6f + SIDE;
            per = max(1, (int)((room - 8) / cw));
            const int rows = ((int)win.size() + per - 1) / per;
            if ((rows == 1 && win.size() <= (size_t)per) || rows * ch + 8 <= tall || cw <= 120) break;
        }
        per = min(per, (int)win.size());
        const size_t most = (size_t)per * max(1, (int)((tall - 8) / ch));
        if (win.size() > most) win.resize(most);
        const int rows = ((int)win.size() + per - 1) / per;
        names();
        const float W = per * cw + 8, H = rows * ch + 8, mid = a->x + a->w / 2;
        draw();                        // without the name above the icon, which would show through
        if (auto f = SYS("dwmapi.dll", DwmFlush)) f();
        through = true;
        if (!show(W, H, g_mr.left + (int)((mid - W / 2) * S), g_mr.bottom - (int)((barH() + air() + 9 + H) * S), 18, false)) return false;
        pictures();
        return true;
    }
    void drop() { auto off = SYS("dwmapi.dll", DwmUnregisterThumbnail); for (auto t : pic) if (t && off) off(t); pic.clear(); }
    void pictures() {
        drop();
        auto on = SYS("dwmapi.dll", DwmRegisterThumbnail); auto ask = SYS("dwmapi.dll", DwmQueryThumbnailSourceSize); auto set = SYS("dwmapi.dll", DwmUpdateThumbnailProperties);
        const float edge = ceilf(PANE_EDGE * S);
        for (size_t i = 0; i < win.size(); i++) {
            HTHUMBNAIL t = 0;
            SIZE z = {};
            if (wnd && on && ask && set && !IsIconic(win[i]) && SUCCEEDED(on(wnd, win[i], &t)) && SUCCEEDED(ask(t, &z)) && z.cx > 0 && z.cy > 0) {
                const float x = 4 + (i % per) * cw + SIDE, y = 4 + (i / per) * ch + HEAD, w_ = cw - 2 * SIDE, h_ = ch - HEAD - SIDE;
                const float k = min(w_ * S / z.cx, h_ * S / z.cy), tw = z.cx * k, th = z.cy * k, l = edge + x * S + (w_ * S - tw) / 2, u = edge + y * S + (h_ * S - th) / 2;
                DWM_THUMBNAIL_PROPERTIES p = {};
                p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY;
                p.rcDestination = { (LONG)roundf(l), (LONG)roundf(u), (LONG)roundf(l + tw), (LONG)roundf(u + th) };
                p.opacity = 255; p.fVisible = TRUE;
                set(t, &p);
            }
            pic.push_back(t);
        }
    }
    void paint(Surf& s) override {
        App* a = of(app);
        for (int i = 0; i < (int)win.size(); i++) {
            const float x = 4 + (i % per) * cw, y = 4 + (i / per) * ch;
            const bool on = zone(x, y, cw, ch, K_WIN, i), end = zone(x + cw - 30, y + 3, 25, 25, K_END, i);
            const bool front = win[i] == g_front;
            if (front) roundRect(s, x + 2, y + 2, cw - 4, ch - 4, 14, plate(1.1f), ink(.3f));
            if (on || end) { glow.aim(x + 2, y + 2, cw - 4, ch - 4, 14, i); aimed = true; }
            const Surf* p = a ? a->small.p ? &a->small : &a->big : 0;
            if (p && p->p) stretch(s, *p, (x + 10) * S - s.x, (y + 8) * S - s.y, 16 * S);
            TextOpt o; o.size = 12; o.weight = 600;
            text(s, name[i], x + 32, y + 8, cw - 32 - (on || end ? 32 : 10), ink(), o);
            if (on || end) { if (end) circle(s, x + cw - 17.5f, y + 15.5f, 10, 0, { 0xFF453A, 1 }); glassIcon(s, IC_CLOSE, x + cw - 23.5f, y + 9.5f, 12, end ? Col{ 0xFFFFFF, 1 } : ink(.8f)); }
            if (IsIconic(win[i])) {    // Windows has no live picture of these
                const float w_ = cw - 2 * SIDE, h_ = ch - HEAD - SIDE, z = min(44.f, h_ * .42f);
                roundRect(s, x + SIDE, y + HEAD, w_, h_, 9, plate(.9f));
                if (p && p->p) stretch(s, a->big.p ? a->big : *p, (x + cw / 2 - z / 2) * S - s.x, (y + HEAD + h_ / 2 - z / 2 - 9) * S - s.y, z * S);
                o.size = 11; o.weight = 500; o.align = AL_CENTER;
                text(s, L"Minimized", x + SIDE, y + HEAD + h_ / 2 + z / 2 - 3, w_, ink(.75f), o);
            }
        }
    }
    void act(int id, int i) override {
        if (i >= (int)win.size()) return;
        HWND h = win[i];
        if (id == K_END) { PostMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0); return; }  // the app may still ask something; the card goes when the window does
        close();
        focusWin(h);
    }
    void tick() override {             // windows opened, closed, minimized or renamed
        App* a = of(app);
        if (!a || a->win.empty()) { close(); return; }
        bool fresh = a->win.size() != total;
        for (HWND h : win) fresh |= std::find(a->win.begin(), a->win.end(), h) == a->win.end();
        for (size_t i = 0; i < win.size() && i < pic.size(); i++) fresh |= (pic[i] == 0) != (IsIconic(win[i]) != 0);
        if (fresh) { open(app); return; }
        const std::vector<wstr> was = name;
        names();
        if (was != name) redraw();
    }
    void closed() override { drop(); }
};
static Peek g_peek;
static int g_peekNot;                  // this app was just clicked: nothing until the mouse has been elsewhere
static bool peekOpen() { return g_peek.wnd != 0; }
static void peekClose() { if (g_peek.wnd) { g_peek.close(); if (g_dock) animate(); } }
static void peekWatch(POINT p) {
    static int on;
    static ULONGLONG since, off;
    const ULONGLONG now = GetTickCount64();
    const int id = g_hot > 0 && g_hot <= (int)g_apps.size() && !g_apps[g_hot - 1].win.empty() ? g_apps[g_hot - 1].id : 0;
    if (id != on) { on = id; since = now; if (g_peekNot != id) g_peekNot = 0; }
    if (dragging() || g_menus || panelOpen() || !g_want) { peekClose(); return; }
    if (!g_peek.wnd) { off = 0; if (id && id != g_peekNot && now - since >= 380) g_peek.open(id); return; }
    if (id && id != g_peek.app) { if (now - since >= 100) g_peek.open(id); return; }  // on to the next icon
    RECT r;
    GetWindowRect(g_peek.wnd, &r);
    InflateRect(&r, -(int)((PANE_EDGE - 6) * S), -(int)((PANE_EDGE - 6) * S));
    r.bottom = g_mr.bottom - (LONG)((barH() + air() - 4) * S);  // also the gap below it
    if (id || PtInRect(&r, p)) off = 0; else if (!off) off = now; else if (now - off > 220) peekClose();
}

static bool isFiles(const App& a) { return same(a.exe, explorerExe()) && !a.args; }  // the icon of File Explorer, not a shortcut to a folder
static void launch(App& a) {
    if (isFiles(a)) { POINT p; GetCursorPos(&p); filesShow(p, true); return; }  // ours
    a.hop = GetTickCount64();
    animate();
    deskOpen(a.file, 0);
}
static void unpin(int i) {
    App& a = g_apps[i];
    DeskItem d;
    d.path = a.file;
    deskDiscard(d);  // only our own copy of the shortcut
    if (a.win.empty()) { freeApp(a); g_apps.erase(g_apps.begin() + i); }
    else { a.pinned = false; Win w = known(a.win[0]); a.file = w.file; App t = a; g_apps.erase(g_apps.begin() + i); g_apps.push_back(t); }
    savePins();
    draw();
}
static void appMenu(int i, bool onlyWindows) {
    enum { X_NEW = 1, X_PIN, X_END, X_PLACE, X_OLD, X_WIN = 100 };
    const int id = g_apps[i].id;
    std::vector<HWND> win = g_apps[i].win;
    std::vector<MenuItem> m;
    wstr place;
    if (!onlyWindows && g_apps[i].aumid.find(L'!') == wstr::npos) { place = deskTarget(g_apps[i].exe); if (place.empty()) place = deskTarget(g_apps[i].file); }
    for (size_t n = 0; n < win.size() && n < 30; n++) m.push_back({ X_WIN + (int)n, titleOf(win[n]), L"", false, win[n] == g_front });
    if (!onlyWindows) {
        if (!win.empty()) m.push_back({});
        const bool files = isFiles(g_apps[i]);
        m.push_back({ X_NEW, files && filesWnd() ? L"New Tab" : win.empty() ? L"Open" : L"New Window" });
        if (files) m.push_back({ X_OLD, L"Open Windows Explorer" });
        m.push_back({ X_PIN, g_apps[i].pinned ? L"Remove from Dock" : L"Keep in Dock" });
        if (!place.empty()) m.push_back({ X_PLACE, L"Open File Location" });
        if (!win.empty()) { m.push_back({}); m.push_back({ X_END, win.size() > 1 ? L"Close All Windows" : L"Close Window" }); }
    }
    const int c = popup(m, g_apps[i].x + g_apps[i].w / 2);
    for (i = 0; i < (int)g_apps.size() && g_apps[i].id != id; i++);
    if (!c || i == (int)g_apps.size()) return;
    if (c >= X_WIN) focusWin(win[c - X_WIN]);
    else if (c == X_NEW) launch(g_apps[i]);
    else if (c == X_OLD) deskOpen(explorerExe(), 0);
    else if (c == X_PLACE) deskReveal(place);
    else if (c == X_END) for (HWND h : win) PostMessageW(h, WM_SYSCOMMAND, SC_CLOSE, 0);
    else if (g_apps[i].pinned) unpin(i);
    else {
        App a = g_apps[i];
        a.pinned = true;
        g_apps.erase(g_apps.begin() + i);
        size_t at = 0;
        while (at < g_apps.size() && g_apps[at].pinned) at++;
        g_apps.insert(g_apps.begin() + at, a);
        savePins();
        draw();
    }
}
static void leaveMenu(float x, bool all) {
    enum { X_LEAVE = 1, X_CLOSE, X_SET, X_TASKS, X_BIG, X_BOOT, X_FILES, X_MODE = 50, X_SIZE = 100, X_SCREEN = 200 };
    static const struct { const wchar_t* name; int size; } SIZES[] = { { L"Extra Small", 24 }, { L"Small", 30 }, { L"Medium", 42 }, { L"Large", 52 }, { L"Extra Large", 64 } };
    std::vector<MenuItem> m;
    std::vector<HMONITOR> mon;
    const bool boot = all && startupOn();
    if (all) {
        MenuItem size = { 0, g_autoHide || !g_wide ? L"Dock Size" : L"Full Bar Size" }, on = { 0, L"Screens" };
        int best = 0;
        for (int i = 1; i < 5; i++) if (abs(SIZES[i].size - g_size) < abs(SIZES[best].size - g_size)) best = i;
        for (int i = 0; i < 5; i++) size.sub.push_back({ X_SIZE + i, SIZES[i].name, L"", false, i == best });
        EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, RECT*, LPARAM l) -> BOOL { ((std::vector<HMONITOR>*)l)->push_back(m); return TRUE; }, (LPARAM)&mon);
        std::sort(mon.begin(), mon.end(), [](HMONITOR a, HMONITOR b) { return screenBit(a) < screenBit(b); });
        for (size_t i = 0; i < mon.size() && i < 16; i++) {
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(mon[i], &mi);
            int n = 0;
            for (uint32_t b = screenBit(mon[i]); b; b >>= 1) n++;
            if (mon[i] != g_home) on.sub.push_back({ X_SCREEN + (int)i, L"Use on Screen " + std::to_wstring(n ? n : (int)i + 1), L"", false, ours(mon[i]) });
        }
        m = { { X_SET, L"Settings..." }, {} };
        if (on.sub.size() > 3) m.push_back(on); else m.insert(m.end(), on.sub.begin(), on.sub.end());
        if (!on.sub.empty()) m.push_back({});
        MenuItem mode = { 0, L"Dock Style" };
        for (int i = 0; i < 3; i++) mode.sub.push_back({ X_MODE + i, dockModeName(i), L"", false, i == (g_autoHide ? 0 : g_wide ? 2 : 1) });
        m.push_back(mode);
        m.push_back({ X_BIG, L"Enlarge Icons", L"", false, g_magnify });
        m.push_back(size);
        m.push_back({ X_BOOT, L"Start with Windows", L"", false, boot });
        m.push_back({ X_FILES, L"File Explorer" });
        m.push_back({ X_TASKS, L"Task Manager" });
    } else m = { { X_LEAVE, L"Back to Windows Desktop" }, { X_CLOSE, L"Close Portable Desktop" } };  // from the dock these are in the control center
    const int c = popup(m, x);
    if (c >= X_SCREEN && c - X_SCREEN < (int)mon.size()) { PostMessageW(g_main, WM_APP_DOCK, DK_SCREENS, g_screens ^ screenBit(mon[c - X_SCREEN])); return; }
    if (c >= X_MODE && c < X_MODE + 3) { PostMessageW(g_main, WM_APP_DOCK, DK_PIN, 1 + c - X_MODE); return; }
    if (c >= X_SIZE && c < X_SIZE + 5) { PostMessageW(g_main, WM_APP_DOCK, DK_SIZE, SIZES[c - X_SIZE].size); return; }
    switch (c) {
    case X_BIG: PostMessageW(g_main, WM_APP_DOCK, DK_MAGNIFY, 0); break;
    case X_BOOT: startupSet(!boot); break;
    case X_LEAVE: PostMessageW(g_main, WM_APP_DOCK, DK_LEAVE, 0); break;
    case X_CLOSE: PostMessageW(g_main, WM_APP_DOCK, DK_CLOSE, 0); break;
    case X_SET: settings(); break;
    case X_FILES: { POINT p; GetCursorPos(&p); filesShow(p); break; }
    case X_TASKS: { POINT p; GetCursorPos(&p); tasksShow(p); break; }
    }
}

static void panel(int which, float x) {
    peekClose();
    if (!panelOpen()) quiet();
    panelToggle(which, { g_mr.left + (int)(x * S), g_mr.bottom - (int)((barH() + air() + 8) * S) });
    if (g_dock) hold(true);
}
static RECT onScreen(float x, float w) {
    const LONG mid = g_mr.bottom - (LONG)((air() + barH() / 2) * S), l = g_mr.left + (LONG)(x * S), r = (LONG)(12 * S);
    return { l, mid - r, l + (LONG)(w * S), mid + r };
}
static bool trayTap(int i, int button) {
    i -= 1 + (int)g_apps.size() + U_COUNT;
    if (i < 0 || i >= (int)g_tray.size()) return false;
    trayPlace(g_tray[i].id, onScreen(g_trayX + i * TRAY, TRAY));
    trayClick(g_tray[i].id, button);
    return true;
}
static const TrayItem* trayOf(int id) { for (auto& t : g_tray) if (t.id == id) return &t; return 0; }
static void trayDrop(bool move) {  // the drag is over
    const int id = g_trayDrag;
    if (!id) return;
    g_trayDrag = 0;
    glassCarry(0, {});
    if (move && g_trayOut) trayMove(id, false);
    g_trayOut = false;
    animate();
}
bool dockTrayOver(POINT p, bool show) {
    const bool in = g_dock && PtInRect(&g_mr, p) && p.y >= g_mr.bottom - (barH() + air()) * S;
    if (g_lure != (in && show)) { g_lure = in && show; if (g_dock) { g_redraw = true; animate(); } }
    return in;
}
static void readTray() {
    g_rev++;
    for (auto& t : g_tray) t.img.release();
    g_tray.clear();
    for (auto& t : trayItems((int)roundf(16 * S))) if (t.front) g_tray.push_back(t); else t.img.release();
    if (g_hot > (int)g_apps.size() + U_COUNT) g_hot = -1;
    draw();
    trayPlace(0, onScreen(g_ux[U_TRAY], UTIL));
    panelTray();
}
static void click(int i) {
    if (i == 0) { panel(PN_START, (g_rest0 + g_rest1) / 2); return; }
    if (i <= (int)g_apps.size()) {
        App& a = g_apps[i - 1];
        a.flash = false;
        if (a.win.empty()) { if (!a.hop) launch(a); }
        else if (a.win.size() > 1) { if ((!g_peek.wnd || g_peek.app != a.id) && !g_peek.open(a.id)) appMenu(i - 1, true); return; }
        else if (a.win[0] == g_front && !IsIconic(g_front) && !g_raised) putAway(a.win[0]);
        else focusWin(a.win[0]);
        g_peekNot = g_apps[i - 1].id;
        peekClose();
        return;
    }
    if (trayTap(i, TR_LEFT)) return;
    switch (i - 1 - (int)g_apps.size()) {
    case U_TRAY: panel(PN_TRAY, g_ux[U_TRAY] + UTIL / 2); break;
    case U_QUICK: panel(PN_QUICK, g_ux[U_QUICK] + utilW(U_QUICK) / 2); break;
    case U_CLOCK: panel(PN_CLOCK, g_ux[U_CLOCK] + g_clockW / 2); break;
    }
}

bool dockShowApp(const wstr& id, const wstr& name) {
    struct Ask { const wstr &id, &name; HWND best; int rank; } q = { id, name, 0, 0 };
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
    EnumWindows([](HWND h, LPARAM l) -> BOOL {  // front to back: the last one used counts
        Ask& q = *(Ask*)l;
        if (!appWindow(h)) return TRUE;
        const Win w = known(h);
        const wstr file = deskName(w.exe);
        const int r = !q.id.empty() && (same(w.aumid, q.id) || same(w.exe, q.id)) ? 3 : q.name.empty() ? 0 : same(w.name, q.name) ? 2 : same(file, q.name) ? 1 : 0;
        if (r > q.rank) { q.rank = r; q.best = h; }
        return r < 3;
    }, (LPARAM)&q);
    if (q.best) { if (g_dock) focusWin(q.best); else { if (IsIconic(q.best)) ShowWindowAsync(q.best, SW_RESTORE); if (!SetForegroundWindow(q.best)) SwitchToThisWindow(q.best, TRUE); } return true; }
    if (!id.empty()) {
        const wstr file = L"shell:AppsFolder\\" + id;
        if (!storeName(file).empty()) { deskOpen(file, 0); return true; }
        if (id.size() > 3 && id[1] == L':' && GetFileAttributesW(id.c_str()) != INVALID_FILE_ATTRIBUTES) { deskOpen(id, 0); return true; }
    }
    return panelRun(name);
}
void dockAsk() { if (g_dock) leaveMenu((g_x0 + g_x1) / 2, false); }

static bool tellTime() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t a[64] = L"", b[64] = L"";
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &t, 0, a, 64);
    GetDateFormatEx(L"en-US", 0, &t, L"ddd d MMM", b, 64, 0);
    if (g_time == a && g_date == b) return false;
    g_time = a; g_date = b;
    return true;
}

static LRESULT CALLBACK dockProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_shellMsg && m) {
        const int c = (int)w & 0xFF;
        if (w == (HSHELL_REDRAW | HSHELL_HIGHBIT)) for (auto& a : g_apps) if ((HWND)l != g_front && std::find(a.win.begin(), a.win.end(), (HWND)l) != a.win.end() && !a.flash) { a.flash = true; a.hop = GetTickCount64(); animate(); }
        if (c != HSHELL_GETMINRECT) SetTimer(h, TD_SCAN, 60, 0);
        return 0;
    }
    if (m == g_taskbarMsg && m) { if (trayReal() != g_real) { g_taken = false; g_hid.clear(); unclaimAll(); hideTaskbar(); hookTaskbar(); } return 0; }  // Explorer was restarted; when it was not, this is our own call for the tray icons
    switch (m) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DOCK_TRAY: SetTimer(h, TD_TRAY, 100, 0); return 0;
    case WM_APP_ICON: {
        DeskIcon* r = (DeskIcon*)l;
        const int small = (int)roundf(g_size * S), big = (int)roundf(g_size * MAG * S);
        for (auto& a : g_apps) if (a.id == r->id && (r->size == small || r->size == big)) { Surf& t = r->size == small ? a.small : a.big; t.release(); t = r->img; r->img = Surf(); glassEdge(t); g_rev++; draw(); break; }
        r->img.release();
        delete r;
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        hold(true);
        if (g_menus) return 0;
        const float x = GET_X_LPARAM(l) / S, y = GET_Y_LPARAM(l) / S;
        if (g_down > 0 && g_down <= (int)g_apps.size() && g_apps[g_down - 1].pinned && g_drag < 0 && fabsf(x - g_downX) > 8) { g_drag = g_down - 1; g_hot = -1; }
        const int tr = g_down - 1 - (int)g_apps.size() - U_COUNT;
        if (!g_trayDrag && tr >= 0 && tr < (int)g_tray.size() && fabsf(x - g_downX) + fabsf(y - g_downY) > 8) { g_trayDrag = g_tray[tr].id; g_hot = -1; g_mouse = -1; }
        if (g_trayDrag) {  // to the arrow, or up out of the dock: hidden from now on
            const TrayItem* it = trayOf(g_trayDrag);
            if (!it) { trayDrop(false); g_down = -1; return 0; }
            POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
            ClientToScreen(h, &p);
            g_trayOut = p.y < g_mr.bottom - (barH() + air() + 4) * S || (x >= g_ux[U_TRAY] && x < g_ux[U_TRAY] + UTIL);
            glassCarry(&it->img, p);
            g_redraw = true;
            animate();
            return 0;
        }
        if (g_drag >= 0) {
            g_mouse = x;
            for (int i = 0; i < (int)g_apps.size() && g_apps[i].pinned; i++) if (i != g_drag && fabsf(x - g_apps[i].mid) < unit() * .4f) { App a = g_apps[g_drag]; g_apps.erase(g_apps.begin() + g_drag); g_apps.insert(g_apps.begin() + i, a); g_drag = i; break; }
            animate();
            return 0;
        }
        const int was = g_hot;
        const float mw = g_mouse;
        g_hot = hit(x, y);
        g_mouse = g_hot >= 0 && g_hot <= (int)g_apps.size() ? x : -1;
        if (g_mouse < 0 && g_amp > 0) g_mouse = -1;
        if (was != g_hot || mw != g_mouse) animate();
        return 0;
    }
    case WM_MOUSELEAVE: if (!dragging()) { g_hot = -1; g_mouse = -1; animate(); } return 0;
    case WM_LBUTTONDOWN:
        g_down = hit(GET_X_LPARAM(l) / S, GET_Y_LPARAM(l) / S);
        { const int u = g_down - 1 - (int)g_apps.size(), o = panelOpen(); if (o && o != (g_down == 0 ? PN_START : u == U_QUICK ? PN_QUICK : u == U_CLOCK ? PN_CLOCK : u == U_TRAY ? PN_TRAY : PN_NONE)) panelClose(); }
        g_downX = GET_X_LPARAM(l) / S; g_downY = GET_Y_LPARAM(l) / S; SetCapture(h); return 0;
    case WM_LBUTTONUP: {
        const int d = g_down, drag = g_drag;
        g_down = g_drag = -1;
        if (g_trayDrag) { trayDrop(true); ReleaseCapture(); return 0; }
        ReleaseCapture();
        if (drag >= 0) { savePins(); g_mouse = -1; animate(); }
        else if (d >= 0 && d == hit(GET_X_LPARAM(l) / S, GET_Y_LPARAM(l) / S)) click(d);
        return 0;
    }
    case WM_CAPTURECHANGED: trayDrop(false); if (g_drag >= 0) { g_drag = -1; g_mouse = -1; animate(); } g_down = -1; return 0;
    case WM_MBUTTONUP: { int i = hit(GET_X_LPARAM(l) / S, GET_Y_LPARAM(l) / S); if (i > 0 && i <= (int)g_apps.size()) launch(g_apps[i - 1]); else if (i > 0) trayTap(i, TR_MIDDLE); return 0; }
    case WM_RBUTTONUP: {
        const float x = GET_X_LPARAM(l) / S;
        const int i = hit(x, GET_Y_LPARAM(l) / S);
        if (i > 0 && i <= (int)g_apps.size()) appMenu(i - 1, false); else if (i <= 0 || !trayTap(i, TR_RIGHT)) leaveMenu(x, true);
        return 0;
    }
    case WM_SETCURSOR: SetCursor(LoadCursorW(0, g_hot >= 0 ? IDC_HAND : IDC_ARROW)); return TRUE;
    case WM_DROPFILES: {
        auto query = SYS("shell32.dll", DragQueryFileW);
        const UINT n = query((HDROP)w, 0xFFFFFFFF, 0, 0);
        for (UINT i = 0; i < n; i++) { wchar_t f[1024] = L""; if (query((HDROP)w, i, f, 1024)) dockPin(f); }
        SYS("shell32.dll", DragFinish)((HDROP)w);
        return 0;
    }
    case WM_TIMER:
        if (w == TD_ANIM) anim();
        if (w == TD_WATCH) watch();
        if (w == TD_BAR) barFollow();
        if (w == TD_TRAY) { KillTimer(h, TD_TRAY); readTray(); }
        if (w == TD_SCAN) { KillTimer(h, TD_SCAN); scan(); checkFront(); }
        if (w == TD_TICK) {
            const bool had = g_taken;
            hideTaskbar();
            if (!had && g_taken) hookTaskbar();  // Windows was still starting when we did
            scan();
            checkFront();
            if (tellTime()) draw();
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ================================================================ on and off
void dockInit(const wstr& dir) { g_dir = dir; repair(dir); trayInit(dir); }

static void place() {
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(g_mon, &mi);
    g_mr = mi.rcMonitor;
    g_snap = false;
    g_back.release();
}
void dockEnter(HWND desktop, HMONITOR on) {
    if (g_dock) return;
    g_main = desktop; g_mon = g_home = on;
    place();
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
    WNDCLASSW c = {};
    c.lpfnWndProc = dockProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Dock";
    RegisterClassW(&c);
    g_shellMsg = RegisterWindowMessageW(L"SHELLHOOK");
    g_taskbarMsg = RegisterWindowMessageW(L"TaskbarCreated");
    g_dock = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, c.lpszClassName, L"Dock", WS_POPUP, g_mr.left, g_mr.bottom - 100, 100, 100, 0, 0, c.hInstance, 0);
    if (!g_dock) return;
    startGuard();
    g_raised = g_hidden = g_taken = g_want = g_held = g_snap = false;
    g_shown = 0; g_menus = 0; g_barTo = g_over = false; g_bar = 0;
    g_front = g_full = 0; g_hot = g_down = g_drag = -1; g_mouse = -1; g_amp = 0; g_last = 0; g_trayDrag = 0; g_trayOut = g_lure = false;
    loadPins();
    for (auto& a : g_apps) askIcons(a);
    tellTime();
    hideTaskbar();
    hookTaskbar();
    RegisterShellHookWindow(g_dock);
    g_hookFront = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0, onFront, 0, 0, WINEVENT_OUTOFCONTEXT);
    auto drops = SYS("shell32.dll", DragAcceptFiles);
    if (drops) drops(g_dock, TRUE);
    scan();
    trayStart(g_dock, WM_DOCK_TRAY, { g_mr.left, g_mr.bottom - (LONG)(dockRoom() * S), g_mr.right, g_mr.bottom });
    draw();
    decide();
    SetTimer(g_dock, TD_TICK, 1000, 0);
    SetTimer(g_dock, TD_WATCH, 250, 0);
    panelWarm(g_mon);
}
void dockLeave() {
    if (!g_dock) return;
    peekClose();
    panelClose();
    islandClose();
    dropFloors();
    dropSides();
    if (g_hookFront) UnhookWinEvent(g_hookFront);
    if (g_hookShow) UnhookWinEvent(g_hookShow);
    g_hookFront = g_hookShow = 0;
    DeregisterShellHookWindow(g_dock);
    trayStop();
    for (auto& t : g_tray) t.img.release();
    g_tray.clear();
    HWND w = g_dock;
    liveClose(g_live); g_through = false; g_liveNo = 0;
    g_dock = 0; g_taken = g_raised = false; g_hid.clear();
    DestroyWindow(w);
    dockEmergency();
    for (size_t i = g_apps.size(); i--;) { freeApp(g_apps[i]); g_apps[i].win.clear(); if (!g_apps[i].pinned) g_apps.erase(g_apps.begin() + i); }
    g_wins.clear();
    g_back.release(); g_seen.release(); g_sheet.release();
    if (g_bmp) DeleteObject(g_bmp);
    if (g_dc) DeleteDC(g_dc);
    g_bmp = 0; g_dc = 0; g_s = Surf();
}
void dockLook(int size, bool magnify, bool hide, bool bar, uint32_t screens) {
    if (size == g_sized && size == g_size && magnify == g_magnify && hide == g_autoHide && bar == g_wide && screens == g_screens) return;
    const bool icons = size != g_sized || magnify != g_magnify;
    g_size = g_sized = size; g_magnify = magnify; g_autoHide = hide; g_wide = bar; g_screens = screens;
    if (!g_dock) return;
    peekClose();
    dropSides();                       // made again below, as they have to be now
    if (g_mon != g_home && ((icons && g_autoHide) || !ours(g_mon))) { moveTo(g_home); g_want = true; g_shown = 1; toTop(SWP_SHOWWINDOW); }  // its background can only be read while it is away
    if (icons || !g_autoHide) { g_snap = false; g_back.release(); }
    if (icons) for (auto& a : g_apps) askIcons(a);  // the old pictures stay until the new ones are there
    if (g_taken) hideTaskbar();
    if (g_barTo) shine();
    draw();
    decide();
    sides(true);
    floors();
}
void dockGlass() {
    if (!g_dock) return;
    liveFresh(g_live);
    draw();
    for (Side* o : g_sides) with(*o, [] { liveFresh(g_live); draw(); });
}
void dockTry(int size) {
    if (!g_dock || size == g_size) return;
    g_size = size;
    g_back.release();
    if (g_barTo) shine();
    draw();
    for (Side* o : g_sides) o->back.release();
    sides(false);
}
void dockMoved() {
    if (!g_dock) return;
    peekClose();
    islandClose();                     // made again in the new size
    dropFloors();
    dropSides();
    g_mon = g_home = MonitorFromWindow(g_main, MONITOR_DEFAULTTOPRIMARY);
    place();
    for (auto& a : g_apps) { freeApp(a); askIcons(a); }
    if (g_taken) hideTaskbar();
    readTray();
    decide();
    sides(true);
    panelWarm(g_mon);
}
void dockRepaint() {
    if (g_dock && !g_snap) { g_back.release(); draw(); }
    for (Side* o : g_sides) with(*o, [] { g_back.release(); draw(); });
}
static bool pinned() {  // the last pin is new
    size_t at = 0;
    while (at < g_apps.size() && g_apps[at].pinned) at++;
    askIcons(g_apps[at - 1]);
    for (auto& a : g_apps) a.win.clear();  // an app that is already open moves to its new pin
    savePins();
    scan();
    draw();
    return true;
}
static const wchar_t STORE[] = L"shell:AppsFolder\\";
bool dockPin(const wstr& file) {
    const size_t n = ARRAYSIZE(STORE) - 1;
    if (!_wcsnicmp(file.c_str(), STORE, n)) return dockPinApp(file, storeName(file), file.substr(n));
    return addPin(file, true) && pinned();
}
// An app from the list of installed apps. For ordinary programs the list also knows the exe, which is how their windows are recognized.
bool dockPinApp(const wstr& file, const wstr& name, const wstr& aumid) {
    static const GUID item2 = { 0x7e9fb0d3, 0x919f, 0x4307, { 0xab, 0x2e, 0x9b, 0x18, 0x60, 0x31, 0x0c, 0x93 } };
    static const PROPERTYKEY target = { { 0xB9B4B3FC, 0x2B51, 0x4A42, { 0xB5, 0xD8, 0x32, 0x41, 0x46, 0xAF, 0xCF, 0x25 } }, 2 }, arguments = { { 0x436F2667, 0x14E2, 0x4FEB, { 0xB3, 0x0A, 0x14, 0x6C, 0x53, 0xB5, 0xB6, 0x74 } }, 100 };
    App a;
    a.file = file; a.aumid = aumid; a.name = name.empty() ? L"App" : name;
    IShellItem2* i = 0;
    auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
    if (parse && SUCCEEDED(parse(file.c_str(), 0, item2, (void**)&i)) && i) {
        LPWSTR v = 0;
        if (SUCCEEDED(i->GetString(target, &v)) && v) { a.exe = v; SYS("ole32.dll", CoTaskMemFree)(v); }
        v = 0;
        if (SUCCEEDED(i->GetString(arguments, &v)) && v) { a.args = v[0] != 0; SYS("ole32.dll", CoTaskMemFree)(v); }
        i->Release();
    }
    for (auto& b : g_apps) if (b.pinned && (same(b.file, a.file) || (!a.aumid.empty() && same(b.aumid, a.aumid)) || (!a.args && !b.args && !a.exe.empty() && same(a.exe, b.exe)))) return false;
    a.pinned = true;
    a.id = g_nextId++;
    size_t at = 0;
    while (at < g_apps.size() && g_apps[at].pinned) at++;
    g_apps.insert(g_apps.begin() + at, a);
    return pinned();
}
