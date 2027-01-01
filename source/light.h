// Portable Desktop - brightness of a screen that is built in, such as the one of a laptop
#pragma once
#include "app.h"

struct BuiltIn { wstr name; int now; };   // name = what Windows calls the panel, now = percent
// These ask Windows over WMI and take a moment: call them from a thread that has started COM.
std::vector<BuiltIn> builtInLights();     // empty on a PC without such a screen
bool builtInSet(const wstr& name, int percent);
bool builtInIs(const wstr& name, HMONITOR m);  // is this panel (one of) what the monitor shows on
