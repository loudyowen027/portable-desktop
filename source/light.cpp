// Portable Desktop - brightness of a built-in screen. Laptop panels have no monitor cable to send commands over (DDC/CI); Windows sets their light through the driver, by way of WMI.
#include "light.h"
#include <objbase.h>
#include <oleauto.h>
#include <wbemcli.h>

static const GUID LOCATOR = { 0x4590f811, 0x1d3a, 0x11d0, { 0x89, 0x1f, 0, 0xaa, 0, 0x4b, 0x2e, 0x24 } }, I_LOCATOR = { 0xdc12a687, 0x737f, 0x11cf, { 0x88, 0x4d, 0, 0xaa, 0, 0x4b, 0x2e, 0x24 } };

struct Str {
    BSTR b;
    Str(const wchar_t* s) { b = SYS("oleaut32.dll", SysAllocString)(s); }
    ~Str() { SYS("oleaut32.dll", SysFreeString)(b); }
    Str(const Str&) = delete;
    Str& operator=(const Str&) = delete;
    operator BSTR() const { return b; }
};
template <class T> struct Ref {
    T* p = 0;
    Ref() {}
    ~Ref() { if (p) p->Release(); }
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
    T* operator->() const { return p; }
    explicit operator bool() const { return p != 0; }
};
static void asUser(IUnknown* p) { SYS("ole32.dll", CoSetProxyBlanket)(p, 10 /*WINNT*/, 0, 0, 3 /*CALL*/, 3 /*IMPERSONATE*/, 0, 0); }

static bool connect(Ref<IWbemServices>& s) {
    Ref<IWbemLocator> l;
    if (FAILED(SYS("ole32.dll", CoCreateInstance)(LOCATOR, 0, CLSCTX_INPROC_SERVER, I_LOCATOR, (void**)&l.p)) || !l) return false;
    if (FAILED(l->ConnectServer(Str(L"ROOT\\WMI"), 0, 0, 0, WBEM_FLAG_CONNECT_USE_MAX_WAIT, 0, 0, &s.p)) || !s) return false;
    asUser(s.p);
    return true;
}
// Calls f for every object the question finds, until it returns false.
template <class F> static void each(IWbemServices* s, const wchar_t* question, F f) {
    Ref<IEnumWbemClassObject> e;
    if (FAILED(s->ExecQuery(Str(L"WQL"), Str(question), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, 0, &e.p)) || !e) return;
    asUser(e.p);
    for (;;) {
        Ref<IWbemClassObject> o;
        ULONG n = 0;
        if (e->Next(4000, 1, &o.p, &n) != S_OK || !n || !f(o.p)) return;
    }
}
static wstr textOf(IWbemClassObject* o, const wchar_t* name) {
    VARIANT v = {};
    wstr r;
    if (SUCCEEDED(o->Get(name, 0, &v, 0, 0)) && v.vt == VT_BSTR && v.bstrVal) r = v.bstrVal;
    SYS("oleaut32.dll", VariantClear)(&v);
    return r;
}
static int numberOf(IWbemClassObject* o, const wchar_t* name) {  // -1 = none
    VARIANT v = {};
    int r = -1;
    if (SUCCEEDED(o->Get(name, 0, &v, 0, 0))) r = v.vt == VT_UI1 ? v.bVal : v.vt == VT_I4 ? v.lVal : -1;
    SYS("oleaut32.dll", VariantClear)(&v);
    return r;
}

static std::vector<BuiltIn> readLights(const wchar_t* question, const wchar_t* value) {
    std::vector<BuiltIn> r;
    Ref<IWbemServices> s;
    if (connect(s)) each(s.p, question, [&](IWbemClassObject* o) {
        const int now = numberOf(o, value);
        const wstr name = textOf(o, L"InstanceName");
        if (now >= 0 && !name.empty()) r.push_back({ name, now > 100 ? 100 : now });
        return true;
    });
    return r;
}
std::vector<BuiltIn> builtInLights() { return readLights(L"SELECT InstanceName, CurrentBrightness FROM WmiMonitorBrightness WHERE Active = TRUE", L"CurrentBrightness"); }

static bool wish(IWbemServices* s, int percent, Ref<IWbemClassObject>& in) {  // what the method gets
    Ref<IWbemClassObject> c, about;
    if (FAILED(s->GetObject(Str(L"WmiMonitorBrightnessMethods"), 0, 0, &c.p, 0)) || !c) return false;
    if (FAILED(c->GetMethod(L"WmiSetBrightness", 0, &about.p, 0)) || !about || FAILED(about->SpawnInstance(0, &in.p)) || !in) return false;
    VARIANT t = {}, b = {};
    t.vt = VT_I4; t.lVal = 0;
    b.vt = VT_UI1; b.bVal = (BYTE)(percent < 0 ? 0 : percent > 100 ? 100 : percent);
    return SUCCEEDED(in->Put(L"Timeout", 0, &t, 0)) && SUCCEEDED(in->Put(L"Brightness", 0, &b, 0));
}
bool builtInSet(const wstr& name, int percent) {
    Ref<IWbemServices> s;
    Ref<IWbemClassObject> in;
    if (!connect(s) || !wish(s.p, percent, in)) return false;
    bool done = false;
    each(s.p, L"SELECT * FROM WmiMonitorBrightnessMethods", [&](IWbemClassObject* o) {
        if (_wcsicmp(textOf(o, L"InstanceName").c_str(), name.c_str())) return true;
        const wstr path = textOf(o, L"__PATH");
        done = !path.empty() && SUCCEEDED(s->ExecMethod(Str(path.c_str()), Str(L"WmiSetBrightness"), 0, 0, in.p, 0, 0));
        return false;
    });
    return done;
}

// WMI says DISPLAY\BOE0812\4&1a2b&0&UID8388688_0, the screen says \\?\DISPLAY#BOE0812#4&1a2b&0&UID8388688#{...}
static bool samePanel(const wstr& name, wstr device) {
    if (device.compare(0, 4, L"\\\\?\\") == 0) device.erase(0, 4);
    const size_t end = device.find(L"#{"), tail = name.rfind(L'_');
    if (end == wstr::npos || tail == wstr::npos) return false;
    device.resize(end);
    for (auto& c : device) if (c == L'#') c = L'\\';
    return !_wcsicmp(device.c_str(), name.substr(0, tail).c_str());
}
bool builtInIs(const wstr& name, HMONITOR m) {
    MONITORINFOEXW mi;
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(m, &mi)) return false;
    DISPLAY_DEVICEW d = { sizeof d };
    for (DWORD i = 0; EnumDisplayDevicesW(mi.szDevice, i, &d, EDD_GET_DEVICE_INTERFACE_NAME); i++) { if (samePanel(name, d.DeviceID)) return true; d = { sizeof d }; }
    return false;
}
