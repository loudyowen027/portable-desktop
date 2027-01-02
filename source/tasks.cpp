#include "tasks.h"
#include "glass.h"
#include "desk.h"
#include <winternl.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <algorithm>
#include <map>
using std::min; using std::max;

// ================================================================ measuring, on its own thread while the window is open
struct TaskRaw {                       // one process as NtQuerySystemInformation tells it
    ULONG next, threads; LARGE_INTEGER own; ULONG faults0, high; ULONGLONG cycles; LARGE_INTEGER born, user, kernel;
    UNICODE_STRING name; LONG prio; HANDLE pid, parent; ULONG handles, session; ULONG_PTR key;
    SIZE_T peakVirt, virt; ULONG faults; SIZE_T peakSet, set, a, b, c, d, page, peakPage, priv;
    LARGE_INTEGER readOps, writeOps, otherOps, read, write, other;
};
struct TaskPid { DWORD pid; LONGLONG born; };
struct TaskRow { wstr key, name, path; float cpu = 0; double mem = 0, io = 0; std::vector<TaskPid> pids; };
enum { TM_CPU, TM_MEM, TM_DISK, TM_NET, TM_GPU, TM_KINDS };
enum { TM_PAST = 60 };
struct TaskShot {
    std::vector<TaskRow> rows;
    std::vector<float> past[TM_KINDS]; // percent; the network: bytes a second
    double used = 0, total = 0, diskIo = 0, netIn = 0, netOut = 0;
    int procs = 0, threads = 0, cores = 1;
    bool has[TM_KINDS] = { true, true, false, false, false };
    unsigned seq = 0;
};
static SRWLOCK g_taskLock = SRWLOCK_INIT;
static TaskShot g_shot;
static volatile LONG g_taskTurn = 0;   // another number: the thread of before ends

static wstr taskPath(DWORD pid) {
    wstr o;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t b[1024]; DWORD n = 1024;
        if (QueryFullProcessImageNameW(h, 0, b, &n)) o.assign(b, n);
        CloseHandle(h);
    }
    return o;
}
static wstr taskTitle(const wstr& path) {  // "Firefox" instead of firefox.exe
    auto size = SYS("version.dll", GetFileVersionInfoSizeW); auto get = SYS("version.dll", GetFileVersionInfoW); auto ask = SYS("version.dll", VerQueryValueW);
    if (path.empty() || !size || !get || !ask) return L"";
    DWORD z = 0; const DWORD n = size(path.c_str(), &z);
    if (!n) return L"";
    std::vector<BYTE> b(n);
    struct { WORD lang, page; } *t = 0; UINT k = 0; wchar_t* v = 0;
    if (!get(path.c_str(), 0, n, b.data()) || !ask(b.data(), L"\\VarFileInfo\\Translation", (void**)&t, &k) || k < 4) return L"";
    wchar_t q[80];
    swprintf(q, 80, L"\\StringFileInfo\\%04x%04x\\FileDescription", t->lang, t->page);
    if (!ask(b.data(), q, (void**)&v, &k) || !k || !v) return L"";
    wstr o(v, wcsnlen(v, k));
    while (!o.empty() && o.back() == L' ') o.pop_back();
    return o;
}
struct TaskGauge {                     // the counters Windows keeps itself
    PDH_HQUERY q = 0; PDH_HCOUNTER idle = 0, io = 0, in = 0, out = 0, gpu = 0;
    void open() {
        auto o = SYS("pdh.dll", PdhOpenQueryW); auto add = SYS("pdh.dll", PdhAddEnglishCounterW); auto go = SYS("pdh.dll", PdhCollectQueryData);
        if (!o || !add || !go || o(0, 0, &q)) { q = 0; return; }
        auto one = [&](const wchar_t* p, PDH_HCOUNTER& c) { if (add(q, p, 0, &c)) c = 0; };
        one(L"\\PhysicalDisk(_Total)\\% Idle Time", idle);
        one(L"\\PhysicalDisk(_Total)\\Disk Bytes/sec", io);
        one(L"\\Network Interface(*)\\Bytes Received/sec", in);
        one(L"\\Network Interface(*)\\Bytes Sent/sec", out);
        one(L"\\GPU Engine(*)\\Utilization Percentage", gpu);
        go(q);
    }
    void close() { if (q) if (auto f = SYS("pdh.dll", PdhCloseQuery)) f(q); q = 0; }
    bool collect() { auto f = SYS("pdh.dll", PdhCollectQueryData); return q && f && !f(q); }
    static bool value(PDH_HCOUNTER c, double& v) {
        auto f = SYS("pdh.dll", PdhGetFormattedCounterValue);
        PDH_FMT_COUNTERVALUE x;
        if (!c || !f || f(c, PDH_FMT_DOUBLE, 0, &x)) return false;
        v = x.doubleValue;
        return true;
    }
    template <class F> static bool each(PDH_HCOUNTER c, F use) {
        auto f = SYS("pdh.dll", PdhGetFormattedCounterArrayW);
        DWORD n = 0, k = 0;
        if (!c || !f || f(c, PDH_FMT_DOUBLE, &n, &k, 0) != (PDH_STATUS)PDH_MORE_DATA || !n) return false;
        std::vector<BYTE> b(n);
        auto* a = (PDH_FMT_COUNTERVALUE_ITEM_W*)b.data();
        if (f(c, PDH_FMT_DOUBLE, &n, &k, a)) return false;
        for (DWORD i = 0; i < k; i++) if (a[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || a[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA) use(a[i].szName, a[i].FmtValue.doubleValue);
        return true;
    }
};
static DWORD WINAPI taskThread(void* turn) {
    typedef LONG(NTAPI * Ask)(int, void*, ULONG, ULONG*);
    const Ask ask = (Ask)sysProc(L"ntdll.dll", "NtQuerySystemInformation");
    struct Was { LONGLONG born, cpu, io; };
    std::map<DWORD, Was> was;
    std::map<DWORD, std::pair<LONGLONG, wstr>> paths;
    std::map<wstr, wstr> titles;
    std::vector<BYTE> buf(1 << 20);
    SYSTEM_INFO si; GetSystemInfo(&si);
    ULONGLONG idle0 = 0, all0 = 0;
    LARGE_INTEGER hz, t0 = {}, t; QueryPerformanceFrequency(&hz);
    TaskGauge g; g.open();
    for (bool first = true; (LONG)(LONG_PTR)turn == g_taskTurn; first = false) {
        TaskShot n;
        n.cores = (int)max(1ul, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
        ULONG need = 0; LONG r = -1;
        for (int i = 0; ask && i < 6 && (r = ask(5, buf.data(), (ULONG)buf.size(), &need)) == (LONG)0xC0000004; i++) buf.resize(need + (256 << 10));
        QueryPerformanceCounter(&t);
        const double sec = max(.05, (double)(t.QuadPart - t0.QuadPart) / hz.QuadPart);
        t0 = t;
        std::map<wstr, TaskRow> rows;
        std::map<DWORD, Was> now;
        if (r >= 0) for (BYTE* p = buf.data();;) {
            const TaskRaw& x = *(TaskRaw*)p;
            const DWORD pid = (DWORD)(ULONG_PTR)x.pid;
            if (pid) {
                n.procs++; n.threads += x.threads;
                wstr file = x.name.Buffer ? wstr(x.name.Buffer, x.name.Length / 2) : L"System", key = file;
                CharLowerBuffW(&key[0], (DWORD)key.size());
                const Was w = { x.born.QuadPart, x.user.QuadPart + x.kernel.QuadPart, x.read.QuadPart + x.write.QuadPart };
                now[pid] = w;
                TaskRow& o = rows[key];
                auto old = was.find(pid);
                if (old != was.end() && old->second.born == w.born) {
                    o.cpu += (float)((w.cpu - old->second.cpu) / 1e7 / sec / n.cores * 100);
                    o.io += max(0., (w.io - old->second.io) / sec);
                }
                o.mem += (double)x.own.QuadPart;
                o.pids.push_back({ pid, w.born });
                if (o.path.empty()) {
                    auto& c = paths[pid];
                    if (c.first != w.born || c.second.empty()) c = { w.born, taskPath(pid) };
                    o.path = c.second;
                }
                if (o.key.empty()) { o.key = key; o.name = file; }
            }
            if (!x.next) break;
            p += x.next;
        }
        was.swap(now);
        for (auto i = paths.begin(); i != paths.end();) if (was.count(i->first)) ++i; else i = paths.erase(i);
        for (auto& i : rows) {
            TaskRow& o = i.second;
            if (!o.path.empty()) {
                auto f = titles.find(o.path);
                if (f == titles.end()) f = titles.emplace(o.path, taskTitle(o.path)).first;
                if (!f->second.empty()) o.name = f->second;
            }
            if (o.name.size() > 4 && !_wcsicmp(o.name.c_str() + o.name.size() - 4, L".exe")) o.name.resize(o.name.size() - 4);
            o.cpu = min(100.f, o.cpu);
            n.rows.push_back(std::move(o));
        }
        FILETIME a, b, c;
        auto big = [](const FILETIME& f) { return (ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime; };
        float v[TM_KINDS] = {};
        if (GetSystemTimes(&a, &b, &c)) {  // the kernel time holds the idle time too
            const ULONGLONG idle = big(a), all = big(b) + big(c);
            if (!first && all > all0) v[TM_CPU] = 100 * (1 - (float)(idle - idle0) / (all - all0));
            idle0 = idle; all0 = all;
        }
        MEMORYSTATUSEX m = { sizeof m };
        GlobalMemoryStatusEx(&m);
        n.total = (double)m.ullTotalPhys; n.used = n.total - m.ullAvailPhys;
        v[TM_MEM] = (float)(n.used / max(1., n.total) * 100);
        if (!first && g.collect()) {
            double d = 0;
            if ((n.has[TM_DISK] = TaskGauge::value(g.idle, d))) v[TM_DISK] = (float)(100 - d);
            TaskGauge::value(g.io, n.diskIo);
            n.has[TM_NET] = TaskGauge::each(g.in, [&](const wchar_t*, double x) { n.netIn += x; });
            TaskGauge::each(g.out, [&](const wchar_t*, double x) { n.netOut += x; });
            v[TM_NET] = (float)(n.netIn + n.netOut);
            std::map<wstr, double> engine;  // all processes on the same part of the same card; the busiest part counts, as in Windows
            n.has[TM_GPU] = TaskGauge::each(g.gpu, [&](const wchar_t* s, double x) { if (const wchar_t* e = wcsstr(s, L"luid_")) engine[e] += x; });
            for (auto& e : engine) v[TM_GPU] = max(v[TM_GPU], (float)e.second);
        }
        if ((LONG)(LONG_PTR)turn != g_taskTurn) break;
        AcquireSRWLockExclusive(&g_taskLock);
        for (int k = 0; k < TM_KINDS; k++) {
            n.past[k].swap(g_shot.past[k]);
            if (first) { n.past[k].clear(); continue; }
            n.past[k].push_back(k == TM_NET ? max(0.f, v[k]) : max(0.f, min(100.f, v[k])));
            if (n.past[k].size() > TM_PAST) n.past[k].erase(n.past[k].begin());
        }
        n.seq = g_shot.seq + 1;
        std::swap(g_shot, n);
        ReleaseSRWLockExclusive(&g_taskLock);
        for (int i = 0; i < (first ? 4 : 10) && (LONG)(LONG_PTR)turn == g_taskTurn; i++) Sleep(100);
    }
    g.close();
    return 0;
}

// ================================================================ ending
enum { TE_DONE, TE_DENIED, TE_KEEP };
static bool taskNeeded(const wstr& key) {  // without these Windows stops or signs out
    static const wchar_t* N[] = { L"system", L"registry", L"secure system", L"memory compression", L"smss.exe", L"csrss.exe", L"wininit.exe", L"winlogon.exe", L"services.exe", L"lsass.exe", L"lsaiso.exe", L"svchost.exe", L"dwm.exe", L"fontdrvhost.exe", L"sihost.exe" };
    for (auto n : N) if (key == n) return true;
    return false;
}
static int taskEnd(const TaskRow& r) {
    if (taskNeeded(r.key)) return TE_KEEP;
    int o = TE_DONE;
    for (auto& p : r.pids) if (p.pid == GetCurrentProcessId()) return TE_KEEP;
    for (auto& p : r.pids) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
        if (!h) { if (GetLastError() == ERROR_ACCESS_DENIED) o = TE_DENIED; continue; }  // otherwise it is gone already
        FILETIME a, b, c, d; BOOL crit = FALSE;
        auto f = SYS("kernel32.dll", IsProcessCritical);
        // the number may belong to another process by now
        const bool same = GetProcessTimes(h, &a, &b, &c, &d) && (LONGLONG)((ULONGLONG)a.dwHighDateTime << 32 | a.dwLowDateTime) == p.born;
        if (same && f && f(h, &crit) && crit) o = TE_KEEP;
        else if (same && !TerminateProcess(h, 1) && WaitForSingleObject(h, 0) != WAIT_OBJECT_0) o = TE_DENIED;
        CloseHandle(h);
    }
    return o;
}

// ================================================================ the window
static wstr taskSize(double b) {
    wchar_t t[40];
    if (b >= 1024. * 1024 * 1024) swprintf(t, 40, L"%.1f GB", b / 1073741824);
    else if (b >= 1024. * 1024 * 99.95) swprintf(t, 40, L"%.0f MB", b / 1048576);
    else if (b >= 1024. * 1024 * .05) swprintf(t, 40, L"%.1f MB", b / 1048576);
    else swprintf(t, 40, L"%.0f KB", b / 1024);
    return t;
}
static wstr taskPart(float p) { wchar_t t[20]; swprintf(t, 20, p >= 99.95f || p == 0 ? L"%.0f%%" : L"%.1f%%", p); return t; }

struct TaskWin : Pane {
    enum { T_MOVE = 1, T_TAB, T_CLOSE, T_ROW, T_SORT, T_END, T_WINDOWS, T_BOOT, T_KIND, T_CLEAR, T_TYPE, T_GLASS, T_EDGE, T_LOOK };
    static constexpr float MINW = 720, MINH = 460;
    int shown() const { return (int)((h - 180) / 34); }  // rows there is room for
    TaskShot d;
    std::vector<int> list;             // rows of d, filtered and sorted
    std::map<wstr, Surf> icons;
    std::vector<wstr> asked;
    Field box;                         // the search
    wstr &find = box.t, chosen, sure, note, file;
    float wide = 760, high = 560, clear = .05f;  // as the user left it; clear 0..1 = how much is seen through it
    bool slider = false;               // that is only there when it was asked for
    bool again = false;                // it only gets another size
    RECT want = {};
    int edge = 0;
        // sure = asked once whether this one should end
    ULONGLONG noteAt = 0;
    int tab = 0, sort = 1, top = 0, kind = 0, spin = 0;
    bool down = true, moving = false;
    float gx = 0, gy = 0;

    static TextOpt font(float size, int weight = 400, int align = AL_LEFT) { TextOpt o; o.size = size; o.weight = weight; o.align = align; return o; }
    void open(POINT p) {
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
        const float W = max(MINW, min(wide, (mi.rcWork.right - mi.rcWork.left) / S - 24)), H = max(MINH, min(high, (mi.rcWork.bottom - mi.rcWork.top) / S - 24));
        solid = .97f * (1 - clear);
        box.clear(); box.on = false; edge = 0; chosen.clear(); sure.clear(); note.clear(); top = spin = 0; moving = slider = false;
        if (!show(W, H, (int)((mi.rcMonitor.left + mi.rcMonitor.right - W * S) / 2), (int)((mi.rcMonitor.top + mi.rcMonitor.bottom - H * S) / 2), 20, true)) return;
        const LONG turn = InterlockedIncrement(&g_taskTurn);
        if (HANDLE h = CreateThread(0, 0, taskThread, (void*)(LONG_PTR)turn, 0, 0)) CloseHandle(h);
    }
    void save() { if (!file.empty()) writeFile(file, "width=" + std::to_string((int)wide) + "\nheight=" + std::to_string((int)high) + "\nglass=" + std::to_string((int)(clear * 100 + .5f)) + "\n"); }
    void load(const wstr& f) {
        file = f;
        const std::string s = readFile(f);
        auto get = [&](const char* k, float& v, int lo, int hi) { const size_t p = s.find(k); if (p != std::string::npos) v = (float)max(lo, min(hi, atoi(s.c_str() + p + strlen(k)))); };
        float c = clear * 100;
        get("width=", wide, (int)MINW, 6000); get("height=", high, (int)MINH, 4000); get("glass=", c, 0, 100);
        clear = c / 100;
    }
    void closed() override {
        if (again) return;
        edge = 0;
        InterlockedIncrement(&g_taskTurn);
        for (auto& i : icons) i.second.release();
        icons.clear(); asked.clear(); d = TaskShot(); list.clear();
    }
    bool stays() override { return true; }  // it is looked at beside other apps
    void watch() override { KillTimer(wnd, 3); }
    void say(const wstr& t) { note = t; noteAt = GetTickCount64(); }
    void arrange() {
        list.clear();
        wstr f = find;
        if (!f.empty()) CharLowerBuffW(&f[0], (DWORD)f.size());
        for (int i = 0; i < (int)d.rows.size(); i++) {
            wstr n = d.rows[i].name;
            if (!n.empty()) CharLowerBuffW(&n[0], (DWORD)n.size());
            if (f.empty() || n.find(f) != wstr::npos || d.rows[i].key.find(f) != wstr::npos) list.push_back(i);
        }
        std::sort(list.begin(), list.end(), [&](int i, int j) {
            const TaskRow &a = d.rows[i], &b = d.rows[j];
            if (sort) {
                const double x = sort == 1 ? a.cpu : sort == 2 ? a.mem : a.io, y = sort == 1 ? b.cpu : sort == 2 ? b.mem : b.io;
                if (x != y) return down ? x > y : x < y;
                return a.key < b.key;
            }
            const int c = _wcsicmp(a.name.c_str(), b.name.c_str());
            return c ? (down ? c > 0 : c < 0) : a.key < b.key;
        });
        top = max(0, min(top, (int)list.size() - shown()));
    }
    const TaskRow* row() const { for (auto& r : d.rows) if (r.key == chosen) return &r; return 0; }
    void tick() override {
        AcquireSRWLockShared(&g_taskLock);
        const bool fresh = g_shot.seq != d.seq;
        if (fresh) d = g_shot;
        ReleaseSRWLockShared(&g_taskLock);
        if (!note.empty() && GetTickCount64() - noteAt > 7000) { note.clear(); redraw(); }
        box.lit = !box.lit;
        if (!fresh) { if (!tab && (box.on || !find.empty())) redraw(); return; }
        if (!chosen.empty() && !row()) { chosen.clear(); sure.clear(); }
        arrange();
        redraw();
    }
    void paint(Surf& s) override {
        zone(0, 0, w, 54, T_MOVE, 0, SL_CARRY);
        text(s, L"Task Manager", 22, 17, 180, ink(), font(16, 600));
        static const wchar_t* TAB[] = { L"Processes", L"Performance" };
        roundRect(s, 250, 13, 232, 30, 15, plate(.7f));
        slide(s, 252.f + tab * 114, 15, 114, 26, 13, plate(1.5f));
        for (int i = 0; i < 2; i++) {
            zone(252.f + i * 114, 15, 114, 26, T_TAB, i);
            text(s, TAB[i], 252.f + i * 114, 19.5f, 114, ink(i == tab ? 1 : .75f), font(12.5f, 600, AL_CENTER));
        }
        if (slider) {                      // how much is seen through it: a capsule like the one of the tabs
            const float x = w - 220, t = x + 40, W = 76, k = t + 9 + (W - 18) * clear;
            roundRect(s, x, 13, 164, 30, 15, plate(.7f));
            circle(s, x + 20, 28, 6.5f, 1.4f, ink(.8f));            // half full
            s.clip(x + 20, 20, 8, 16); circle(s, x + 20, 28, 6.5f, 0, ink(.8f)); s.unclip();
            if (zone(x, 13, 36, 30, T_LOOK)) lens(s, x + 5, 13, 30, 30, 15);
            const bool on = zone(t, 13, W, 30, T_GLASS, 0, SL_RIGHT) || held.id == T_GLASS;
            roundRect(s, t, 26, W, 4, 2, ink(.2f));
            roundRect(s, t, 26, k - t, 4, 2, ink(.85f));
            softShadow(s, k - 9, 22.5f, 18, 12, 6, 4, .35f);
            roundRect(s, k - 9, 22, 18, 12, 6, { 0xFFFFFF, 1 });
            text(s, std::to_wstring((int)(clear * 100 + .5f)) + L"%", x + 118, 20, 36, ink(.85f), font(12, 600, AL_RIGHT));
            if (on) tip(L"See-through", x + 82, 48, 90, 24);
        }
        else {
            if (zone(w - 84, 13, 30, 30, T_LOOK)) { lens(s, w - 84, 13, 30, 30, 15); tip(L"Glass", w - 69, 48, 50, 24); }
            circle(s, w - 69, 28, 6.5f, 1.4f, ink()); s.clip(w - 69, 20, 8, 16); circle(s, w - 69, 28, 6.5f, 0, ink()); s.unclip();
        }
        if (zone(w - 46, 13, 30, 30, T_CLOSE)) lens(s, w - 46, 13, 30, 30, 15);
        glassIcon(s, IC_CLOSE, w - 38, 21, 14, ink());
        if (tab) performance(s); else processes(s);
        // the lower edge
        fillRect(s, 18, h - 52, w - 36, 1, ink(.12f));
        float x = 18;
        auto button = [&](const wchar_t* t, float bw, int id, bool can, bool red) {
            const bool on = can && zone(x, h - 42, bw, 30, id);
            roundRect(s, x, h - 42, bw, 30, 15, red ? Col{ 0xE5484D, .9f } : plate(can ? 1 : .5f));
            if (on) lens(s, x, h - 42, bw, 30, 15);
            text(s, t, x, h - 35.5f, bw, ink(can ? 1 : .4f), font(12.5f, 600, AL_CENTER));
            x += bw + 8;
        };
        if (!tab) {
            const TaskRow* r = row();
            const bool ask = r && sure == r->key;
            button(ask ? L"End It Now" : L"End Task", 104, T_END, r != 0, ask);
        }
        const float from = x + 6;
        x = w - 18 - 168 - 8 - 118;
        wstr t = note;
        if (t.empty() && !tab) t = std::to_wstring(d.procs) + L" processes";
        text(s, t, from, h - 35, x - from - 10, ink(.8f), font(12));
        button(L"Startup Apps", 118, T_BOOT, true, false);
        button(L"Windows Task Manager", 168, T_WINDOWS, true, false);
        zone(0, 0, 6, h, T_EDGE, 1, SL_CARRY); zone(w - 6, 0, 6, h, T_EDGE, 2, SL_CARRY); zone(0, 0, w, 6, T_EDGE, 4, SL_CARRY); zone(0, h - 7, w, 7, T_EDGE, 8, SL_CARRY);
        for (int i = 0; i < 4; i++) zone(i & 1 ? w - 16 : 0, i & 2 ? h - 16 : 0, 16, 16, T_EDGE, (i & 1 ? 2 : 1) | (i & 2 ? 8 : 4), SL_CARRY);
        for (int i = 0; i < 3; i++) { const float a[] = { w - 6 - i * 3.5f, h - 14, w - 14, h - 6 - i * 3.5f }; if (i < 2) line(s, a, 2, false, 1.2f, ink(.45f)); }  // here it can be dragged
    }
    void processes(Surf& s) {
        // search
        roundRect(s, 18, 58, w - 36, 32, 16, plate(.8f));
        glassIcon(s, IC_SEARCH, 29, 67, 14, ink(.7f));
        box.paint(*this, s, T_TYPE, L"Type to search", 52, 58, w - 108, 32, 13);
        if (!find.empty()) { if (zone(w - 48, 62, 24, 24, T_CLEAR)) lens(s, w - 48, 62, 24, 24, 12); glassIcon(s, IC_CLOSE, w - 41, 69, 10, ink(.8f)); }
        static const wchar_t* HEAD[] = { L"Name", L"CPU", L"Memory", L"Disk" };
        const float X[] = { 24, w - 336, w - 236, w - 126 }, W[] = { w - 370, 90, 100, 100 };
        const int SHOWN = shown();
        for (int i = 0; i < 4; i++) {
            if (zone(X[i], 97, W[i], 26, T_SORT, i)) lens(s, X[i], 97, W[i], 26, 9);
            text(s, wstr(HEAD[i]) + (sort == i ? (down ? L"  \x2193" : L"  \x2191") : L""), X[i] + 8, 102, W[i] - 16, ink(sort == i ? 1 : .7f), font(12, 600, i ? AL_RIGHT : AL_LEFT));
        }
        if (list.empty()) text(s, d.seq ? L"Nothing found" : L"Looking...", 0, h / 2 - 10, w, ink(.7f), font(14, 500, AL_CENTER));
        for (int k = 0; k < SHOWN && top + k < (int)list.size(); k++) {
            const TaskRow& r = d.rows[list[top + k]];
            const float y = 126 + k * 34.f;
            const bool sel = r.key == chosen;
            if (sel) roundRect(s, 18, y, w - 42, 32, 10, { 0x0A84FF, .55f });
            if (zone(18, y, w - 42, 34, T_ROW, k) && !sel) lens(s, 18, y, w - 42, 32, 10);
            auto i = icons.find(r.key);
            if (i != icons.end() && i->second.p) blit(s, i->second, (int)((30 + 10) * S) - i->second.w / 2, (int)((y + 16) * S) - i->second.h / 2, 1);
            else { roundRect(s, 30, y + 6, 20, 20, 6, plate(1.3f)); glassIcon(s, IC_TASKS, 34, y + 10, 12, ink(.8f)); }
            if (i == icons.end() && !r.path.empty() && std::find(asked.begin(), asked.end(), r.key) == asked.end()) { asked.push_back(r.key); deskAskIcon(wnd, (int)asked.size() - 1, r.path, (int)(20 * S)); }
            wstr n = r.name;
            if (r.pids.size() > 1) n += L"  (" + std::to_wstring(r.pids.size()) + L")";
            text(s, n, 60, y + 7.5f, w - 405, ink(), font(13, 500));
            const wstr v[] = { taskPart(r.cpu), taskSize(r.mem), r.io < 1024 ? L"0 MB/s" : taskSize(r.io) + L"/s" };
            const float heat[] = { r.cpu / 25, (float)(r.mem / 2e9), (float)(r.io / 5e7) };
            for (int c = 0; c < 3; c++) {
                if (!sel && heat[c] > .04f) roundRect(s, X[c + 1] + 4, y + 4, W[c + 1] - 4, 24, 7, { 0xFF9F0A, .10f + .38f * min(1.f, heat[c]) });
                text(s, v[c], X[c + 1], y + 8, W[c + 1] - 8, ink(), font(12.5f, 400, AL_RIGHT));
            }
        }
        if ((int)list.size() > SHOWN) {
            const float all = SHOWN * 34.f - 2, bar = max(28.f, all * SHOWN / list.size());
            roundRect(s, w - 18, 126 + (all - bar) * top / (list.size() - SHOWN), 4, bar, 2, ink(.35f));
        }
    }
    void graph(Surf& s, int k, float x, float y, float W, float H, float width) {
        const auto& p = d.past[k];
        float most = 100;
        if (k == TM_NET) { most = 128 * 1024; for (float v : p) most = max(most, v * 1.15f); }
        static const uint32_t C[] = { 0x4CC2FF, 0xC58BFF, 0x7EE081, 0xFFB454, 0xFF7AA2 };
        if (p.size() < 2) return;
        std::vector<float> q;
        const float step = W / (TM_PAST - 1);
        for (size_t i = 0; i < p.size(); i++) { q.push_back(x + W - (p.size() - 1 - i) * step); q.push_back(y + H - H * min(1.f, p[i] / most)); }
        for (float u = q[0]; u < x + W; u += 1 / S) {  // the area under the line
            const float f = (u - q[0]) / step; const size_t i = min((size_t)f, p.size() - 2);
            const float v = q[i * 2 + 1] + (q[i * 2 + 3] - q[i * 2 + 1]) * min(1.f, f - i);
            fillRect(s, u, v, 1 / S, y + H - v, { C[k], .22f });
        }
        line(s, q.data(), (int)p.size(), false, width, { C[k], 1 });
    }
    wstr now(int k) const {
        if (!d.has[k]) return L"Not available";
        if (d.past[k].empty()) return L"...";
        return k == TM_NET ? taskSize(d.past[k].back()) + L"/s" : std::to_wstring((int)(d.past[k].back() + .5f)) + L"%";
    }
    void performance(Surf& s) {
        static const wchar_t* N[] = { L"CPU", L"Memory", L"Disk", L"Network", L"GPU" };
        const float step = (h - 130) / TM_KINDS, card = step - 8;
        for (int k = 0; k < TM_KINDS; k++) {
            const float y = 64 + k * step;
            roundRect(s, 18, y, 204, card, 14, plate(k == kind ? 1.7f : .6f));
            if (zone(18, y, 204, card, T_KIND, k)) lens(s, 18, y, 204, card, 14);
            text(s, N[k], 32, y + 10, 90, ink(), font(13, 600));
            text(s, now(k), 100, y + 10, 110, ink(.85f), font(12.5f, 500, AL_RIGHT));
            graph(s, k, 32, y + 34, 176, card - 44, 1.4f);
        }
        const float x = 240, W = w - 258, y = 110, H = h - 298;
        text(s, N[kind], x, 64, 200, ink(), font(22, 600));
        text(s, now(kind), x + W - 220, 64, 220, ink(), font(22, 600, AL_RIGHT));
        roundRect(s, x, y, W, H, 12, { 0x000000, .22f }, ink(.16f));
        for (int i = 1; i < 4; i++) fillRect(s, x + 1, y + H * i / 4, W - 2, 1, ink(.07f));
        for (int i = 1; i < 6; i++) fillRect(s, x + W * i / 6, y + 1, 1, H - 2, ink(.07f));
        graph(s, kind, x + 2, y + 4, W - 4, H - 6, 2);
        text(s, L"60 seconds", x, y + H + 5, 120, ink(.6f), font(11.5f));
        text(s, L"Now", x + W - 60, y + H + 5, 60, ink(.6f), font(11.5f, 400, AL_RIGHT));
        std::vector<std::pair<wstr, wstr>> f;
        if (kind == TM_CPU) {
            const ULONGLONG up = GetTickCount64() / 60000;
            f = { { L"Processes", std::to_wstring(d.procs) }, { L"Threads", std::to_wstring(d.threads) }, { L"Logical processors", std::to_wstring(d.cores) },
                  { L"Up time", std::to_wstring(up / 1440) + L" d " + std::to_wstring(up / 60 % 24) + L" h " + std::to_wstring(up % 60) + L" min" } };
        } else if (kind == TM_MEM) f = { { L"In use", taskSize(d.used) }, { L"Available", taskSize(d.total - d.used) }, { L"Total", taskSize(d.total) } };
        else if (kind == TM_DISK) f = { { L"Active time", now(TM_DISK) }, { L"Read and write", taskSize(d.diskIo) + L"/s" } };
        else if (kind == TM_NET) f = { { L"Receive", taskSize(d.netIn) + L"/s" }, { L"Send", taskSize(d.netOut) + L"/s" } };
        else f = { { L"Busiest engine", now(TM_GPU) } };
        for (size_t i = 0; i < f.size(); i++) {
            const float fx = x + (i % 2) * (W / 2), fy = y + H + 30 + (i / 2) * 46;
            text(s, f[i].first, fx, fy, W / 2 - 10, ink(.65f), font(12));
            text(s, f[i].second, fx, fy + 16, W / 2 - 10, ink(), font(16, 600));
        }
    }
    void end() {
        const TaskRow* r = row();
        if (!r) return;
        if (taskNeeded(r->key)) { sure.clear(); say(L"Windows needs this one, so it stays."); redraw(); return; }
        if (sure != r->key) {
            sure = r->key;
            say(r->pids.size() > 1 ? L"Ends " + std::to_wstring(r->pids.size()) + L" processes. Unsaved work is lost." : wstr(L"Unsaved work in it is lost."));
            redraw();
            return;
        }
        const int e = taskEnd(*r);
        sure.clear();
        say(e == TE_DONE ? r->name + L" was ended." : e == TE_KEEP ? wstr(L"This one has to stay.") : L"Not allowed: it has more rights than this app.");
        redraw();
    }
    void choose(int k) {
        if (k < 0 || k >= (int)list.size()) return;
        if (chosen != d.rows[list[k]].key) { sure.clear(); note.clear(); }
        chosen = d.rows[list[k]].key;
        if (k < top) top = k;
        if (k >= top + shown()) top = k - shown() + 1;
        redraw();
    }
    void act(int id, int arg) override {
        box.on = false;
        if (id != T_GLASS) slider = id == T_LOOK && !slider;
        switch (id) {
        case T_CLOSE: close(); return;
        case T_TAB: tab = arg; sure.clear(); note.clear(); break;
        case T_KIND: kind = arg; break;
        case T_ROW: choose(top + arg); return;
        case T_SORT: if (sort == arg) down = !down; else { sort = arg; down = arg != 0; } top = 0; arrange(); break;
        case T_CLEAR: box.clear(); box.on = true; top = 0; arrange(); break;
        case T_END: end(); return;
        case T_WINDOWS: close(); deskOpen(L"taskmgr.exe", 0); return;
        case T_BOOT: close(); deskOpen(L"ms-settings:startupapps", 0); return;
        }
        redraw();
    }
    void context(int id, int arg) override {
        if (id != T_ROW) return;
        choose(top + arg);
        const TaskRow* r = row();
        if (!r) return;
        const wstr path = r->path, key = r->key;
        POINT p; GetCursorPos(&p);
        const int c = glassMenu({ { 1, L"End Task", L"Del" }, { 2, L"Open File Location", L"", path.empty() } }, p);
        if (!wnd || chosen != key) return;
        if (c == 1) end();
        if (c == 2) deskReveal(path);
    }
    void drag(int id, float pos, bool end) override {
        if (id == T_TYPE) box.mouse(pos, end);
        if (id == T_GLASS) { clear = pos; solid = .97f * (1 - clear); if (end) save(); }
        redraw();
    }
    void sizing(int how) {             // the window follows the mouse
        POINT c; GetCursorPos(&c);
        if (!edge) {
            if (how) return;
            edge = held.arg;
            const int m = (int)ceilf(PANE_EDGE * S);
            GetWindowRect(wnd, &want);
            InflateRect(&want, -m, -m);
            from = c; was = want;
        }
        if (how == 0) {
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &mi);
            const int e = (int)(6 * S), mw = (int)(MINW * S), mh = (int)(MINH * S), dx = c.x - from.x, dy = c.y - from.y;
            want = was;
            if (edge & 1) want.left = min((int)was.right - mw, max((int)mi.rcMonitor.left + e, (int)was.left + dx));
            if (edge & 2) want.right = max((int)was.left + mw, min((int)mi.rcMonitor.right - e, (int)was.right + dx));
            if (edge & 4) want.top = min((int)was.bottom - mh, max((int)mi.rcMonitor.top + e, (int)was.top + dy));
            if (edge & 8) want.bottom = max((int)was.top + mh, min((int)mi.rcMonitor.bottom - e, (int)was.bottom + dy));
            RECT now;
            GetWindowRect(wnd, &now);
            const int m = (int)ceilf(PANE_EDGE * S);
            InflateRect(&now, -m, -m);
            if (now.left == want.left && now.top == want.top && abs((now.right - now.left) - (want.right - want.left)) < 2 && abs((now.bottom - now.top) - (want.bottom - want.top)) < 2) return;
            if (!reshape((want.right - want.left) / S, (want.bottom - want.top) / S, want.left, want.top)) return;
            top = max(0, min(top, (int)list.size() - shown()));
            redraw();
            return;
        }
        edge = 0;
        if (EqualRect(&want, &was)) return;
        wide = (want.right - want.left) / S; high = (want.bottom - want.top) / S;
        save();
        if (alive() || how == 2) return;   // without live glass: a new picture of what is behind it
        again = true;
        const bool ok = show(wide, high, want.left, want.top, 20, true);
        again = false;
        if (!ok) { closed(); return; }
        // pictures asked for by the window of before never arrive
        asked.erase(std::remove_if(asked.begin(), asked.end(), [&](const wstr& k) { return !icons.count(k); }), asked.end());
        arrange();
        redraw();
    }
    POINT from = {}; RECT was = {};    // where the drag of an edge began
    void carry(float x, float y, int how) override {
        if (held.id == T_EDGE || edge) { sizing(how); return; }
        if (how) { moving = false; return; }
        if (!moving) { moving = true; gx = x; gy = y; return; }
        shift((int)((x - gx) * S), (int)((y - gy) * S));
    }
    LPCWSTR cursor() override {
        if (hot.id == T_TYPE) return IDC_IBEAM;
        if (hot.id == T_EDGE) { const int a = hot.arg; return a < 3 ? IDC_SIZEWE : a == 4 || a == 8 ? IDC_SIZENS : a == 5 || a == 10 ? IDC_SIZENWSE : IDC_SIZENESW; }
        return hot.id && hot.id != T_MOVE && hot.id != T_ROW ? IDC_HAND : IDC_ARROW;
    }
    void wheel(int n) override {
        if (tab) return;
        spin += n;
        const int k = spin / 40;
        spin -= k * 40;
        const int t = max(0, min((int)list.size() - shown(), top - k));
        if (t != top) { top = t; redraw(); }
    }
    bool key(WPARAM k) override {
        if (k == VK_ESCAPE) {
            if (!sure.empty()) { sure.clear(); note.clear(); } else if (!tab && !find.empty()) { box.clear(); arrange(); } else return false;
            redraw();
            return true;
        }
        if (tab) return false;
        bool other = false;
        if (box.key(wnd, k, other)) { if (other) { top = 0; arrange(); } redraw(); return true; }
        if (k == VK_UP || k == VK_DOWN) box.on = false;
        int at = -1;
        for (int i = 0; i < (int)list.size(); i++) if (d.rows[list[i]].key == chosen) at = i;
        if (k == VK_DOWN) choose(at < 0 ? top : at + 1);
        else if (k == VK_UP) choose(at < 0 ? top : at - 1);
        else if (k == VK_DELETE) end();
        else return false;
        return true;
    }
    void type(wchar_t c) override {
        if (tab) return;
        if (!box.type(c, 60)) return;
        top = 0;
        arrange();
        redraw();
    }
    bool other(UINT m, WPARAM, LPARAM l) override {
        if (m != WM_APP_ICON) return false;
        DeskIcon* i = (DeskIcon*)l;
        if (wnd && i->id >= 0 && i->id < (int)asked.size() && i->img.p) {
            Surf& o = icons[asked[i->id]];
            o.release(); o = i->img; i->img = Surf();
            glassEdge(o);
            redraw();
        } else i->img.release();
        delete i;
        return true;
    }
};
static TaskWin g_tasks;
void tasksInit(const wstr& dir) { g_tasks.load(dir + L"\\tasks.ini"); }
void tasksShow(POINT at) { if (g_tasks.wnd) g_tasks.close(); else g_tasks.open(at); }
