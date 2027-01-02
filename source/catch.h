// A folder that another app asks Windows Explorer to show ("Show in folder" in a browser) opens in our explorer instead.
#pragma once
#include "app.h"

struct Shown { HWND from; wstr dir, name; };   // from = the Explorer window, name = what was selected in it (or empty)
void catchStart(HWND to, UINT msg);            // lParam = Shown* (receiver deletes, and closes from)
void catchShow(HWND explorer);                 // it stays after all: make it visible again
void catchStop();                              // Windows Explorer is left as it was
