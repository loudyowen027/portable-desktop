// The panels that open from the dock: Start, quick settings, and the calendar with notifications.
#pragma once
#include "app.h"

enum { PN_NONE, PN_START, PN_QUICK, PN_CLOCK, PN_TRAY };
void panelWarm(HMONITOR on);            // desktop mode begins: reads ahead what takes long
void panelToggle(int which, POINT at);  // at = middle of the lower edge, device pixels on the screen
int panelOpen();                        // PN_...
void panelClose();
void panelTray();                       // the tray icons changed
void panelNote(const Toast& t);         // a notification for the list; kept in memory only
void panelInit(const wstr& dir);        // where the arrangement of Start is kept
void panelMedia(const Media& m, bool cover);  // what is playing; cover = the picture is another one
void panelScreen(HMONITOR m);           // the dock went to this screen
int panelLight(int step);               // brightness of that screen, up or down by so many percent; the new one, -1 = it cannot be changed from here
bool panelRun(const wstr& name);        // starts the installed app with this name

// main.cpp and dock.cpp do these
bool awakeOn();
void awakeSet(bool on);
void toolShow(int view);                // V_...: the desktop comes in front with this tool
void deskAddApp(const wstr& file, const wstr& name);
bool dockPinApp(const wstr& file, const wstr& name, const wstr& aumid);
