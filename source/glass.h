// Sheets of glass: the look itself, floating panes made of it, and the menus.
#pragma once
#include "draw.h"
#include <functional>

float glassLuma(const Surf& s, float x, float y, float w, float h);  // average brightness 0..255 of a part, 96-dpi units
bool glassScreen(Surf& s);                                           // fills s with what is on the screen at s.x, s.y
// back = what lies behind, blurred, in the same pixels as s. darkInk = the things on it will be dark; else it is smoked glass that never turns white, however bright it is behind it. body 0..1 = how much it hides.
void glassSheet(Surf& s, const Surf& back, float x, float y, float w, float h, float r, bool darkInk, float body);
void glassPic(Surf& s, const Surf& pic, int x, int y);  // a tray icon, device pixels. A plain dark one turns light
void glassEdge(Surf& pic, float most = .7f);  // gives a dark picture a bright edge, or it would get lost on the glass
void glassDrop(Surf& s, float x, float y, float w, float h, float r, float lit);  // a small piece of clear glass: a button, or what the mouse is on
// The same drop as a lens over a picture: what is under it bends along the edge, and a bright background gets a little darker, so that it can be seen on white too.
// bend 0..1 = how much it bends, a = how much of the lens is there.
void glassLens(Surf& s, float x, float y, float w, float h, float r, float lit, float bend, float a);
// The drop under the mouse. Every edge hangs on its own spring and the one in front pulls harder: on its way to the next thing it stretches like a liquid.
struct Glide {
    float r = 12, a = 0;               // a = how visible it is
    bool on = false, down = false;     // down = it is pressed
    void aim(float x, float y, float w, float h, float round, int key, bool tight = false);  // where it belongs. The same key and size: that thing has moved, and the drop goes along at once. tight = also when its size changes
    void off() { on = false; }
    void put();                        // there at once
    bool step(float ms);               // true = it still moves
    bool moving() const;
    bool box(float& x, float& y, float& w, float& h) const;  // as it is now; false = nothing to see
private:
    float to[4] = {}, e[4] = {}, v[4] = {}, p = 0;  // left, top, right, bottom
    int key = 0;
};
// A label of glass with a whole name, for a name that was cut off.
struct Tip { wstr t; float x = 0, y = 0, w = 0, h = 0; };
Tip glassTipAt(const wstr& t, float cx, float top, float minW, float minH, float left, float topMost, float right, float bottom);  // within these limits
void glassTip(Surf& s, const Tip& t, float a);
void glassTone(int blur, int dark);           // percent, what the user chose for the glass with something moving behind it
float glassDark(float more = 0);              // how much such glass hides, for glassSmoke()
void glassText(int shadow);                    // percent, how strong the user wants the shadow under text on glass
float glassInk(bool moving = true);           // Surf::shade for text on it: the clearer the glass, the more it needs. moving = false: on glass that hides more
void glassSmoke(Surf& s, float x, float y, float w, float h, float r, float a, float edge = 1);  // dark and see-through, for things that stand over a moving picture; a = how much it hides, edge = how bright its rim is

enum Ico { IC_WIFI, IC_BT, IC_SOUND, IC_MUTE, IC_SUN, IC_BATTERY, IC_SHOT, IC_GEAR, IC_POWER, IC_SEARCH, IC_LEFT, IC_RIGHT, IC_LOCK, IC_AWAKE, IC_FOLDER, IC_TASKS, IC_CHECK, IC_CLOCK, IC_TIMER, IC_STOPWATCH, IC_FOCUS, IC_ALARM, IC_BELL, IC_PIN, IC_CLOSE, IC_PREV, IC_NEXT, IC_PLAY, IC_PAUSE, IC_PLUS, IC_HIDE, IC_SLIDERS, IC_SHRINK, IC_LEAVE, IC_SIZE, IC_REFRESH,
    IC_UP, IC_CUT, IC_COPY, IC_PASTE, IC_EDIT, IC_TRASH, IC_GRID, IC_LIST, IC_DRIVE, IC_FILE, IC_PICTURE, IC_MUSIC, IC_VIDEO, IC_DESKTOP, IC_DOWNLOAD, IC_PC, IC_MIN, IC_MAX };
void glassIcon(Surf& s, int ico, float x, float y, float size, Col c);

static const float PANE_EDGE = 26;     // room around a pane for its shadow
// A window of glass above everything else. It closes when the user goes elsewhere.
enum { SL_NONE, SL_RIGHT, SL_UP, SL_CARRY };  // a slider from left to right, from the bottom up; SL_CARRY = it can be dragged elsewhere
struct Zone { float x, y, w, h; int id, arg, slide; };
struct Live;
struct Pane {
    HWND wnd = 0;
    float w = 0, h = 0;
    ULONGLONG closedAt = 0;
    Zone hot = {}, held = {};          // id 0 = none
    std::vector<Zone> zones;
    struct Tile { float x, y, w, h, r; };
    bool through = false;              // the mouse goes through its shadow
    bool normal = false;               // a window among the others: not above them, in the dock and in Alt+Tab, it can be minimized. Set before show()
    std::vector<Tile> tiles;           // several pieces of glass instead of one sheet; set before show()
    virtual ~Pane() {}
    bool show(float w, float h, int left, int top, float round, bool active, float body = 1);  // left, top = device pixels on the screen
    void close();
    void redraw();
    void shift(int dx, int dy);        // device pixels: it goes elsewhere on the screen
    bool reshape(float w, float h, int left, int top);  // another size while it stays open; redraw() comes after it. Without alive() it wants a new show() in the end
    bool alive() const { return live != 0; }
    Zone over(float x, float y) const { for (size_t i = zones.size(); i--;) { const Zone& z = zones[i]; if (x >= z.x && x < z.x + z.w && y >= z.y && y < z.y + z.h) return z; } return Zone{}; }
    bool zone(float x, float y, float w, float h, int id, int arg = 0, int slide = 0);  // while painting; true = the mouse is on it
    void lens(Surf&, float x, float y, float w, float h, float r);  // while painting: the drop of glass goes there. Only for what the mouse is on
    void slide(Surf&, float x, float y, float w, float h, float r, Col c);  // while painting: the mark on the chosen one, it flows over when another is chosen
    void tip(const wstr& t, float cx, float top, float minW, float minH);  // while painting: the whole name of what the mouse is on
    Glide glow, pill;                  // the drop under the mouse; the mark on the chosen one of several
    bool aimed = false;                // while painting: the drop has a place
    float solid = 0;                   // 0..1 = how much more it hides than glass does, for what has to be read well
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
    virtual void leaving() {}          // the window is about to go
    virtual void closed() {}
    virtual bool stays() { return false; }  // the focus went elsewhere; true = it stays open and decides in watch() when to close
    virtual void watch() {}
    virtual bool other(UINT, WPARAM, LPARAM) { return false; }
    LRESULT proc(UINT, WPARAM, LPARAM);
    bool full = false;                 // it fills the screen: no gap, no round corners, no shadow
private:
    void plate(Surf* back);
    Surf s, base;
    float thick = 1;
    bool resized = false, iconic = false;
    float bend = 0;                    // how round its corners are
    HBITMAP bmp = 0; HDC dc = 0;
    int px = 0, py = 0;
    ULONGLONG born = 0;
    bool closing = false, carrying = false;
    float downX = 0, downY = 0;
    float cut[4] = {}; bool cutOn = false;  // the part of the pane the drop may be seen in
    Tip name; bool named = false; float nameA = 0; ULONGLONG nameAt = 0;
    void frame();
    void still();
    ULONGLONG flowAt = 0;              // microseconds, 0 = nothing moves
    HBITMAP bmp2 = 0; HDC dc2 = 0; uint32_t* p2 = 0; float fromX = .5f, fromY = 1;  // while it opens: a smaller picture that grows out of this point
    Live* live = 0; bool settled = false;  // what moves behind it, seen through the glass; 0 = a picture of it
    void present();
    void edges();
    void flow();
    void grown();
};

// A line of text that is edited like any other: click, select with the mouse, arrows, copy and paste. Its zone is an SL_RIGHT one that it makes itself.
struct Field {
    wstr t;
    size_t most = 60;                  // no longer than this when something is pasted
    bool on = false, lit = true;       // on = it was clicked: the arrows belong to it. lit = the caret blinks
    void paint(Pane& p, Surf& s, int id, const wchar_t* hint, float x, float y, float w, float h, float size);
    void mouse(float pos, bool end);   // from Pane::drag()
    bool key(HWND wnd, WPARAM k, bool& changed);  // true = it was for the text
    bool type(wchar_t c, size_t most); // true = the text is another one
    void set(const wstr& v) { t = v; at = from = (int)t.size(); }
    void clear() { set(L""); }
    void pick(int a, int b) { from = a; at = b; fix(); lit = true; }  // selects this part
private:
    int at = 0, from = 0;              // the caret; the other end of what is selected
    float w = 1, off = 0, size = 13; bool held = false; ULONGLONG when = 0;
    float wide(int n) const;
    bool cut();
    void fix() { at = max(0, min(at, (int)t.size())); from = max(0, min(from, (int)t.size())); }
    static int max(int a, int b) { return a > b ? a : b; }
    static int min(int a, int b) { return a < b ? a : b; }
};
struct MenuItem {                      // id 0 without text = a line between groups
    int id = 0;
    wstr text, hint;
    bool off = false, check = false;
    std::vector<MenuItem> sub;
    const Surf* pic = 0;               // instead of the check mark; it has to live as long as the menu
    bool wait = false;                 // what it does is only known when the news came: a click before that is carried out then
};
enum { MENU_AT, MENU_ABOVE };          // top left corner at the point; or centred above it
int glassMenu(const std::vector<MenuItem>& items, POINT at, int how = MENU_AT, HANDLE news = 0, const std::function<std::vector<MenuItem>()>& then = {});  // waits for the choice, 0 = none. When news is signalled the open menu changes into what then() gives
bool glassMenuOpen();
void glassCarry(const Surf* pic, POINT at);  // a small picture that follows the mouse while it is dragged; 0 = it is over
