// Portable Desktop - looks for a newer release on GitHub and puts it in place of this exe.
// Only when the user clicks: the app never goes online by itself.
#include "app.h"
#include <winhttp.h>
#include <bcrypt.h>

#define REPO "loudyowen027/portable-desktop"
#define ASSET "Portable.Desktop.exe"

enum { UP_IDLE, UP_CHECKING, UP_LATEST, UP_FOUND, UP_LOADING, UP_READY, UP_STARTING, UP_FAILED };
enum { E_NONE, E_NET, E_RELEASE, E_WRITE, E_RUN, E_SWAP };

struct Release { uint64_t ver = 0; std::string tag, sum; };        // sum = SHA-256 as GitHub gives it, in hex
enum { J_LOOK, J_LOAD, J_SWAP };
struct Answer { int error = E_NONE, job = J_LOOK; Release rel; };

static int g_state;              // these three belong to the UI thread
static Release g_new;
static const wchar_t* g_why = L"";
static volatile LONG g_pct;

static uint64_t verNum(uint64_t a, uint64_t b, uint64_t c) { return a << 32 | b << 16 | c; }
static uint64_t verParse(const std::string& s) {  // "3.7.0"; 0 when it is anything else
    uint64_t n[3] = {};
    size_t i = 0;
    for (int k = 0; k < 3; k++) {
        size_t from = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9' && i - from < 4) n[k] = n[k] * 10 + (s[i++] - '0');
        if (i == from) return 0;
        if (k < 2 && (i >= s.size() || s[i++] != '.')) return 0;
    }
    return i == s.size() ? verNum(n[0], n[1], n[2]) : 0;
}
static wstr verText(uint64_t v) { return std::to_wstring(v >> 32) + L"." + std::to_wstring(v >> 16 & 0xFFFF) + L"." + std::to_wstring(v & 0xFFFF); }

static wstr exePath() {
    std::vector<wchar_t> b(32768);
    DWORD n = GetModuleFileNameW(0, b.data(), (DWORD)b.size());
    return n && n < b.size() ? wstr(b.data(), n) : wstr();
}

// ================================================================ worker thread
static bool fetch(const wchar_t* host, const std::string& path, size_t most, HWND tell, std::string& out) {
    auto open = SYS("winhttp.dll", WinHttpOpen); auto conn = SYS("winhttp.dll", WinHttpConnect); auto req = SYS("winhttp.dll", WinHttpOpenRequest);
    auto times = SYS("winhttp.dll", WinHttpSetTimeouts); auto send = SYS("winhttp.dll", WinHttpSendRequest); auto recv = SYS("winhttp.dll", WinHttpReceiveResponse);
    auto head = SYS("winhttp.dll", WinHttpQueryHeaders); auto read = SYS("winhttp.dll", WinHttpReadData); auto close = SYS("winhttp.dll", WinHttpCloseHandle);
    if (!open || !conn || !req || !times || !send || !recv || !head || !read || !close) return false;
    bool ok = false;
    HINTERNET s = open(L"PortableDesktop", 4 /*WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY*/, 0, 0, 0);
    if (s) times(s, 10000, 10000, 20000, 30000);
    HINTERNET c = s ? conn(s, host, INTERNET_DEFAULT_HTTPS_PORT, 0) : 0;
    HINTERNET r = c ? req(c, L"GET", utf16(path.c_str()).c_str(), 0, 0, 0, WINHTTP_FLAG_SECURE) : 0;  // Windows checks the certificate and never follows a redirect to plain http
    if (r && send(r, 0, 0, 0, 0, 0, 0) && recv(r, 0)) {
        DWORD code = 0, size = 0, z = 4;
        head(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, 0, &code, &z, 0);
        z = 4;
        head(r, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, 0, &size, &z, 0);
        std::vector<char> b(65536);
        out.clear();
        while (code == 200) {
            DWORD n = 0;
            if (!read(r, b.data(), (DWORD)b.size(), &n)) break;
            if (!n) { ok = !size || out.size() == size; break; }
            if (out.size() + n > most) break;
            out.append(b.data(), n);
            if (tell && size) {
                LONG p = (LONG)(out.size() * 100 / size);
                if (p / 5 != InterlockedExchange(&g_pct, p) / 5) PostMessageW(tell, WM_APP_UPDATE, 0, 0);
            }
        }
    }
    if (r) close(r);
    if (c) close(c);
    if (s) close(s);
    return ok;
}

static std::string valueAt(const std::string& s, size_t i) {  // the text after "key":
    while (i < s.size() && s[i] == ' ') i++;
    if (i >= s.size() || s[i] != '"') return "";
    size_t e = s.find('"', i + 1);
    return e == std::string::npos ? "" : s.substr(i + 1, e - i - 1);
}

static int look(Release& r) {
    std::string j;
    if (!fetch(L"api.github.com", "/repos/" REPO "/releases/latest", 4 << 20, 0, j)) return E_NET;
    // A quote inside a JSON text is written as \", so "key": can only be a real key.
    size_t t = j.find("\"tag_name\":");
    if (t == std::string::npos) return E_RELEASE;
    r.tag = valueAt(j, t + 11);
    if (r.tag.empty() || r.tag[0] != 'v' || !(r.ver = verParse(r.tag.substr(1)))) return E_RELEASE;
    if (r.ver <= verParse(APP_VERSION)) return E_NONE;
    size_t u = j.find("\"https://github.com/" REPO "/releases/download/" + r.tag + "/" ASSET "\"");
    size_t d = u == std::string::npos ? u : j.rfind("\"digest\":", u);
    if (d == std::string::npos) return E_RELEASE;
    r.sum = valueAt(j, d + 9);
    if (r.sum.compare(0, 7, "sha256:") || r.sum.size() != 7 + 64) return E_RELEASE;
    r.sum.erase(0, 7);
    return E_NONE;
}

static std::string sha256(const std::string& data) {
    auto open = SYS("bcrypt.dll", BCryptOpenAlgorithmProvider); auto shut = SYS("bcrypt.dll", BCryptCloseAlgorithmProvider); auto hash = SYS("bcrypt.dll", BCryptHash);
    BCRYPT_ALG_HANDLE a = 0;
    if (!open || !shut || !hash || open(&a, BCRYPT_SHA256_ALGORITHM, 0, 0) < 0) return "";
    UCHAR h[32];
    std::string o;
    if (hash(a, 0, 0, (PUCHAR)data.data(), (ULONG)data.size(), h, sizeof h) >= 0) for (UCHAR c : h) { o += "0123456789abcdef"[c >> 4]; o += "0123456789abcdef"[c & 15]; }
    shut(a, 0);
    return o;
}

static uint64_t fileVer(const wstr& f) {
    auto size = SYS("version.dll", GetFileVersionInfoSizeW); auto get = SYS("version.dll", GetFileVersionInfoW); auto ask = SYS("version.dll", VerQueryValueW);
    DWORD z, n = size && get && ask ? size(f.c_str(), &z) : 0;
    std::vector<char> b(n);
    VS_FIXEDFILEINFO* i = 0;
    UINT l = 0;
    if (!n || !get(f.c_str(), 0, n, b.data()) || !ask(b.data(), L"\\", (void**)&i, &l) || !i) return 0;
    return verNum(HIWORD(i->dwFileVersionMS), LOWORD(i->dwFileVersionMS), HIWORD(i->dwFileVersionLS));
}

static HANDLE run(const wstr& exe, const wstr& args) {  // a virus scanner can hold a new exe here for a while, so never on the UI thread
    wstr c = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), &c[0], 0, 0, FALSE, 0, 0, 0, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}
static bool starts(const wstr& exe) {  // does the new version run on this PC at all?
    HANDLE p = run(exe, L"--probe");
    if (!p) return false;
    DWORD code = 1;
    const bool ended = WaitForSingleObject(p, 120000) == WAIT_OBJECT_0;
    if (ended) GetExitCodeProcess(p, &code); else TerminateProcess(p, 1);
    CloseHandle(p);
    return ended && !code;
}

static int load(const Release& r, HWND tell) {  // next to the exe; a file with another checksum is never written
    std::string b;
    if (!fetch(L"github.com", "/" REPO "/releases/download/" + r.tag + "/" ASSET, 50 << 20, tell, b)) return E_NET;
    std::string sum = sha256(b);
    if (sum.empty() || _stricmp(sum.c_str(), r.sum.c_str())) return E_RELEASE;
    const wstr exe = exePath(), f = exe + L".new";
    if (exe.empty() || !writeFile(f, b)) { DeleteFileW(f.c_str()); return E_WRITE; }
    if (fileVer(f) != r.ver) { DeleteFileW(f.c_str()); return E_RELEASE; }  // it would offer the same update forever
    InterlockedExchange(&g_pct, 100);
    PostMessageW(tell, WM_APP_UPDATE, 0, 0);
    if (!starts(f)) { DeleteFileW(f.c_str()); return E_RUN; }
    return E_NONE;
}

static int swapIn(bool desktop) {  // the new version starts and waits for this one to close
    // A running exe cannot be overwritten, but it can be renamed.
    const wstr exe = exePath(), fresh = exe + L".new", old = exe + L".old";
    if (GetFileAttributesW(fresh.c_str()) == INVALID_FILE_ATTRIBUTES || !MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) return E_SWAP;
    if (MoveFileExW(fresh.c_str(), exe.c_str(), 0))
        if (HANDLE p = run(exe, L"--after " + std::to_wstring(GetCurrentProcessId()) + (desktop ? L" --desktop" : L""))) { CloseHandle(p); return E_NONE; }
    MoveFileExW(old.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING);  // back to how it was
    return E_SWAP;
}

struct Job { HWND tell; int what; bool desktop; Release rel; };
static DWORD WINAPI work(void* p) {
    Job* j = (Job*)p;
    Answer* a = new Answer;
    a->job = j->what;
    a->rel = j->rel;
    a->error = j->what == J_LOOK ? look(a->rel) : j->what == J_LOAD ? load(j->rel, j->tell) : swapIn(j->desktop);
    if (!PostMessageW(j->tell, WM_APP_UPDATE, 0, (LPARAM)a)) delete a;
    delete j;
    return 0;
}

// ================================================================ UI thread
static void fail(const wchar_t* why) { g_state = UP_FAILED; g_why = why; }

void updateClick(HWND tell, bool desktop) {
    if (g_state == UP_CHECKING || g_state == UP_LOADING || g_state == UP_STARTING) return;
    const int what = g_state == UP_FOUND ? J_LOAD : g_state == UP_READY ? J_SWAP : J_LOOK;
    Job* j = new Job{ tell, what, desktop, what == J_LOOK ? Release() : g_new };
    InterlockedExchange(&g_pct, 0);
    HANDLE t = CreateThread(0, 0, work, j, 0, 0);
    if (!t) { delete j; return; }
    CloseHandle(t);
    g_state = what == J_LOAD ? UP_LOADING : what == J_SWAP ? UP_STARTING : UP_CHECKING;
}

bool updateDone(LPARAM l) {
    Answer* a = (Answer*)l;
    if (!a) return false;  // only the percentage changed
    if (a->error == E_NET) fail(L"Can't reach GitHub. Check your connection and try again.");
    else if (a->error == E_WRITE) fail(L"Can't write in the folder of this app.");
    else if (a->error == E_RUN) fail(L"The new version did not start on this PC, so nothing was changed. Your antivirus may have blocked it.");
    else if (a->error == E_SWAP) fail(L"Couldn't replace the app, so nothing was changed. Try again.");
    else if (a->error) fail(L"The release on GitHub can't be used. Try again later.");
    else if (a->job == J_SWAP) { delete a; return true; }
    else if (a->job == J_LOAD) g_state = UP_READY;
    else { g_new = a->rel; g_state = g_new.ver > verParse(APP_VERSION) ? UP_FOUND : UP_LATEST; }
    delete a;
    return false;
}

bool updateWaiting() { return g_state >= UP_FOUND && g_state <= UP_STARTING; }

wstr updateLabel() {
    switch (g_state) {
    case UP_CHECKING: return L"Checking...";
    case UP_FOUND: return L"Update to " + verText(g_new.ver);
    case UP_LOADING: if (g_pct == 100) return L"Checking the Download...";
        return L"Downloading " + std::to_wstring(g_pct) + L"%";
    case UP_READY: return L"Restart to Update";
    case UP_STARTING: return L"Starting...";
    }
    return L"Check for Updates";
}

wstr updateText() {
    switch (g_state) {
    case UP_LATEST: return L"You have the latest version.";
    case UP_FOUND: return L"A newer version is on GitHub. Click to download it.";
    case UP_LOADING: case UP_STARTING: return L"You can keep using the app.";
    case UP_READY: return L"Version " + verText(g_new.ver) + L" is downloaded. The app closes and opens again.";
    case UP_FAILED: return g_why;
    }
    return L"";
}

void updateAfter(DWORD pid) {  // started by the version before this one
    if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) { WaitForSingleObject(p, 20000); CloseHandle(p); }
}

static DWORD WINAPI clean(void* p) {
    wstr* old = (wstr*)p;
    for (int i = 0; i < 30 && !DeleteFileW(old->c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; i++) Sleep(500);  // its guard needs a moment to end
    delete old;
    return 0;
}
void updateClean() {  // what an update leaves behind
    const wstr exe = exePath();
    if (exe.empty()) return;
    DeleteFileW((exe + L".new").c_str());
    if (GetFileAttributesW((exe + L".old").c_str()) == INVALID_FILE_ATTRIBUTES) return;
    wstr* old = new wstr(exe + L".old");
    if (HANDLE t = CreateThread(0, 0, clean, old, 0, 0)) CloseHandle(t); else delete old;
}
