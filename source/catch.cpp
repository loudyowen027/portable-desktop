// Watches for new Explorer windows from outside (no injection, nothing in the registry): when the app is closed, Windows is as before.
// A window that shows no real folder (Home, This PC, Control Panel, a phone) stays with Windows.
#include "catch.h"
#include <shlobj.h>
#include <shlguid.h>
#include <exdisp.h>
#include <set>

static HWND g_to;
static UINT g_msg;
static std::set<HWND> g_seen;                  // open before us, or dealt with
struct Wait { HWND w; DWORD since; };
static std::vector<Wait> g_wait;
static UINT_PTR g_timer;
static volatile bool g_off;
static const wchar_t VEIL[] = L"PortableDesktopVeil";  // on a window we made see-through; a later run finds it after a crash

static bool isExplorer(HWND w) { wchar_t c[32]; return GetClassNameW(w, c, 32) && !wcscmp(c, L"CabinetWClass"); }

// An Explorer window is made invisible before it is on the screen (Windows even keeps a hidden one ready), so only ours is seen.
static void veil(HWND w) {
    const LONG_PTR x = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (g_off || (x & WS_EX_LAYERED)) return;  // ours already, or made see-through by someone else
    SetPropW(w, VEIL, (HANDLE)1);
    SetWindowLongPtrW(w, GWL_EXSTYLE, x | WS_EX_LAYERED);
    SetLayeredWindowAttributes(w, 0, 0, LWA_ALPHA);
}

void catchShow(HWND w) {
    if (!RemovePropW(w, VEIL)) return;
    SetLayeredWindowAttributes(w, 0, 255, LWA_ALPHA);
    SetWindowLongPtrW(w, GWL_EXSTYLE, GetWindowLongPtrW(w, GWL_EXSTYLE) & ~WS_EX_LAYERED);
    RedrawWindow(w, 0, 0, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

void catchStop() {
    g_off = true;
    for (HWND w = 0; (w = FindWindowExW(0, w, L"CabinetWClass", 0)) != 0;) catchShow(w);
}

// false = Explorer has not listed this window yet
static bool look(HWND w, wstr& dir, wstr& name) {
    IShellWindows* all = 0;
    if (FAILED(SYS("ole32.dll", CoCreateInstance)(CLSID_ShellWindows, 0, CLSCTX_ALL, IID_IShellWindows, (void**)&all))) return false;
    bool found = false;
    long n = 0;
    all->get_Count(&n);
    for (long i = 0; i < n && !found; i++) {
        VARIANT v = {}; v.vt = VT_I4; v.lVal = i;
        IDispatch* d = 0;
        if (all->Item(v, &d) != S_OK || !d) continue;
        IServiceProvider* sp = 0;
        IShellBrowser* sb = 0;
        IShellView* sv = 0;
        IFolderView* fv = 0;
        IPersistFolder2* pf = 0;
        HWND h = 0;
        if (SUCCEEDED(d->QueryInterface(IID_IServiceProvider, (void**)&sp))
            && SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, (void**)&sb))
            && SUCCEEDED(sb->GetWindow(&h)) && GetAncestor(h, GA_ROOT) == w
            && SUCCEEDED(sb->QueryActiveShellView(&sv))
            && SUCCEEDED(sv->QueryInterface(IID_IFolderView, (void**)&fv))
            && SUCCEEDED(fv->GetFolder(IID_IPersistFolder2, (void**)&pf))) {
            LPITEMIDLIST at = 0;
            if (SUCCEEDED(pf->GetCurFolder(&at)) && at) {
                found = true;
                wchar_t p[MAX_PATH] = L"";
                if (SYS("shell32.dll", SHGetPathFromIDListW)(at, p)) dir = p;
                IShellItemArray* sel = 0;
                IShellItem* one = 0;
                PWSTR t = 0;
                if (!dir.empty() && fv->Items(SVGIO_SELECTION, IID_IShellItemArray, (void**)&sel) == S_OK && sel
                    && SUCCEEDED(sel->GetItemAt(0, &one))
                    && SUCCEEDED(one->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &t)) && t) { name = t; SYS("ole32.dll", CoTaskMemFree)(t); }
                if (one) one->Release();
                if (sel) sel->Release();
                SYS("ole32.dll", CoTaskMemFree)(at);
            }
        }
        if (pf) pf->Release();
        if (fv) fv->Release();
        if (sv) sv->Release();
        if (sb) sb->Release();
        if (sp) sp->Release();
        d->Release();
    }
    all->Release();
    return found;
}

static void CALLBACK tick(HWND, UINT, UINT_PTR, DWORD) {
    for (size_t i = 0; i < g_wait.size();) {
        const Wait x = g_wait[i];
        const DWORD age = GetTickCount() - x.since;
        wstr dir, name;
        const bool listed = IsWindow(x.w) && look(x.w, dir, name);
        // The selection comes a moment after the window, and it may pass Home on the way to the folder.
        const bool done = !IsWindow(x.w) || (listed && !dir.empty() && (!name.empty() || age > 400)) || (listed && age > 700) || age > 2000;
        if (!done) { i++; continue; }
        if (listed && !dir.empty()) {
            Shown* s = new Shown{ x.w, dir, name };
            if (!PostMessageW(g_to, g_msg, 0, (LPARAM)s)) { delete s; catchShow(x.w); }
        } else catchShow(x.w);  // Home, This PC and the like stay with Windows
        g_wait.erase(g_wait.begin() + i);
    }
    if (g_wait.empty() && g_timer) { KillTimer(0, g_timer); g_timer = 0; }
}

static void CALLBACK shown(HWINEVENTHOOK, DWORD event, HWND w, LONG object, LONG child, DWORD, DWORD) {
    if (!w || object != OBJID_WINDOW || child != CHILDID_SELF) return;
    if (g_off || !isExplorer(w)) return;
    if (event == EVENT_OBJECT_HIDE) { g_seen.erase(w); veil(w); return; }
    if (event == EVENT_OBJECT_CREATE) { veil(w); return; }
    if (event != EVENT_OBJECT_SHOW || !g_seen.insert(w).second) return;
    veil(w);
    g_wait.push_back({ w, GetTickCount() });
    if (!g_timer) g_timer = SetTimer(0, 0, 60, tick);
}

static DWORD WINAPI watch(LPVOID) {
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (HWND w = 0; (w = FindWindowExW(0, w, L"CabinetWClass", 0)) != 0;) {
        if (IsWindowVisible(w)) { g_seen.insert(w); catchShow(w); }
        else veil(w);
    }
    SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE, 0, shown, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    for (MSG m; GetMessageW(&m, 0, 0, 0) > 0;) DispatchMessageW(&m);
    return 0;
}

void catchStart(HWND to, UINT msg) {
    g_to = to; g_msg = msg;
    if (HANDLE t = CreateThread(0, 0, watch, 0, 0, 0)) CloseHandle(t);
}
