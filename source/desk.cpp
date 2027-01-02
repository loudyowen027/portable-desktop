// Portable Desktop - desktops: storage, shortcut files, icons and opening things.
#include "desk.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <algorithm>
using std::min; using std::max;

std::vector<DeskPage> g_pages;
int g_page;
static wstr g_dir;
static int g_nextPage = 1, g_nextItem = 1;

static const struct { const char* k; int DeskPage::*v; int lo, hi; } KEYS[] = {
    { "id", &DeskPage::id, 0, 1 << 30 }, { "theme", &DeskPage::theme, 0, 3 }, { "base_theme", &DeskPage::base, 0, 2 }, { "contain", &DeskPage::contain, 0, 1 },
    { "dim", &DeskPage::dim, 0, 85 }, { "blur", &DeskPage::blur, 0, 24 }, { "cover_dim", &DeskPage::coverDim, 0, 85 }, { "cover_blur", &DeskPage::coverBlur, 0, 24 },
};

int deskNewItem() { return g_nextItem++; }
int deskNewId() { return g_nextPage++; }

// ================================================================ storage
static wstr oneLine(wstr s) { for (auto& c : s) if (c < 32) c = ' '; return s; }

void deskSave() {
    std::string o = "current=" + std::to_string(g_page) + "\r\nnext=" + std::to_string(g_nextPage) + "\r\n";
    for (auto& p : g_pages) {
        o += "\r\npage=" + utf8(oneLine(p.name)) + "\r\n";
        for (auto& k : KEYS) o += std::string(k.k) + "=" + std::to_string(p.*k.v) + "\r\n";
        o += "color=" + std::to_string(p.color) + "\r\nwallpaper=" + utf8(p.wallpaper) + "\r\n";
        for (auto& i : p.items) o += "item=" + std::to_string(i.col) + "\t" + std::to_string(i.row) + "\t" + utf8(oneLine(i.name)) + "\t" + utf8(i.path) + "\r\n";
    }
    CreateDirectoryW(g_dir.c_str(), 0);
    writeFile(g_dir + L"\\desktops.ini", o);
}

void deskLoad(const wstr& dir) {
    g_dir = dir;
    const wstr f = dir + L"\\desktops.ini";
    std::string s = readFile(f);
    int cur = 0;
    for (size_t p = 0; p < s.size();) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        std::string l = s.substr(p, e - p);
        p = e + 1;
        while (!l.empty() && l.back() == '\r') l.pop_back();
        size_t q = l.find('=');
        if (q == std::string::npos) continue;
        std::string k = l.substr(0, q), v = l.substr(q + 1);
        if (k == "current") cur = atoi(v.c_str());
        if (k == "next") g_nextPage = max(1, atoi(v.c_str()));
        if (k == "page" && g_pages.size() < MAX_PAGES) { g_pages.push_back(DeskPage()); g_pages.back().name = utf16(v.c_str()); }
        if (g_pages.empty()) continue;
        DeskPage& d = g_pages.back();
        for (auto& i : KEYS) if (k == i.k) d.*i.v = max(i.lo, min(i.hi, atoi(v.c_str())));
        if (k == "color") d.color = strtoul(v.c_str(), 0, 10) & 0xFFFFFF;
        if (k == "wallpaper") d.wallpaper = utf16(v.c_str());
        if (k == "item") {
            size_t a = v.find('\t'), b = a == std::string::npos ? a : v.find('\t', a + 1), c = b == std::string::npos ? b : v.find('\t', b + 1);
            if (c == std::string::npos) continue;
            DeskItem i;
            i.id = g_nextItem++;
            i.col = max(-1, atoi(v.c_str())); i.row = max(-1, atoi(v.c_str() + a + 1));
            i.name = utf16(v.substr(b + 1, c - b - 1).c_str()); i.path = utf16(v.substr(c + 1).c_str());
            if (!i.path.empty()) d.items.push_back(i);
        }
    }
    if (g_pages.empty()) {
        CopyFileW(f.c_str(), (f + L".bak").c_str(), FALSE);  // only does something when the file exists but cannot be understood
        DeskPage d;
        d.name = L"Desktop 1";
        g_pages.push_back(d);
    }
    for (auto& p : g_pages) g_nextPage = max(g_nextPage, p.id + 1);
    g_page = max(0, min((int)g_pages.size() - 1, cur));
}

// ================================================================ shortcut files
static wstr extension(const wstr& f) {
    size_t d = f.rfind(L'.'), s = f.rfind(L'\\');
    return d == wstr::npos || (s != wstr::npos && d < s) ? L"" : f.substr(d);
}
static bool isLink(const wstr& f) {
    wstr e = extension(f);
    return !_wcsicmp(e.c_str(), L".lnk") || !_wcsicmp(e.c_str(), L".url") || !_wcsicmp(e.c_str(), L".appref-ms");
}
wstr deskName(const wstr& file) {
    wstr f = file;
    while (f.size() > 1 && f.back() == L'\\') f.pop_back();
    DWORD a = GetFileAttributesW(file.c_str());
    bool folder = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    size_t s = f.rfind(L'\\');
    wstr n = s == wstr::npos ? f : f.substr(s + 1), e = extension(f);
    if (!folder && (isLink(f) || !_wcsicmp(e.c_str(), L".exe")) && n.size() > e.size()) n.resize(n.size() - e.size());
    return n;
}

static wstr linkDir() { return g_dir + L"\\shortcuts"; }

bool deskMake(const wstr& file, DeskItem& out) {
    DWORD a = GetFileAttributesW(file.c_str());
    if (a == INVALID_FILE_ATTRIBUTES) return false;
    out = DeskItem();
    out.id = g_nextItem++;
    out.name = deskName(file);
    out.path = file;
    if (isLink(file) && !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        CreateDirectoryW(g_dir.c_str(), 0);
        CreateDirectoryW(linkDir().c_str(), 0);
        for (int n = 1; n < 1000; n++) {
            wstr to = linkDir() + L"\\" + out.name + (n > 1 ? L" (" + std::to_wstring(n) + L")" : L"") + extension(file);
            if (CopyFileW(file.c_str(), to.c_str(), TRUE)) { out.path = to; break; }
            if (GetLastError() != ERROR_FILE_EXISTS) break;  // cannot copy: use the original
        }
    }
    return true;
}

void deskFree(DeskItem& i) { i.icon.release(); i.img.release(); i.asked = 0; }

void deskDiscard(DeskItem& i) {
    deskFree(i);
    const wstr d = linkDir() + L"\\";
    if (_wcsnicmp(i.path.c_str(), d.c_str(), d.size())) return;  // never touch a file that is not our own copy
    wstr from = i.path + wstr(1, 0);  // the list of names ends with an extra zero
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE; op.pFrom = from.c_str(); op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    auto run = SYS("shell32.dll", SHFileOperationW);
    if (run) run(&op);
}

std::vector<wstr> deskWindowsFiles() {
    std::vector<wstr> o;
    auto folder = SYS("shell32.dll", SHGetFolderPathW);
    if (!folder) return o;
    for (int id : { CSIDL_DESKTOPDIRECTORY, CSIDL_COMMON_DESKTOPDIRECTORY }) {
        wchar_t d[MAX_PATH] = L"";
        if (folder(0, id, 0, 0, d) != S_OK) continue;
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW((wstr(d) + L"\\*").c_str(), &f);
        if (h == INVALID_HANDLE_VALUE) continue;
        do if (!(f.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) && wcscmp(f.cFileName, L".") && wcscmp(f.cFileName, L"..")) o.push_back(wstr(d) + L"\\" + f.cFileName);
        while (FindNextFileW(h, &f));
        FindClose(h);
    }
    // Shortcuts first, then by name.
    std::sort(o.begin(), o.end(), [](const wstr& a, const wstr& b) { bool x = isLink(a), y = isLink(b); return x != y ? x : _wcsicmp(deskName(a).c_str(), deskName(b).c_str()) < 0; });
    return o;
}

// ================================================================ opening, on its own thread because a slow drive or app can take seconds
struct OpenJob { wstr file; const wchar_t* verb; };
static DWORD WINAPI openThread(void* v) {
    OpenJob* j = (OpenJob*)v;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    size_t s = j->file.rfind(L'\\');
    wstr dir = s == wstr::npos || isLink(j->file) || !j->file.compare(0, 6, L"shell:") ? L"" : j->file.substr(0, s + 1);  // a shortcut has its own start folder
    SHELLEXECUTEINFOW e = {};
    e.cbSize = sizeof e; e.fMask = SEE_MASK_NOASYNC; e.lpVerb = j->verb; e.lpFile = j->file.c_str(); e.lpDirectory = dir.empty() ? 0 : dir.c_str(); e.nShow = SW_SHOWNORMAL;
    auto run = SYS("shell32.dll", ShellExecuteExW);
    if (run) run(&e);  // Windows itself shows the message when it fails
    SYS("ole32.dll", CoUninitialize)();
    delete j;
    return 0;
}
void deskOpen(const wstr& file, const wchar_t* verb) {
    OpenJob* j = new OpenJob{ file, verb };
    HANDLE h = CreateThread(0, 0, openThread, j, 0, 0);
    if (h) CloseHandle(h); else delete j;
}

// ================================================================ where something really is
static bool there(const wstr& f) { return !f.empty() && GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; }
wstr deskTarget(const wstr& file) {
    wstr o;
    if (!file.compare(0, 6, L"shell:")) {  // from the list of installed apps; apps from the Store have no place of their own
        static const GUID item2 = { 0x7e9fb0d3, 0x919f, 0x4307, { 0xab, 0x2e, 0x9b, 0x18, 0x60, 0x31, 0x0c, 0x93 } };
        static const PROPERTYKEY target = { { 0xB9B4B3FC, 0x2B51, 0x4A42, { 0xB5, 0xD8, 0x32, 0x41, 0x46, 0xAF, 0xCF, 0x25 } }, 2 };
        IShellItem2* i = 0;
        LPWSTR v = 0;
        auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
        if (parse && SUCCEEDED(parse(file.c_str(), 0, item2, (void**)&i)) && i) {
            if (SUCCEEDED(i->GetString(target, &v)) && v) { o = v; SYS("ole32.dll", CoTaskMemFree)(v); }
            i->Release();
        }
    } else if (file.size() > 4 && !_wcsicmp(file.c_str() + file.size() - 4, L".url")) return L"";
    else if (isLink(file)) {
        IShellLinkW* l = 0;
        IPersistFile* f = 0;
        if (FAILED(SYS("ole32.dll", CoCreateInstance)(CLSID_ShellLink, 0, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&l)) || !l) return o;
        if (SUCCEEDED(l->QueryInterface(IID_IPersistFile, (void**)&f)) && f) {
            wchar_t b[1024] = L"";
            if (SUCCEEDED(f->Load(file.c_str(), STGM_READ)) && l->GetPath(b, 1024, 0, 0) == S_OK) o = b;
            f->Release();
        }
        l->Release();
    } else o = file;
    return there(o) ? o : L"";
}
static DWORD WINAPI revealThread(void* v) {
    wstr* f = (wstr*)v;
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PIDLIST_ABSOLUTE id = 0;
    auto parse = SYS("shell32.dll", SHParseDisplayName); auto open = SYS("shell32.dll", SHOpenFolderAndSelectItems);
    if (parse && open && SUCCEEDED(parse(f->c_str(), 0, &id, 0, 0)) && id) {
        AllowSetForegroundWindow(ASFW_ANY);  // the new window belongs to Explorer
        open(id, 0, 0, 0);
        SYS("ole32.dll", CoTaskMemFree)(id);
    }
    SYS("ole32.dll", CoUninitialize)();
    delete f;
    return 0;
}
void deskReveal(const wstr& path) {
    wstr* f = new wstr(path);
    HANDLE h = CreateThread(0, 0, revealThread, f, 0, 0);
    if (h) CloseHandle(h); else delete f;
}

// ================================================================ icons, on a background thread that ends when the list is empty
struct IconJob { HWND to; int id, size; wstr file; int kind = 0, tries = 0; };
static SRWLOCK g_lock = SRWLOCK_INIT;
static std::vector<IconJob> g_jobs, g_peeks;  // g_peeks = pictures of what is in files: several threads, as each one takes a while
static int g_peekers;
static bool g_working;

// Windows puts an icon that has no large version into a thin gray frame, as soon as it is asked for more than 48.
static bool framed(const Surf& p) {
    if (p.w <= 48) return false;
    const uint32_t a = p.p[p.w / 2] >> 24;
    auto at = [&](int x, int y) { return p.p[(size_t)y * p.w + x] >> 24; };
    if (a < 24 || a > 110) return false;
    for (int i = p.w / 4; i < p.w * 3 / 4; i++) if (at(i, 0) != a || at(0, i) != a || at(i, p.h - 1) != a || at(p.w - 1, i) != a) return false;
    return true;
}
static void enlarge(const Surf& p, Surf& out, int n) {
    out.alloc(0, 0, n, n);
    if (!out.p) return;
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        const float u = max(0.f, min(p.w - 1.001f, (x + .5f) * p.w / n - .5f)), v = max(0.f, min(p.h - 1.001f, (y + .5f) * p.h / n - .5f));
        const uint32_t* q = p.p + (size_t)(int)v * p.w + (int)u;
        const float a = u - (int)u, b = v - (int)v;
        uint32_t o = 0;
        for (int i = 0; i < 32; i += 8) o |= (uint32_t)((((q[0] >> i) & 255) * (1 - a) + ((q[1] >> i) & 255) * a) * (1 - b) + (((q[p.w] >> i) & 255) * (1 - a) + ((q[p.w + 1] >> i) & 255) * a) * b + .5f) << i;
        out.p[(size_t)y * n + x] = o;
    }
}
static bool draw(IShellItemImageFactory* f, int size, Surf& out, bool inside = false, int how = 0);
static bool picture(const wstr& file, int size, Surf& out, bool inside = false, int how = 0) {
    static const GUID IID_Factory = { 0xbcc18b79, 0xba16, 0x442f, { 0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b } };  // IShellItemImageFactory
    auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
    IShellItemImageFactory* f = 0;
    if (!parse || FAILED(parse(file.c_str(), 0, IID_Factory, (void**)&f)) || !f) return false;
    const bool ok = draw(f, size, out, inside, how);
    f->Release();
    if (ok && !inside && framed(out)) {
        Surf p;
        if (picture(file, 48, p)) { out.release(); enlarge(p, out, size); p.release(); }
    }
    return ok && out.p;
}
static bool draw(IShellItemImageFactory* f, int size, Surf& out, bool inside, int how) {
    HBITMAP b = 0;
    SIZE z = { size, size };
    HRESULT hr = f->GetImage(z, inside ? (SIIGBF)(SIIGBF_THUMBNAILONLY | how) : (SIIGBF)(SIIGBF_ICONONLY | 0x100 /*SIIGBF_SCALEUP: no small icon in a frame*/), &b);
    if (FAILED(hr) || !b) return false;
    BITMAP m = {};
    GetObjectW(b, sizeof m, &m);
    const int w = m.bmWidth, h = abs(m.bmHeight);
    std::vector<uint32_t> px((size_t)w * h);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    HDC dc = GetDC(0);
    int got = px.empty() ? 0 : GetDIBits(dc, b, 0, h, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(0, dc);
    DeleteObject(b);
    if (!got) return false;
    bool seen = false, straight = false;  // no alpha at all, or colours not yet multiplied with it
    for (uint32_t c : px) { uint32_t a = c >> 24; seen |= a != 0; straight |= ((c >> 16) & 255) > a || ((c >> 8) & 255) > a || (c & 255) > a; }
    for (uint32_t& c : px) {
        if (!seen) c |= 0xFF000000;
        else if (straight) { uint32_t a = c >> 24; c = (a << 24) | (((c >> 16) & 255) * a / 255) << 16 | (((c >> 8) & 255) * a / 255) << 8 | ((c & 255) * a / 255); }
    }
    out.alloc(0, 0, size, size);
    if (!out.p) return false;
    const int ox = (size - w) / 2, oy = (size - h) / 2;
    for (int y = max(0, oy); y < min(size, oy + h); y++) for (int x = max(0, ox); x < min(size, ox + w); x++) out.p[(size_t)y * out.w + x] = px[(size_t)(y - oy) * w + x - ox];
    return true;
}
// The white sheet or empty window Windows shows when it finds no icon, for instance because the icon file of a shortcut is gone.
static bool blank(const Surf& p) {
    static const GUID IID_Factory = { 0xbcc18b79, 0xba16, 0x442f, { 0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b } };
    typedef PIDLIST_ABSOLUTE(WINAPI* Simple)(PCWSTR);
    static const Simple simple = (Simple)GetProcAddress(GetModuleHandleW(L"shell32.dll"), "SHSimpleIDListFromPath");
    auto item = SYS("shell32.dll", SHCreateItemFromIDList);
    bool same = false;
    if (simple && item) for (const wchar_t* n : { L"C:\\none.exe", L"C:\\none.no-such-type" }) {  // these files need not exist
        PIDLIST_ABSOLUTE id = simple(n);
        IShellItemImageFactory* f = 0;
        Surf q;
        if (id && SUCCEEDED(item(id, IID_Factory, (void**)&f)) && f) {
            if (draw(f, p.w, q)) same |= q.w == p.w && q.h == p.h && !memcmp(q.p, p.p, (size_t)p.w * p.h * 4);
            f->Release();
        }
        q.release();
        if (id) SYS("ole32.dll", CoTaskMemFree)(id);
    }
    return same;
}
enum { ICON_FAILED, ICON_OK, ICON_NONE };
// A photo made small right here: Windows lets only one thread at a time do that, and takes longer for it.
static bool photo(const wstr& file, int size, Surf& out) {
    const wstr e = file.substr(min(file.size(), file.rfind(L'.')));
    bool known = false;
    for (const wchar_t* k : { L".jpg", L".jpeg", L".jfif", L".png", L".bmp", L".gif", L".tif", L".tiff", L".webp" }) known |= !_wcsicmp(e.c_str(), k);
    if (!known) return false;
    IWICImagingFactory* wic = 0;
    if (FAILED(SYS("ole32.dll", CoCreateInstance)(CLSID_WICImagingFactory, 0, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&wic)) || !wic) return false;
    IWICBitmapDecoder* dec = 0; IWICBitmapFrameDecode* fr = 0; IWICBitmapScaler* sc = 0; IWICFormatConverter* cv = 0; IWICMetadataQueryReader* q = 0;
    UINT iw = 0, ih = 0;
    int turn = 1;                      // how the camera was held
    bool ok = false;
    if (SUCCEEDED(wic->CreateDecoderFromFilename(file.c_str(), 0, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) && SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(fr->GetSize(&iw, &ih)) && iw && ih) {
        if (SUCCEEDED(fr->GetMetadataQueryReader(&q)) && q) {
            for (const wchar_t* k : { L"/app1/ifd/{ushort=274}", L"/ifd/{ushort=274}" }) {
                PROPVARIANT v = {};
                if (SUCCEEDED(q->GetMetadataByName(k, &v))) { if (v.vt == VT_UI2 && v.uiVal >= 1 && v.uiVal <= 8) turn = v.uiVal; if (v.vt != VT_UI2) SYS("ole32.dll", PropVariantClear)(&v); }
            }
            q->Release();
        }
        const double k = min(1., min((double)size / iw, (double)size / ih));
        const int w = max(1, (int)(iw * k + .5)), h = max(1, (int)(ih * k + .5));
        std::vector<uint32_t> px((size_t)w * h);
        if (SUCCEEDED(wic->CreateBitmapScaler(&sc)) && SUCCEEDED(sc->Initialize(fr, w, h, WICBitmapInterpolationModeFant)) && SUCCEEDED(wic->CreateFormatConverter(&cv)) &&
            SUCCEEDED(cv->Initialize(sc, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, 0, 0, WICBitmapPaletteTypeCustom)) && SUCCEEDED(cv->CopyPixels(0, w * 4, (UINT)(px.size() * 4), (BYTE*)px.data()))) {
            out.alloc(0, 0, size, size);
            const bool side = turn > 4;
            const int W = side ? h : w, H = side ? w : h, ox = (size - W) / 2, oy = (size - H) / 2;
            if (out.p) for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                int u = side ? y : x, v = side ? x : y;
                if (turn == 2 || turn == 3 || turn == 7 || turn == 8) u = w - 1 - u;
                if (turn == 3 || turn == 4 || turn == 6 || turn == 7) v = h - 1 - v;
                out.p[(size_t)(y + oy) * size + x + ox] = px[(size_t)v * w + u];
            }
            ok = out.p != 0;
        }
    }
    if (cv) cv->Release();
    if (sc) sc->Release();
    if (fr) fr->Release();
    if (dec) dec->Release();
    wic->Release();
    return ok;
}
static int loadIcon(const IconJob& j, Surf& out) {
    if (j.kind == 2) {                 // what Windows still has, then the quick way, then whatever Windows can do
        if (picture(j.file, j.size, out, true, SIIGBF_INCACHEONLY)) return ICON_OK;
        out.release();
        if (!photo(j.file, j.size, out) && !picture(j.file, j.size, out, true)) out.release();
        return ICON_OK;
    }
    if (!picture(j.file, j.size, out)) { if (!j.kind) return ICON_FAILED; out.release(); return ICON_OK; }
    const bool app = !j.file.compare(0, 6, L"shell:");
    if ((!app && !isLink(j.file)) || !blank(out)) return ICON_OK;
    const wstr to = deskTarget(j.file);  // the program itself may still have one
    Surf p;
    if (!to.empty() && picture(to, j.size, p) && !blank(p)) { out.release(); out = p; return ICON_OK; }
    p.release();
    return app ? ICON_NONE : ICON_OK;  // an app without any icon gets its first letter
}

static DWORD WINAPI iconThread(void*) {
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        if (g_jobs.empty()) { g_working = false; ReleaseSRWLockExclusive(&g_lock); break; }
        IconJob j = g_jobs.front();
        g_jobs.erase(g_jobs.begin());
        ReleaseSRWLockExclusive(&g_lock);
        DeskIcon* r = new DeskIcon{ j.id, j.size, Surf() };
        const int got = loadIcon(j, r->img);
        if (got != ICON_OK || !PostMessageW(j.to, WM_APP_ICON, 0, (LPARAM)r)) { r->img.release(); delete r; }
        if (got == ICON_FAILED && ++j.tries < 4) {  // Windows can be busy, above all right after it started: again, after the others
            AcquireSRWLockExclusive(&g_lock);
            const bool last = g_jobs.empty();
            g_jobs.push_back(j);
            ReleaseSRWLockExclusive(&g_lock);
            if (last) Sleep(500 * j.tries);
        }
    }
    SYS("ole32.dll", CoUninitialize)();
    return 0;
}

static DWORD WINAPI peekThread(void*) {
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    for (;;) {
        AcquireSRWLockExclusive(&g_lock);
        if (g_peeks.empty()) { g_peekers--; ReleaseSRWLockExclusive(&g_lock); break; }
        const IconJob j = g_peeks.front();
        g_peeks.erase(g_peeks.begin());
        ReleaseSRWLockExclusive(&g_lock);
        if (!IsWindow(j.to)) continue;
        DeskIcon* r = new DeskIcon{ j.id, j.size, Surf() };
        loadIcon(j, r->img);
        if (!PostMessageW(j.to, WM_APP_ICON, 0, (LPARAM)r)) { r->img.release(); delete r; }
    }
    SYS("ole32.dll", CoUninitialize)();
    return 0;
}

void deskAskIcon(HWND to, int id, const wstr& file, int size, int kind) {
    AcquireSRWLockExclusive(&g_lock);
    if (kind == 2) {
        static const int most = [] { SYSTEM_INFO i; GetSystemInfo(&i); return max(2, min(6, (int)i.dwNumberOfProcessors / 2)); }();
        g_peeks.push_back({ to, id, size, file, kind });
        if (g_peekers < most) if (HANDLE h = CreateThread(0, 0, peekThread, 0, 0, 0)) { g_peekers++; CloseHandle(h); }
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    g_jobs.push_back({ to, id, size, file, kind });
    if (!g_working) {
        HANDLE h = CreateThread(0, 0, iconThread, 0, 0, 0);
        g_working = h != 0;
        if (h) CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_lock);
}
