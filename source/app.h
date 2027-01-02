// Portable Desktop - shared declarations
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <stdint.h>
#include <string>
#include <vector>

#define APP_VERSION "3.27.0"          // shown in Settings; keep app.rc and app.manifest the same

#ifndef APP_ID
#define APP_ID L"PortableDesktop"    // build with another one to run a test copy next to the real app
#endif

#define WM_APP_TOAST (WM_APP + 1)   // lParam = Toast*  (receiver deletes)
#define WM_APP_STATUS (WM_APP + 2)  // status text changed; wParam = 1 when "last notification" found nothing
#define WM_APP_CLOSELIST (WM_APP + 3)
#define WM_APP_MEDIA (WM_APP + 4)   // lParam = Media*  (receiver deletes)

#define WM_APP_TRAY (WM_APP + 5)    // the tray icon or its notification was clicked
#define WM_APP_ICON (WM_APP + 6)    // lParam = DeskIcon*  (receiver deletes)
#define WM_APP_EDITDONE (WM_APP + 7)  // the box for a new name closes; wParam = keep the text
#define WM_APP_DOCK (WM_APP + 8)    // wParam = DK_..., from the dock
#define WM_APP_UPDATE (WM_APP + 9)  // for updateDone()
#define WM_APP_SHOWIN (WM_APP + 10)  // lParam = Shown*, see catch.h

typedef std::wstring wstr;

struct Toast {
    wstr app, title, body, image, id;    // id = the app as Windows knows it (AppUserModelID), empty when unknown
    uint32_t accent;
    FILETIME time;
    bool fresh = false;                  // in the list: not seen yet
};

struct Media {  // what is playing right now, in any app
    bool active = false, playing = false, canToggle = false, canPrev = false, canNext = false, canSeek = false;
    int64_t pos = 0, length = 0;  // milliseconds; length 0 = unknown, such as a live stream
    ULONGLONG at = 0;             // GetTickCount64() when pos was true
    int64_t now() const { int64_t p = pos + (playing ? (int64_t)(GetTickCount64() - at) : 0); return p < 0 ? 0 : p > length ? length : p; }
    wstr title, artist;
    std::vector<uint8_t> cover;  // image file as delivered by the player app
};

// Loads a system DLL from System32 only, the first time it is needed.
FARPROC sysProc(const wchar_t* dll, const char* fn);
#define SYS(dll, fn) ((decltype(&fn))sysProc(L##dll, #fn))

float screenRoom();  // how much fits on the main screen at its scale: 1 = as on a 1920 x 1080 screen at 100% or more, down to .6. For sizes nobody has chosen yet.
wstr utf16(const char* s, int n = -1);
std::string utf8(const wstr& s);
std::string readFile(const wstr& path);  // up to 1 MB; empty when it cannot be read
bool writeFile(const wstr& path, const std::string& data);

// notify.cpp
void notifyStart(HWND target);
void notifyStop();
void notifyLatest();                 // ask for the newest stored notification
bool notifyStatus(wstr& text);       // returns true when at least one source works

// media.cpp
enum { MC_PREV, MC_TOGGLE, MC_NEXT, MC_COUNT };
void mediaStart(HWND target);
void mediaStop();
void mediaCommand(int c);            // MC_...
void mediaSeek(int64_t ms);

// update.cpp
void updateClick(HWND tell, bool desktop);  // check, download what was found, or start it
bool updateDone(LPARAM l);           // for WM_APP_UPDATE; true when the new version waits for this one to close
bool updateWaiting();                // there is a newer version
wstr updateLabel();
wstr updateText();                   // empty when there is nothing to say
void updateAfter(DWORD pid);
void updateClean();

// audio.cpp
enum { BANDS = 40 };
void audioStart();
void audioStop();
void audioLevels(float* out);        // BANDS values 0..1, low to high tones; all 0 while stopped
