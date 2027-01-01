// See live.h. Windows.UI.Composition without any library around it. One visual shows the blurred background of the whole window. A surface takes that up, and
// every piece of glass has a few visuals that show it again, one for every step of its edge: the closer to the edge, the more it is pulled outwards, the way
// thick glass bends it. (Windows refuses to bend its blurred background directly.)
#include "live.h"
#if defined _MSC_VER && __has_include(<windows.ui.composition.interop.h>) && __has_include(<windows.graphics.effects.interop.h>)
#include <roapi.h>
#include <winstring.h>
#include <dispatcherqueue.h>
#include <windows.foundation.h>
#include <windows.ui.composition.h>
#include <windows.ui.composition.desktop.h>
#include <windows.ui.composition.interop.h>
#include <windows.graphics.effects.h>
#include <windows.graphics.effects.interop.h>
#include <dwmapi.h>
#include <vector>
#include <algorithm>
#include <math.h>
#pragma comment(lib, "runtimeobject.lib")
using std::min; using std::max;
using namespace ABI::Windows::UI::Composition;
using namespace ABI::Windows::Graphics::Effects;
using ABI::Windows::Foundation::IPropertyValue;
using ABI::Windows::Foundation::IPropertyValueStatics;
typedef ABI::Windows::Foundation::Numerics::Vector2 V2;
typedef ABI::Windows::Foundation::Numerics::Vector3 V3;
typedef ABI::Windows::Foundation::Numerics::Matrix3x2 M32;

template <class T> struct Ref {        // lets go of it by itself
    T* p = 0;
    Ref() {}
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    ~Ref() { drop(); }
    void drop() { if (p) p->Release(); p = 0; }
    T* operator->() const { return p; }
    operator T*() const { return p; }
    T** operator&() { drop(); return &p; }
    template <class U> bool from(U* u) { drop(); return u && SUCCEEDED(u->QueryInterface(__uuidof(T), (void**)&p)); }
};
struct Str {                           // a fixed text for Windows
    HSTRING h = 0;
    Str(const wchar_t* t) { if (auto f = SYS("combase.dll", WindowsCreateString)) f(t, (UINT32)wcslen(t), &h); }
    ~Str() { if (auto f = SYS("combase.dll", WindowsDeleteString)) f(h); }
    operator HSTRING() const { return h; }
};
static IPropertyValueStatics* g_box;

// One step of the picture's way through the graphics card, as Direct2D names it.
struct Step : IGraphicsEffect, IGraphicsEffectSource, IGraphicsEffectD2D1Interop {
    long refs = 1;
    GUID id;
    const wchar_t* name;
    std::vector<IPropertyValue*> vals;
    IGraphicsEffectSource* src;
    Step(const GUID& g, const wchar_t* n, IGraphicsEffectSource* s) : id(g), name(n), src(s) { src->AddRef(); }
    virtual ~Step() { for (auto v : vals) if (v) v->Release(); src->Release(); }
    void add(IInspectable* v) { IPropertyValue* p = 0; if (v) { v->QueryInterface(__uuidof(IPropertyValue), (void**)&p); v->Release(); } vals.push_back(p); }
    void num(float f) { IInspectable* v = 0; g_box->CreateSingle(f, &v); add(v); }
    void yes(bool b) { IInspectable* v = 0; g_box->CreateBoolean(b, &v); add(v); }
    STDMETHODIMP QueryInterface(REFIID i, void** o) override {
        if (i == __uuidof(IUnknown) || i == __uuidof(IInspectable) || i == __uuidof(IGraphicsEffect)) *o = static_cast<IGraphicsEffect*>(this);
        else if (i == __uuidof(IGraphicsEffectSource)) *o = static_cast<IGraphicsEffectSource*>(this);
        else if (i == __uuidof(IGraphicsEffectD2D1Interop)) *o = static_cast<IGraphicsEffectD2D1Interop*>(this);
        else { *o = 0; return E_NOINTERFACE; }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&refs); }
    STDMETHODIMP_(ULONG) Release() override { const long n = InterlockedDecrement(&refs); if (!n) delete this; return n; }
    STDMETHODIMP GetIids(ULONG* n, IID** i) override { *n = 0; *i = 0; return S_OK; }
    STDMETHODIMP GetRuntimeClassName(HSTRING* h) override { *h = 0; return S_OK; }
    STDMETHODIMP GetTrustLevel(TrustLevel* t) override { *t = BaseTrust; return S_OK; }
    STDMETHODIMP get_Name(HSTRING* h) override { return SYS("combase.dll", WindowsCreateString)(name, (UINT32)wcslen(name), h); }
    STDMETHODIMP put_Name(HSTRING) override { return S_OK; }
    STDMETHODIMP GetEffectId(GUID* g) override { *g = id; return S_OK; }
    STDMETHODIMP GetNamedPropertyMapping(LPCWSTR, UINT*, GRAPHICS_EFFECT_PROPERTY_MAPPING*) override { return E_INVALIDARG; }
    STDMETHODIMP GetPropertyCount(UINT* n) override { *n = (UINT)vals.size(); return S_OK; }
    STDMETHODIMP GetProperty(UINT i, IPropertyValue** v) override { if (i >= vals.size() || !vals[i]) return E_INVALIDARG; (*v = vals[i])->AddRef(); return S_OK; }
    STDMETHODIMP GetSource(UINT i, IGraphicsEffectSource** o) override { if (i) return E_INVALIDARG; (*o = src)->AddRef(); return S_OK; }
    STDMETHODIMP GetSourceCount(UINT* n) override { *n = 1; return S_OK; }
};
static ICompositor* g_comp;
static ICompositionEffectFactory* g_fx;
static ICompositionBrush* g_host;
static float g_blur = 1;                // how much of the blurred background covers the sharp one

static bool ready() {                  // once; it stays for as long as the app runs
    static int is;                     // 1 = works, -1 = does not
    if (is) return is > 0;
    is = -1;
    auto act = SYS("combase.dll", RoActivateInstance);
    auto fac = SYS("combase.dll", RoGetActivationFactory);
    auto que = SYS("coremessaging.dll", CreateDispatcherQueueController);
    if (!act || !fac || !que || !SYS("combase.dll", WindowsCreateString)) return false;
    static ABI::Windows::System::IDispatcherQueueController* q;
    const DispatcherQueueOptions o = { sizeof o, DQTYPE_THREAD_CURRENT, DQTAT_COM_NONE };
    if (FAILED(que(o, &q))) return false;
    Ref<IInspectable> c;
    if (FAILED(act(Str(L"Windows.UI.Composition.Compositor"), &c))) return false;
    Ref<ICompositor3> c3;
    Ref<ICompositionBackdropBrush> hb;
    Ref<ICompositionEffectSourceParameterFactory> pf;
    Ref<ICompositionEffectSourceParameter> par;
    Ref<IGraphicsEffectSource> src;
    if (FAILED(c->QueryInterface(__uuidof(ICompositor), (void**)&g_comp)) || !c3.from(g_comp) || FAILED(c3->CreateHostBackdropBrush(&hb)) ||
        FAILED(hb->QueryInterface(__uuidof(ICompositionBrush), (void**)&g_host)) ||
        FAILED(fac(Str(L"Windows.Foundation.PropertyValue"), __uuidof(IPropertyValueStatics), (void**)&g_box)) ||
        FAILED(fac(Str(L"Windows.UI.Composition.CompositionEffectSourceParameter"), __uuidof(ICompositionEffectSourceParameterFactory), (void**)&pf)) ||
        FAILED(pf->Create(Str(L"back"), &par)) || !src.from(par.p)) return false;
    static const GUID SATURATION = { 0x5CB2D9CF, 0x327D, 0x459F, { 0xA0, 0xCE, 0x40, 0xC0, 0xB2, 0x08, 0x6B, 0xF7 } },
        GAMMA = { 0x409444C4, 0xC419, 0x41A0, { 0xB0, 0xC1, 0x8C, 0xD0, 0xC0, 0xA1, 0x8E, 0x42 } };
    Step* b = new Step(SATURATION, L"Color", src);
    b->num(1.45f);
    Step* g = new Step(GAMMA, L"Smoke", b);               // a little calmer than what is there; how dark it gets is up to glassSmoke()
    for (int i = 0; i < 3; i++) { g->num(.74f); g->num(.80f); g->num(.02f); g->yes(false); }
    g->num(1); g->num(1); g->num(0); g->yes(true); g->yes(true);
    const HRESULT hr = g_comp->CreateEffectFactory(g, &g_fx);
    b->Release(); g->Release();
    if (FAILED(hr)) return false;
    is = 1;
    return true;
}
static bool wanted() {
    wchar_t n[64] = L"";
    GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, n, sizeof n, 0);
    if (_wcsicmp(n, L"Default") || GetSystemMetrics(SM_REMOTESESSION)) return false;  // nothing is put together there
    HIGHCONTRASTW hc = { sizeof hc };
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof hc, &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON)) return false;
    SYSTEM_POWER_STATUS ps;
    if (GetSystemPowerStatus(&ps) && ps.SystemStatusFlag) return false;  // battery saver: Windows shows a plain color instead
    DWORD on = 1, z = sizeof on;
    if (auto f = SYS("advapi32.dll", RegGetValueW)) f(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"EnableTransparency", RRF_RT_REG_DWORD, 0, &on, &z);
    return on != 0;
}

struct Part {                          // one step of the edge of one piece
    ISpriteVisual* sp; ICompositionRoundedRectangleGeometry* rr; ICompositionSurfaceBrush2* sb;
    int of, k, steps;
};
struct Live {
    std::vector<Part> parts;
    UINT pace = 16;
    HWND wnd = 0;
    ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget* target = 0;
    IVisual *root = 0, *back = 0;
    ICompositionVisualSurface* shot = 0;
    std::vector<LiveTile> tiles;
    bool flat = false;
    bool odd = false;
    float seen = 1;
};
static LRESULT CALLBACK liveProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (m == WM_TIMER) {               // the surface takes the background up again only when something about it changes
        Live* o = (Live*)GetWindowLongPtrW(h, GWLP_USERDATA);
        if (o && o->back) { o->odd = !o->odd; o->back->put_Opacity(o->odd ? .9999f : 1.f); }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void place(const Part& p, const LiveTile& t, bool flat = false) {
    const float f = p.steps ? (float)p.k / p.steps : 1, half = min(t.w, t.h) / 2, q = 1 - f, in = p.steps && !(flat && p.k == p.steps) ? min(24 * S, half * .8f) * f : 0, pull = min(44 * S, half * .9f) * q * q;  // from this far inside its edge on
    const float hw = t.w / 2, hh = t.h / 2, dx = min(pull, hw * .55f), dy = min(pull, hh * .55f), sx = hw / (hw - dx), sy = hh / (hh - dy);  // larger around its middle: the edge shows what lies further in
    Ref<IVisual> v;
    if (!v.from(p.sp)) return;
    p.sb->put_TransformMatrix(M32{ sx, 0, 0, sy, hw - (t.x + hw) * sx, hh - (t.y + hh) * sy });
    v->put_Size(V2{ t.w, t.h });
    v->put_Offset(V3{ t.x, t.y, 0 });
    p.rr->put_Offset(V2{ in, in });
    p.rr->put_Size(V2{ t.w - 2 * in, t.h - 2 * in });
    const float r = max(1.f, min(t.r, half) - in);
    p.rr->put_CornerRadius(V2{ r, r });
}
// The innermost one bends nothing and takes the background directly: that moves even when nobody touches the surface.
static bool piece(Live* o, IVisualCollection* into, ICompositionSurface* from, const LiveTile& t, int of, int k, int steps) {
    Ref<ISpriteVisual> sp; Ref<IVisual> v; Ref<ICompositionEffectBrush> eb; Ref<ICompositionBrush> br, sbr; Ref<ICompositionSurfaceBrush> sb; Ref<ICompositionSurfaceBrush2> sb2;
    Ref<ICompositor5> c5; Ref<ICompositor6> c6; Ref<ICompositionRoundedRectangleGeometry> rr; Ref<ICompositionGeometry> ge; Ref<ICompositionGeometricClip> gc; Ref<ICompositionClip> cl;
    if (FAILED(g_comp->CreateSurfaceBrushWithSurface(from, &sb)) || !sbr.from(sb.p) || !sb2.from(sb.p) || FAILED(g_comp->CreateSpriteVisual(&sp)) || !v.from(sp.p) ||
        FAILED(g_fx->CreateBrush(&eb)) || FAILED(eb->SetSourceParameter(Str(L"back"), k == steps ? g_host : sbr.p)) || !br.from(eb.p) || !c5.from(g_comp) || !c6.from(g_comp) ||
        FAILED(c5->CreateRoundedRectangleGeometry(&rr)) || !ge.from(rr.p) || FAILED(c6->CreateGeometricClipWithGeometry(ge, &gc)) || !cl.from(gc.p)) return false;
    sb->put_Stretch(CompositionStretch_None);
    sb->put_HorizontalAlignmentRatio(0);
    sb->put_VerticalAlignmentRatio(0);
    sp->put_Brush(br);
    v->put_Clip(cl);
    const Part p = { sp, rr, sb2, of, k, steps };
    p.sp->AddRef(); p.rr->AddRef(); p.sb->AddRef();
    o->parts.push_back(p);
    place(p, t);
    return SUCCEEDED(into->InsertAtTop(v));
}
Live* liveOpen(int x, int y, int w, int h, const LiveTile* t, int n, HWND under) {
    if (!wanted() || !ready()) return 0;
    static bool known;
    if (!known) {
        known = true;
        WNDCLASSW c = {};
        c.lpfnWndProc = liveProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Live";
        RegisterClassW(&c);
    }
    Live* o = new Live;
    o->wnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, APP_ID L"Live", L"", WS_POPUP, x, y, w, h, 0, 0, GetModuleHandleW(0), 0);
    if (o->wnd) SetLayeredWindowAttributes(o->wnd, 0, 255, LWA_ALPHA);  // clicks go through it, into other apps too
    const BOOL yes = TRUE;
    auto set = SYS("dwmapi.dll", DwmSetWindowAttribute);
    Ref<Desktop::ICompositorDesktopInterop> di; Ref<IContainerVisual> box; Ref<IVisualCollection> kids; Ref<ICompositionTarget> ct;
    Ref<ISpriteVisual> bk; Ref<IContainerVisual> hide; Ref<IVisual> hv; Ref<IVisualCollection> hk; Ref<ICompositorWithVisualSurface> cw; Ref<ICompositionVisualSurface> vs; Ref<ICompositionSurface> su;
    bool ok = o->wnd && set && SUCCEEDED(set(o->wnd, 17 /* DWMWA_USE_HOSTBACKDROPBRUSH */, &yes, sizeof yes)) && di.from(g_comp) && SUCCEEDED(di->CreateDesktopWindowTarget(o->wnd, FALSE, &o->target)) &&
        ct.from(o->target) && SUCCEEDED(g_comp->CreateContainerVisual(&box)) && SUCCEEDED(box->get_Children(&kids)) && SUCCEEDED(box->QueryInterface(__uuidof(IVisual), (void**)&o->root)) &&
        SUCCEEDED(g_comp->CreateSpriteVisual(&bk)) && SUCCEEDED(bk->QueryInterface(__uuidof(IVisual), (void**)&o->back)) && cw.from(g_comp) && SUCCEEDED(cw->CreateVisualSurface(&vs)) && su.from(vs.p) &&
        SUCCEEDED(g_comp->CreateContainerVisual(&hide)) && hv.from(hide.p) && SUCCEEDED(hide->get_Children(&hk));
    // Windows only keeps the surface up to date on the main screen. On any other one the bent edge stays empty or a picture behind,
    // so there every piece is one even pane straight from Windows, which is always live
    const RECT at = { x, y, x + w, y + h };
    const bool bends = MonitorFromRect(&at, MONITOR_DEFAULTTONEAREST) == MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    if (ok && bends) {                 // it has to be part of the window, but only the surface shows it
        bk->put_Brush(g_host);
        o->back->put_Size(V2{ (float)w, (float)h });
        vs->put_SourceVisual(o->back);
        vs->put_SourceSize(V2{ (float)w, (float)h });
        hk->InsertAtTop(o->back);
        hv->put_Opacity(0);
        kids->InsertAtBottom(hv);
        o->shot = vs.p; o->shot->AddRef();
    }
    for (int i = 0; ok && i < n; i++) {
        const int steps = !bends ? 0 : min(t[i].w, t[i].h) > 120 * S ? 9 : 6;
        for (int k = 0; ok && k <= steps; k++) ok = piece(o, kids, su, t[i], i, k, steps);
    }
    if (!ok) { liveClose(o); return 0; }
    o->tiles.assign(t, t + n);
    o->root->put_Size(V2{ (float)w, (float)h });
    o->root->put_Opacity(g_blur);
    ct->put_Root(o->root);
    SetWindowLongPtrW(o->wnd, GWLP_USERDATA, (LONG_PTR)o);
    SetTimer(o->wnd, 1, 16, 0);
    SetWindowPos(o->wnd, under ? under : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return o;
}
HWND liveWnd(Live* o) { return o ? o->wnd : 0; }
void liveGrow(Live* o, float ax, float ay, float kx, float ky, float a) {
    if (!o) return;
    o->root->put_CenterPoint(V3{ ax, ay, 0 });
    o->root->put_Scale(V3{ kx, ky, 1 });
    o->root->put_Opacity((o->seen = a) * g_blur);
}
void liveBlur(float a) { g_blur = a; }
void liveFresh(Live* o) { if (o) o->root->put_Opacity(o->seen * g_blur); }
void liveShape(Live* o, const LiveTile* t) {
    if (!o) return;
    for (size_t i = 0; i < o->tiles.size(); i++) o->tiles[i] = t[i];
    for (auto& p : o->parts) place(p, t[p.of], o->flat);
}
void liveSize(Live* o, int x, int y, int w, int h, const LiveTile* t) {
    if (!o) return;
    const V2 z = { (float)w, (float)h };
    o->root->put_Size(z);
    if (o->shot) { o->back->put_Size(z); o->shot->put_SourceSize(z); }
    liveShape(o, t);
    SetWindowPos(o->wnd, 0, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}
void liveFlat(Live* o, bool on) {      // the innermost piece is always live, on every screen: it covers all of it
    if (!o || o->flat == on) return;
    o->flat = on;
    for (auto& p : o->parts) place(p, o->tiles[p.of], on);
}
void livePace(Live* o, UINT ms) { if (o && o->pace != ms) { o->pace = ms; SetTimer(o->wnd, 1, ms, 0); } }
void liveClose(Live*& o) {
    if (!o) return;
    for (auto& p : o->parts) { p.sp->Release(); p.rr->Release(); p.sb->Release(); }
    if (o->wnd) KillTimer(o->wnd, 1);
    if (o->shot) o->shot->Release();
    if (o->back) o->back->Release();
    if (o->root) o->root->Release();
    if (o->target) { Ref<ABI::Windows::Foundation::IClosable> c; if (c.from(o->target)) c->Close(); o->target->Release(); }
    if (o->wnd) DestroyWindow(o->wnd);
    delete o;
    o = 0;
}
#else
Live* liveOpen(int, int, int, int, const LiveTile*, int, HWND) { return 0; }
HWND liveWnd(Live*) { return 0; }
void liveGrow(Live*, float, float, float, float, float) {}
void liveShape(Live*, const LiveTile*) {}
void liveSize(Live*, int, int, int, int, const LiveTile*) {}
void liveFlat(Live*, bool) {}
void livePace(Live*, UINT) {}
void liveBlur(float) {}
void liveFresh(Live*) {}
void liveClose(Live*&) {}
#endif
