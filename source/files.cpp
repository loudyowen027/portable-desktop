// Portable Desktop - the file explorer.
#include "files.h"
#include "find.h"
#include "glass.h"
#include "desk.h"
#include "shell.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <math.h>
#include <algorithm>
#include <map>
using std::min; using std::max;

#define WM_APP_LIST (WM_APP + 11)       // lParam = FileList*  (receiver deletes)
#define WM_APP_FILES (WM_APP + 12)      // wParam = FM_*, lParam = wstr*  (receiver deletes)
enum { FM_DONE, FM_GO, FM_DRIVES, FM_DRAG };

struct FileItem {
    wstr name, path;                    // path only when it is not simply in the open folder
    uint64_t size = 0; uint32_t time = 0; DWORD attr = 0;
    bool dir = false, sel = false, was = false;
};
struct FileList { LONG turn = 0; bool ok = false; std::vector<FileItem> items; };
struct FileDrive { wstr root, name; uint64_t all = 0, left = 0; };

static wstr fileExt(const wstr& n) {
    const size_t d = n.rfind(L'.');
    wstr e = d == wstr::npos || !d ? L"" : n.substr(d);
    if (!e.empty()) CharLowerBuffW(&e[0], (DWORD)e.size());
    return e;
}
static wstr fileJoin(const wstr& a, const wstr& b) { return a.empty() || a.back() == L'\\' ? a + b : a + L"\\" + b; }
static wstr fileUp(const wstr& p) {     // the folder it is in; of a drive: empty = This PC
    if (p.size() <= 3) return L"";
    const size_t c = p.rfind(L'\\');
    if (!p.compare(0, 2, L"\\\\") && (c < 3 || p.find(L'\\', 2) == c)) return L"";  // \\server\share
    return c == wstr::npos ? L"" : c == 2 ? p.substr(0, 3) : p.substr(0, c);
}
static wstr fileLast(const wstr& p) { const size_t c = p.rfind(L'\\'); return c == wstr::npos || c + 1 == p.size() ? p : p.substr(c + 1); }
static wstr fileSize(uint64_t b) {
    wchar_t t[40];
    if (b < 1024) swprintf(t, 40, L"%d B", (int)b);
    else if (b < 1024 * 1000) swprintf(t, 40, L"%.0f KB", b / 1024.);
    else if (b < 1024ull * 1024 * 1000) swprintf(t, 40, b < 104857600 ? L"%.1f MB" : L"%.0f MB", b / 1048576.);
    else if (b < 1024ull * 1024 * 1024 * 1000) swprintf(t, 40, L"%.1f GB", b / 1073741824.);
    else swprintf(t, 40, L"%.2f TB", b / 1099511627776.);
    return t;
}
static wstr fileCount(size_t n) { wstr o = std::to_wstring(n); for (int i = (int)o.size() - 3; i > 0; i -= 3) o.insert(i, L","); return o; }
static wstr fileDate(uint32_t t) {
    if (!t) return L"";
    const uint64_t v = (t + 11644473600ull) * 10000000;
    const FILETIME f = { (DWORD)v, (DWORD)(v >> 32) };
    SYSTEMTIME u, l;
    if (!FileTimeToSystemTime(&f, &u) || !SystemTimeToTzSpecificLocalTime(0, &u, &l)) return L"";
    wchar_t a[64] = L"", b[64] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &l, 0, a, 64, 0);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &l, 0, b, 64);
    return wstr(a) + L"  " + b;
}
static wstr fileType(const FileItem& f) {
    if (f.dir) return f.path.size() == 3 ? L"Drive" : L"Folder";
    static std::map<wstr, wstr> known;
    const wstr e = fileExt(f.name);
    auto i = known.find(e);
    if (i != known.end()) return i->second;
    SHFILEINFOW s = {};
    auto ask = SYS("shell32.dll", SHGetFileInfoW);
    if (ask) ask((L"x" + e).c_str(), FILE_ATTRIBUTE_NORMAL, &s, sizeof s, SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES);
    return known[e] = s.szTypeName[0] ? s.szTypeName : L"File";
}
static bool fileOneOf(const wstr& e, std::initializer_list<const wchar_t*> l) { for (auto i : l) if (e == i) return true; return false; }

// ================================================================ reading the open folder, on its own thread that then waits for changes
static volatile LONG g_listTurn;        // another number: the thread of before ends
struct ListJob { HWND to; LONG turn; wstr path; bool hidden; };
static bool fileRead(const ListJob& j, FileList& o) {
    WIN32_FIND_DATAW f;
    const wstr at = j.path.compare(0, 2, L"\\\\") ? L"\\\\?\\" + j.path : j.path;
    HANDLE h = FindFirstFileExW(fileJoin(at, L"*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, 0, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;  // an empty drive
    do {
        if (!wcscmp(f.cFileName, L".") || !wcscmp(f.cFileName, L"..")) continue;
        if (!j.hidden && (f.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        FileItem i;
        i.name = f.cFileName; i.attr = f.dwFileAttributes; i.dir = (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        i.size = i.dir ? 0 : (uint64_t)f.nFileSizeHigh << 32 | f.nFileSizeLow;
        const uint64_t t = ((uint64_t)f.ftLastWriteTime.dwHighDateTime << 32 | f.ftLastWriteTime.dwLowDateTime) / 10000000;
        i.time = t > 11644473600ull ? (uint32_t)(t - 11644473600ull) : 0;
        o.items.push_back(std::move(i));
    } while (j.turn == g_listTurn && FindNextFileW(h, &f));
    FindClose(h);
    return true;
}
static DWORD WINAPI listThread(void* p) {
    const ListJob j = *(ListJob*)p;
    delete (ListJob*)p;
    auto stamp = [&] { WIN32_FILE_ATTRIBUTE_DATA a = {}; GetFileAttributesExW(j.path.c_str(), GetFileExInfoStandard, &a); return (uint64_t)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime; };
    // Waiting for news holds the folder open, and a disk with an open folder cannot be ejected: only on disks that stay in the PC.
    HANDLE news = findWatches(j.path) ? FindFirstChangeNotificationW(j.path.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES) : INVALID_HANDLE_VALUE;
    while (j.turn == g_listTurn) {
        const uint64_t was = stamp();
        FileList* o = new FileList;
        o->turn = j.turn;
        o->ok = fileRead(j, *o);
        const bool ok = o->ok;
        if (j.turn != g_listTurn || !PostMessageW(j.to, WM_APP_LIST, 0, (LPARAM)o)) { delete o; break; }
        bool change = false;
        for (int n = 1; !change && j.turn == g_listTurn; n++) {
            if (news != INVALID_HANDLE_VALUE) change = WaitForSingleObject(news, 200) == WAIT_OBJECT_0;
            else { Sleep(200); if (!(n % 8)) change = stamp() != was || !ok; }
        }
        for (int n = 0; n < 3 && j.turn == g_listTurn; n++) {  // copying brings many at once
            Sleep(100);
            while (news != INVALID_HANDLE_VALUE && WaitForSingleObject(news, 0) == WAIT_OBJECT_0) if (!FindNextChangeNotification(news)) { FindCloseChangeNotification(news); news = INVALID_HANDLE_VALUE; }
        }
    }
    if (news != INVALID_HANDLE_VALUE) FindCloseChangeNotification(news);
    return 0;
}

// ================================================================ the drives: a sleeping disk answers late, so not in the window's thread
static SRWLOCK g_driveLock = SRWLOCK_INIT;
static std::vector<FileDrive> g_fileDrives;
static volatile LONG g_driveBusy;
static DWORD WINAPI driveThread(void* to) {
    std::vector<FileDrive> o;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, 0);  // no "insert a disk"
    const DWORD m = GetLogicalDrives();
    for (int i = 0; i < 26; i++) if (m >> i & 1) {
        FileDrive d;
        d.root = { (wchar_t)(L'A' + i), L':', L'\\' };
        wchar_t n[MAX_PATH] = L"";
        const UINT t = GetDriveTypeW(d.root.c_str());
        GetVolumeInformationW(d.root.c_str(), n, MAX_PATH, 0, 0, 0, 0, 0);
        ULARGE_INTEGER a = {}, b = {};
        if (GetDiskFreeSpaceExW(d.root.c_str(), &a, &b, 0)) { d.all = b.QuadPart; d.left = a.QuadPart; }
        d.name = (n[0] ? wstr(n) : t == DRIVE_CDROM ? L"Disc" : t == DRIVE_REMOTE ? L"Network" : t == DRIVE_REMOVABLE ? L"Removable" : L"Local Disk") + L" (" + d.root.substr(0, 2) + L")";
        o.push_back(d);
    }
    AcquireSRWLockExclusive(&g_driveLock); g_fileDrives.swap(o); ReleaseSRWLockExclusive(&g_driveLock);
    InterlockedExchange(&g_driveBusy, 0);
    PostMessageW((HWND)to, WM_APP_FILES, FM_DRIVES, 0);
    return 0;
}
static void drivesAsk(HWND to) {
    if (InterlockedExchange(&g_driveBusy, 1)) return;
    if (HANDLE h = CreateThread(0, 0, driveThread, to, 0, 0)) CloseHandle(h); else g_driveBusy = 0;
}

// ================================================================ copying, moving, deleting: Windows does it, with its own progress, questions and rights
enum { W_COPY, W_MOVE, W_BIN, W_DELETE, W_RENAME };
struct FileWork { HWND to; int kind; std::vector<wstr> what; wstr where; };
static DWORD WINAPI workThread(void* p) {
    FileWork* j = (FileWork*)p;
    wstr said;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
    IFileOperation* op = 0;
    if (parse && SUCCEEDED(SYS("ole32.dll", CoCreateInstance)(CLSID_FileOperation, 0, CLSCTX_ALL, IID_IFileOperation, (void**)&op)) && op) {
        DWORD f = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR;
        if (j->kind == W_BIN) f = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING;  // it still asks when something is too big for the Recycle Bin
        if (j->kind == W_DELETE) f = 0;  // Windows asks
        if (j->kind == W_COPY && !j->what.empty() && !_wcsicmp(fileUp(j->what[0]).c_str(), j->where.c_str())) f |= FOF_RENAMEONCOLLISION;
        op->SetOperationFlags(f);
        // no owner: closing the explorer must not stop it
        IShellItem* into = 0;
        bool ok = true;
        if (j->kind == W_COPY || j->kind == W_MOVE) ok = SUCCEEDED(parse(j->where.c_str(), 0, IID_IShellItem, (void**)&into)) && into;
        size_t n = 0;
        for (auto& w : j->what) {
            IShellItem* i = 0;
            if (!ok || FAILED(parse(w.c_str(), 0, IID_IShellItem, (void**)&i)) || !i) continue;
            const HRESULT r = j->kind == W_COPY ? op->CopyItem(i, into, 0, 0) : j->kind == W_MOVE ? op->MoveItem(i, into, 0, 0) : j->kind == W_RENAME ? op->RenameItem(i, j->where.c_str(), 0) : op->DeleteItem(i, 0);
            if (SUCCEEDED(r)) n++;
            i->Release();
        }
        BOOL cut = FALSE;
        const HRESULT r = n ? op->PerformOperations() : E_FAIL;
        op->GetAnyOperationsAborted(&cut);
        const wstr many = n == 1 ? L"1 item" : fileCount(n) + L" items";
        if (!n) said = L"It is not there any more.";
        else if (r == HRESULT_FROM_WIN32(ERROR_CANCELLED) || r == (HRESULT)0x80270000 || cut) said = L"Stopped. Not everything was done.";
        else if (FAILED(r)) said = L"Windows could not do this.";
        else if (j->kind != W_RENAME) said = many + (j->kind == W_COPY ? L" copied." : j->kind == W_MOVE ? L" moved." : j->kind == W_BIN ? L" moved to the Recycle Bin." : L" deleted.");
        if (into) into->Release();
        op->Release();
    } else said = L"Windows could not do this.";
    SYS("ole32.dll", CoUninitialize)();
    wstr* t = new wstr(said);
    if (!PostMessageW(j->to, WM_APP_FILES, FM_DONE, (LPARAM)t)) delete t;
    delete j;
    return 0;
}
static DWORD WINAPI linkThread(void* p) {  // a shortcut to a folder opens here, anything else as always
    FileWork* j = (FileWork*)p;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const wstr to = deskTarget(j->where);
    const DWORD a = to.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(to.c_str());
    SYS("ole32.dll", CoUninitialize)();
    wstr* t = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? new wstr(to) : 0;
    if (!t) deskOpen(j->where, 0);
    else if (!PostMessageW(j->to, WM_APP_FILES, FM_GO, (LPARAM)t)) delete t;
    delete j;
    return 0;
}
static DWORD WINAPI withThread(void* p) {  // "openas" is no verb of most files, Windows has a call of its own for it
    wstr* f = (wstr*)p;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    AllowSetForegroundWindow(ASFW_ANY);  // the choice is shown by another process
    const OPENASINFO o = { f->c_str(), 0, OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_EXEC };
    if (auto ask = SYS("shell32.dll", SHOpenWithDialog)) ask(0, &o);
    SYS("ole32.dll", CoUninitialize)();
    delete f;
    return 0;
}
static DWORD WINAPI propThread(void* p) {
    wstr* f = (wstr*)p;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    SHELLEXECUTEINFOW e = {};
    e.cbSize = sizeof e; e.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC; e.lpVerb = L"properties"; e.lpFile = f->c_str(); e.nShow = SW_SHOWNORMAL;
    auto run = SYS("shell32.dll", ShellExecuteExW);
    if (run && run(&e)) {               // the sheet of Windows lives as long as this thread
        const DWORD me = GetCurrentThreadId();
        MSG m;
        for (int idle = 0; idle < 30;) {
            while (PeekMessageW(&m, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            bool open = false;
            EnumThreadWindows(me, [](HWND h, LPARAM l) -> BOOL { if (IsWindowVisible(h)) *(bool*)l = true; return TRUE; }, (LPARAM)&open);
            idle = open ? 0 : idle + 1;
            MsgWaitForMultipleObjects(0, 0, FALSE, 100, QS_ALLINPUT);
        }
    }
    SYS("ole32.dll", CoUninitialize)();
    delete f;
    return 0;
}
static void fileThread(LPTHREAD_START_ROUTINE f, void* p) { if (HANDLE h = CreateThread(0, 0, f, p, 0, 0)) CloseHandle(h); }

// the clipboard as Windows Explorer writes it, so both understand each other
static UINT dropEffect() { static const UINT f = RegisterClipboardFormatW(L"Preferred DropEffect"); return f; }
static bool clipFiles(HWND w, const std::vector<wstr>& l, bool cut) {
    if (l.empty() || !OpenClipboard(w)) return false;
    EmptyClipboard();
    size_t n = 1;
    for (auto& i : l) n += i.size() + 1;
    bool ok = false;
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + n * 2)) {
        DROPFILES* d = (DROPFILES*)GlobalLock(h);
        d->pFiles = sizeof *d; d->fWide = TRUE;
        wchar_t* t = (wchar_t*)(d + 1);
        for (auto& i : l) { memcpy(t, i.c_str(), (i.size() + 1) * 2); t += i.size() + 1; }
        GlobalUnlock(h);
        ok = SetClipboardData(CF_HDROP, h) != 0;
        if (!ok) GlobalFree(h);
    }
    if (HGLOBAL h = ok ? GlobalAlloc(GMEM_MOVEABLE, 4) : 0) {
        *(DWORD*)GlobalLock(h) = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY | DROPEFFECT_LINK;
        GlobalUnlock(h);
        if (!SetClipboardData(dropEffect(), h)) GlobalFree(h);
    }
    CloseClipboard();
    return ok;
}
static bool clipText(HWND w, const wstr& v) {
    if (!OpenClipboard(w)) return false;
    EmptyClipboard();
    bool ok = false;
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (v.size() + 1) * 2)) { memcpy(GlobalLock(h), v.c_str(), (v.size() + 1) * 2); GlobalUnlock(h); ok = SetClipboardData(CF_UNICODETEXT, h) != 0; if (!ok) GlobalFree(h); }
    CloseClipboard();
    return ok;
}
static std::vector<wstr> clipRead(HWND w, bool& cut) {
    std::vector<wstr> o;
    cut = false;
    auto ask = SYS("shell32.dll", DragQueryFileW);
    if (!ask || !OpenClipboard(w)) return o;
    if (HDROP d = (HDROP)GetClipboardData(CF_HDROP)) for (UINT i = 0, n = ask(d, 0xFFFFFFFF, 0, 0); i < n; i++) {
        wstr p(ask(d, i, 0, 0) + 1, 0);
        p.resize(ask(d, i, &p[0], (UINT)p.size()));
        if (!p.empty()) o.push_back(p);
    }
    if (HANDLE h = GetClipboardData(dropEffect())) if (DWORD* e = (DWORD*)GlobalLock(h)) { cut = (*e & DROPEFFECT_MOVE) && !(*e & DROPEFFECT_COPY); GlobalUnlock(h); }
    CloseClipboard();
    return o;
}

// ================================================================ dragged files
struct FilesWin;
static UINT clipId(LPCWSTR n) { return RegisterClipboardFormatW(n); }
static bool dataHas(IDataObject* d, UINT f) { FORMATETC e = { (CLIPFORMAT)f, 0, DVASPECT_CONTENT, -1, (DWORD)-1 }; return d->QueryGetData(&e) == S_OK; }
static void dataPut(IDataObject* d, UINT f, const void* p, size_t n) {
    FORMATETC e = { (CLIPFORMAT)f, 0, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM m = {};
    m.tymed = TYMED_HGLOBAL; m.hGlobal = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!m.hGlobal) return;
    memcpy(GlobalLock(m.hGlobal), p, n); GlobalUnlock(m.hGlobal);
    if (FAILED(d->SetData(&e, &m, TRUE))) GlobalFree(m.hGlobal);
}
static std::vector<wstr> dataFiles(IDataObject* d) {
    std::vector<wstr> o;
    FORMATETC e = { CF_HDROP, 0, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM m = {};
    auto ask = SYS("shell32.dll", DragQueryFileW);
    if (!ask || FAILED(d->GetData(&e, &m))) return o;
    for (UINT i = 0, n = ask((HDROP)m.hGlobal, 0xFFFFFFFF, 0, 0); i < n; i++) {
        wstr p(ask((HDROP)m.hGlobal, i, 0, 0) + 1, 0);
        p.resize(ask((HDROP)m.hGlobal, i, &p[0], (UINT)p.size()));
        if (!p.empty()) o.push_back(p);
    }
    SYS("ole32.dll", ReleaseStgMedium)(&m);
    return o;
}
// what is held over the window; there is one window, so there is one of these
struct FileDrop : IDropTarget {
    IDropTargetHelper* help = 0;        // draws the picture of what is dragged
    IDataObject* data = 0;
    std::vector<wstr> files; bool other = false;  // other = no files yet: a picture of a browser, a mail
    Zone on = {}; wstr to; DWORD effect = 0; ULONGLONG since = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i, void** o) override { if (i == IID_IUnknown || i == IID_IDropTarget) { *o = this; return S_OK; } *o = 0; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* d, DWORD k, POINTL p, DWORD* e) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD k, POINTL p, DWORD* e) override;
    HRESULT STDMETHODCALLTYPE DragLeave() override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD k, POINTL p, DWORD* e) override;
    void look(DWORD k, POINTL p, DWORD allowed);
    void over_();
};
static FileDrop g_drop;

// ================================================================ the window
struct FileTab { wstr path, query; std::vector<wstr> back, fwd; bool all = false; float at = 0; };
struct FileSide { int ico; wstr name, path; };

struct FilesWin : Pane {
    enum { E_MOVE = 1, E_TAB, E_TABX, E_PLUS, E_MIN, E_MAX, E_CLOSE, E_GLASS, E_BACK, E_FWD, E_UP, E_FRESH, E_CRUMB, E_ADDR, E_FIND, E_CLEAR, E_NEW, E_CUT, E_COPY, E_PASTE, E_NAME, E_DEL, E_SORT, E_VIEW,
           E_SCOPE, E_SIDE, E_HEAD, E_ITEM, E_EMPTY, E_EDIT, E_BAR, E_EDGE, E_LOOK };
    enum { M_OPEN = 1, M_TAB, M_WITH, M_CUT, M_COPY, M_PATH, M_RENAME, M_DEL, M_WIN, M_PROP, M_WHERE, M_NEW, M_PASTE, M_FRESH, M_HIDDEN, M_LIST, M_GRID, M_UP, M_SORT = 50 };
    static constexpr float MINW = 760, MINH = 460, TOP = 134, LEFT = 218, ROWH = 30, CELLW = 118, CELLH = 122, CARDW = 236, CARDH = 78;
    enum { N_NAME, N_DATE, N_TYPE, N_SIZE };
    std::vector<FileTab> tabs = { FileTab() };
    int tab = 0;
    std::vector<FileItem> items;
    std::vector<FileSide> side;
    std::vector<FileDrive> drives;
    std::map<wstr, Surf> icons;
    std::map<int, wstr> asking; int askNo = 0, flight[3] = {};  // pictures on their way
    Field box, addr, edit;
    wstr note, file, choose, editing;   // choose = select this one when the folder was read; editing = the name that is being changed
    std::vector<wstr> cutting;
    ULONGLONG noteAt = 0, clickAt = 0, askedAt = 0, loadAt = 0;
    int cur = -1, anchor = -1, clickI = -1, sort = N_NAME, how = FS_BEST, edge = 0;
    unsigned seq = 0, version = 0; size_t total = 0; float took = 0; bool known = true;
    bool slider = false;               // how much is seen through it: only there when it was asked for
    DWORD stepAt = 0, upAt[2] = {};    // worn mouse buttons click twice
    bool down = false, howDown = false, grid = false, hidden = false, loading = false, bad = false, again = false, moving = false, grab = false, band = false, startEdit = false, later = false;  // later = the folder changed while a name was edited
    float at = 0, goal = 0, sideAt = 0, wide = 1060, high = 660, clear = 1, gx = 0, gy = 0, grabAt = 0, bx = 0, by = 0, cx = 0, cy = 0;
    DWORD letters = 0;
    RECT want = {}, was = {}, small_ = {}; POINT from = {};
    FindState st;

    static TextOpt font(float size, int weight = 400, int align = AL_LEFT) { TextOpt o; o.size = size; o.weight = weight; o.align = align; return o; }
    static bool held_(int k) { return GetKeyState(k) < 0; }
    FileTab& t() { return tabs[tab]; }
    const wstr& path() const { return tabs[tab].path; }
    bool searching() const { return !box.t.empty(); }
    bool home() const { return path().empty() && !searching(); }
    wstr full_(const FileItem& f) const { return f.path.empty() ? fileJoin(path(), f.name) : f.path; }
    wstr title(const FileTab& o) const { return !o.query.empty() ? L"Search: " + o.query : o.path.empty() ? L"This PC" : o.path.size() == 3 ? driveName(o.path) : fileLast(o.path); }
    wstr driveName(const wstr& root) const { for (auto& d : drives) if (!_wcsicmp(d.root.c_str(), root.c_str())) return d.name; return root.substr(0, 2); }

    // ------------------------------------------------ opening and closing
    void open(POINT p) {
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
        const float W = max(MINW, min(wide, (mi.rcWork.right - mi.rcWork.left) / S - 24)), H = max(MINH, min(high, (mi.rcWork.bottom - mi.rcWork.top) / S - 24));
        solid = .97f * (1 - clear);
        normal = through = true; moving = grab = band = false;
        box.most = 200; addr.most = 1000; edit.most = 255;
        box.set(t().query); box.on = addr.on = false; editing.clear(); note.clear(); full = slider = false; edge = 0;
        if (side.empty()) {
            static const struct { const GUID* id; int ico; const wchar_t* name; } K[] = { { &FOLDERID_Desktop, IC_DESKTOP, L"Desktop" }, { &FOLDERID_Documents, IC_FILE, L"Documents" }, { &FOLDERID_Downloads, IC_DOWNLOAD, L"Downloads" }, { &FOLDERID_Pictures, IC_PICTURE, L"Pictures" }, { &FOLDERID_Music, IC_MUSIC, L"Music" }, { &FOLDERID_Videos, IC_VIDEO, L"Videos" } };
            auto ask = SYS("shell32.dll", SHGetKnownFolderPath);
            for (auto& k : K) { PWSTR v = 0; if (ask && SUCCEEDED(ask(*k.id, 0, 0, &v)) && v) side.push_back({ k.ico, k.name, v }); if (v) SYS("ole32.dll", CoTaskMemFree)(v); }
            side.push_back({ IC_PC, L"This PC", L"" });
        }
        if (!show(W, H, (int)((mi.rcMonitor.left + mi.rcMonitor.right - W * S) / 2), (int)((mi.rcWork.top + mi.rcWork.bottom - H * S) / 2), 20, true)) return;
        listen();
        findStart(file.substr(0, file.rfind(L'\\')) + L"\\index");
        static bool once;
        if (!once) { once = true; for (int i = (int)side.size(); i--;) if (!side[i].path.empty()) findNear(side[i].path); }  // most of what is looked for is there
        letters = GetLogicalDrives();
        drivesAsk(wnd);
        fresh();
        name_();
        static bool warm;               // the first menu would take long: the other apps are loaded now, and what they have is known then
        if (!warm) { warm = true; wchar_t me[MAX_PATH] = L""; GetModuleFileNameW(0, me, MAX_PATH); early.push_back({ shellAsk({ me }, L"", false), L".exe", me }); early.push_back({ shellAsk({ fileUp(me) }, L"", false), L"/", fileUp(me) }); early.push_back({ shellAsk({}, fileUp(me), false), L"*", fileUp(me) }); }
        if (HICON i = LoadIconW(GetModuleHandleW(0), MAKEINTRESOURCEW(1))) { SendMessageW(wnd, WM_SETICON, ICON_BIG, (LPARAM)i); SendMessageW(wnd, WM_SETICON, ICON_SMALL, (LPARAM)i); }
    }
    void name_() { if (wnd) SetWindowTextW(wnd, (title(t()) + L" - File Explorer").c_str()); }
    void save() {
        if (!file.empty()) writeFile(file, "width=" + std::to_string((int)wide) + "\nheight=" + std::to_string((int)high) + "\nglass=" + std::to_string((int)(clear * 100 + .5f)) + "\ngrid=" + (grid ? "1" : "0") + "\nhidden=" + (hidden ? "1" : "0") + "\nsort=" + std::to_string(sort) + "\ndown=" + (down ? "1" : "0") + "\n");
    }
    void load(const wstr& f) {
        file = f;
        const std::string s = readFile(f);
        auto get = [&](const char* k, int v, int lo, int hi) { const size_t p = s.find(k); return p == std::string::npos ? v : max(lo, min(hi, atoi(s.c_str() + p + strlen(k)))); };
        wide = (float)get("width=", (int)wide, (int)MINW, 6000); high = (float)get("height=", (int)high, (int)MINH, 4000); clear = get("glass=", 100, 0, 100) / 100.f;
        grid = get("grid=", 0, 0, 1) != 0; hidden = get("hidden=", 0, 0, 1) != 0; sort = get("sort=", 0, 0, 3); down = get("down=", 0, 0, 1) != 0;
    }
    void closed() override {
        flight[0] = flight[1] = flight[2] = 0;
        asking.clear();
        if (again) return;
        InterlockedIncrement(&g_listTurn);
        keepTab();
        for (auto& i : icons) i.second.release();
        icons.clear(); std::vector<FileItem>().swap(items);
        edge = 0;
    }
    bool stays() override { return true; }
    void watch() override { KillTimer(wnd, 3); }
    void say(const wstr& s) { note = s; noteAt = GetTickCount64(); }

    // ------------------------------------------------ where we are
    void keepTab() { t().query = box.t; t().at = goal; }
    void fresh() {                      // read it again
        const LONG turn = InterlockedIncrement(&g_listTurn);
        later = false;
        if (searching()) { ask(); return; }
        bad = false;
        if (path().empty()) { loading = false; homeItems(); return; }
        loading = true; loadAt = GetTickCount64();
        findNear(path());
        fileThread(listThread, new ListJob{ wnd, turn, path(), hidden });
    }
    void homeItems() {
        std::vector<FileItem> o;
        for (auto& d : drives) { FileItem i; i.name = d.name; i.path = d.root; i.dir = true; i.size = d.all - d.left; o.push_back(i); }
        take(o);
    }
    void take(std::vector<FileItem>& o) {  // new items; what was selected stays so
        std::map<wstr, int> sel;
        wstr c = choose;
        if (cur >= 0 && cur < (int)items.size() && c.empty()) c = items[cur].path.empty() ? items[cur].name : items[cur].path;
        for (auto& i : items) if (i.sel) sel[i.path.empty() ? i.name : i.path] = 1;
        items.swap(o);
        if (!searching()) arrange();
        cur = anchor = -1;
        for (int i = 0; i < (int)items.size(); i++) {
            const wstr& k = items[i].path.empty() ? items[i].name : items[i].path;
            items[i].sel = choose.empty() ? sel.count(k) != 0 : !_wcsicmp(k.c_str(), choose.c_str());
            if (!c.empty() && !_wcsicmp(k.c_str(), c.c_str())) cur = anchor = i;
        }
        const bool found = !choose.empty() && cur >= 0;
        if (found) { seen(cur); if (startEdit) rename(); }
        if (found || !loading) { choose.clear(); startEdit = false; }
        goal = max(0.f, min(goal, most())); at = max(0.f, min(at, most()));
        redraw();
    }
    void arrange() {
        static const auto cmp = SYS("shlwapi.dll", StrCmpLogicalW);
        if (path().empty()) return;
        auto names = [&](const FileItem& a, const FileItem& b) { return cmp ? cmp(a.name.c_str(), b.name.c_str()) : _wcsicmp(a.name.c_str(), b.name.c_str()); };
        std::sort(items.begin(), items.end(), [&](const FileItem& a, const FileItem& b) {
            if (a.dir != b.dir) return a.dir;
            int c = 0;
            if (sort == N_DATE) c = a.time < b.time ? -1 : a.time > b.time;
            else if (sort == N_SIZE) c = a.size < b.size ? -1 : a.size > b.size;
            else if (sort == N_TYPE && !a.dir) { const size_t x = a.name.rfind(L'.'), y = b.name.rfind(L'.'); c = _wcsicmp(x == wstr::npos ? L"" : a.name.c_str() + x, y == wstr::npos ? L"" : b.name.c_str() + y); }
            if (!c) { c = names(a, b); if (sort != N_NAME) return c < 0; }
            return down ? c > 0 : c < 0;
        });
    }
    void away() { loading = false; editing.clear(); addr.on = false; cur = anchor = clickI = -1; items.clear(); band = false; cutNote(); glow.off(); }
    void cutNote() { note.clear(); }
    void enter(const wstr& p, bool past = true) {  // another folder in this tab
        if (past && path() != p) { t().back.push_back(here()); t().fwd.clear(); }
        away();
        box.clear(); box.on = false;
        t().path = p; t().query.clear();
        at = goal = 0;
        fresh(); name_();
    }
    wstr here() { return box.t.empty() ? path() : path() + L"|" + box.t; }  // | is never in a path
    bool calm() {                      // false = the click of before, once more
        const DWORD n = (DWORD)GetMessageTime();
        if (stepAt && n - stepAt < 250) return false;
        stepAt = n ? n : 1;
        return true;
    }
    void step(bool back) {
        auto &a = back ? t().back : t().fwd, &b = back ? t().fwd : t().back;
        if (back && searching()) { choose.clear(); box.clear(); away(); at = goal = 0; fresh(); name_(); redraw(); return; }
        if (a.empty()) return;
        wstr to = a.back(), q;
        const wstr was_ = path();
        a.pop_back(); b.push_back(here());
        const size_t c = to.find(L'|');
        if (c != wstr::npos) { q = to.substr(c + 1); to.resize(c); }
        if (back && (!q.empty() || fileUp(was_) == to)) choose = !q.empty() || to.empty() ? was_ : fileLast(was_);
        enter(to, false);
        if (!q.empty()) { box.set(q); t().query = q; items.clear(); took = -1; fresh(); name_(); }
        redraw();
    }
    void up() {
        if (path().empty()) return;
        const wstr was_ = path(), to = fileUp(was_);
        choose = to.empty() ? was_ : fileLast(was_);
        enter(to);
        redraw();
    }
    void pickTab(int i) {
        if (i < 0 || i >= (int)tabs.size()) return;
        keepTab();
        away();
        tab = i;
        box.set(t().query); box.on = false;
        at = goal = t().at;
        fresh(); name_(); redraw();
    }
    void newTab(const wstr& p) {
        if (tabs.size() >= 30) return;
        keepTab();
        FileTab n; n.path = p;
        tabs.insert(tabs.begin() + tab + 1, n);
        away(); tab++;
        box.clear(); box.on = false; at = goal = 0;
        fresh(); name_(); redraw();
    }
    void dropTab(int i) {
        if (tabs.size() < 2) { close(); return; }
        if (i != tab) { tabs.erase(tabs.begin() + i); if (i < tab) tab--; redraw(); return; }
        away();
        tabs.erase(tabs.begin() + i);
        tab = min(tab, (int)tabs.size() - 1);
        box.set(t().query); box.on = false; at = goal = t().at;
        fresh(); name_(); redraw();
    }
    void ask() {                        // the search
        askedAt = GetTickCount64();
        version = findState().version;
        findAsk(wnd, ++seq, box.t, t().all ? L"" : path(), how, howDown);
    }
    void typed() {                      // the text of the search is another one
        if (t().query.empty()) took = -1;
        t().query = box.t;
        for (auto& i : items) i.sel = false;
        cur = anchor = -1; editing.clear(); goal = at = 0;
        if (!searching()) items.clear();
        fresh(); name_(); redraw();
    }
    void run(int i) {
        if (i < 0 || i >= (int)items.size()) return;
        const wstr p = full_(items[i]);
        if (items[i].dir) { enter(p); redraw(); return; }
        if (fileExt(p) == L".lnk") fileThread(linkThread, new FileWork{ wnd, 0, {}, p });
        else deskOpen(p, 0);
    }
    void runAll() {
        std::vector<int> l;
        for (int i = 0; i < (int)items.size(); i++) if (items[i].sel) l.push_back(i);
        if (l.size() == 1) { run(l[0]); return; }
        if (l.size() > 15) { say(L"That are too many to open at once."); redraw(); return; }
        for (int i : l) if (!items[i].dir) run(i);
    }
    void typedAddress() {
        wstr v = addr.t;
        while (!v.empty() && (v.back() == L' ' || v.back() == L'"')) v.pop_back();
        while (!v.empty() && v[0] == L'"') v.erase(0, 1);
        wchar_t b[2048] = L"";
        if (ExpandEnvironmentStringsW(v.c_str(), b, 2048)) v = b;
        std::replace(v.begin(), v.end(), L'/', L'\\');
        while (v.size() > 3 && v.back() == L'\\') v.pop_back();
        if (v.size() == 2 && v[1] == L':') v += L'\\';
        addr.on = false;
        if (v.empty() || !_wcsicmp(v.c_str(), L"This PC")) { enter(L""); return; }
        if (v.compare(0, 2, L"\\\\")) {
            const DWORD a = v.size() > 2 && v[1] == L':' ? GetFileAttributesW(v.c_str()) : INVALID_FILE_ATTRIBUTES;
            if (a == INVALID_FILE_ATTRIBUTES) { say(L"There is no folder \x201C" + v + L"\x201D."); return; }
            if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { deskOpen(v, 0); return; }
            wchar_t l[2048] = L"";      // with its capitals as they are on the disk
            if (GetLongPathNameW(v.c_str(), l, 2048)) v = l;
            v[0] = (wchar_t)towupper(v[0]);
        }
        enter(v);
    }

    // ------------------------------------------------ what is done to files
    std::vector<wstr> chosen() const { std::vector<wstr> o; for (auto& i : items) if (i.sel) o.push_back(full_(i)); return o; }
    int count() const { int n = 0; for (auto& i : items) n += i.sel; return n; }
    bool canPut() const { return !path().empty() && !searching() && !bad; }
    bool canTake() const { return !home() && count() > 0; }
    void work(int kind, const std::vector<wstr>& what, const wstr& where = L"") { if (!what.empty()) fileThread(workThread, new FileWork{ wnd, kind, what, where }); }
    void take_(bool cut) {
        if (!canTake()) return;
        const auto l = chosen();
        if (!clipFiles(wnd, l, cut)) { say(L"Another app is using the clipboard. Try again."); return; }
        cutting.clear();
        if (cut) cutting = l;
        say((l.size() == 1 ? L"1 item" : fileCount(l.size()) + L" items") + (cut ? L" ready to move." : L" copied."));
    }
    void put() {
        if (!canPut()) return;
        bool cut = false;
        const auto l = clipRead(wnd, cut);
        if (l.empty()) { say(L"There are no files to paste."); return; }
        if (cut && !_wcsicmp(fileUp(l[0]).c_str(), path().c_str())) { cutting.clear(); return; }  // they are here already
        say(cut ? L"Moving..." : L"Copying...");
        work(cut ? W_MOVE : W_COPY, l, path());
        cutting.clear();
        if (cut && OpenClipboard(wnd)) { EmptyClipboard(); CloseClipboard(); }
    }
    void remove(bool forever) { if (canTake()) work(forever ? W_DELETE : W_BIN, chosen()); }
    void rename() {
        if (home() || cur < 0 || cur >= (int)items.size()) return;
        for (auto& i : items) i.sel = false;
        items[cur].sel = true;
        editing = full_(items[cur]);
        const wstr n = fileLast(editing);
        const size_t d = n.rfind(L'.');
        edit.set(n); edit.pick(0, items[cur].dir || d == wstr::npos || !d ? (int)n.size() : (int)d);
        edit.on = true; box.on = addr.on = false;
        seen(cur); redraw();
    }
    void renamed(bool yes) {
        if (editing.empty()) return;
        const wstr was_ = editing;
        wstr n = edit.t;
        while (!n.empty() && (n.back() == L' ' || n.back() == L'.')) n.pop_back();
        editing.clear(); edit.on = false;
        if (!yes || n.empty() || n == fileLast(was_)) return;
        if (n.find_first_of(L"\\/:*?\"<>|") != wstr::npos) { say(L"A name cannot contain \\ / : * ? \" < > |"); return; }
        if (_wcsicmp(n.c_str(), fileLast(was_).c_str()) && GetFileAttributesW(fileJoin(was_.substr(0, was_.rfind(L'\\')), n).c_str()) != INVALID_FILE_ATTRIBUTES) { say(L"There is already something named " + n + L" here."); return; }
        if (!searching()) { choose = n; for (auto& i : items) if (full_(i) == was_) i.name = n; }
        work(W_RENAME, { was_ }, n);
    }
    void make() {
        if (!canPut()) return;
        for (int i = 1; i < 1000; i++) {
            const wstr n = i == 1 ? L"New Folder" : L"New Folder (" + std::to_wstring(i) + L")";
            if (CreateDirectoryW(fileJoin(path(), n).c_str(), 0)) { choose = n; startEdit = true; fresh(); return; }
            if (GetLastError() != ERROR_ALREADY_EXISTS) break;
        }
        say(L"A folder cannot be made here. It may need administrator rights.");
    }

    // ------------------------------------------------ the place of everything
    bool rows() const { return searching() || (!grid && !home()); }
    float top() const { return rows() ? TOP + 30 : TOP + 4; }
    float tall() const { return h - 38 - top(); }
    float across() const { return w - LEFT - 24; }
    int cols() const { return rows() ? 1 : max(1, (int)(across() / (home() ? CARDW : CELLW))); }
    float line_() const { return rows() ? ROWH : home() ? CARDH : CELLH; }
    void cell(int i, float& x, float& y, float& W, float& H) const {
        const int n = cols();
        W = across() / n; H = line_();
        x = LEFT + (i % n) * W; y = top() + (i / n) * H - at;
    }
    float most() const { return max(0.f, ((int)items.size() + cols() - 1) / cols() * line_() + 6 - tall()); }
    void seen(int i) {                  // scrolls so that it is in sight
        const float y = (i / cols()) * line_();
        if (y < goal) goal = y;
        if (y + line_() > goal + tall()) goal = y + line_() - tall();
        goal = max(0.f, min(goal, most()));
        roll();
    }
    static void CALLBACK rollProc(HWND h, UINT, UINT_PTR id, DWORD);
    void roll() { if (wnd && fabsf(goal - at) > .5f) SetTimer(wnd, 40, 10, rollProc); }
    void rolled() {
        const ULONGLONG n = GetTickCount64();
        static ULONGLONG last;
        const float ms = min(40.f, max(1.f, (float)(n - last)));
        last = n;
        at += (goal - at) * (1 - expf(-ms / 55));
        if (fabsf(goal - at) < .6f) { at = goal; KillTimer(wnd, 40); }
        redraw();
    }

    // ------------------------------------------------ pictures
    const Surf* icon(const FileItem& f, int px, bool thumb) {
        const wstr e = f.dir ? L"" : fileExt(f.name);
        const bool away_ = (f.attr & (FILE_ATTRIBUTE_OFFLINE | 0x400000 /*only online*/)) != 0;
        thumb = thumb && !f.dir && !away_ && fileOneOf(e, { L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".webp", L".tif", L".tiff", L".heic", L".avif", L".jfif", L".svg", L".ico", L".psd", L".mp4", L".mkv", L".mov", L".avi", L".webm", L".wmv", L".m4v", L".mp3", L".flac", L".m4a", L".pdf" });
        const bool own = thumb || (f.dir ? f.path.size() == 3 || (f.attr & (FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY)) != 0 : fileOneOf(e, { L".exe", L".lnk", L".ico", L".url", L".cur", L".ani", L".scr", L".msi" }));
        const wstr p = full_(f), k = (own ? p + L"|" + std::to_wstring(f.time) : f.dir ? wstr(L"\\") : e.empty() ? wstr(L".") : e) + (thumb ? L"|t" : L"|") + std::to_wstring(px);
        auto i = icons.find(k);
        if (i != icons.end()) { if (i->second.p || !thumb) return i->second.p ? &i->second : 0; return icon(f, px, false); }  // no thumbnail: its icon
        const int q = thumb ? 2 : 1;
        if (flight[q] >= (q == 2 ? 18 : 4)) return 0;
        for (auto& a : asking) if (a.second == k) return 0;
        flight[q]++; asking[++askNo] = k;
        static wchar_t win[MAX_PATH]; if (!win[0]) GetWindowsDirectoryW(win, MAX_PATH);
        deskAskIcon(wnd, askNo << 2 | q, f.dir && !own ? wstr(win) : p, px, q);  // one plain folder stands for all
        return 0;
    }
    void sign(Surf& s, const FileItem& f, float x, float y, float size, bool thumb, float a) {
        const Surf* p = icon(f, (int)(size * S + .5f), thumb);
        if (p) blit(s, *p, (int)(x * S), (int)(y * S), a);
        else glassIcon(s, f.dir ? IC_FOLDER : IC_FILE, x + size * .12f, y + size * .12f, size * .76f, ink(.55f * a));
    }
    void forget() {                     // pictures of folders that were left
        if (icons.size() < 1500) return;
        for (auto& i : icons) i.second.release();
        icons.clear();
    }

    // ------------------------------------------------ painting
    bool button(Surf& s, int id, int ico, float x, float y, float size, bool can, const wchar_t* name) {
        const bool on = can && zone(x, y, size, size, id);
        if (on) { lens(s, x, y, size, size, size / 2); tip(name, x + size / 2, y + size + 4, 50, 24); }
        glassIcon(s, ico, x + size / 2 - 8, y + size / 2 - 8, 16, ink(can ? .95f : .3f));
        return on;
    }
    void paint(Surf& s) override {
        forget();
        zone(0, 0, w, 52, E_MOVE, 0, SL_CARRY);
        paintTabs(s);
        // where we are
        button(s, E_BACK, IC_LEFT, 12, 52, 32, !t().back.empty() || searching(), L"Back");
        button(s, E_FWD, IC_RIGHT, 46, 52, 32, !t().fwd.empty(), L"Forward");
        button(s, E_UP, IC_UP, 80, 52, 32, !path().empty(), L"Up");
        button(s, E_FRESH, IC_REFRESH, 114, 52, 32, true, L"Refresh");
        const float fw = min(300.f, w * .28f), aw = w - 154 - fw - 24;
        paintAddress(s, 154, 52, aw);
        const float fx = w - 14 - fw;
        if (!box.on) box.lit = false;
        roundRect(s, fx, 52, fw, 32, 16, plate(box.on ? 1.4f : .8f));
        glassIcon(s, IC_SEARCH, fx + 11, 61, 14, ink(.75f));
        box.paint(*this, s, E_FIND, home() ? L"Search everything, instantly" : L"Search this folder", fx + 34, 52, fw - 64, 32, 13);
        if (searching()) { if (zone(w - 42, 56, 24, 24, E_CLEAR)) lens(s, w - 42, 56, 24, 24, 12); glassIcon(s, IC_CLOSE, w - 35, 63, 10, ink(.8f)); }
        // what can be done
        const bool some = canTake();
        float x = 14;
        auto word = [&](int id, int ico, const wchar_t* name, float W, bool can) {
            if (can && zone(x, 92, W, 32, id)) lens(s, x, 92, W, 32, 16);
            if (ico >= 0) glassIcon(s, ico, x + 12, 100, 16, ink(can ? .95f : .3f));
            text(s, name, x + 35, 99.5f, W - 42, ink(can ? 1 : .35f), font(13, 500));
            x += W + 2;
        };
        auto pic = [&](int id, int ico, const wchar_t* name, bool can) { button(s, id, ico, x, 92, 32, can, name); x += 35; };
        word(E_NEW, IC_PLUS, L"New Folder", 118, canPut());
        fillRect(s, x + 4, 100, 1, 16, ink(.18f)); x += 10;
        pic(E_CUT, IC_CUT, L"Cut", some); pic(E_COPY, IC_COPY, L"Copy", some); pic(E_PASTE, IC_PASTE, L"Paste", canPut()); pic(E_NAME, IC_EDIT, L"Rename", some && cur >= 0); pic(E_DEL, IC_TRASH, L"Delete", some);
        fillRect(s, x + 4, 100, 1, 16, ink(.18f)); x += 10;
        word(E_SORT, IC_SLIDERS, L"Sort", 78, !home());
        if (!searching()) word(E_VIEW, grid ? IC_LIST : IC_GRID, grid ? L"List" : L"Pictures", grid ? 74.f : 100.f, !home());
        const float lx = x;
        word(E_LOOK, -1, L"Glass", 84, true);
        circle(s, lx + 20, 108, 6.5f, 1.4f, ink(.95f));             // half full
        s.clip(lx + 20, 100, 8, 16); circle(s, lx + 20, 108, 6.5f, 0, ink(.95f)); s.unclip();
        if (slider) {                   // how much is seen through it
            const float X = x + 4, W_ = 84, k = X + 9 + (W_ - 18) * clear;
            zone(X, 92, W_, 32, E_GLASS, 0, SL_RIGHT);
            roundRect(s, X, 106, W_, 4, 2, ink(.2f));
            roundRect(s, X, 106, k - X, 4, 2, ink(.85f));
            softShadow(s, k - 9, 102.5f, 18, 12, 6, 4, .35f);
            roundRect(s, k - 9, 102, 18, 12, 6, { 0xFFFFFF, 1 });
            text(s, std::to_wstring((int)(clear * 100 + .5f)) + L"%", X + W_ + 8, 100, 40, ink(.85f), font(12, 600));
            x += W_ + 52;
        }
        if (searching() && !path().empty() && x < w - 250) {     // where it searches
            const float sx = w - 14 - 236;
            roundRect(s, sx, 93, 236, 30, 15, plate(.7f));
            roundRect(s, sx + 2 + (t().all ? 116 : 0), 95, 116, 26, 13, plate(1.5f));
            for (int i = 0; i < 2; i++) { zone(sx + 2 + i * 116, 95, 116, 26, E_SCOPE, i); text(s, i ? L"This PC" : L"This Folder", sx + 2 + i * 116, 99.5f, 116, ink((i != 0) == t().all ? 1 : .75f), font(12.5f, 600, AL_CENTER)); }
        }
        paintSide(s);
        paintItems(s);
        paintStatus(s);
        if (g_drop.effect) for (auto& z : zones) if (z.id == g_drop.on.id && z.arg == g_drop.on.arg && z.id != E_EMPTY && (z.id != E_ITEM || (z.arg < (int)items.size() && items[z.arg].dir))) {  // the folder that gets it
            const bool it = z.id == E_ITEM;
            if (it) s.clip(LEFT - 4, top(), across() + 8, tall());
            roundRect(s, z.x + 1, z.y + 1, z.w - 2, z.h - 2, it && !rows() ? 13.f : 10.f, { 0xFFFFFF, .16f }, { 0xFFFFFF, .85f });
            s.unclip();
            break;
        }
        if (!full) { zone(0, 0, 5, h, E_EDGE, 1, SL_CARRY); zone(w - 5, 0, 5, h, E_EDGE, 2, SL_CARRY); zone(0, 0, w, 4, E_EDGE, 4, SL_CARRY); zone(0, h - 7, w, 7, E_EDGE, 8, SL_CARRY);
        for (int i = 0; i < 4; i++) zone(i & 1 ? w - (i & 2 ? 14 : 9) : 0, i & 2 ? h - 14 : 0, i & 2 ? 14.f : 9.f, i & 2 ? 14.f : 9.f, E_EDGE, (i & 1 ? 2 : 1) | (i & 2 ? 8 : 4), SL_CARRY); }
        for (int i = 0; i < 2 && !full; i++) { const float a[] = { w - 6 - i * 3.5f, h - 14, w - 14, h - 6 - i * 3.5f }; line(s, a, 2, false, 1.2f, ink(.45f)); }
    }
    void paintTabs(Surf& s) {
        const float right = w - 3 * 44 - 8, W = min(190.f, (right - 6 - 40) / tabs.size());  // what is clicked goes up to the edge of the window, what is seen stays a little inside
        slide(s, 6 + tab * W, 6, W - 4, 34, 14, plate(1.5f));
        for (int i = 0; i < (int)tabs.size(); i++) {
            const float x = 6 + i * W;
            bool on = zone(i ? x - 2 : 0, 0, i ? W : x + W - 2, 44, E_TAB, i);
            if (on && i != tab) lens(s, x, 6, W - 4, 34, 14);
            FileTab o = tabs[i];
            if (i == tab) o.query = box.t;
            const bool room = W > 70;
            if (room) glassIcon(s, !o.query.empty() ? IC_SEARCH : o.path.empty() ? IC_PC : o.path.size() == 3 ? IC_DRIVE : IC_FOLDER, x + 12, 16, 14, ink(.85f));
            text(s, title(o), x + (room ? 33 : 8), 15, W - (room ? 62 : 30), ink(i == tab ? 1 : .75f), font(12.5f, i == tab ? 600 : 500));
            on |= hot.id == E_TABX && hot.arg == i;
            if (on || i == tab) { if (zone(x + W - 30, 11, 24, 24, E_TABX, i)) lens(s, x + W - 30, 11, 24, 24, 12); glassIcon(s, IC_CLOSE, x + W - 23, 18, 10, ink(.8f)); }
        }
        auto top_ = [&](int id, int ico, float x, float W, float more, const wchar_t* name) {
            if (zone(x, 0, W + more, 44, id)) { lens(s, x + 2, 6, W - 4, 34, 14); tip(name, x + W / 2, 46, 50, 24); }
            glassIcon(s, ico, x + W / 2 - 8, 15, 16, ink(.95f));
        };
        top_(E_PLUS, IC_PLUS, 6 + tabs.size() * W - 2, 38, 0, L"New tab");
        top_(E_MIN, IC_MIN, w - 4 - 3 * 44, 44, 0, L"Minimize");
        top_(E_MAX, IC_MAX, w - 4 - 2 * 44, 44, 0, full ? L"Restore" : L"Maximize");
        top_(E_CLOSE, IC_CLOSE, w - 4 - 44, 44, 4, L"Close");
    }
    std::vector<std::pair<wstr, wstr>> crumbs() const {  // name, path
        std::vector<std::pair<wstr, wstr>> o;
        for (wstr p = path(); !p.empty(); p = fileUp(p)) o.insert(o.begin(), { p.size() == 3 ? driveName(p) : !fileUp(p).empty() || p[1] == L':' ? fileLast(p) : p, p });
        o.insert(o.begin(), { L"This PC", L"" });
        return o;
    }
    void paintAddress(Surf& s, float x, float y, float W) {
        roundRect(s, x, y, W, 32, 16, plate(addr.on ? 1.4f : .8f));
        if (addr.on) { addr.paint(*this, s, E_ADDR, L"Type a folder", x + 14, y, W - 28, 32, 13); return; }
        zone(x, y, W, 32, E_ADDR, 1);
        const auto c = crumbs();
        std::vector<float> wd;
        for (auto& i : c) wd.push_back(min(220.f, textSize(i.first, 1e4f, font(13, 500)).cx / S + 2));
        int first = (int)c.size() - 1;
        float sum = wd[first] + 20;
        while (first > 0 && sum + wd[first - 1] + 28 < W - 50) sum += wd[--first] + 28;
        float X = x + 8;
        if (first > 0) { text(s, L"...", X + 6, y + 7.5f, 20, ink(.6f), font(13, 500)); X += 24; }
        for (int i = first; i < (int)c.size(); i++) {
            const float cw = min(wd[i] + 14, x + W - 8 - X);
            if (zone(X, y + 3, cw, 26, E_CRUMB, i)) lens(s, X, y + 3, cw, 26, 13);
            text(s, c[i].first, X + 7, y + 7.5f, cw - 10, ink(i + 1 == (int)c.size() ? 1 : .8f), font(13, 500));
            X += cw;
            if (i + 1 < (int)c.size()) { glassIcon(s, IC_RIGHT, X + 1, y + 11, 10, ink(.5f)); X += 14; }
        }
    }
    float sideTall() const { return side.size() * 30.f + 14 + drives.size() * 42.f; }
    void paintSide(Surf& s) {
        s.clip(10, TOP, LEFT - 20, h - 38 - TOP);
        sideAt = max(0.f, min(sideAt, sideTall() - (h - 42 - TOP)));
        float y = TOP + 2 - sideAt;
        for (int i = 0; i < (int)(side.size() + drives.size()); i++) {
            const bool d = i >= (int)side.size();
            const wstr& p = d ? drives[i - side.size()].root : side[i].path;
            const float H = d ? 42.f : 30.f;
            if (i == (int)side.size()) { fillRect(s, 22, y + 6, LEFT - 44, 1, ink(.12f)); y += 14; }
            const bool here = !searching() && !_wcsicmp(p.c_str(), path().c_str());
            if (here) { roundRect(s, 12, y, LEFT - 26, H - 2, 10, plate(1.2f)); glassDrop(s, 12, y, LEFT - 26, H - 2, 10, .4f); }
            if (zone(12, y, LEFT - 26, H, E_SIDE, i) && !here) lens(s, 12, y, LEFT - 26, H - 2, 10);
            glassIcon(s, d ? IC_DRIVE : side[i].ico, 22, y + (d ? 9 : 6), 16, ink(.9f));
            text(s, d ? drives[i - side.size()].name : side[i].name, 46, y + 5, LEFT - 68, ink(), font(13, 500));
            if (d) usage(s, drives[i - side.size()], 46, y + 27, LEFT - 74);
            y += H;
        }
        s.unclip();
    }
    void usage(Surf& s, const FileDrive& d, float x, float y, float W) {
        if (!d.all) return;
        const float u = (float)((d.all - d.left) / (double)d.all);
        roundRect(s, x, y, W, 4, 2, ink(.18f));
        roundRect(s, x, y, max(4.f, W * u), 4, 2, u > .92f ? Col{ 0xFF6B5E, 1 } : ink(.8f));
    }
    struct Columns { float name, two, date, type, size; };  // left edges; two = the folder of something that was found
    Columns columns_() const {
        const float r = LEFT + across();
        Columns c = { LEFT, 0, 0, 0, r - 92 };
        if (searching()) { c.date = c.size - 150; c.two = LEFT + (c.date - LEFT) * .46f; }
        else { const float ty = min(170.f, across() * .22f); c.type = c.size - ty; c.date = c.type - 150; }
        return c;
    }
    void paintItems(Surf& s) {
        const float y0 = top(), H = tall();
        const Columns c = columns_();
        if (rows()) {
            auto head = [&](float x, float W, const wchar_t* n, int id, int al) {
                const bool is = searching() ? id == how : id == sort, d = searching() ? howDown : down;
                if (id >= 0 && zone(x, TOP, W, 26, E_HEAD, id)) lens(s, x, TOP, W, 26, 9);
                text(s, wstr(n) + (is && id >= 0 && !(searching() && id == FS_BEST) ? (d ? L"  \x2193" : L"  \x2191") : L""), x + 8, TOP + 5, W - 16, ink(is ? 1 : .65f), font(12, 600, al));
            };
            if (searching()) { head(c.name, c.two - c.name, L"Name", FS_NAME, AL_LEFT); head(c.two, c.date - c.two, L"Folder", -1, AL_LEFT); head(c.date, 150, L"Date modified", FS_DATE, AL_LEFT); head(c.size, 92, L"Size", FS_SIZE, AL_RIGHT); }
            else { head(c.name, c.date - c.name, L"Name", N_NAME, AL_LEFT); head(c.date, c.type - c.date, L"Date modified", N_DATE, AL_LEFT); head(c.type, c.size - c.type, L"Type", N_TYPE, AL_LEFT); head(c.size, 92, L"Size", N_SIZE, AL_RIGHT); }
        }
        zone(LEFT, y0, across(), H, E_EMPTY, 0, SL_CARRY);
        if (items.empty()) {
            wstr m = bad ? L"This folder cannot be opened" : loading ? (GetTickCount64() - loadAt > 250 ? L"Opening..." : L"") : searching() ? (!known ? L"Only drives of this PC can be searched" : took < 0 ? L"" : st.first ? L"Nothing found yet, still reading the drives" : L"Nothing found") : home() ? L"" : L"This folder is empty";
            text(s, m, LEFT, y0 + H / 2 - 20, across(), ink(.65f), font(14, 500, AL_CENTER));
            return;
        }
        s.clip(LEFT - 4, y0, across() + 8, H);
        const int n = cols(), a = max(0, (int)(at / line_()) * n), b = min((int)items.size(), ((int)((at + H) / line_()) + 1) * n);
        for (int i = a; i < b; i++) {
            const FileItem& f = items[i];
            float x, y, W, C;
            cell(i, x, y, W, C);
            const wstr p = full_(f);
            const bool on = zone(x, y, W, C, E_ITEM, i, SL_CARRY), ed = !editing.empty() && editing == p;
            const float pad = rows() ? 1.f : 3.f, r = rows() ? 9.f : 13.f;
            if (f.sel) { roundRect(s, x + pad, y + pad, W - 2 * pad, C - 2 * pad, r, plate(1.5f)); glassDrop(s, x + pad, y + pad, W - 2 * pad, C - 2 * pad, r, .7f); }
            if (on && !f.sel && !band) lens(s, x + pad, y + pad, W - 2 * pad, C - 2 * pad, r);
            if (i == cur && !f.sel && !box.on) roundRect(s, x + pad, y + pad, W - 2 * pad, C - 2 * pad, r, { 0, 0 }, ink(.3f));
            const float al = (f.attr & FILE_ATTRIBUTE_HIDDEN) || std::find(cutting.begin(), cutting.end(), p) != cutting.end() ? .5f : 1;
            if (rows()) {
                sign(s, f, x + 8, y + 5, 20, false, al);
                const float nw = (searching() ? c.two : c.date) - x - 42;
                if (ed) editor(s, x + 32, y + 3, nw + 4, 24); else text(s, f.name, x + 36, y + 6.5f, nw, ink(al), font(13, 500));
                if (searching()) {
                    wstr q = fileUp(p);
                    if (textSize(q, 1e4f, font(12)).cx / S > c.date - c.two - 14) {  // its end says more than its beginning
                        size_t from_ = 0;
                        do from_ = q.find(L'\\', from_ + 1); while (from_ != wstr::npos && textSize(L"..." + q.substr(from_), 1e4f, font(12)).cx / S > c.date - c.two - 14);
                        if (from_ != wstr::npos) q = L"..." + q.substr(from_);
                    }
                    text(s, q, c.two + 8, y + 7.5f, c.date - c.two - 12, ink(.7f * al), font(12));
                } else text(s, fileType(f), c.type + 8, y + 7.5f, c.size - c.type - 12, ink(.7f * al), font(12));
                text(s, fileDate(f.time), c.date + 8, y + 7.5f, 142, ink(.7f * al), font(12));
                if (!f.dir) text(s, fileSize(f.size), c.size, y + 7.5f, 84, ink(.8f * al), font(12, 400, AL_RIGHT));
            } else if (home()) {
                sign(s, f, x + 14, y + 19, 40, false, 1);
                text(s, f.name, x + 66, y + 14, W - 80, ink(), font(13.5f, 600));
                if (i < (int)drives.size() && drives[i].all) { usage(s, drives[i], x + 66, y + 37, W - 84); text(s, fileSize(drives[i].left) + L" free of " + fileSize(drives[i].all), x + 66, y + 46, W - 76, ink(.7f), font(11.5f)); }
            } else {
                sign(s, f, x + (W - 72) / 2, y + 9, 72, true, al);
                if (ed) editor(s, x + 6, y + 86, W - 12, 24);
                else { TextOpt o = font(12, 500, AL_CENTER); o.maxLines = 2; text(s, f.name, x + 7, y + 85, W - 14, ink(al), o); }
            }
        }
        if (!rows() && !home()) for (int i = b; i < min((int)items.size(), b + 2 * n); i++) icon(items[i], (int)(72 * S + .5f), true);  // what comes next
        if (band) { const float X = min(bx, cx), Y = min(by, cy) - at; roundRect(s, X, Y, fabsf(cx - bx), fabsf(cy - by), 6, plate(.9f), ink(.5f)); }
        s.unclip();
        if (most() > 0) {
            float by_, bh; thumb_(by_, bh);
            const bool on = zone(w - 18, y0, 14, H, E_BAR, 0, SL_UP) || held.id == E_BAR;
            roundRect(s, w - (on ? 15.f : 13.f), by_, on ? 7.f : 4.f, bh, on ? 3.5f : 2, ink(on ? .6f : .35f));
        }
    }
    void thumb_(float& y, float& H) const { const float a = tall(); H = max(30.f, a * a / (a + most())); y = top() + (a - H) * (most() > 0 ? at / most() : 0); }
    void editor(Surf& s, float x, float y, float W, float H) {
        roundRect(s, x, y, W, H, 7, { 0x000000, .45f }, ink(.55f));
        edit.paint(*this, s, E_EDIT, L"", x + 7, y, W - 14, H, 12.5f);
    }
    void paintStatus(Surf& s) {
        fillRect(s, 14, h - 35, w - 28, 1, ink(.12f));
        wstr a = note;
        if (a.empty()) {
            const int n = count();
            uint64_t z = 0;
            bool dirs = false;
            for (auto& i : items) if (i.sel) { z += i.size; dirs |= i.dir; }
            if (n && !home()) a = (n == 1 ? L"1 selected" : fileCount(n) + L" selected") + (dirs ? L"" : L", " + fileSize(z));
            else if (searching()) { wchar_t m[32]; swprintf(m, 32, took < 10 ? L"%.1f ms" : L"%.0f ms", took); a = took < 0 || !known ? L"" : fileCount(total) + (total == 1 ? L" result in " : L" results in ") + m + (total > items.size() ? L", the first " + fileCount(items.size()) + L" are shown" : L""); }
            else if (!loading && !bad) a = items.size() == 1 ? L"1 item" : fileCount(items.size()) + L" items";
        }
        text(s, a, 22, h - 27, w * .6f, ink(.85f), font(12));
        text(s, st.first ? L"Reading the drives: " + fileCount(st.files) + L" files" : st.files ? fileCount(st.files) + (st.busy ? L" files, checking for changes" : L" files in the index") : L"", w * .62f, h - 27, w * .38f - 26, ink(.55f), font(12, 400, AL_RIGHT));
    }

    // ------------------------------------------------ the mouse
    void only(int i) { for (auto& f : items) f.sel = false; if (i >= 0 && i < (int)items.size()) items[i].sel = true; cur = anchor = i; }
    void range(int i, bool add) {
        if (anchor < 0) anchor = i;
        for (int k = 0; k < (int)items.size(); k++) { const bool in = k >= min(anchor, i) && k <= max(anchor, i); items[k].sel = in || (add && items[k].sel); }
        cur = i;
    }
    void press(int i) {
        if (i < 0 || i >= (int)items.size() || (loading && GetTickCount64() - loadAt > 50 && items.empty())) return;
        const ULONGLONG n = GetTickCount64();
        const bool twice = clickI == i && n - clickAt < GetDoubleClickTime() && !held_(VK_CONTROL) && !held_(VK_SHIFT);
        clickI = i; clickAt = twice ? 0 : n;
        if (twice) { only(i); run(i); return; }
        if (held_(VK_SHIFT)) range(i, held_(VK_CONTROL));
        else if (held_(VK_CONTROL)) { items[i].sel = !items[i].sel; cur = anchor = i; }
        else only(i);
        redraw();
    }
    void place(float W, float H, int l, int tp) {  // another size and place
        if (!reshape(W, H, l, tp)) return;
        redraw();
        refit();
    }
    void refit() {
        goal = at = max(0.f, min(at, most()));
        if (alive()) { redraw(); return; }  // without live glass: a new picture of what is behind it
        RECT r;
        GetWindowRect(wnd, &r);
        const int m = (int)ceilf(PANE_EDGE * S);
        again = true;
        const bool ok = show(w, h, r.left + m, r.top + m, 20, true);
        again = false;
        if (!ok) { closed(); return; }
        listen(); name_(); fresh(); redraw();
    }
    void listen() {                     // files can be dropped here from now on
        static const bool ole = SUCCEEDED(SYS("ole32.dll", OleInitialize)(0));
        if (ole && wnd) SYS("ole32.dll", RegisterDragDrop)(wnd, &g_drop);
    }
    void leaving() override { SYS("ole32.dll", RevokeDragDrop)(wnd); }
    void maximize() {
        const int m = (int)ceilf(PANE_EDGE * S);
        if (full) { full = false; place((small_.right - small_.left) / S, (small_.bottom - small_.top) / S, small_.left, small_.top); return; }
        GetWindowRect(wnd, &small_);
        InflateRect(&small_, -m, -m);
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &mi);
        const RECT r = mi.rcWork;
        full = true;
        place((r.right - r.left) / S, (r.bottom - r.top) / S, r.left, r.top);
    }
    void act(int id, int arg) override {
        if (id != E_EDIT) renamed(true);
        if (id != E_GLASS) slider = id == E_LOOK && !slider;
        if (id != E_FIND) box.on = false;
        if (id != E_ADDR) addr.on = false;
        switch (id) {
        case E_MOVE: {
            const ULONGLONG n = GetTickCount64();
            if (clickI == -2 && n - clickAt < GetDoubleClickTime()) { clickI = -1; maximize(); return; }
            clickI = -2; clickAt = n;
            break;
        }
        case E_TAB: if (arg != tab) { pickTab(arg); return; } break;
        case E_TABX: dropTab(arg); return;
        case E_PLUS: newTab(L""); return;
        case E_MIN: ShowWindow(wnd, SW_MINIMIZE); return;
        case E_MAX: maximize(); return;
        case E_CLOSE: close(); return;
        case E_BACK: case E_FWD: if (calm()) step(id == E_BACK); else redraw(); return;
        case E_UP: up(); return;
        case E_FRESH: again_(); break;
        case E_CRUMB: { const auto c = crumbs(); if (arg < (int)c.size()) { if (c[arg].second == path() && !searching()) fresh(); else enter(c[arg].second); } break; }
        case E_ADDR: if (!addr.on) { addr.set(path()); addr.pick(0, (int)path().size()); addr.on = true; } break;
        case E_CLEAR: box.clear(); typed(); box.on = true; break;
        case E_NEW: make(); break;
        case E_CUT: take_(true); break;
        case E_COPY: take_(false); break;
        case E_PASTE: put(); break;
        case E_NAME: rename(); return;
        case E_DEL: remove(held_(VK_SHIFT)); break;
        case E_SORT: menu(1); return;
        case E_VIEW: grid = !grid; at = goal = 0; if (cur >= 0) seen(cur); save(); break;
        case E_SCOPE: if (t().all != (arg != 0)) { t().all = arg != 0; at = goal = 0; items.clear(); ask(); } break;
        case E_SIDE: enter(sidePath(arg)); break;
        case E_HEAD: order(arg); break;
        case E_ITEM: press(arg); return;
        case E_EMPTY: if (!held_(VK_CONTROL)) only(-1); break;
        }
        redraw();
    }
    void again_() {                     // refresh: also the pictures that were not there
        for (auto i = icons.begin(); i != icons.end();) if (!i->second.p) i = icons.erase(i); else ++i;
        drivesAsk(wnd); fresh();
    }
    void order(int k) {
        if (searching()) { if (how == k && k != FS_BEST) howDown = !howDown; else { how = k; howDown = k == FS_DATE || k == FS_SIZE; } at = goal = 0; ask(); return; }
        if (sort == k) down = !down; else { sort = k; down = k == N_DATE || k == N_SIZE; }
        std::vector<FileItem> o = items;
        take(o);
        save();
    }
    std::vector<MenuItem> sorts() {
        if (searching()) return { { M_SORT + FS_BEST, L"Best Match", L"", false, how == FS_BEST }, { M_SORT + FS_NAME, L"Name", L"", false, how == FS_NAME }, { M_SORT + FS_DATE, L"Date Modified", L"", false, how == FS_DATE }, { M_SORT + FS_SIZE, L"Size", L"", false, how == FS_SIZE } };
        return { { M_SORT + N_NAME, L"Name", L"", false, sort == N_NAME }, { M_SORT + N_DATE, L"Date Modified", L"", false, sort == N_DATE }, { M_SORT + N_TYPE, L"Type", L"", false, sort == N_TYPE }, { M_SORT + N_SIZE, L"Size", L"", false, sort == N_SIZE } };
    }
    // What other apps had for the last thing of the same kind. It is shown at once, and changes into the real entries when they are there: mostly nothing is seen of that.
    struct Kept { std::vector<MenuItem> items; std::vector<Surf*> pics; };
    struct Early { ShellMenu* m; wstr kind, of; };
    std::map<wstr, Kept> kept;
    std::vector<Early> early;
    static void swapText(std::vector<MenuItem>& l, const wstr& a, const wstr& b) {  // "Add to "name.zip""
        if (a.empty()) return;
        for (auto& i : l) { for (size_t p = 0; (p = i.text.find(L'"' + a, p)) != wstr::npos; p += b.size() + 1) i.text.replace(p + 1, a.size(), b); swapText(i.sub, a, b); }
    }
    static wstr stem(const wstr& f, const wstr& kind) { const wstr n = fileLast(f); const size_t d = kind.find(L'.') != wstr::npos ? n.rfind(L'.') : wstr::npos; return d && d != wstr::npos ? n.substr(0, d) : n; }
    static void own_(std::vector<MenuItem>& l, std::vector<Surf*>& pics) {
        for (auto& i : l) {
            i.wait = true;
            if (i.pic) { Surf* c = new Surf; c->alloc(i.pic->x, i.pic->y, i.pic->w, i.pic->h); if (c->p) { memcpy(c->p, i.pic->p, (size_t)c->w * c->h * 4); c->shade = i.pic->shade; i.pic = c; pics.push_back(c); } else { delete c; i.pic = 0; } }
            own_(i.sub, pics);
        }
    }
    void keep(const wstr& kind, const wstr& of, const std::vector<MenuItem>& l) {
        Kept& k = kept[kind];
        for (auto p : k.pics) { p->release(); delete p; }
        k.pics.clear();
        k.items = l;
        own_(k.items, k.pics);
        swapText(k.items, stem(of, kind), L"\x01"); swapText(k.items, fileLast(fileUp(of)), L"\x02");
    }
    bool guess(const wstr& kind, const wstr& of, std::vector<MenuItem>& l) {
        for (size_t i = early.size(); i--;) if (auto* v = shellItems(early[i].m, 0)) { if (!kept.count(early[i].kind)) keep(early[i].kind, early[i].of, *v); shellEnd(early[i].m, 0, {}); early.erase(early.begin() + i); }
        const auto k = kept.find(kind);
        if (k == kept.end()) return false;
        l = k->second.items;
        swapText(l, L"\x01", stem(of, kind)); swapText(l, L"\x02", fileLast(fileUp(of)));
        return true;
    }
    wstr kindOf(const FileItem& f) const { const size_t d = f.name.rfind(L'.'); wstr e = f.dir ? home() ? L"disk" : L"/" : d == wstr::npos ? L"." : f.name.substr(d); for (auto& c : e) c = towlower(c); return e; }
    void withApps(std::vector<MenuItem>& m, const std::vector<MenuItem>* more, bool item, POINT p) {  // more = 0: they are still being asked
        if (more && more->empty()) return;
        size_t to = m.size();
        if (item) { to = 0; while (m[to].id) to++; }
        std::vector<MenuItem> l;
        if (more) {
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
            const int room = (int)((mi.rcWork.bottom - mi.rcWork.top) / S / 29) - (int)m.size() - 2;  // the rest is in the menu of Windows
            l = *more;
            int over = (int)l.size() - room;  // lines go first, then from the end
            for (size_t k = l.size(); over > 0 && k--;) if (!l[k].id && l[k].sub.empty()) { l.erase(l.begin() + k); over--; }
            if (over > 0) l.resize(max(0, room));
            while (!l.empty() && !l.back().id && l.back().sub.empty()) l.pop_back();
        } else l.push_back({ SHELL_ALL, L"Loading Other Apps...", L"", true });
        if (!l.empty()) l.insert(l.begin(), MenuItem());
        m.insert(m.begin() + to, l.begin(), l.end());
        m.push_back({}); m.push_back({ SHELL_ALL, L"Show More Options" });
    }
    void menu(int which) {              // 0 = the folder, 1 = sort, 2 = what is selected
        POINT p; GetCursorPos(&p);
        std::vector<MenuItem> m;
        const int i = cur;
        const wstr f = which == 2 && i >= 0 ? full_(items[i]) : path();
        if (which == 1) { m = sorts(); if (!searching()) { m.push_back({}); m.push_back({ M_HIDDEN, L"Show Hidden Files", L"", false, hidden }); } }
        else if (which == 2) {
            const bool one = count() == 1, d = items[i].dir, root = home();
            m = { { M_OPEN, L"Open", L"Enter" } };
            if (one && d) m.push_back({ M_TAB, L"Open in New Tab" });
            if (one && !d) m.push_back({ M_WITH, L"Open With..." });
            if (one && searching()) m.push_back({ M_WHERE, L"Open File Location" });
            m.push_back({});
            if (!root) { m.push_back({ M_CUT, L"Cut", L"Ctrl+X" }); m.push_back({ M_COPY, L"Copy", L"Ctrl+C" }); }
            m.push_back({ M_PATH, L"Copy as Path" });
            if (!root) { m.push_back({}); if (one) m.push_back({ M_RENAME, L"Rename", L"F2" }); m.push_back({ M_DEL, L"Delete", L"Del" }); }
            m.push_back({});
            if (one) m.push_back({ M_WIN, L"Show in Windows Explorer" });
            m.push_back({ M_PROP, L"Properties", L"Alt+Enter" });
        } else {
            m = { { M_NEW, L"New Folder", L"Ctrl+Shift+N", !canPut() }, { M_PASTE, L"Paste", L"Ctrl+V", !canPut() }, {} };
            MenuItem so = { 0, L"Sort By" }; so.sub = sorts();
            if (!home()) m.push_back(so);
            if (!searching() && !home()) { MenuItem v = { 0, L"View" }; v.sub = { { M_LIST, L"List", L"", false, !grid }, { M_GRID, L"Pictures", L"", false, grid } }; m.push_back(v); }
            m.push_back({ M_HIDDEN, L"Show Hidden Files", L"", false, hidden });
            m.push_back({ M_FRESH, L"Refresh", L"F5" });
            if (!path().empty() && !searching()) { m.push_back({}); m.push_back({ M_PATH, L"Copy as Path" }); m.push_back({ M_WIN, L"Open in Windows Explorer" }); m.push_back({ M_PROP, L"Properties" }); }
        }
        const unsigned was_ = seq; const LONG turn = g_listTurn;
        ShellMenu* shell = 0;           // what other apps have for it
        const bool ask_ = which == 2 ? count() <= 300 : which == 0 && canPut();
        const std::vector<MenuItem> own = m;
        if (ask_) shell = shellAsk(which == 2 ? chosen() : std::vector<wstr>(), path(), held_(VK_SHIFT));
        int c = 0;
        if (shell) {
            const wstr kind = (which == 2 ? (count() > 1 ? L"+" : L"") + kindOf(items[i]) : L"*") + (held_(VK_SHIFT) ? L"^" : L"");
            std::vector<MenuItem> old;
            const bool known_ = guess(kind, f, old);
            const auto* more = shellItems(shell, known_ ? 120 : 700);
            withApps(m, more ? more : known_ ? &old : 0, which == 2, p);
            c = glassMenu(m, p, MENU_AT, more ? 0 : shellNews(shell), [&] { auto l = own; withApps(l, shellItems(shell, 0), which == 2, p); return l; });
            if (auto* v = shellItems(shell, 0)) { if (v->empty()) kept.erase(kind); else keep(kind, f, *v); }
        } else c = glassMenu(m, p);
        if (shell) shellEnd(shell, c >= SHELL_FIRST ? c : 0, p);
        if (!wnd || !c || c >= SHELL_FIRST) return;
        if (which == 2 && (turn != g_listTurn || was_ != seq) && (cur < 0 || full_(items[cur]) != f)) return;  // something else is there by now
        if (c >= M_SORT) { order(c - M_SORT); redraw(); return; }
        switch (c) {
        case M_OPEN: runAll(); return;
        case M_TAB: newTab(f); return;
        case M_WITH: fileThread(withThread, new wstr(f)); return;
        case M_WHERE: choose = fileLast(f); enter(fileUp(f)); break;
        case M_CUT: take_(true); break;
        case M_COPY: take_(false); break;
        case M_PATH: { wstr v; if (which == 2) for (auto& k : chosen()) v += (v.empty() ? L"\"" : L"\r\n\"") + k + L"\""; else v = L"\"" + f + L"\""; if (clipText(wnd, v)) say(L"The path was copied."); break; }
        case M_RENAME: rename(); return;
        case M_DEL: remove(false); break;
        case M_WIN: if (which == 2 && f.size() > 3) deskReveal(f); else deskOpen(f, 0); break;
        case M_PROP: fileThread(propThread, new wstr(f)); break;
        case M_NEW: make(); break;
        case M_PASTE: put(); break;
        case M_FRESH: fresh(); break;
        case M_LIST: case M_GRID: grid = c == M_GRID; at = goal = 0; save(); break;
        case M_HIDDEN: hidden = !hidden; save(); fresh(); break;
        }
        redraw();
    }
    void context(int id, int arg) override {
        renamed(true);
        if (id == E_ITEM && arg < (int)items.size()) {
            if (!items[arg].sel) only(arg); else cur = arg;
            redraw();
            menu(2);
        } else if (id == E_EMPTY) { only(-1); redraw(); menu(0); }
        else if (id == E_MOVE) {
            POINT c; GetCursorPos(&c);
            const int k = glassMenu({ { 2, L"Minimize" }, { 3, full ? L"Restore" : L"Maximize" }, { 4, L"Close" } }, c);
            if (!wnd) return;
            if (k == 2) ShowWindow(wnd, SW_MINIMIZE);
            if (k == 3) maximize();
            if (k == 4) close();
        } else if (id == E_SIDE) {
            const wstr p = sidePath(arg);
            POINT c; GetCursorPos(&c);
            const int k = glassMenu({ { 1, L"Open" }, { 2, L"Open in New Tab" }, { 3, L"Properties", L"", p.empty() } }, c);
            if (!wnd) return;
            if (k == 1) { enter(p); redraw(); }
            if (k == 2) newTab(p);
            if (k == 3) fileThread(propThread, new wstr(p));
        }
    }
    void drag(int id, float pos, bool end) override {
        if (id == E_FIND) { if (!box.on) { renamed(true); addr.on = false; } box.mouse(pos, end); }
        if (id == E_ADDR) addr.mouse(pos, end);
        if (id == E_EDIT) edit.mouse(pos, end);
        if (id == E_GLASS) { clear = pos; solid = .97f * (1 - clear); if (end) save(); }
        if (id == E_BAR) {
            float y, H; thumb_(y, H);
            const float m = top() + (1 - pos) * tall();
            if (!grab) { grab = true; grabAt = m >= y && m < y + H ? m - y : H / 2; }
            at = goal = max(0.f, min(most(), (m - grabAt - top()) / max(1.f, tall() - H) * most()));
            if (end) grab = false;
        }
        redraw();
    }
    void sizing(int how_) {             // the window follows the mouse
        POINT c; GetCursorPos(&c);
        const int m = (int)ceilf(PANE_EDGE * S);
        if (!edge) {
            if (how_) return;
            edge = held.arg;
            GetWindowRect(wnd, &want);
            InflateRect(&want, -m, -m);
            from = c; was = want;
        }
        if (how_ == 0) {
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &mi);
            const int e = (int)(6 * S), mw = (int)(MINW * S), mh = (int)(MINH * S), dx = c.x - from.x, dy = c.y - from.y;
            RECT old = want;
            want = was;
            if (edge & 1) want.left = min((int)was.right - mw, max((int)mi.rcMonitor.left + e, (int)was.left + dx));
            if (edge & 2) want.right = max((int)was.left + mw, min((int)mi.rcMonitor.right - e, (int)was.right + dx));
            if (edge & 4) want.top = min((int)was.bottom - mh, max((int)mi.rcMonitor.top + e, (int)was.top + dy));
            if (edge & 8) want.bottom = max((int)was.top + mh, min((int)mi.rcMonitor.bottom - e, (int)was.bottom + dy));
            if (EqualRect(&old, &want) || !reshape((want.right - want.left) / S, (want.bottom - want.top) / S, want.left, want.top)) return;
            full = false;
            goal = at = max(0.f, min(at, most()));
            redraw();
            return;
        }
        edge = 0;
        if (EqualRect(&want, &was)) return;
        wide = (want.right - want.left) / S; high = (want.bottom - want.top) / S;
        save();
        if (how_ != 2) refit();
    }
    void dragOut() {                    // until it is dropped somewhere
        if (!held_(VK_LBUTTON) || !canTake() || g_drop.data) return;
        const auto l = chosen();
        if (IDataObject* d = shellData(l)) {
            DWORD e = 0;
            const DWORD can = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
            if (auto go = SYS("shell32.dll", SHDoDragDrop)) go(wnd, d, 0, can, &e);
            d->Release();
        } else say(L"This cannot be dragged.");
        hot = {};
        if (wnd) { if (searching()) ask(); else if (editing.empty()) fresh(); redraw(); }
    }
    wstr dropAt(const Zone& z) const {  // the folder there, empty = none
        if (z.id == E_ITEM && z.arg < (int)items.size() && items[z.arg].dir) return full_(items[z.arg]);
        if (z.id == E_SIDE) return sidePath(z.arg);
        if (z.id == E_TAB || z.id == E_TABX) return tabs[z.arg].path;
        if (z.id == E_CRUMB) { const auto c = crumbs(); return z.arg < (int)c.size() ? c[z.arg].second : L""; }
        return (z.id == E_ITEM || z.id == E_EMPTY) && canPut() ? path() : L"";
    }
    void carry(float x, float y, int how_) override {
        if (held.id == E_EDGE || edge) { sizing(how_); return; }
        if (held.id == E_ITEM) {
            if (how_) return;
            renamed(true); box.on = addr.on = false; clickI = -1;
            const int i = held.arg;
            if (i < (int)items.size() && !items[i].sel) { if (held_(VK_CONTROL)) { items[i].sel = true; cur = anchor = i; } else only(i); }
            redraw();
            PostMessageW(wnd, WM_APP_FILES, FM_DRAG, 0);
            ReleaseCapture();
            return;
        }
        if (held.id == E_EMPTY || band) {  // a frame around several
            if (how_) { band = false; redraw(); return; }
            if (!band) { renamed(true); box.on = addr.on = false; band = true; bx = x; by = y + at; if (!held_(VK_CONTROL)) only(-1); for (auto& i : items) i.was = i.sel; }
            if (y < top() + 10) goal = max(0.f, at - 24); else if (y > top() + tall() - 10) goal = min(most(), at + 24);
            roll();
            cx = max(LEFT - 2, min(LEFT + across(), x)); cy = y + at;
            for (int i = 0; i < (int)items.size(); i++) {
                float X, Y, W, H; cell(i, X, Y, W, H); Y += at;
                const float in = rows() ? 0.f : 10.f;
                items[i].sel = items[i].was || (X + in < max(bx, cx) && X + W - in > min(bx, cx) && Y + in < max(by, cy) && Y + H - in > min(by, cy));
            }
            redraw();
            return;
        }
        if (how_) { moving = false; return; }
        if (!moving) { moving = true; gx = x; gy = y; if (full) { const float k = gx / w; maximize(); if (!alive()) { moving = false; return; } gx = k * w; POINT c; GetCursorPos(&c); RECT r; GetWindowRect(wnd, &r); const int m = (int)ceilf(PANE_EDGE * S); shift(c.x - (int)(gx * S) - r.left - m, c.y - (int)(gy * S) - r.top - m); } return; }
        shift((int)((x - gx) * S), (int)((y - gy) * S));
    }
    LPCWSTR cursor() override {
        if (hot.id == E_FIND || hot.id == E_EDIT || (hot.id == E_ADDR && addr.on)) return IDC_IBEAM;
        if (hot.id == E_EDGE) { const int a = hot.arg; return a < 3 ? IDC_SIZEWE : a == 4 || a == 8 ? IDC_SIZENS : a == 5 || a == 10 ? IDC_SIZENWSE : IDC_SIZENESW; }
        return IDC_ARROW;
    }
    void wheel(int n) override {
        POINT p; GetCursorPos(&p);
        RECT r; GetWindowRect(wnd, &r);
        const float x = (p.x - r.left) / S - PANE_EDGE, y = (p.y - r.top) / S - PANE_EDGE;
        if (x < LEFT - 8 && y > TOP) { sideAt = max(0.f, min(sideTall() - (h - 42 - TOP), sideAt - n * .5f)); redraw(); return; }
        goal = max(0.f, min(most(), goal - n * (rows() ? .75f : 1.02f)));
        roll();
    }

    // ------------------------------------------------ the keyboard
    bool key(WPARAM k) override {
        const bool ctrl = held_(VK_CONTROL) && !held_(VK_MENU), shift_ = held_(VK_SHIFT);
        bool other_ = false;
        if (!editing.empty()) {
            if (k == VK_RETURN) renamed(true); else if (k == VK_ESCAPE) renamed(false); else if (!edit.key(wnd, k, other_)) return true;
            redraw();
            return true;
        }
        if (addr.on) {
            if (k == VK_RETURN) typedAddress(); else if (k == VK_ESCAPE) addr.on = false; else if (!addr.key(wnd, k, other_)) return true;
            redraw();
            return true;
        }
        if (box.on && k != VK_RETURN && k != VK_ESCAPE && !(ctrl && (k == 'F' || k == 'L' || k == 'T' || k == 'W')) && box.key(wnd, k, other_)) { if (other_) typed(); redraw(); return true; }
        if (ctrl) {
            switch (k) {
            case 'A': for (auto& i : items) i.sel = true; break;
            case 'C': take_(false); break;
            case 'X': take_(true); break;
            case 'V': put(); break;
            case 'F': case 'E': box.on = true; box.pick(0, (int)box.t.size()); break;
            case 'L': act(E_ADDR, 1); return true;
            case 'T': newTab(L""); return true;
            case 'W': dropTab(tab); return true;
            case 'N': if (shift_) make(); break;
            case VK_TAB: pickTab((tab + (shift_ ? (int)tabs.size() - 1 : 1)) % (int)tabs.size()); return true;
            default: return true;
            }
            redraw();
            return true;
        }
        const int n = (int)items.size(), c = cols(), page = max(1, (int)(tall() / line_())) * c;
        int to = -1;
        switch (k) {
        case VK_ESCAPE: if (searching()) { box.clear(); box.on = false; typed(); } else { box.on = false; only(-1); cutting.clear(); } redraw(); return true;  // it is a window, Esc does not close it
        case VK_RETURN: if (box.on && searching()) { box.on = false; if (n) { only(0); seen(0); } } else if (count()) runAll(); redraw(); return true;
        case VK_BACK: if (!searching() && !box.on) step(true); return true;
        case VK_F2: rename(); return true;
        case VK_F5: again_(); return true;
        case VK_F4: act(E_ADDR, 1); return true;
        case VK_DELETE: remove(shift_); return true;
        case VK_DOWN: to = cur < 0 ? 0 : min(n - 1, cur + c); break;
        case VK_UP: to = cur < 0 ? 0 : cur >= c ? cur - c : cur; break;
        case VK_RIGHT: if (c == 1) return true; to = min(n - 1, cur + 1); break;
        case VK_LEFT: if (c == 1) return true; to = max(0, cur - 1); break;
        case VK_HOME: to = 0; break;
        case VK_END: to = n - 1; break;
        case VK_NEXT: to = min(n - 1, max(0, cur) + page); break;
        case VK_PRIOR: to = max(0, cur - page); break;
        default: return false;
        }
        box.on = false;
        if (!n || to < 0) return true;
        if (shift_) range(to, false); else only(to);
        seen(to);
        redraw();
        return true;
    }
    void type(wchar_t c) override {
        if (!editing.empty()) { edit.type(c, edit.most); redraw(); return; }
        if (addr.on) { addr.type(c, addr.most); redraw(); return; }
        if (c == 8 && !searching()) return;
        if (!box.type(c, box.most)) return;
        box.on = true;                  // typing anywhere searches
        typed();
    }
    void tick() override {
        bool other_ = false;
        if (!note.empty() && GetTickCount64() - noteAt > 6000) { note.clear(); other_ = true; }
        if (later && editing.empty() && !band) fresh();
        const DWORD l = GetLogicalDrives();
        if (l != letters) { letters = l; drivesAsk(wnd); }
        const FindState n = findState();
        other_ |= n.files != st.files || n.first != st.first || n.busy != st.busy || (loading && items.empty());
        st = n;
        if (searching() && st.version != version && !band && editing.empty() && GetTickCount64() - askedAt > 900) ask();
        else if (searching() && st.first && GetTickCount64() - askedAt > 1900 && !band && editing.empty()) ask();  // more was read meanwhile
        if (box.on || addr.on || !editing.empty()) { box.lit = !box.lit; addr.lit = edit.lit = box.lit; other_ = true; }
        if (other_ && !IsIconic(wnd)) redraw();
    }
    wstr sidePath(int i) const { return i < (int)side.size() ? side[i].path : i - (int)side.size() < (int)drives.size() ? drives[i - side.size()].root : L""; }
    bool other(UINT m, WPARAM p, LPARAM l) override {
        switch (m) {
        case WM_CLOSE: close(); return true;
        case WM_SYSKEYDOWN:
            if (p == VK_LEFT) step(true); else if (p == VK_RIGHT) step(false); else if (p == VK_UP) up(); else if (p == 'D') act(E_ADDR, 1);
            else if (p == VK_RETURN) { if (cur >= 0 && count()) fileThread(propThread, new wstr(full_(items[cur]))); else if (!path().empty()) fileThread(propThread, new wstr(path())); }
            else return false;
            return true;
        case WM_SYSCOMMAND: return (p & 0xFFF0) == SC_KEYMENU && l != L' ';  // Alt alone has no menu to open
        case WM_SYSCHAR: return p == VK_RETURN || p == 'd' || p == 'D';  // no beep
        case WM_XBUTTONDOWN: {
            const bool back = GET_XBUTTON_WPARAM(p) == XBUTTON1;
            if (upAt[back] && (DWORD)GetMessageTime() - upAt[back] < 90) return true;  // nobody is that quick
            if (calm()) step(back);
            return true;
        }
        case WM_XBUTTONUP: upAt[GET_XBUTTON_WPARAM(p) == XBUTTON1] = max(1ul, (DWORD)GetMessageTime()); return true;
        case WM_MBUTTONUP:
            if (hot.id == E_TAB || hot.id == E_TABX) dropTab(hot.arg);
            else if (hot.id == E_ITEM && hot.arg < (int)items.size() && items[hot.arg].dir) newTab(full_(items[hot.arg]));
            else if (hot.id == E_SIDE) newTab(sidePath(hot.arg));
            return true;
        case WM_APP_FOUND: {
            Found* f = (Found*)l;
            if (wnd && f->seq == seq && searching() && editing.empty() && !band) {
                std::vector<FileItem> o;
                o.reserve(f->hits.size());
                for (auto& i : f->hits) { FileItem n; n.path = i.path; n.name = fileLast(i.path); n.size = i.dir ? 0 : i.size; n.time = i.time; n.dir = i.dir; n.attr = i.dir ? FILE_ATTRIBUTE_DIRECTORY : 0; o.push_back(std::move(n)); }
                total = f->total; took = f->ms; known = f->known; loading = false;
                take(o);
            }
            delete f;
            return true;
        }
        case WM_APP_LIST: {
            FileList* f = (FileList*)l;
            if (wnd && f->turn == g_listTurn && !searching()) {
                loading = false; bad = !f->ok;
                if (!editing.empty() || band) { for (auto& i : f->items) for (auto& k : items) if (i.name == k.name) { k.size = i.size; k.time = i.time; } InterlockedIncrement(&g_listTurn); later = true; }
                else take(f->items);
            }
            delete f;
            return true;
        }
        case WM_APP_FILES: {
            wstr* v = (wstr*)l;
            if (wnd && p == FM_DRIVES) { AcquireSRWLockShared(&g_driveLock); drives = g_fileDrives; ReleaseSRWLockShared(&g_driveLock); if (home()) homeItems(); else redraw(); }
            if (wnd && p == FM_DRAG) dragOut();
            if (wnd && p == FM_GO && v) { enter(*v); redraw(); }
            if (wnd && p == FM_DONE && v) {
                if (!v->empty()) say(*v); else note.clear();
                if (searching()) { items.erase(std::remove_if(items.begin(), items.end(), [&](const FileItem& i) { return i.sel && GetFileAttributesW(i.path.c_str()) == INVALID_FILE_ATTRIBUTES; }), items.end()); cur = anchor = -1; ask(); } else if (editing.empty()) fresh();
                drivesAsk(wnd);
                redraw();
            }
            delete v;
            return true;
        }
        case WM_APP_ICON: {
            DeskIcon* i = (DeskIcon*)l;
            const int q = i->id & 3; const auto k = asking.find(i->id >> 2);
            if (flight[q] > 0) flight[q]--;
            if (wnd && k != asking.end()) {
                Surf& o = icons[k->second];
                asking.erase(k);
                o.release(); o = i->img; i->img = Surf();
                if (o.p && q == 1) glassEdge(o);
                MSG next;
                if (!PeekMessageW(&next, wnd, WM_APP_ICON, WM_APP_ICON, PM_NOREMOVE)) redraw();  // several at once are drawn once
            } else i->img.release();
            delete i;
            return true;
        }
        }
        return false;
    }
};
static FilesWin g_files;

void FileDrop::over_() {
    if (data) { const DROPDESCRIPTION n = { DROPIMAGE_INVALID }; dataPut(data, clipId(CFSTR_DROPDESCRIPTION), &n, sizeof n); data->Release(); data = 0; }
    files.clear(); to.clear(); on = {}; effect = 0; other = false;
    g_files.redraw();
}
void FileDrop::look(DWORD k, POINTL p, DWORD allowed) {
    FilesWin& w = g_files;
    RECT r;
    GetWindowRect(w.wnd, &r);
    const float e = ceilf(PANE_EDGE * S), x = (p.x - r.left - e) / S, y = (p.y - r.top - e) / S;
    const Zone z = w.over(x, y);
    if (z.id != on.id || z.arg != on.arg) since = GetTickCount64();
    const ULONGLONG rest = GetTickCount64() - since;
    if ((z.id == FilesWin::E_TAB || z.id == FilesWin::E_TABX) && z.arg != w.tab && rest > 600) { w.pickTab(z.arg); since = GetTickCount64(); }
    if (x > FilesWin::LEFT && x < w.w && y > FilesWin::TOP && y < w.h) {  // near the upper and lower end it goes on
        const float was = w.goal;
        if (y < w.top() + 24) w.goal = max(0.f, w.goal - 14); else if (y > w.top() + w.tall() - 24) w.goal = min(w.most(), w.goal + 14);
        if (w.goal != was) w.roll();
    }
    wstr t = files.empty() && !other ? L"" : w.dropAt(z);
    DWORD f = 0;
    if (!t.empty()) {
        const bool ctrl = (k & MK_CONTROL) != 0, shift = (k & MK_SHIFT) != 0;
        const bool near_ = !files.empty() && files[0].size() > 1 && t.size() > 1 && !_wcsnicmp(files[0].c_str(), t.c_str(), 2) && t[1] == L':';
        f = other || ctrl ? DROPEFFECT_COPY : shift || near_ ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        if (!(allowed & f)) f = (DROPEFFECT_COPY | DROPEFFECT_MOVE) & allowed;
        if (f == (DROPEFFECT_COPY | DROPEFFECT_MOVE)) f = DROPEFFECT_COPY;
        bool here = !files.empty();
        for (auto& i : files) {
            if (_wcsicmp(fileUp(i).c_str(), t.c_str())) here = false;
            if (!_wcsnicmp(i.c_str(), t.c_str(), i.size()) && (t.size() == i.size() || t[i.size()] == L'\\' || i.back() == L'\\')) f = 0;  // not into itself
        }
        if (here && f == DROPEFFECT_MOVE) f = 0;  // they are there already
    }
    if (z.id != on.id || z.arg != on.arg || f != effect || t != to) {
        on = z; to = t; effect = f;
        DROPDESCRIPTION n = { f == DROPEFFECT_MOVE ? DROPIMAGE_MOVE : f ? DROPIMAGE_COPY : DROPIMAGE_NONE };
        if (f) { lstrcpynW(n.szMessage, f == DROPEFFECT_MOVE ? L"Move to %1" : L"Copy to %1", MAX_PATH); lstrcpynW(n.szInsert, t.size() <= 3 ? w.driveName(t).c_str() : fileLast(t).c_str(), MAX_PATH); }
        if (data) dataPut(data, clipId(CFSTR_DROPDESCRIPTION), &n, sizeof n);
        w.redraw();
    }
}
HRESULT FileDrop::DragEnter(IDataObject* d, DWORD k, POINTL p, DWORD* e) {
    if (data) over_();
    data = d; d->AddRef();
    files = dataFiles(d);
    other = files.empty() && dataHas(d, clipId(CFSTR_FILEDESCRIPTORW));
    look(k, p, *e);
    *e = effect;
    if (!help) SYS("ole32.dll", CoCreateInstance)(CLSID_DragDropHelper, 0, CLSCTX_INPROC_SERVER, IID_IDropTargetHelper, (void**)&help);
    POINT at = { p.x, p.y };
    if (help) help->DragEnter(g_files.wnd, d, &at, effect);
    return S_OK;
}
HRESULT FileDrop::DragOver(DWORD k, POINTL p, DWORD* e) {
    if (!data || !g_files.wnd) { *e = 0; return S_OK; }
    look(k, p, *e);
    *e = effect;
    POINT at = { p.x, p.y };
    if (help) help->DragOver(&at, effect);
    return S_OK;
}
HRESULT FileDrop::DragLeave() {
    if (help) help->DragLeave();
    over_();
    return S_OK;
}
HRESULT FileDrop::Drop(IDataObject* d, DWORD k, POINTL p, DWORD* e) {
    const DWORD can = *e;
    POINT at = { p.x, p.y };
    if (!data || !g_files.wnd) { *e = 0; return S_OK; }
    look(k, p, can);
    if (help) help->Drop(d, &at, effect);
    const DWORD f = effect;
    const wstr where = to;
    const std::vector<wstr> l = files;
    const bool odd = other;
    if (f && !odd) {
        g_files.say(f == DROPEFFECT_MOVE ? L"Moving..." : L"Copying...");
        g_files.work(f == DROPEFFECT_MOVE ? W_MOVE : W_COPY, l, where);
        const DWORD none = DROPEFFECT_NONE;  // Windows moves them: where they come from must not delete anything
        if (f == DROPEFFECT_MOVE) { dataPut(d, clipId(CFSTR_PERFORMEDDROPEFFECT), &none, sizeof none); dataPut(d, clipId(CFSTR_LOGICALPERFORMEDDROPEFFECT), &f, sizeof f); }
    } else if (f && !shellDrop(where, d, k, at, can & DROPEFFECT_COPY)) g_files.say(L"Windows could not do this.");
    over_();
    *e = f == DROPEFFECT_MOVE ? DROPEFFECT_NONE : f;
    return S_OK;
}
void CALLBACK FilesWin::rollProc(HWND h, UINT, UINT_PTR id, DWORD) {
    if (h == g_files.wnd) g_files.rolled(); else KillTimer(h, id);
}
void filesInit(const wstr& dir) { g_files.load(dir + L"\\files.ini"); }
HWND filesWnd() { return g_files.wnd; }
void filesReveal(POINT at, const wstr& dir, const wstr& name) {
    const bool fresh = !g_files.wnd;
    if (fresh) g_files.open(at);
    if (!g_files.wnd) return;
    if (IsIconic(g_files.wnd)) ShowWindow(g_files.wnd, SW_RESTORE);
    g_files.choose = name;
    if (fresh || !_wcsicmp(g_files.path().c_str(), dir.c_str())) g_files.enter(dir, false); else g_files.newTab(dir);
    g_files.redraw();
    SwitchToThisWindow(g_files.wnd, TRUE);  // we are not the app in front: SetForegroundWindow would only flash
}
void filesShow(POINT at, bool tab) {       // tab = one more when it is open already
    if (!g_files.wnd) { g_files.open(at); return; }
    if (IsIconic(g_files.wnd)) ShowWindow(g_files.wnd, SW_RESTORE);
    SetForegroundWindow(g_files.wnd);
    if (tab) g_files.newTab(L"");
}
