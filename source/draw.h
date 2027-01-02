// Small software renderer: no GPU, no Direct2D, no browser engine. Everything takes 96-dpi units and is scaled by S.
#pragma once
#include "app.h"
#include <dwrite_2.h>

extern float S;  // dpi scale

struct Col { uint32_t rgb; float a; };

struct Surf {
    int x = 0, y = 0, w = 0, h = 0;      // position and size in device pixels
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;  // clip, device pixels, same space as x/y
    uint32_t* p = 0;                      // premultiplied BGRA
    float shade = 0;                      // 0..1: light text and icons cast a soft shadow this strong, for text on glass
    void alloc(int X, int Y, int W, int H);
    void release();
    void clip(float X, float Y, float W, float H);
    void unclip() { cx0 = x; cy0 = y; cx1 = x + w; cy1 = y + h; }
};

enum { AL_LEFT, AL_CENTER, AL_RIGHT };
struct TextOpt { float size = 12.5f; int weight = 400; int align = AL_LEFT; int maxLines = 1; const wchar_t* family = 0; };

bool drawInit();
IDWriteFactory* dw();
void fillRect(Surf&, float x, float y, float w, float h, Col);
void roundRect(Surf&, float x, float y, float w, float h, float r, Col fill, Col border = { 0, 0 });
void softShadow(Surf&, float x, float y, float w, float h, float r, float spread, float alpha);
void line(Surf&, const float* pts, int n, bool closed, float width, Col);  // n points, round joins
void circle(Surf&, float cx, float cy, float r, float width, Col);          // width 0 = filled
void triangle(Surf&, const float* pts, Col);                                 // 3 points, clockwise
void roundCorners(Surf&, float r);                                          // cuts the corners off a picture
void columns(Surf&, const float* tall, const float* opacity, int bottom, float full, Col, float edge);  // one height and opacity per device pixel column, for the visualizer
void blit(Surf& dst, const Surf& src, int atX, int atY, float alpha, bool opaque = false);  // opaque = src has no see-through pixels
SIZE textSize(const wstr&, float maxW, const TextOpt&);                     // device pixels
void text(Surf&, const wstr&, float x, float y, float w, Col, const TextOpt&);
void textLook(int size, int weight);                                        // what the user chose for all small text: percent, and how much heavier (0, 100, 200)
// A soft shadow under whatever is drawn on the surface that shadowOn() gives; shadowOff() lays it down. 0 = out of sight. Box in device pixels.
Surf* shadowOn(const Surf& s, float x, float y, float w, float h);
void shadowOff(Surf& s, float a);
// Something in one colour that was drawn before, with its shadow: text and icons. Drawing it again from scratch for every frame is slow.
struct Stencil { int x = 0, y = 0, w = 0, h = 0, base = 0; bool no = false; std::vector<uint8_t> ink, edge, cloud; };  // x, y = from its origin; no = it cannot be kept
Stencil* stencilOf(const std::wstring& key);                                // 0 = not there yet
Stencil* stencilAdd(const std::wstring& key, const Surf& drawn);            // drawn in white on an empty surface
void stencilPut(Surf& s, Stencil& k, int atX, int atY, Col c, float shadow);  // shadow 0 = none
inline bool castsShadow(const Surf& s, Col c) { return s.shade > 0 && (c.rgb >> 16 & 255) * 3 + (c.rgb >> 8 & 255) * 6 + (c.rgb & 255) > 1500; }

// Large text drawn from the font outlines, with every digit the same width.
struct BigText { int w, h; float ascent; };
BigText bigTextSize(const wstr& s, const wchar_t* family, float size);
void bigText(Surf&, const wstr& s, const wchar_t* family, float size, float devX, float devBaseline, Col);

void blurMask(uint8_t* m, int w, int h, int radius);
void blurColor(Surf&, int radius);
bool loadImage(const wstr& path, int w, int h, bool contain, Surf& out);    // scaled to w x h device pixels
bool loadImage(const std::vector<uint8_t>& file, int w, int h, Surf& out);  // same, from an image file held in memory
