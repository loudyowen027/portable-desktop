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
#include <devicetopology.h>
#include <wlanapi.h>
#include <netlistmgr.h>
#include <setupapi.h>
#include <devquery.h>
#include <shellapi.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#include <math.h>
#include <algorithm>
using std::min; using std::max;
#undef small

enum { WM_P_APPS = WM_APP + 50, WM_P_RADIO, WM_P_WLAN, WM_P_BT, WM_P_LIGHT, WM_P_NEAR, WM_P_PLACE };  // answers from the threads, lParam = the data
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
struct WStatics : IInspectable { SKIP(1) SKIP(2) SKIP(3) M(RequestAccessAsync)(RAsync**) = 0; };  // Windows.Devices.WiFi
#undef SKIP
static const GUID ID_WStatics = { 0xda25fddd, 0xd24c, 0x43e3, { 0xaa, 0xbd, 0xc4, 0x65, 0x9f, 0x73, 0x0f, 0x99 } };
static const GUID ID_RStatics = { 0x5fb6a12e, 0x67cb, 0x46ae, { 0xaa, 0xe9, 0x65, 0x91, 0x9f, 0x86, 0xef, 0xf4 } };
static const GUID ID_RInfo = { 0x00000036, 0, 0, { 0xC0, 0, 0, 0, 0, 0, 0, 0x46 } };
enum { R_WIFI = 1, R_BT = 3 };           // RadioKind
struct Radios { int wifi = 0, bt = 0; };  // 0 = there is none, 1 = on, 2 = off, 3 = switched off elsewhere
static Radios g_radio;

static bool finish(RAsync* op, void* out, DWORD ms = 6000) {
    if (!op) return false;
    RInfo* i = 0;
    int st = 0;
    if (SUCCEEDED(op->QueryInterface(ID_RInfo, (void**)&i)) && i) {
        for (ULONGLONG t = GetTickCount64(); SUCCEEDED(i->get_Status(&st)) && !st && GetTickCount64() - t < ms;) Sleep(5);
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
enum { NK_OTHER, NK_OPEN, NK_WPA2, NK_WPA3, NK_ENT, NK_ENT3 };  // how a network lets new devices in; NK_ENT = with a user name (802.1X); NK_OTHER = Windows has to ask
static bool byUser(int kind) { return kind == NK_ENT || kind == NK_ENT3; }
struct Net { wstr name, profile; int signal; bool lock, on; int kind; std::string raw; };  // raw = its name as it is sent
struct Wlan { bool denied = false, up = false, tried = false, failed = false; wstr name; std::vector<Net> list; };  // tried = the answer to a try to connect
struct Join { wstr name, profile, key; int kind; std::string raw; wstr user, host; };  // no profile = a new network; host = the server that may ask for the password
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
static wstr xmlText(const wstr& t) {
    wstr o;
    for (wchar_t c : t) if (c == '&') o += L"&amp;"; else if (c == '<') o += L"&lt;"; else if (c == '>') o += L"&gt;"; else o += c;
    return o;
}
// The sign-in of schools and companies: PEAP with a user name and a password. The server that asks for them always has to show a
// certificate, or anyone could copy the name of the network and collect passwords. With the name of the server, Windows checks it
// quietly against the authorities it trusts; without it, Windows asks the user about a server it does not know.
#define EAPNS L"http://www.microsoft.com/provisioning/"
static wstr peapXml(const wstr& host) {
    wstr names, dots;
    for (wchar_t c : host) { if (c == '.') dots += '\\'; dots += c; }
    if (!host.empty()) names = host + L";^.*\\." + dots + L"$";  // the name itself, or anything below it
    return L"<EAPConfig><EapHostConfig xmlns=\"" EAPNS L"EapHostConfig\"><EapMethod><Type xmlns=\"" EAPNS L"EapCommon\">25</Type><VendorId xmlns=\"" EAPNS L"EapCommon\">0</VendorId><VendorType xmlns=\"" EAPNS L"EapCommon\">0</VendorType><AuthorId xmlns=\"" EAPNS L"EapCommon\">0</AuthorId></EapMethod>"
        L"<Config xmlns=\"" EAPNS L"EapHostConfig\"><Eap xmlns=\"" EAPNS L"BaseEapConnectionPropertiesV1\"><Type>25</Type><EapType xmlns=\"" EAPNS L"MsPeapConnectionPropertiesV1\"><ServerValidation><DisableUserPromptForServerValidation>" + wstr(host.empty() ? L"false" : L"true") +
        L"</DisableUserPromptForServerValidation><ServerNames>" + xmlText(names) + L"</ServerNames></ServerValidation><FastReconnect>true</FastReconnect><InnerEapOptional>false</InnerEapOptional>"
        L"<Eap xmlns=\"" EAPNS L"BaseEapConnectionPropertiesV1\"><Type>26</Type><EapType xmlns=\"" EAPNS L"MsChapV2ConnectionPropertiesV1\"><UseWinLogonCredentials>false</UseWinLogonCredentials></EapType></Eap>"
        L"<EnableQuarantineChecks>false</EnableQuarantineChecks><RequireCryptoBinding>false</RequireCryptoBinding><PeapExtensions><PerformServerValidation xmlns=\"" EAPNS L"MsPeapConnectionPropertiesV2\">true</PerformServerValidation><AcceptServerName xmlns=\"" EAPNS L"MsPeapConnectionPropertiesV2\">" + (host.empty() ? L"false" : L"true") + L"</AcceptServerName></PeapExtensions></EapType></Eap></Config></EapHostConfig></EAPConfig>";
}
static wstr userXml(const Join& j) {  // DOMAIN\name is taken apart
    const size_t cut = j.user.find('\\');
    const wstr name = cut == wstr::npos ? j.user : j.user.substr(cut + 1), domain = cut == wstr::npos ? L"" : j.user.substr(0, cut);
    return L"<?xml version=\"1.0\"?><EapHostUserCredentials xmlns=\"" EAPNS L"EapHostUserCredentials\" xmlns:eapCommon=\"" EAPNS L"EapCommon\" xmlns:baseEap=\"" EAPNS L"BaseEapMethodUserCredentials\"><EapMethod><eapCommon:Type>25</eapCommon:Type><eapCommon:AuthorId>0</eapCommon:AuthorId></EapMethod>"
        L"<Credentials xmlns:baseEap=\"" EAPNS L"BaseEapUserPropertiesV1\" xmlns:MsPeap=\"" EAPNS L"MsPeapUserPropertiesV1\" xmlns:MsChapV2=\"" EAPNS L"MsChapV2UserPropertiesV1\"><baseEap:Eap><baseEap:Type>25</baseEap:Type><MsPeap:EapType><MsPeap:RoutingIdentity></MsPeap:RoutingIdentity><baseEap:Eap><baseEap:Type>26</baseEap:Type><MsChapV2:EapType><MsChapV2:Username>"
        + xmlText(name) + L"</MsChapV2:Username><MsChapV2:Password>" + xmlText(j.key) + L"</MsChapV2:Password><MsChapV2:LogonDomain>" + xmlText(domain) + L"</MsChapV2:LogonDomain></MsChapV2:EapType></baseEap:Eap></MsPeap:EapType></baseEap:Eap></Credentials></EapHostUserCredentials>";
}
static wstr profileXml(const Join& j) {  // what Windows keeps about a network
    wstr hex;
    for (unsigned char c : j.raw) { hex += L"0123456789ABCDEF"[c >> 4]; hex += L"0123456789ABCDEF"[c & 15]; }
    const bool open = j.kind == NK_OPEN;
    wstr x = L"<?xml version=\"1.0\"?><WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\"><name>" + xmlText(j.name) + L"</name><SSIDConfig><SSID><hex>" + hex + L"</hex></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>" + (open ? L"manual" : L"auto") + L"</connectionMode><MSM><security><authEncryption><authentication>";
    x += j.kind == NK_ENT ? L"WPA2</authentication><encryption>AES" : j.kind == NK_ENT3 ? L"WPA3ENT</authentication><encryption>AES" : open ? L"open</authentication><encryption>none" : j.kind == NK_WPA3 ? L"WPA3SAE</authentication><encryption>AES" : L"WPA2PSK</authentication><encryption>AES";
    x += L"</encryption><useOneX>" + wstr(byUser(j.kind) ? L"true" : L"false") + L"</useOneX></authEncryption>";
    if (byUser(j.kind)) x += L"<OneX xmlns=\"http://www.microsoft.com/networking/OneX/v1\"><cacheUserData>true</cacheUserData><authMode>user</authMode>" + peapXml(j.host) + L"</OneX>";
    else if (!open) x += L"<sharedKey><keyType>" + wstr(j.key.size() == 64 ? L"networkKey" : L"passPhrase") + L"</keyType><protected>false</protected><keyMaterial>" + xmlText(j.key) + L"</keyMaterial></sharedKey>";
    return x + L"</security></MSM></WLANProfile>";
}
static int stateOf(HANDLE h, const GUID& g) {
    WLAN_INTERFACE_INFO_LIST* is = 0;
    int state = wlan_interface_state_not_ready;
    if (!SYS("wlanapi.dll", WlanEnumInterfaces)(h, 0, &is) && is) {
        for (DWORD i = 0; i < is->dwNumberOfItems; i++) if (IsEqualGUID(is->InterfaceInfo[i].InterfaceGuid, g)) state = is->InterfaceInfo[i].isState;
        SYS("wlanapi.dll", WlanFreeMemory)(is);
    }
    return state;
}
static bool isUp(HANDLE h, const GUID& g) { return stateOf(h, g) == wlan_interface_state_connected; }
static wstr profileNow(HANDLE h, const GUID& g, bool& known) {  // Windows only tells when apps may use the location
    WLAN_CONNECTION_ATTRIBUTES* a = 0;
    DWORD n = 0;
    wstr o;
    const DWORD e = SYS("wlanapi.dll", WlanQueryInterface)(h, &g, wlan_intf_opcode_current_connection, 0, &n, (void**)&a, 0);
    known = e != ERROR_ACCESS_DENIED;
    if (!e && a) { if (a->isState == wlan_interface_state_connected) o = a->strProfileName; SYS("wlanapi.dll", WlanFreeMemory)(a); }
    return o;
}
static bool join(HANDLE h, const GUID& g, const Join& j) {
    const wstr to = j.profile.empty() ? j.name : j.profile, before = netName(g);
    if (j.profile.empty()) {
        wstr x = profileXml(j);
        DWORD why = 0;
        const DWORD e = SYS("wlanapi.dll", WlanSetProfile)(h, &g, 0, x.c_str(), 0, FALSE, 0, &why);  // never over one that is there
        SecureZeroMemory(&x[0], x.size() * sizeof(wchar_t));
        if (e) return false;
    }
    const bool sign = byUser(j.kind);
    if (sign && !j.key.empty()) {  // Windows keeps the user name and the password, for this user only
        wstr x = userXml(j);
        const DWORD e = SYS("wlanapi.dll", WlanSetProfileEapXmlUserData)(h, &g, to.c_str(), 0, x.c_str(), 0);
        SecureZeroMemory(&x[0], x.size() * sizeof(wchar_t));
        if (e) { if (j.profile.empty()) SYS("wlanapi.dll", WlanDeleteProfile)(h, &g, to.c_str(), 0); return false; }
    }
    WLAN_CONNECTION_PARAMETERS p = {};
    p.wlanConnectionMode = wlan_connection_mode_profile; p.strProfile = to.c_str(); p.dot11BssType = dot11_BSS_type_any;
    bool ok = false, known = true;
    if (!SYS("wlanapi.dll", WlanConnect)(h, &g, &p, 0)) {
        int down = 0;
        for (int i = 0; i < (sign ? 120 : 30) && !ok && down < 14; i++) {  // up to 15 seconds; a minute if Windows may be asking about the server
            Sleep(500);
            const int state = stateOf(h, g);
            if (state != wlan_interface_state_connected) { if (!sign || state == wlan_interface_state_disconnected) down++; continue; }
            const wstr now = profileNow(h, g, known), seen = known ? L"" : netName(g);
            ok = known ? now == to : seen.compare(0, to.size(), to) == 0 || (down && i > 9 && !seen.empty() && seen != before);
            if (sign && !ok) down++;  // back on another network
        }
    }
    if (!ok && j.profile.empty()) SYS("wlanapi.dll", WlanDeleteProfile)(h, &g, to.c_str(), 0);  // a wrong password is not kept
    return ok;
}
static void* const LOOK = (void*)1;
static DWORD WINAPI wlanThread(void* v) {  // v = Join: connect to it first; 0 = search and look; LOOK = what the search found so far
    Com com;
    Join* to = v == LOOK ? 0 : (Join*)v;
    Wlan* r = new Wlan;
    HANDLE h = 0;
    DWORD ver = 0;
    WLAN_INTERFACE_INFO_LIST* is = 0;
    auto open = SYS("wlanapi.dll", WlanOpenHandle);
    r->tried = r->failed = to != 0;
    if (open && !open(2, 0, &ver, &h)) {
        auto freeMem = SYS("wlanapi.dll", WlanFreeMemory); auto list = SYS("wlanapi.dll", WlanGetAvailableNetworkList);
        if (!SYS("wlanapi.dll", WlanEnumInterfaces)(h, 0, &is) && is && is->dwNumberOfItems) {
            const GUID g = is->InterfaceInfo[0].InterfaceGuid;
            if (to) r->failed = !join(h, g, *to);
            else if (v != LOOK) SYS("wlanapi.dll", WlanScan)(h, &g, 0, 0, 0);
            r->up = isUp(h, g);
            if (r->up) r->name = netName(g);
            WLAN_AVAILABLE_NETWORK_LIST* l = 0;
            const DWORD e = list(h, &g, 0, 0, &l);
            r->denied = e == ERROR_ACCESS_DENIED;
            if (!e && l) for (DWORD i = 0; i < l->dwNumberOfItems; i++) {
                const WLAN_AVAILABLE_NETWORK& w = l->Network[i];
                const int a = w.dot11DefaultAuthAlgorithm;
                Net n = { utf16((const char*)w.dot11Ssid.ucSSID, w.dot11Ssid.uSSIDLength), w.strProfileName, (int)w.wlanSignalQuality, w.bSecurityEnabled != 0, (w.dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0,
                          !w.bSecurityEnabled && a == DOT11_AUTH_ALGO_80211_OPEN ? NK_OPEN : a == DOT11_AUTH_ALGO_RSNA_PSK ? NK_WPA2 : a == 9 ? NK_WPA3 : a == DOT11_AUTH_ALGO_RSNA ? NK_ENT : a == 11 ? NK_ENT3 : NK_OTHER, std::string((const char*)w.dot11Ssid.ucSSID, w.dot11Ssid.uSSIDLength) };  // 9 = WPA3 with a password, 11 = with a user name
                if (n.name.empty()) continue;
                if (n.on) r->name = n.name;
                bool have = false;
                for (auto& o : r->list) if (o.name == n.name) { have = true; if (o.profile.empty()) o.profile = n.profile; o.on |= n.on; o.signal = max(o.signal, n.signal); }
                if (!have) r->list.push_back(n);
            }
            if (l) freeMem(l);
            std::stable_sort(r->list.begin(), r->list.end(), [](const Net& a, const Net& b) { return a.on != b.on ? a.on : a.profile.empty() != b.profile.empty() ? !a.profile.empty() : a.signal > b.signal; });
        }
        if (is) freeMem(is);
        SYS("wlanapi.dll", WlanCloseHandle)(h, 0);
    }
    if (to && !to->key.empty()) SecureZeroMemory(&to->key[0], to->key.size() * sizeof(wchar_t));
    delete to;
    answer(WM_P_WLAN, r);
    return 0;
}

// Windows tells programs which networks are around only while Location is on: for the PC, for this user, and for desktop apps.
// The user asks for that with a button. The first of the three needs administrator rights, so Windows asks as well. The other
// two are kept by Windows in a place of its own: a program can only ask, and only the user can answer, there or in Settings.
static const wchar_t* const PLACE = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location";
static bool placeOn(HKEY root) {
    wchar_t v[16] = L"";
    DWORD n = sizeof v;
    return SYS("advapi32.dll", RegGetValueW)(root, PLACE, L"Value", RRF_RT_REG_SZ, 0, v, &n) == ERROR_SUCCESS && !_wcsicmp(v, L"Allow");
}
int panelLocationOn() {
    if (!placeOn(HKEY_LOCAL_MACHINE)) {        // what Settings itself runs for that switch
        wchar_t dir[MAX_PATH] = L"";
        GetSystemDirectoryW(dir, MAX_PATH);
        const wstr exe = wstr(dir) + L"\\SystemSettingsAdminFlows.exe";
        wstr line = L"\"" + exe + L"\" SetCamSystemGlobal location 1";
        STARTUPINFOW si = { sizeof si };
        PROCESS_INFORMATION pi = {};
        if (CreateProcessW(exe.c_str(), &line[0], 0, 0, FALSE, 0, 0, dir, &si, &pi)) { WaitForSingleObject(pi.hProcess, 8000); CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    }
    return placeOn(HKEY_LOCAL_MACHINE) ? 0 : 1;
}
static void placeAsk() {  // Windows shows its question, unless the user has already said no
    auto get = SYS("combase.dll", RoGetActivationFactory); auto str = SYS("combase.dll", WindowsCreateStringReference);
    HSTRING_HEADER hd; HSTRING h = 0;
    static const wchar_t name[] = L"Windows.Devices.WiFi.WiFiAdapter";
    WStatics* f = 0;
    if (!get || !str || FAILED(str(name, ARRAYSIZE(name) - 1, &hd, &h)) || FAILED(get(h, ID_WStatics, (void**)&f)) || !f) return;
    RAsync* op = 0;
    int may = 0;
    if (SUCCEEDED(f->RequestAccessAsync(&op))) finish(op, &may, 90000);
    f->Release();
}
static DWORD WINAPI placeThread(void*) {
    Com com;
    bool ok = placeOn(HKEY_LOCAL_MACHINE);
    if (!ok) {
        wchar_t exe[1024] = L"";
        GetModuleFileNameW(0, exe, 1024);
        SHELLEXECUTEINFOW e = { sizeof e };
        e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC; e.lpVerb = L"runas"; e.lpFile = exe; e.lpParameters = L"--location-on"; e.nShow = SW_HIDE;
        if (SYS("shell32.dll", ShellExecuteExW)(&e)) {
            if (e.hProcess) { WaitForSingleObject(e.hProcess, 30000); CloseHandle(e.hProcess); }
            ok = placeOn(HKEY_LOCAL_MACHINE);
        }
    }
    if (ok) placeAsk();
    answer(WM_P_PLACE, new bool(ok));
    return 0;
}

// ================================================================ Bluetooth devices
struct Device { wstr name; bool on, audio; GUID box; };  // audio = this PC can connect to it by itself; box = the thing all its parts belong to
struct Paired { bool tried = false, failed = false; std::vector<Device> list; };
struct Link { GUID box; bool on; };
static std::vector<Device> g_bt;
struct KsAsk { GUID set; ULONG id, flags; };
struct KsControl : IUnknown { M(KsProperty)(KsAsk*, ULONG, void*, ULONG, ULONG*) = 0; };
static const GUID ID_Ks = { 0x28F54685, 0x06FD, 0x11D2, { 0xB2, 0x7A, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96 } };
static const GUID KS_BtAudio = { 0x7FA06C40, 0xB8F6, 0x4C7E, { 0x85, 0x56, 0xE8, 0xC3, 0x3A, 0x12, 0xE5, 0x4D } };
static const GUID CL_Devices = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };

// Every Bluetooth headset or speaker Windows knows, with the switch of its driver that connects it.
template <class F> static void btAudio(F f) {
    static const PROPERTYKEY BOX = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
    IMMDeviceEnumerator* e = 0; IMMDeviceCollection* c = 0;
    if (FAILED(make(CL_Devices, __uuidof(IMMDeviceEnumerator), (void**)&e)) || !e) return;
    UINT n = 0;
    if (SUCCEEDED(e->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, &c)) && c) c->GetCount(&n);
    for (UINT i = 0; i < n; i++) {
        IMMDevice* d = 0; IMMDevice* k = 0; IPropertyStore* p = 0; IDeviceTopology* t = 0; IConnector* o = 0; KsControl* q = 0;
        LPWSTR id = 0;
        PROPVARIANT v = {};
        GUID box = {};
        if (SUCCEEDED(c->Item(i, &d)) && d && SUCCEEDED(d->OpenPropertyStore(STGM_READ, &p)) && p && SUCCEEDED(p->GetValue(BOX, &v)) && v.vt == VT_CLSID && v.puuid) box = *v.puuid;
        SYS("ole32.dll", PropVariantClear)(&v);
        if (d && SUCCEEDED(d->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, 0, (void**)&t)) && t && SUCCEEDED(t->GetConnector(0, &o)) && o && SUCCEEDED(o->GetDeviceIdConnectedTo(&id)) && id) {
            const wstr at = lower(id);
            if ((at.find(L"bthenum") != wstr::npos || at.find(L"bthhfenum") != wstr::npos || at.find(L"bthleenum") != wstr::npos) && SUCCEEDED(e->GetDevice(id, &k)) && k && SUCCEEDED(k->Activate(ID_Ks, CLSCTX_ALL, 0, (void**)&q)) && q) f(box, q);
            SYS("ole32.dll", CoTaskMemFree)(id);
        }
        drop(q); drop(k); drop(o); drop(t); drop(p); drop(d);
    }
    drop(c); drop(e);
}
static std::vector<Device> paired() {
    static const GUID CLASS = { 0xe0cbf06c, 0xcd8b, 0x4647, { 0xbb, 0x8a, 0x26, 0x3b, 0x43, 0xf0, 0xf9, 0x74 } };
    static const DEVPROPKEY NAME = { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 10 }, ON = { { 0x83da6326, 0x97a6, 0x4088, { 0x94, 0x53, 0xa1, 0x92, 0x3f, 0x57, 0x3b, 0x29 } }, 15 }, BOX = { { 0x8c7ed206, 0x3f8a, 0x4827, { 0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c } }, 2 };
    std::vector<Device> out;
    std::vector<GUID> sound;
    btAudio([&](const GUID& g, KsControl*) { sound.push_back(g); });
    auto prop = SYS("setupapi.dll", SetupDiGetDevicePropertyW);
    HDEVINFO d = SYS("setupapi.dll", SetupDiGetClassDevsW)(&CLASS, 0, 0, DIGCF_PRESENT);
    if (d != INVALID_HANDLE_VALUE && prop) {
        SP_DEVINFO_DATA i = { sizeof i };
        for (DWORD n = 0; SYS("setupapi.dll", SetupDiEnumDeviceInfo)(d, n, &i); n++) {
            wchar_t id[300] = L"", name[128] = L"";
            DEVPROPTYPE t = 0;
            char on = 0;
            GUID box = {};
            SYS("setupapi.dll", SetupDiGetDeviceInstanceIdW)(d, &i, id, 300, 0);
            if (_wcsnicmp(id, L"BTHENUM\\DEV_", 12) && _wcsnicmp(id, L"BTHLE\\DEV_", 10)) continue;
            if (!prop(d, &i, &NAME, &t, (BYTE*)name, sizeof name - 2, 0, 0) || !*name) continue;
            prop(d, &i, &ON, &t, (BYTE*)&on, 1, 0, 0);
            prop(d, &i, &BOX, &t, (BYTE*)&box, sizeof box, 0, 0);
            bool audio = false, have = false;
            for (auto& g : sound) audio |= IsEqualGUID(g, box) != 0;
            for (auto& o : out) if (o.name == name && !(o.audio && audio)) { have = true; o.on |= on != 0; if (audio) { o.audio = true; o.box = box; } }
            if (!have) out.push_back({ name, on != 0, audio, box });
        }
        SYS("setupapi.dll", SetupDiDestroyDeviceInfoList)(d);
    }
    std::sort(out.begin(), out.end(), [](const Device& a, const Device& b) { return a.on != b.on ? a.on : a.audio != b.audio ? a.audio : _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}
static DWORD WINAPI btThread(void* v) {  // v = Link: connect or disconnect first; 0 = only look
    Com com;
    Link* to = (Link*)v;
    auto* r = new Paired;
    if (to) {
        r->tried = r->failed = true;
        int sent = 0;
        btAudio([&](const GUID& g, KsControl* q) {
            KsAsk a = { KS_BtAudio, to->on ? 0ul : 1ul, 1 };  // "one shot" reconnect, disconnect
            ULONG n = 0;
            if (IsEqualGUID(g, to->box) && SUCCEEDED(q->KsProperty(&a, sizeof a, 0, 0, &n))) sent++;
        });
        for (int i = 0; sent && r->failed && i < 20; i++) {
            Sleep(500);
            r->list = paired();
            for (auto& d : r->list) if (d.audio && IsEqualGUID(d.box, to->box) && d.on == to->on) r->failed = false;
        }
        delete to;
    }
    if (r->list.empty()) r->list = paired();
    answer(WM_P_BT, r);
    return 0;
}

// What is in reach right now: Windows looks around for as long as this question stays open.
struct Near { wstr name; GUID box; bool on, here, mine; };  // mine = paired with this PC
static struct {
    CRITICAL_SECTION cs; bool made = false, lost = false;      // lost = this Windows cannot tell
    HDEVQUERY ask = 0; ULONGLONG since = 0; volatile LONG told = 0;
    std::vector<std::pair<wstr, Near>> list;                   // by the id Windows uses
    bool settled() const { return GetTickCount64() - since > 8000; }  // before that it still names what was here last time
} g_near;
static void WINAPI nearNews(HDEVQUERY, PVOID, const DEV_QUERY_RESULT_ACTION_DATA* a) {  // on a thread of Windows
    if (a->Action == DevQueryResultStateChange) return;
    const DEV_OBJECT& o = a->Data.DeviceObject;
    EnterCriticalSection(&g_near.cs);
    auto& v = g_near.list;
    size_t i = 0;
    while (i < v.size() && v[i].first != o.pszObjectId) i++;
    if (a->Action == DevQueryResultRemove) { if (i < v.size()) v.erase(v.begin() + i); }
    else {
        if (i == v.size()) v.push_back({ o.pszObjectId, {} });
        Near& n = v[i].second;
        for (ULONG k = 0; k < o.cPropertyCount; k++) {
            const DEVPROPERTY& p = o.pProperties[k];
            const bool yes = p.Type == DEVPROP_TYPE_BOOLEAN && p.BufferSize && *(char*)p.Buffer;
            switch (p.CompKey.Key.pid) {
            case 10: n.name = p.Type == DEVPROP_TYPE_STRING && p.Buffer ? (const wchar_t*)p.Buffer : L""; break;
            case 7: n.on = yes; break;
            case 9: n.here = yes; break;
            case 16: n.mine = yes; break;
            case 2: if (p.Type == DEVPROP_TYPE_GUID && p.BufferSize >= sizeof(GUID)) n.box = *(GUID*)p.Buffer; break;
            }
        }
    }
    LeaveCriticalSection(&g_near.cs);
    if (!InterlockedExchange(&g_near.told, 1)) PostMessageW(g_msg, WM_P_NEAR, 0, 0);
}
static void nearStop() {
    if (!g_near.ask) return;
    if (auto f = SYS("cfgmgr32.dll", DevCloseObjectQuery)) f(g_near.ask);  // waits for the last answer
    g_near.ask = 0;
}
static void nearStart() {
    if (g_near.ask) return;
    if (!g_near.made) { InitializeCriticalSection(&g_near.cs); g_near.made = true; }
    g_near.list.clear(); g_near.since = GetTickCount64();
#define AEP { 0xA35996AB, 0x11CF, 0x4935, { 0x8B, 0x61, 0xA6, 0x76, 0x10, 0x81, 0xEC, 0xDF } }
    static const DEVPROPCOMPKEY WANT[] = {
        { { { 0xb725f130, 0x47ef, 0x101a, { 0xa5, 0xf1, 0x02, 0x60, 0x8c, 0x9e, 0xeb, 0xac } }, 10 }, DEVPROP_STORE_SYSTEM, 0 },
        { { AEP, 7 }, DEVPROP_STORE_SYSTEM, 0 }, { { AEP, 9 }, DEVPROP_STORE_SYSTEM, 0 }, { { AEP, 16 }, DEVPROP_STORE_SYSTEM, 0 },
        { { { 0xE7C3FB29, 0xCAA7, 0x4F47, { 0x8C, 0x8B, 0xBE, 0x59, 0xB3, 0x30, 0xD4, 0xC5 } }, 2 }, DEVPROP_STORE_SYSTEM, 0 } };
#undef AEP
    static const DEVPROPKEY KIND = { { 0x3B2CE006, 0x5E61, 0x4FDE, { 0xBA, 0xB8, 0x9B, 0x8A, 0xAC, 0x9B, 0x26, 0xDF } }, 5 };
    static GUID RADIO[] = { { 0xe0cbf06c, 0xcd8b, 0x4647, { 0xbb, 0x8a, 0x26, 0x3b, 0x43, 0xf0, 0xf9, 0x74 } }, { 0xbb7bb05e, 0x5972, 0x42b5, { 0x94, 0xfc, 0x76, 0xea, 0xa7, 0x08, 0x4d, 0x49 } } };  // Bluetooth, and its low energy kind
    DEVPROP_FILTER_EXPRESSION e[4] = {};
    e[0].Operator = DEVPROP_OPERATOR_OR_OPEN; e[3].Operator = DEVPROP_OPERATOR_OR_CLOSE;
    for (int i = 0; i < 2; i++) { e[i + 1].Operator = DEVPROP_OPERATOR_EQUALS; e[i + 1].Property = { { KIND, DEVPROP_STORE_SYSTEM, 0 }, DEVPROP_TYPE_GUID, sizeof(GUID), &RADIO[i] }; }
    auto f = SYS("cfgmgr32.dll", DevCreateObjectQuery);
    g_near.lost = !f || FAILED(f(DevObjectTypeAEP, DevQueryFlagUpdateResults, 5, WANT, 4, e, nearNews, 0, &g_near.ask));
    if (g_near.lost) g_near.ask = 0;
}
static std::vector<Near> nearby() {  // one line for each device: many answer twice
    std::vector<Near> out;
    if (!g_near.made) return out;
    static const GUID NONE = {};
    EnterCriticalSection(&g_near.cs);
    for (auto& p : g_near.list) {
        const Near& n = p.second;
        int pairs = 0;                       // a name like 5C:FB:.. or 5C-FB-.. is only an address
        for (size_t i = 2; i < n.name.size(); i += 3) pairs += n.name[i] == ':' || n.name[i] == '-';
        if (n.name.empty() || pairs >= 5) continue;
        bool have = false;
        for (auto& o : out) if (o.name == n.name || (IsEqualGUID(o.box, n.box) && !IsEqualGUID(n.box, NONE))) { have = true; o.on |= n.on; o.here |= n.here; o.mine |= n.mine; break; }
        if (!have) out.push_back(n);
    }
    LeaveCriticalSection(&g_near.cs);
    return out;
}

// ================================================================ brightness: monitors are asked over their cable, which takes a moment
enum { MOST = 8 };
struct Light { HMONITOR mon; int lo, hi, now, no; bool can() const { return hi > lo; } float at() const { return can() ? (float)(now - lo) / (hi - lo) : 0; } };  // no = the number Windows gives the screen; lo = hi: it cannot be set from here
static std::vector<Light> g_light;
static volatile LONG g_want[MOST] = { -1, -1, -1, -1, -1, -1, -1, -1 }, g_writing;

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
    bool any = false;
    for (HMONITOR m : all) {
        if (out->size() == MOST) break;
        Light x = { m, 0, 0, 0, 0 };
        for (uint32_t b = screenBit(m); b; b >>= 1) x.no++;
        physical(m, [&](HANDLE h) {
            DWORD lo = 0, now = 0, hi = 0;
            if (SYS("dxva2.dll", GetMonitorBrightness)(h, &lo, &now, &hi) && hi > lo) { x.lo = (int)lo; x.hi = (int)hi; x.now = (int)now; any = true; }
        });
        out->push_back(x);
    }
    if (!any) out->clear();
    std::stable_sort(out->begin(), out->end(), [](const Light& a, const Light& b) { return a.no < b.no; });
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
    enum { Q_WIFI = 1, Q_WIFIGO, Q_BT, Q_BTGO, Q_AWAKE, Q_SHOT, Q_TASKS, Q_SET, Q_VOL, Q_MUTE, Q_OUTGO, Q_LIGHT, Q_BACK, Q_ROW, Q_MORE, Q_FOCUS, Q_LOCK, Q_MEDIA, Q_DOCK, Q_SCREENS, Q_ALLOW, Q_JOIN, Q_EYE, Q_FRESH, Q_REST, Q_APP, Q_FIELD };
    enum { P_MAIN, P_WIFI, P_BT, P_OUT, P_LIGHT, P_KEY };
    static constexpr float U = 74, GAP = 12, BIG = U * 2 + GAP, WIDE = BIG * 2 + GAP;  // everything sits on a grid of four
    int page = P_MAIN;
    float scroll = 0, tall = 0, tallH = 0;
    bool busyWifi = false, busyBt = false;
    std::vector<Output> outs;
    POINT at = {};
    wstr trying, wrong;               // the network or device being connected; what went wrong
    Join want;                        // the network whose password is typed
    int field = 0;                    // with a user name: the line being typed in, 0 = name, 1 = password, 2 = server
    bool shown = false, caret = true, tryBt = false;
    struct Dev { wstr name; GUID box; bool on, audio, mine; };
    std::vector<Dev> devs;            // the lines on the Bluetooth page, as painted
    bool rest = false;                // also those that are not in reach
    int ticks = 0;
    ULONGLONG seek = 0;               // Wi-Fi: the search goes on until then
    bool asking = false, placed = false;  // for Location; it was turned on from here

    static bool battery(SYSTEM_POWER_STATUS& b) { return GetSystemPowerStatus(&b) && !(b.BatteryFlag & 128) && b.BatteryFlag != 255 && b.BatteryLifePercent <= 100; }
    static int own() { for (int i = 0; i < (int)g_light.size(); i++) if (g_light[i].mon == g_on) return i; return -1; }  // the light of this screen
    static bool folded() { return g_light.size() > 2; }  // many screens: one slider for all of them, and each on a page of its own
    static int lights() { return folded() ? 1 : (int)g_light.size(); }
    static float all() { float v = 0; int n = 0; for (auto& l : g_light) if (l.can()) { v += l.at(); n++; } return n ? v / n : 0; }
    static constexpr float LINE = 42, SLIT = 10, APPW = (WIDE - 2 * GAP) / 3, APPH = 60;
    static float towerW() { const int n = lights() + 1; return (BIG - (n - 1) * SLIT) / n; }  // light of each screen and sound, side by side
    static float towerR() { return min(38.f, towerW() * .42f); }
    void open() {
        page = P_MAIN; wrong.clear(); forget();
        readSound();
        thread(radioThread); thread(wlanThread); thread(btThread); thread(lightThread);
        lay();
    }
    void lay() {  // the pieces of glass, then the window
        scroll = 0;
        tiles.clear();
        float H = 0;
        if (page == P_MAIN) {
            const float x2 = BIG + GAP, y2 = BIG + GAP, y3 = y2 * 2, y4 = y3 + U + GAP, r = U / 2;
            tiles = { { 0, 0, BIG, BIG, 38 }, { x2, 0, BIG, BIG, 38 }, { 0, y2, BIG, U, r }, { 0, y2 + U + GAP, U, U, r }, { U + GAP, y2 + U + GAP, U, U, r } };
            for (int i = 0; i <= lights(); i++) tiles.push_back({ x2 + i * (towerW() + SLIT), y2, towerW(), BIG, towerR() });
            for (int i = 0; i < 4; i++) tiles.push_back({ i * (U + GAP), y3, U, U, r });
            tiles.push_back({ 0, y4, WIDE, 48, 24 });
            for (int i = 0; i < 3; i++) tiles.push_back({ i * (APPW + GAP), y4 + 48 + GAP, APPW, APPH, 22 });
            H = y4 + 48 + GAP + APPH;
            SYSTEM_POWER_STATUS b;
            if (battery(b)) { tiles.push_back({ 0, H + GAP, WIDE, 40, 20 }); H += 40 + GAP; }
            tallH = H;
        }
        show(WIDE, max(H, tallH), at.x - (int)(WIDE / 2 * S), at.y - (int)(max(H, tallH) * S), 30, true);
    }
    void connect(Surf& s, float y, int id, int go, int icon, const wchar_t* name, const wstr& state, bool on, bool off) {
        const bool h1 = !off && zone(8, y, 54, 64, id), h2 = zone(62, y, BIG - 70, 64, go);
        roundRect(s, 62, y + 8, BIG - 70, 48, 14, plate(h2 ? 1.7f : .6f));  // a button of its own: it opens the list
        circle(s, 36, y + 32, 23, 0, on ? Col{ 0x0A84FF, h1 ? .85f : 1 } : ink(h1 ? .28f : .17f));
        glassIcon(s, icon, 25, y + 21, 22, on ? Col{ 0xFFFFFF, 1 } : ink(off ? .4f : .95f));
        text(s, name, 69, y + 15, BIG - 92, ink(), font(12.5f, 700));
        text(s, state, 69, y + 32, BIG - 92, ink(.72f), font(10.5f, 500));
        glassIcon(s, IC_RIGHT, BIG - 24, y + 26, 12, ink(h2 ? 1 : .65f));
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
    // A tall slider, filled from the bottom. tag = which screen; more = the tag opens the page with each screen.
    void tower(Surf& s, float x, float y, int id, int arg, float v, bool off, const wstr& tag = L"", bool more = false) {
        const float W = towerW(), level = off ? 0 : v;
        const bool h = !off && zone(x, y, W, BIG, id, arg, SL_UP);
        if (level > 0) {
            s.clip(x, y + BIG * (1 - level), W, BIG * level);
            roundRect(s, x, y, W, BIG, towerR(), { 0xFFFFFF, .95f });
            s.unclip();
        }
        const bool light = id == Q_LIGHT, mute = !light && (g_muted || v < .005f), over = level > .24f;
        const bool m = !light && !off && zone(x + W / 2 - 22, y + BIG - 50, 44, 42, Q_MUTE);  // over the slider
        const Col c = off ? ink(.35f) : !over ? ink(m ? 1 : .95f) : light ? Col{ 0xFFB800, 1 } : Col{ m ? 0x0A84FFu : 0x3AA0F5u, 1 };
        glassIcon(s, light ? IC_SUN : mute || off ? IC_MUTE : IC_SOUND, x + W / 2 - 13, y + BIG - 42, 26, c);
        if (!tag.empty()) {
            const float ty = y + BIG - 68;
            const Col t = level > .42f ? Col{ 0x1F2937, .75f } : ink(off ? .4f : .9f);
            if (more && zone(x + 5, ty - 5, W - 10, 25, Q_SCREENS)) roundRect(s, x + 5, ty - 4, W - 10, 23, 11, { t.rgb, .16f });
            text(s, tag, x, ty, W, t, font(more ? 10.5f : 12.f, 700, AL_CENTER));
        }
        if (off && light) text(s, L"Not here", x, y + 12, W, ink(.45f), font(9, 600, AL_CENTER));
        if (h || m || (held.id == id && held.arg == arg)) text(s, std::to_wstring((int)roundf(v * 100)) + L"%", x, y + 12, W, level > .86f ? Col{ 0x1F2937, .85f } : ink(), font(12, 700, AL_CENTER));
    }
    // One line on the page of the screens: name, slider, percent.
    void bar(Surf& s, float y, int arg, const wstr& name, float v, bool can) {
        const float x = 92, W = Pane::w - x - 60, H = 28, ty = y + (LINE - H) / 2;
        text(s, name, 16, y + LINE / 2 - 8, 72, ink(can ? 1 : .5f), font(12, 600));
        roundRect(s, x, ty, W, H, H / 2, ink(can ? .16f : .07f));
        if (!can) { text(s, L"Only on the monitor itself", x + 12, ty + 7, W - 20, ink(.5f), font(11, 500)); return; }
        zone(x, y, W, LINE, Q_LIGHT, arg, SL_RIGHT);
        s.clip(x, ty, H + (W - H) * v, H); roundRect(s, x, ty, H + (W - H) * v, H, H / 2, { 0xFFFFFF, .95f }); s.unclip();
        glassIcon(s, IC_SUN, x + 6, ty + 6, 16, { 0xF5A300, 1 });
        text(s, std::to_wstring((int)roundf(v * 100)) + L"%", x + W + 4, y + LINE / 2 - 7, 40, ink(.75f), font(11, 600, AL_RIGHT));
    }
    void lightBar(Surf& s, float y, int i) {  // -1 = all screens at once
        if (i < 0) bar(s, y, -1, L"All", all(), true);
        else bar(s, y, i, L"Screen " + std::to_wstring(g_light[i].no), g_light[i].at(), g_light[i].can());
    }
    static wstr radioState(int r) { return r == 1 ? L"On" : r == 0 ? L"Not available" : L"Off"; }
    void paint(Surf& s) override {
        if (page != P_MAIN) { paintList(s); return; }
        const float x2 = BIG + GAP, y2 = BIG + GAP, y3 = y2 * 2, y4 = y3 + U + GAP;
        int con = 0;
        wstr dev;
        for (auto& d : g_bt) if (d.on) { if (!con++) dev = d.name; }
        connect(s, 12, Q_WIFI, Q_WIFIGO, IC_WIFI, L"Wi-Fi", busyWifi ? L"One moment..." : !trying.empty() && !tryBt ? L"Connecting..." : g_radio.wifi != 1 ? radioState(g_radio.wifi) : g_wlan.name.empty() ? g_wlan.up ? L"Connected" : L"Not connected" : g_wlan.name, g_radio.wifi == 1, !g_radio.wifi || busyWifi);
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

        float x = x2;
        for (int i = 0; i < lights(); i++, x += towerW() + SLIT) {
            if (folded()) tower(s, x, y2, Q_LIGHT, -1, all(), false, L"Screens \x203A", true);
            else tower(s, x, y2, Q_LIGHT, i, g_light[i].at(), !g_light[i].can(), g_light.size() > 1 ? std::to_wstring(g_light[i].no) : L"");
        }
        tower(s, x, y2, Q_VOL, 0, g_vol < 0 || g_muted ? 0 : g_vol, g_vol < 0);

        round(s, 0, y3, Q_OUTGO, IC_SOUND, L"Output");
        round(s, U + GAP, y3, Q_FOCUS, IC_FOCUS, L"Focus", toolOn(V_FOCUS));
        round(s, (U + GAP) * 2, y3, Q_LOCK, IC_LOCK, L"Lock");
        round(s, (U + GAP) * 3, y3, Q_SET, IC_GEAR, L"PC Settings");

        const int mode = dockMode();   // the dock: out of the way, or always in view
        text(s, L"Dock", 20, y4 + 16, 50, ink(), font(12.5f, 700));
        const float mx = 74, mw = x2 - 7 + BIG - mx;
        roundRect(s, mx, y4 + 7, mw, 34, 17, ink(.13f));
        for (int i = 0; i < 3; i++) {
            const float W = (mw - 6) / 3, bx = mx + 3 + i * W;
            const bool on2 = mode == i, h2 = zone(bx, y4 + 4, W, 40, Q_DOCK, i);
            if (on2 || h2) roundRect(s, bx, y4 + 10, W, 28, 14, on2 ? Col{ 0x0A84FF, .95f } : plate(1.2f));
            text(s, dockModeName(i), bx, y4 + 17, W, on2 ? Col{ 0xFFFFFF, 1 } : ink(.85f), font(11, 600, AL_CENTER));
        }
        static const struct { int icon; const wchar_t* name; } APP[] = { { IC_SLIDERS, L"App Settings" }, { IC_SHRINK, L"Exit Full Screen" }, { IC_LEAVE, L"Close Portable" } };
        const float ay = y4 + 48 + GAP;
        for (int i = 0; i < 3; i++) {  // this app itself
            const float ax = i * (APPW + GAP);
            if (zone(ax, ay, APPW, APPH, Q_APP, i)) roundRect(s, ax + 1, ay + 1, APPW - 2, APPH - 2, 21, ink(.14f));
            glassIcon(s, APP[i].icon, ax + APPW / 2 - 11, ay + 10, 22, ink());
            text(s, APP[i].name, ax + 4, ay + 38, APPW - 8, ink(.92f), font(10.5f, 600, AL_CENTER));
        }
        const float y = ay + APPH + GAP;
        SYSTEM_POWER_STATUS b;
        if (battery(b)) { glassIcon(s, IC_BATTERY, 16, y + 10, 20, ink()); text(s, std::to_wstring(b.BatteryLifePercent) + (b.ACLineStatus == 1 ? L"%, plugged in" : L"%"), 44, y + 12, WIDE - 60, ink(.9f), font(12.5f, 600)); }
    }
    void row(Surf& s, float y, int i, int icon, const wstr& name, const wstr& state, bool on, bool can, bool lock = false, const wchar_t* does = L"") {  // does = what a click does, shown under the mouse
        const bool h = can && zone(8, y, w - 16, 42, Q_ROW, i);
        if (h) roundRect(s, 8, y, w - 16, 40, 12, plate());
        circle(s, 32, y + 20, 14, 0, on ? Col{ 0x0A84FF, 1 } : ink(.14f));
        glassIcon(s, icon, 24, y + 12, 16, on ? Col{ 0xFFFFFF, 1 } : ink(.9f));
        const float t = h && *does ? 86.f : lock ? 34.f : 12.f;
        text(s, name, 56, state.empty() ? y + 11 : y + 4, w - 64 - t, ink(), font(13, on ? 600 : 500));
        if (!state.empty()) text(s, state, 56, y + 21, w - 64 - t, ink(.6f), font(11));
        if (h && *does) text(s, does, w - 98, y + 12, 80, ink(.95f), font(12, 600, AL_RIGHT));
        else if (lock) glassIcon(s, IC_LOCK, w - 38, y + 12, 15, ink(.55f));
    }
    void onOff(Surf& s, int id, int radio, bool busy) {  // the switch at the top of a list
        const float x = w - 60, y = 13;
        if (!radio) return;
        const bool h = !busy && zone(x - 6, y - 5, 56, 34, id), on = radio == 1;
        roundRect(s, x, y, 42, 24, 12, on ? Col{ 0x0A84FF, busy ? .5f : h ? .85f : 1 } : ink(h ? .34f : .24f));
        circle(s, x + (on ? 30 : 12), y + 12, 9.5f, 0, { 0xFFFFFF, busy ? .6f : 1 });
    }
    void paintSign(Surf& s) {  // a network with a user name
        text(s, L"Sign in to", 20, 56, w - 40, ink(.7f), font(12.5f, 500));
        text(s, want.name, 20, 74, w - 40, ink(), font(17, 700));
        const bool ready = okKey(), off = !trying.empty();
        float y = 108;
        for (int i = 0; i < fields(); i++, y += 48) {
            const bool eye = i == 1, dots = eye && !shown, now = field == i && !off;
            zone(16, y, w - 32, 40, Q_FIELD, i);
            roundRect(s, 16, y, w - 32, 40, 13, ink(now ? .15f : .08f), ink(now ? .45f : .16f));
            const wstr& v = line(i);
            wstr t = dots ? wstr(v.size(), L'\x2022') : v;
            const float room = w - (eye ? 112 : 60);
            TextOpt o = font(dots ? 16.f : 14.f, 600);
            while (t.size() > 1 && textSize(t, 4000, o).cx / S > room) t.erase(0, 1);  // the end stays in view
            const float tw = t.empty() ? 0 : textSize(t, 4000, o).cx / S;
            if (t.empty()) text(s, i == 0 ? L"User name" : i == 1 ? L"Password" : L"Server name (optional)", 30, y + 12, room, ink(.45f), font(13));
            else text(s, t, 30, y + (dots ? 9 : 11), room + 4, ink(), o);
            if (caret && now) fillRect(s, 30 + tw + 1, y + 10, 1.5f, 20, ink(.9f));
            if (!eye) continue;
            if (zone(w - 74, y + 1, 54, 38, Q_EYE)) roundRect(s, w - 72, y + 5, 50, 30, 10, plate(1.3f));
            text(s, shown ? L"Hide" : L"Show", w - 72, y + 12, 50, ink(.85f), font(12, 600, AL_CENTER));
        }
        y += 4;
        const bool h = ready && !off && zone(16, y, w - 32, 40, Q_JOIN);
        roundRect(s, 16, y, w - 32, 40, 13, ready && !off ? Col{ 0x0A84FF, h ? .85f : 1 } : ink(.12f));
        text(s, off ? L"Connecting..." : L"Connect", 16, y + 11, w - 32, ready && !off ? Col{ 0xFFFFFF, 1 } : ink(.5f), font(13.5f, 700, AL_CENTER));
        TextOpt n = font(12.5f, 500);
        n.maxLines = 6;
        if (!wrong.empty()) text(s, wrong, 20, y + 52, w - 40, { 0xFFB4AB, 1 }, n);
        else if (want.profile.empty()) text(s, L"The server name, such as radius.example.com, comes from your school or company. It keeps your password away from copies of this network. Without it, Windows may ask if you trust the server.", 20, y + 52, w - 40, ink(.65f), n);
    }
    void paintKey(Surf& s) {
        if (byUser(want.kind)) { paintSign(s); return; }
        text(s, L"Password for", 20, 62, w - 40, ink(.7f), font(12.5f, 500));
        text(s, want.name, 20, 80, w - 40, ink(), font(17, 700));
        roundRect(s, 16, 116, w - 32, 42, 13, ink(.13f), ink(.3f));
        wstr t = shown ? want.key : wstr(want.key.size(), L'\x2022');
        TextOpt o = font(shown ? 14.f : 16.f, 600);
        while (t.size() > 1 && textSize(t, 4000, o).cx / S > w - 112) t.erase(0, 1);  // the end stays in view
        const float tw = t.empty() ? 0 : textSize(t, 4000, o).cx / S;
        const bool ready = okKey(), off = !trying.empty();
        if (t.empty()) text(s, L"At least 8 characters", 30, 129, w - 112, ink(.45f), font(13));
        else text(s, t, 30, shown ? 128.f : 126.f, w - 108, ink(), o);
        if (caret && !off) fillRect(s, 30 + tw + 1, 127, 1.5f, 20, ink(.9f));
        if (zone(w - 74, 118, 54, 38, Q_EYE)) roundRect(s, w - 72, 122, 50, 30, 10, plate(1.3f));
        text(s, shown ? L"Hide" : L"Show", w - 72, 129, 50, ink(.85f), font(12, 600, AL_CENTER));
        const bool h = ready && !off && zone(16, 170, w - 32, 40, Q_JOIN);
        roundRect(s, 16, 170, w - 32, 40, 13, ready && !off ? Col{ 0x0A84FF, h ? .85f : 1 } : ink(.12f));
        text(s, off ? L"Connecting..." : L"Connect", 16, 181, w - 32, ready && !off ? Col{ 0xFFFFFF, 1 } : ink(.5f), font(13.5f, 700, AL_CENTER));
        TextOpt n = font(12.5f, 500);
        n.maxLines = 3;
        if (!wrong.empty()) text(s, wrong, 20, 222, w - 40, { 0xFFB4AB, 1 }, n);
    }
    void paintNear(Surf& s, float& y, const TextOpt& note) {  // connected; in reach; new ones; and, folded away, the rest of the paired ones
        std::vector<Near> v = nearby();
        std::vector<Dev> on, here, fresh, away;
        const bool sure = g_near.settled();
        for (auto& d : g_bt) {
            const Near* n = 0;
            for (auto& o : v) if (o.name == d.name || IsEqualGUID(o.box, d.box)) n = &o;
            const bool now = d.on || (n && n->on && n->here);
            (now ? on : (n && n->here && sure) || g_near.lost ? here : away).push_back({ d.name, d.box, now, d.audio, true });
        }
        for (auto& n : v) {
            bool have = !n.here || n.mine;
            for (auto& d : g_bt) have |= n.name == d.name || IsEqualGUID(n.box, d.box);
            if (!have) fresh.push_back({ n.name, n.box, false, false, false });
        }
        auto head = [&](const wchar_t* t) { text(s, t, 20, y + 4, w - 40, ink(.65f), font(12, 600)); y += 25; };
        auto rows = [&](const std::vector<Dev>& l, bool reach) {
            for (auto& d : l) {
                const bool now = tryBt && trying == d.name;
                row(s, y, (int)devs.size(), IC_BT, d.name, now ? L"One moment..." : d.on ? L"Connected" : !d.mine ? L"Not paired yet" : d.audio ? reach ? L"Ready to connect" : L"Not in reach" : reach ? L"Connects by itself" : L"Connects when you turn it on",
                    d.on, (d.audio || !d.mine) && trying.empty(), false, !d.mine ? L"Pair" : d.on ? L"Disconnect" : L"Connect");
                devs.push_back(d);
                y += 44;
            }
        };
        if (!on.empty()) { head(L"Connected"); rows(on, true); y += 6; }
        if (!here.empty() || !fresh.empty()) { head(L"Nearby"); rows(here, true); rows(fresh, true); y += 6; }
        if (!sure && !g_near.lost) { text(s, L"Looking for devices nearby...", 20, y + 4, w - 40, ink(.7f), note); y += 30; }
        else if (on.empty() && here.empty() && fresh.empty()) { text(s, L"Nothing in reach. Turn the device on, or put it in pairing mode.", 20, y + 4, w - 40, ink(.7f), note); y += 46; }
        if (away.empty()) return;
        if (zone(8, y, w - 16, 34, Q_REST)) roundRect(s, 8, y, w - 16, 34, 11, plate());
        text(s, L"Other Paired Devices (" + std::to_wstring(away.size()) + L")", 20, y + 9, w - 70, ink(.85f), font(12.5f, 600));
        glassIcon(s, rest ? IC_LEFT : IC_RIGHT, w - 36, y + 11, 13, ink(.7f));
        y += 38;
        if (rest) rows(away, false);
    }
    void paintList(Surf& s) {
        const bool h = zone(8, 8, 200, 34, Q_BACK);
        if (h) roundRect(s, 8, 8, 34, 34, 11, plate());
        glassIcon(s, IC_LEFT, 16, 16, 18, ink());
        text(s, page == P_WIFI || page == P_KEY ? L"Wi-Fi" : page == P_BT ? L"Bluetooth" : page == P_LIGHT ? L"Brightness" : L"Sound Output", 48, 14, 200, ink(), font(15, 700));
        if (page == P_KEY) { paintKey(s); return; }
        if (page == P_WIFI) onOff(s, Q_WIFI, g_radio.wifi, busyWifi);
        if (page == P_BT) onOff(s, Q_BT, g_radio.bt, busyBt);
        const bool wifi = page == P_WIFI && g_radio.wifi == 1, allow = wifi && g_wlan.denied;
        if (wifi && !allow) {
            const bool on = zone(w - 104, 8, 34, 34, Q_FRESH);
            if (on) roundRect(s, w - 104, 8, 34, 34, 11, plate());
            glassIcon(s, IC_REFRESH, w - 96, 16, 18, ink(seek ? .45f : 1));
        }
        const float top = 48, end = h_() - (page == P_WIFI ? wifi && !allow ? 38 : 12 : 50);
        s.clip(0, top, w, end - top);
        float y = top - scroll;
        TextOpt note = font(12.5f);
        note.maxLines = 6;
        if (!wrong.empty()) { TextOpt n = font(12.5f, 600); n.maxLines = 2; text(s, wrong, 20, y + 4, w - 40, { 0xFFB4AB, 1 }, n); y += textSize(wrong, w - 40, n).cy / S + 12; }
        if (page == P_WIFI) {
            if (g_radio.wifi != 1) text(s, g_radio.wifi ? L"Wi-Fi is off." : L"This PC has no Wi-Fi.", 20, y + 4, w - 40, ink(.75f), note);
            else {
                if (allow) {
                    if (g_wlan.up) { row(s, y, 0, IC_WIFI, g_wlan.name.empty() ? L"Wi-Fi" : g_wlan.name, L"Connected", true, false); y += 48; }
                    const wchar_t* t = placed ? L"Windows still hides the networks, and only you can change that. In the window that opens, turn on \u201CLet apps access your location\u201D and \u201CLet desktop apps access your location\u201D. Then open this page again."
                        : L"Windows hides the networks around you from desktop apps while Location is off. The button turns Location on for this PC and its desktop apps. Windows asks you to confirm it once.";
                    text(s, t, 20, y + 4, w - 40, ink(.75f), note); y += textSize(t, w - 40, note).cy / S + 14;
                    const bool on = !asking && zone(16, y, w - 32, 38, Q_ALLOW);
                    roundRect(s, 16, y, w - 32, 38, 13, { 0x0A84FF, asking ? .5f : on ? .85f : 1 });
                    text(s, asking ? L"Waiting for Windows..." : placed ? L"Open Location Settings" : L"Show Available Networks", 20, y + 10, w - 40, { 0xFFFFFF, 1 }, font(13, 600, AL_CENTER));
                    y += 46;
                } else if (g_wlan.list.empty()) text(s, L"Looking for networks...", 20, y + 4, w - 40, ink(.75f), note);
                for (size_t i = 0; i < g_wlan.list.size(); i++, y += 44) {
                    const Net& n = g_wlan.list[i];
                    const bool now = !tryBt && trying == n.name;
                    row(s, y, (int)i, IC_WIFI, n.name, now ? L"Connecting..." : n.on ? L"Connected" : !n.profile.empty() ? L"Saved" : n.kind == NK_OTHER ? L"Needs another kind of sign-in" : byUser(n.kind) ? L"Needs a user name and a password" : n.lock ? L"Needs a password" : L"Open to everyone", n.on, !n.on && trying.empty(), n.lock, L"Connect");
                }
            }
        } else if (page == P_BT) {
            devs.clear();
            if (g_radio.bt != 1) text(s, g_radio.bt ? L"Bluetooth is off." : L"This PC has no Bluetooth.", 20, y + 4, w - 40, ink(.75f), note);
            else paintNear(s, y, note);
        } else if (page == P_LIGHT) {
            lightBar(s, y, -1); y += LINE;
            fillRect(s, 16, y + 3, w - 32, 1, ink(.13f)); y += 8;
            for (int i = 0; i < (int)g_light.size(); i++, y += LINE) lightBar(s, y, i);
        } else for (size_t i = 0; i < outs.size(); i++, y += 44) row(s, y, (int)i, IC_SOUND, outs[i].name, L"", outs[i].on, !outs[i].on);
        tall = max(0.f, y + scroll - end);
        scroll = min(scroll, tall);
        s.unclip();
        if (page == P_WIFI) {
            if (!wifi || allow) return;
            const size_t n = g_wlan.list.size();
            fillRect(s, 16, end + 4, w - 32, 1, ink(.13f));
            text(s, seek ? L"Searching for networks..." : std::to_wstring(n) + (n == 1 ? L" network available" : L" networks available"), 20, h_() - 26, w - 40, ink(.65f), font(11.5f, 500));
            return;
        }
        fillRect(s, 16, end + 4, w - 32, 1, ink(.13f));
        auto link = [&](float y, int id, const wchar_t* t) {
            if (zone(8, y, w - 16, 34, id)) roundRect(s, 8, y, w - 16, 34, 11, plate());
            text(s, t, 20, y + 8, w - 40, ink(.92f), font(12.5f, 600));
        };
        link(h_() - 41, Q_MORE, page == P_BT ? L"Pair a New Device" : page == P_LIGHT ? L"Display Settings" : L"More Sound Settings");
    }
    int fields() const { return !byUser(want.kind) ? 1 : want.profile.empty() ? 3 : 2; }  // a saved network has its server already
    wstr& line(int i) { return !byUser(want.kind) || i == 1 ? want.key : i ? want.host : want.user; }
    wstr& line() { return line(field); }
    size_t most() const { return byUser(want.kind) ? 256 : 64; }
    bool okHost() const {
        const wstr& t = want.host;
        for (wchar_t c : t) if (!(c < 128 && isalnum(c)) && c != '-' && c != '.') return false;
        return t.empty() || (t.find('.') != wstr::npos && t.find(L"..") == wstr::npos && t[0] != '.' && t.back() != '.');
    }
    bool okKey() const { return byUser(want.kind) ? !want.user.empty() && want.user.back() != '\\' && !want.key.empty() : want.key.size() >= 8 && want.key.size() <= 64; }
    void forget() { if (!want.key.empty()) SecureZeroMemory(&want.key[0], want.key.size() * sizeof(wchar_t)); want.key.clear(); shown = false; }
    void joinNow(const Join& j) { trying = j.name; tryBt = false; wrong.clear(); thread(wlanThread, new Join(j)); if (page == P_WIFI) want = j; redraw(); }
    void joined(bool ok) {  // the answer
        if (!tryBt) {
            const bool sign = byUser(want.kind) && want.name == trying;
            if (!ok && sign && wnd && page == P_WIFI && !want.profile.empty()) {  // saved, but perhaps with an old password
                go(P_KEY); field = 0;
                wrong = L"Could not connect. If your password has changed, sign in again. The network may also be out of reach.";
            } else if (!ok && sign && page == P_KEY) wrong = want.host.empty() ? L"Could not sign in. Check the user name and the password. Some networks need the server name too, or a kind of sign-in that only Windows Settings has."
                : L"Could not sign in. Check the user name, the password and the server name. Some networks need a kind of sign-in that only Windows Settings has.";
            else if (!ok) wrong = page == P_KEY ? L"Could not connect. Check the password and try again." : L"Could not connect to " + trying + L". It may be out of reach.";
            trying.clear();
            if (ok && page == P_KEY && wnd) go(P_WIFI);
        }
    }
    void linked(bool ok) { if (tryBt) { if (!ok) wrong = L"That did not work with " + trying + L". Is it turned on and nearby?"; trying.clear(); tryBt = false; } }
    void closed() override { forget(); if (page == P_BT) nearStop(); }
    float h_() const { return Pane::h; }
    void go(int p) { if (p != P_KEY) forget(); if (page == P_BT && p != P_BT) nearStop(); rest = false; page = p; wrong.clear(); ticks = 0; lay(); }
    void search() { seek = GetTickCount64() + 4500; thread(wlanThread); redraw(); }
    void place(bool ok) {  // the answer about Location
        asking = false; placed = ok;
        wrong = ok ? L"" : L"Location was not turned on, so Windows still hides the networks.";
        if (!wnd) return;
        SetForegroundWindow(wnd);  // the question of Windows was in front
        if (page == P_WIFI) search();
    }
    bool signing() const { return !trying.empty() && !tryBt && byUser(want.kind); }  // Windows may be asking about the server
    bool stays() override { return asking || signing(); }
    void watch() override { if (!stays() && GetForegroundWindow() != wnd) close(); }
    void leaveTo(const wchar_t* what) { close(); deskOpen(what, 0); }
    void act(int id, int arg) override {
        switch (id) {
        case Q_FRESH: search(); break;
        case Q_WIFI: busyWifi = true; if (g_radio.wifi != 1) seek = GetTickCount64() + 8000; thread(radioThread, (void*)(INT_PTR)(R_WIFI * 10 + (g_radio.wifi == 1 ? 2 : 1))); redraw(); break;
        case Q_BT: busyBt = true; thread(radioThread, (void*)(INT_PTR)(R_BT * 10 + (g_radio.bt == 1 ? 2 : 1))); redraw(); break;
        case Q_WIFIGO: go(P_WIFI); search(); break;
        case Q_BTGO: thread(btThread); go(P_BT); nearStart(); redraw(); break;
        case Q_OUTGO: outs = outputs(); go(P_OUT); break;
        case Q_BACK: go(page == P_KEY ? P_WIFI : P_MAIN); break;
        case Q_SCREENS: go(P_LIGHT); break;
        case Q_DOCK: dockModeSet(arg); redraw(); break;
        case Q_REST: rest = !rest; redraw(); break;
        case Q_APP: { const POINT p = at; close(); dockApp(arg == 0 ? DK_SETTINGS : arg == 1 ? DK_LEAVE : DK_CLOSE, p); break; }
        case Q_ALLOW: if (placed) leaveTo(L"ms-settings:privacy-location"); else if (!asking) { asking = true; wrong.clear(); thread(placeThread); redraw(); } break;
        case Q_FIELD: if (trying.empty()) { field = arg; caret = true; redraw(); } break;
        case Q_EYE: shown = !shown; redraw(); break;
        case Q_JOIN:
            if (okKey() && trying.empty() && byUser(want.kind) && !okHost()) { field = 2; wrong = L"That does not look like a server name. It should be like radius.example.com, or empty."; redraw(); }
            else if (okKey() && trying.empty()) joinNow(want); break;
        case Q_AWAKE: awakeSet(!awakeOn()); redraw(); break;
        case Q_SHOT: leaveTo(L"ms-screenclip:"); break;
        case Q_TASKS: leaveTo(L"taskmgr.exe"); break;
        case Q_SET: leaveTo(L"ms-settings:"); break;
        case Q_FOCUS: close(); toolShow(V_FOCUS); break;
        case Q_LOCK: close(); LockWorkStation(); break;
        case Q_MEDIA: mediaCommand(arg); break;
        case Q_MUTE: sound([](IAudioEndpointVolume* v) { v->SetMute(!g_muted, 0); }); readSound(); redraw(); break;
        case Q_MORE: leaveTo(page == P_BT ? L"ms-settings:bluetooth" : page == P_LIGHT ? L"ms-settings:display" : L"ms-settings:sound"); break;
        case Q_ROW:
            if (page == P_OUT && arg < (int)outs.size()) { useOutput(outs[arg].id); outs = outputs(); readSound(); redraw(); }
            if (page == P_WIFI && arg < (int)g_wlan.list.size() && trying.empty()) {
                const Net n = g_wlan.list[arg];
                if (!n.profile.empty() || n.kind == NK_OPEN) joinNow({ n.name, n.profile, L"", n.kind, n.raw });
                else if (n.kind == NK_OTHER) { wrong = n.name + L" uses a sign-in that does not work here."; scroll = 0; redraw(); }
                else { go(P_KEY); want = { n.name, L"", L"", n.kind, n.raw }; field = 0; redraw(); }
            }
            if (page == P_BT && arg < (int)devs.size() && trying.empty()) {
                const Dev d = devs[arg];
                if (!d.mine) leaveTo(L"ms-settings:bluetooth");  // Windows shows the code and asks
                else if (d.audio) { trying = d.name; tryBt = true; wrong.clear(); thread(btThread, new Link{ d.box, !d.on }); redraw(); }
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
        if (i < 0) { for (int k = 0; k < (int)g_light.size(); k++) if (g_light[k].can()) light(k, v); return; }
        if ( i >= (int)g_light.size()) return;
        const Light& l = g_light[i];
        const int n = l.lo + (int)roundf(max(0.f, min(1.f, v)) * (l.hi - l.lo));
        if (n != l.now) setLight(i, n);
    }
    void wheel(int d) override {
        if (page != P_MAIN) { scroll = max(0.f, min(tall, scroll - d * .5f)); redraw(); return; }
        if ((hot.id == Q_VOL || hot.id == Q_MUTE) && g_vol >= 0) drag(Q_VOL, max(0.f, min(1.f, g_vol + d / 6000.f)), true);
    }
    void paste() {
        if (!OpenClipboard(wnd)) return;
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (auto t = (const wchar_t*)GlobalLock(h)) { for (; *t && *t != '\r' && *t != '\n' && line().size() < most(); t++) line() += *t; GlobalUnlock(h); }
        CloseClipboard();
    }
    void type(wchar_t c) override {
        if (page != P_KEY || !trying.empty()) return;
        if (c == 8) { if (!line().empty()) line().pop_back(); }
        else if (c == 127) line().clear();  // Ctrl+Backspace
        else if (c == 22) paste();
        else if (c >= 32 && line().size() < most()) line() += c;
        else return;
        wrong.clear(); caret = true; redraw();
    }
    bool key(WPARAM k) override {
        if (page == P_KEY && k == VK_BACK) return true;
        if (page == P_KEY && byUser(want.kind) && trying.empty()) {
            const int n = fields();
            const bool back = k == VK_UP || (k == VK_TAB && GetKeyState(VK_SHIFT) < 0);
            if (back || k == VK_TAB || k == VK_DOWN || (k == VK_RETURN && !okKey())) { field = (field + (back ? n - 1 : 1)) % n; caret = true; redraw(); return true; }
        }
        if (page == P_KEY && k == VK_RETURN) { act(Q_JOIN, 0); return true; }
        if (k == VK_F5 && page == P_WIFI && g_radio.wifi == 1) { search(); return true; }
        if ((k == VK_ESCAPE || k == VK_BACK) && page != P_MAIN) { act(Q_BACK, 0); return true; }
        return false;
    }
    void tick() override {
        if (!held.id && readSound()) redraw();
        if (page == P_KEY) { caret = !caret; redraw(); }
        if (seek) {
            if (GetTickCount64() > seek) { seek = 0; redraw(); }
            if (page == P_WIFI && ticks % 2 && g_radio.wifi == 1 && trying.empty() && !held.id) thread(wlanThread, LOOK);
        }
        if (++ticks % 10 == 0 && !seek && trying.empty() && !held.id && hot.id != Q_ROW) {  // the list stays fresh while it is open, but not under the mouse
            if (page == P_WIFI && g_radio.wifi == 1) thread(wlanThread);
            if (page == P_BT && g_radio.bt == 1) thread(btThread);
        }
        if (page == P_BT && !held.id && ticks % 2 == 0) redraw();
    }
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
    enum { COLS = 5, T_ICON = 1, T_EDIT };
    std::vector<TrayItem> all, dock;   // hidden; straight in the dock
    POINT at = {};
    int rows = 1, moving = 0;          // moving = the id of the icon that is dragged
    bool edit = false;                 // both kinds are shown, and a click moves an icon to the other one
    float cut = 0;                     // where the hidden ones begin then
    void read() {
        for (auto* v : { &all, &dock }) { for (auto& t : *v) t.img.release(); v->clear(); }
        for (auto& t : trayItems((int)roundf(18 * S))) (t.front ? dock : all).push_back(t);
    }
    int lines() const { return max(1, ((int)(all.size() + (edit ? dock.size() : 0)) + COLS - 1) / COLS); }
    bool fits() const { return edit ? lines() <= rows : lines() == rows; }
    void open() { edit = false; lay(); }
    void lay() {
        read();
        rows = lines();
        const float W = 24.f + COLS * 44, H = edit ? 60.f + 2 * (24 + rows * 44) : 52.f + rows * 44;
        show(W, H, at.x - (int)(W / 2 * S), at.y - (int)(H * S), 20, true);
    }
    void grid(Surf& s, const std::vector<TrayItem>& v, float top, wstr& name) {
        for (int i = 0; i < (int)v.size() && i < rows * COLS; i++) {
            const float x = 12 + (i % COLS) * 44.f, y = top + (i / COLS) * 44.f;
            if (zone(x, y, 44, 44, T_ICON, v[i].id, SL_CARRY)) { roundRect(s, x + 2, y + 2, 40, 40, 11, plate(1.5f)); name = v[i].tip; }
            const Surf& p = v[i].img;
            if (v[i].id != moving) glassPic(s, p, (int)roundf((x + 22) * S - p.w / 2.f), (int)roundf((y + 22) * S - p.h / 2.f));
        }
    }
    void paint(Surf& s) override {
        wstr name = edit ? L"Click or drag to move" : all.empty() ? L"No hidden icons" : L"Hidden Icons";
        if (edit) {
            cut = 12 + 24 + rows * 44.f + 4;
            for (int i = 0; i < 2; i++) {
                const float y = i ? cut + 4 : 12;
                text(s, i ? L"Hidden" : L"In the Dock", 18, y, w - 36, ink(.7f), font(12, 600));
                if ((i ? all : dock).empty()) text(s, L"None", 18, y + 34, w - 36, ink(.45f), font(12));
                grid(s, i ? all : dock, y + 22, name);
            }
            fillRect(s, 16, cut - 2, w - 32, 1, ink(.13f));
        } else grid(s, all, 12, name);
        text(s, name, 18, h - 33, w - 88, ink(.8f), font(12, 500));
        roundRect(s, w - 62, h - 39, 50, 28, 10, edit ? Col{ 0x0A84FF, 1 } : plate(zone(w - 62, h - 39, 50, 28, T_EDIT) ? 1.9f : 1));
        if (edit) zone(w - 62, h - 39, 50, 28, T_EDIT);
        text(s, edit ? L"Done" : L"Edit", w - 62, h - 33, 50, edit ? Col{ 0xFFFFFF, 1 } : ink(), font(12, 600, AL_CENTER));
    }
    const TrayItem* of(int id) const { for (auto* v : { &all, &dock }) for (auto& t : *v) if (t.id == id) return &t; return 0; }
    void carry(float x, float y, int how) override {
        const int id = held.arg;
        const TrayItem* t = of(id);
        const bool front = t && t->front;
        POINT p;
        GetCursorPos(&p);
        const bool over = dockTrayOver(p, how == 0 && t && !front);
        if (how == 0 && t) { glassCarry(&t->img, p); if (moving != id) { moving = id; redraw(); } return; }
        glassCarry(0, p);
        moving = 0;
        const bool in = x >= 0 && y >= 0 && x < w && y < h, to = over ? true : in && edit ? y < cut : front;
        redraw();
        if (how == 1 && t && to != front) trayMove(id, to);
    }
    void closed() override { if (moving) { moving = 0; glassCarry(0, {}); dockTrayOver({}, false); } }
    // The program takes the focus to show its menu. The icons stay until that is over, as in Windows.
    ULONGLONG asked = 0;
    DWORD who = 0;                     // the program that has the focus now
    bool down = false, chosen = false;
    static bool pressed() { bool b = false; for (int k : { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON }) if (GetAsyncKeyState(k) & 0x8001) b = true; return b; }  // also between two looks
    static bool usual(HWND h) { return IsWindowVisible(h) && !IsIconic(h) && (GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION) == WS_CAPTION; }  // a window, not a menu
    void ask(int id, int button) { asked = GetTickCount64(); who = 0; down = chosen = false; pressed(); trayClick(id, button); }
    void act(int what, int id) override {
        if (what == T_EDIT) { edit = !edit; lay(); }
        else if (!edit) ask(id, TR_LEFT);  // a second click may follow
        else if (const TrayItem* t = of(id)) trayMove(id, !t->front);
    }
    void context(int what, int id) override { if (what == T_ICON && !edit) ask(id, TR_RIGHT); }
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
    if (!g_trayPane.fits() && !g_trayPane.moving && GetForegroundWindow() == g_trayPane.wnd) g_trayPane.lay(); else g_trayPane.redraw();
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
struct Prog { wstr name, id, low; int key = 0, asked = 0, cat = 0; unsigned used = 0; bool junk = false; Surf icon, mini, small28; };  // id = its name in the list of installed apps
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
// Things from the Start menu that are not apps: documents, web links, uninstallers. Search still finds them.
static bool notApp(const wstr& low, const wstr& id) {
    if (id.find(L'!') != wstr::npos) return false;  // from the store
    const wstr p = lower(id);
    if (!p.compare(0, 5, L"http:") || !p.compare(0, 6, L"https:") || !p.compare(0, 5, L"file:") || !p.compare(0, 7, L"mailto:")) return true;
    const size_t cut = p.rfind(L'\\'), dot = p.rfind(L'.');
    if (cut != wstr::npos) {
        const wstr e = dot != wstr::npos && dot > cut ? p.substr(dot) : L"";
        bool runs = false;
        for (auto x : { L".exe", L".msc", L".lnk", L".bat", L".cmd", L".com", L".cpl", L".jar", L".appref-ms" }) runs |= e == x;
        if (!runs) return true;
    }
    const wstr n = L" " + low + L" ";
    for (auto x : { L"uninstall", L"uninstaller", L"readme", L"read me", L"manual", L"manuals", L"help", L"documentation", L"website", L"web site", L"homepage", L"home page", L"release notes", L"changelog", L"change log", L"license", L"what's new", L"faq" })
        for (size_t at = n.find(x), z = wcslen(x); at != wstr::npos; at = n.find(x, at + 1)) if (!IsCharAlphaNumericW(n[at - 1]) && !IsCharAlphaNumericW(n[at + z])) return true;
    return false;
}
static void windowsTools(std::vector<Prog>& v) {  // Services, Event Viewer...: Windows keeps them behind one entry, Windows Tools
    bool one = false;
    for (auto& p : v) one |= lower(p.id).find(L"administrativetools") != wstr::npos;
    if (!one) return;
    for (int dir : { CSIDL_COMMON_ADMINTOOLS, CSIDL_ADMINTOOLS }) {
        wchar_t d[MAX_PATH];
        auto where = SYS("shell32.dll", SHGetFolderPathW);
        if (!where || FAILED(where(0, dir, 0, 0, d))) continue;
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileW((wstr(d) + L"\\*.lnk").c_str(), &f);
        if (h == INVALID_HANDLE_VALUE) continue;
        do { wstr n = lower(f.cFileName); n.resize(n.size() - 4); for (auto& p : v) if (p.low == n) p.junk = true; } while (FindNextFileW(h, &f));
        FindClose(h);
    }
}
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
            p.name = get(SIGDN_NORMALDISPLAY); p.id = get(SIGDN_PARENTRELATIVEPARSING); p.low = lower(p.name); p.cat = guessCat(p.name, p.id); p.junk = notApp(p.low, p.id);
            if (!p.name.empty() && !p.id.empty()) out->push_back(p);
            drop(i);
        }
    }
    drop(e); drop(f);
    readUsed(*out);
    windowsTools(*out);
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
static int g_cols = 6, g_high = 620;  // the size of Start: icons side by side, height
enum { COLS_MIN = 5, COLS_MAX = 12, HIGH_MIN = 460, HIGH_MAX = 1100 };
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
static bool listed(int i) { return !g_progs[i].junk && !isHidden(g_progs[i].id); }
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
        if (k == "cols") g_cols = max((int)COLS_MIN, min((int)COLS_MAX, (int)wcstol(v.c_str(), 0, 10)));
        if (k == "height") g_high = max((int)HIGH_MIN, min((int)HIGH_MAX, (int)wcstol(v.c_str(), 0, 10)));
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
    std::string o = "view=" + std::to_string(g_view) + "\ncols=" + std::to_string(g_cols) + "\nheight=" + std::to_string(g_high) + "\n";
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
    for (int i = 0; i < (int)g_progs.size(); i++) if (g_progs[i].used && listed(i)) v.push_back(i);
    std::stable_sort(v.begin(), v.end(), [](int a, int b) { return g_progs[a].used > g_progs[b].used; });
    if (v.size() > 18) v.resize(18);
    g_home.clear();
    for (int i : v) g_home.push_back({ L"", { g_progs[i].id }, false });
    if (v.size() >= 6) return;
    g_home.clear();                // Windows does not count here (a privacy setting): a folder for every category
    for (int k = 0; k < K_COUNT; k++) {
        Entry e = { CATS[k], {}, true };
        for (auto& p : g_progs) if (catOf(p) == k && !p.junk && !isHidden(p.id)) e.ids.push_back(p.id);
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
    enum { S_APP = 1, S_TOP, S_FILES, S_SET, S_POWER, S_FIND, S_TAB, S_BOX, S_CAT, S_BACK, S_NAME, S_HIDDEN, S_SIZE, S_EDGE };
    enum { V_HOME, V_ALL, V_CATS };
    enum { I_NONE, I_FOLDER, I_CAT, I_HIDDEN };    // a page of its own, over the view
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
    static constexpr float CW = 90, CH = 88, LIST = 106, BOX = 172, BOXH = 206, LINE = 42;
    int cols = 6;                                  // as many as there is room for on this screen
    std::vector<POINTFLOAT> spot;                  // where each cell is, from the top of the list
    HWND ghost = 0; int gCols = 0, gHigh = 0;      // while the size is dragged: how large it would be

    void open() {
        find.clear(); inside = I_NONE; naming = drag_ = false;
        build();
        put();
        thread(appsThread);  // something may have been installed since
    }
    void fit(int& c, int& hi) const {  // not larger than the screen
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromPoint({ at.x, at.y - 10 }, MONITOR_DEFAULTTONEAREST), &mi);
        const float W = (mi.rcMonitor.right - mi.rcMonitor.left) / S - 24, H = (at.y - mi.rcMonitor.top) / S - 12;
        c = max((int)COLS_MIN, min(min((int)COLS_MAX, (int)((W - 32) / CW)), c));
        hi = max(320, min((int)H, max((int)HIGH_MIN, min((int)HIGH_MAX, hi))));
    }
    void put() {
        int hi = g_high;
        cols = g_cols;
        fit(cols, hi);
        if (top.size() > (size_t)cols) top.resize(cols);
        show(cols * CW + 32, (float)hi, at.x - (int)((cols * CW + 32) / 2 * S), at.y - (int)(hi * S), 28, true);
    }
    void resize(int c, int hi) {
        fit(c, hi);
        g_cols = c; g_high = hi;
        saveStart();
        const wstr f = find;                       // the same page again, in the new size
        put();
        find = f;
        build(); redraw();
    }
    void sizing(float x, float y, int how) {       // an edge or the button is dragged: a plain sheet shows the size
        if (how == 0) {
            RECT r;
            GetWindowRect(wnd, &r);
            const float m = ceilf(PANE_EDGE * S), mx = r.left + m + x * S, my = r.top + m + y * S;
            const bool side = held.id == S_SIZE || held.arg != 1, up = held.id == S_SIZE || held.arg == 1 || held.arg > 2;
            gCols = side ? (int)roundf((fabsf(mx - at.x) * 2 / S - 32) / CW) : cols;
            gHigh = up ? (int)((at.y - my) / S) / 10 * 10 : (int)h;
            fit(gCols, gHigh);
            const int gw = (int)((gCols * CW + 32) * S), gh = (int)(gHigh * S);
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromPoint({ at.x, at.y - 10 }, MONITOR_DEFAULTTONEAREST), &mi);
            const int e = (int)(6 * S), gx = max((int)mi.rcMonitor.left + e, min((int)mi.rcMonitor.right - e - gw, (int)at.x - gw / 2));
            if (!ghost) {
                static bool known;
                if (!known) {
                    known = true;
                    WNDCLASSW c = {};
                    c.lpfnWndProc = DefWindowProcW; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Size"; c.hbrBackground = CreateSolidBrush(RGB(0x0A, 0x84, 0xFF));
                    RegisterClassW(&c);
                }
                ghost = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, APP_ID L"Size", L"", WS_POPUP, gx, at.y - gh, gw, gh, 0, 0, GetModuleHandleW(0), 0);
                if (ghost) SetLayeredWindowAttributes(ghost, 0, 90, LWA_ALPHA);
            }
            if (ghost) {
                SetWindowPos(ghost, HWND_TOPMOST, gx, at.y - gh, gw, gh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                SetWindowRgn(ghost, CreateRoundRectRgn(0, 0, gw + 1, gh + 1, (int)(56 * S), (int)(56 * S)), TRUE);
            }
            return;
        }
        if (!ghost) return;
        DestroyWindow(ghost); ghost = 0;
        if (how == 1 && (gCols != cols || gHigh != (int)h)) resize(gCols, gHigh);
    }
    LPCWSTR cursor() override { return hot.id == S_EDGE ? hot.arg == 1 ? IDC_SIZENS : hot.arg == 3 ? IDC_SIZENWSE : hot.arg == 4 ? IDC_SIZENESW : IDC_SIZEWE : hot.id ? IDC_HAND : IDC_ARROW; }
    bool asList() const { return g_view == V_ALL && find.empty() && inside == I_NONE; }  // names under each other, like the Start of Windows
    static wstr letter(const Prog& p) { const wchar_t c = p.low.empty() ? L'#' : p.low[0]; return IsCharAlphaW(c) ? upper1(c) : wstr(L"#"); }
    static wstr upper1(wchar_t c) { CharUpperBuffW(&c, 1); return wstr(1, c); }
    float place() {                                // fills spot; the height of all cells together
        spot.resize(cells.size());
        if (!asList()) { for (size_t i = 0; i < cells.size(); i++) spot[i] = { 16 + (i % cols) * CW, (i / cols) * CH }; return ((cells.size() + cols - 1) / cols) * CH; }
        const int n = lineCols();
        float y = 0;
        int k = 0;
        for (size_t i = 0; i < cells.size(); i++) {
            const bool first = !i || letter(g_progs[cells[i].prog]) != letter(g_progs[cells[i - 1].prog]);
            if (first) { if (i) y += LINE + 4; y += 26; k = 0; }
            else if (k == n) { k = 0; y += LINE; }
            spot[i] = { 16 + k++ * lineW(), y };
        }
        return cells.empty() ? 0 : y + LINE;
    }
    int lineCols() const { return max(1, (int)((cols * CW) / 250)); }
    float lineW() const { return cols * CW / lineCols(); }
    void closed() override { if (naming) endName(); drag_ = false; if (ghost) { DestroyWindow(ghost); ghost = 0; } }
    void build() {
        cells.clear(); top.clear();
        for (auto& b : box) b.clear();
        const wstr f = lower(find);
        const int n = (int)g_progs.size();
        if (inside == I_FOLDER && (who >= (int)g_home.size() || !g_home[who].folder)) inside = I_NONE;
        if (!f.empty()) {
            for (int late = 0; late < 2; late++) for (int pass = 0; pass < 3; pass++) for (int i = 0; i < n; i++) {  // begins with it, a word begins with it, has it anywhere; hidden ones last
                const size_t p = g_progs[i].low.find(f), q = g_progs[i].low.find(L" " + f);
                if (p != wstr::npos && pass == (p == 0 ? 0 : q != wstr::npos ? 1 : 2) && late == (int)!listed(i)) cells.push_back({ i, -1 });
            }
        } else if (inside == I_FOLDER) {
            for (int k = 0; k < (int)g_home[who].ids.size(); k++) { const int i = progOf(g_home[who].ids[k]); if (i >= 0) cells.push_back({ i, k }); }
        } else if (inside == I_HIDDEN) {
            for (int i = 0; i < n; i++) if (isHidden(g_progs[i].id)) cells.push_back({ i, -1 });
        } else if (inside == I_CAT) {
            for (int i = 0; i < n; i++) if (catOf(g_progs[i]) == who && listed(i)) cells.push_back({ i, -1 });
        } else if (g_view == V_HOME) {
            for (int k = 0; k < (int)g_home.size(); k++) { const int i = g_home[k].folder ? -1 : progOf(g_home[k].ids[0]); if (i >= 0 || g_home[k].folder) cells.push_back({ i, k }); }
        } else {
            for (int i = 0; i < n; i++) if (listed(i)) {
                if (g_view == V_ALL) cells.push_back({ i, -1 });
                if (g_view == V_ALL && g_progs[i].used) top.push_back(i);
                if (g_view == V_CATS) box[catOf(g_progs[i])].push_back(i);
            }
            auto more = [](int a, int b) { return g_progs[a].used > g_progs[b].used; };
            std::stable_sort(top.begin(), top.end(), more);
            for (auto& b : box) std::stable_sort(b.begin(), b.end(), more);
            if (top.size() > (size_t)cols) top.resize(cols);
            if (g_view == V_ALL) std::stable_partition(cells.begin(), cells.end(), [](const Cell& c) { return letter(g_progs[c.prog]) == L"#"; });
        }
        sel = f.empty() || cells.empty() ? -1 : 0;
        scroll = 0;
    }
    void again() { const float at = scroll; build(); scroll = at; redraw(); }  // same place after a change
    void icon(Prog& p) { const int n = (int)roundf(40 * S); if (p.asked != n) { p.asked = n; p.icon.release(); p.mini.release(); p.small28.release(); deskAskIcon(g_msg, p.key, L"shell:AppsFolder\\" + p.id, n); } }
    void minis(Surf& s, const std::vector<int>& v, size_t from, float x, float y, float size) {  // four small icons in a plate
        roundRect(s, x, y, size, size, size * .28f, ink(.17f), ink(.1f));
        for (size_t k = 0; k < 4 && from + k < v.size(); k++) {
            Prog& p = g_progs[v[from + k]];
            icon(p);
            const float g = (size - 32) / 3;
            if (p.icon.p && !p.mini.p) p.mini = shrink(p.icon, (int)roundf(16 * S));
            if (p.mini.p) blit(s, p.mini, (int)roundf((x + g + (k % 2) * (16 + g)) * S), (int)roundf((y + g + (k / 2) * (16 + g)) * S), 1);
        }
    }
    void face(Surf& s, int i, float x, float y) {  // 40 x 40
        Prog& p = g_progs[i];
        icon(p);
        if (p.icon.p) blit(s, p.icon, (int)roundf(x * S), (int)roundf(y * S), 1);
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
    void line(Surf& s, int i, float x, float y) {  // an app on the list of all
        const float W = lineW();
        if ((y + LINE) * S < s.cy0 || y * S > s.cy1) return;
        if (zone(x, y, W, LINE, S_APP, i, SL_CARRY) || i == sel) roundRect(s, x + 2, y + 1, W - 4, LINE - 2, 11, plate(i == sel ? 2 : 1.3f));
        if (drag_ && held.id == S_APP && held.arg == i) return;
        Prog& p = g_progs[cells[i].prog];
        icon(p);
        if (p.icon.p && !p.small28.p) p.small28 = shrink(p.icon, (int)roundf(28 * S));
        if (p.small28.p) blit(s, p.small28, (int)roundf((x + 10) * S), (int)roundf((y + 7) * S), 1);
        else roundRect(s, x + 10, y + 7, 28, 28, 8, plate());
        text(s, p.name, x + 50, y + 12, W - 60, ink(.95f), font(13, 500));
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
            else if (i == g_view) roundRect(s, x, y + 3, W, 26, 13, { 0xFFFFFF, .26f });
            text(s, NAME[i], x, y + 8, W, lit ? Col{ 0xFFFFFF, 1 } : ink(i == g_view || h ? 1 : .7f), font(12.5f, i == g_view ? 700 : 500, AL_CENTER));
        }
    }
    int boxCols() const { return max(2, (int)((cols * CW + 12) / (BOX + 12))); }
    POINTFLOAT boxAt(int n) const {                // the n-th category, from the top of the list
        const int c = boxCols();
        const float g = min(40.f, (cols * CW - c * BOX) / (c - 1)), x = 16 + (cols * CW - c * BOX - (c - 1) * g) / 2;
        return { x + (n % c) * (BOX + g), (n / c) * BOXH };
    }
    void boxes(Surf& s, float& y) {
        int n = 0;
        for (int k = 0; k < K_COUNT; k++) {
            auto& b = box[k];
            if (b.empty()) continue;
            const float x = boxAt(n).x, t = y + boxAt(n).y;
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
        y += (n + boxCols() - 1) / boxCols() * BOXH;
    }
    void paint(Surf& s) override {
        for (int i = 0; i < 3; i++) zone(i == 2 ? w - 6 : 0, 0, i == 1 ? w : 6, i == 1 ? 7 : h, S_EDGE, i, SL_CARRY);  // left, top, right
        for (int i = 0; i < 2; i++) zone(i ? w - 20 : 0, 0, 20, 20, S_EDGE, 3 + i, SL_CARRY);  // the corners
        if (zone(w - 54, 16, 38, 38, S_SIZE, 0, SL_CARRY)) roundRect(s, w - 54, 16, 38, 38, 19, plate(1.6f));
        glassIcon(s, IC_SIZE, w - 45, 25, 20, ink(.85f));
        roundRect(s, 16, 16, w - 78, 38, 19, ink(.12f), ink(.12f));
        glassIcon(s, IC_SEARCH, 29, 26, 18, ink(.7f));
        const float tw = find.empty() ? 0 : textSize(find, w - 156, font(14, 500)).cx / S;
        text(s, find.empty() ? L"Type to search" : find, 56, 25, w - 136, ink(find.empty() ? .5f : 1), font(14, 500));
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
            y += 2;
        }
        gridTop = y + scroll - LIST;
        if (cats) boxes(s, y);
        const float all = place();
        const bool names = asList();
        for (int i = 0; i < (int)cells.size(); i++) {
            const float x = spot[i].x, cy = y + spot[i].y;
            if (names) {
                if (!i || letter(g_progs[cells[i].prog]) != letter(g_progs[cells[i - 1].prog])) text(s, letter(g_progs[cells[i].prog]), 28, cy - 21, 60, ink(.7f), font(13, 700));
                line(s, i, x, cy);
                continue;
            }
            cell(s, cells[i], x, cy, S_APP, i, i == sel || (drag_ && i == join));
            if (drag_ && i == gap) roundRect(s, x - 1.5f, cy + 8, 3, CH - 20, 1.5f, { 0x0A84FF, 1 });
        }
        if (drag_ && gap == (int)cells.size() && gap) roundRect(s, spot[gap - 1].x + CW - 1.5f, y + spot[gap - 1].y + 8, 3, CH - 20, 1.5f, { 0x0A84FF, 1 });
        y += all;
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
            const float fw = min(330.f, w - 172);
            const bool hh = zone(16, by, fw, 38, S_FIND);
            roundRect(s, 16, by, fw, 38, 13, plate(hh ? 1.7f : 1));
            glassIcon(s, IC_SEARCH, 28, by + 11, 16, ink(.8f));
            text(s, L"Search files for \"" + find + L"\"", 52, by + 11, fw - 48, ink(), font(12.5f, 500));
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
        if (held.id == S_SIZE || held.id == S_EDGE) { sizing(x, y, how); return; }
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
            const int n = (int)cells.size(), col = max(0, min(cols - 1, (int)floorf(gx))), i = max(0, (int)floorf(gy)) * cols + col;
            const float f = gx - col;
            if (i >= n) gap = n;
            else if (home && what.prog >= 0 && cells[i].entry != what.entry && f > .24f && f < .76f) join = i;
            else gap = i + (f > .5f);
        } else if (list && plain && g_view == V_CATS) {
            int n = 0;
            for (int k = 0; k < K_COUNT; k++) if (!box[k].empty()) { const float bx = boxAt(n).x, t = LIST - scroll + boxAt(n).y; n++; if (x >= bx && x < bx + BOX && y >= t && y < t + BOX) onCat = k; }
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
        if (id == S_SIZE) {
            static const struct { const wchar_t* name; int c, hi; } SIZES[] = { { L"Small", 5, 520 }, { L"Medium", 6, 620 }, { L"Large", 8, 760 }, { L"Extra Large", 10, 900 } };
            std::vector<MenuItem> m;
            for (int i = 0; i < 4; i++) m.push_back({ i + 1, SIZES[i].name, L"", false, SIZES[i].c == g_cols && SIZES[i].hi == g_high });
            m.push_back({}); m.push_back({ 9, L"Or drag an edge of Start", L"", true });
            RECT r;
            GetWindowRect(wnd, &r);
            const int c = glassMenu(m, { r.right - (int)((PANE_EDGE + 200) * S), r.top + (int)((PANE_EDGE + 58) * S) });
            if (menuGone() || c < 1 || c > 4) return;
            resize(SIZES[c - 1].c, SIZES[c - 1].hi);
        }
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
        if ((k != VK_RIGHT && k != VK_LEFT && k != VK_DOWN && k != VK_UP) || cells.empty()) return false;
        place();
        if (sel < 0 || sel >= (int)cells.size()) sel = 0;
        else if (k == VK_RIGHT || k == VK_LEFT) sel = max(0, min((int)cells.size() - 1, sel + (k == VK_RIGHT ? 1 : -1)));
        else {                                     // the nearest one on the next line
            int best = -1;
            const POINTFLOAT a = spot[sel];
            for (int i = 0; i < (int)spot.size(); i++) {
                const float d = k == VK_DOWN ? spot[i].y - a.y : a.y - spot[i].y;
                if (d < 1) continue;
                const float b = best < 0 ? 1e9f : fabsf(spot[best].y - a.y);
                if (d < b - .5f || (d < b + .5f && fabsf(spot[i].x - a.x) < fabsf(spot[best].x - a.x))) best = i;
            }
            if (best >= 0) sel = best;
        }
        const float y = gridTop + spot[sel].y, room = h - 60 - LIST, CH = asList() ? LINE : Start::CH;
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
    case WM_P_RADIO: g_radio = *(Radios*)l; delete (Radios*)l; if (g_quick.busyWifi) thread(wlanThread); if (g_quick.busyBt) thread(btThread); g_quick.busyWifi = g_quick.busyBt = false; g_quick.redraw(); return 0;
    case WM_P_WLAN: g_wlan = *(Wlan*)l; delete (Wlan*)l; if (g_wlan.tried) g_quick.joined(!g_wlan.failed); g_quick.redraw(); return 0;
    case WM_P_PLACE: { const bool ok = *(bool*)l; delete (bool*)l; g_quick.place(ok); return 0; }
    case WM_P_BT: { auto* v = (Paired*)l; g_bt = v->list; if (v->tried) g_quick.linked(!v->failed); delete v; g_quick.redraw(); return 0; }
    case WM_P_NEAR: InterlockedExchange(&g_near.told, 0); if (g_quick.wnd && g_quick.page == Quick::P_BT && g_quick.hot.id != Quick::Q_ROW) g_quick.redraw(); return 0;  // lines do not jump away under the mouse
    case WM_P_LIGHT: {
        auto* v = (std::vector<Light>*)l;
        const int was = Quick::lights();
        if (!g_writing && !g_quick.held.id) g_light = *v;
        delete v;
        if (g_quick.wnd && was != Quick::lights() && g_quick.page == Quick::P_MAIN) g_quick.lay();  // other pieces
        else g_quick.redraw();
        return 0;
    }
    case WM_P_APPS: {
        auto* v = (std::vector<Prog>*)l;
        bool same = v->size() == g_progs.size();
        for (size_t i = 0; same && i < v->size(); i++) same = (*v)[i].id == g_progs[i].id && (*v)[i].name == g_progs[i].name && (*v)[i].used == g_progs[i].used;
        if (!same) {
            for (auto& n : *v) { n.key = g_progKey++; for (auto& o : g_progs) if (o.id == n.id) { n.icon = o.icon; n.mini = o.mini; n.small28 = o.small28; n.key = o.key; n.asked = o.asked; o.icon = o.mini = o.small28 = Surf(); break; } }
            for (auto& o : g_progs) { o.icon.release(); o.mini.release(); o.small28.release(); }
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
        for (auto& p : g_progs) if (p.key == r->id && p.asked == r->size) { p.icon.release(); p.mini.release(); p.small28.release(); p.icon = r->img; r->img = Surf(); glassEdge(p.icon); SetTimer(h, 1, 15, 0); break; }  // several at once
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

ULONGLONG panelStartShut() { return g_start.closedAt; }
HWND panelWindow() { return g_start.wnd ? g_start.wnd : g_quick.wnd ? g_quick.wnd : g_cal.wnd ? g_cal.wnd : g_trayPane.wnd; }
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
bool panelRun(const wstr& name) {
    const wstr n = lower(name);
    if (n.empty()) return false;
    const Prog* best = 0;
    for (auto& p : g_progs) if (p.low == n) { best = &p; break; } else if (!best && n.size() > 3 && p.low.compare(0, n.size(), n) == 0) best = &p;
    if (!best) return false;
    deskOpen(L"shell:AppsFolder\\" + best->id, 0);
    return true;
}
