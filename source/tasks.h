// A task manager of glass: what runs, what it uses, and how busy the PC is.
#pragma once
#include "app.h"

void tasksInit(const wstr& dir);        // where its size is kept
void tasksShow(POINT at);               // on the screen of this point; once more: it closes
