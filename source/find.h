// Finds files by name while the user types: every name on the drives is kept in memory. No administrator rights, no service.
#pragma once
#include "app.h"

#define WM_APP_FOUND (WM_APP + 10)      // lParam = Found*  (receiver deletes)

enum { FS_BEST, FS_NAME, FS_DATE, FS_SIZE };  // the order of what was found
struct FindHit { wstr path; uint64_t size; uint32_t time; bool dir; };  // time = seconds since 1970
struct Found {
    unsigned seq = 0;                   // the question it answers
    std::vector<FindHit> hits;          // the first FIND_MOST of them
    size_t total = 0;
    float ms = 0;                       // how long it took
    bool known = true;                  // false = the folder is on a drive that is not in the index
};
enum { FIND_MOST = 2000 };
struct FindState { size_t files = 0; bool first = false, busy = false; unsigned version = 0; };  // first = a drive is read for the first time; busy = a drive is read again; version changes with the files

void findStart(const wstr& dir);        // dir = where the index is kept. Once; later calls do nothing
void findAsk(HWND to, unsigned seq, const wstr& text, const wstr& folder, int order, bool down);  // folder empty = everywhere. A new question ends the one before
FindState findState();
void findNear(const wstr& path);        // this folder is open: what came into it while nobody watched goes into the index before the rest
bool findWatches(const wstr& path);     // it is on a disk that stays in this PC, so an open folder there is in nobody's way
