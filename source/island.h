// The small clock in a corner of the screen while the dock is away. It grows into a banner when a notification arrives.
#pragma once
#include "app.h"

struct IslandSpot {
    HMONITOR mon;
    RECT area;                         // the whole screen
    bool rest;                         // the clock belongs there now: the dock with its own clock is away
    RECT dock;                         // where the dock stands, empty while it is away
};
enum { ISLE_TIME = 1, ISLE_ALERTS = 2 };
void islandLook(int what, int corner);  // ISLE_... together, 0 = off; corner = 0 top left, 1 top right, 2 bottom left, 3 bottom right
void islandSpots(const std::vector<IslandSpot>& s, const wstr& time);  // screens that are missing here get nothing, at once
void islandWatch(POINT mouse);         // to be called many times a second
void islandCount(int unread);
bool islandNote(const Toast& t, HMONITOR on);  // false = there is no place for it on that screen
bool islandUp();                       // something of it can be seen, or waits
void islandClose();
