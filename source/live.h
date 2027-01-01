// Glass that shows what moves behind it right now. Windows blurs and bends it on the graphics card, so nothing on the screen is copied.
#pragma once
#include "draw.h"

struct Live;
struct LiveTile { float x, y, w, h, r; };                       // device pixels in the window
Live* liveOpen(int x, int y, int w, int h, const LiveTile* t, int n, HWND under = 0);  // device pixels on the screen. 0 = this PC cannot do it (or does not want see-through things): use a picture
HWND liveWnd(Live*);                                             // the window that carries it; what stands on the glass belongs above it
void liveGrow(Live*, float ax, float ay, float kx, float ky, float a);  // while it opens: as large as this around that point, a = how visible
void liveShape(Live*, const LiveTile* t);                         // the same pieces, but in other places or sizes
void liveSize(Live*, int x, int y, int w, int h, const LiveTile* t);  // the window itself gets another place and size
void liveFlat(Live*, bool on);                                    // on = no bent edge, for while it is not wholly on the main screen
void livePace(Live*, UINT ms);                                   // how often its edge is looked at again; its owner knows whether anything moves
void liveBlur(float a);                                          // for all of them: 1 = only the blurred background, 0 = clear glass, the sharp one
void liveFresh(Live*);                                           // takes up a new liveBlur()
void liveClose(Live*&);
