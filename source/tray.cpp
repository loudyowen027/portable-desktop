// Portable Desktop - the tray icons. Programs hand their icon to the first window of the class Shell_TrayWnd. While the dock
// is there, that is a hidden window of ours: it passes everything on to the taskbar of Windows and keeps a copy of the icons.
// Nothing is loaded into other programs, and when we go, Windows still has every icon.
#include "tray.h"
#include <shellapi.h>
#include <algorithm>
using std::min; using std::max;

#pragma pack(push, 4)
struct Nid {                                   // NOTIFYICONDATAW as it travels: handles take 32 bits
    DWORD cbSize, hWnd; UINT uID, uFlags, uCallbackMessage; DWORD hIcon;
    WCHAR szTip[128];
    DWORD dwState, dwStateMask;
    WCHAR szInfo[256];
    UINT uVersion;
    WCHAR szInfoTitle[64];
    DWORD dwInfoFlags;
    GUID guidItem;
    DWORD hBalloonIcon;
};
struct Packet { DWORD sign, msg; Nid n; };
struct Where { DWORD sign, msg, cbSize, pad, hWnd; UINT uID; GUID guid; };
#pragma pack(pop)
static const DWORD SIGN = 0x34753423;

struct Icon {
    int id; HWND wnd; DWORD pid; UINT uid, msg, version;
    GUID guid; bool byGuid, hidden, front;
    HICON pic;
    wstr tip, exe;
    RECT at;
};
static SRWLOCK g_lock = SRWLOCK_INIT;
static std::vector<Icon> g_icons;
static RECT g_at;
static HWND g_host, g_tell;
static UINT g_msg;
static int g_nextId = 1;
static HANDLE g_thread;
struct Locked { Locked() { AcquireSRWLockExclusive(&g_lock); } ~Locked() { ReleaseSRWLockExclusive(&g_lock); } };

HWND trayReal() {
    const DWORD me = GetCurrentProcessId();
    for (HWND t = 0; (t = FindWindowExW(0, t, L"Shell_TrayWnd", 0)) != 0;) { DWORD pid = 0; GetWindowThreadProcessId(t, &pid); if (pid != me) return t; }
    return 0;
}
static HWND handle(DWORD h) { return (HWND)(LONG_PTR)(LONG)h; }
static void tell() { if (g_tell) PostMessageW(g_tell, g_msg, 0, 0); }

// Volume, network and battery of Windows: the Control Center has them.
static bool ours(const GUID& g) { return g.Data1 >= 0x7820AE73 && g.Data1 <= 0x7820AE75 && g.Data2 == 0x23E3 && g.Data3 == 0x4229; }

static wstr exeOf(DWORD pid) {
    wchar_t b[1024] = L"";
    DWORD n = 1024;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) { if (!QueryFullProcessImageNameW(p, 0, b, &n)) b[0] = 0; CloseHandle(p); }
    return b;
}
static bool inView(const Icon& i) {            // Settings > Personalization > Taskbar > Other system tray icons
    auto open = SYS("advapi32.dll", RegOpenKeyExW); auto next = SYS("advapi32.dll", RegEnumKeyExW); auto get = SYS("advapi32.dll", RegGetValueW); auto shut = SYS("advapi32.dll", RegCloseKey);
    HKEY k = 0;
    if (i.exe.empty() || !open || !next || !get || !shut || open(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    bool yes = false;
    wchar_t name[128], path[1024], guid[64], mine[64] = L"";
    if (i.byGuid) if (auto str = SYS("ole32.dll", StringFromGUID2)) str(i.guid, mine, 64);
    for (DWORD n = 0; !yes; n++) {
        DWORD z = 128, on = 0, uid = 0;
        if (next(k, n, name, &z, 0, 0, 0, 0) != ERROR_SUCCESS) break;
        z = sizeof on;
        if (get(k, name, L"IsPromoted", RRF_RT_REG_DWORD, 0, &on, &z) != ERROR_SUCCESS || !on) continue;
        z = sizeof path;
        if (get(k, name, L"ExecutablePath", RRF_RT_REG_SZ, 0, path, &z) != ERROR_SUCCESS) continue;
        const wchar_t* tail = path[0] == L'{' && wcschr(path, L'}') ? wcschr(path, L'}') + 1 : path;  // {known folder}\rest
        const size_t t = wcslen(tail);
        if (t < 3 || t > i.exe.size() || _wcsicmp(i.exe.c_str() + i.exe.size() - t, tail)) continue;
        z = sizeof guid;
        if (i.byGuid) yes = get(k, name, L"IconGuid", RRF_RT_REG_SZ, 0, guid, &z) == ERROR_SUCCESS && !_wcsicmp(guid, mine);
        else { z = sizeof uid; yes = get(k, name, L"UID", RRF_RT_REG_DWORD, 0, &uid, &z) == ERROR_SUCCESS && uid == i.uid; }
    }
    shut(k);
    return yes;
}

// Where the user put an icon here. It counts before what Windows says, whose own setting stays as it is.
struct Own { std::string key; bool front; };
static std::vector<Own> g_own;                 // under g_lock, as the icons
static wstr g_file;
static std::string keyOf(const Icon& i) {      // without the folder: some programs move with every update
    wchar_t id[64] = L"";
    if (i.byGuid) { if (auto str = SYS("ole32.dll", StringFromGUID2)) str(i.guid, id, 64); } else wsprintfW(id, L"%u", i.uid);
    wstr exe = i.exe.substr(i.exe.find_last_of(L'\\') + 1);
    CharLowerW(&exe[0]);
    return utf8(exe + L"|" + id);
}
static bool stands(const Icon& i, bool windows) { const std::string k = keyOf(i); for (auto& o : g_own) if (o.key == k) return o.front; return windows; }
void trayInit(const wstr& dir) {
    g_file = dir + L"\\tray.ini";
    const std::string t = readFile(g_file);
    for (size_t a = 0, b; a < t.size(); a = b + 1) {
        b = min(t.find('\n', a), t.size());
        std::string l = t.substr(a, b - a);
        while (!l.empty() && l.back() == '\r') l.pop_back();
        if (!l.compare(0, 5, "dock=")) g_own.push_back({ l.substr(5), true }); else if (!l.compare(0, 7, "hidden=")) g_own.push_back({ l.substr(7), false });
    }
}
void trayMove(int id, bool front) {
    std::string out;
    {
        Locked l;
        for (auto& i : g_icons) if (i.id == id) {
            const std::string k = keyOf(i);
            g_own.erase(std::remove_if(g_own.begin(), g_own.end(), [&](const Own& o) { return o.key == k; }), g_own.end());
            g_own.push_back({ k, front });
            i.front = front;
        }
        for (auto& o : g_own) out += (o.front ? "dock=" : "hidden=") + o.key + "\r\n";
    }
    writeFile(g_file, out);
    tell();
}

static int find(HWND w, UINT uid, const GUID& g, bool byGuid) {
    for (int i = 0; i < (int)g_icons.size(); i++) if (byGuid && g_icons[i].byGuid ? !memcmp(&g_icons[i].guid, &g, sizeof g) : g_icons[i].wnd == w && g_icons[i].uid == uid) return i;
    return -1;
}
static bool take(DWORD msg, const Nid& n) {    // true = we know this icon now
    const HWND w = handle(n.hWnd);
    const bool byGuid = (n.uFlags & NIF_GUID) != 0;
    if (byGuid && ours(n.guidItem)) return false;
    Icon fresh = {};
    if (msg == NIM_ADD || msg == NIM_MODIFY) {  // the slow part, before the list is locked
        if (!IsWindow(w)) return false;
        fresh.wnd = w; fresh.uid = n.uID; fresh.byGuid = byGuid; fresh.guid = n.guidItem;
        GetWindowThreadProcessId(w, &fresh.pid);
    }
    bool known;
    { Locked l; known = find(w, n.uID, n.guidItem, byGuid) >= 0; }
    if (!known) {
        // One that was there before us shows up with its next change, when that says enough.
        if (msg != NIM_ADD && (msg != NIM_MODIFY || (n.uFlags & (NIF_MESSAGE | NIF_ICON)) != (NIF_MESSAGE | NIF_ICON))) return false;
        fresh.exe = exeOf(fresh.pid);
        fresh.front = inView(fresh);
    }
    Locked l;
    int i = find(w, n.uID, n.guidItem, byGuid);
    if (msg == NIM_DELETE) {
        if (i < 0) return false;
        if (g_icons[i].pic) DestroyIcon(g_icons[i].pic);
        g_icons.erase(g_icons.begin() + i);
        return true;
    }
    if (msg == NIM_SETVERSION) { if (i >= 0) g_icons[i].version = n.uVersion; return i >= 0; }
    if (msg != NIM_ADD && msg != NIM_MODIFY) return i >= 0;
    if (i < 0) {
        if (known) return false;
        fresh.id = g_nextId++;
        fresh.front = stands(fresh, fresh.front);
        g_icons.push_back(fresh);
        i = (int)g_icons.size() - 1;
    }
    Icon& o = g_icons[i];
    o.wnd = w; o.uid = n.uID; o.pid = fresh.pid;
    if (msg == NIM_ADD) o.version = 0;
    if (n.uFlags & NIF_MESSAGE) o.msg = n.uCallbackMessage;
    if (n.uFlags & NIF_TIP) { o.tip.assign(n.szTip, wcsnlen(n.szTip, 128)); for (auto& c : o.tip) if (c < 32) c = ' '; }
    if (n.uFlags & NIF_STATE && n.dwStateMask & NIS_HIDDEN) o.hidden = (n.dwState & NIS_HIDDEN) != 0;
    if (n.uFlags & NIF_ICON) {                 // the program may destroy its own at once
        HICON c = n.hIcon ? CopyIcon((HICON)handle(n.hIcon)) : 0;
        if (o.pic) DestroyIcon(o.pic);
        o.pic = c;
    }
    return true;
}
static void sweep() {                          // programs that ended without a word
    static int turn;
    const bool look = ++turn % 15 == 0;
    std::vector<Icon> now;
    { Locked l; now = g_icons; }
    bool changed = false;
    for (auto& i : now) {
        const bool gone = !IsWindow(i.wnd);
        bool front = look && !gone ? inView(i) : i.front;
        Locked l;
        front = stands(i, front);
        for (size_t k = 0; k < g_icons.size(); k++) if (g_icons[k].id == i.id) {
            if (gone) { if (g_icons[k].pic) DestroyIcon(g_icons[k].pic); g_icons.erase(g_icons.begin() + k); } else if (g_icons[k].front == front) break; else g_icons[k].front = front;
            changed = true;
            break;
        }
    }
    if (changed) tell();
}

static LRESULT pass(UINT m, WPARAM w, LPARAM l) {
    DWORD_PTR r = 0;
    HWND t = trayReal();
    return t && SendMessageTimeoutW(t, m, w, l, SMTO_ABORTIFHUNG, 3000, &r) ? (LRESULT)r : 0;
}
static LRESULT CALLBACK hostProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COPYDATA: {
        const COPYDATASTRUCT* c = (const COPYDATASTRUCT*)l;
        if (!c || !c->lpData) return 0;
        if (c->dwData == 3 && c->cbData >= sizeof(Where)) {  // where is this icon? A program wants to open something beside it
            const Where* a = (const Where*)c->lpData;
            static const GUID none = {};
            const bool byGuid = memcmp(&a->guid, &none, sizeof none) != 0;
            Locked k;
            const int i = find(handle(a->hWnd), a->uID, a->guid, byGuid);
            if (i >= 0 && (a->msg == 1 || a->msg == 2)) {
                const RECT& r = IsRectEmpty(&g_icons[i].at) ? g_at : g_icons[i].at;
                return a->msg == 1 ? MAKELRESULT(r.left, r.top) : MAKELRESULT(r.right - r.left, r.bottom - r.top);
            }
        }
        LRESULT r = pass(m, w, l);
        if (c->dwData != 1 || c->cbData < 8 + FIELD_OFFSET(Nid, szTip)) return r;
        Packet p = {};
        memcpy(&p, c->lpData, min((size_t)c->cbData, sizeof p));
        if (p.sign != SIGN || !take(p.msg, p.n)) return r;
        tell();
        if (p.msg == NIM_ADD && !r) {          // Windows had it already: then it is a change there
            std::vector<char> b((const char*)c->lpData, (const char*)c->lpData + c->cbData);
            ((Packet*)b.data())->msg = NIM_MODIFY;
            COPYDATASTRUCT d = { 1, c->cbData, b.data() };
            pass(m, w, (LPARAM)&d);
        }
        return p.msg == NIM_ADD ? TRUE : r;
    }
    case WM_TIMER:
        if (FindWindowW(L"Shell_TrayWnd", 0) != h) SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        sweep();
        return 0;
    case WM_CLOSE: if (w == 1) DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_COMMAND: return pass(m, w, l);
    }
    if (m >= WM_USER && m < 0xC000) return pass(m, w, l);  // meant for the real one
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI hostThread(void* ready) {
    WNDCLASSW c = {};
    c.lpfnWndProc = hostProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = L"Shell_TrayWnd";
    RegisterClassW(&c);
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"", WS_POPUP, g_at.left, g_at.top, g_at.right - g_at.left, g_at.bottom - g_at.top, 0, 0, c.hInstance, 0);
    g_host = h;
    SetEvent((HANDLE)ready);
    if (!h) return 0;
    if (auto allow = SYS("user32.dll", ChangeWindowMessageFilterEx)) allow(h, WM_COPYDATA, MSGFLT_ALLOW, 0);  // also from programs with fewer rights
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    SetTimer(h, 1, 1000, 0);
    SendNotifyMessageW(HWND_BROADCAST, RegisterWindowMessageW(L"TaskbarCreated"), 0, 0);  // every program hands in its icon again
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0) DispatchMessageW(&m);
    UnregisterClassW(L"Shell_TrayWnd", GetModuleHandleW(0));
    return 0;
}

void trayStart(HWND to, UINT msg, const RECT& at) {
    if (g_thread) return;
    g_tell = to; g_msg = msg; g_at = at;
    HANDLE ready = CreateEventW(0, TRUE, FALSE, 0);
    g_thread = CreateThread(0, 0, hostThread, ready, 0, 0);
    if (g_thread) WaitForSingleObject(ready, 5000);
    CloseHandle(ready);
}
void trayStop() {
    if (!g_thread) return;
    g_tell = 0;
    if (g_host) PostMessageW(g_host, WM_CLOSE, 1, 0);
    WaitForSingleObject(g_thread, 4000);
    CloseHandle(g_thread);
    g_thread = 0; g_host = 0;
    Locked l;
    for (auto& i : g_icons) if (i.pic) DestroyIcon(i.pic);
    g_icons.clear();
}
void trayPlace(int id, const RECT& at) {
    Locked l;
    if (!id) g_at = at;
    for (auto& i : g_icons) if (i.id == id) i.at = at; else if (!id) i.at = {};
}

static Surf picture(HICON ic, int size) {
    Surf o;
    ICONINFO f = {};
    if (!ic || !GetIconInfo(ic, &f)) return o;
    BITMAP m = {};
    GetObjectW(f.hbmColor ? f.hbmColor : f.hbmMask, sizeof m, &m);
    const int w = m.bmWidth, h = f.hbmColor ? m.bmHeight : m.bmHeight / 2;
    if (w > 0 && h > 0 && w <= 1024 && h <= 1024) {
        std::vector<uint32_t> px((size_t)w * h), mask((size_t)w * m.bmHeight);
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -m.bmHeight; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        HDC dc = GetDC(0);
        GetDIBits(dc, f.hbmMask, 0, m.bmHeight, mask.data(), &bi, DIB_RGB_COLORS);
        if (f.hbmColor) GetDIBits(dc, f.hbmColor, 0, h, px.data(), &bi, DIB_RGB_COLORS);
        else for (size_t i = 0; i < px.size(); i++) px[i] = mask[px.size() + i] & 0xFFFFFF;
        ReleaseDC(0, dc);
        bool alpha = false;
        for (uint32_t c : px) alpha |= (c >> 24) != 0;
        for (size_t i = 0; i < px.size(); i++) {
            uint32_t c = px[i], a = alpha ? c >> 24 : (mask[i] & 0xFFFFFF) ? 0 : 255;
            px[i] = (a << 24) | (((c >> 16) & 255) * a / 255) << 16 | (((c >> 8) & 255) * a / 255) << 8 | ((c & 255) * a / 255);
        }
        const float k = max(1.f, max(w, h) / (float)size);  // small ones stay sharp
        const int W = max(1, (int)(w / k + .5f)), H = max(1, (int)(h / k + .5f));
        o.alloc(0, 0, W, H);
        if (o.p) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {  // average of what falls into this pixel
            const float x0 = x * (float)w / W, x1 = (x + 1) * (float)w / W, y0 = y * (float)h / H, y1 = (y + 1) * (float)h / H;
            float t[4] = {}, all = 0;
            for (int v = (int)y0; v < h && v < y1; v++) for (int u = (int)x0; u < w && u < x1; u++) {
                const float q = (min(x1, u + 1.f) - max(x0, (float)u)) * (min(y1, v + 1.f) - max(y0, (float)v));
                if (q <= 0) continue;
                all += q;
                for (int n = 0; n < 4; n++) t[n] += ((px[(size_t)v * w + u] >> (n * 8)) & 255) * q;
            }
            uint32_t c = 0;
            for (int n = 0; n < 4; n++) c |= (uint32_t)min(255.f, t[n] / max(all, .0001f) + .5f) << (n * 8);
            o.p[(size_t)y * o.w + x] = c;
        }
    }
    if (f.hbmColor) DeleteObject(f.hbmColor);
    if (f.hbmMask) DeleteObject(f.hbmMask);
    return o;
}
std::vector<TrayItem> trayItems(int size) {
    std::vector<TrayItem> o;
    Locked l;
    for (auto& i : g_icons) {
        if (i.hidden || !i.pic) continue;
        TrayItem t;
        t.id = i.id; t.front = i.front;
        const size_t s = i.exe.rfind(L'\\'), d = i.exe.rfind(L'.');
        t.tip = !i.tip.empty() ? i.tip : s != wstr::npos && d != wstr::npos && d > s ? i.exe.substr(s + 1, d - s - 1) : L"App";
        t.img = picture(i.pic, size);
        o.push_back(t);
    }
    return o;
}

static DWORD g_asked;                          // the program that was asked for its menu
static ULONGLONG g_askedAt;
void trayClick(int id, int button) {
    static int last;
    static ULONGLONG when;
    Icon i = {};
    { Locked l; for (auto& k : g_icons) if (k.id == id) { i = k; i.pic = 0; } }
    if (!i.id || !i.msg || !IsWindow(i.wnd)) return;
    g_asked = button == TR_RIGHT ? i.pid : 0; g_askedAt = GetTickCount64();
    AllowSetForegroundWindow(i.pid);           // its menu closes by itself only when it may come to the front
    POINT p;
    GetCursorPos(&p);
    auto send = [&](UINT e) {
        if (i.version >= 4) PostMessageW(i.wnd, i.msg, MAKEWPARAM(p.x, p.y), MAKELPARAM(e, i.uid));
        else PostMessageW(i.wnd, i.msg, i.uid, e);
    };
    const ULONGLONG now = GetTickCount64();
    const bool twice = button == TR_LEFT && last == id && now - when < GetDoubleClickTime();
    last = twice || button != TR_LEFT ? 0 : id; when = now;
    if (button == TR_LEFT) { send(twice ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN); send(WM_LBUTTONUP); if (i.version >= 3 && !twice) send(NIN_SELECT); }
    if (button == TR_RIGHT) { send(WM_RBUTTONDOWN); send(WM_RBUTTONUP); if (i.version >= 3) send(WM_CONTEXTMENU); }
    if (button == TR_MIDDLE) { send(WM_MBUTTONDOWN); send(WM_MBUTTONUP); }
}
bool trayMenu(POINT mouse) {
    if (!g_asked) return false;
    if (GetTickCount64() - g_askedAt < 700) return true;  // it is on its way
    HWND f = GetForegroundWindow();
    DWORD pid = 0;
    const DWORD tid = f ? GetWindowThreadProcessId(f, &pid) : 0;
    if (pid == g_asked) {
        GUITHREADINFO g = { sizeof g };
        if (GetGUIThreadInfo(tid, &g) && (g.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE))) return true;
        HWND t = GetAncestor(WindowFromPoint(mouse), GA_ROOT);  // some programs draw their own menu
        GetWindowThreadProcessId(t, &pid);
        if (pid == g_asked && (GetWindowLongPtrW(t, GWL_STYLE) & WS_CAPTION) != WS_CAPTION) return true;
    }
    g_asked = 0;
    return false;
}
