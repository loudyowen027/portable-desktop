// The panels that open from the dock: Start, quick settings, and the calendar with notifications.
#pragma once
#include "app.h"

enum { PN_NONE, PN_START, PN_QUICK, PN_CLOCK, PN_TRAY };
void panelWarm(HMONITOR on);            // desktop mode begins: reads ahead what takes long
void panelToggle(int which, POINT at);  // at = middle of the lower edge, device pixels on the screen
int panelOpen();                        // PN_...
void panelClose();
HWND panelWindow();                     // the one that is open
ULONGLONG panelStartShut();             // when Start was closed last
void panelTray();                       // the tray icons changed
void panelNote(const Toast& t);         // a notification for the list; kept in memory only
void panelSeen(const Toast& t);         // the user has seen this one
void panelSeen(const wstr& aumid, const wstr& exe, const wstr& name);  // the user went to this app: its notifications are no news anymore
void panelInit(const wstr& dir);        // where the arrangement of Start is kept
void panelMedia(const Media& m, bool cover);  // what is playing; cover = the picture is another one
void panelScreen(HMONITOR m);           // the dock went to this screen
int panelLocationOn();                  // in a copy with administrator rights: turns on Location for the whole PC, 0 = it is on
bool panelRun(const wstr& name);        // starts the installed app with this name

// main.cpp and dock.cpp do these
bool awakeOn();
void awakeSet(bool on);
int dockMode();                         // how the dock stands, see dockModeName()
void dockModeSet(int mode);
void dockApp(int what, POINT at);        // DK_SETTINGS, DK_LEAVE, DK_CLOSE: about this app itself, asked on the screen of that point
bool dockTrayOver(POINT at, bool show);  // a tray icon let go there goes into the dock; show = the dock says so
void toolShow(int view);                // V_...: the desktop comes in front with this tool
void deskAddApp(const wstr& file, const wstr& name);
bool dockPinApp(const wstr& file, const wstr& name, const wstr& aumid);
