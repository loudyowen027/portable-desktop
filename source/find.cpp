// Portable Desktop - the index of file names and the search in it.
#include "find.h"
#include <winioctl.h>
#include <emmintrin.h>
#include <algorithm>
#include <unordered_map>
using std::min; using std::max;

// ================================================================ letters: capitals and small ones are the same
static wchar_t g_low[65536];
static void lowInit() {
    for (int i = 0; i < 65536; i++) g_low[i] = (wchar_t)i;
    CharLowerBuffW(g_low + 1, 0xD7FF); CharLowerBuffW(g_low + 0xE000, 0x1FFF);  // not the halves of a pair
}
static inline char lowA(char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static wstr foldW(const wchar_t* s, size_t n) { wstr o(s, n); for (auto& c : o) c = g_low[c]; return o; }
static wstr wide(const char* s, size_t n) {
    wstr o(n, 0);
    o.resize(n ? MultiByteToWideChar(CP_UTF8, 0, s, (int)n, &o[0], (int)n) : 0);
    return o;
}

// ================================================================ the names of one drive
enum { F_DIR = 1, F_GONE = 2, F_LOW = 4, F_TEXT = 8 };  // F_LOW = inside a system folder: comes last. F_TEXT = not a file, only the new name of the file "up"
struct Raw { wstr name; DWORD attr, tag; uint64_t size; uint32_t time; };
static uint32_t unixTime(const FILETIME& f) {
    const uint64_t t = ((uint64_t)f.dwHighDateTime << 32 | f.dwLowDateTime) / 10000000;
    return t < 11644473600ull ? 0 : (uint32_t)min<uint64_t>(0xFFFFFFFF, t - 11644473600ull);
}
static bool follows(DWORD attr, DWORD tag) {  // links would lead in circles; folders that are only online would be fetched
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & 0x00040000 /*RECALL_ON_OPEN*/)) return false;
    return !(attr & FILE_ATTRIBUTE_REPARSE_POINT) || (tag != IO_REPARSE_TAG_MOUNT_POINT && tag != IO_REPARSE_TAG_SYMLINK);
}
struct Vol {
    std::vector<char> pool;             // all names in UTF-8 with a 0 after each, and 32 more bytes for the fast search
    size_t used = 0;
    std::vector<uint32_t> start, up, time, hash;
    std::vector<uint64_t> size;
    std::vector<uint8_t> flag;
    std::vector<uint32_t> table;        // number + 1, by hash
    std::unordered_map<uint32_t, uint32_t> named;  // renamed: where the new name is
    size_t files = 0;
    bool holes = false;                 // a folder is gone, what was in it is still listed
    uint32_t n() const { return (uint32_t)start.size(); }
    const char* name(uint32_t i) const { if (!named.empty()) { auto f = named.find(i); if (f != named.end()) i = f->second; } return pool.data() + start[i]; }
    static uint32_t hashOf(uint32_t up, const wstr& low) { uint32_t h = 2166136261u ^ up * 2654435761u; for (wchar_t c : low) h = (h ^ c) * 16777619u; return h ^ h >> 15; }
    void hang(uint32_t i) {
        const size_t m = table.size() - 1;
        for (size_t k = hash[i] & m;; k = (k + 1) & m) if (!table[k]) { table[k] = i + 1; return; }
    }
    void room() {
        if ((size_t)n() * 2 + 16 < table.size()) return;
        table.assign(max<size_t>(1 << 12, table.size() * 2), 0);
        while (table.size() < (size_t)n() * 2 + 16) table.assign(table.size() * 2, 0);
        for (uint32_t i = 0; i < n(); i++) if (!(flag[i] & (F_GONE | F_TEXT))) hang(i);
    }
    uint32_t find(uint32_t parent, const wstr& low) const {  // 0 = not there
        if (table.empty()) return 0;
        const uint32_t h = hashOf(parent, low);
        const size_t m = table.size() - 1;
        for (size_t k = h & m; table[k]; k = (k + 1) & m) {
            const uint32_t i = table[k] - 1;
            if (hash[i] != h || up[i] != parent || (flag[i] & (F_GONE | F_TEXT)) || !i) continue;
            const char* s = name(i);
            const wstr w = wide(s, strlen(s));
            if (foldW(w.data(), w.size()) == low) return i;
        }
        return 0;
    }
    uint32_t put(const wstr& text, uint32_t parent, uint32_t h, uint8_t f, uint64_t z, uint32_t t) {
        const size_t most = text.size() * 3 + 1;
        if (used + most + 32 > 0xFFFFFFF0u) return 0;
        if (pool.size() < used + most + 32) pool.resize(max(used + most + 32, pool.size() + pool.size() / 2));
        const int k = text.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), &pool[used], (int)most, 0, 0);
        start.push_back((uint32_t)used); up.push_back(parent); hash.push_back(h); flag.push_back(f); size.push_back(z); time.push_back(t);
        used += k;
        pool[used++] = 0;
        return n() - 1;
    }
    uint32_t add(uint32_t parent, const Raw& r) {
        const wstr low = foldW(r.name.data(), r.name.size());
        uint32_t i = find(parent, low);
        if (i) { size[i] = r.size; time[i] = r.time; return i; }
        uint8_t f = (r.attr & FILE_ATTRIBUTE_DIRECTORY ? F_DIR : 0) | (flag[parent] & F_LOW);
        if (f == F_DIR) {
            static const wchar_t* LOW[] = { L"windows", L"appdata", L"programdata", L"node_modules", L".git", L"$winreagent", L"__pycache__", L"windows.old" };
            for (auto l : LOW) if (low == l) f |= F_LOW;
        }
        i = put(r.name, parent, hashOf(parent, low), f, r.size, r.time);
        if (!i) return 0;
        files++;
        room();
        if (table.size()) { const size_t m = table.size() - 1; bool in = false; for (size_t k = hash[i] & m; table[k]; k = (k + 1) & m) if (table[k] == i + 1) { in = true; break; } if (!in) hang(i); }
        return i;
    }
    void wipe(uint32_t i) { char* s = &pool[0] + (name(i) - pool.data()); while (*s) *s++ = 1; }  // it is never found again
    void remove(uint32_t i) {
        if (!i || (flag[i] & F_GONE)) return;
        wipe(i);
        flag[i] |= F_GONE;
        files--;
        if (flag[i] & F_DIR) holes = true;
    }
    void rename(uint32_t i, uint32_t parent, const wstr& text) {
        wipe(i);
        const uint32_t k = put(text, i, 0, F_TEXT, 0, 0);
        if (!k) return;
        named[i] = k;
        up[i] = parent;
        hash[i] = hashOf(parent, foldW(text.data(), text.size()));
        room();
        const size_t m = table.size() - 1;
        for (size_t q = hash[i] & m; table[q]; q = (q + 1) & m) if (table[q] == i + 1) return;
        hang(i);
    }
    bool there(uint32_t i, uint32_t in) const {  // in = inside this folder, 0 = anywhere
        bool inside = !in;
        for (int k = 0; i && k < 400; k++) {
            if (flag[i] & F_GONE) return false;
            i = up[i];
            inside |= i == in;
            if (inside && !holes) return true;
        }
        return inside;
    }
    wstr path(uint32_t i) const {
        uint32_t way[400]; int k = 0;
        for (; i && k < 400; i = up[i]) way[k++] = i;
        wstr o = wide(name(0), strlen(name(0)));
        while (k--) { const char* s = name(way[k]); o += L'\\'; o += wide(s, strlen(s)); }
        return o;
    }
    void begin(const wstr& root) { put(root.substr(0, 2), 0, 0, F_DIR, 0, 0); room(); }
};

struct Drive {
    wstr root;                          // C:\ with its backslash
    DWORD serial = 0;
    int disk = -1;                      // drives on the same disk are read one after the other
    bool slow = false, watch = false;   // slow = a disk that turns
    SRWLOCK lock = SRWLOCK_INIT;        // for everything below
    Vol *live = 0, *next = 0;           // next = being read while live still answers
    bool stale = false;                 // Windows lost track of the changes: read it again
    HANDLE again = 0;
    volatile bool current = false;      // it was read in this run
};
static SRWLOCK g_all = SRWLOCK_INIT;    // the list of drives; a drive is never taken out
static std::vector<Drive*> g_drives;
static wstr g_keep;
static volatile LONG g_version, g_reading, g_firsts;

// ================================================================ reading a drive
static void listing(const wstr& path, std::vector<Raw>& out) {
    out.clear();
    WIN32_FIND_DATAW f;
    const wstr q = L"\\\\?\\" + path + (path.back() == L'\\' ? L"*" : L"\\*");
    HANDLE h = FindFirstFileExW(q.c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, 0, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const wchar_t* n = f.cFileName;
        if (n[0] == L'.' && (!n[1] || (n[1] == L'.' && !n[2]))) continue;
        if (path.size() == 3 && (!_wcsicmp(n, L"$Recycle.Bin") || !_wcsicmp(n, L"System Volume Information"))) continue;
        out.push_back({ n, f.dwFileAttributes, f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? f.dwReserved0 : 0, (uint64_t)f.nFileSizeHigh << 32 | f.nFileSizeLow, unixTime(f.ftLastWriteTime) });
    } while (FindNextFileW(h, &f));
    FindClose(h);
}
static uint32_t lookUp(const Vol& v, const wstr& rel, size_t to);
static size_t meet(Drive* d, const Vol* fresh, const wstr& path, const std::vector<Raw>& in) {  // what is new in this folder goes into the index that answers now. fresh = the one being read
    const wstr rel = path.size() > 3 ? path.substr(3) : L"";
    size_t more = 0;
    for (size_t a = 0; a < in.size(); a += 2000) {
        AcquireSRWLockExclusive(&d->lock);
        Vol* v = d->live;
        const uint32_t at = v && v != fresh ? lookUp(*v, rel, rel.size()) : 0;
        if (v && v != fresh && (at || rel.empty()))
            for (size_t i = a; i < in.size() && i < a + 2000; i++)
                if (!v->find(at, foldW(in[i].name.data(), in[i].name.size())) && v->add(at, in[i])) more++;
        ReleaseSRWLockExclusive(&d->lock);
    }
    if (more) InterlockedIncrement(&g_version);
    return more;
}
struct Walk {
    Drive* d; Vol* v;
    bool calm;                          // others go first
    SRWLOCK lock = SRWLOCK_INIT; CONDITION_VARIABLE more = CONDITION_VARIABLE_INIT;
    std::vector<std::pair<uint32_t, wstr>> todo;
    int busy = 0;
};
static DWORD WINAPI walkThread(void* p) {
    Walk& w = *(Walk*)p;
    SetThreadPriority(GetCurrentThread(), w.calm ? THREAD_MODE_BACKGROUND_BEGIN : THREAD_PRIORITY_BELOW_NORMAL);
    std::vector<Raw> in;
    std::vector<std::pair<uint32_t, wstr>> found;
    for (;;) {
        AcquireSRWLockExclusive(&w.lock);
        while (w.todo.empty() && w.busy) SleepConditionVariableSRW(&w.more, &w.lock, INFINITE, 0);
        if (w.todo.empty()) { ReleaseSRWLockExclusive(&w.lock); WakeAllConditionVariable(&w.more); return 0; }
        auto job = std::move(w.todo.back());
        w.todo.pop_back();
        w.busy++;
        ReleaseSRWLockExclusive(&w.lock);
        listing(job.second, in);
        found.clear();
        meet(w.d, w.v, job.second, in);
        const wstr at = job.second.back() == L'\\' ? job.second : job.second + L'\\';
        for (size_t a = 0; a < in.size(); a += 2000) {  // a question never waits long
            AcquireSRWLockExclusive(&w.d->lock);
            for (size_t i = a; i < in.size() && i < a + 2000; i++) {
                const uint32_t k = w.v->add(job.first, in[i]);
                if (k && follows(in[i].attr, in[i].tag)) found.push_back({ k, at + in[i].name });
            }
            ReleaseSRWLockExclusive(&w.d->lock);
        }
        AcquireSRWLockExclusive(&w.lock);
        for (auto& f : found) w.todo.push_back(std::move(f));
        w.busy--;
        ReleaseSRWLockExclusive(&w.lock);
        WakeAllConditionVariable(&w.more);
    }
}
static void walk(Drive* d, Vol* v, uint32_t from, const wstr& path, int threads, bool calm) {
    Walk w = { d, v, calm };
    w.todo.push_back({ from, path });
    std::vector<HANDLE> h;
    for (int i = 0; i < threads; i++) if (HANDLE t = CreateThread(0, 256 << 10, walkThread, &w, 0, 0)) h.push_back(t);
    if (h.empty()) { walkThread(&w); SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END); }
    for (HANDLE t : h) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
}

// ================================================================ the copy on the disk: answers are there at once the next time
static wstr keepFile(const Drive* d) { return g_keep + L"\\index-" + d->root.substr(0, 1) + L".bin"; }
struct Head { char magic[8]; uint32_t serial, n, used, renamed; };
static const char MAGIC[9] = "PDINDEX1";
static void keep(Drive* d) {
    const wstr f = keepFile(d), tmp = f + L".new";
    WIN32_FILE_ATTRIBUTE_DATA a;
    FILETIME now; GetSystemTimeAsFileTime(&now);
    if (GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &a) && unixTime(now) - unixTime(a.ftLastWriteTime) < 86400) return;  // once a day is enough
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE) return;
    bool ok = true;
    auto put = [&](const void* p, size_t n) { const char* c = (const char*)p; while (ok && n) { DWORD k = 0; ok = WriteFile(h, c, (DWORD)min<size_t>(n, 16 << 20), &k, 0) && k; c += k; n -= k; } };
    AcquireSRWLockShared(&d->lock);     // reading goes on meanwhile, only changes wait
    const Vol& v = *d->live;
    Head t = {}; memcpy(t.magic, MAGIC, 8); t.serial = d->serial; t.n = v.n(); t.used = (uint32_t)v.used; t.renamed = (uint32_t)v.named.size();
    put(&t, sizeof t); put(v.pool.data(), v.used); put(v.start.data(), t.n * 4ull); put(v.up.data(), t.n * 4ull); put(v.time.data(), t.n * 4ull); put(v.hash.data(), t.n * 4ull); put(v.size.data(), t.n * 8ull); put(v.flag.data(), t.n);
    for (auto& i : v.named) { const uint32_t q[] = { i.first, i.second }; put(q, 8); }
    ReleaseSRWLockShared(&d->lock);
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
}
static Vol* kept(const Drive* d) {
    HANDLE h = CreateFileW(keepFile(d).c_str(), GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, 0);
    if (h == INVALID_HANDLE_VALUE) return 0;
    bool ok = true;
    auto get = [&](void* p, size_t n) { char* c = (char*)p; while (ok && n) { DWORD k = 0; ok = ReadFile(h, c, (DWORD)min<size_t>(n, 16 << 20), &k, 0) && k; c += k; n -= k; } };
    Head t = {};
    LARGE_INTEGER z = {};
    GetFileSizeEx(h, &z);
    get(&t, sizeof t);
    ok = ok && !memcmp(t.magic, MAGIC, 8) && t.serial == d->serial && t.n && (uint64_t)z.QuadPart == sizeof t + t.used + t.n * 25ull + t.renamed * 8ull;
    Vol* v = 0;
    if (ok) {
        v = new Vol;
        v->pool.resize((size_t)t.used + 32); v->used = t.used;
        v->start.resize(t.n); v->up.resize(t.n); v->time.resize(t.n); v->hash.resize(t.n); v->size.resize(t.n); v->flag.resize(t.n);
        get(v->pool.data(), t.used); get(v->start.data(), t.n * 4ull); get(v->up.data(), t.n * 4ull); get(v->time.data(), t.n * 4ull); get(v->hash.data(), t.n * 4ull); get(v->size.data(), t.n * 8ull); get(v->flag.data(), t.n);
        for (uint32_t i = 0; ok && i < t.renamed; i++) { uint32_t q[2] = {}; get(q, 8); ok = ok && q[0] < t.n && q[1] < t.n; v->named[q[0]] = q[1]; }
        ok = ok && t.used && !v->pool[t.used - 1];
        for (uint32_t i = 0; ok && i < t.n; i++) {
            ok = v->up[i] < t.n && v->start[i] < t.used && (!i || v->start[i] > v->start[i - 1]);
            if (i && !(v->flag[i] & (F_GONE | F_TEXT))) v->files++;
            v->holes |= (v->flag[i] & (F_GONE | F_DIR)) == (F_GONE | F_DIR);
        }
        if (ok) v->room(); else { delete v; v = 0; }
    }
    CloseHandle(h);
    return v;
}

// ================================================================ what changes meanwhile
static uint32_t lookUp(const Vol& v, const wstr& rel, size_t to) {  // rel up to this place, 0 = not there or the drive itself
    uint32_t at = 0;
    for (size_t p = 0; p < to;) {
        size_t e = min(rel.find(L'\\', p), to);
        at = v.find(at, foldW(rel.data() + p, e - p));
        if (!at) return 0;
        p = e + 1;
    }
    return at;
}
static void changed(Drive* d, DWORD what, const wstr& rel, const wstr& old) {
    const size_t cut = rel.rfind(L'\\'), dir = cut == wstr::npos ? 0 : cut;
    const wstr name = cut == wstr::npos ? rel : rel.substr(cut + 1);
    if (!dir && (!_wcsicmp(name.c_str(), L"$Recycle.Bin") || !_wcsicmp(name.c_str(), L"System Volume Information"))) return;
    const bool comes = what == FILE_ACTION_ADDED || what == FILE_ACTION_RENAMED_NEW_NAME;
    Raw r = { name, 0, 0, 0, 0 };
    if (comes) {
        WIN32_FIND_DATAW f;
        HANDLE h = FindFirstFileExW((L"\\\\?\\" + d->root + rel).c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, 0, 0);
        if (h == INVALID_HANDLE_VALUE) { if (what == FILE_ACTION_ADDED) return; }  // gone again
        else { FindClose(h); r = { name, f.dwFileAttributes, f.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? f.dwReserved0 : 0, (uint64_t)f.nFileSizeHigh << 32 | f.nFileSizeLow, unixTime(f.ftLastWriteTime) }; }
    }
    for (int k = 0; k < 2; k++) {
        uint32_t fresh = 0;
        AcquireSRWLockExclusive(&d->lock);
        Vol* v = k ? d->next : d->live;
        if (v) {
            const uint32_t parent = lookUp(*v, rel, dir);
            const bool ok = parent || !dir;
            if (!comes) { if (ok) v->remove(v->find(parent, foldW(name.data(), name.size()))); }
            else {
                const uint32_t was = what == FILE_ACTION_RENAMED_NEW_NAME && !old.empty() ? lookUp(*v, old, old.size()) : 0;
                if (!ok) v->remove(was);
                else if (was) {
                    const uint32_t over = v->find(parent, foldW(name.data(), name.size()));
                    if (over && over != was) v->remove(over);
                    v->rename(was, parent, name);
                } else if (r.attr) { fresh = v->add(parent, r); if (!follows(r.attr, r.tag)) fresh = 0; }
            }
        }
        ReleaseSRWLockExclusive(&d->lock);
        if (fresh) walk(d, v, fresh, d->root + rel, 1, false);  // a folder that was moved here brings its files. Only this thread and the one that waits for it replace or free a Vol, see readDrive()
    }
    InterlockedIncrement(&g_version);
}
struct Hand { Drive* d; SRWLOCK busy; };
static SRWLOCK g_swap = SRWLOCK_INIT;   // shared while a change is worked in, exclusive while an index is exchanged
static DWORD WINAPI watchThread(void* p) {
    Drive* d = (Drive*)p;
    HANDLE h = CreateFileW(d->root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, 0);
    SetEvent(d->again);                 // from here on nothing is missed
    if (h == INVALID_HANDLE_VALUE) return 0;
    std::vector<DWORD> buf(256 << 8);   // 256 KB
    wstr old;
    for (;;) {
        DWORD n = 0;
        if (!ReadDirectoryChangesW(h, buf.data(), (DWORD)buf.size() * 4, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME, &n, 0, 0)) break;
        if (!n) { AcquireSRWLockExclusive(&d->lock); d->stale = true; ReleaseSRWLockExclusive(&d->lock); SetEvent(d->again); continue; }
        AcquireSRWLockShared(&g_swap);
        for (BYTE* q = (BYTE*)buf.data();;) {
            const FILE_NOTIFY_INFORMATION& i = *(FILE_NOTIFY_INFORMATION*)q;
            const wstr rel(i.FileName, i.FileNameLength / 2);
            if (i.Action == FILE_ACTION_RENAMED_OLD_NAME) old = rel;
            else { changed(d, i.Action, rel, old); if (i.Action == FILE_ACTION_RENAMED_NEW_NAME) old.clear(); }
            if (!i.NextEntryOffset) break;
            q += i.NextEntryOffset;
        }
        ReleaseSRWLockShared(&g_swap);
    }
    CloseHandle(h);
    return 0;
}
static void readDrive(Drive* d) {
    Vol* v = new Vol;
    v->begin(d->root);
    AcquireSRWLockExclusive(&d->lock);
    const bool first = !d->live;
    if (first) d->live = v; else d->next = v;  // the first time it answers with what it has so far
    d->stale = false;
    ReleaseSRWLockExclusive(&d->lock);
    InterlockedIncrement(first ? &g_firsts : &g_reading);
    SYSTEM_INFO si; GetSystemInfo(&si);
    walk(d, v, 0, d->root, d->slow ? 1 : max(2, min(8, (int)si.dwNumberOfProcessors / 2)), !first);
    if (!first) {
        AcquireSRWLockExclusive(&g_swap);
        AcquireSRWLockExclusive(&d->lock);
        Vol* was = d->live;
        d->live = v; d->next = 0;
        ReleaseSRWLockExclusive(&d->lock);
        ReleaseSRWLockExclusive(&g_swap);
        delete was;
    }
    d->current = true;
    InterlockedDecrement(first ? &g_firsts : &g_reading);
    InterlockedIncrement(&g_version);
    keep(d);
}
static DWORD WINAPI diskThread(void* p) {  // all drives of one disk
    std::vector<Drive*>* l = (std::vector<Drive*>*)p;
    for (Drive* d : *l) if (Vol* v = kept(d)) {
        AcquireSRWLockExclusive(&d->lock); d->live = v; ReleaseSRWLockExclusive(&d->lock);
        InterlockedIncrement(&g_version);
    }
    std::vector<HANDLE> e;
    for (Drive* d : *l) if (d->watch) {
        d->again = CreateEventW(0, FALSE, FALSE, 0);
        if (HANDLE h = CreateThread(0, 0, watchThread, d, 0, 0)) { CloseHandle(h); WaitForSingleObject(d->again, 5000); }
        e.push_back(d->again);
    }
    for (Drive* d : *l) readDrive(d);
    while (!e.empty() && WaitForMultipleObjects((DWORD)e.size(), e.data(), FALSE, INFINITE) != WAIT_FAILED) {
        Sleep(3000);                    // whatever changes so much is not done yet
        for (Drive* d : *l) {
            AcquireSRWLockShared(&d->lock); const bool s = d->stale; ReleaseSRWLockShared(&d->lock);
            if (s) readDrive(d);
        }
    }
    delete l;
    return 0;
}
static SRWLOCK g_nearLock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_nearer = CONDITION_VARIABLE_INIT;
static std::vector<wstr> g_near;        // the last one first
static volatile LONG g_nearTurn;
static DWORD WINAPI nearThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::vector<Raw> in;
    for (;;) {
        AcquireSRWLockExclusive(&g_nearLock);
        while (g_near.empty()) SleepConditionVariableSRW(&g_nearer, &g_nearLock, INFINITE, 0);
        const wstr top = g_near.back();
        g_near.pop_back();
        const LONG turn = g_nearTurn;
        ReleaseSRWLockExclusive(&g_nearLock);
        Drive* d = 0;
        for (int k = 0; k < 200; k++) {  // the saved index comes first
            bool ready = false;
            AcquireSRWLockShared(&g_all);
            d = 0;
            for (Drive* i : g_drives) if (!_wcsnicmp(i->root.c_str(), top.c_str(), 2)) d = i;
            ReleaseSRWLockShared(&g_all);
            if (d) { AcquireSRWLockShared(&d->lock); ready = d->live != 0; ReleaseSRWLockShared(&d->lock); }
            if (ready || g_nearTurn != turn) break;
            Sleep(50);
        }
        if (!d || (d->current && d->watch)) continue;
        const ULONGLONG end = GetTickCount64() + (d->slow ? 4000 : 15000);
        for (size_t e = 2; e != wstr::npos && e < top.size();) {  // the folders above it may be new as well
            const size_t to = top.find(L'\\', e + 1);
            const wstr rel = top.substr(3, to == wstr::npos ? to : to - 3);
            AcquireSRWLockShared(&d->lock);
            const bool there = rel.empty() || (d->live && lookUp(*d->live, rel, rel.size()));
            ReleaseSRWLockShared(&d->lock);
            if (!there) { const wstr p = e == 2 ? top.substr(0, 3) : top.substr(0, e); listing(p, in); meet(d, 0, p, in); }
            e = to;
        }
        std::vector<wstr> todo{ top };
        for (size_t i = 0; i < todo.size() && i < 60000 && GetTickCount64() < end; i++) {
            if (g_nearTurn != turn) {   // another folder was opened: that one first, this one after it
                AcquireSRWLockExclusive(&g_nearLock);
                if (g_near.size() < 12) g_near.insert(g_near.begin(), top);
                ReleaseSRWLockExclusive(&g_nearLock);
                break;
            }
            if (d->current && d->watch) break;
            const wstr p = todo[i];
            listing(p, in);
            meet(d, 0, p, in);
            for (auto& r : in) if (follows(r.attr, r.tag)) todo.push_back((p.back() == L'\\' ? p : p + L'\\') + r.name);
        }
    }
}
static Drive* makeDrive(const wstr& root) {
    Drive* d = new Drive;
    d->root = root;
    GetVolumeInformationW(root.c_str(), 0, 0, &d->serial, 0, 0, 0, 0);
    bool usb = true;
    HANDLE h = CreateFileW((L"\\\\.\\" + root.substr(0, 2)).c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);  // no rights needed to ask this
    if (h != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        STORAGE_DEVICE_NUMBER no = {};
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, 0, 0, &no, sizeof no, &n, 0)) d->disk = (int)no.DeviceNumber;
        STORAGE_PROPERTY_QUERY q = {};
        q.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR s = {};
        d->slow = !DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &s, sizeof s, &n, 0) || s.IncursSeekPenalty;
        q.PropertyId = StorageDeviceProperty;
        BYTE b[1024] = {};
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, b, sizeof b, &n, 0)) usb = ((STORAGE_DEVICE_DESCRIPTOR*)b)->BusType == BusTypeUsb;
        CloseHandle(h);
    } else d->slow = true;
    d->watch = !usb;                    // watching a USB disk would keep Windows from ejecting it
    return d;
}
static DWORD WINAPI startThread(void*) {
    std::vector<std::vector<Drive*>*> disks;
    const DWORD m = GetLogicalDrives();
    for (int i = 0; i < 26; i++) if (m >> i & 1) {
        const wstr root = { (wchar_t)(L'A' + i), L':', L'\\' };
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        Drive* d = makeDrive(root);
        AcquireSRWLockExclusive(&g_all); g_drives.push_back(d); ReleaseSRWLockExclusive(&g_all);
        std::vector<Drive*>* to = 0;
        for (auto l : disks) if (d->disk >= 0 && (*l)[0]->disk == d->disk) to = l;
        if (!to) { to = new std::vector<Drive*>; disks.push_back(to); }
        to->push_back(d);
    }
    for (auto l : disks) if (HANDLE h = CreateThread(0, 0, diskThread, l, 0, 0)) CloseHandle(h);
    InterlockedDecrement(&g_firsts);
    return 0;
}

// ================================================================ the search
struct Ask { HWND to; unsigned seq; wstr text, folder; int order; bool down; };
static SRWLOCK g_askLock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_asked = CONDITION_VARIABLE_INIT;
static Ask g_ask; static bool g_waiting;
static volatile LONG g_turn;            // another number: the answer is not wanted any more

struct Term { wstr w; std::string a; }; // a = the same when it has plain letters only
struct Hit { uint64_t key; uint32_t id, drive; };
struct Part { const Vol* v; uint32_t drive, from, to, in; };
struct Hunt {
    std::vector<Term> term;             // the first one is searched for, the others are checked
    std::vector<Part> part;
    std::vector<std::vector<Hit>> hits;
    int order; bool down; LONG turn;
    volatile LONG at = 0;
};
static bool holds(const char* name, const Term& t) {
    if (t.a.empty()) { const wstr w = wide(name, strlen(name)); return foldW(w.data(), w.size()).find(t.w) != wstr::npos; }
    for (; *name; name++) {
        size_t k = 0;
        while (k < t.a.size() && lowA(name[k]) == t.a[k]) k++;
        if (k == t.a.size()) return true;
    }
    return false;
}
static void hit(const Hunt& h, const Part& p, uint32_t i, std::vector<Hit>& out) {
    const Vol& v = *p.v;
    if (v.flag[i] & F_TEXT) i = v.up[i];
    if (!i || (v.flag[i] & F_GONE)) return;
    const char* s = v.name(i);
    for (size_t k = 1; k < h.term.size(); k++) if (!holds(s, h.term[k])) return;
    if ((p.in || v.holes) && !v.there(i, p.in)) return;
    uint64_t key = 0;
    if (h.order == FS_DATE) key = v.time[i];
    else if (h.order == FS_SIZE) key = v.size[i];
    else if (h.order == FS_NAME) { for (int k = 0; k < 8; k++) { key = key << 8 | (uint8_t)lowA(*s); if (*s) s++; } }
    else {                              // the whole name, its beginning, the beginning of a word, somewhere
        const std::string& t = h.term[0].a;
        const size_t len = strlen(s), n = t.size();
        int kind = 3;
        if (n) for (const char* q = s; *q && kind; q++) {
            size_t k = 0;
            while (k < n && lowA(q[k]) == t[k]) k++;
            if (k < n) continue;
            if (q == s) { const char* dot = strrchr(s, '.'); kind = n == len || (dot == s + n && t.find('.') == std::string::npos) ? 0 : 1; break; }
            if (!isalnum((uint8_t)q[-1]) || (q[-1] >= 'a' && q[0] >= 'A' && q[0] <= 'Z')) kind = 2;
        }
        key = (uint64_t)(kind * 2 + (v.flag[i] & F_LOW ? (n == len && !kind && t.find('.') != std::string::npos ? 1 : 8) : 0)) << 40 | (uint64_t)(v.flag[i] & F_DIR ? 0 : 1) << 39 | (uint64_t)min<size_t>(len, 1023) << 24;
    }
    out.push_back({ h.down ? ~key : key, i, p.drive });
}
static DWORD WINAPI huntThread(void* q) {
    Hunt& h = *(Hunt*)q;
    for (LONG k; (k = InterlockedIncrement(&h.at) - 1) < (LONG)h.part.size();) {
        const Part& p = h.part[k];
        const Vol& v = *p.v;
        auto& out = h.hits[k];
        const Term& t = h.term[0];
        if (t.a.empty()) { for (uint32_t i = p.from; i < p.to; i++) { if (!(i & 4095) && g_turn != h.turn) return 0; if (holds(v.pool.data() + v.start[i], t)) hit(h, p, i, out); } continue; }
        const char* b = v.pool.data();
        size_t at = v.start[p.from];
        const size_t end = p.to < v.n() ? v.start[p.to] : v.used, n = t.a.size();
        const __m128i bit = _mm_set1_epi8(0x20), a = _mm_set1_epi8(t.a[0] | 0x20), z = _mm_set1_epi8(t.a[n - 1] | 0x20);
        uint32_t e = p.from;
        for (size_t turns = 0; at < end; turns++) {
            if (!(turns & 0xFFFF) && g_turn != h.turn) return 0;
            if (at + n + 15 > v.pool.size()) break;  // never: a name this long does not fit there
            // 16 places at once: does it begin and end with the right letters here?
            const __m128i x = _mm_cmpeq_epi8(_mm_or_si128(_mm_loadu_si128((const __m128i*)(b + at)), bit), a), y = _mm_cmpeq_epi8(_mm_or_si128(_mm_loadu_si128((const __m128i*)(b + at + n - 1)), bit), z);
            unsigned m = (unsigned)_mm_movemask_epi8(_mm_and_si128(x, y));
            size_t go = at + 16;
            while (m) {
                unsigned long c; _BitScanForward(&c, m);
                m &= m - 1;
                size_t j = 0;
                while (j < n && lowA(b[at + c + j]) == t.a[j]) j++;
                if (j < n || at + c >= end) continue;
                // whose name is it? Mostly a near one
                uint32_t s = 1;
                while (e + s < p.to && v.start[e + s] <= at + c) s *= 2;
                e = (uint32_t)(std::upper_bound(v.start.begin() + e + s / 2, v.start.begin() + min(p.to, e + s), (uint32_t)(at + c)) - v.start.begin()) - 1;
                hit(h, p, e, out);
                go = e + 1 < v.n() ? v.start[e + 1] : v.used;  // once for every name
                break;
            }
            at = go;
        }
    }
    return 0;
}
static std::vector<Term> terms(const wstr& text) {
    std::vector<Term> o;
    wstr w; bool quote = false;
    auto done = [&] {
        if (w.empty() || w.size() > 200) { w.clear(); return; }
        Term t; t.w = foldW(w.data(), w.size());
        for (wchar_t c : t.w) if (c < 128) t.a += (char)c; else { t.a.clear(); break; }
        bool plain = true; for (wchar_t c : t.w) plain &= c < 128;
        if (!plain) t.a.clear();
        o.push_back(t); w.clear();
    };
    for (wchar_t c : text) {
        if (c == L'"') quote = !quote;
        else if ((c == L' ' && !quote) || c == L'*') done();
        else if (c >= 32) w += c;
    }
    done();
    std::stable_sort(o.begin(), o.end(), [](const Term& a, const Term& b) { return a.a.size() > b.a.size(); });  // the rarest one first
    return o;
}
static wstr upTo(const wstr& f) { wstr o = f; while (o.size() > 3 && o.back() == L'\\') o.pop_back(); return o; }

static DWORD WINAPI askThread(void*) {
    SYSTEM_INFO si; GetSystemInfo(&si);
    const int most = max(1, min(8, (int)si.dwNumberOfProcessors / 2));
    LARGE_INTEGER hz, t0, t1; QueryPerformanceFrequency(&hz);
    wstr last;
    for (;;) {
        AcquireSRWLockExclusive(&g_askLock);
        while (!g_waiting) SleepConditionVariableSRW(&g_asked, &g_askLock, INFINITE, 0);
        const Ask q = g_ask;
        g_waiting = false;
        const LONG turn = g_turn;
        ReleaseSRWLockExclusive(&g_askLock);
        QueryPerformanceCounter(&t0);
        Found* r = new Found;
        r->seq = q.seq;
        Hunt h;
        h.term = terms(q.text); h.order = q.order; h.down = q.down; h.turn = turn;
        const wstr folder = upTo(q.folder);
        std::vector<Drive*> all;
        AcquireSRWLockShared(&g_all); all = g_drives; ReleaseSRWLockShared(&g_all);
        if (!folder.empty()) {
            Drive* d = 0;
            for (Drive* i : all) if (!_wcsnicmp(i->root.c_str(), folder.c_str(), 2)) d = i;
            all.clear();
            if (!d && folder.size() >= 3 && folder[1] == L':' && GetDriveTypeW(folder.substr(0, 3).c_str()) == DRIVE_REMOVABLE) {  // a stick: read when it is asked for
                d = makeDrive(folder.substr(0, 3));
                d->watch = false;
                AcquireSRWLockExclusive(&g_all); g_drives.push_back(d); ReleaseSRWLockExclusive(&g_all);
                if (HANDLE t = CreateThread(0, 0, diskThread, new std::vector<Drive*>{ d }, 0, 0)) CloseHandle(t);
            }
            if (d) all.push_back(d); else r->known = false;
        }
        const DWORD there = GetLogicalDrives();
        for (size_t k = 0; k < all.size(); k++) {
            AcquireSRWLockShared(&all[k]->lock);
            const Vol* v = all[k]->live;
            if (!v || !(there >> (towupper(all[k]->root[0]) - L'A') & 1) || h.term.empty()) continue;
            uint32_t in = 0;
            if (folder.size() > 3) { in = lookUp(*v, folder.substr(3), folder.size() - 3); if (!in) continue; }
            const uint32_t step = max<uint32_t>(60000, v->n() / (most * 3));
            for (uint32_t a = 0; a < v->n(); a += step) h.part.push_back({ v, (uint32_t)k, a, min(v->n(), a + step), in });
        }
        h.hits.resize(h.part.size());
        std::vector<HANDLE> t;
        for (int i = 1; i < most && i < (int)h.part.size(); i++) if (HANDLE c = CreateThread(0, 128 << 10, huntThread, &h, 0, 0)) t.push_back(c);
        huntThread(&h);
        for (HANDLE c : t) { WaitForSingleObject(c, INFINITE); CloseHandle(c); }
        std::vector<Hit> hits;
        std::vector<const Vol*> from;
        if (g_turn == turn) {
            size_t n = 0;
            for (auto& i : h.hits) n += i.size();
            hits.reserve(n);
            for (auto& i : h.hits) hits.insert(hits.end(), i.begin(), i.end());
            r->total = n;
            auto less = [](const Hit& a, const Hit& b) { return a.key != b.key ? a.key < b.key : a.drive != b.drive ? a.drive < b.drive : a.id < b.id; };
            if (hits.size() > FIND_MOST) { std::nth_element(hits.begin(), hits.begin() + FIND_MOST, hits.end(), less); hits.resize(FIND_MOST); }
            std::sort(hits.begin(), hits.end(), less);
            for (auto& i : hits) { const Vol& v = *all[i.drive]->live; r->hits.push_back({ v.path(i.id), v.size[i.id], v.time[i.id], (v.flag[i.id] & F_DIR) != 0 }); }
            if (q.order == FS_NAME) std::stable_sort(r->hits.begin(), r->hits.end(), [&](const FindHit& a, const FindHit& b) { const int c = _wcsicmp(a.path.c_str() + a.path.rfind(L'\\') + 1, b.path.c_str() + b.path.rfind(L'\\') + 1); return q.down ? c > 0 : c < 0; });
        }
        for (Drive* d : all) { from.push_back(d->live); ReleaseSRWLockShared(&d->lock); }
        QueryPerformanceCounter(&t1);
        r->ms = (float)((t1.QuadPart - t0.QuadPart) * 1000. / hz.QuadPart);
        if (g_turn != turn) { delete r; continue; }
        // Sizes and dates may have changed since the drive was read: look at the first ones, after the answer is out.
        const wstr same = q.text + L"|" + q.folder + L"|" + std::to_wstring(q.order) + (q.down ? L"d" : L"u");
        Found* better = same != last && q.order != FS_NAME ? new Found(*r) : 0;
        if (!PostMessageW(q.to, WM_APP_FOUND, 0, (LPARAM)r)) delete r;
        if (!better) continue;
        bool other = false;
        std::vector<std::pair<Drive*, wstr>> gone;
        for (size_t i = 0; i < hits.size() && i < 200 && g_turn == turn; i++) {
            WIN32_FILE_ATTRIBUTE_DATA a;
            FindHit& f = better->hits[i];
            if (!GetFileAttributesExW((L"\\\\?\\" + f.path).c_str(), GetFileExInfoStandard, &a)) {
                const DWORD e = GetLastError();
                if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) gone.push_back({ all[hits[i].drive], f.path.substr(3) });
                continue;
            }
            const uint64_t z = (uint64_t)a.nFileSizeHigh << 32 | a.nFileSizeLow;
            const uint32_t w = unixTime(a.ftLastWriteTime);
            if (z == f.size && w == f.time) continue;
            f.size = z; f.time = w; other = true;
            Drive* d = all[hits[i].drive];
            AcquireSRWLockExclusive(&d->lock);
            if (d->live == from[hits[i].drive] && hits[i].id < d->live->n()) { d->live->size[hits[i].id] = z; d->live->time[hits[i].id] = w; }
            ReleaseSRWLockExclusive(&d->lock);
        }
        for (auto& g : gone) {          // deleted while nobody watched
            AcquireSRWLockShared(&g_swap);
            changed(g.first, FILE_ACTION_REMOVED, g.second, L"");
            ReleaseSRWLockShared(&g_swap);
        }
        if (g_turn == turn) last = same;
        if (!other || g_turn != turn || !PostMessageW(q.to, WM_APP_FOUND, 0, (LPARAM)better)) delete better;
    }
}

void findStart(const wstr& dir) {
    static bool started;
    if (started) return;
    started = true;
    lowInit();
    g_keep = dir;
    CreateDirectoryW(dir.c_str(), 0);
    InterlockedIncrement(&g_firsts);    // until the drives are known
    HANDLE h = CreateThread(0, 0, startThread, 0, 0, 0);
    if (h) CloseHandle(h); else InterlockedDecrement(&g_firsts);
    if ((h = CreateThread(0, 0, askThread, 0, 0, 0))) CloseHandle(h);
    if ((h = CreateThread(0, 0, nearThread, 0, 0, 0))) CloseHandle(h);
}
void findNear(const wstr& path) {
    const wstr p = upTo(path);
    if (p.size() < 3 || p[1] != L':') return;
    AcquireSRWLockExclusive(&g_nearLock);
    for (size_t i = g_near.size(); i--;) if (!_wcsicmp(g_near[i].c_str(), p.c_str())) g_near.erase(g_near.begin() + i);
    g_near.push_back(p);
    g_nearTurn++;
    ReleaseSRWLockExclusive(&g_nearLock);
    WakeConditionVariable(&g_nearer);
}
void findAsk(HWND to, unsigned seq, const wstr& text, const wstr& folder, int order, bool down) {
    AcquireSRWLockExclusive(&g_askLock);
    g_ask = { to, seq, text, folder, order, down };
    g_waiting = true;
    g_turn++;
    ReleaseSRWLockExclusive(&g_askLock);
    WakeConditionVariable(&g_asked);
}
FindState findState() {
    FindState o;
    AcquireSRWLockShared(&g_all);
    for (Drive* d : g_drives) { AcquireSRWLockShared(&d->lock); if (d->live) o.files += d->live->files; ReleaseSRWLockShared(&d->lock); }
    ReleaseSRWLockShared(&g_all);
    o.first = g_firsts > 0; o.busy = g_reading > 0; o.version = (unsigned)g_version;
    return o;
}
bool findWatches(const wstr& path) {
    bool o = false;
    AcquireSRWLockShared(&g_all);
    for (Drive* d : g_drives) if (path.size() > 2 && path[1] == L':' && towupper(path[0]) == towupper(d->root[0])) o = d->watch;
    ReleaseSRWLockShared(&g_all);
    return o;
}
