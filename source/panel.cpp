// Portable Desktop - the panels of the dock. Slow questions to Windows (radios, networks, monitors, installed apps) run on short background threads.
#include "panel.h"
#include "glass.h"
#include "desk.h"
#include "tools.h"
#include "tray.h"
#include "dock.h"
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <inspectable.h>
#include <roapi.h>
#include <winstring.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <wlanapi.h>
#include <netlistmgr.h>
#include <setupapi.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <math.h>
#include <algorithm>
using std::min; using std::max;
#undef small

enum { WM_P_APPS = WM_APP + 50, WM_P_RADIO, WM_P_WLAN, WM_P_BT, WM_P_LIGHT };  // answers from the threads, lParam = the data
static HWND g_msg;            // receives them, also while no panel is open
static HMONITOR g_on;

template <class T> static void drop(T*& p) { if (p) { p->Release(); p = 0; } }
static void thread(DWORD(WINAPI* f)(void*), void* v = 0) { if (HANDLE h = CreateThread(0, 0, f, v, 0, 0)) CloseHandle(h); }
template <class T> static void answer(UINT m, T* v) { if (!PostMessageW(g_msg, m, 0, (LPARAM)v)) delete v; }
struct Com {
    bool ok;
    Com() { ok = SUCCEEDED(SYS("ole32.dll", CoInitializeEx)(0, COINIT_MULTITHREADED)); }
    ~Com() { if (ok) SYS("ole32.dll", CoUninitialize)(); }
};
static HRESULT make(REFCLSID c, REFIID i, void** o) { return SYS("ole32.dll", CoCreateInstance)(c, 0, CLSCTX_ALL, i, o); }
static TextOpt font(float size, int weight = 400, int align = AL_LEFT) { TextOpt o; o.size = size; o.weight = weight; o.align = align; return o; }

// ================================================================ Wi-Fi and Bluetooth switches: Windows.Devices.Radios, declared by hand
#define M(name) virtual HRESULT STDMETHODCALLTYPE name
#define SKIP(n) M(skip##n)() = 0;
struct RAsync : IInspectable { SKIP(1) SKIP(2) M(GetResults)(void*) = 0; };
struct RInfo : IInspectable { SKIP(1) M(get_Status)(int*) = 0; };
struct RRadio : IInspectable { M(SetStateAsync)(int, RAsync**) = 0; SKIP(1) SKIP(2) M(get_State)(int*) = 0; M(get_Name)(HSTRING*) = 0; M(get_Kind)(int*) = 0; };
struct RList : IInspectable { M(GetAt)(UINT32, RRadio**) = 0; M(get_Size)(UINT32*) = 0; };
struct RStatics : IInspectable { M(GetRadiosAsync)(RAsync**) = 0; SKIP(1) SKIP(2) M(RequestAccessAsync)(RAsync**) = 0; };
#undef SKIP
static const GUID ID_RStatics = { 0x5fb6a12e, 0x67cb, 0x46ae, { 0xaa, 0xe9, 0x65, 0x91, 0x9f, 0x86, 0xef, 0xf4 } };
static const GUID ID_RInfo = { 0x00000036, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
enum { R_WIFI = 1, R_BT = 3 };           // RadioKind
struct Radios { int wifi = 0, bt = 0; };  // 0 = there is none, 1 = on, 2 = off, 3 = switched off elsewhere
static Radios g_radio;

static bool finish(RAsync* op, void* out) {
    if (!op) return false;
    RInfo* i = 0;
    int st = 0;
    if (SUCCEEDED(op->QueryInterface(ID_RInfo, (void**)&i)) && i) {
        for (ULONGLONG t = GetTickCount64(); SUCCEEDED(i->get_Status(&st)) && !st && GetTickCount64() - t < 6000;) Sleep(5);
        i->Release();
    }
    const bool ok = st == 1 && SUCCEEDED(op->GetResults(out));
    op->Release();
    return ok;
}
static DWORD WINAPI radioThread(void* v) {  // v = 0: only look; otherwise kind * 10 + new state
    Com com;
    const int ask = (int)(INT_PTR)v;
    Radios* r = new Radios;
    auto get = SYS("combase.dll", RoGetActivationFactory); auto str = SYS("combase.dll", WindowsCreateStringReference);
    HSTRING_HEADER hd; HSTRING h = 0;
    static const wchar_t name[] = L"Windows.Devices.Radios.Radio";
    RStatics* f = 0;
    if (get && str && SUCCEEDED(str(name, ARRAYSIZE(name) - 1, &hd, &h)) && SUCCEEDED(get(h, ID_RStatics, (void**)&f)) && f) {
        RAsync* op = 0;
        int may = 0;
        if (ask && SUCCEEDED(f->RequestAccessAsync(&op))) finish(op, &may);
        RList* l = 0;
        op = 0;
        if (SUCCEEDED(f->GetRadiosAsync(&op)) && finish(op, &l) && l) {
            UINT32 n = 0;
            l->get_Size(&n);
            for (UINT32 i = 0; i < n; i++) {
                RRadio* q = 0;
                if (FAILED(l->GetAt(i, &q)) || !q) continue;
                int kind = 0, state = 0, done = 0;
                q->get_Kind(&kind);
                op = 0;
                if (ask / 10 == kind && SUCCEEDED(q->SetStateAsync(ask % 10, &op))) finish(op, &done);
                q->get_State(&state);
                if (kind == R_WIFI) r->wifi = state;
                if (kind == R_BT) r->bt = state;
                q->Release();
            }
            l->Release();
        }
        f->Release();
    }
    answer(WM_P_RADIO, r);
    return 0;
}

// ================================================================ Wi-Fi networks
struct Net { wstr name, profile; int signal; bool lock, on; };
struct Wlan { bool denied = false, up = false; wstr name; std::vector<Net> list; };
static Wlan g_wlan;

static wstr netName(const GUID& adapter) {  // works without the location permission
    INetworkListManager* m = 0; IEnumNetworkConnections* e = 0; INetworkConnection* c = 0;
    wstr o;
    if (FAILED(make(CLSID_NetworkListManager, IID_INetworkListManager, (void**)&m)) || !m) return o;
    if (SUCCEEDED(m->GetNetworkConnections(&e)) && e) {
        while (o.empty() && e->Next(1, &c, 0) == S_OK && c) {
            GUID g = {};
            INetwork* n = 0;
            if (SUCCEEDED(c->GetAdapterId(&g)) && IsEqualGUID(g, adapter) && SUCCEEDED(c->GetNetwork(&n)) && n) {
                BSTR b = 0;
                if (SUCCEEDED(n->GetName(&b)) && b) { o = b; SYS("oleaut32.dll", SysFreeString)(b); }
                n->Release();
            }
            drop(c);
        }
        e->Release();
    }
    m->Release();
    return o;
}
static DWORD WINAPI wlanThread(void* v) {  // v = name of a saved network to connect to, or 0
    Com com;
    wstr* to = (wstr*)v;
    Wlan* r = new Wlan;
    HANDLE h = 0;
    DWORD ver = 0;
    WLAN_INTERFACE_INFO_LIST* is = 0;
    auto open = SYS("wlanapi.dll", WlanOpenHandle);
    if (open && !open(2, 0, &ver, &h)) {
        auto freeMem = SYS("wlanapi.dll", WlanFreeMemory); auto list = SYS("wlanapi.dll", WlanGetAvailableNetworkList);
        if (!SYS("wlanapi.dll", WlanEnumInterfaces)(h, 0, &is) && is && is->dwNumberOfItems) {
            const GUID g = is->InterfaceInfo[0].InterfaceGuid;
            if (to) {
                WLAN_CONNECTION_PARAMETERS p = {};
                p.wlanConnectionMode = wlan_connection_mode_profile; p.strProfile = to->c_str(); p.dot11BssType = dot11_BSS_type_any;
                SYS("wlanapi.dll", WlanConnect)(h, &g, &p, 0);
                Sleep(3500);
            } else { SYS("wlanapi.dll", WlanScan)(h, &g, 0, 0, 0); }
            r->up = is->InterfaceInfo[0].isState == wlan_interface_state_connected;
            r->name = netName(g);
            r->up |= !r->name.empty();
            WLAN_AVAILABLE_NETWORK_LIST* l = 0;
            const DWORD e = list(h, &g, 0, 0, &l);
            r->denied = e == ERROR_ACCESS_DENIED;
            if (!e && l) for (DWORD i = 0; i < l->dwNumberOfItems; i++) {
                const WLAN_AVAILABLE_NETWORK& w = l->Network[i];
                Net n = { utf16((const char*)w.dot11Ssid.ucSSID, w.dot11Ssid.uSSIDLength), w.strProfileName, (int)w.wlanSignalQuality, w.bSecurityEnabled != 0, (w.dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0 };
                if (n.name.empty()) continue;
                if (n.on) r->name = n.name;
                bool have = false;
                for (auto& o : r->list) if (o.name == n.name) { have = true; if (o.profile.empty()) o.profile = n.profile; o.on |= n.on; o.signal = max(o.signal, n.signal); }
                if (!have) r->list.push_back(n);
            }
            if (l) freeMem(l);
            std::sort(r->list.begin(), r->list.end(), [](const Net& a, const Net& b) { return a.on != b.on ? a.on : a.profile.empty() != b.profile.empty() ? !a.profile.empty() : a.signal > b.signal; });
        }
        if (is) freeMem(is);
        SYS("wlanapi.dll", WlanCloseHandle)(h, 0);
    }
    delete to;
    answer(WM_P_WLAN, r);
    return 0;
}

// ================================================================ Bluetooth devices
struct Device { wstr name; bool on; };
static std::vector<Device> g_bt;
static DWORD WINAPI btThread(void*) {
    static const GUID CLASS = { 0xe0cbf06c, 0xcd8b, 0x4647, { 0xbb, 0x8a, 0x26, 0x3b, 0x43, 0xf0, 0xf9, 0x74 } };
    static const DEVPROPKEY NAME = { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 10 }, ON = { { 0x83da6326, 0x97a6, 0x4088, { 0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29 } }, 15 };
    auto* out = new std::vector<Device>;
    auto prop = SYS("setupapi.dll", SetupDiGetDevicePropertyW);
    HDEVINFO d = SYS("setupapi.dll", SetupDiGetClassDevsW)(&CLASS, 0, 0, DIGCF_PRESENT);
    if (d != INVALID_HANDLE_VALUE && prop) {
        SP_DEVINFO_DATA i = { sizeof i };
        for (DWORD n = 0; SYS("setupapi.dll", SetupDiEnumDeviceInfo)(d, n, &i); n++) {
            wchar_t id[300] = L"", name[128] = L"";
            DEVPROPTYPE t = 0;
            char on = 0;
            SYS("setupapi.dll", SetupDiGetDeviceInstanceIdW)(d, &i, id, 300, 0);
            if (_wcsnicmp(id, L"BTHENUM\\DEV_", 12) && _wcsnicmp(id, L"BTHLE\\DEV_", 10)) continue;
            if (!prop(d, &i, &NAME, &t, (BYTE*)name, sizeof name - 2, 0, 0) || !*name) continue;
            prop(d, &i, &ON, &t, (BYTE*)&on, 1, 0, 0);
            bool have = false;
            for (auto& o : *out) if (o.name == name) { have = true; o.on |= on != 0; }
            if (!have) out->push_back({ name, on != 0 });
        }
        SYS("setupapi.dll", SetupDiDestroyDeviceInfoList)(d);
    }
    std::sort(out->begin(), out->end(), [](const Device& a, const Device& b) { return a.on != b.on ? a.on : _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    answer(WM_P_BT, out);
    return 0;
}

// ================================================================ brightness: monitors are asked over their cable, which takes a moment
struct Light { HMONITOR mon; int lo, hi, now; };
static std::vector<Light> g_light;
static volatile LONG g_want[8] = { -1, -1, -1, -1, -1, -1, -1, -1 }, g_writing;

template <class F> static void physical(HMONITOR m, F f) {
    DWORD n = 0;
    auto count = SYS("dxva2.dll", GetNumberOfPhysicalMonitorsFromHMONITOR);
    if (!count || !count(m, &n) || !n) return;
    std::vector<PHYSICAL_MONITOR> p(n);
    if (!SYS("dxva2.dll", GetPhysicalMonitorsFromHMONITOR)(m, n, p.data())) return;
    f(p[0].hPhysicalMonitor);
    SYS("dxva2.dll", DestroyPhysicalMonitors)(n, p.data());
}
static DWORD WINAPI lightThread(void*) {
    auto* out = new std::vector<Light>;
    std::vector<HMONITOR> all;
    EnumDisplayMonitors(0, 0, [](HMONITOR m, HDC, LPRECT, LPARAM l) -> BOOL { ((std::vector<HMONITOR>*)l)->push_back(m); return TRUE; }, (LPARAM)&all);
    std::sort(all.begin(), all.end(), [](HMONITOR a, HMONITOR b) { return (a == g_on) > (b == g_on); });  // the one with the dock first
    for (HMONITOR m : all) physical(m, [&](HANDLE h) {
        DWORD lo = 0, now = 0, hi = 0;
        if (out->size() < 3 && SYS("dxva2.dll", GetMonitorBrightness)(h, &lo, &now, &hi) && hi > lo) out->push_back({ m, (int)lo, (int)hi, (int)now });
    });
    answer(WM_P_LIGHT, out);
    return 0;
}
static DWORD WINAPI lightSet(void* v) {  // only the newest wish counts while the slider moves
    std::vector<Light>* l = (std::vector<Light>*)v;
    for (bool more = true; more;) {
        more = false;
        for (size_t i = 0; i < l->size(); i++) {
            const LONG w = InterlockedExchange(&g_want[i], -1);
            if (w < 0) continue;
            more = true;
            physical((*l)[i].mon, [&](HANDLE h) { SYS("dxva2.dll", SetMonitorBrightness)(h, (DWORD)w); });
        }
    }
    delete l;
    InterlockedExchange(&g_writing, 0);
    return 0;
}
static void setLight(size_t i, int value) {
    if (i >= g_light.size()) return;
    g_light[i].now = value;
    InterlockedExchange(&g_want[i], value);
    if (!InterlockedExchange(&g_writing, 1)) thread(lightSet, new std::vector<Light>(g_light));
}

// ================================================================ sound
struct PolicyConfig : IUnknown {  // how the Windows sound page itself changes the output device
#define SKIP(n) M(skip##n)() = 0;
    SKIP(1) SKIP(2) SKIP(3) SKIP(4) SKIP(5) SKIP(6) SKIP(7) SKIP(8) SKIP(9) SKIP(10)
#undef SKIP
    M(SetDefaultEndpoint)(LPCWSTR id, int role) = 0;
};
static const GUID ID_Enum = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } }, CL_Enum = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID ID_Volume = { 0x5CDF2C82, 0x841E, 0x4546, { 0x97, 0x22, 0x0C, 0xF7, 0x40, 0x78, 0x22, 0x9A } };
static const GUID CL_Policy = { 0x870af99c, 0x171d, 0x4f9e, { 0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9 } }, ID_Policy = { 0xf8679f50, 0x850a, 0x41cf, { 0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8 } };
static const PROPERTYKEY KEY_Name = { { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };
struct Output { wstr id, name; bool on; };
static float g_vol = -1;  // -1 = this PC has no sound
static bool g_muted;

template <class F> static void sound(F f) {
    IMMDeviceEnumerator* e = 0; IMMDevice* d = 0; IAudioEndpointVolume* v = 0;
    if (SUCCEEDED(make(CL_Enum, ID_Enum, (void**)&e)) && e && SUCCEEDED(e->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && d && SUCCEEDED(d->Activate(ID_Volume, CLSCTX_ALL, 0, (void**)&v)) && v) f(v);
    drop(v); drop(d); drop(e);
}
static bool readSound() {  // true when something changed
    const float was = g_vol;
    const bool m = g_muted;
    g_vol = -1;
    sound([](IAudioEndpointVolume* v) { BOOL b = FALSE; v->GetMasterVolumeLevelScalar(&g_vol); v->GetMute(&b); g_muted = b != 0; });
    return fabsf(was - g_vol) > .004f || m != g_muted;
}
static std::vector<Output> outputs() {
    std::vector<Output> o;
    IMMDeviceEnumerator* e = 0; IMMDevice* d = 0; IMMDeviceCollection* c = 0;
    if (FAILED(make(CL_Enum, ID_Enum, (void**)&e)) || !e) return o;
    auto idOf = [](IMMDevice* d) { LPWSTR s = 0; wstr r; if (SUCCEEDED(d->GetId(&s)) && s) { r = s; SYS("ole32.dll", CoTaskMemFree)(s); } return r; };
    wstr now;
    if (SUCCEEDED(e->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && d) { now = idOf(d); drop(d); }
    UINT n = 0;
    if (SUCCEEDED(e->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &c)) && c) c->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        if (FAILED(c->Item(i, &d)) || !d) continue;
        IPropertyStore* p = 0;
        PROPVARIANT v = {};
        Output x;
        x.id = idOf(d); x.on = x.id == now; x.name = L"Speakers";
        if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &p)) && p) { if (SUCCEEDED(p->GetValue(KEY_Name, &v)) && v.vt == VT_LPWSTR && v.pwszVal) x.name = v.pwszVal; SYS("ole32.dll", PropVariantClear)(&v); p->Release(); }
        o.push_back(x);
        drop(d);
    }
    drop(c); drop(e);
    return o;
}
static void useOutput(const wstr& id) {
    PolicyConfig* p = 0;
    if (FAILED(make(CL_Policy, ID_Policy, (void**)&p)) || !p) return;
    for (int role = 0; role < 3; role++) p->SetDefaultEndpoint(id.c_str(), role);
    p->Release();
}

// ================================================================ quick settings
static const float PADP = 14;
static Media g_play;          // what is playing, without the picture file
static Surf g_art;
static void transport(Surf& s, int kind, float x, float y, float z, Col c) {  // MC_...; filled, unlike the other icons
    if (s.shade > 0 && c.rgb == 0xFFFFFF) { const float d = s.shade; s.shade = 0; transport(s, kind, x, y + 1 / S, z, { 0, c.a * d }); s.shade = d; }
    if (kind == MC_TOGGLE && g_play.playing) { roundRect(s, x - z * .55f, y - z * .6f, z * .38f, z * 1.2f, z * .1f, c); roundRect(s, x + z * .17f, y - z * .6f, z * .38f, z * 1.2f, z * .1f, c); return; }
    if (kind == MC_TOGGLE) { const float t[] = { x - z * .42f, y - z * .66f, x + z * .7f, y, x - z * .42f, y + z * .66f }; triangle(s, t, c); return; }
    for (int i = 0; i < 2; i++) {
        const float a = x + (i - 1) * z * .72f, b = a + z * .72f;
        const float n[] = { a, y - z * .5f, b, y, a, y + z * .5f }, p[] = { b, y - z * .5f, b, y + z * .5f, a, y };
        triangle(s, kind == MC_NEXT ? n : p, c);
    }
}
struct Quick : Pane {
    enum { Q_WIFI = 1, Q_WIFIGO, Q_BT, Q_BTGO, Q_AWAKE, Q_SHOT, Q_TASKS, Q_SET, Q_VOL, Q_MUTE, Q_OUTGO, Q_LIGHT, Q_BACK, Q_ROW, Q_MORE, Q_FOCUS, Q_LOCK, Q_MEDIA };
    enum { P_MAIN, P_WIFI, P_BT, P_OUT };
    static constexpr float U = 74, GAP = 12, BIG = U * 2 + GAP, WIDE = BIG * 2 + GAP;  // everything sits on a grid of four
    int page = P_MAIN;
    float scroll = 0, tall = 0, tallH = 0;
    bool busyWifi = false, busyBt = false;
    std::vector<Output> outs;
    POINT at = {};

    static bool battery(SYSTEM_POWER_STATUS& b) { return GetSystemPowerStatus(&b) && !(b.BatteryFlag & 128) && b.BatteryFlag != 255 && b.BatteryLifePercent <= 100; }
    static int own() { for (int i = 0; i < (int)g_light.size(); i++) if (g_light[i].mon == g_on) return i; return g_light.empty() ? -1 : 0; }  // the light of this screen
    void open() {
        page = P_MAIN;
        readSound();
        thread(radioThread); thread(wlanThread); thread(btThread); thread(lightThread);
        lay();
    }
    void lay() {  // the pieces of glass, then the window
        scroll = 0;
        tiles.clear();
        float H = BIG * 2 + GAP * 2 + U;
        if (page == P_MAIN) {
            const float x2 = BIG + GAP, y2 = BIG + GAP, y3 = y2 * 2, r = U / 2;
            tiles = { { 0, 0, BIG, BIG, 38 }, { x2, 0, BIG, BIG, 38 }, { 0, y2, BIG, U, r }, { 0, y2 + U + GAP, U, U, r }, { U + GAP, y2 + U + GAP, U, U, r } };
            if (own() >= 0) { tiles.push_back({ x2, y2, U, BIG, 30 }); tiles.push_back({ x2 + U + GAP, y2, U, BIG, 30 }); }
            else tiles.push_back({ x2, y2, BIG, BIG, 38 });
            for (int i = 0; i < 4; i++) tiles.push_back({ i * (U + GAP), y3, U, U, r });
            for (size_t i = 1; i < g_light.size(); i++, H += 44 + GAP) tiles.push_back({ 0, H + GAP, WIDE, 44, 22 });
            SYSTEM_POWER_STATUS b;
            if (battery(b)) { tiles.push_back({ 0, H + GAP, WIDE, 40, 20 }); H += 40 + GAP; }
            tallH = H;
        }
        show(WIDE, max(H, tallH), at.x - (int)(WIDE / 2 * S), at.y - (int)(max(H, tallH) * S), 30, true);
    }
    void connect(Surf& s, float y, int id, int go, int icon, const wchar_t* name, const wstr& state, bool on, bool off) {
        const bool h1 = !off && zone(8, y, 54, 64, id), h2 = zone(62, y, BIG - 70, 64, go);
        if (h2) roundRect(s, 62, y + 8, BIG - 72, 48, 14, plate());
        circle(s, 36, y + 32, 23, 0, on ? Col{ 0x0A84FF, h1 ? .85f : 1 } : ink(h1 ? .28f : .17f));
        glassIcon(s, icon, 25, y + 21, 22, on ? Col{ 0xFFFFFF, 1 } : ink(off ? .4f : .95f));
        text(s, name, 66, y + 15, BIG - 74, ink(), font(12.5f, 700));
        text(s, state, 66, y + 32, BIG - 74, ink(.72f), font(10.5f, 500));
    }
    void media(Surf& s, float x) {
        const bool any = g_play.active;
        if (g_art.p && any) blit(s, g_art, (int)roundf((x + 16) * S), (int)roundf(16 * S), 1);
        else { roundRect(s, x + 16, 16, 44, 44, 11, ink(.14f)); transport(s, MC_TOGGLE, x + 38, 38, 13, ink(.5f)); }
        TextOpt o = font(12.5f, 700);
        text(s, any ? g_play.title : L"Not Playing", x + 16, 68, BIG - 32, ink(any ? 1 : .7f), o);
        if (any) text(s, g_play.artist, x + 16, 85, BIG - 32, ink(.72f), font(11, 500));
        for (int i = 0; i < 3; i++) {
            const bool can = any && (i == MC_TOGGLE ? g_play.canToggle : i == MC_PREV ? g_play.canPrev : g_play.canNext);
            const float cx = x + BIG / 2 + (i - 1) * 46;
            if (can && zone(cx - 22, 106, 44, 44, Q_MEDIA, i)) circle(s, cx, 128, 20, 0, ink(.16f));
            transport(s, i, cx, 128, i == MC_TOGGLE ? 15.f : 12.f, ink(can ? 1 : .35f));
        }
    }
    void round(Surf& s, float x, float y, int id, int icon, const wchar_t* name, bool on = false) {
        const bool h = zone(x, y, U, U, id);
        if (on) circle(s, x + U / 2, y + U / 2, U / 2 - 1, 0, { 0x0A84FF, h ? .85f : .95f });
        else if (h) circle(s, x + U / 2, y + U / 2, U / 2 - 1, 0, ink(.14f));
        const Col c = on ? Col{ 0xFFFFFF, 1 } : ink();
        glassIcon(s, icon, x + U / 2 - 12, y + 14, 24, c);
        text(s, name, x + 4, y + 43, U - 8, { c.rgb, .92f }, font(10, 600, AL_CENTER));
    }
    void tower(Surf& s, float x, float y, float W, int id, int arg, float v, bool off) {  // a tall slider, filled from the bottom
        const float r = W > U ? 38.f : 30.f, level = off ? 0 : v;
        const bool h = !off && zone(x, y, W, BIG, id, arg, SL_UP);
        if (level > 0) {
            s.clip(x, y + BIG * (1 - level), W, BIG * level);
            roundRect(s, x, y, W, BIG, r, { 0xFFFFFF, .95f });
            s.unclip();
        }
        const bool mute = id == Q_VOL && (g_muted || v < .005f), over = level > .24f;
        const bool m = id == Q_VOL && !off && zone(x + W / 2 - 22, y + BIG - 50, 44, 42, Q_MUTE);  // over the slider
        const Col c = off ? ink(.35f) : !over ? ink(m ? 1 : .95f) : id == Q_LIGHT ? Col{ 0xFFB800, 1 } : Col{ m ? 0x0A84FFu : 0x3AA0F5u, 1 };
        glassIcon(s, id == Q_LIGHT ? IC_SUN : mute || off ? IC_MUTE : IC_SOUND, x + W / 2 - 13, y + BIG - 42, 26, c);
        if (h || m || held.id == id) text(s, std::to_wstring((int)roundf(v * 100)) + L"%", x, y + 12, W, level > .86f ? Col{ 0x1F2937, .85f } : ink(), font(12, 700, AL_CENTER));
    }
    void slider(Surf& s, float x, float y, float W, int arg, float v) {
        zone(x, y, W, 44, Q_LIGHT, arg, SL_RIGHT);
        s.clip(x, y, max(44.f, W * v), 44);
        roundRect(s, x, y, W, 44, 22, { 0xFFFFFF, .95f });
        s.unclip();
        glassIcon(s, IC_SUN, x + 13, y + 12, 20, { 0xFFB800, 1 });
        text(s, L"Screen " + std::to_wstring(arg + 1), x + W - 112, y + 14, 98, W * (1 - v) > 120 ? ink(.85f) : Col{ 0x1F2937, .8f }, font(12, 600, AL_RIGHT));
    }
    static wstr radioState(int r) { return r == 1 ? L"On" : r == 0 ? L"Not available" : L"Off"; }
    void paint(Surf& s) override {
        if (page != P_MAIN) { paintList(s); return; }
        const float x2 = BIG + GAP, y2 = BIG + GAP, y3 = y2 * 2;
        int con = 0;
        wstr dev;
        for (auto& d : g_bt) if (d.on) { if (!con++) dev = d.name; }
        connect(s, 12, Q_WIFI, Q_WIFIGO, IC_WIFI, L"Wi-Fi", busyWifi ? L"One moment..." : g_radio.wifi != 1 ? radioState(g_radio.wifi) : g_wlan.name.empty() ? L"Not connected" : g_wlan.name, g_radio.wifi == 1, !g_radio.wifi || busyWifi);
        connect(s, 84, Q_BT, Q_BTGO, IC_BT, L"Bluetooth", busyBt ? L"One moment..." : g_radio.bt != 1 || !con ? radioState(g_radio.bt) : con == 1 ? dev : std::to_wstring(con) + L" devices", g_radio.bt == 1, !g_radio.bt || busyBt);
        media(s, x2);

        const bool on = awakeOn(), h = zone(0, y2, BIG, U, Q_AWAKE);
        if (h) roundRect(s, 1, y2 + 1, BIG - 2, U - 2, U / 2 - 1, ink(.1f));
        circle(s, 37, y2 + U / 2, 23, 0, on ? Col{ 0x0A84FF, 1 } : ink(.17f));
        glassIcon(s, IC_AWAKE, 26, y2 + U / 2 - 11, 22, on ? Col{ 0xFFFFFF, 1 } : ink());
        text(s, L"Keep Awake", 68, y2 + 21, BIG - 78, ink(), font(12.5f, 700));
        text(s, on ? L"On" : L"Off", 68, y2 + 38, BIG - 78, ink(.72f), font(10.5f, 500));
        round(s, 0, y2 + U + GAP, Q_SHOT, IC_SHOT, L"Screenshot");
        round(s, U + GAP, y2 + U + GAP, Q_TASKS, IC_TASKS, L"Tasks");

        const int me = own();
        if (me >= 0) { const Light& l = g_light[me]; tower(s, x2, y2, U, Q_LIGHT, me, (float)(l.now - l.lo) / (l.hi - l.lo), false); }
        tower(s, me >= 0 ? x2 + U + GAP : x2, y2, me >= 0 ? U : BIG, Q_VOL, 0, g_vol < 0 || g_muted ? 0 : g_vol, g_vol < 0);

        round(s, 0, y3, Q_OUTGO, IC_SOUND, L"Output");
        round(s, U + GAP, y3, Q_FOCUS, IC_FOCUS, L"Focus", toolOn(V_FOCUS));
        round(s, (U + GAP) * 2, y3, Q_LOCK, IC_LOCK, L"Lock");
        round(s, (U + GAP) * 3, y3, Q_SET, IC_GEAR, L"PC Settings");
        float y = y3 + U + GAP;
        for (int i = 0; i < (int)g_light.size(); i++) if (i != me) { const Light& l = g_light[i]; slider(s, 0, y, WIDE, i, (float)(l.now - l.lo) / (l.hi - l.lo)); y += 44 + GAP; }
        SYSTEM_POWER_STATUS b;
        if (battery(b)) { glassIcon(s, IC_BATTERY, 16, y + 10, 20, ink()); text(s, std::to_wstring(b.BatteryLifePercent) + (b.ACLineStatus == 1 ? L"%, plugged in" : L"%"), 44, y + 12, WIDE - 60, ink(.9f), font(12.5f, 600)); }
    }
    void row(Surf& s, float y, int i, int icon, const wstr& name, const wstr& state, bool on, bool can, bool lock = false) {
        const bool h = can && zone(8, y, w - 16, 42, Q_ROW, i);
        if (h) roundRect(s, 8, y, w - 16, 40, 12, plate());
        circle(s, 32, y + 20, 14, 0, on ? Col{ 0x0A84FF, 1 } : ink(.14f));
        glassIcon(s, icon, 24, y + 12, 16, on ? Col{ 0xFFFFFF, 1 } : ink(.9f));
        text(s, name, 56, state.empty() ? y + 11 : y + 4, w - 110, ink(), font(13, on ? 600 : 500));
        if (!state.empty()) text(s, state, 56, y + 21, w - 110, ink(.6f), font(11));
        if (lock) glassIcon(s, IC_LOCK, w - 38, y + 12, 15, ink(.55f));
    }
    void paintList(Surf& s) {
        const bool h = zone(8, 8, 200, 34, Q_BACK);
        if (h) roundRect(s, 8, 8, 34, 34, 11, plate());
        glassIcon(s, IC_LEFT, 16, 16, 18, ink());
        text(s, page == P_WIFI ? L"Wi-Fi" : page == P_BT ? L"Bluetooth" : L"Sound Output", 48, 14, 220, ink(), font(15, 700));
        const float top = 48, end = h_() - 50;
        s.clip(0, top, w, end - top);
        float y = top - scroll;
        TextOpt note = font(12.5f);
        note.maxLines = 6;
        if (page == P_WIFI) {
            if (g_wlan.list.empty()) {
                if (g_wlan.up) { row(s, y, 0, IC_WIFI, g_wlan.name.empty() ? L"Wi-Fi" : g_wlan.name, L"Connected", true, false); y += 50; }
                text(s, g_radio.wifi != 1 ? L"Wi-Fi is off." : g_wlan.denied ? L"Windows only shows the networks around you to apps that may use your location. Turn on Location, and \"Let desktop apps access your location\", to see and choose them here." : L"Looking for networks...", 20, y + 4, w - 40, ink(.75f), note);
            } else for (size_t i = 0; i < g_wlan.list.size(); i++, y += 44) { const Net& n = g_wlan.list[i]; row(s, y, (int)i, IC_WIFI, n.name, n.on ? L"Connected" : !n.profile.empty() ? L"Saved" : L"", n.on, !n.on, n.lock); }
        } else if (page == P_BT) {
            if (g_bt.empty() || g_radio.bt != 1) text(s, g_radio.bt != 1 ? L"Bluetooth is off." : L"No paired devices yet.", 20, y + 4, w - 40, ink(.75f), note);
            else for (size_t i = 0; i < g_bt.size(); i++, y += 44) row(s, y, (int)i, IC_BT, g_bt[i].name, g_bt[i].on ? L"Connected" : L"Paired", g_bt[i].on, false);
        } else for (size_t i = 0; i < outs.size(); i++, y += 44) row(s, y, (int)i, IC_SOUND, outs[i].name, L"", outs[i].on, !outs[i].on);
        tall = max(0.f, y + scroll - end);
        s.unclip();
        fillRect(s, 16, end + 4, w - 32, 1, ink(.13f));
        const wchar_t* more = page == P_WIFI ? g_wlan.denied && g_radio.wifi == 1 ? L"Open Location Settings" : L"More Wi-Fi Settings" : page == P_BT ? L"Pair or Connect a Device" : L"More Sound Settings";
        const bool m = zone(8, end + 9, w - 16, 34, Q_MORE);
        if (m) roundRect(s, 8, end + 9, w - 16, 34, 11, plate());
        text(s, more, 20, end + 17, w - 40, ink(.92f), font(12.5f, 600));
    }
    float h_() const { return Pane::h; }
    void go(int p) { page = p; lay(); }
    void leaveTo(const wchar_t* what) { close(); deskOpen(what, 0); }
    void act(int id, int arg) override {
        switch (id) {
        case Q_WIFI: busyWifi = true; thread(radioThread, (void*)(INT_PTR)(R_WIFI * 10 + (g_radio.wifi == 1 ? 2 : 1))); redraw(); break;
        case Q_BT: busyBt = true; thread(radioThread, (void*)(INT_PTR)(R_BT * 10 + (g_radio.bt == 1 ? 2 : 1))); redraw(); break;
        case Q_WIFIGO: thread(wlanThread); go(P_WIFI); break;
        case Q_BTGO: thread(btThread); go(P_BT); break;
        case Q_OUTGO: outs = outputs(); go(P_OUT); break;
        case Q_BACK: go(P_MAIN); break;
        case Q_AWAKE: awakeSet(!awakeOn()); redraw(); break;
        case Q_SHOT: leaveTo(L"ms-screenclip:"); break;
        case Q_TASKS: leaveTo(L"taskmgr.exe"); break;
        case Q_SET: leaveTo(L"ms-settings:"); break;
        case Q_FOCUS: close(); toolShow(V_FOCUS); break;
        case Q_LOCK: close(); LockWorkStation(); break;
        case Q_MEDIA: mediaCommand(arg); break;
        case Q_MUTE: sound([](IAudioEndpointVolume* v) { v->SetMute(!g_muted, 0); }); readSound(); redraw(); break;
        case Q_MORE: leaveTo(page == P_WIFI ? g_wlan.denied && g_radio.wifi == 1 ? L"ms-settings:privacy-location" : L"ms-settings:network-wifi" : page == P_BT ? L"ms-settings:bluetooth" : L"ms-settings:sound"); break;
        case Q_ROW:
            if (page == P_OUT && arg < (int)outs.size()) { useOutput(outs[arg].id); outs = outputs(); readSound(); redraw(); }
            if (page == P_WIFI && arg < (int)g_wlan.list.size()) {
                if (g_wlan.list[arg].profile.empty()) leaveTo(L"ms-settings:network-wifi");  // a new network needs its password: Windows asks for it
                else { busyWifi = true; thread(wlanThread, new wstr(g_wlan.list[arg].profile)); go(P_MAIN); }
            }
            break;
        }
    }
    void drag(int id, float v, bool) override {
        if (id == Q_VOL) { sound([&](IAudioEndpointVolume* e) { if (g_muted) e->SetMute(FALSE, 0); e->SetMasterVolumeLevelScalar(v, 0); }); g_vol = v; g_muted = false; }
        if (id == Q_LIGHT) light(held.arg, v);
        redraw();
    }
    static void light(int i, float v) {
        if (i < 0 || i >= (int)g_light.size()) return;
        const Light& l = g_light[i];
        const int n = l.lo + (int)roundf(max(0.f, min(1.f, v)) * (l.hi - l.lo));
        if (n != l.now) setLight(i, n);
    }
    void wheel(int d) override {
        if (page != P_MAIN) { scroll = max(0.f, min(tall, scroll - d * .5f)); redraw(); return; }
        if ((hot.id == Q_VOL || hot.id == Q_MUTE) && g_vol >= 0) drag(Q_VOL, max(0.f, min(1.f, g_vol + d / 6000.f)), true);
        if (hot.id == Q_LIGHT && hot.arg < (int)g_light.size()) { const Light& l = g_light[hot.arg]; light(hot.arg, (float)(l.now - l.lo) / (l.hi - l.lo) + d / 2400.f); redraw(); }
    }
    bool key(WPARAM k) override { if ((k == VK_ESCAPE || k == VK_BACK) && page != P_MAIN) { go(P_MAIN); return true; } return false; }
    void tick() override { if (!held.id && readSound()) redraw(); }
};
static Quick g_quick;

// ================================================================ time, calendar, notifications
static std::vector<Toast> g_notes;  // newest first
struct Calendar : Pane {
    enum { C_PREV = 1, C_NEXT, C_TODAY, C_TOOL, C_CLEAR, C_ALL, C_NOTE };
    int month = 0;  // from this one
    float scroll = 0, tall = 0;
    wstr shown;
    POINT at = {};
    static wstr time() { wchar_t b[64] = L""; GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, 0, 0, b, 64); return b; }
    static wstr date(const SYSTEMTIME& t, const wchar_t* f) { wchar_t b[96] = L""; GetDateFormatEx(L"en-US", 0, &t, f, b, 96, 0); return b; }
    static int days(int y, int m) { static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 }; return m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0) ? 29 : d[m - 1]; }
    static int weekday(int y, int m, int d) { static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 }; if (m < 3) y--; return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7; }  // 0 = Sunday
    void open() {
        month = 0; scroll = 0;
        const float H = 560;
        show(348, H, at.x - (int)(174 * S), at.y - (int)(H * S), 24, true);
        for (auto& n : g_notes) n.fresh = false;
        dockUnread(0);
    }
    void paint(Surf& s) override {
        SYSTEMTIME t;
        GetLocalTime(&t);
        shown = time();
        text(s, shown, 20, 12, 200, ink(), font(30, 700));
        text(s, date(t, L"dddd, d MMMM yyyy"), 20, 52, 300, ink(.75f), font(13, 500));
        int m = t.wYear * 12 + t.wMonth - 1 + month, yy = m / 12, mm = m % 12 + 1;
        SYSTEMTIME f = {};
        f.wYear = (WORD)yy; f.wMonth = (WORD)mm; f.wDay = 1;
        float y = 84;
        roundRect(s, 12, y, w - 24, 222, 17, plate());
        if (zone(20, y + 6, 200, 28, C_TODAY) && month) roundRect(s, 20, y + 6, 200, 28, 9, plate());
        text(s, date(f, L"MMMM yyyy"), 28, y + 11, 200, ink(), font(13.5f, 700));
        for (int i = 0; i < 2; i++) { const float x = w - 84 + i * 32; if (zone(x, y + 6, 28, 28, C_PREV + i)) roundRect(s, x, y + 6, 28, 28, 9, plate()); glassIcon(s, IC_LEFT + i, x + 6, y + 12, 16, ink()); }
        DWORD first = 0;  // 0 = Monday
        GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK | LOCALE_RETURN_NUMBER, (LPWSTR)&first, 2);
        const float cell = (w - 48) / 7;
        for (int i = 0; i < 7; i++) text(s, wstr(1, L"MTWTFSS"[(first + i) % 7]), 24 + i * cell, y + 40, cell, ink(.5f), font(11, 600, AL_CENTER));
        const int lead = (weekday(yy, mm, 1) + 6 - (int)first + 7) % 7;
        for (int d = 1; d <= days(yy, mm); d++) {
            const int k = lead + d - 1;
            const float x = 24 + (k % 7) * cell, yd = y + 58 + (k / 7) * 26;
            const bool today = !month && d == t.wDay;
            if (today) circle(s, x + cell / 2, yd + 12.5f, 12.5f, 0, { 0x0A84FF, 1 });
            text(s, std::to_wstring(d), x, yd + 4, cell, today ? Col{ 0xFFFFFF, 1 } : ink(.92f), font(12, today ? 700 : 500, AL_CENTER));
        }
        y += 232;
        static const wchar_t* const NAME[] = { L"Timer", L"Stopwatch", L"Focus", L"Alarm" };
        const float q = (w - 24 - 24) / 4;
        for (int i = 0; i < 4; i++) {
            const float x = 12 + i * (q + 8);
            const bool h = zone(x, y, q, 56, C_TOOL, V_TIMER + i), on = toolOn(V_TIMER + i);
            roundRect(s, x, y, q, 56, 15, on ? Col{ 0x0A84FF, h ? .85f : 1 } : plate(h ? 1.7f : 1));
            const Col c = on ? Col{ 0xFFFFFF, 1 } : ink();
            glassIcon(s, IC_TIMER + i, x + q / 2 - 10, y + 9, 20, c);
            text(s, NAME[i], x + 2, y + 34, q - 4, { c.rgb, .85f }, font(10.5f, 500, AL_CENTER));
        }
        y += 68;
        text(s, L"Notifications", 20, y, 200, ink(), font(13.5f, 700));
        if (!g_notes.empty()) text(s, L"Clear", w - 90, y + 1, 70, ink(zone(w - 74, y - 4, 60, 26, C_CLEAR) ? 1 : .65f), font(12, 600, AL_RIGHT));
        y += 26;
        const float end = h - 46;
        s.clip(0, y, w, end - y);
        const float top = y;
        y -= scroll;
        if (g_notes.empty()) text(s, L"Nothing new since Portable Desktop was started.", 20, y + 6, w - 40, ink(.6f), font(12.5f));
        for (int i = 0; i < (int)g_notes.size(); i++) {
            const Toast& n = g_notes[i];
            roundRect(s, 12, y, w - 24, 52, 14, plate(zone(12, y, w - 24, 52, C_NOTE, i) ? 1.9f : 1));
            roundRect(s, 22, y + 11, 30, 30, 9, { n.accent, 1 });
            text(s, n.app.empty() ? L"N" : n.app.substr(0, 1), 22, y + 17, 30, { 0xFFFFFF, 1 }, font(13, 700, AL_CENTER));
            text(s, n.title.empty() ? n.app : n.title, 62, y + 8, w - 90, ink(), font(12.5f, 600));
            text(s, n.body, 62, y + 26, w - 90, ink(.68f), font(11.5f));
            y += 58;
        }
        tall = max(0.f, y + scroll - end);
        (void)top;
        s.unclip();
        fillRect(s, 16, end + 3, w - 32, 1, ink(.13f));
        if (zone(8, end + 7, w - 16, 32, C_ALL)) roundRect(s, 8, end + 7, w - 16, 32, 11, plate());
        text(s, L"All Windows Notifications", 20, end + 14, w - 40, ink(.92f), font(12.5f, 600));
    }
    void act(int id, int arg) override {
        if (id == C_PREV || id == C_NEXT) { month += id == C_PREV ? -1 : 1; redraw(); }
        if (id == C_TODAY) { month = 0; redraw(); }
        if (id == C_CLEAR) { g_notes.clear(); dockUnread(0); scroll = 0; redraw(); }
        if (id == C_TOOL) { close(); toolShow(arg); }
        if (id == C_NOTE && arg < (int)g_notes.size()) { const Toast n = g_notes[arg]; close(); if (!dockShowApp(n.id, n.app)) deskOpen(L"ms-actioncenter:", 0); }
        if (id == C_ALL) { close(); deskOpen(L"ms-actioncenter:", 0); }
    }
    void wheel(int d) override {
        POINT p;
        GetCursorPos(&p);
        RECT r;
        GetWindowRect(wnd, &r);
        if (p.y - r.top < (r.bottom - r.top) * .55f) { month += d > 0 ? -1 : 1; redraw(); return; }
        scroll = max(0.f, min(tall, scroll - d * .5f));
        redraw();
    }
    bool key(WPARAM k) override { if (k != VK_LEFT && k != VK_RIGHT) return false; act(k == VK_LEFT ? C_PREV : C_NEXT, 0); return true; }
    void tick() override { if (time() != shown) redraw(); }
};
static Calendar g_cal;

// ================================================================ tray icons that are not always in view
struct Tray : Pane {
    enum { COLS = 5 };
    std::vector<TrayItem> all;
    POINT at = {};
    int rows = 1;
    void read() {
        for (auto& t : all) t.img.release();
        all.clear();
        for (auto& t : trayItems((int)roundf(18 * S))) if (t.front) t.img.release(); else all.push_back(t);
    }
    int lines() const { return max(1, ((int)all.size() + COLS - 1) / COLS); }
    void open() {
        read();
        rows = lines();
        const float W = 24.f + COLS * 44, H = 52.f + rows * 44;
        show(W, H, at.x - (int)(W / 2 * S), at.y - (int)(H * S), 20, true);
    }
    void paint(Surf& s) override {
        wstr name = all.empty() ? L"No tray icons" : L"Tray Icons";
        for (int i = 0; i < (int)all.size() && i < rows * COLS; i++) {
            const float x = 12 + (i % COLS) * 44.f, y = 12 + (i / COLS) * 44.f;
            if (zone(x, y, 44, 44, 1, all[i].id)) { roundRect(s, x + 2, y + 2, 40, 40, 11, plate(1.5f)); name = all[i].tip; }
            const Surf& p = all[i].img;
            glassPic(s, p, (int)roundf((x + 22) * S - p.w / 2.f), (int)roundf((y + 22) * S - p.h / 2.f), darkInk);
        }
        text(s, name, 14, h - 33, w - 28, ink(.8f), font(12, 500, AL_CENTER));
    }
    // The program takes the focus to show its menu. The icons stay until that is over, as in Windows.
    ULONGLONG asked = 0;
    DWORD who = 0;                     // the program that has the focus now
    bool down = false, chosen = false;
    static bool pressed() { bool b = false; for (int k : { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON }) if (GetAsyncKeyState(k) & 0x8001) b = true; return b; }  // also between two looks
    static bool usual(HWND h) { return IsWindowVisible(h) && !IsIconic(h) && (GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; }  // a window, not a menu
    void ask(int id, int button) { asked = GetTickCount64(); who = 0; down = chosen = false; pressed(); trayClick(id, button); }
    void act(int, int id) override { ask(id, TR_LEFT); }  // a second click may follow
    void context(int, int id) override { ask(id, TR_RIGHT); }
    bool stays() override { return GetTickCount64() - asked < 3000; }
    void watch() override {
        HWND f = GetForegroundWindow();
        if (f == wnd) return;
        DWORD pid = 0, q = 0;
        const DWORD tid = f ? GetWindowThreadProcessId(f, &pid) : 0;
        if (f && (pid == GetCurrentProcessId() || usual(f))) { close(); return; }
        if (f && (!who || GetTickCount64() - asked < 700)) who = pid;
        else if (f && pid != who) { close(); return; }
        const bool press = pressed();
        if (press && !down) {
            POINT p;
            RECT r;
            GetCursorPos(&p); GetWindowRect(wnd, &r);
            HWND o = GetAncestor(WindowFromPoint(p), GA_ROOT);
            GetWindowThreadProcessId(o, &q);
            if (who && q == who && !usual(o)) chosen = true; else if (!PtInRect(&r, p)) { close(); return; }
        }
        down = press;
        GUITHREADINFO g = { sizeof g };
        if (chosen && !press && !(tid && GetGUIThreadInfo(tid, &g) && (g.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE)))) close();
    }
};
static Tray g_trayPane;
void panelTray() {
    if (!g_trayPane.wnd) return;
    g_trayPane.read();
    if (g_trayPane.lines() != g_trayPane.rows && GetForegroundWindow() == g_trayPane.wnd) g_trayPane.open(); else g_trayPane.redraw();
}

static void tellUnread() { int k = 0; for (auto& n : g_notes) k += n.fresh; dockUnread(k); }
void panelNote(const Toast& t) {
    g_notes.insert(g_notes.begin(), t);
    for (auto* s : { &g_notes[0].title, &g_notes[0].body }) for (auto& c : *s) if (c < 32) c = ' ';
    if (g_notes.size() > 20) g_notes.pop_back();
    g_notes[0].fresh = !g_cal.wnd;
    if (g_cal.wnd) g_cal.redraw();
    tellUnread();
}
void panelSeen(const Toast& t) {
    for (auto& n : g_notes) if (n.app == t.app && !CompareFileTime(&n.time, &t.time)) n.fresh = false;
    tellUnread();
}
void panelSeen(const wstr& aumid, const wstr& exe, const wstr& name) {
    auto same = [](const wstr& a, const wstr& b) { return !a.empty() && !_wcsicmp(a.c_str(), b.c_str()); };
    bool any = false;
    for (auto& n : g_notes) if (n.fresh && (same(n.id, aumid) || same(n.id, exe) || same(n.app, name) || same(n.app, deskName(exe)))) { n.fresh = false; any = true; }
    if (any) tellUnread();
}

// ================================================================ Start
struct Prog { wstr name, id, low; int key = 0, asked = 0, cat = 0; unsigned used = 0; Surf icon, mini; };  // id = its name in the list of installed apps
static std::vector<Prog> g_progs;
static int g_progKey = 1;
static const GUID ID_ShellItem = { 0x43826d1e, 0xe718, 0x42ee, { 0xbc, 0x55, 0xa1, 0xe2, 0x61, 0xc3, 0x7b, 0xfe } }, ID_EnumItems = { 0x70629033, 0xe363, 0x4a28, { 0xa5, 0x67, 0x0d, 0xb7, 0x80, 0x06, 0xe6, 0xd7 } }, BH_Enum = { 0x94f60519, 0x2850, 0x4924, { 0xaa, 0x5a, 0xd1, 0x5e, 0x84, 0x86, 0x80, 0x39 } };

static wstr lower(wstr s) { if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }
static void readUsed(std::vector<Prog>& v) {  // Windows counts itself how often things are started from its own Start menu and taskbar
    auto open = SYS("advapi32.dll", RegOpenKeyExW); auto next = SYS("advapi32.dll", RegEnumValueW);
    for (const wchar_t* list : { L"{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}", L"{F4E57C4B-2036-45F0-A9AB-443BCFE33D9F}" }) {
        HKEY k = 0;
        if (!open || !next || open(HKEY_CURRENT_USER, (wstr(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\UserAssist\\") + list + L"\\Count").c_str(), 0, KEY_READ, &k)) continue;
        for (DWORD i = 0;; i++) {
            wchar_t n[1024];
            DWORD c = 1024, z = 72, type = 0;
            BYTE d[72] = {};
            const LONG e = next(k, i, n, &c, 0, &type, d, &z);
            if (e == ERROR_MORE_DATA) continue;
            if (e) break;
            for (DWORD j = 0; j < c; j++) { const wchar_t q = n[j]; if ((q >= 'a' && q <= 'z')) n[j] = 'a' + (q - 'a' + 13) % 26; else if (q >= 'A' && q <= 'Z') n[j] = 'A' + (q - 'A' + 13) % 26; }
            const unsigned runs = *(DWORD*)(d + 4);
            if (z < 8 || !runs) continue;
            const wstr low = lower(wstr(n, c)), file = low.substr(low.rfind(L'\\') + 1);
            for (auto& p : v) if (lower(p.id) == low || (file.size() > 4 && file == p.low + L".lnk")) p.used += runs;
        }
        SYS("advapi32.dll", RegCloseKey)(k);
    }
}
static int guessCat(const wstr& name, const wstr& id);
static DWORD WINAPI appsThread(void*) {
    SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
    auto* out = new std::vector<Prog>;
    IShellItem *f = 0, *i = 0;
    IEnumShellItems* e = 0;
    auto parse = SYS("shell32.dll", SHCreateItemFromParsingName);
    if (parse && SUCCEEDED(parse(L"shell:AppsFolder", 0, ID_ShellItem, (void**)&f)) && f && SUCCEEDED(f->BindToHandler(0, BH_Enum, ID_EnumItems, (void**)&e)) && e) {
        while (e->Next(1, &i, 0) == S_OK && i) {
            auto get = [&](SIGDN k) { LPWSTR n = 0; wstr r; if (SUCCEEDED(i->GetDisplayName(k, &n)) && n) { r = n; SYS("ole32.dll", CoTaskMemFree)(n); } return r; };
            Prog p;
            p.name = get(SIGDN_NORMALDISPLAY); p.id = get(SIGDN_PARENTRELATIVEPARSING); p.low = lower(p.name); p.cat = guessCat(p.name, p.id);
            if (!p.name.empty() && !p.id.empty()) out->push_back(p);
            drop(i);
        }
    }
    drop(e); drop(f);
    readUsed(*out);
    std::sort(out->begin(), out->end(), [](const Prog& a, const Prog& b) { return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE, a.name.c_str(), -1, b.name.c_str(), -1, 0, 0, 0) == CSTR_LESS_THAN; });
    SYS("ole32.dll", CoUninitialize)();
    answer(WM_P_APPS, out);
    return 0;
}

// How the user arranged Start: pinned apps and folders on Home, hidden apps, apps moved to another category.
struct Entry { wstr name; std::vector<wstr> ids; bool folder; };  // not a folder: one id
static std::vector<Entry> g_home;
static std::vector<wstr> g_hidden;
static std::vector<std::pair<wstr, int>> g_moved;  // id, category
static bool g_ownHome;        // the user changed Home; until then it holds what is used most
static int g_view;
static wstr g_startFile;
enum { K_GAMES, K_SOCIAL, K_WEB, K_MEDIA, K_CREATE, K_WORK, K_CODE, K_TOOLS, K_OTHER, K_COUNT };
static const wchar_t* const CATS[] = { L"Games", L"Social", L"Internet", L"Entertainment", L"Creativity", L"Productivity", L"Developer", L"Tools", L"Other" };

static int guessCat(const wstr& name, const wstr& id) {  // Windows knows no categories, so the name has to tell
    static const wchar_t* const WORDS[] = {
        L"steam|epic games|game|xbox|roblox|minecraft|valorant|riot client|league of|genshin|honkai|hoyo|rockstar|ubisoft|ea app|battle.net|gog galaxy|grand theft|gta|counter-strike|dota|solitaire|fivem|playnite|emulator|bluestacks|ldplayer",
        L"whatsapp|telegram|discord|messenger|instagram|facebook|signal|line|wechat|slack|teams|zoom|skype|tiktok|twitter|threads|phone link|x",
        L"chrome|edge|firefox|opera|brave|vivaldi|browser|internet|google|outlook|mail|torrent|onedrive|drive|dropbox|vpn|warp|chatgpt|claude|copilot|gemini",
        L"spotify|music|youtube|netflix|vlc|video|media player|film|movies|itunes|disney|prime|podcast|radio|twitch|sound recorder|kodi|mpc|potplayer|camera|foobar|soundcloud",
        L"photoshop|illustrator|premiere|after effects|lightroom|adobe|canva|figma|blender|gimp|inkscape|krita|paint|davinci|resolve|capcut|clipchamp|obs|audacity|fl studio|photos|snipping|lunacy|autocad|sketchup|coreldraw|3d",
        L"word|excel|powerpoint|onenote|access|publisher|office|notion|obsidian|calendar|to do|sticky notes|acrobat|pdf|libreoffice|wps|evernote|trello|notepad|calculator|clock|docs|sheets|slides",
        L"visual studio|code|git|github|python|idle|node|java|android studio|docker|postman|powershell|terminal|command prompt|developer|sql|mysql|xampp|intellij|pycharm|webstorm|cursor|unity|unreal|godot|native tools|cmake|wsl|ubuntu|debuggable|arduino|sdk",
        L"settings|control panel|task manager|file explorer|security|defender|store|nvidia|amd|intel|realtek|driver|cleanup|defrag|registry|device|system|remote desktop|quick assist|magnifier|narrator|keyboard|tips|get help|feedback|winrar|7-zip|zip|ccleaner|afterburner|cpu-z|gpu-z|hwinfo|crystaldisk|rufus|monitor|services|event viewer|odbc|iscsi|recovery|character map|steps recorder|run|administrative|tools|weather|maps|uninstall|backup|voice|logitech|razer|armoury|asus|msi|gigabyte|corsair|printer|scan" };
    const wstr low = lower(id);
    if (low.compare(0, 8, L"steam://") == 0 || low.find(L"com.epicgames.launcher://") == 0) return K_GAMES;
    if (low.compare(0, 4, L"http") == 0) return K_WEB;
    const wstr n = L" " + lower(name) + L" ";
    auto letter = [](wchar_t c) { return IsCharAlphaNumericW(c) != 0; };
    int best = K_OTHER; size_t len = 0;
    for (int k = 0; k < K_OTHER; k++) for (const wchar_t* w = WORDS[k]; *w;) {  // the longest word that fits decides
        const wchar_t* e = wcschr(w, L'|');
        const wstr one = e ? wstr(w, e) : wstr(w);
        for (size_t p = n.find(one); p != wstr::npos; p = n.find(one, p + 1))
            if (!letter(n[p - 1]) && !letter(n[p + one.size()]) && one.size() > len) { best = k; len = one.size(); }
        w = e ? e + 1 : w + one.size();
    }
    return best;
}
static int catOf(const Prog& p) { for (auto& m : g_moved) if (m.first == p.id) return m.second; return p.cat; }
static bool isHidden(const wstr& id) { return std::find(g_hidden.begin(), g_hidden.end(), id) != g_hidden.end(); }
static int progOf(const wstr& id) { for (int i = 0; i < (int)g_progs.size(); i++) if (g_progs[i].id == id) return i; return -1; }

void panelInit(const wstr& dir) {
    g_startFile = dir + L"\\start.ini";
    const std::string all = readFile(g_startFile);
    for (size_t a = 0; a < all.size();) {
        size_t b = all.find('\n', a);
        if (b == std::string::npos) b = all.size();
        std::string line = all.substr(a, b - a);
        a = b + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t e = line.find('=');
        if (e == std::string::npos) continue;
        const std::string k = line.substr(0, e);
        const wstr v = utf16(line.c_str() + e + 1);
        if (k == "view") g_view = max(0, min(2, (int)wcstol(v.c_str(), 0, 10)));
        if (k == "own") g_ownHome = v == L"1";
        if (v.empty()) continue;
        if (k == "app") g_home.push_back({ L"", { v }, false });
        if (k == "folder") g_home.push_back({ v, {}, true });
        if (k == "in" && !g_home.empty() && g_home.back().folder) g_home.back().ids.push_back(v);
        if (k == "hidden") g_hidden.push_back(v);
        const size_t bar = v.find(L'|');
        if (k == "category" && bar != wstr::npos) for (int c = 0; c < K_COUNT; c++) if (v.compare(0, bar, CATS[c]) == 0) g_moved.push_back({ v.substr(bar + 1), c });
    }
}
static void saveStart() {
    std::string o = "view=" + std::to_string(g_view) + "\n";
    if (g_ownHome) {
        o += "own=1\n";
        for (auto& e : g_home) { if (e.folder) o += "folder=" + utf8(e.name) + "\n"; for (auto& id : e.ids) o += (e.folder ? "in=" : "app=") + utf8(id) + "\n"; }
    }
    for (auto& h : g_hidden) o += "hidden=" + utf8(h) + "\n";
    for (auto& m : g_moved) o += "category=" + utf8(CATS[m.second]) + "|" + utf8(m.first) + "\n";
    if (!g_startFile.empty()) writeFile(g_startFile, o);
}
static void firstHome() {  // nothing arranged yet: what is used most
    if (g_ownHome) return;
    std::vector<int> v;
    for (int i = 0; i < (int)g_progs.size(); i++) if (g_progs[i].used && !isHidden(g_progs[i].id)) v.push_back(i);
    std::stable_sort(v.begin(), v.end(), [](int a, int b) { return g_progs[a].used > g_progs[b].used; });
    if (v.size() > 18) v.resize(18);
    g_home.clear();
    for (int i : v) g_home.push_back({ L"", { g_progs[i].id }, false });
    if (v.size() >= 6) return;
    g_home.clear();                // Windows does not count here (a privacy setting): a folder for every category
    for (int k = 0; k < K_COUNT; k++) {
        Entry e = { CATS[k], {}, true };
        for (auto& p : g_progs) if (catOf(p) == k && !isHidden(p.id)) e.ids.push_back(p.id);
        if (e.ids.size() == 1) { e.name.clear(); e.folder = false; }
        if (!e.ids.empty()) g_home.push_back(e);
    }
}
static Surf shrink(const Surf& a, int n) {  // a small copy, every pixel the average of those it covers
    Surf o;
    if (!a.p || n < 1) return o;
    o.alloc(0, 0, n, n);
    if (o.p) for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        const int x0 = x * a.w / n, x1 = max(x0 + 1, (x + 1) * a.w / n), y0 = y * a.h / n, y1 = max(y0 + 1, (y + 1) * a.h / n);
        unsigned c[4] = {}, k = (x1 - x0) * (y1 - y0);
        for (int v = y0; v < y1; v++) for (int u = x0; u < x1; u++) { const uint32_t q = a.p[(size_t)v * a.w + u]; for (int i = 0; i < 4; i++) c[i] += q >> (i * 8) & 255; }
        o.p[(size_t)y * n + x] = c[0] / k | c[1] / k << 8 | c[2] / k << 16 | c[3] / k << 24;
    }
    return o;
}

struct Start : Pane {
    enum { S_APP = 1, S_TOP, S_FILES, S_SET, S_POWER, S_FIND, S_TAB, S_BOX, S_CAT, S_BACK, S_NAME, S_HIDDEN };
    enum { V_HOME, V_ALL, V_CATS };
    enum { I_NONE, I_FOLDER, I_CAT, I_HIDDEN };    // a page of its own, over the view
    enum { COLS = 6 };
    struct Cell { int prog, entry; };              // prog -1 = a folder; entry = its place on Home or in the folder, -1 elsewhere
    wstr find, name;
    std::vector<Cell> cells;
    std::vector<int> top, box[K_COUNT];            // positions in g_progs
    int inside = I_NONE, who = 0;                  // who = entry on Home or category
    bool naming = false, fresh = false;            // fresh = the first letter replaces the old name
    int sel = -1;
    float scroll = 0, tall = 0, gridTop = 0;
    bool drag_ = false;                            // an app is being dragged
    Cell what = {}; float dx = 0, dy = 0;
    int join = -1, gap = -1, onCat = -1;           // where it would go: into this cell, before this cell, to this category
    bool onHome = false, onBack = false;
    POINT at = {};
    bool caret = true;
    static constexpr float CW = 90, CH = 88, LIST = 106, BOX = 172, BOXH = 206;

    void open() {
        find.clear(); inside = I_NONE; naming = drag_ = false;
        build();
        const float H = 620;
        show(COLS * CW + 32, H, at.x - (int)((COLS * CW + 32) / 2 * S), at.y - (int)(H * S), 28, true);
        thread(appsThread);  // something may have been installed since
    }
    void closed() override { if (naming) endName(); drag_ = false; }
    void build() {
        cells.clear(); top.clear();
        for (auto& b : box) b.clear();
        const wstr f = lower(find);
        const int n = (int)g_progs.size();
        if (inside == I_FOLDER && (who >= (int)g_home.size() || !g_home[who].folder)) inside = I_NONE;
        if (!f.empty()) {
            for (int late = 0; late < 2; late++) for (int pass = 0; pass < 3; pass++) for (int i = 0; i < n; i++) {  // begins with it, a word begins with it, has it anywhere; hidden ones last
                const size_t p = g_progs[i].low.find(f), q = g_progs[i].low.find(L" " + f);
                if (p != wstr::npos && pass == (p == 0 ? 0 : q != wstr::npos ? 1 : 2) && late == (int)isHidden(g_progs[i].id)) cells.push_back({ i, -1 });
            }
        } else if (inside == I_FOLDER) {
            for (int k = 0; k < (int)g_home[who].ids.size(); k++) { const int i = progOf(g_home[who].ids[k]); if (i >= 0) cells.push_back({ i, k }); }
        } else if (inside == I_HIDDEN) {
            for (int i = 0; i < n; i++) if (isHidden(g_progs[i].id)) cells.push_back({ i, -1 });
        } else if (inside == I_CAT) {
            for (int i = 0; i < n; i++) if (catOf(g_progs[i]) == who && !isHidden(g_progs[i].id)) cells.push_back({ i, -1 });
        } else if (g_view == V_HOME) {
            for (int k = 0; k < (int)g_home.size(); k++) { const int i = g_home[k].folder ? -1 : progOf(g_home[k].ids[0]); if (i >= 0 || g_home[k].folder) cells.push_back({ i, k }); }
        } else {
            for (int i = 0; i < n; i++) if (!isHidden(g_progs[i].id)) {
                if (g_view == V_ALL) cells.push_back({ i, -1 });
                if (g_view == V_ALL && g_progs[i].used) top.push_back(i);
                if (g_view == V_CATS) box[catOf(g_progs[i])].push_back(i);
            }
            auto more = [](int a, int b) { return g_progs[a].used > g_progs[b].used; };
            std::stable_sort(top.begin(), top.end(), more);
            for (auto& b : box) std::stable_sort(b.begin(), b.end(), more);
            if (top.size() > COLS) top.resize(COLS);
        }
        sel = f.empty() || cells.empty() ? -1 : 0;
        scroll = 0;
    }
    void again() { const float at = scroll; build(); scroll = at; redraw(); }  // same place after a change
    void icon(Prog& p) { const int n = (int)roundf(40 * S); if (p.asked != n) { p.asked = n; p.icon.release(); p.mini.release(); deskAskIcon(g_msg, p.key, L"shell:AppsFolder\\" + p.id, n); } }
    void minis(Surf& s, const std::vector<int>& v, size_t from, float x, float y, float size) {  // four small icons in a plate
        roundRect(s, x, y, size, size, size * .28f, ink(.17f), ink(.1f));
        for (size_t k = 0; k < 4 && from + k < v.size(); k++) {
            Prog& p = g_progs[v[from + k]];
            icon(p);
            const float g = (size - 32) / 3;
            if (p.icon.p && !p.mini.p) p.mini = shrink(p.icon, (int)roundf(16 * S));
            if (p.mini.p && glassLost(p.mini, darkInk)) roundRect(s, x + g + (k % 2) * (16 + g) - 1.5f, y + g + (k / 2) * (16 + g) - 1.5f, 19, 19, 5, glassUnder(darkInk));
            if (p.mini.p) blit(s, p.mini, (int)roundf((x + g + (k % 2) * (16 + g)) * S), (int)roundf((y + g + (k / 2) * (16 + g)) * S), 1);
        }
    }
    void face(Surf& s, int i, float x, float y) {  // 40 x 40
        Prog& p = g_progs[i];
        icon(p);
        if (p.icon.p) { if (glassLost(p.icon, darkInk)) roundRect(s, x - 3, y - 3, 46, 46, 13, glassUnder(darkInk)); blit(s, p.icon, (int)roundf(x * S), (int)roundf(y * S), 1); }
        else roundRect(s, x, y, 40, 40, 11, plate());
    }
    std::vector<int> content(int entry) const { std::vector<int> v; for (auto& id : g_home[entry].ids) { const int i = progOf(id); if (i >= 0) v.push_back(i); } return v; }
    void cell(Surf& s, const Cell& c, float x, float y, int id, int arg, bool lit) {
        if ((y + CH) * S < s.cy0 || y * S > s.cy1) return;
        if (zone(x, y, CW, CH, id, arg, SL_CARRY) || lit) roundRect(s, x + 3, y + 1, CW - 6, CH - 2, 14, plate(lit ? 2 : 1.3f));
        if (drag_ && id == S_APP && arg == held.arg && held.id == S_APP) return;  // it hangs on the mouse
        if (c.prog < 0) minis(s, content(c.entry), 0, x + (CW - 46) / 2, y + 6, 46);
        else face(s, c.prog, x + (CW - 40) / 2, y + 9);
        TextOpt o = font(11.5f, 500, AL_CENTER);
        o.maxLines = 2;
        text(s, c.prog < 0 ? g_home[c.entry].name : g_progs[c.prog].name, x + 6, y + 53, CW - 12, ink(.95f), o);
    }
    void tabs(Surf& s) {
        const float y = 64;
        if (!find.empty()) { text(s, L"Results", 24, y + 7, 300, ink(.8f), font(14, 700)); return; }
        if (inside != I_NONE) {
            if (zone(14, y, 32, 32, S_BACK) || onBack) roundRect(s, 14, y, 32, 32, 11, onBack ? Col{ 0x0A84FF, .9f } : plate(1.4f));
            glassIcon(s, IC_LEFT, 21, y + 7, 18, ink());
            const wstr t = naming ? name : inside == I_FOLDER ? g_home[who].name : inside == I_CAT ? CATS[who] : L"Hidden Apps";
            const float tw = t.empty() ? 0 : textSize(t, 400, font(16, 700)).cx / S;
            if (naming) roundRect(s, 50, y, max(120.f, tw + 22), 32, 10, ink(.14f), ink(.3f));
            else if (inside == I_FOLDER && zone(50, y, tw + 22, 32, S_NAME)) roundRect(s, 50, y, tw + 22, 32, 10, plate());
            if (naming && fresh && tw > 0) roundRect(s, 58, y + 5, tw + 6, 22, 4, { 0x0A84FF, .7f });
            text(s, t, 61, y + 5, 410, ink(), font(16, 700));
            if (naming && caret && !fresh) fillRect(s, 62 + tw, y + 7, 1.5f, 18, ink(.9f));
            return;
        }
        static const wchar_t* const NAME[] = { L"Home", L"All Apps", L"Categories" };
        const float W = 112;
        roundRect(s, 16, y, W * 3 + 6, 32, 16, ink(.1f));
        for (int i = 0; i < 3; i++) {
            const float x = 19 + i * W;
            const bool h = zone(x, y, W, 32, S_TAB, i), lit = onHome && i == V_HOME;
            if (lit) roundRect(s, x, y + 3, W, 26, 13, { 0x0A84FF, .95f });
            else if (i == g_view) roundRect(s, x, y + 3, W, 26, 13, darkInk ? Col{ 0xFFFFFF, .75f } : Col{ 0xFFFFFF, .26f });
            text(s, NAME[i], x, y + 8, W, lit ? Col{ 0xFFFFFF, 1 } : ink(i == g_view || h ? 1 : .7f), font(12.5f, i == g_view ? 700 : 500, AL_CENTER));
        }
    }
    void boxes(Surf& s, float& y) {
        int n = 0;
        for (int k = 0; k < K_COUNT; k++) {
            auto& b = box[k];
            if (b.empty()) continue;
            const float x = 16 + (n % 3) * (BOX + 12), t = y + (n / 3) * BOXH;
            n++;
            if ((t + BOXH) * S < s.cy0 || t * S > s.cy1) continue;
            const bool h = zone(x, t, BOX, BOXH - 8, S_CAT, k);
            roundRect(s, x, t, BOX, BOX, 32, onCat == k ? Col{ 0x0A84FF, .45f } : plate(h ? 1.5f : 1.1f), ink(.1f));
            text(s, CATS[k], x, t + BOX + 5, BOX, ink(.95f), font(12.5f, 600, AL_CENTER));
            const size_t direct = b.size() > 4 ? 3 : b.size();
            for (size_t j = 0; j < direct + (b.size() > 4); j++) {
                const float cx = x + 10 + (j % 2) * 76, cy = t + 9 + (j / 2) * 78;
                if (j == direct) {
                    minis(s, b, 3, cx + 16, cy + 6, 44);
                    text(s, L"+" + std::to_wstring(b.size() - 3), cx, cy + 55, 76, ink(.8f), font(10.5f, 600, AL_CENTER));
                    continue;
                }
                if (zone(cx, cy, 76, 76, S_BOX, k * 1000 + (int)j, SL_CARRY)) roundRect(s, cx + 1, cy, 74, 76, 16, plate(1.4f));
                if (drag_ && held.id == S_BOX && held.arg == k * 1000 + (int)j) continue;
                face(s, b[j], cx + 18, cy + 8);
                text(s, g_progs[b[j]].name, cx + 4, cy + 55, 68, ink(.9f), font(10.5f, 500, AL_CENTER));
            }
        }
        y += (n + 2) / 3 * BOXH;
    }
    void paint(Surf& s) override {
        roundRect(s, 16, 16, w - 32, 38, 19, ink(.12f), ink(.12f));
        glassIcon(s, IC_SEARCH, 29, 26, 18, ink(.7f));
        const float tw = find.empty() ? 0 : textSize(find, w - 110, font(14, 500)).cx / S;
        text(s, find.empty() ? L"Type to search" : find, 56, 25, w - 90, ink(find.empty() ? .5f : 1), font(14, 500));
        if (caret && !find.empty()) fillRect(s, 57 + tw, 27, 1.5f, 17, ink(.9f));
        tabs(s);
        const float end = h - 60;
        s.clip(0, LIST, w, end - LIST);
        float y = LIST - scroll;
        const bool cats = find.empty() && inside == I_NONE && g_view == V_CATS;
        if (!top.empty()) {
            text(s, L"Most Used", 24, y + 4, 200, ink(.65f), font(12, 600));
            y += 24;
            for (int i = 0; i < (int)top.size(); i++) cell(s, { top[i], -1 }, 16 + i * CW, y, S_TOP, i, false);
            y += CH + 6;
            text(s, L"All Apps", 24, y + 4, 200, ink(.65f), font(12, 600));
            y += 24;
        }
        gridTop = y + scroll - LIST;
        if (cats) boxes(s, y);
        for (int i = 0; i < (int)cells.size(); i++) {
            const float x = 16 + (i % COLS) * CW, cy = y + (i / COLS) * CH;
            cell(s, cells[i], x, cy, S_APP, i, i == sel || (drag_ && i == join));
            if (drag_ && i == gap) roundRect(s, x - 1.5f, cy + 8, 3, CH - 20, 1.5f, { 0x0A84FF, 1 });
        }
        if (drag_ && gap == (int)cells.size() && gap) { const float x = 16 + ((gap - 1) % COLS + 1) * CW; roundRect(s, x - 1.5f, y + ((gap - 1) / COLS) * CH + 8, 3, CH - 20, 1.5f, { 0x0A84FF, 1 }); }
        y += ((cells.size() + COLS - 1) / COLS) * CH;
        TextOpt note = font(13);
        note.maxLines = 4;
        if (g_progs.empty()) text(s, L"One moment...", 24, y + 8, 300, ink(.6f), note);
        else if (cells.empty() && !cats) { text(s, !find.empty() ? L"No app with that name." : inside == I_HIDDEN ? L"No hidden apps." : inside == I_FOLDER ? L"This folder is empty." : L"Nothing here yet. Right-click an app under All Apps and choose Add to Home.", 24, y + 8, w - 48, ink(.6f), note); y += 50; }
        if (find.empty() && inside == I_NONE && g_view == V_ALL && !g_hidden.empty()) {
            const wstr t = L"Hidden Apps (" + std::to_wstring(g_hidden.size()) + L")";
            if (zone(16, y + 6, w - 32, 36, S_HIDDEN)) roundRect(s, 16, y + 6, w - 32, 36, 12, plate());
            glassIcon(s, IC_HIDE, 28, y + 15, 18, ink(.8f));
            text(s, t, 56, y + 15, 300, ink(.9f), font(12.5f, 600));
            y += 46;
        }
        tall = max(0.f, y + scroll - end + 8);
        if (tall > 0) { const float all = end - LIST, bar = max(30.f, all * all / (all + tall)); roundRect(s, w - 9, LIST + (all - bar) * scroll / tall, 4, bar, 2, ink(.28f)); }
        s.unclip();
        fillRect(s, 16, end, w - 32, 1, ink(.13f));
        const float by = end + 11;
        if (!find.empty()) {
            const bool hh = zone(16, by, 330, 38, S_FIND);
            roundRect(s, 16, by, 330, 38, 13, plate(hh ? 1.7f : 1));
            glassIcon(s, IC_SEARCH, 28, by + 11, 16, ink(.8f));
            text(s, L"Search files for \"" + find + L"\"", 52, by + 11, 282, ink(), font(12.5f, 500));
        } else {
            const wstr n = user();
            circle(s, 36, by + 19, 16, 0, { 0x0A84FF, 1 });
            text(s, n.substr(0, 1), 20, by + 10, 32, { 0xFFFFFF, 1 }, font(14, 700, AL_CENTER));
            text(s, n, 62, by + 10, 260, ink(), font(13, 600));
        }
        static const int ICON[] = { IC_FOLDER, IC_GEAR, IC_POWER };
        for (int i = 0; i < 3; i++) {
            const float x = w - 16 - 42 * (3 - i);
            if (zone(x, by, 40, 38, S_FILES + i)) roundRect(s, x, by, 40, 38, 13, plate(1.6f));
            glassIcon(s, ICON[i], x + 10, by + 9, 20, ink());
        }
        if (drag_) { if (what.prog < 0) minis(s, content(what.entry), 0, dx - 23, dy - 23, 46); else face(s, what.prog, dx - 20, dy - 20); }
    }
    static const wstr& user() {
        static wstr n;
        if (n.empty()) { wchar_t b[256] = L""; DWORD c = 256; auto get = SYS("advapi32.dll", GetUserNameW); n = get && get(b, &c) && *b ? b : L"User"; }
        return n;
    }
    // ---------------- arranging
    void changed() { g_ownHome = true; saveStart(); }
    static bool onHomePage(const wstr& id) { for (auto& e : g_home) if (!e.folder && e.ids[0] == id) return true; return false; }
    static void takeOut(const wstr& id, bool loose, bool folders) {  // from Home itself, from its folders
        for (size_t i = g_home.size(); i--;) {
            auto& e = g_home[i];
            if (e.folder ? !folders : !loose) continue;
            e.ids.erase(std::remove(e.ids.begin(), e.ids.end(), id), e.ids.end());
            if (e.ids.empty()) g_home.erase(g_home.begin() + i);
        }
    }
    static wstr suggest(const wstr& id) { const int i = progOf(id), k = i < 0 ? K_OTHER : catOf(g_progs[i]); return k == K_OTHER ? L"Folder" : CATS[k]; }
    void goIn(int page, int which, bool rename = false) {
        inside = page; who = which; naming = false; find.clear();
        build();
        if (rename) { naming = fresh = true; name = g_home[who].name; }
        redraw();
    }
    void endName() {
        naming = false;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        if (inside == I_FOLDER && who < (int)g_home.size() && g_home[who].folder && !name.empty() && name != g_home[who].name) { g_home[who].name = name; changed(); }
    }
    void back() { if (naming) endName(); inside = I_NONE; build(); redraw(); }
    void toFolder(const wstr& id, int entry) {  // entry -1 = a new one
        wstr mark = entry >= 0 ? g_home[entry].name : L"";
        if (entry >= 0 && std::find(g_home[entry].ids.begin(), g_home[entry].ids.end(), id) != g_home[entry].ids.end()) return;
        if (entry >= 0) g_home[entry].ids.push_back(L"\x1");  // keeps it alive while the app leaves its old place
        takeOut(id, true, true);
        if (entry < 0) { g_home.push_back({ suggest(id), { id }, true }); entry = (int)g_home.size() - 1; changed(); g_view = V_HOME; goIn(I_FOLDER, entry, true); return; }
        for (auto& e : g_home) if (!e.ids.empty() && e.ids.back() == L"\x1") e.ids.back() = id;
        changed(); again();
    }
    void carry(float x, float y, int how) override {
        if (how == 0 && !drag_) {
            if (held.id == S_APP && held.arg < (int)cells.size()) what = cells[held.arg];
            else if (held.id == S_TOP && held.arg < (int)top.size()) what = { top[held.arg], -1 };
            else if (held.id == S_BOX && held.arg / 1000 < K_COUNT && held.arg % 1000 < (int)box[held.arg / 1000].size()) what = { box[held.arg / 1000][held.arg % 1000], -1 };
            else return;
            if (naming) endName();
            drag_ = true;
        }
        if (!drag_) return;
        dx = x; dy = y;
        join = gap = onCat = -1; onHome = onBack = false;
        const bool list = y >= LIST && y < h - 60, plain = find.empty() && inside == I_NONE, home = plain && g_view == V_HOME, folder = find.empty() && inside == I_FOLDER;
        if (y >= 58 && y < 100) { if (inside != I_NONE && find.empty()) onBack = folder && x < 60; else if (plain && x >= 19 && x < 131) onHome = !home && what.prog >= 0; }
        else if (list && (home || folder)) {
            const float gx = (x - 16) / CW, gy = (y - LIST + scroll - gridTop) / CH;
            const int n = (int)cells.size(), col = max(0, min((int)COLS - 1, (int)floorf(gx))), i = max(0, (int)floorf(gy)) * COLS + col;
            const float f = gx - col;
            if (i >= n) gap = n;
            else if (home && what.prog >= 0 && cells[i].entry != what.entry && f > .24f && f < .76f) join = i;
            else gap = i + (f > .5f);
        } else if (list && plain && g_view == V_CATS) {
            int n = 0;
            for (int k = 0; k < K_COUNT; k++) if (!box[k].empty()) { const float bx = 16 + (n % 3) * (BOX + 12), t = LIST - scroll + (n / 3) * BOXH; n++; if (x >= bx && x < bx + BOX && y >= t && y < t + BOX) onCat = k; }
        }
        if (how) { drag_ = false; if (how == 1) drop(); join = gap = onCat = -1; onHome = onBack = false; if (wnd) redraw(); return; }
        redraw();
    }
    void drop() {
        const wstr id = what.prog >= 0 && what.prog < (int)g_progs.size() ? g_progs[what.prog].id : L"";
        if (onHome && !onHomePage(id)) { g_home.push_back({ L"", { id }, false }); changed(); }
        if (onCat >= 0) toCategory(id, onCat);
        if (onBack) { takeOut(id, false, true); if (!onHomePage(id)) g_home.push_back({ L"", { id }, false }); changed(); inside = I_NONE; again(); }
        if (join >= 0) {
            const int e = cells[join].entry;
            if (g_home[e].folder) toFolder(id, e);
            else {
                g_home[e] = { suggest(g_home[e].ids[0]), { g_home[e].ids[0], id }, true };
                int at = e;
                for (int i = (int)g_home.size(); i--;) if (!g_home[i].folder && g_home[i].ids[0] == id) { g_home.erase(g_home.begin() + i); if (i < at) at--; }
                changed();
                goIn(I_FOLDER, at, true);
            }
        }
        if (gap >= 0) {  // another place in the row
            auto move = [&](auto& v) {
                int from = what.entry, to = gap < (int)cells.size() ? cells[gap].entry : (int)v.size();
                if (from < 0 || from >= (int)v.size() || to == from || to == from + 1) return;
                auto one = v[from];
                v.erase(v.begin() + from);
                v.insert(v.begin() + (to > from ? to - 1 : to), one);
                changed();
            };
            if (inside == I_FOLDER) move(g_home[who].ids); else move(g_home);
            again();
        }
    }
    void toCategory(const wstr& id, int k) {
        const int i = progOf(id);
        g_moved.erase(std::remove_if(g_moved.begin(), g_moved.end(), [&](const std::pair<wstr, int>& m) { return m.first == id; }), g_moved.end());
        if (i >= 0 && g_progs[i].cat != k) g_moved.push_back({ id, k });
        saveStart(); again();
    }

    void run(int i, const wchar_t* verb = 0) { const wstr f = L"shell:AppsFolder\\" + g_progs[i].id; close(); deskOpen(f, verb); }
    bool menuGone() { if (!wnd) return true; if (GetForegroundWindow() == wnd) return false; close(); return true; }  // the user went elsewhere meanwhile
    void go(const Cell& c) { if (c.prog < 0) goIn(I_FOLDER, c.entry); else run(c.prog); }
    void act(int id, int arg) override {
        if (naming && id != S_NAME) endName();
        if (id == S_APP && arg < (int)cells.size()) { go(cells[arg]); return; }
        if (id == S_TOP && arg < (int)top.size()) run(top[arg]);
        if (id == S_BOX && arg % 1000 < (int)box[arg / 1000].size()) run(box[arg / 1000][arg % 1000]);
        if (id == S_CAT) goIn(I_CAT, arg);
        if (id == S_HIDDEN) goIn(I_HIDDEN, 0);
        if (id == S_TAB && arg != g_view) { g_view = arg; saveStart(); build(); redraw(); }
        if (id == S_BACK) back();
        if (id == S_NAME) goIn(I_FOLDER, who, true);
        if (id == S_FILES) { close(); deskOpen(L"explorer.exe", 0); }
        if (id == S_SET) { close(); deskOpen(L"ms-settings:", 0); }
        if (id == S_FIND) files();
        if (id == S_POWER) {
            enum { X_LOCK = 1, X_SLEEP, X_RESTART, X_OFF, X_OUT };
            std::vector<MenuItem> m = { { X_LOCK, L"Lock" }, { X_SLEEP, L"Sleep" }, {}, { X_RESTART, L"Restart" }, { X_OFF, L"Shut Down" }, {}, { X_OUT, L"Sign Out" } };
            RECT r;
            GetWindowRect(wnd, &r);
            const int c = glassMenu(m, { r.right - (int)(63 * S), r.bottom - (int)(84 * S) }, MENU_ABOVE);
            if (menuGone() || !c) return;
            close();
            if (c == X_LOCK) LockWorkStation();
            if (c == X_SLEEP) { typedef BOOLEAN(WINAPI* Fn)(BOOLEAN, BOOLEAN, BOOLEAN); privilege(); if (Fn f = (Fn)sysProc(L"powrprof.dll", "SetSuspendState")) f(FALSE, FALSE, FALSE); }
            if (c == X_RESTART || c == X_OFF) { privilege(); ExitWindowsEx(c == X_OFF ? EWX_SHUTDOWN | EWX_POWEROFF | EWX_HYBRID_SHUTDOWN : EWX_REBOOT, SHTDN_REASON_FLAG_PLANNED); }
            if (c == X_OUT) ExitWindowsEx(EWX_LOGOFF, 0);
        }
    }
    static void privilege() {
        HANDLE t = 0;
        TOKEN_PRIVILEGES p = { 1 };
        p.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        if (!SYS("advapi32.dll", OpenProcessToken)(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &t)) return;
        if (SYS("advapi32.dll", LookupPrivilegeValueW)(0, L"SeShutdownPrivilege", &p.Privileges[0].Luid)) SYS("advapi32.dll", AdjustTokenPrivileges)(t, FALSE, &p, 0, 0, 0);
        CloseHandle(t);
    }
    void files() {
        wstr q;
        for (char c : utf8(find)) { if (isalnum((unsigned char)c)) q += c; else { wchar_t b[4]; wsprintfW(b, L"%%%02X", (unsigned char)c); q += b; } }
        close();
        deskOpen(L"search-ms:query=" + q, 0);
    }
    void context(int id, int arg) override {
        if (naming) endName();
        POINT p;
        GetCursorPos(&p);
        if (id == S_APP && arg < (int)cells.size() && cells[arg].prog < 0) { folderMenu(cells[arg].entry, p); return; }
        const int i = id == S_APP && arg < (int)cells.size() ? cells[arg].prog : id == S_TOP && arg < (int)top.size() ? top[arg] : id == S_BOX && arg % 1000 < (int)box[arg / 1000].size() ? box[arg / 1000][arg % 1000] : -1;
        if (i < 0) return;
        const wstr aumid = g_progs[i].id, name = g_progs[i].name, file = L"shell:AppsFolder\\" + aumid;
        const bool store = aumid.find(L'!') != wstr::npos, home = onHomePage(aumid), gone = isHidden(aumid);  // store apps cannot run as administrator
        const int cat = catOf(g_progs[i]);
        enum { X_OPEN = 1, X_ADMIN, X_DOCK, X_DESK, X_PLACE, X_HOME, X_HIDE, X_NEW, X_OUTOF, X_CATS = 100, X_FOLDERS = 200 };
        const wstr place = store ? L"" : deskTarget(file);
        int in = -1;
        std::vector<MenuItem> kinds, folders = { { X_NEW, L"New Folder" } };
        for (int k = 0; k < K_COUNT; k++) kinds.push_back({ X_CATS + k, CATS[k], L"", false, k == cat });
        bool line = false;
        for (int e = 0; e < (int)g_home.size() && e < 40; e++) if (g_home[e].folder) {
            const bool has = std::find(g_home[e].ids.begin(), g_home[e].ids.end(), aumid) != g_home[e].ids.end();
            if (has) in = e;
            if (!line) { folders.push_back({}); line = true; }
            folders.push_back({ X_FOLDERS + e, g_home[e].name, L"", false, has });
        }
        if (in >= 0) { folders.push_back({}); folders.push_back({ X_OUTOF, L"Take Out of Folder" }); }
        std::vector<MenuItem> m = { { X_OPEN, L"Open" } };
        if (!store) m.push_back({ X_ADMIN, L"Run as Administrator" });
        if (!place.empty()) m.push_back({ X_PLACE, L"Open File Location" });
        m.push_back({});
        m.push_back({ X_HOME, home ? L"Remove from Home" : L"Add to Home" });
        m.push_back({ 0, L"Folder", L"", false, false, folders });
        m.push_back({ 0, L"Category", L"", false, false, kinds });
        m.push_back({ X_HIDE, gone ? L"Show in Start" : L"Hide from Start" });
        m.push_back({}); m.push_back({ X_DOCK, L"Keep in Dock" }); m.push_back({ X_DESK, L"Add to Desktop" });
        const int c = glassMenu(m, p);
        if (menuGone() || !c) return;
        if (c == X_OPEN || c == X_ADMIN) { close(); deskOpen(file, c == X_ADMIN ? L"runas" : 0); }
        if (c == X_PLACE) { close(); deskReveal(place); }
        if (c == X_DOCK) dockPinApp(file, name, aumid);
        if (c == X_DESK) deskAddApp(file, name);
        if (c == X_HOME) { if (home) takeOut(aumid, true, false); else g_home.push_back({ L"", { aumid }, false }); changed(); again(); }
        if (c == X_HIDE) {
            if (gone) g_hidden.erase(std::remove(g_hidden.begin(), g_hidden.end(), aumid), g_hidden.end());
            else { g_hidden.push_back(aumid); takeOut(aumid, true, true); }
            if (g_ownHome) saveStart(); else { saveStart(); firstHome(); }
            if (g_hidden.empty() && inside == I_HIDDEN) inside = I_NONE;
            again();
        }
        if (c == X_NEW) toFolder(aumid, -1);
        if (c == X_OUTOF) { takeOut(aumid, false, true); if (!onHomePage(aumid)) g_home.push_back({ L"", { aumid }, false }); changed(); again(); }
        if (c >= X_FOLDERS && c - X_FOLDERS < (int)g_home.size()) toFolder(aumid, c - X_FOLDERS);
        else if (c >= X_CATS && c < X_CATS + K_COUNT) toCategory(aumid, c - X_CATS);
    }
    void folderMenu(int e, POINT p) {
        enum { X_OPEN = 1, X_NAME, X_FREE };
        const int c = glassMenu({ { X_OPEN, L"Open" }, { X_NAME, L"Rename" }, {}, { X_FREE, L"Remove Folder, Keep Apps" } }, p);
        if (menuGone() || !c || e >= (int)g_home.size() || !g_home[e].folder) return;
        if (c == X_OPEN || c == X_NAME) goIn(I_FOLDER, e, c == X_NAME);
        if (c == X_FREE) {
            const Entry f = g_home[e];
            g_home.erase(g_home.begin() + e);
            int at = e;
            for (auto& id : f.ids) if (!onHomePage(id)) g_home.insert(g_home.begin() + at++, { L"", { id }, false });
            changed(); again();
        }
    }
    void wheel(int d) override { scroll = max(0.f, min(tall, scroll - d * .6f)); redraw(); }
    bool key(WPARAM k) override {
        if (naming) { if (k == VK_RETURN || k == VK_ESCAPE) { endName(); redraw(); return true; } return false; }
        if (k == VK_ESCAPE && !find.empty()) { find.clear(); build(); redraw(); return true; }
        if (inside != I_NONE && find.empty() && (k == VK_ESCAPE || k == VK_BACK)) { back(); eat = k == VK_BACK; return true; }
        if (k == VK_TAB && find.empty() && inside == I_NONE) { act(S_TAB, (g_view + (GetKeyState(VK_SHIFT) < 0 ? 2 : 1)) % 3); return true; }
        if (k == VK_RETURN) { if (sel >= 0 && sel < (int)cells.size()) go(cells[sel]); else if (!find.empty()) files(); return true; }
        const int step = k == VK_RIGHT ? 1 : k == VK_LEFT ? -1 : k == VK_DOWN ? COLS : k == VK_UP ? -COLS : 0;
        if (!step || cells.empty()) return false;
        sel = sel < 0 ? 0 : max(0, min((int)cells.size() - 1, sel + step));
        const float y = gridTop + (sel / COLS) * CH, room = h - 60 - LIST;
        if (y < scroll) scroll = y;
        if (y + CH > scroll + room) scroll = y + CH - room;
        redraw();
        return true;
    }
    void type(wchar_t c) override {
        if (naming) {
            if (c == 8) { if (fresh) name.clear(); else if (!name.empty()) name.pop_back(); }
            else if (c >= 32 && c != 127 && (fresh || name.size() < 40)) { if (fresh) name.clear(); name += c; }
            else return;
            fresh = false; caret = true; redraw();
            return;
        }
        if (c == 8 && eat) { eat = false; return; }
        if (c == 8) { if (find.empty()) return; find.pop_back(); }
        else if (c >= 32 && c != 127 && find.size() < 60 && (c != ' ' || !find.empty())) find += c;
        else return;
        if (inside != I_NONE && !find.empty()) inside = I_NONE;
        build(); redraw();
    }
    bool eat = false;  // the letter that belongs to a key that was used already
    void tick() override { caret = !caret; if (!find.empty() || naming) redraw(); }
};
static Start g_start;

// ================================================================ answers from the threads
static LRESULT CALLBACK msgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_P_RADIO: g_radio = *(Radios*)l; delete (Radios*)l; g_quick.busyWifi = g_quick.busyBt = false; g_quick.redraw(); return 0;
    case WM_P_WLAN: g_wlan = *(Wlan*)l; delete (Wlan*)l; g_quick.busyWifi = false; g_quick.redraw(); return 0;
    case WM_P_BT: g_bt = *(std::vector<Device>*)l; delete (std::vector<Device>*)l; g_quick.redraw(); return 0;
    case WM_P_LIGHT: {
        auto* v = (std::vector<Light>*)l;
        const size_t was = g_light.size();
        if (!g_writing && !g_quick.held.id) g_light = *v;
        delete v;
        if (g_quick.wnd && was != g_light.size() && g_quick.page == Quick::P_MAIN) g_quick.lay();  // other pieces
        else g_quick.redraw();
        return 0;
    }
    case WM_P_APPS: {
        auto* v = (std::vector<Prog>*)l;
        bool same = v->size() == g_progs.size();
        for (size_t i = 0; same && i < v->size(); i++) same = (*v)[i].id == g_progs[i].id && (*v)[i].name == g_progs[i].name && (*v)[i].used == g_progs[i].used;
        if (!same) {
            for (auto& n : *v) { n.key = g_progKey++; for (auto& o : g_progs) if (o.id == n.id) { n.icon = o.icon; n.mini = o.mini; n.key = o.key; n.asked = o.asked; o.icon = o.mini = Surf(); break; } }
            for (auto& o : g_progs) { o.icon.release(); o.mini.release(); }
            g_progs = *v;
            firstHome();
            g_start.drag_ = false;
            g_start.again();
        }
        delete v;
        return 0;
    }
    case WM_APP_ICON: {
        DeskIcon* r = (DeskIcon*)l;
        for (auto& p : g_progs) if (p.key == r->id && p.asked == r->size) { p.icon.release(); p.mini.release(); p.icon = r->img; r->img = Surf(); SetTimer(h, 1, 15, 0); break; }  // several at once
        r->img.release();
        delete r;
        return 0;
    }
    case WM_TIMER: KillTimer(h, 1); g_start.redraw(); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

void panelWarm(HMONITOR on) {
    g_on = on;
    if (!g_msg) {
        WNDCLASSW c = {};
        c.lpfnWndProc = msgProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Panel";
        RegisterClassW(&c);
        g_msg = CreateWindowExW(0, c.lpszClassName, 0, 0, 0, 0, 0, 0, HWND_MESSAGE, 0, c.hInstance, 0);
    }
    thread(lightThread);
    thread(appsThread);
}
int panelOpen() { return g_start.wnd ? PN_START : g_quick.wnd ? PN_QUICK : g_cal.wnd ? PN_CLOCK : g_trayPane.wnd ? PN_TRAY : PN_NONE; }
void panelClose() { g_start.close(); g_quick.close(); g_cal.close(); g_trayPane.close(); }
void panelToggle(int which, POINT at) {
    const int was = panelOpen();
    panelClose();
    if (was == which || !g_msg) return;
    if (which == PN_START) { g_start.at = at; g_start.open(); }
    if (which == PN_QUICK) { g_quick.at = at; g_quick.open(); }
    if (which == PN_CLOCK) { g_cal.at = at; g_cal.open(); }
    if (which == PN_TRAY) { g_trayPane.at = at; g_trayPane.open(); }
}

void panelMedia(const Media& m, bool cover) {
    if (cover) {
        g_art.release();
        const int n = (int)roundf(44 * S);
        if (!m.cover.empty() && loadImage(m.cover, n, n, g_art)) roundCorners(g_art, 11);
    }
    g_play.active = m.active; g_play.playing = m.playing; g_play.canToggle = m.canToggle; g_play.canPrev = m.canPrev; g_play.canNext = m.canNext;
    g_play.title = m.title; g_play.artist = m.artist;
    if (g_quick.wnd && !g_quick.held.id) g_quick.redraw();
}
void panelScreen(HMONITOR m) {
    if (m == g_on) return;
    g_on = m;
    if (g_msg) thread(lightThread);
}
int panelLight(int step) {
    const int i = Quick::own();
    if (i < 0 || g_light[i].mon != g_on) return -1;
    const Light& l = g_light[i];
    const float range = (float)(l.hi - l.lo), v = max(0.f, min(1.f, (l.now - l.lo) / range + step / 100.f));
    Quick::light(i, v);
    g_quick.redraw();
    return (int)roundf(v * 100);
}
bool panelRun(const wstr& name) {
    const wstr n = lower(name);
    if (n.empty()) return false;
    const Prog* best = 0;
    for (auto& p : g_progs) if (p.low == n) { best = &p; break; } else if (!best && n.size() > 3 && p.low.compare(0, n.size(), n) == 0) best = &p;
    if (!best) return false;
    deskOpen(L"shell:AppsFolder\\" + best->id, 0);
    return true;
}
