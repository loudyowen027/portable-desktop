// Portable Desktop - start with Windows. The apps in the startup list of Windows wait for each other, which can take minutes. A task
// of the Task Scheduler that belongs to this user starts right at sign-in and needs no administrator rights. Where a task is not
// allowed, the startup list is still used.
#include "app.h"
#include "dock.h"
#include "tray.h"
#include <ole2.h>
#include <oleauto.h>
#include <taskschd.h>
#include <sddl.h>

static const wchar_t RUN[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", OKAY[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";

struct Bstr {
    BSTR s;
    Bstr(const wstr& t = L"") : s(SYS("oleaut32.dll", SysAllocString)(t.c_str())) {}
    ~Bstr() { SYS("oleaut32.dll", SysFreeString)(s); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    BSTR* out() { SYS("oleaut32.dll", SysFreeString)(s); s = 0; return &s; }
    wstr str() const { return s ? s : L""; }
};
static wstr ownExe() { wchar_t p[MAX_PATH] = L""; GetModuleFileNameW(0, p, MAX_PATH); return p; }
static wstr swapAll(wstr s, const wchar_t* a, const wchar_t* b) {
    for (size_t i = 0; (i = s.find(a, i)) != wstr::npos; i += wcslen(b)) s.replace(i, wcslen(a), b);
    return s;
}
static wstr toXml(const wstr& s) { return swapAll(swapAll(swapAll(s, L"&", L"&amp;"), L"<", L"&lt;"), L">", L"&gt;"); }
static wstr fromXml(const wstr& s) { return swapAll(swapAll(swapAll(swapAll(swapAll(s, L"&lt;", L"<"), L"&gt;", L">"), L"&apos;", L"'"), L"&quot;", L"\""), L"&amp;", L"&"); }

static wstr userSid() {
    wstr o;
    auto open = SYS("advapi32.dll", OpenProcessToken); auto info = SYS("advapi32.dll", GetTokenInformation); auto text = SYS("advapi32.dll", ConvertSidToStringSidW);
    HANDLE t = 0;
    if (!open || !info || !text || !open(GetCurrentProcess(), TOKEN_QUERY, &t)) return o;
    alignas(8) BYTE b[256];
    DWORD n = 0;
    LPWSTR s = 0;
    if (info(t, TokenUser, b, sizeof b, &n) && text(((TOKEN_USER*)b)->User.Sid, &s)) { o = s; LocalFree(s); }
    CloseHandle(t);
    return o;
}

// The task of this user. The name has the user in it, because all users of a PC share one list.
struct Tasks {
    ITaskService* svc = 0;
    ITaskFolder* dir = 0;
    HRESULT com;
    wstr sid = userSid();
    Tasks() {
        com = SYS("ole32.dll", CoInitializeEx)(0, COINIT_APARTMENTTHREADED);
        VARIANT none = {};
        if (sid.empty() || FAILED(SYS("ole32.dll", CoCreateInstance)(__uuidof(TaskScheduler), 0, CLSCTX_INPROC_SERVER, __uuidof(ITaskService), (void**)&svc)) || !svc) return;
        if (FAILED(svc->Connect(none, none, none, none)) || FAILED(svc->GetFolder(Bstr(L"\\").s, &dir))) dir = 0;
    }
    ~Tasks() {
        if (dir) dir->Release();
        if (svc) svc->Release();
        if (SUCCEEDED(com)) SYS("ole32.dll", CoUninitialize)();
    }
    wstr name() const { return APP_ID L" " + sid; }
    bool get(bool& on, wstr& exe) {  // false = there is no task
        IRegisteredTask* t = 0;
        if (!dir || FAILED(dir->GetTask(Bstr(name()).s, &t)) || !t) return false;
        VARIANT_BOOL e = VARIANT_FALSE;
        Bstr x;
        t->get_Enabled(&e);
        t->get_Xml(x.out());
        t->Release();
        on = e != VARIANT_FALSE;
        const wstr s = x.str();
        size_t a = s.find(L"<Command>"), b = s.find(L"</Command>");
        exe = a == wstr::npos || b == wstr::npos ? L"" : swapAll(fromXml(s.substr(a + 9, b - a - 9)), L"\"", L"");
        return true;
    }
    bool set(const wstr& exe) {
        if (!dir) return false;
        // Priority 4 = that of a normal app; tasks are slower by default, and so would be all apps opened from the dock.
        const wstr x = L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\"><RegistrationInfo><Description>Starts Portable Desktop when you sign in. Turn it off in the settings of the app: Start with Windows.</Description></RegistrationInfo>"
            L"<Triggers><LogonTrigger><UserId>" + sid + L"</UserId></LogonTrigger></Triggers>"
            L"<Principals><Principal id=\"Author\"><UserId>" + sid + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>LeastPrivilege</RunLevel></Principal></Principals>"
            L"<Settings><MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>"
            L"<AllowHardTerminate>false</AllowHardTerminate><IdleSettings><StopOnIdleEnd>false</StopOnIdleEnd><RestartOnIdle>false</RestartOnIdle></IdleSettings><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority></Settings>"
            L"<Actions Context=\"Author\"><Exec><Command>\"" + toXml(exe) + L"\"</Command><Arguments>--desktop</Arguments></Exec></Actions></Task>";
        VARIANT none = {};
        IRegisteredTask* t = 0;
        const HRESULT r = dir->RegisterTask(Bstr(name()).s, Bstr(x).s, TASK_CREATE_OR_UPDATE, none, none, TASK_LOGON_INTERACTIVE_TOKEN, none, &t);
        if (t) t->Release();
        return SUCCEEDED(r);
    }
    void remove() { if (dir) dir->DeleteTask(Bstr(name()).s, 0); }
};

static bool listed(wstr* exe) {  // in the startup list, and not switched off in Task Manager
    auto get = SYS("advapi32.dll", RegGetValueW);
    wchar_t c[MAX_PATH + 40] = L"";
    DWORD z = sizeof c;
    if (!get || get(HKEY_CURRENT_USER, RUN, APP_ID, RRF_RT_REG_SZ, 0, c, &z) != ERROR_SUCCESS) return false;
    if (exe) { const wstr s = c; size_t e = s.find(L'"', 1); *exe = s[0] == L'"' && e != wstr::npos ? s.substr(1, e - 1) : L""; }
    BYTE b[64] = {};
    DWORD n = sizeof b;
    return get(HKEY_CURRENT_USER, OKAY, APP_ID, RRF_RT_REG_BINARY, 0, b, &n) != ERROR_SUCCESS || !(b[0] & 1);  // odd = switched off
}
static void unlist() {
    if (auto del = SYS("advapi32.dll", RegDeleteKeyValueW)) { del(HKEY_CURRENT_USER, OKAY, APP_ID); del(HKEY_CURRENT_USER, RUN, APP_ID); }
}

bool startupOn() {
    bool on = false;
    wstr exe;
    if (Tasks().get(on, exe) && on) return true;
    return listed(0);
}
void startupSet(bool on) {
    Tasks t;
    unlist();
    if (!on) { t.remove(); return; }
    const wstr exe = ownExe();
    if (t.set(exe)) return;
    const wstr c = L"\"" + exe + L"\" --desktop";
    if (auto set = SYS("advapi32.dll", RegSetKeyValueW)) set(HKEY_CURRENT_USER, RUN, APP_ID, REG_SZ, c.c_str(), (DWORD)(c.size() + 1) * 2);
}

static DWORD WINAPI keepThread(void*) {
    auto there = [](const wstr& f) { return !f.empty() && GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES; };
    Tasks t;
    bool on = false;
    wstr exe;
    if (t.get(on, exe)) { if (on && !there(exe)) t.set(ownExe()); return 0; }  // the app was moved to another folder
    if (listed(&exe) && t.set(there(exe) ? exe : ownExe())) unlist();          // from a version before 3.13
    return 0;
}
void startupKeep() { if (HANDLE h = CreateThread(0, 0, keepThread, 0, 0, 0)) CloseHandle(h); }

// At sign-in this app can be faster than Windows. The taskbar has to be there first: Explorer looks for one when it starts, and must not find our stand-in.
void startupWait() {
    for (int i = 0; i < 1200 && !(trayReal() && GetShellWindow()); i++) Sleep(50);
}
