// Desktop mode: the dock with pinned and running apps, and the Windows taskbar that stays away meanwhile.
#pragma once
#include "draw.h"

enum { DK_LEAVE = 1, DK_CLOSE, DK_SETTINGS, DK_TOP, DK_LOW, DK_PIN, DK_MAGNIFY, DK_SIZE, DK_SCREENS, DK_FULL };  // WM_APP_DOCK, wParam: what the user chose in the dock; DK_TOP, DK_LOW = the desktop has to go in front, or back behind the apps; DK_PIN = the dock stays, or no longer (lParam 0), or 1 + the mode of dockModeName(); DK_SIZE, DK_SCREENS: lParam = the new value; DK_FULL = Windows started the app, but it was open already: to desktop mode

void dockInit(const wstr& dir);                // where the pins are kept; also repairs the taskbar after a crash
void dockEnter(HWND desktop, HMONITOR on);
void dockLeave();                              // the taskbar comes back
void dockEmergency();                          // only the taskbar, as quickly as possible: the app is crashing
bool dockOn();
void dockLook(int iconSize, bool magnify, bool hide, bool bar, uint32_t screens);  // 96-dpi units; hide = it slides away while an app needs its place; screens = those that belong to the desktop besides its own
inline const wchar_t* dockModeName(int i) { return i == 0 ? L"Auto-hide" : i == 1 ? L"Floating" : L"Full Bar"; }  // both others stay in view
void dockTry(int iconSize);                    // only shows it, while the user is still choosing; dockLook() makes it so
uint32_t screenBit(HMONITOR m);                // which bit of screens
float dockRoom();                              // height that is kept free at the bottom, 96-dpi units; 0 while off
void dockSetup(bool on);                       // the settings were opened or closed
void dockWinKey(bool on);                      // the Windows key opens our Start instead of that of Windows
void dockGlass();                              // glassTone() was called
void dockMoved();                              // the screens changed
void dockRepaint();                            // the background changed
bool dockPin(const wstr& file);                // false = it was there already
bool dockShowApp(const wstr& id, const wstr& name);  // to the open window of an app, or starts it; id = as in its notifications, may be empty
void dockUnread(int n);                        // notifications the user has not seen, for the clock
bool dockCovers(const RECT& r);                // an app is in front of this part of the desktop
void dockNote(const Toast& t, bool seen);      // a banner where the user looks; seen = it can be read on the desktop already
void dockAsk();                                // Alt+F4 on the desktop: leave or close?
void dockRaise();                              // brings the desktop in front of the apps
HWND dockRaised();                             // the dock, while the desktop is in front (Win+D, settings); 0 otherwise
int dockGuard(DWORD pid, const wstr& dir);     // a second, tiny process: gives the taskbar back when the app dies

bool startupOn();                              // start with Windows
void startupSet(bool on);
void startupKeep();                           // after an update, or when the app was moved
void startupWait();                           // until the taskbar of Windows is there

void dockBehindOn(Surf& s, int w, int h);      // main.cpp: the same for another screen, of this size
void dockBehind(Surf& s);                      // main.cpp: draws the plain background of the desktop, in its client pixels
