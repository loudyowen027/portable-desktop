// Sheets of glass: the look itself, floating panes made of it, and the menus.
#pragma once
#include "draw.h"

float glassLuma(const Surf& s, float x, float y, float w, float h);  // average brightness 0..255 of a part, 96-dpi units
bool glassScreen(Surf& s);                                           // fills s with what is on the screen at s.x, s.y
// back = what lies behind, blurred, in the same pixels as s. darkInk = the things on it will be dark; else it is smoked glass that never turns white, however bright it is behind it. body 0..1 = how much it hides.
void glassSheet(Surf& s, const Surf& back, float x, float y, float w, float h, float r, bool darkInk, float body);
void glassPic(Surf& s, const Surf& pic, int x, int y);  // a tray icon, device pixels. A plain dark one turns light
void glassEdge(Surf& pic, float most = .7f);  // gives a dark picture a bright edge, or it would get lost on the glass
void glassDrop(Surf& s, float x, float y, float w, float h, float r, float lit);  // a small piece of clear glass: a button, or what the mouse is on
void glassSmoke(Surf& s, float x, float y, float w, float h, float r, float a);  // dark and see-through, for things that stand over a moving picture; a = how much it hides

enum Ico { IC_WIFI, IC_BT, IC_SOUND, IC_MUTE, IC_SUN, IC_BATTERY, IC_SHOT, IC_GEAR, IC_POWER, IC_SEARCH, IC_LEFT, IC_RIGHT, IC_LOCK, IC_AWAKE, IC_FOLDER, IC_TASKS, IC_CHECK, IC_CLOCK, IC_TIMER, IC_STOPWATCH, IC_FOCUS, IC_ALARM, IC_BELL, IC_PIN, IC_CLOSE, IC_PREV, IC_NEXT, IC_PLAY, IC_PAUSE, IC_PLUS, IC_HIDE, IC_SLIDERS, IC_SHRINK, IC_LEAVE, IC_SIZE, IC_REFRESH };
void glassIcon(Surf& s, int ico, float x, float y, float size, Col c);

static const float PANE_EDGE = 26;     // room around a pane for its shadow
// A window of glass above everything else. It closes when the user goes elsewhere.
enum { SL_NONE, SL_RIGHT, SL_UP, SL_CARRY };  // a slider from left to right, from the bottom up; SL_CARRY = it can be dragged elsewhere
struct Zone { float x, y, w, h; int id, arg, slide; };
struct Pane {
    HWND wnd = 0;
    float w = 0, h = 0;
    ULONGLONG closedAt = 0;
    Zone hot = {}, held = {};          // id 0 = none
    std::vector<Zone> zones;
    struct Tile { float x, y, w, h, r; };
    bool through = false;              // the mouse goes through its shadow
    std::vector<Tile> tiles;           // several pieces of glass instead of one sheet; set before show()
    virtual ~Pane() {}
    bool show(float w, float h, int left, int top, float round, bool active, float body = 1);  // left, top = device pixels on the screen
    void close();
    void redraw();
    bool zone(float x, float y, float w, float h, int id, int arg = 0, int slide = 0);  // while painting; true = the mouse is on it
    Col ink(float a = 1) const { return { 0xFFFFFF, a }; }
    Col plate(float a = 1) const { return { 0xFFFFFF, .12f * a }; }
    // what a pane does
    virtual void paint(Surf&) = 0;     // 0, 0 = its top left corner
    virtual void act(int, int) {}
    virtual void drag(int, float, bool) {}  // slider: position 0..1, true = let go
    virtual void carry(float, float, int) {}  // held is dragged: 0 = moves, 1 = let go, 2 = given up
    virtual void context(int, int) {}
    virtual LPCWSTR cursor() { return hot.id ? IDC_HAND : IDC_ARROW; }
    virtual void wheel(int) {}
    virtual bool key(WPARAM) { return false; }
    virtual void type(wchar_t) {}
    virtual void tick() {}             // twice a second
    virtual void closed() {}
    virtual bool stays() { return false; }  // the focus went elsewhere; true = it stays open and decides in watch() when to close
    virtual void watch() {}
    virtual bool other(UINT, WPARAM, LPARAM) { return false; }
    LRESULT proc(UINT, WPARAM, LPARAM);
private:
    Surf s, base;
    HBITMAP bmp = 0; HDC dc = 0;
    int px = 0, py = 0;
    ULONGLONG born = 0;
    bool closing = false, carrying = false;
    float downX = 0, downY = 0;
    void present();
};

struct MenuItem {                      // id 0 without text = a line between groups
    int id = 0;
    wstr text, hint;
    bool off = false, check = false;
    std::vector<MenuItem> sub;
};
enum { MENU_AT, MENU_ABOVE };          // top left corner at the point; or centred above it
int glassMenu(const std::vector<MenuItem>& items, POINT at, int how = MENU_AT);  // waits for the choice, 0 = none
bool glassMenuOpen();
void glassCarry(const Surf* pic, POINT at);  // a small picture that follows the mouse while it is dragged; 0 = it is over
