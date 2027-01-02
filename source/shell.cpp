// Portable Desktop - what Windows and other apps offer for files: the entries of their menus, and files as something to drag.
#include "shell.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

typedef std::vector<LPITEMIDLIST> Ids;
static LPITEMIDLIST idOf(const wstr& p) {
    LPITEMIDLIST i = 0;
    auto parse = SYS("shell32.dll", SHParseDisplayName);
    return parse && SUCCEEDED(parse(p.c_str(), 0, &i, 0, 0)) ? i : 0;
}
static void idsFree(Ids& l) { auto done = SYS("ole32.dll", CoTaskMemFree); for (auto i : l) done(i); l.clear(); }
static wstr upOf(const wstr& p) { const size_t c = p.rfind(L'\\'); return c == wstr::npos || p.size() <= 3 ? L"" : p.substr(0, c); }

static IShellFolder* folderOf(const wstr& p) {
    IShellFolder* f = 0;
    auto bind = SYS("shell32.dll", SHBindToObject);
    if (LPITEMIDLIST i = idOf(p)) {
        if (!bind || FAILED(bind(0, i, 0, IID_IShellFolder, (void**)&f))) f = 0;
        SYS("ole32.dll", CoTaskMemFree)(i);
    }
    return f;
}
static Ids idsOf(const std::vector<wstr>& l) {  // those of one folder are asked from it, that is much faster for many
    Ids o;
    auto join = SYS("shell32.dll", ILCombine);
    auto done = SYS("ole32.dll", CoTaskMemFree);
    wstr at;
    LPITEMIDLIST up = 0;
    IShellFolder* f = 0;
    for (auto& p : l) {
        const wstr u = upOf(p);
        if (l.size() > 3 && !u.empty() && u != at) {
            if (f) f->Release();
            done(up);
            at = u; up = idOf(u.size() == 2 ? u + L"\\" : u); f = folderOf(u.size() == 2 ? u + L"\\" : u);
        }
        LPITEMIDLIST i = 0, k = 0;
        if (f && up && u == at && SUCCEEDED(f->ParseDisplayName(0, 0, (LPWSTR)p.c_str() + u.size() + 1, 0, &k, 0)) && k) { i = join(up, k); done(k); }
        if (!i) i = idOf(p);
        if (i) o.push_back(i);
    }
    if (f) f->Release();
    done(up);
    return o;
}
static void* forAll(Ids& ids, const GUID& what, const IID& iid) {  // they may be in different folders
    IShellItemArray* a = 0;
    void* o = 0;
    auto make = SYS("shell32.dll", SHCreateShellItemArrayFromIDLists);
    if (ids.empty() || !make || FAILED(make((UINT)ids.size(), (LPCITEMIDLIST*)ids.data(), &a)) || !a) return 0;
    if (FAILED(a->BindToHandler(0, what, iid, &o))) o = 0;
    a->Release();
    return o;
}
IDataObject* shellData(const std::vector<wstr>& what) {
    Ids ids = idsOf(what);
    IDataObject* d = (IDataObject*)forAll(ids, BHID_DataObject, IID_IDataObject);
    idsFree(ids);
    return d;
}
bool shellDrop(const wstr& folder, IDataObject* d, DWORD keys, POINT at, DWORD allowed) {
    bool ok = false;
    if (IShellFolder* f = folderOf(folder)) {
        IDropTarget* t = 0;
        if (SUCCEEDED(f->CreateViewObject(0, IID_IDropTarget, (void**)&t)) && t) {
            const POINTL p = { at.x, at.y };
            DWORD e = allowed;
            if (SUCCEEDED(t->DragEnter(d, keys, p, &e))) {
                if (e) { e = allowed; ok = SUCCEEDED(t->Drop(d, keys, p, &e)); } else t->DragLeave();
            }
            t->Release();
        }
        f->Release();
    }
    return ok;
}

// ================================================================ the menu
// It is made in a process of its own (this exe with --menus): what other apps put in there may hang or crash, and would take the desktop with it.
// Both sides talk through two pipes. A message is its length and then: ask = 0, number, all, folder, files; choice = 1, number, id, point. The answer = number, entries.
struct Out {
    std::string b;
    void raw(const void* p, size_t n) { b.append((const char*)p, n); }
    void num(uint32_t v) { raw(&v, 4); }
    void text(const wstr& t) { num((uint32_t)t.size()); raw(t.data(), t.size() * 2); }
};
struct In {
    const char* p; size_t n; bool ok = true;
    bool raw(void* to, size_t k) { if (!ok || k > n) { memset(to, 0, k); return ok = false; } memcpy(to, p, k); p += k; n -= k; return true; }
    uint32_t num() { uint32_t v; raw(&v, 4); return v; }
    wstr text() { const size_t k = num(); wstr t; if (!ok || k * 2 > n) { ok = false; return t; } t.resize(k); if (k) raw(&t[0], k * 2); return t; }
};
static bool pipeAll(HANDLE h, void* p, size_t n, bool write) {
    for (char* c = (char*)p; n;) {
        DWORD k = 0;
        if (!(write ? WriteFile(h, c, (DWORD)n, &k, 0) : ReadFile(h, c, (DWORD)n, &k, 0)) || !k) return false;
        c += k; n -= k;
    }
    return true;
}
static bool tell(HANDLE h, const std::string& b) {
    std::string all((size_t)4, '\0');
    const uint32_t n = (uint32_t)b.size();
    memcpy(&all[0], &n, 4);
    all += b;
    return pipeAll(h, &all[0], all.size(), true);
}
static bool hear(HANDLE h, std::string& b) {
    uint32_t n = 0;
    if (!pipeAll(h, &n, 4, false) || n > (64u << 20)) return false;
    b.resize(n);
    return !n || pipeAll(h, &b[0], n, false);
}
static void putItems(Out& o, const std::vector<MenuItem>& l) {
    o.num((uint32_t)l.size());
    for (auto& i : l) {
        o.num(i.id); o.text(i.text); o.text(i.hint); o.num(i.check);
        o.num(i.pic ? i.pic->w : 0); o.num(i.pic ? i.pic->h : 0);
        if (i.pic) o.raw(i.pic->p, (size_t)i.pic->w * i.pic->h * 4);
        putItems(o, i.sub);
    }
}
static void getItems(In& in, std::vector<MenuItem>& l, std::vector<Surf*>& pics, int deep) {
    const uint32_t n = in.num();
    for (uint32_t k = 0; k < n && in.ok && deep < 4; k++) {
        MenuItem i;
        i.id = (int)in.num(); i.text = in.text(); i.hint = in.text(); i.check = in.num() != 0;
        const uint32_t w = in.num(), h = in.num();
        if (w > 64 || h > 64) in.ok = false;
        if (in.ok && w && h) {
            Surf* s = new Surf;
            s->alloc(0, 0, w, h);
            pics.push_back(s);
            if (!s->p) in.ok = false; else if (in.raw(s->p, (size_t)w * h * 4)) i.pic = s;
        }
        getItems(in, i.sub, pics, deep + 1);
        if (in.ok) l.push_back(i);
    }
}

// ---------------------------------------------------------------- in that process
struct Job {
    volatile LONG refs = 2;
    uint32_t no = 0;
    HANDLE go = CreateEventW(0, TRUE, FALSE, 0);
    std::vector<wstr> what; wstr folder; bool all = false;
    std::vector<MenuItem> out;
    std::vector<Surf*> pics;
    int pick = 0; POINT at = {};
};
static HANDLE g_back;                   // the pipe for the answers
static SRWLOCK g_backLock = SRWLOCK_INIT;
static ULONGLONG g_born;
static volatile LONG g_working;         // choices that are still being carried out
static void letGo(Job* m) {
    if (InterlockedDecrement(&m->refs)) return;
    for (auto p : m->pics) { p->release(); delete p; }
    CloseHandle(m->go);
    delete m;
}

struct Owner { IContextMenu2* two; IContextMenu3* three; };
static LRESULT CALLBACK ownerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INITMENUPOPUP || m == WM_DRAWITEM || m == WM_MEASUREITEM || m == WM_MENUCHAR) if (Owner* o = (Owner*)GetWindowLongPtrW(h, GWLP_USERDATA)) {
        LRESULT r = 0;
        if (o->three && SUCCEEDED(o->three->HandleMenuMsg2(m, w, l, &r))) return m == WM_MENUCHAR ? r : m == WM_INITMENUPOPUP ? 0 : TRUE;
        if (o->two && SUCCEEDED(o->two->HandleMenuMsg(m, w, l))) return m == WM_INITMENUPOPUP ? 0 : TRUE;
    }
    return DefWindowProcW(h, m, w, l);
}

static Surf* picOf(HBITMAP b) {
    BITMAP i = {};
    if ((UINT_PTR)b <= 12 || b == HBMMENU_CALLBACK || !GetObjectW(b, sizeof i, &i) || i.bmWidth < 8 || i.bmWidth > 64 || i.bmHeight < 8 || i.bmHeight > 64) return 0;
    Surf* s = new Surf;
    s->alloc(0, 0, i.bmWidth, i.bmHeight);
    if (!s->p) { delete s; return 0; }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = i.bmWidth; bi.bmiHeader.biHeight = -i.bmHeight; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(0);
    const int got = GetDIBits(dc, b, 0, i.bmHeight, s->p, &bi, DIB_RGB_COLORS);
    DeleteDC(dc);
    const int n = i.bmWidth * i.bmHeight;
    bool clear = true;
    for (int k = 0; k < n && clear; k++) clear = !(s->p[k] >> 24);
    const uint32_t ground = s->p[0] & 0xFFFFFF;
    for (int k = 0; k < n; k++) {
        uint32_t c = s->p[k];
        if (clear) c = (c & 0xFFFFFF) == ground ? 0 : c | 0xFF000000;  // an old one without see-through pixels: its corner is the ground
        const uint32_t a = c >> 24;
        uint32_t o = a << 24;
        for (int q = 0; q < 24; q += 8) { const uint32_t v = (c >> q) & 255; o |= (v < a ? v : a) << q; }
        s->p[k] = o;
    }
    if (!got) { s->release(); delete s; return 0; }
    return s;
}
static bool ours(const wchar_t* v) {     // the explorer has these itself
    static const wchar_t* const K[] = { L"open", L"explore", L"opennewwindow", L"opennewtab", L"opennewprocess", L"openas", L"cut", L"copy", L"paste", L"delete", L"rename", L"properties", L"copyaspath", L"pintohome", L"pintohomefile", L"unpinfromhome", L"refresh", L"undo", L"redo", L"PreviousVersions", L"PinToStartScreen", L"PinToTaskbar", L"taskbarpin", L"taskbarunpin", L"Windows.ModernShare" };
    for (auto k : K) if (!_wcsicmp(k, v)) return true;
    return false;
}
static bool rare(const wstr& t) {       // submenus of Windows have no other name; they stay in its own menu
    static const wchar_t* const K[] = { L"Give access to", L"Include in library", L"Restore previous versions", L"Pin to Start", L"Open with" };
    for (auto k : K) if (t == k) return true;
    return false;
}
static void readMenu(Job* m, IContextMenu* cm, IContextMenu2* two, IContextMenu3* three, HMENU h, std::vector<MenuItem>& out, int deep) {
    const int n = GetMenuItemCount(h);
    for (int i = 0; i < n; i++) {
        wchar_t t[512] = L"";
        MENUITEMINFOW f = { sizeof f };
        f.fMask = MIIM_STRING | MIIM_FTYPE | MIIM_ID | MIIM_SUBMENU | MIIM_STATE | MIIM_BITMAP | MIIM_CHECKMARKS;
        f.dwTypeData = t; f.cch = 511;
        if (!GetMenuItemInfoW(h, i, TRUE, &f)) continue;
        if (f.fType & MFT_SEPARATOR) { if (!out.empty() && (out.back().id || !out.back().sub.empty())) out.push_back({}); continue; }
        if (!t[0] || (f.fState & MFS_DISABLED)) continue;
        MenuItem e;
        for (const wchar_t* c = t; *c; c++) { if (*c == L'\t') { e.hint = c + 1; break; } if (*c == L'&') { if (c[1] != L'&') continue; c++; } e.text += *c; }
        if (!deep && rare(e.text)) continue;
        e.check = (f.fState & MFS_CHECKED) != 0;
        if (f.hSubMenu) {
            if (deep) continue;         // two levels are enough here, the menu of Windows has the rest
            const LPARAM l = MAKELPARAM(i, FALSE);
            LRESULT r = 0;
            if (three) three->HandleMenuMsg2(WM_INITMENUPOPUP, (WPARAM)f.hSubMenu, l, &r); else if (two) two->HandleMenuMsg(WM_INITMENUPOPUP, (WPARAM)f.hSubMenu, l);
            readMenu(m, cm, two, three, f.hSubMenu, e.sub, 1);
            if (e.sub.empty()) continue;
        } else {
            if (!f.wID || f.wID >= 0x7FFF) continue;
            wchar_t v[128] = L"";
            if (SUCCEEDED(cm->GetCommandString(f.wID - 1, GCS_VERBW, 0, (LPSTR)v, 127)) && ours(v)) continue;
            e.id = SHELL_FIRST + (int)f.wID;
        }
        HBITMAP b = f.hbmpItem ? f.hbmpItem : f.hbmpUnchecked;
        if (Surf* p = picOf(b)) { m->pics.push_back(p); e.pic = p; }
        out.push_back(e);
    }
    while (!out.empty() && !out.back().id && out.back().sub.empty()) out.pop_back();
}

static DWORD WINAPI menuThread(void* p) {
    Job* m = (Job*)p;
    bool again = GetTickCount64() - g_born < 1500;  // Windows loads some apps (those of the Store kind) after the first question: a new process asks twice
    const bool ole = SUCCEEDED(SYS("ole32.dll", OleInitialize)(0));
    WNDCLASSW c = {};
    c.lpfnWndProc = ownerProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = L"PortableDesktopShell";
    RegisterClassW(&c);
    POINT at; GetCursorPos(&at);
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW, c.lpszClassName, L"", WS_POPUP, at.x, at.y, 0, 0, 0, 0, c.hInstance, 0);
    MSG g;
    IContextMenu* cm = 0;
    Owner o = {};
    HMENU h = 0;
    bool ok = false;
ask:
    if (m->what.empty()) {
        if (IShellFolder* f = folderOf(m->folder)) { if (FAILED(f->CreateViewObject(w, IID_IContextMenu, (void**)&cm))) cm = 0; f->Release(); }
    } else {
        Ids ids = idsOf(m->what);
        const wstr up = upOf(m->what[0]);
        bool same = !up.empty();
        for (auto& i : m->what) same = same && upOf(i) == up;
        if (same && !ids.empty()) {     // all in one folder: the folder itself is asked
            IShellFolder* f = 0;
            LPCITEMIDLIST last = 0;
            std::vector<LPCITEMIDLIST> kids;
            auto parent = SYS("shell32.dll", SHBindToParent);
            auto end = SYS("shell32.dll", ILFindLastID);
            if (parent && end && SUCCEEDED(parent(ids[0], IID_IShellFolder, (void**)&f, &last)) && f) {
                for (auto i : ids) kids.push_back(end(i));
                if (FAILED(f->GetUIObjectOf(w, (UINT)kids.size(), kids.data(), IID_IContextMenu, 0, (void**)&cm))) cm = 0;
                f->Release();
            }
        }
        if (!cm) cm = (IContextMenu*)forAll(ids, BHID_SFUIObject, IID_IContextMenu);
        idsFree(ids);
    }
    h = CreatePopupMenu();
    if (cm) {
        cm->QueryInterface(IID_IContextMenu2, (void**)&o.two);
        cm->QueryInterface(IID_IContextMenu3, (void**)&o.three);
        SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)&o);
        ok = SUCCEEDED(cm->QueryContextMenu(h, 0, 1, 0x7FFE, CMF_NORMAL | (m->what.empty() ? 0 : CMF_ITEMMENU) | (m->all ? CMF_EXTENDEDVERBS : 0)));
        if (again) {
            again = ok = false;
            SetWindowLongPtrW(w, GWLP_USERDATA, 0);
            if (o.two) o.two->Release();
            if (o.three) o.three->Release();
            o = {};
            DestroyMenu(h); h = 0;
            cm->Release(); cm = 0;
            for (const ULONGLONG end = GetTickCount64() + 300; GetTickCount64() < end; MsgWaitForMultipleObjects(0, 0, FALSE, 30, QS_ALLINPUT)) while (PeekMessageW(&g, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&g); DispatchMessageW(&g); }
            goto ask;
        }
        if (ok) readMenu(m, cm, o.two, o.three, h, m->out, 0);
    }
    {
        Out o; o.num(m->no); putItems(o, m->out);
        AcquireSRWLockExclusive(&g_backLock); tell(g_back, o.b); ReleaseSRWLockExclusive(&g_backLock);
    }
    while (MsgWaitForMultipleObjects(1, &m->go, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) while (PeekMessageW(&g, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&g); DispatchMessageW(&g); }
    int id = m->pick - SHELL_FIRST;
    if (ok && m->pick == SHELL_ALL) {
        SetWindowPos(w, 0, m->at.x, m->at.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(w, SW_SHOW);         // without a window in front the menu would not go away again
        SetForegroundWindow(w);
        id = (int)TrackPopupMenuEx(h, TPM_RETURNCMD | TPM_RIGHTBUTTON, m->at.x, m->at.y, w, 0);
        ShowWindow(w, SW_HIDE);
    }
    if (ok && m->pick && id > 0 && id < 0x7FFF) {
        const wstr dir = m->what.empty() ? m->folder : upOf(m->what[0]);
        CMINVOKECOMMANDINFOEX i = {};
        i.cbSize = sizeof i; i.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE; i.hwnd = w; i.nShow = SW_SHOWNORMAL; i.ptInvoke = m->at;
        i.lpVerb = MAKEINTRESOURCEA(id - 1); i.lpVerbW = MAKEINTRESOURCEW(id - 1); i.lpDirectoryW = dir.empty() ? 0 : dir.c_str();
        cm->InvokeCommand((CMINVOKECOMMANDINFO*)&i);
        for (int idle = 0; idle < 50;) {  // some go on for a while and need this thread, or show a window on it
            while (PeekMessageW(&g, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&g); DispatchMessageW(&g); }
            bool open = false;
            EnumThreadWindows(GetCurrentThreadId(), [](HWND k, LPARAM l) -> BOOL { if (IsWindowVisible(k)) *(bool*)l = true; return TRUE; }, (LPARAM)&open);
            idle = open ? 0 : idle + 1;
            MsgWaitForMultipleObjects(0, 0, FALSE, 100, QS_ALLINPUT);
        }
        if (ole) SYS("ole32.dll", OleFlushClipboard)();  // what was copied stays when this thread is gone
    }
    SetWindowLongPtrW(w, GWLP_USERDATA, 0);
    if (o.two) o.two->Release();
    if (o.three) o.three->Release();
    DestroyMenu(h);
    if (cm) cm->Release();
    DestroyWindow(w);
    if (ole) SYS("ole32.dll", OleUninitialize)();
    if (m->pick) InterlockedDecrement(&g_working);
    letGo(m);
    return 0;
}

static LONG WINAPI quietEnd(EXCEPTION_POINTERS*) { TerminateProcess(GetCurrentProcess(), 1); return EXCEPTION_EXECUTE_HANDLER; }
int shellServe() {
    g_born = GetTickCount64();
    SetUnhandledExceptionFilter(quietEnd);
    const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    g_back = GetStdHandle(STD_OUTPUT_HANDLE);
    SetHandleInformation(in, HANDLE_FLAG_INHERIT, 0); SetHandleInformation(g_back, HANDLE_FLAG_INHERIT, 0);
    SetStdHandle(STD_INPUT_HANDLE, 0); SetStdHandle(STD_OUTPUT_HANDLE, 0); SetStdHandle(STD_ERROR_HANDLE, 0);  // not for the apps
    std::vector<Job*> jobs;
    std::string b;
    while (hear(in, b)) {
        In i = { b.data(), b.size() };
        const uint32_t kind = i.num(), no = i.num();
        if (!kind) {
            Job* m = new Job;
            m->no = no; m->all = i.num() != 0; m->folder = i.text();
            for (uint32_t n = i.num(); n && i.ok; n--) m->what.push_back(i.text());
            if (HANDLE t = CreateThread(0, 0, menuThread, m, 0, 0)) { CloseHandle(t); jobs.push_back(m); } else { m->refs = 1; letGo(m); break; }
        } else for (size_t k = 0; k < jobs.size(); k++) if (jobs[k]->no == no) {
            Job* m = jobs[k];
            jobs.erase(jobs.begin() + k);
            m->pick = (int)i.num(); m->at.x = (LONG)i.num(); m->at.y = (LONG)i.num();
            if (m->pick) InterlockedIncrement(&g_working);
            SetEvent(m->go);
            letGo(m);
            break;
        }
    }
    while (g_working) Sleep(100);       // the desktop is gone; what was chosen is finished first
    TerminateProcess(GetCurrentProcess(), 0);  // without asking the apps in here, one may hang
    return 0;
}

// ---------------------------------------------------------------- on this side
struct ShellMenu {
    uint32_t no = 0;
    HANDLE ready = CreateEventW(0, TRUE, FALSE, 0);
    std::vector<MenuItem> out;
    std::vector<Surf*> pics;
};
struct Host { HANDLE p = 0, to = 0, from = 0; DWORD pid = 0; };
struct Asked { uint32_t no; ULONGLONG at; ShellMenu* m; };  // m = 0: the menu is closed again, the answer is not in yet
struct Note { uint32_t no; bool ask; std::string b; };
static SRWLOCK g_side = SRWLOCK_INIT;   // for these
static CONDITION_VARIABLE g_noted = CONDITION_VARIABLE_INIT;
static std::vector<Note> g_notes;
static std::vector<Asked> g_open;
static Host* g_host;
static volatile DWORD g_hostPid;
static uint32_t g_no;

static DWORD WINAPI answerThread(void* p) {
    Host* h = (Host*)p;
    std::string b;
    while (hear(h->from, b)) {
        In i = { b.data(), b.size() };
        const uint32_t no = i.num();
        std::vector<MenuItem> l;
        std::vector<Surf*> pics;
        getItems(i, l, pics, 0);
        AcquireSRWLockExclusive(&g_side);
        for (size_t k = 0; k < g_open.size(); k++) if (g_open[k].no == no) {
            if (ShellMenu* m = g_open[k].m) { m->out.swap(l); m->pics.swap(pics); SetEvent(m->ready); }
            g_open.erase(g_open.begin() + k);
            break;
        }
        ReleaseSRWLockExclusive(&g_side);
        for (auto s : pics) { s->release(); delete s; }
    }
    AcquireSRWLockExclusive(&g_side);   // it is gone: nobody waits for it any longer
    if (g_host == h) {
        g_host = 0; g_hostPid = 0;
        for (auto& a : g_open) if (a.m) SetEvent(a.m->ready);
        g_open.clear();
        CloseHandle(h->to);
    }
    ReleaseSRWLockExclusive(&g_side);
    CloseHandle(h->from); CloseHandle(h->p);
    delete h;
    return 0;
}
static Host* hostStart() {
    wchar_t me[MAX_PATH] = L"";
    GetModuleFileNameW(0, me, MAX_PATH);
    wstr line = wstr(L"\"") + me + L"\" --menus";
    HANDLE in[2] = {}, out[2] = {};
    if (!CreatePipe(&in[0], &in[1], 0, 1 << 20)) return 0;
    if (!CreatePipe(&out[0], &out[1], 0, 1 << 20)) { CloseHandle(in[0]); CloseHandle(in[1]); return 0; }
    SetHandleInformation(in[0], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT); SetHandleInformation(out[1], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    HANDLE give[2] = { in[0], out[1] };
    SIZE_T n = 0;
    InitializeProcThreadAttributeList(0, 1, 0, &n);
    std::vector<char> room(n);
    STARTUPINFOEXW s = {};
    s.StartupInfo.cb = sizeof s; s.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_FORCEOFFFEEDBACK;
    s.StartupInfo.hStdInput = in[0]; s.StartupInfo.hStdOutput = out[1];
    s.lpAttributeList = (LPPROC_THREAD_ATTRIBUTE_LIST)room.data();
    PROCESS_INFORMATION p = {};
    bool ok = InitializeProcThreadAttributeList(s.lpAttributeList, 1, 0, &n) != 0;
    if (ok) {
        ok = UpdateProcThreadAttribute(s.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof give, 0, 0)  // these two and nothing else
            && CreateProcessW(me, &line[0], 0, 0, TRUE, EXTENDED_STARTUPINFO_PRESENT, 0, 0, &s.StartupInfo, &p);
        DeleteProcThreadAttributeList(s.lpAttributeList);
    }
    CloseHandle(in[0]); CloseHandle(out[1]);
    if (!ok) { CloseHandle(in[1]); CloseHandle(out[0]); return 0; }
    CloseHandle(p.hThread);
    Host* h = new Host;
    h->p = p.hProcess; h->pid = p.dwProcessId; h->to = in[1]; h->from = out[0];
    return h;
}
static DWORD WINAPI noteThread(void*) {  // starting it and writing to it may take a while
    for (;;) {
        AcquireSRWLockExclusive(&g_side);
        while (g_notes.empty()) SleepConditionVariableSRW(&g_noted, &g_side, INFINITE, 0);
        Note n = std::move(g_notes.front());
        g_notes.erase(g_notes.begin());
        bool stuck = false;
        if (n.ask) for (auto& a : g_open) stuck |= a.no != n.no && GetTickCount64() - a.at > 8000;
        if (stuck && g_host) {          // an app hangs in there: the next menu gets a new process, the old one ends when its pipe closes
            CloseHandle(g_host->to);
            g_host = 0; g_hostPid = 0;
            for (size_t k = g_open.size(); k--;) if (g_open[k].no < n.no) { if (g_open[k].m) SetEvent(g_open[k].m->ready); g_open.erase(g_open.begin() + k); }
        }
        Host* h = g_host;
        ReleaseSRWLockExclusive(&g_side);
        if (!h && n.ask && (h = hostStart())) {
            AcquireSRWLockExclusive(&g_side); g_host = h; g_hostPid = h->pid; ReleaseSRWLockExclusive(&g_side);
            if (HANDLE t = CreateThread(0, 0, answerThread, h, 0, 0)) CloseHandle(t);
        }
        HANDLE to = 0;                  // a copy: the other thread may close it meanwhile
        AcquireSRWLockExclusive(&g_side);
        if (g_host) DuplicateHandle(GetCurrentProcess(), g_host->to, GetCurrentProcess(), &to, 0, FALSE, DUPLICATE_SAME_ACCESS);
        ReleaseSRWLockExclusive(&g_side);
        const bool sent = to && tell(to, n.b);
        if (to) CloseHandle(to);
        if (!sent && n.ask) {
            AcquireSRWLockExclusive(&g_side);
            for (size_t k = 0; k < g_open.size(); k++) if (g_open[k].no == n.no) { if (g_open[k].m) SetEvent(g_open[k].m->ready); g_open.erase(g_open.begin() + k); break; }
            ReleaseSRWLockExclusive(&g_side);
        }
    }
}
static void note(uint32_t no, bool ask, Out& o) {  // g_side is held
    static bool on;
    if (!on) if (HANDLE t = CreateThread(0, 0, noteThread, 0, 0, 0)) { CloseHandle(t); on = true; }
    g_notes.push_back({ no, ask, std::move(o.b) });
    WakeConditionVariable(&g_noted);
}
ShellMenu* shellAsk(const std::vector<wstr>& what, const wstr& folder, bool all) {
    ShellMenu* m = new ShellMenu;
    AcquireSRWLockExclusive(&g_side);
    m->no = ++g_no;
    Out o;
    o.num(0); o.num(m->no); o.num(all); o.text(folder); o.num((uint32_t)what.size());
    for (auto& w : what) o.text(w);
    g_open.push_back({ m->no, GetTickCount64(), m });
    note(m->no, true, o);
    ReleaseSRWLockExclusive(&g_side);
    return m;
}
const std::vector<MenuItem>* shellItems(ShellMenu* m, DWORD wait) { return WaitForSingleObject(m->ready, wait) == WAIT_OBJECT_0 ? &m->out : 0; }
HANDLE shellNews(ShellMenu* m) { return m->ready; }
void shellEnd(ShellMenu* m, int id, POINT at) {
    if (id && g_hostPid) AllowSetForegroundWindow(g_hostPid);  // its windows come to the front
    AcquireSRWLockExclusive(&g_side);
    for (auto& a : g_open) if (a.m == m) a.m = 0;
    Out o;
    o.num(1); o.num(m->no); o.num(id); o.num(at.x); o.num(at.y);
    note(m->no, false, o);
    ReleaseSRWLockExclusive(&g_side);
    for (auto p : m->pics) { p->release(); delete p; }
    CloseHandle(m->ready);
    delete m;
}
