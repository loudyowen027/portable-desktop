// Desktops: pages with shortcuts, each with its own background.
#pragma once
#include "draw.h"

struct DeskItem {
    int id = 0;                    // only while the app runs
    wstr path, name;
    int col = -1, row = -1;        // cell chosen by the user; -1 = first free one
    int sc = -1, sr = -1;          // cell where it is shown now; -1 = no room in this window
    bool on = false, was = false;  // selected; and before a box was drawn
    int asked = 0;                 // icon size that was requested, device pixels
    Surf icon, img;                // icon from Windows; finished picture with the name under it
};
struct DeskPage {
    int id = 0;                    // stays the same for good: names the wallpaper file
    wstr name;
    int theme = 0, base = 0, contain = 0, dim = 35, blur = 0, coverDim = 40, coverBlur = 6;
    uint32_t color = 0xFFFFFF;
    wstr wallpaper;
    std::vector<DeskItem> items;
};
enum { MAX_PAGES = 9 };
extern std::vector<DeskPage> g_pages;  // never empty after deskLoad
extern int g_page;                     // the one on screen

void deskLoad(const wstr& dir);
void deskSave();
int deskNewId();
int deskNewItem();
bool deskMake(const wstr& file, DeskItem& out);  // shortcut files are copied, so the original may be deleted
void deskDiscard(DeskItem&);                     // before an item is removed: its copy goes to the Recycle Bin
void deskFree(DeskItem&);                        // pictures only
wstr deskName(const wstr& file);
std::vector<wstr> deskWindowsFiles();            // what is on the Windows desktop
void deskOpen(const wstr& file, const wchar_t* verb);
wstr deskTarget(const wstr& file);             // the file or folder behind a shortcut or an installed app, empty when there is none
void deskReveal(const wstr& path);             // opens its folder and selects it

struct DeskIcon { int id, size; Surf img; };     // WM_APP_ICON, lParam = DeskIcon* (receiver releases and deletes)
void deskAskIcon(HWND target, int id, const wstr& file, int size, int kind = 0);  // kind 1 = it always answers, without a picture when there is none; 2 = that too, and what is in the file instead of its icon
