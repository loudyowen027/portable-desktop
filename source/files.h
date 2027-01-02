// The file explorer: a window of glass with tabs, and a search that answers while the user types.
#pragma once
#include "app.h"

void filesInit(const wstr& dir);        // where its settings are kept. Costs nothing until it is opened
void filesShow(POINT at, bool tab = false);               // on this screen; when it is open already it comes to the front
void filesReveal(POINT at, const wstr& dir, const wstr& name);  // that folder, with name selected
HWND filesWnd();                        // 0 = closed
