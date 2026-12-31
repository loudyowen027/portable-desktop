// The icons that programs put next to the clock of the Windows taskbar.
#pragma once
#include "draw.h"

struct TrayItem {
    int id = 0;
    wstr tip;
    bool front = false;                        // straight in the dock: moved there by the user, or kept in view in Windows
    Surf img;                                  // the receiver releases it
};
enum { TR_LEFT, TR_RIGHT, TR_MIDDLE };

HWND trayReal();                               // the taskbar of Windows itself, never our stand-in
void trayInit(const wstr& dir);                // where it is written down which icons the user moved
void trayMove(int id, bool front);             // into the dock, or out of it to the hidden ones
void trayStart(HWND tell, UINT msg, const RECT& at);  // msg is posted to tell whenever the icons change
void trayStop();
void trayPlace(int id, const RECT& at);        // where an icon is on the screen; id 0 = all that have no place of their own
std::vector<TrayItem> trayItems(int size);     // size = largest side in device pixels
void trayClick(int id, int button);
bool trayMenu(POINT mouse);                    // the menu of the icon that was right-clicked last is open
