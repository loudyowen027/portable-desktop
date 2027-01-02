// Portable Desktop - the clock in the corner and its notifications.
// It never takes the focus, and leaves as soon as the mouse comes near, so what lies under it can still be clicked.
// The things behind it keep moving, so it is see-through smoked glass instead of a blurred picture of them.
#include "island.h"
#include "glass.h"
#include "desk.h"
#include "dock.h"
#include "panel.h"
#include <dwmapi.h>
#include <math.h>
#include <algorithm>
using std::min; using std::max;

static const float EDGE = 16, OFF = 10, LOW = 28, BW = 344, BH = 60, NEAR_ = 34;  // EDGE = room for the shadow, OFF = distance to the edges of the screen
static const ULONGLONG STAY = 5000;

struct Isle {
    IslandSpot at = {};
    HWND wnd = 0;
    HBITMAP bmp = 0; HDC dc = 0; Surf s;
    float seen = 0, grow = 0;          // how visible, how far it is a banner, both 0..1
    float toSeen = 0, toGrow = 0;
    bool away = false, hover = false;  // away = the mouse is near
    ULONGLONG left = 0, last = 0;      // when the mouse went away; the last step of the animation
    bool has = false;                  // note is on show, or waits until the mouse is out of its place
    Toast note;
    Surf pic;                          // the picture of the app, when it has one
    ULONGLONG asked = 0, until = 0, born = 0;  // until 0 = it still waits
};
static std::vector<Isle*> g_isles;
static int g_what = ISLE_TIME | ISLE_ALERTS, g_corner = 3, g_count;
static wstr g_time;

static TextOpt font(float size, int weight, int align = AL_LEFT) { TextOpt o; o.size = size; o.weight = weight; o.align = align; return o; }
static int count() { return g_what & ISLE_ALERTS ? g_count : 0; }
static wstr countText() { return g_count > 9 ? L"9+" : std::to_wstring(g_count); }
static float badgeW() { return count() ? max(17.f, textSize(countText(), 40, font(10.5f, 700)).cx / S + 9) : 0; }
static float lowW() {
    const bool time = (g_what & ISLE_TIME) != 0;
    const float t = time ? textSize(g_time, 200, font(13, 600)).cx / S + 1 : 14;  // without the time: a bell
    return 11 + (count() ? badgeW() + 6 : 0) + t + 12;
}
static RECT place(const Isle& i, float w, float h) {  // device pixels, without the shadow
    const RECT& a = i.at.area;
    const int W = (int)ceilf(w * S), H = (int)ceilf(h * S), o = (int)(OFF * S), x = g_corner % 2 ? a.right - o - W : a.left + o;
    int y = g_corner < 2 ? a.top + o : a.bottom - o - H;
    if (g_corner > 1 && i.at.dock.right > i.at.dock.left && x < i.at.dock.right && x + W > i.at.dock.left) y = i.at.dock.top - H - (int)(4 * S);
    return { x, y, x + W, y + H };
}
static RECT now(const Isle& i) { const float g = i.grow * i.grow * (3 - 2 * i.grow), w = lowW(); return place(i, w + (BW - w) * g, LOW + (BH - LOW) * g); }
static bool in(RECT r, POINT p, float more) { InflateRect(&r, (int)(more * S), (int)(more * S)); return PtInRect(&r, p) != 0; }

static void draw(Isle& i) {
    if (!i.wnd) return;
    const float g = i.grow * i.grow * (3 - 2 * i.grow), e = ceilf(EDGE * S) / S;
    const RECT r = now(i);
    const float w = (r.right - r.left) / S, h = (r.bottom - r.top) / S, round = LOW / 2 + (20 - LOW / 2) * g;
    const int m = (int)ceilf(EDGE * S), pw = r.right - r.left + 2 * m, ph = r.bottom - r.top + 2 * m;
    Surf& s = i.s;
    if (!s.p || pw > s.w || ph > s.h) return;
    GdiFlush();
    memset(s.p, 0, (size_t)s.w * s.h * 4);
    s.shade = glassInk(false);
    softShadow(s, e, e + 2, w, h, round, 9, .26f);
    glassSmoke(s, e, e, w, h, round, .70f + .14f * g);
    const float low = max(0.f, 1 - g * 2.4f), high = max(0.f, g * 2 - 1);
    if (low > 0) {
        float x = e + 11 + (w - lowW()) / 2;
        const float mid = e + h / 2;
        if (count()) {
            const float b = badgeW();
            roundRect(s, x, mid - 8.5f, b, 17, 8.5f, { 0x0A84FF, low });
            text(s, countText(), x, mid - 7.2f, b, { 0xFFFFFF, low }, font(10.5f, 700, AL_CENTER));
            x += b + 6;
        }
        if (g_what & ISLE_TIME) text(s, g_time, x, mid - 9.2f, 200, { 0xFFFFFF, .96f * low }, font(13, 600)); else glassIcon(s, IC_BELL, x, mid - 7, 14, { 0xFFFFFF, .92f * low });
    }
    if (high > 0) {
        const Toast& t = i.note;
        const float x = e + 12, y = e + (h - 36) / 2, tx = x + 47, end = e + w - 14;
        if (i.pic.p) blit(s, i.pic, (int)roundf(x * S), (int)roundf(y * S), high);
        else {
            roundRect(s, x, y, 36, 36, 11, { t.accent, high });
            text(s, t.app.empty() ? L"N" : t.app.substr(0, t.app[0] >= 0xD800 && t.app[0] < 0xDC00 ? 2 : 1), x, y + 8, 36, { 0xFFFFFF, high }, font(15, 700, AL_CENTER));
        }
        float room = end - tx;
        if (i.hover) {
            const float c = end - 9, u = e + 12, a[] = { c, u, c + 8, u + 8 }, b[] = { c + 8, u, c, u + 8 };
            line(s, a, 2, false, 1.5f, { 0xFFFFFF, .85f * high });
            line(s, b, 2, false, 1.5f, { 0xFFFFFF, .85f * high });
            room -= 20;
        } else if (!t.app.empty() && t.app != t.title) {
            const TextOpt o = font(11, 500, AL_RIGHT);
            const float aw = min(100.f, textSize(t.app, 100, o).cx / S + 2);
            text(s, t.app, end - aw, e + 13, aw, { 0xFFFFFF, .62f * high }, o);
            room -= aw + 10;
        }
        const bool one = t.body.empty();
        text(s, t.title.empty() ? t.app : t.title, tx, e + (one ? 21 : 11), room, { 0xFFFFFF, high }, font(13.5f, 600));
        if (!one) text(s, t.body, tx, e + 30, end - tx, { 0xFFFFFF, .78f * high }, font(12.5f, 400));
    }
    POINT at = { r.left - m, r.top - m }, from = { 0, 0 };
    SIZE z = { pw, ph };
    BLENDFUNCTION f = { AC_SRC_OVER, 0, (BYTE)(i.seen * 255), AC_SRC_ALPHA };
    UpdateLayeredWindow(i.wnd, 0, &at, &z, i.dc, &from, 0, &f, ULW_ALPHA);
}

static void forget(Isle& i) { i.has = false; i.until = 0; i.hover = false; }
static void hide(Isle& i) {  // at once
    i.seen = i.grow = i.toSeen = i.toGrow = 0; i.last = 0;
    if (i.wnd) { KillTimer(i.wnd, 1); ShowWindow(i.wnd, SW_HIDE); }
}
static void step(Isle& i) {
    const ULONGLONG t = GetTickCount64();
    const float dt = i.last ? min(60.f, (float)(t - i.last)) : 10;
    i.last = t;
    auto go = [&](float& v, float to, float ms) { v = to > v ? min(to, v + dt / ms) : max(to, v - dt / ms); };
    go(i.seen, i.toSeen, i.toSeen > i.seen ? 180.f : 110.f);
    go(i.grow, i.toGrow, 240);
    if (i.seen <= 0 && i.toSeen <= 0) { hide(i); return; }
    draw(i);
    if (i.seen == i.toSeen && i.grow == i.toGrow) { KillTimer(i.wnd, 1); i.last = 0; }
}

static LRESULT CALLBACK isleProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Isle* i = (Isle*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!i || i->wnd != h) return DefWindowProcW(h, m, w, l);
    const bool open = i->has && i->until && i->grow > .9f && GetTickCount64() - i->born > 350;  // not a click that was meant for what lay there before
    switch (m) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_SETCURSOR: SetCursor(LoadCursorW(0, open ? IDC_HAND : IDC_ARROW)); return TRUE;
    case WM_TIMER: step(*i); return 0;
    case WM_LBUTTONUP: case WM_RBUTTONUP:
        if (open) {
            const Toast t = i->note;
            const float x = GET_X_LPARAM(l) / S - EDGE, y = GET_Y_LPARAM(l) / S - EDGE;
            const bool go = m == WM_LBUTTONUP && !(x > BW - 34 && y < 28);
            i->until = 1;                  // over
            panelSeen(t);
            islandWatch({ -32000, -32000 });
            if (go && !dockShowApp(t.id, t.app)) deskOpen(L"ms-actioncenter:", 0);  // last: it may change the windows
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static bool make(Isle& i) {
    if (i.wnd) return true;
    static bool known;
    if (!known) {
        known = true;
        WNDCLASSW c = {};
        c.lpfnWndProc = isleProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Island";
        RegisterClassW(&c);
    }
    const int m = (int)ceilf(EDGE * S), w = (int)ceilf(BW * S) + 2 * m + 2, h = (int)ceilf(BH * S) + 2 * m + 2;
    i.dc = CreateCompatibleDC(0);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = 0;
    i.bmp = CreateDIBSection(i.dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
    if (i.bmp) {
        SelectObject(i.dc, i.bmp);
        i.s = Surf(); i.s.w = w; i.s.h = h; i.s.p = (uint32_t*)bits; i.s.unclip();
        i.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, APP_ID L"Island", L"", WS_POPUP, i.at.area.left, i.at.area.top, 8, 8, 0, 0, GetModuleHandleW(0), 0);
    }
    if (!i.wnd) { if (i.bmp) DeleteObject(i.bmp); DeleteDC(i.dc); i.bmp = 0; i.dc = 0; i.s = Surf(); return false; }
    SetWindowLongPtrW(i.wnd, GWLP_USERDATA, (LONG_PTR)&i);
    return true;
}
static void drop(Isle* i) {
    HWND w = i->wnd;
    i->wnd = 0;
    if (w) { DestroyWindow(w); DeleteDC(i->dc); DeleteObject(i->bmp); }
    i->pic.release();
    delete i;
}

static void aim(Isle& i, float seen, float grow) {
    if (i.toSeen == seen && i.toGrow == grow) return;
    if (seen > 0 && !make(i)) return;
    if (!i.wnd) return;
    i.toSeen = seen;
    if (seen > 0 || i.grow > grow) i.toGrow = grow;
    if (seen > 0 && i.seen <= 0) {
        i.grow = grow > 0 ? .35f : 0;
        i.last = 0;
        draw(i);
        SetWindowPos(i.wnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (i.seen > 0 || seen > 0) SetTimer(i.wnd, 1, 10, 0);
}

// Windows shows a notification of its own there: one is enough.
static bool taken(const RECT& r) {
    auto dwm = SYS("dwmapi.dll", DwmGetWindowAttribute);
    RECT q, both;
    for (HWND h = 0; (h = FindWindowExW(0, h, L"Windows.UI.Core.CoreWindow", 0)) != 0;) {
        DWORD hid = 0, pid = 0;
        if (!IsWindowVisible(h) || !GetWindowRect(h, &q) || !IntersectRect(&both, &r, &q) || (dwm && SUCCEEDED(dwm(h, DWMWA_CLOAKED, &hid, sizeof hid)) && hid)) continue;
        GetWindowThreadProcessId(h, &pid);
        static DWORD shell, other;         // the two that were looked up last
        if (pid == other) continue;
        if (pid == shell) return true;
        wchar_t b[MAX_PATH] = L"";
        DWORD n = MAX_PATH;
        if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) { QueryFullProcessImageNameW(p, 0, b, &n); CloseHandle(p); }
        const wchar_t* e = wcsrchr(b, L'\\');
        if (e && (!_wcsicmp(e, L"\\ShellExperienceHost.exe") || !_wcsicmp(e, L"\\ShellHost.exe"))) { shell = pid; return true; }
        other = pid;
    }
    return false;
}

void islandWatch(POINT p) {
    const ULONGLONG t = GetTickCount64();
    static ULONGLONG looked;
    const bool look = t - looked >= 200;
    if (look) looked = t;
    for (Isle* q : g_isles) {
        Isle& i = *q;
        if (!g_what) { forget(i); hide(i); continue; }
        const RECT big = place(i, BW, BH);
        if (look && (i.has || i.seen > 0 || i.at.rest) && taken(big)) { if (i.has && t - i.asked < 2500) forget(i); if (!i.has) { i.away = true; i.left = t; aim(i, 0, 0); continue; } }
        if (i.has && !i.until) {           // it would come under the mouse, in the way of a click
            if (!in(big, p, 6)) { i.until = t + STAY; i.born = t; i.hover = false; }
            else if (t - i.asked > 8000) forget(i);
        }
        if (i.has && i.until) {
            const bool h = in(now(i), p, 0) && i.grow > .9f;
            if (h) i.until = max(i.until, t + 1500);
            if (h != i.hover) { i.hover = h; if (i.wnd && i.seen > 0) draw(i); }
            if (t >= i.until) forget(i);
        }
        if (i.has && i.until) { i.away = false; aim(i, 1, 1); continue; }
        if (in(place(i, lowW(), LOW), p, NEAR_) || (i.grow > 0 && i.seen > 0 && in(now(i), p, 4))) { i.away = true; i.left = t; } else if (i.away && t - i.left > 350) i.away = false;
        const bool any = (g_what & ISLE_TIME) || count();
        aim(i, i.at.rest && any && !i.away ? 1.f : 0.f, 0);
    }
}

void islandSpots(const std::vector<IslandSpot>& s, const wstr& time) {
    const bool fresh = time != g_time;
    g_time = time;
    for (size_t k = g_isles.size(); k--;) {
        bool still = false;
        for (auto& a : s) if (a.mon == g_isles[k]->at.mon && EqualRect(&a.area, &g_isles[k]->at.area)) still = true;
        if (!still) { Isle* i = g_isles[k]; g_isles.erase(g_isles.begin() + k); drop(i); }
    }
    for (auto& a : s) {
        Isle* i = 0;
        for (Isle* q : g_isles) if (q->at.mon == a.mon) i = q;
        if (!i) { i = new Isle(); g_isles.push_back(i); }
        const bool moved = !EqualRect(&i->at.dock, &a.dock);
        i->at = a;
        if ((fresh || moved) && i->seen > 0) draw(*i);
    }
}
void islandLook(int what, int corner) {
    if (what == g_what && corner == g_corner) return;
    g_what = what; g_corner = corner;
    for (Isle* i : g_isles) { if (!(what & ISLE_ALERTS)) forget(*i); hide(*i); i->away = false; }
}
void islandCount(int n) {
    if (n == g_count) return;
    g_count = n;
    for (Isle* i : g_isles) if (i->seen > 0) draw(*i);
}
bool islandNote(const Toast& t, HMONITOR on) {
    if (!(g_what & ISLE_ALERTS)) return false;
    for (Isle* i : g_isles) if (i->at.mon == on) {
        const bool open = i->has && i->until;
        i->note = t;
        for (auto* s : { &i->note.title, &i->note.body }) for (auto& c : *s) if (c < 32) c = ' ';
        i->pic.release();
        const int n = (int)roundf(36 * S);
        if (!t.image.empty() && GetFileAttributesW(t.image.c_str()) != INVALID_FILE_ATTRIBUTES && loadImage(t.image, n, n, false, i->pic)) roundCorners(i->pic, 11);
        i->has = true;
        i->asked = GetTickCount64();
        i->until = open ? i->asked + STAY : 0;
        if (open) { i->born = i->asked; draw(*i); }
        return true;
    }
    return false;
}
bool islandUp() { for (Isle* i : g_isles) if (i->has || i->at.rest || i->seen > 0) return true; return false; }
void islandClose() { for (Isle* i : g_isles) drop(i); g_isles.clear(); }
