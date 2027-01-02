// Portable Desktop - glass: refraction, light and blur, drawn by the processor; panes and menus made of it.
#include "glass.h"
#include "live.h"
#include <dwmapi.h>
#include <mmsystem.h>
#include <math.h>
#include <algorithm>
using std::min; using std::max;

static const float M = PANE_EDGE;

static float boxDist(float px, float py, float cx, float cy, float hw, float hh, float r) {
    float dx = fabsf(px - cx) - (hw - r), dy = fabsf(py - cy) - (hh - r);
    if (dx <= 0 || dy <= 0) return max(dx, dy) - r;
    return sqrtf(dx * dx + dy * dy) - r;
}

float glassLuma(const Surf& s, float X, float Y, float W, float H) {
    if (!s.p) return 0;
    const int x0 = max(0, (int)(X * S) - s.x), x1 = min(s.w, (int)((X + W) * S) - s.x), y0 = max(0, (int)(Y * S) - s.y), y1 = min(s.h, (int)((Y + H) * S) - s.y);
    const int dx = max(1, (x1 - x0) / 48), dy = max(1, (y1 - y0) / 24);
    double sum = 0;
    int n = 0;
    for (int y = y0; y < y1; y += dy) for (int x = x0; x < x1; x += dx, n++) { uint32_t c = s.p[(size_t)y * s.w + x]; sum += .3 * ((c >> 16) & 255) + .59 * ((c >> 8) & 255) + .11 * (c & 255); }
    return n ? (float)(sum / n) : 0;
}

bool glassScreen(Surf& s) {
    if (!s.p) return false;
    HDC from = GetDC(0), to = CreateCompatibleDC(from);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = s.w; bi.bmiHeader.biHeight = -s.h; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = 0;
    HBITMAP b = CreateDIBSection(to, &bi, DIB_RGB_COLORS, &bits, 0, 0);
    bool ok = false;
    if (b) {
        HGDIOBJ old = SelectObject(to, b);
        ok = BitBlt(to, 0, 0, s.w, s.h, from, s.x, s.y, SRCCOPY) != 0;
        GdiFlush();
        if (ok) for (size_t i = 0, n = (size_t)s.w * s.h; i < n; i++) s.p[i] = 0xFF000000 | ((uint32_t*)bits)[i];
        SelectObject(to, old);
        DeleteObject(b);
    }
    DeleteDC(to);
    ReleaseDC(0, from);
    return ok;
}

// Clear glass with a thick, round edge: the edge bends the background inwards and splits its colours a little, and a thin bright line runs along it.
// Between the edges it stays see-through. It only hides as much as the things on it need to be readable.
void glassSheet(Surf& s, const Surf& back, float X, float Y, float WW, float HH, float R, bool darkInk, float body) {
    if (!s.p) return;
    const float x0 = X * S - s.x, y0 = Y * S - s.y, x1 = x0 + WW * S, y1 = y0 + HH * S, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2, cx = x0 + hw, cy = y0 + hh, r = min(R * S, min(hw, hh));
    const float lens = min(26 * S, min(hw, hh) * .85f), bend = min(46 * S, min(hw, hh) * 1.7f), full = y1 - y0;
    const float mean = back.p ? glassLuma(back, X, Y, WW, HH) : 60;
    const float want = darkInk ? 192.f + 14 * body : 112.f - 14 * body, veilTo = darkInk ? 252.f : 24.f;
    const float veil = max(.03f + .05f * body, min(darkInk ? .62f : .46f + .14f * body, darkInk ? (want - mean) / max(1.f, veilTo - mean) : (mean - want) / max(1.f, mean - veilTo)));
    const float knee = darkInk ? 186.f : 104.f - 8 * body, soft = (darkInk ? .20f : .24f) - .06f * body, sheen = darkInk ? .05f : .09f, cool = darkInk ? 0.f : 7.f, flat = .22f * body, milk = darkInk ? .06f : .075f;
    const int bx = s.x - back.x, by = s.y - back.y;
    auto pick = [&](float x, float y, int shift) {
        x = max(0.f, min(back.w - 1.001f, x - .5f + bx)); y = max(0.f, min(back.h - 1.001f, y - .5f + by));
        const int ix = (int)x, iy = (int)y;
        const float u = x - ix, v = y - iy;
        const uint32_t* q = back.p + (size_t)iy * back.w + ix;
        auto c = [&](const uint32_t* a) { return (float)((*a >> shift) & 255); };
        return (c(q) * (1 - u) + c(q + 1) * u) * (1 - v) + (c(q + back.w) * (1 - u) + c(q + back.w + 1) * u) * v;
    };
    const float calm = darkInk ? min(1.f, 204.f / max(1.f, mean)) : 1;  // over a white page the glass is light gray, or it would melt into it
    uint32_t grain = 0x9E3779B9;
    for (int y = max(0, (int)y0); y < min(s.h, (int)ceilf(y1)); y++) for (int x = max(0, (int)x0); x < min(s.w, (int)ceilf(x1)); x++) {
        const float px = x + .5f, py = y + .5f, in = -boxDist(px, py, cx, cy, hw, hh, r), cover = min(1.f, in + .5f);
        if (cover <= 0) continue;
        float v[3] = { 40, 40, 46 }, rim = 0;
        if (in < lens) {
            float nx = boxDist(px + 1, py, cx, cy, hw, hh, r) - boxDist(px - 1, py, cx, cy, hw, hh, r), ny = boxDist(px, py + 1, cx, cy, hw, hh, r) - boxDist(px, py - 1, cx, cy, hw, hh, r);
            const float l = sqrtf(nx * nx + ny * ny) + 1e-4f, t = 1 - max(0.f, in) / lens, d = t * t * bend;
            nx /= l; ny /= l;
            if (back.p) for (int i = 0; i < 3; i++) { const float k = d * (i == 0 ? .86f : i == 1 ? 1.f : 1.16f); v[i] = pick(px - nx * k, py - ny * k, 16 - i * 8); }
            const float light = fabsf(nx * .55f + ny * .84f), lit = .30f + .62f * light * light * light;  // the light comes from the top left and leaves at the bottom right
            const float fine = max(0.f, min(1.f, 1.35f * S - in)), glow = t * t * t * t * t;
            rim = fine * lit + glow * (.05f + .13f * light);
        } else if (back.p) { const uint32_t c = back.p[(size_t)max(0, min(back.h - 1, y + by)) * back.w + max(0, min(back.w - 1, x + bx))]; for (int i = 0; i < 3; i++) v[i] = (float)((c >> (16 - i * 8)) & 255); }
        const float lum = .3f * v[0] + .59f * v[1] + .11f * v[2];
        // what is behind keeps its colour, but its brightest (or darkest) spots come closer to the rest, or the text on them would get lost
        float to = lum + (mean - lum) * flat;
        if (!darkInk && to > knee) to = knee + (to - knee) * soft;
        if (darkInk && to < knee) to = knee + (to - knee) * soft;
        const float top = max(0.f, 1 - (py - y0) / max(1.f, min(full, 60 * S))), w = min(1.f, milk + sheen * top * top + rim), a = cover * min(1.f, .97f + .03f * body);
        grain ^= grain << 13; grain ^= grain >> 17; grain ^= grain << 5;
        const float noise = ((grain & 255) / 255.f - .5f) * 2.6f;
        const uint32_t oa = (uint32_t)(a * 255 + .5f);
        uint32_t o = oa << 24;
        for (int i = 0; i < 3; i++) {
            float q = max(0.f, min(255.f, (to + (v[i] - lum) * 1.5f) * calm));
            q += (veilTo + (i - 1) * cool - q) * veil;  // smoke with a little blue in it
            q += (255 - q) * w + noise;
            o |= min(oa, (uint32_t)(max(0.f, min(255.f, q)) * a + .5f)) << (16 - i * 8);
        }
        const uint32_t was = s.p[(size_t)y * s.w + x], k = 255 - oa;  // the shadow is already there
        s.p[(size_t)y * s.w + x] = o + (((was >> 24) * k / 255) << 24);
    }
}

static bool lost(const Surf& pic, bool& plain, float most = .7f) {  // nearly as dark as the glass; plain = and without colours
    float all = 0, near_ = 0, color = 0;
    const int d = max(1, pic.w / 32);
    if (pic.p) for (int y = 0; y < pic.h; y += d) for (int x = 0; x < pic.w; x += d) {
        const uint32_t c = pic.p[(size_t)y * pic.w + x];
        const float a = (float)(c >> 24);
        if (a < 24) continue;
        const float r = ((c >> 16) & 255) * 255 / a, g = ((c >> 8) & 255) * 255 / a, b = (c & 255) * 255 / a, l = .3f * r + .59f * g + .11f * b;
        all += a;
        if (l < 88 && max(r, max(g, b)) < 165) near_ += a;
        if (max(r, max(g, b)) - min(r, min(g, b)) > 34) color += a;
    }
    plain = color < all * .06f;
    return near_ > all * most;
}
// A dark picture gets a thin bright edge inside its own shape, the way light runs along the edge of glass. Nothing is put behind it.
void glassEdge(Surf& pic, float most) {
    bool plain;
    if (!pic.p || !lost(pic, plain, most)) return;
    const int w = pic.w, h = pic.h;
    const float wide = max(1.f, w / 34.f);
    const int n = (int)ceilf(wide);
    std::vector<uint8_t> a((size_t)w * h);
    for (size_t i = 0; i < a.size(); i++) a[i] = (uint8_t)max(0, min(255, ((int)(pic.p[i] >> 24) - 90) * 2));  // its soft shadow does not count as its shape
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        const uint32_t own = pic.p[(size_t)y * w + x] >> 24;
        if (!a[(size_t)y * w + x]) continue;
        float edge = 0;
        for (int v = -n; v <= n; v++) for (int u = -n; u <= n; u++) {
            const float near_ = min(1.f, wide + .5f - sqrtf((float)(u * u + v * v)));
            if (near_ <= edge) continue;
            const int X = x + u, Y = y + v;
            const float open = X < 0 || Y < 0 || X >= w || Y >= h ? 1 : 1 - a[(size_t)Y * w + X] / 255.f;
            edge = max(edge, near_ * open);
        }
        if (edge <= 0) continue;
        const float k = edge * a[(size_t)y * w + x] / 255 * (.78f - .26f * y / h);  // the light comes from above
        const uint32_t c = pic.p[(size_t)y * w + x];
        uint32_t o = own << 24;
        for (int i = 0; i < 24; i += 8) { const float q = (float)((c >> i) & 255); o |= min(own, (uint32_t)(q + (own - min((float)own, q)) * k + .5f)) << i; }
        pic.p[(size_t)y * w + x] = o;
    }
}
void glassPic(Surf& s, const Surf& pic, int x, int y) {
    bool plain;
    if (!lost(pic, plain, .45f)) { blit(s, pic, x, y, 1); return; }
    Surf t;
    t.alloc(0, 0, pic.w, pic.h);
    if (!t.p) return;
    if (!plain) { memcpy(t.p, pic.p, (size_t)pic.w * pic.h * 4); glassEdge(t, .45f); }
    else for (size_t i = 0; i < (size_t)pic.w * pic.h; i++) {  // light and dark change places, the shape stays
        const uint32_t c = pic.p[i], a = c >> 24;
        uint32_t o = a << 24;
        for (int k = 0; k < 24; k += 8) { const uint32_t v = (c >> k) & 255; o |= (a - min(a, v)) << k; }
        t.p[i] = o;
    }
    blit(s, t, x, y, 1);
    t.release();
}

// A drop of clear glass on the glass: light gathers along its edge and a little under its upper edge, the middle stays open. lit 0..1 = the mouse is on it.
void glassDrop(Surf& s, float X, float Y, float WW, float HH, float R, float lit) {
    if (!s.p) return;
    const float x0 = X * S - s.x, y0 = Y * S - s.y, x1 = x0 + WW * S, y1 = y0 + HH * S, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2, cx = x0 + hw, cy = y0 + hh, r = min(R * S, min(hw, hh));
    const float c = max(r, 7 * S) + 2;
    const int endX = min(s.cx1 - s.x, (int)ceilf(x1)), evenX = (int)ceilf(x0 + c), evenTo = min(endX, (int)(x1 - c));  // here a row is the same all along
    for (int y = max(s.cy0 - s.y, (int)y0); y < min(s.cy1 - s.y, (int)ceilf(y1)); y++) for (int x = max(s.cx0 - s.x, (int)x0); x < endX; x++) {
        const float px = x + .5f, py = y + .5f, in = -boxDist(px, py, cx, cy, hw, hh, r), cover = min(1.f, in + .5f);
        if (cover <= 0) continue;
        const float nx = boxDist(px + 1, py, cx, cy, hw, hh, r) - boxDist(px - 1, py, cx, cy, hw, hh, r), ny = boxDist(px, py + 1, cx, cy, hw, hh, r) - boxDist(px, py - 1, cx, cy, hw, hh, r), l = sqrtf(nx * nx + ny * ny) + 1e-4f;
        const float light = fabsf(nx / l * .55f + ny / l * .84f), t = max(0.f, 1 - max(0.f, in) / (7 * S)), top = max(0.f, 1 - (py - y0) / (y1 - y0) * 1.8f);
        const float line_ = max(0.f, min(1.f, 1.2f * S - in)) * (.16f + .34f * light * light * light), glow = t * t * (.03f + .09f * light);
        const float a = cover * min(1.f, (line_ + glow) * (.72f + .5f * lit) + top * top * (.05f + .05f * lit) + .025f + .035f * lit);
        if (x >= evenX && x < evenTo) {
            const uint32_t k = (uint32_t)(a * 256 + .5f), L = 0x00FF00FF;
            for (uint32_t *q = s.p + (size_t)y * s.w + x, *to = q + (evenTo - x); q < to; q++) *q = ((*q & L) * (256 - k) + L * k) >> 8 & L | ((*q >> 8 & L) * (256 - k) + L * k) & 0xFF00FF00;
            x = evenTo - 1;
            continue;
        }
        const uint32_t was = s.p[(size_t)y * s.w + x];
        uint32_t o = 0;
        for (int i = 0; i < 32; i += 8) { const float q = (float)((was >> i) & 255); o |= (uint32_t)(q + (255 - q) * a + .5f) << i; }
        s.p[(size_t)y * s.w + x] = o;
    }
}

void glassLens(Surf& s, float X, float Y, float WW, float HH, float R, float lit, float bend, float a) {
    if (!s.p || a <= 0 || WW < 2 || HH < 2) return;
    const float x0 = X * S, y0 = Y * S, x1 = x0 + WW * S, y1 = y0 + HH * S, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2, cx = x0 + hw, cy = y0 + hh, r = min(R * S, min(hw, hh));
    const int ax = max(s.cx0, (int)floorf(x0)), ay = max(s.cy0, (int)floorf(y0)), bx = min(s.cx1, (int)ceilf(x1)), by = min(s.cy1, (int)ceilf(y1)), W = bx - ax, H = by - ay;
    if (W < 1 || H < 1) return;
    static std::vector<uint32_t> old;
    old.resize((size_t)W * H);
    for (int y = 0; y < H; y++) memcpy(&old[(size_t)y * W], s.p + (size_t)(ay + y - s.y) * s.w + ax - s.x, (size_t)W * 4);
    const float lens = min(15 * S, min(hw, hh) * .7f), far_ = bend * min(15 * S, min(hw, hh) * .8f);
    const float deep = max(r, lens) + 1;
    const int evenX = (int)ceilf(x0 + deep), evenTo = min(bx, (int)(x1 - deep)), most = (int)((.07f + .03f * lit) * 65536);
    for (int y = ay; y < by; y++) for (int x = ax; x < bx; x++) {
        if (x >= evenX && x < evenTo && y >= y0 + deep && y < y1 - deep) {  // nothing bends this far inside
            uint32_t* q = s.p + (size_t)(y - s.y) * s.w + x - s.x;
            for (; x < evenTo; x++, q++) {
                const uint32_t p = *q;
                const int over = (int)(28 * (p & 255) + 151 * (p >> 8 & 255) + 77 * (p >> 16 & 255)) - 120 * 256;
                if (over <= 0) continue;
                const uint32_t k = 65536 - (uint32_t)((long long)min(over, 120 * 256) * most / (120 * 256));
                *q = (p & 0xFF000000) | ((p >> 16 & 255) * k >> 16) << 16 | ((p >> 8 & 255) * k >> 16) << 8 | (p & 255) * k >> 16;
            }
            x--;
            continue;
        }
        const float px = x + .5f, py = y + .5f, in = -boxDist(px, py, cx, cy, hw, hh, r), cover = min(1.f, in + .5f);
        if (cover <= 0) continue;
        const uint32_t was = old[(size_t)(y - ay) * W + x - ax];
        float v[4];
        const float t = max(0.f, 1 - max(0.f, in) / lens);
        if (far_ > 0 && t > 0) {
            const float nx = boxDist(px + 1, py, cx, cy, hw, hh, r) - boxDist(px - 1, py, cx, cy, hw, hh, r), ny = boxDist(px, py + 1, cx, cy, hw, hh, r) - boxDist(px, py - 1, cx, cy, hw, hh, r), l = sqrtf(nx * nx + ny * ny) + 1e-4f, d = t * t * far_;
            const float qx = max(0.f, min(W - 1.001f, x - ax - nx / l * d)), qy = max(0.f, min(H - 1.001f, y - ay - ny / l * d));
            const int ix = (int)qx, iy = (int)qy, sx = ix + 1 < W, sy = iy + 1 < H ? W : 0;
            const float u = qx - ix, w = qy - iy;
            const uint32_t* q = &old[(size_t)iy * W + ix];
            for (int i = 0; i < 4; i++) { const int k = i * 8; v[i] = (((q[0] >> k) & 255) * (1 - u) + ((q[sx] >> k) & 255) * u) * (1 - w) + (((q[sy] >> k) & 255) * (1 - u) + ((q[sy + sx] >> k) & 255) * u) * w; }
        } else for (int i = 0; i < 4; i++) v[i] = (float)((was >> (i * 8)) & 255);
        const float lum = .11f * v[0] + .59f * v[1] + .3f * v[2], br = max(0.f, min(1.f, (lum - 120) / 120)), dark = 1 - br * (.07f + .03f * lit + .20f * t * t);
        uint32_t o = 0;
        for (int i = 0; i < 4; i++) { const float b = (float)((was >> (i * 8)) & 255), n = i < 3 ? v[i] * dark : v[i]; o |= (uint32_t)(b + (n - b) * cover + .5f) << (i * 8); }
        s.p[(size_t)(y - s.y) * s.w + x - s.x] = o;
    }
    glassDrop(s, X, Y, WW, HH, R, lit);
    if (a < 1) for (int y = 0; y < H; y++) {
        uint32_t* q = s.p + (size_t)(ay + y - s.y) * s.w + ax - s.x;
        const int k = (int)(a * 256);
        for (int x = 0; x < W; x++) { const uint32_t b = old[(size_t)y * W + x]; uint32_t o = 0; for (int i = 0; i < 32; i += 8) { const int m = (b >> i) & 255, n = (q[x] >> i) & 255; o |= (uint32_t)(m + (n - m) * k / 256) << i; } q[x] = o; }
    }
}

// ---------------------------------------------------------------- the drop that glides
void Glide::put() { for (int i = 0; i < 4; i++) { e[i] = to[i]; v[i] = 0; } a = 1; }
void Glide::aim(float x, float y, float w, float h, float round, int k, bool tight) {
    const float n[4] = { x, y, x + w, y + h };
    if (on && k == key && (tight || (fabsf(n[2] - n[0] - to[2] + to[0]) < .5f && fabsf(n[3] - n[1] - to[3] + to[1]) < .5f))) for (int i = 0; i < 4; i++) e[i] += n[i] - to[i];
    else if (a <= .05f || fabsf(n[0] + n[2] - e[0] - e[2]) + fabsf(n[1] + n[3] - e[1] - e[3]) > 900) {  // it was not there, or too far away: it grows in its place
        const float gx = w * .09f, gy = h * .09f;
        e[0] = n[0] + gx; e[1] = n[1] + gy; e[2] = n[2] - gx; e[3] = n[3] - gy;
        for (float& q : v) q = 0;
        a = min(a, .05f);
    }
    for (int i = 0; i < 4; i++) to[i] = n[i];
    r = round; key = k; on = true;
}
bool Glide::moving() const {
    if (a != (on ? 1.f : 0.f)) return true;
    if (a <= 0) return false;
    if (p != (down ? 1.f : 0.f)) return true;
    for (int i = 0; i < 4; i++) if (e[i] != to[i] || v[i] != 0) return true;
    return false;
}
bool Glide::step(float ms) {
    ms = max(.5f, min(50.f, ms));
    a = on ? min(1.f, a + ms / 110) : max(0.f, a - ms / 170);
    if (a <= 0) { down = false; p = 0; return false; }
    const float want = down ? 1.f : 0.f;
    p += (want - p) * min(1.f, ms / 45);
    if (fabsf(want - p) < .02f) p = want;
    for (float left = ms; left > 0; left -= 4) {
        const float dt = min(4.f, left) / 1000;
        for (int x = 0; x < 2; x++) {
            float way = to[x] + to[x + 2] - e[x] - e[x + 2];
            if (fabsf(way) > 80) {     // far behind the mouse: it is reeled in, and only the last part is a spring
                const float d = (way - (way > 0 ? 80.f : -80.f)) / 2 * (1 - expf(-dt / .016f));
                e[x] += d; e[x + 2] += d; way -= 2 * d;
            }
            for (int i = x; i < 4; i += 2) {
                const float k = fabsf(way) < 2 ? 600.f : (way > 0) == (i > 1) ? 900.f : 430.f;
                v[i] += ((to[i] - e[i]) * k - v[i] * 1.5f * sqrtf(k)) * dt;
                e[i] += v[i] * dt;
            }
        }
    }
    bool still = true;
    for (int i = 0; i < 4; i++) still = still && fabsf(to[i] - e[i]) < .25f && fabsf(v[i]) < 8;
    if (still) for (int i = 0; i < 4; i++) { e[i] = to[i]; v[i] = 0; }
    return moving();
}
bool Glide::box(float& x, float& y, float& w, float& h) const {
    if (a <= 0) return false;
    w = max(6.f, e[2] - e[0]); h = max(6.f, e[3] - e[1]);
    const float cx = (e[0] + e[2]) / 2, cy = (e[1] + e[3]) / 2, vx = fabsf(v[0] + v[2]) / 2, vy = fabsf(v[1] + v[3]) / 2;
    w *= (1 - min(.12f, vy / 9000)) * (1 - .05f * p);  // what it gains along the way it loses across it
    h *= (1 - min(.12f, vx / 9000)) * (1 - .05f * p);
    x = cx - w / 2; y = cy - h / 2;
    return true;
}

static TextOpt tipFont() { TextOpt o; o.size = 12; o.weight = 600; o.align = AL_CENTER; o.maxLines = 4; return o; }
Tip glassTipAt(const wstr& t, float cx, float top, float minW, float minH, float l, float u, float r, float b) {
    const SIZE z = textSize(t, max(60.f, min(300.f, r - l - 24)), tipFont());
    Tip o;
    o.t = t; o.w = max(minW, z.cx / S + 24); o.h = max(minH, z.cy / S + 10);
    o.x = max(l, min(r - o.w, cx - o.w / 2)); o.y = max(u, min(b - o.h, top));
    return o;
}
void glassTip(Surf& s, const Tip& t, float a) {
    if (!s.p || a <= 0) return;
    const float M_ = 10;
    Surf back, im;
    const int x = (int)floorf((t.x - M_) * S), y = (int)floorf((t.y - M_) * S), w = (int)ceilf((t.w + 2 * M_) * S), h = (int)ceilf((t.h + 2 * M_) * S);
    back.alloc(x, y, w, h); im.alloc(x, y, w, h);
    if (back.p && im.p) {
        for (int v = 0; v < h; v++) for (int c = 0; c < w; c++) {
            const uint32_t p = s.p[(size_t)max(0, min(s.h - 1, y + v - s.y)) * s.w + max(0, min(s.w - 1, x + c - s.x))], k = 255 - (p >> 24);  // where it stands on moving glass: gray instead of a hole
            back.p[(size_t)v * w + c] = 0xFF000000 | (p + ((k * 74 / 255) << 16 | (k * 76 / 255) << 8 | k * 82 / 255));
        }
        blurColor(back, (int)(6 * S));
        im.shade = glassInk(false);
        const float r = min(13.f, t.h / 2);
        softShadow(im, t.x, t.y + 1, t.w, t.h, r, 6, .28f);
        glassSheet(im, back, t.x, t.y, t.w, t.h, r, false, 1);
        const TextOpt o = tipFont();
        const float th = textSize(t.t, t.w - 16, o).cy / S;
        text(im, t.t, t.x + 8, t.y + (t.h - th) / 2, t.w - 16, { 0xFFFFFF, 1 }, o);
        blit(s, im, x, y, a);
    }
    back.release(); im.release();
}

static float g_dark = .45f, g_clear;
void glassTone(int blur, int dark) { g_clear = 1 - blur / 100.f; g_dark = dark / 100.f; liveBlur(1 - g_clear); }
float glassDark(float more) { return 1 - (1 - g_dark) * (1 - more); }
static float g_shadowed = .7f;
void glassText(int shadow) { g_shadowed = shadow / 100.f; }
float glassInk(bool moving) { return g_shadowed * (moving ? .75f + .25f * g_clear * (1 - g_dark) : .7f); }
void glassSmoke(Surf& s, float X, float Y, float WW, float HH, float R, float a, float edge) {
    if (!s.p) return;
    const float x0 = X * S - s.x, y0 = Y * S - s.y, x1 = x0 + WW * S, y1 = y0 + HH * S, hw = (x1 - x0) / 2, hh = (y1 - y0) / 2, cx = x0 + hw, cy = y0 + hh, r = min(R * S, min(hw, hh));
    const float c = max(r, 9 * S) + 2;
    const int evenX = (int)ceilf(x0 + c), evenTo = min(s.w, (int)(x1 - c));
    for (int y = max(0, (int)y0); y < min(s.h, (int)ceilf(y1)); y++) for (int x = max(0, (int)x0); x < min(s.w, (int)ceilf(x1)); x++) {
        const float px = x + .5f, py = y + .5f, in = -boxDist(px, py, cx, cy, hw, hh, r), cover = min(1.f, in + .5f);
        if (cover <= 0) continue;
        const float nx = boxDist(px + 1, py, cx, cy, hw, hh, r) - boxDist(px - 1, py, cx, cy, hw, hh, r), ny = boxDist(px, py + 1, cx, cy, hw, hh, r) - boxDist(px, py - 1, cx, cy, hw, hh, r), l = sqrtf(nx * nx + ny * ny) + 1e-4f;
        const float light = fabsf(nx / l * .55f + ny / l * .84f), t = max(0.f, 1 - max(0.f, in) / (9 * S)), top = max(0.f, 1 - (py - y0) / (y1 - y0) * 1.6f);
        const float w = min(1.f, max(0.f, min(1.f, 1.35f * S - in)) * (.22f + .50f * light * light * light) * edge + t * t * t * (.03f + .08f * light) * edge + .07f * top * top);  // the bright edge, its glow, and the sheen
        const float all = cover * (a + (1 - a) * w);
        const uint32_t oa = (uint32_t)(all * 255 + .5f), was = s.p[(size_t)y * s.w + x], k = (uint32_t)(255 - cover * 255);  // no shadow under it: it would only make it darker
        static const float ink[] = { 20, 22, 28 };
        uint32_t o = (oa + (was >> 24) * k / 255) << 24;
        for (int i = 0; i < 3; i++) o |= min(oa, (uint32_t)(cover * (ink[i] * a * (1 - w) + 255 * w) + .5f)) << (16 - i * 8);
        s.p[(size_t)y * s.w + x] = o;
        if (cover >= 1 && x >= evenX && x < evenTo) { std::fill(s.p + (size_t)y * s.w + x, s.p + (size_t)y * s.w + evenTo, o); x = evenTo - 1; }  // the rest of the row is the same up to there
    }
}

// ================================================================ icons, drawn in a 24 x 24 grid
static void drawIcon(Surf& s, int ico, float X, float Y, float size, Col c);
void glassIcon(Surf& s, int ico, float X, float Y, float size, Col c) {
    const float e = ceilf(8 * S) + 1;
    if (X * S - e > s.cx1 || Y * S - e > s.cy1 || (X + size) * S + e < s.cx0 || (Y + size) * S + e < s.cy0) return;
    const int ix = (int)floorf(X * S), iy = (int)floorf(Y * S), fx = (int)((X * S - ix) * 16), fy = (int)((Y * S - iy) * 16);
    const wchar_t key[] = { 1, (wchar_t)(ico + 1), (wchar_t)(size * 16 + .5f), (wchar_t)(fx + 1), (wchar_t)(fy + 1), (wchar_t)(S * 100), 0 };
    Stencil* k = stencilOf(key);
    if (!k) {
        Surf t;
        const int n = (int)ceilf(size * S + 1 + 2 * e);
        std::vector<uint32_t> px((size_t)n * n);
        t.x = t.y = -(int)e; t.w = t.h = n; t.p = px.data(); t.unclip();
        drawIcon(t, ico, fx / 16.f / S, fy / 16.f / S, size, { 0xFFFFFF, 1 });
        k = stencilAdd(key, t);
    }
    stencilPut(s, *k, ix, iy, c, castsShadow(s, c) ? s.shade * c.a : 0);
}
static void drawIcon(Surf& s, int ico, float X, float Y, float size, Col c) {
    const float k = size / 24, w = max(1.3f, 1.9f * k);
    auto L = [&](std::initializer_list<float> p, bool closed = false) { float q[64]; int n = 0; for (float v : p) { q[n] = (n % 2 ? Y : X) + v * k; n++; } line(s, q, n / 2, closed, w, c); };
    auto A = [&](float cx, float cy, float r, float from, float to) {  // degrees, clockwise from the right
        float q[52];
        for (int i = 0; i < 26; i++) { const float a = (from + (to - from) * i / 25) * .0174533f; q[i * 2] = X + (cx + cosf(a) * r) * k; q[i * 2 + 1] = Y + (cy + sinf(a) * r) * k; }
        line(s, q, 26, false, w, c);
    };
    auto O = [&](float cx, float cy, float r, bool fill = false) { circle(s, X + cx * k, Y + cy * k, r * k, fill ? 0 : w, c); };
    switch (ico) {
    case IC_WIFI: A(12, 19, 13, 225, 315); A(12, 19, 8.5f, 225, 315); O(12, 18.5f, 1.8f, true); break;
    case IC_BT: L({ 6.5f, 7.5f, 17, 16.5f, 12, 21, 12, 3, 17, 7.5f, 6.5f, 16.5f }); break;
    case IC_SOUND: case IC_MUTE:
        L({ 3.5f, 9.5f, 7, 9.5f, 11.5f, 5.5f, 11.5f, 18.5f, 7, 14.5f, 3.5f, 14.5f }, true);
        if (ico == IC_MUTE) { L({ 15.5f, 9.5f, 20.5f, 14.5f }); L({ 20.5f, 9.5f, 15.5f, 14.5f }); }
        else { A(12, 12, 4.5f, -42, 42); A(12, 12, 8.5f, -45, 45); }
        break;
    case IC_SUN: O(12, 12, 4); for (int i = 0; i < 8; i++) { const float a = i * .785398f; L({ 12 + cosf(a) * 7.3f, 12 + sinf(a) * 7.3f, 12 + cosf(a) * 9.6f, 12 + sinf(a) * 9.6f }); } break;
    case IC_BATTERY: L({ 2.5f, 7.5f, 18.5f, 7.5f, 18.5f, 16.5f, 2.5f, 16.5f }, true); L({ 21.5f, 10.5f, 21.5f, 13.5f }); break;
    case IC_SHOT: L({ 4, 8.5f, 4, 4, 8.5f, 4 }); L({ 15.5f, 4, 20, 4, 20, 8.5f }); L({ 20, 15.5f, 20, 20, 15.5f, 20 }); L({ 8.5f, 20, 4, 20, 4, 15.5f }); O(12, 12, 3); break;
    case IC_GEAR: {
        O(12, 12, 3.2f);
        static const float off[] = { -.26f, -.17f, .17f, .26f }, rad[] = { 7.4f, 10, 10, 7.4f };
        float q[64]; int n = 0;
        for (int i = 0; i < 8; i++) for (int j = 0; j < 4; j++) { const float a = i * .785398f + off[j]; q[n++] = X + (12 + cosf(a) * rad[j]) * k; q[n++] = Y + (12 + sinf(a) * rad[j]) * k; }
        line(s, q, 32, true, w, c);
        break;
    }
    case IC_POWER: A(12, 13, 8, -52, 232); L({ 12, 3.5f, 12, 12 }); break;
    case IC_SEARCH: O(10.5f, 10.5f, 6.5f); L({ 15.3f, 15.3f, 20.5f, 20.5f }); break;
    case IC_LEFT: L({ 14.5f, 5.5f, 8, 12, 14.5f, 18.5f }); break;
    case IC_RIGHT: L({ 9.5f, 5.5f, 16, 12, 9.5f, 18.5f }); break;
    case IC_LOCK: L({ 5.5f, 11, 18.5f, 11, 18.5f, 20.5f, 5.5f, 20.5f }, true); A(12, 8.5f, 4.2f, 180, 360); L({ 7.8f, 8.5f, 7.8f, 11 }); L({ 16.2f, 8.5f, 16.2f, 11 }); break;
    case IC_AWAKE: L({ 4, 9, 17, 9, 17, 14, 15, 18.5f, 6, 18.5f, 4, 14 }, true); A(17.5f, 12, 3, -80, 80); L({ 8, 3, 8, 6 }); L({ 13, 3, 13, 6 }); break;
    case IC_FOLDER: L({ 3, 6, 9.5f, 6, 11.5f, 8.5f, 21, 8.5f, 21, 19, 3, 19 }, true); break;
    case IC_TASKS: L({ 2.5f, 13, 7, 13, 10, 5.5f, 14, 19, 17, 13, 21.5f, 13 }); break;
    case IC_CHECK: L({ 5, 12.5f, 10, 17.5f, 19.5f, 7 }); break;
    case IC_CLOCK: O(12, 12, 9); L({ 12, 6.5f, 12, 12, 15.8f, 14 }); break;
    case IC_TIMER: L({ 6, 3, 18, 3 }); L({ 6, 21, 18, 21 }); L({ 7.5f, 3, 7.5f, 7, 16.5f, 17, 16.5f, 21 }); L({ 16.5f, 3, 16.5f, 7, 7.5f, 17, 7.5f, 21 }); break;
    case IC_STOPWATCH: O(12, 13.5f, 7.8f); L({ 12, 13.5f, 12, 9 }); L({ 9.5f, 2.5f, 14.5f, 2.5f }); L({ 12, 2.5f, 12, 5.5f }); break;
    case IC_FOCUS: O(12, 12, 9); O(12, 12, 4.6f); O(12, 12, 1.2f, true); break;
    case IC_ALARM: O(12, 13, 7.5f); L({ 12, 8.8f, 12, 13, 15, 14.8f }); L({ 3, 6.5f, 6.8f, 3.4f }); L({ 21, 6.5f, 17.2f, 3.4f }); break;
    case IC_BELL: L({ 5, 17, 6.5f, 15, 6.5f, 10.5f, 8, 6.8f, 12, 5, 16, 6.8f, 17.5f, 10.5f, 17.5f, 15, 19, 17 }, true); L({ 10.3f, 20, 13.7f, 20 }); break;
    case IC_PIN: O(12, 9, 5); L({ 12, 14, 12, 21 }); break;
    case IC_CLOSE: L({ 6, 6, 18, 18 }); L({ 18, 6, 6, 18 }); break;
    case IC_PREV: L({ 18.5f, 6, 10, 12, 18.5f, 18 }, true); L({ 6, 6, 6, 18 }); break;
    case IC_NEXT: L({ 5.5f, 6, 14, 12, 5.5f, 18 }, true); L({ 18, 6, 18, 18 }); break;
    case IC_PLAY: L({ 7.5f, 5, 19, 12, 7.5f, 19 }, true); break;
    case IC_PAUSE: L({ 8, 5.5f, 8, 18.5f }); L({ 16, 5.5f, 16, 18.5f }); break;
    case IC_PLUS: L({ 12, 5, 12, 19 }); L({ 5, 12, 19, 12 }); break;
    case IC_HIDE: A(12, 17, 10.5f, 218, 322); A(12, 7, 10.5f, 38, 142); O(12, 12, 2.6f); L({ 5, 20, 19, 4 }); break;
    case IC_SLIDERS: for (int i = 0; i < 3; i++) { const float y = 6.f + i * 6, x = i == 1 ? 15.5f : 8.5f; L({ 3.5f, y, x - 2.4f, y }); L({ x + 2.4f, y, 20.5f, y }); O(x, y, 2.4f); } break;
    case IC_SHRINK: L({ 9.5f, 4, 9.5f, 9.5f, 4, 9.5f }); L({ 14.5f, 4, 14.5f, 9.5f, 20, 9.5f }); L({ 9.5f, 20, 9.5f, 14.5f, 4, 14.5f }); L({ 14.5f, 20, 14.5f, 14.5f, 20, 14.5f }); break;
    case IC_LEAVE: L({ 10.5f, 4.5f, 4.5f, 4.5f, 4.5f, 19.5f, 10.5f, 19.5f }); L({ 10, 12, 20.5f, 12 }); L({ 16.5f, 8, 20.5f, 12, 16.5f, 16 }); break;
    case IC_REFRESH: A(12, 12, 7.8f, -20, 270); L({ 12.2f, 1.2f, 15.6f, 4.3f, 12.2f, 7.6f }); break;
    case IC_UP: L({ 12, 19.5f, 12, 4.5f }); L({ 5.5f, 11, 12, 4.5f, 18.5f, 11 }); break;
    case IC_CUT: O(6.5f, 18, 2.8f); O(17.5f, 18, 2.8f); L({ 8, 15.6f, 16.5f, 3.5f }); L({ 16, 15.6f, 7.5f, 3.5f }); break;
    case IC_COPY: L({ 8.5f, 8, 19.5f, 8, 19.5f, 20.5f, 8.5f, 20.5f }, true); L({ 5, 16, 5, 3.5f, 15.5f, 3.5f }); break;
    case IC_PASTE: L({ 8.5f, 5, 5, 5, 5, 20.5f, 19, 20.5f, 19, 5, 15.5f, 5 }); L({ 8.5f, 3, 15.5f, 3, 15.5f, 7, 8.5f, 7 }, true); break;
    case IC_EDIT: L({ 4, 20, 5, 15.5f, 16, 4.5f, 19.5f, 8, 8.5f, 19 }, true); L({ 13.5f, 7, 17, 10.5f }); break;
    case IC_TRASH: L({ 4, 6.5f, 20, 6.5f }); L({ 6, 6.5f, 7, 20.5f, 17, 20.5f, 18, 6.5f }); L({ 9, 6.5f, 9, 3.5f, 15, 3.5f, 15, 6.5f }); L({ 10, 10.5f, 10.3f, 16.5f }); L({ 14, 10.5f, 13.7f, 16.5f }); break;
    case IC_GRID: for (int i = 0; i < 4; i++) { const float a = i & 1 ? 13.5f : 4, b = i & 2 ? 13.5f : 4; L({ a, b, a + 6.5f, b, a + 6.5f, b + 6.5f, a, b + 6.5f }, true); } break;
    case IC_LIST: for (int i = 0; i < 3; i++) { const float y = 6.f + i * 6; O(4.8f, y, 1.3f, true); L({ 9, y, 20.5f, y }); } break;
    case IC_DRIVE: L({ 3.5f, 14, 6.5f, 5.5f, 17.5f, 5.5f, 20.5f, 14, 20.5f, 19, 3.5f, 19 }, true); L({ 3.5f, 14, 20.5f, 14 }); O(17, 16.5f, 1, true); break;
    case IC_FILE: L({ 6, 3.5f, 14, 3.5f, 18.5f, 8, 18.5f, 20.5f, 6, 20.5f }, true); L({ 13.5f, 3.5f, 13.5f, 8.5f, 18.5f, 8.5f }); break;
    case IC_PICTURE: L({ 3.5f, 5, 20.5f, 5, 20.5f, 19, 3.5f, 19 }, true); O(8.5f, 9.5f, 1.6f); L({ 4, 17.5f, 9.5f, 13, 12.5f, 15.5f, 16, 11.5f, 20, 15.5f }); break;
    case IC_MUSIC: O(7, 17.5f, 2.6f); O(17, 15.5f, 2.6f); L({ 9.6f, 17.5f, 9.6f, 6, 19.6f, 4, 19.6f, 15.5f }); break;
    case IC_VIDEO: L({ 3, 6.5f, 15, 6.5f, 15, 17.5f, 3, 17.5f }, true); L({ 15, 10.5f, 21, 7.5f, 21, 16.5f, 15, 13.5f }); break;
    case IC_DESKTOP: L({ 3, 5, 21, 5, 21, 19, 3, 19 }, true); L({ 3, 15.5f, 21, 15.5f }); O(7, 9, 1.1f, true); O(7, 12.2f, 1.1f, true); break;
    case IC_DOWNLOAD: L({ 12, 3.5f, 12, 15 }); L({ 6.5f, 9.8f, 12, 15.2f, 17.5f, 9.8f }); L({ 4.5f, 16.5f, 4.5f, 20, 19.5f, 20, 19.5f, 16.5f }); break;
    case IC_PC: L({ 3, 4.5f, 21, 4.5f, 21, 16, 3, 16 }, true); L({ 12, 16, 12, 20 }); L({ 7.5f, 20, 16.5f, 20 }); break;
    case IC_MIN: L({ 5, 12, 19, 12 }); break;
    case IC_MAX: L({ 5.5f, 5.5f, 18.5f, 5.5f, 18.5f, 18.5f, 5.5f, 18.5f }, true); break;
    case IC_SIZE: L({ 13.5f, 4.5f, 19.5f, 4.5f, 19.5f, 10.5f }); L({ 10.5f, 19.5f, 4.5f, 19.5f, 4.5f, 13.5f }); L({ 19, 5, 5, 19 }); break;
    }
}

void glassCarry(const Surf* pic, POINT at) {
    static HWND wnd;
    static SIZE z;
    if (!pic || !pic->p) { if (wnd) DestroyWindow(wnd); wnd = 0; return; }
    if (wnd) { SetWindowPos(wnd, HWND_TOPMOST, at.x - z.cx / 2, at.y - z.cy / 2, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE); return; }
    const int room = (int)roundf(8 * S);
    z = { pic->w + 2 * room, pic->h + 2 * room };
    Surf t;
    t.alloc(0, 0, z.cx, z.cy);
    if (!t.p) return;
    roundRect(t, 0, 0, z.cx / S, z.cy / S, 10, { 0x1F2937, .72f }, { 0xFFFFFF, .3f });
    glassPic(t, *pic, room, room);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = z.cx; bi.bmiHeader.biHeight = -z.cy; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = 0;
    HDC dc = CreateCompatibleDC(0);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
    if (bmp) {
        memcpy(bits, t.p, (size_t)z.cx * z.cy * 4);
        HGDIOBJ old = SelectObject(dc, bmp);
        wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"Static", L"", WS_POPUP, at.x - z.cx / 2, at.y - z.cy / 2, z.cx, z.cy, 0, 0, GetModuleHandleW(0), 0);
        POINT to = { at.x - z.cx / 2, at.y - z.cy / 2 }, from = {};
        BLENDFUNCTION f = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        if (wnd) { UpdateLayeredWindow(wnd, 0, &to, &z, dc, &from, 0, &f, ULW_ALPHA); ShowWindow(wnd, SW_SHOWNOACTIVATE); }
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
    t.release();
}

// ================================================================ panes
enum { PT_ANIM = 1, PT_TICK, PT_WATCH, PT_FLOW = 20 };
static const float OPEN = 280;  // how long a pane takes to open
static bool g_menu;         // a menu is open: the pane it belongs to stays
bool glassMenuOpen() { return g_menu; }

static LRESULT CALLBACK paneProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    Pane* p = (Pane*)GetWindowLongPtrW(h, GWLP_USERDATA);
    return p && p->wnd == h ? p->proc(m, w, l) : DefWindowProcW(h, m, w, l);
}

bool Pane::show(float W, float H, int left, int top, float round, bool active, float body) {
    if (wnd) { close(); if (auto f = SYS("dwmapi.dll", DwmFlush)) f(); }  // it must not see itself in the glass
    static bool known;
    if (!known) {
        known = true;
        WNDCLASSW c = {};
        c.lpfnWndProc = paneProc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = APP_ID L"Glass";
        RegisterClassW(&c);
    }
    MONITORINFO mi = { sizeof mi };
    POINT at = { left + (int)(W * S / 2), top + (int)(H * S / 2) };
    GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi);
    const int edge = full ? 0 : (int)(6 * S);
    left = max((int)mi.rcMonitor.left + edge, min((int)mi.rcMonitor.right - edge - (int)(W * S), left));
    top = max((int)mi.rcMonitor.top + edge, min((int)mi.rcMonitor.bottom - edge - (int)(H * S), top));
    const int m = (int)ceilf(M * S), pw = (int)ceilf(W * S) + 2 * m, ph = (int)ceilf(H * S) + 2 * m;
    w = W; h = H; thick = body; bend = round; px = left - m; py = top - m;

    std::vector<LiveTile> lt;
    if (tiles.empty()) lt.push_back({ (float)m, (float)m, W * S, H * S, full ? 0 : round * S });
    for (auto& t : tiles) lt.push_back({ m + t.x * S, m + t.y * S, t.w * S, t.h * S, t.r * S });
    live = liveOpen(px, py, pw, ph, lt.data(), (int)lt.size());
    Surf back;
    if (!live) {                       // a picture of what is behind it has to do
        back.alloc(px, py, pw, ph);
        if (!back.p) return false;
        glassScreen(back);
        blurColor(back, (int)((tiles.empty() ? 6 + 5 * body : 7) * S));
        back.x = back.y = -m;
        back.unclip();
    }
    base.alloc(-m, -m, pw, ph);
    dc = CreateCompatibleDC(0);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = 0;
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
    if (!bmp || !base.p) { back.release(); base.release(); if (bmp) DeleteObject(bmp); DeleteDC(dc); liveClose(live); bmp = 0; dc = 0; return false; }
    SelectObject(dc, bmp);
    s = Surf(); s.x = s.y = -m; s.w = pw; s.h = ph; s.p = (uint32_t*)bits; s.unclip();
    memset(base.p, 0, (size_t)pw * ph * 4);
    s.shade = glassInk(live != 0);
    if (live) {
        if (tiles.empty()) plate(0);
        for (auto& t : tiles) softShadow(base, t.x, t.y + 3, t.w, t.h, t.r, 12, .22f);
        for (auto& t : tiles) glassSmoke(base, t.x, t.y, t.w, t.h, t.r, glassDark(.11f * body), 1.3f);
    } else if (tiles.empty()) {
        plate(&back);
    } else {
        for (auto& t : tiles) softShadow(base, t.x, t.y + 3, t.w, t.h, t.r, 12, .22f);
        for (auto& t : tiles) glassSheet(base, back, t.x, t.y, t.w, t.h, t.r, false, body);
    }
    back.release();

    hot = held = {}; closing = carrying = settled = false; born = GetTickCount64();
    glow = pill = Glide(); named = cutOn = false; nameA = 0; flowAt = 0;
    dc2 = CreateCompatibleDC(0);       // it grows out of the place that was clicked, or out of its lower edge
    bmp2 = CreateDIBSection(dc2, &bi, DIB_RGB_COLORS, (void**)&p2, 0, 0);
    if (bmp2) SelectObject(dc2, bmp2);
    POINT c = {};
    GetCursorPos(&c);
    const float ox = (c.x - left) / (W * S), oy = (c.y - top) / (H * S), near_ = 90 * S;
    const bool here = c.x > left - near_ && c.x < left + W * S + near_ && c.y > top - near_ && c.y < top + H * S + near_;
    fromX = here ? max(0.f, min(1.f, ox)) : .5f; fromY = here ? max(0.f, min(1.f, oy)) : 1;
    iconic = false;
    wnd = CreateWindowExW(WS_EX_LAYERED | (normal ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW | WS_EX_TOPMOST) | (active ? 0 : WS_EX_NOACTIVATE), APP_ID L"Glass", normal ? L"File Explorer" : L"", normal ? WS_POPUP | WS_SYSMENU | WS_MINIMIZEBOX : WS_POPUP, px, py, pw, ph, liveWnd(live), 0, GetModuleHandleW(0), 0);  // its owner: it always stands above the moving glass
    if (!wnd) { liveClose(live); base.release(); DeleteObject(bmp); DeleteDC(dc); grown(); bmp = 0; dc = 0; s = Surf(); return false; }
    SetWindowLongPtrW(wnd, GWLP_USERDATA, (LONG_PTR)this);
    if (normal) {                      // both of them
        const UINT f = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
        if (live) SetWindowPos(liveWnd(live), HWND_NOTOPMOST, 0, 0, 0, 0, f);
        SetWindowPos(wnd, HWND_NOTOPMOST, 0, 0, 0, 0, f);
    }
    redraw();
    ShowWindow(wnd, SW_SHOWNA);
    if (active) { SetForegroundWindow(wnd); SetFocus(wnd); }
    SetTimer(wnd, PT_ANIM, 10, 0);
    SetTimer(wnd, PT_TICK, 500, 0);
    return true;
}
void Pane::close() {
    if (!wnd || closing) return;
    closing = true;
    still();
    leaving();
    HWND d = wnd;
    wnd = 0;
    closedAt = GetTickCount64();
    DestroyWindow(d);
    liveClose(live);
    DeleteDC(dc); DeleteObject(bmp);
    dc = 0; bmp = 0; s = Surf();
    grown();
    base.release();
    zones.clear();
    closed();
}
void Pane::redraw() {
    if (!wnd || iconic) return;
    GdiFlush();
    memcpy(s.p, base.p, (size_t)s.w * s.h * 4);
    s.unclip();
    if (solid > 0 && full) fillRect(s, 0, 0, w, h, { 0x1B1D21, solid });
    else if (solid > 0) roundRect(s, 1.5f, 1.5f, w - 3, h - 3, bend - 1.5f, { 0x1B1D21, solid });
    zones.clear();
    float x, y, w_, h_;
    if (glow.box(x, y, w_, h_)) {      // under everything that stands on the glass
        if (cutOn) { s.cx0 = (int)cut[0]; s.cy0 = (int)cut[1]; s.cx1 = (int)cut[2]; s.cy1 = (int)cut[3]; }
        glassLens(s, x, y, w_, h_, glow.r, 1, 1, glow.a);
        s.unclip();
    }
    aimed = named = false;
    paint(s);
    if (!wnd) return;
    if (!aimed) glow.off();
    s.unclip();
    if (!named || carrying) { name.t.clear(); nameA = 0; }
    else glassTip(s, name, nameA);
    if (glow.moving() || pill.moving() || (named && !carrying && nameA < 1)) flow();
    present();
}
// ================================================================ a line of text
static TextOpt fieldFont(float size) { TextOpt o; o.size = size; o.weight = 500; return o; }
float Field::wide(int n) const {       // spaces at the end count too
    return n <= 0 ? 0 : (textSize(t.substr(0, n) + L"|", 1e5f, fieldFont(size)).cx - textSize(L"|", 1e5f, fieldFont(size)).cx) / S;
}
void Field::paint(Pane& p, Surf& s, int id, const wchar_t* hint, float x, float y, float W, float h, float z) {
    fix();
    w = W; size = z;
    p.zone(x, y, W, h, id, 0, SL_RIGHT);
    const float c = wide(at), lh = size * 1.4f, ty = y + (h - lh) / 2;
    if (c - off > W - 3) off = c - W + 3;
    if (c < off) off = c;
    if (wide((int)t.size()) < W - 3) off = 0;
    s.clip(x, y, W, h);
    if (at != from) { const float a = wide(min(at, from)), b = wide(max(at, from)); roundRect(s, x + a - off, ty - 1, b - a, lh + 2, 3, { 0x0A84FF, .75f }); }
    if (t.empty()) text(s, hint, x + (on ? 4 : 0), ty, W, p.ink(.55f), fieldFont(size));
    else text(s, t, x - off, ty, 1e5f, p.ink(), fieldFont(size));
    if (lit && (on || !t.empty())) fillRect(s, x + c - off, ty, 1.5f, lh, p.ink(.95f));
    s.unclip();
}
void Field::mouse(float pos, bool end) {
    fix();
    const float x = pos * w + off;
    int n = 0;
    while (n < (int)t.size() && (wide(n) + wide(n + 1)) / 2 < x) n++;
    if (n > 0 && n < (int)t.size() && IS_LOW_SURROGATE(t[n])) n--;
    if (!held) {
        const ULONGLONG now = GetTickCount64();
        if (on && now - when < GetDoubleClickTime()) { from = 0; at = (int)t.size(); when = 0; }  // twice: all of it
        else { when = now; from = at = n; }
        held = on = true;
    } else if (when) at = n;
    lit = true;
    if (end) held = false;
}
bool Field::cut() {
    fix();
    if (at == from) return false;
    const int a = min(at, from);
    t.erase(a, max(at, from) - a);
    at = from = a;
    return true;
}
bool Field::type(wchar_t c, size_t most) {
    fix();
    lit = true;
    if (c == 8) {
        if (cut()) return true;
        if (!at) return false;
        const int n = at > 1 && IS_LOW_SURROGATE(t[at - 1]) ? 2 : 1;
        t.erase(at - n, n); at = from = at - n;
        return true;
    }
    if (c < 32 || c == 127 || (c == L' ' && t.empty())) return false;
    const bool had = cut();
    if (t.size() >= most) return had;
    t.insert(t.begin() + at, c);
    from = ++at;
    return true;
}
bool Field::key(HWND wnd, WPARAM k, bool& changed) {
    fix();
    const bool ctrl = GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0, shift = GetKeyState(VK_SHIFT) < 0;
    const int n = (int)t.size();
    auto go = [&](int to) { at = max(0, min(to, n)); if (!shift) from = at; lit = true; return true; };
    if (ctrl && k == 'V') {
        if (!OpenClipboard(wnd)) return true;
        wstr v;
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (auto* p = (const wchar_t*)GlobalLock(h)) { v.assign(p, wcsnlen(p, min(max(200, (int)most), (int)(GlobalSize(h) / 2)))); GlobalUnlock(h); }
        CloseClipboard();
        on = true;
        for (wchar_t c : v) { if (c == L'\r' || c == L'\n') break; changed |= type(c == L'\t' ? L' ' : c, most); }
        return true;
    }
    if (!on) return false;
    if (ctrl && k == 'A') { from = 0; at = n; return true; }
    if (ctrl && (k == 'C' || k == 'X')) {
        if (at == from) return true;
        const wstr v = t.substr(min(at, from), max(at, from) - min(at, from));
        if (!OpenClipboard(wnd)) return true;
        EmptyClipboard();
        bool ok = false;
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (v.size() + 1) * 2)) { memcpy(GlobalLock(h), v.c_str(), (v.size() + 1) * 2); GlobalUnlock(h); ok = SetClipboardData(CF_UNICODETEXT, h) != 0; if (!ok) GlobalFree(h); }
        CloseClipboard();
        if (ok && k == 'X') changed = cut();
        return true;
    }
    if (k == VK_LEFT || k == VK_RIGHT) {
        if (at != from && !shift) return go(k == VK_LEFT ? min(at, from) : max(at, from));
        int to = at + (k == VK_LEFT ? -1 : 1);
        if (ctrl) { if (k == VK_LEFT) { while (to > 0 && t[to - 1] != L' ') to--; } else while (to < n && t[to] != L' ') to++; }
        if (to > 0 && to < n && IS_LOW_SURROGATE(t[to])) to += k == VK_LEFT ? -1 : 1;
        return go(to);
    }
    if (k == VK_HOME) return go(0);
    if (k == VK_END) return go(n);
    if (k == VK_DELETE) {
        if (cut()) changed = true;
        else if (at < n) { t.erase(at, at + 1 < n && IS_HIGH_SURROGATE(t[at]) ? 2 : 1); changed = true; }
        return true;
    }
    return false;
}
void Pane::shift(int dx, int dy) {
    if (!wnd || (!dx && !dy)) return;
    px += dx; py += dy;
    if (live) SetWindowPos(liveWnd(live), 0, px, py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(wnd, 0, px, py, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    edges();
}
void Pane::edges() {                   // the bent edge is only alive on the main screen
    if (!live) return;
    const int m = (int)ceilf(M * S);
    const HMONITOR main = MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    bool off = full;                   // and where the glass has an edge at all
    for (int i = 0; i < 4; i++) {
        const HMONITOR o = MonitorFromPoint({ px + m + (i & 1 ? (int)(w * S) : 0), py + m + (i & 2 ? (int)(h * S) : 0) }, MONITOR_DEFAULTTONULL);
        off |= o && o != main;
    }
    liveFlat(live, off);
}
void Pane::plate(Surf* back) {         // the glass itself, without what is on it
    const float smoke = live ? glassDark(.11f * thick) : .86f;
    const float g = full ? M - 1 : 0, r = full ? 0 : bend;  // filling the screen its rim lies outside, and that part goes away again
    if (!full) softShadow(base, 0, 6, w, h, r, 18, .26f);
    if (back) glassSheet(base, *back, -g, -g, w + 2 * g, h + 2 * g, r, false, thick);
    else glassSmoke(base, -g, -g, w + 2 * g, h + 2 * g, r, smoke, 1.3f);
    if (!full) return;
    const int m = (int)ceilf(M * S), x1 = m + (int)lroundf(w * S), y1 = m + (int)lroundf(h * S);  // nothing on the screen next to it
    for (int y = 0; y < base.h; y++) {
        uint32_t* p = base.p + (size_t)y * base.w;
        if (y < m || y >= y1) { memset(p, 0, (size_t)base.w * 4); continue; }
        memset(p, 0, (size_t)m * 4);
        if (x1 < base.w) memset(p + x1, 0, (size_t)(base.w - x1) * 4);
    }
}
bool Pane::reshape(float W, float H, int left, int top) {
    if (!wnd || closing || !tiles.empty()) return false;
    const int m = (int)ceilf(M * S), pw = (int)ceilf(W * S) + 2 * m, ph = (int)ceilf(H * S) + 2 * m;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = pw; bi.bmiHeader.biHeight = -ph; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = 0;
    HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, 0, 0);
    if (!b) return false;
    Surf sheet;
    sheet.alloc(-m, -m, pw, ph);
    if (!sheet.p) { DeleteObject(b); return false; }
    GdiFlush();
    SelectObject(dc, b); DeleteObject(bmp); bmp = b;
    base.release(); base = sheet; sheet = Surf();
    const float shade = s.shade;
    s = Surf(); s.x = s.y = -m; s.w = pw; s.h = ph; s.p = (uint32_t*)bits; s.shade = shade; s.unclip();
    w = W; h = H; px = left - m; py = top - m;
    grown(); born = 0; settled = false; resized = true; glow = Glide();
    memset(base.p, 0, (size_t)pw * ph * 4);
    plate(0);  // without live glass there is no picture for this size yet
    return true;
}
void Pane::lens(Surf& t, float x, float y, float W, float H, float r) {
    cutOn = y * S < t.cy0 || (y + H) * S > t.cy1;  // it is partly out of sight, and so is the drop
    cut[0] = (float)t.cx0; cut[1] = (float)t.cy0; cut[2] = (float)t.cx1; cut[3] = (float)t.cy1;
    glow.aim(x, y, W, H, r, (int)((unsigned)hot.id * 1000003u + (unsigned)hot.arg));
    aimed = true;
}
void Pane::tip(const wstr& t, float cx, float top, float minW, float minH) {
    if (t != name.t) { nameA = 0; nameAt = GetTickCount64() + 120; }
    name = glassTipAt(t, cx, top, minW, minH, 8, 8, w - 8, h - 8);
    named = true;
}
void Pane::slide(Surf& t, float x, float y, float W, float H, float r, Col c) {
    const bool fresh = !pill.on;
    pill.aim(x, y, W, H, r, (int)(x * 8));
    if (fresh) pill.put();
    if (!pill.box(x, y, W, H)) return;
    roundRect(t, x, y, W, H, r, c);
    glassDrop(t, x, y, W, H, r, .5f);
}
static ULONGLONG micro() {             // finer than the 16 ms of GetTickCount64()
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (ULONGLONG)(c.QuadPart * 1000000. / f.QuadPart);
}
static void brisk(bool on) {           // timers come on time while something moves
    static int n;
    n += on ? 1 : -1;
    if (on && n == 1) if (auto f = SYS("winmm.dll", timeBeginPeriod)) f(1);
    if (!on && !n) if (auto f = SYS("winmm.dll", timeEndPeriod)) f(1);
}
void Pane::still() { if (flowAt) { if (wnd) KillTimer(wnd, PT_FLOW); flowAt = 0; brisk(false); } }
void Pane::frame() {                   // one step further
    const ULONGLONG t = micro();
    const float ms = (t - flowAt) / 1000.f;
    glow.down = held.id && held.id == hot.id && held.arg == hot.arg && !carrying;
    const bool a = glow.step(ms), b = pill.step(ms);
    if (named && GetTickCount64() >= nameAt) nameA = min(1.f, nameA + ms / 130);
    const bool c = named && nameA < 1;
    flowAt = t;
    redraw();
    if (wnd && !a && !b && !c && !glow.moving() && !pill.moving()) still();
}
void Pane::flow() {
    if (!wnd || flowAt) return;
    flowAt = micro();
    brisk(true);
    SetTimer(wnd, PT_FLOW, 10, 0);
}
void Pane::grown() {
    if (dc2) DeleteDC(dc2);
    if (bmp2) DeleteObject(bmp2);
    dc2 = 0; bmp2 = 0; p2 = 0;
}
void Pane::present() {
    if (iconic) return;
    const float t = min(1.f, (GetTickCount64() - born) / OPEN), u = t - 1, e = 1 + 2.7f * u * u * u + 1.7f * u * u;  // a little too far, and back
    POINT at = { px, py }, from = { 0, 0 };
    SIZE z = { s.w, s.h };
    BLENDFUNCTION f = { AC_SRC_OVER, 0, (BYTE)(min(1.f, t * 2.6f) * 255), AC_SRC_ALPHA };
    const bool grow = t < 1 && p2;
    if (grow) {
        GdiFlush();
        const float m = ceilf(M * S), ax = m + fromX * w * S, ay = m + fromY * h * S, kx = 1 / (.90f + .10f * e), ky = 1 / (.82f + .18f * e);
        static std::vector<int> col;   // where every column comes from, in 1/256 of a pixel
        col.resize(s.w);
        for (int x = 0; x < s.w; x++) col[x] = (int)((ax + (x + .5f - ax) * kx - .5f) * 256);
        for (int y = 0; y < s.h; y++) {
            uint32_t* o = p2 + (size_t)y * s.w;
            const int v = (int)floorf((ay + (y + .5f - ay) * ky - .5f) * 256), iy = v >> 8;
            const uint32_t fy = v & 255;
            if (v < 0 || iy >= s.h - 1) { memset(o, 0, (size_t)s.w * 4); continue; }
            const uint32_t *a = s.p + (size_t)iy * s.w, *b = a + s.w;
            for (int x = 0; x < s.w; x++) {
                const int c = col[x], ix = c >> 8;
                if (c < 0 || ix >= s.w - 1) { o[x] = 0; continue; }
                const uint32_t p = a[ix], q = a[ix + 1], g = b[ix], d = b[ix + 1];
                if (!(p | q | g | d)) { o[x] = 0; continue; }
                const uint32_t fx = c & 255, w4 = fx * fy >> 8, w3 = fy - w4, w2 = fx - w4, w1 = 256 - fx - fy + w4, L = 0x00FF00FF;
                const uint32_t lo = ((p & L) * w1 + (q & L) * w2 + (g & L) * w3 + (d & L) * w4) >> 8 & L, hi = (((p >> 8) & L) * w1 + ((q >> 8) & L) * w2 + ((g >> 8) & L) * w3 + ((d >> 8) & L) * w4) & 0xFF00FF00;
                o[x] = lo | hi;
            }
        }
    }
    if (live && resized) {
        const float m = ceilf(M * S);
        const LiveTile t = { m, m, w * S, h * S, full ? 0 : bend * S };
        liveSize(live, px, py, s.w, s.h, &t);
        edges();
    }
    resized = false;
    if (live && (t < 1 || !settled)) {
        const float m = ceilf(M * S);
        settled = t >= 1;
        liveGrow(live, m + fromX * w * S, m + fromY * h * S, grow ? .90f + .10f * e : 1, grow ? .82f + .18f * e : 1, f.SourceConstantAlpha / 255.f);
    }
    UpdateLayeredWindow(wnd, 0, &at, &z, grow ? dc2 : dc, &from, 0, &f, ULW_ALPHA);
}
bool Pane::zone(float x, float y, float W, float H, int id, int arg, int slide) {
    const float y0 = max(y, s.cy0 / S), y1 = min(y + H, s.cy1 / S);  // only the part that can be seen
    if (y1 <= y0) return false;
    zones.push_back({ x, y0, W, y1 - y0, id, arg, slide });
    return hot.id == id && hot.arg == arg;
}
LRESULT Pane::proc(UINT m, WPARAM wp, LPARAM l) {
    const float x = GET_X_LPARAM(l) / S - ceilf(M * S) / S, y = GET_Y_LPARAM(l) / S - ceilf(M * S) / S;
    auto at = [&] { return over(x, y); };
    auto along = [&] { return max(0.f, min(1.f, held.slide == 2 ? 1 - (y - held.y) / held.h : (x - held.x) / held.w)); };
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        const int e = (int)ceilf(M * S);
        if (through && (p.x < px + e || p.y < py + e || p.x >= px + e + (int)(w * S) || p.y >= py + e + (int)(h * S))) return HTTRANSPARENT;
        break;
    }
    case WM_MOUSEACTIVATE: if (GetWindowLongPtrW(wnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE) return MA_NOACTIVATE; break;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, wnd, 0 };
        TrackMouseEvent(&t);
        if (held.id && held.slide == SL_CARRY) {
            if (!carrying && fabsf(x - downX) + fabsf(y - downY) > 7) carrying = true;
            if (carrying) { carry(x, y, 0); return 0; }
        } else if (held.id && held.slide) { drag(held.id, along(), false); return 0; }
        const Zone z = at();
        if (z.id != hot.id || z.arg != hot.arg) { hot = z; if (flowAt) frame(); else redraw(); }  // a fast mouse leaves no time for the timer
        return 0;
    }
    case WM_MOUSELEAVE: if (hot.id && !held.id) { hot = {}; redraw(); } return 0;
    case WM_LBUTTONDOWN:
        if (x < 0 || y < 0 || x >= w || y >= h) { if (!normal) close(); return 0; }  // its shadow
        held = at(); downX = x; downY = y; carrying = false;
        SetCapture(wnd);
        if (glow.a > 0) flow();
        if (held.id && held.slide && held.slide != SL_CARRY) drag(held.id, along(), false);
        return 0;
    case WM_LBUTTONUP: {
        const Zone was = held, now = at();
        const bool slider = was.slide && was.slide != SL_CARRY;
        if (was.id && slider) drag(was.id, along(), true);
        if (carrying) { carrying = false; carry(x, y, 1); held = {}; if (wnd) ReleaseCapture(); return 0; }
        held = {};
        if (glow.a > 0) flow();
        ReleaseCapture();
        if (was.id && !slider && was.id == now.id && was.arg == now.arg) act(was.id, was.arg);
        return 0;
    }
    case WM_CAPTURECHANGED: if (carrying) { carrying = false; carry(x, y, 2); } held = {}; return 0;
    case WM_RBUTTONUP: { const Zone z = at(); if (z.id) context(z.id, z.arg); return 0; }
    case WM_MOUSEWHEEL: wheel(GET_WHEEL_DELTA_WPARAM(wp)); return 0;
    case WM_SETCURSOR: SetCursor(LoadCursorW(0, cursor())); return TRUE;
    case WM_KEYDOWN: if (!key(wp) && wp == VK_ESCAPE) close(); return 0;
    case WM_CHAR: type((wchar_t)wp); return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) {
            KillTimer(wnd, PT_WATCH);
            if (normal && live) SetWindowPos(liveWnd(live), wnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);  // its glass comes along
        }
        else if (!g_menu) { if (stays()) SetTimer(wnd, PT_WATCH, 50, 0); else close(); }
        return 0;
    case WM_SIZE:
        if (!normal) break;
        if (wp == SIZE_MINIMIZED) { iconic = true; hot = {}; if (live) ShowWindow(liveWnd(live), SW_HIDE); }
        else if (iconic) {
            iconic = false;
            if (live) { ShowWindow(liveWnd(live), SW_SHOWNA); SetWindowPos(liveWnd(live), wnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER); }
            redraw();
        }
        return 0;
    case WM_TIMER:
        if (wp == PT_WATCH) { watch(); return 0; }
        if (wp == PT_FLOW) {
            if (flowAt) frame();
            return 0;
        }
        if (wp == PT_TICK) tick();
        if (wp == PT_ANIM) { const bool end = GetTickCount64() - born >= OPEN; if (end) KillTimer(wnd, PT_ANIM); present(); if (end) grown(); }
        return 0;
    }
    if (other(m, wp, l)) return 0;
    return DefWindowProcW(wnd, m, wp, l);
}

// ================================================================ menus
static const float ROW = 29, GAPROW = 11, PAD = 7;
struct MenuPane : Pane {
    const std::vector<MenuItem>* items = 0;
    MenuPane* child = 0;
    int pick = -1, open = -1, at = -1, result = 0;  // pick = lit row; at = row under the mouse; open = row whose own menu is out
    bool done = false;
    wstr wish;                         // it was clicked, but what it does is not known yet
    ULONGLONG since = 0;
    static TextOpt font() { TextOpt o; o.size = 13; o.weight = 500; return o; }
    bool line(int i) const { return !(*items)[i].id && (*items)[i].sub.empty(); }
    float rowY(int n) const { float y = PAD; for (int i = 0; i < n; i++) y += line(i) ? GAPROW : ROW; return y; }
    SIZE size() const {
        float wide = 176;
        for (auto& i : *items) { const float t = textSize(i.text, 420, font()).cx / S, u = i.hint.empty() ? 0 : textSize(i.hint, 200, font()).cx / S + 24; wide = max(wide, t + u + 62); }
        return { (LONG)ceilf(wide), (LONG)ceilf(rowY((int)items->size()) + PAD) };
    }
    void paint(Surf& s) override {
        for (int i = 0; i < (int)items->size(); i++) {
            const MenuItem& m = (*items)[i];
            const float y = rowY(i);
            if (line(i)) { fillRect(s, 14, y + GAPROW / 2 - .5f, w - 28, 1, ink(.14f)); continue; }
            zone(4, y, w - 8, ROW, i + 1);
            const bool on = (i == pick || i == open) && !m.off;
            if (on && i == pick) { glow.aim(PAD, y, w - 2 * PAD, ROW, 9, i); aimed = true; }  // it glides from row to row
            else if (on) { roundRect(s, PAD, y, w - 2 * PAD, ROW, 9, plate()); glassDrop(s, PAD, y, w - 2 * PAD, ROW, 9, .5f); }
            const Col c = on ? Col{ 0xFFFFFF, 1 } : ink(m.off ? .38f : .95f);
            if (m.check) glassIcon(s, IC_CHECK, 13, y + 8, 13, c);
            else if (m.pic && m.pic->w <= 22 * S) glassPic(s, *m.pic, (int)(19.5f * S - m.pic->w / 2.f), (int)((y + ROW / 2) * S - m.pic->h / 2.f));
            text(s, m.text, 32, y + 5.5f, w - 50, c, font());
            TextOpt o = font(); o.align = AL_RIGHT;
            if (!m.hint.empty()) text(s, m.hint, 32, y + 5.5f, w - 50, { c.rgb, c.a * .6f }, o);
            if (!m.sub.empty()) glassIcon(s, IC_RIGHT, w - 27, y + 8, 13, c);
        }
    }
    void choose(int i) {
        const MenuItem& m = (*items)[i];
        if (m.off || line(i)) return;
        if (!m.sub.empty()) { openSub(i); return; }
        if (m.wait) { wish = m.text; return; }
        result = m.id; done = true;
    }
    void openSub(int i) {
        if (!child || open == i) return;
        child->close();
        child->items = &(*items)[i].sub; child->pick = child->open = child->at = -1; child->since = 0;
        const SIZE z = child->size();
        RECT r;
        GetWindowRect(wnd, &r);
        const int m = (int)ceilf(M * S);
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTONEAREST), &mi);
        int x = r.right - m - (int)(4 * S);
        if (x + z.cx * S > mi.rcMonitor.right - 6 * S) x = r.left + m - (int)((z.cx - 4) * S);
        open = i;
        child->show((float)z.cx, (float)z.cy, x, r.top + m + (int)((rowY(i) - PAD) * S), 14, false);
        redraw();
    }
    void act(int id, int) override { choose(id - 1); }
    void hover(int i) {  // the mouse is on this row
        if (i == at) return;
        at = i; since = GetTickCount64();
        if (i >= 0 || open < 0) pick = i;
        redraw();
        SetTimer(wnd, 9, 130, 0);
    }
    bool other(UINT m, WPARAM, LPARAM) override { return m == WM_CONTEXTMENU; }
};
struct MenuState { MenuPane root, sub; };

static int nextRow(const MenuPane& p, int from, int step) {
    const int n = (int)p.items->size();
    for (int k = 0, i = from; k < n; k++) {
        i = i < 0 ? (step > 0 ? 0 : n - 1) : (i + step + n) % n;
        if (!p.line(i) && !(*p.items)[i].off) return i;
    }
    return -1;
}

static int named_(const std::vector<MenuItem>& l, const wstr& t) {  // the only one with this text, or -1
    int o = -1;
    for (size_t i = 0; i < l.size(); i++) if (!t.empty() && l[i].text == t) { if (o >= 0) return -1; o = (int)i; }
    return o;
}
int glassMenu(const std::vector<MenuItem>& list, POINT at, int how, HANDLE news, const std::function<std::vector<MenuItem>()>& then) {
    if (g_menu || list.empty()) return 0;
    std::vector<MenuItem> items = list;
    g_menu = true;
    HWND was = GetForegroundWindow();
    MenuState st;
    MenuPane &root = st.root, &sub = st.sub;
    root.items = &items; root.child = &sub;
    SIZE z = root.size();
    int x = at.x, y = at.y;
    bool up = false;
    if (how == MENU_ABOVE) { x -= (int)(z.cx * S / 2); y -= (int)(z.cy * S); }
    else {
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi);
        if (x + z.cx * S > mi.rcMonitor.right) x -= (int)(z.cx * S);
        if (y + z.cy * S > mi.rcMonitor.bottom) { y -= (int)(z.cy * S); up = true; }
    }
    root.show((float)z.cx, (float)z.cy, x, y, 14, true);
    if (news && root.wnd) SetTimer(root.wnd, 10, 15, 0);
    auto change = [&] {                // the same menu with other rows
        std::vector<MenuItem> l = then();
        if (l.empty()) return;
        const wstr lit = root.pick >= 0 ? items[root.pick].text : L"", out = root.open >= 0 ? items[root.open].text : L"";
        const bool mouse = root.pick == root.at;
        const int o = named_(l, out), w = named_(l, root.wish), v = o >= 0 ? named_(l[o].sub, sub.wish) : -1;
        if (w >= 0 && !l[w].off && l[w].id) { root.result = l[w].id; root.done = true; }
        if (v >= 0 && !l[o].sub[v].off && l[o].sub[v].id) { sub.result = l[o].sub[v].id; sub.done = true; }
        root.wish.clear(); sub.wish.clear();
        if (root.done || sub.done) return;
        const float was = root.open >= 0 ? root.rowY(root.open) : 0;
        bool same = sub.wnd && o >= 0 && l[o].sub.size() == sub.items->size();
        for (size_t i = 0; same && i < l[o].sub.size(); i++) same = l[o].sub[i].text == (*sub.items)[i].text;
        items.swap(l);                 // the old ones are still needed by the menu next to it
        const SIZE n = root.size();
        const bool size = n.cx != z.cx || n.cy != z.cy;
        if (!same || size || root.rowY(o) != was) { sub.close(); root.open = -1; }
        else { root.open = o; sub.items = &items[o].sub; sub.redraw(); }
        root.pick = named_(items, lit); root.at = -1;
        if (size) {
            RECT r;
            GetWindowRect(root.wnd, &r);
            MONITORINFO mi = { sizeof mi };
            GetMonitorInfoW(MonitorFromWindow(root.wnd, MONITOR_DEFAULTTONEAREST), &mi);
            const int e = (int)ceilf(M * S), gap = (int)(6 * S);
            int X = r.left + e, Y = r.top + e;
            if (x < at.x) X += (int)(z.cx * S) - (int)(n.cx * S);
            if (up) Y += (int)(z.cy * S) - (int)(n.cy * S);
            X = max((int)mi.rcMonitor.left + gap, min((int)mi.rcMonitor.right - gap - (int)(n.cx * S), X));
            Y = max((int)mi.rcMonitor.top + gap, min((int)mi.rcMonitor.bottom - gap - (int)(n.cy * S), Y));
            z = n;
            if (!root.alive() || !root.reshape((float)n.cx, (float)n.cy, X, Y)) root.show((float)n.cx, (float)n.cy, X, Y, 14, true);
        }
        if (!root.wnd) return;
        root.redraw();
        RECT r; POINT c;
        GetWindowRect(root.wnd, &r); GetCursorPos(&c);
        root.hot = root.over((c.x - r.left) / S - ceilf(M * S) / S, (c.y - r.top) / S - ceilf(M * S) / S);
        if (mouse || root.hot.id) { root.pick = -1; root.hover(root.hot.id - 1); root.redraw(); }
    };
    MSG m, after = {};
    const HWND first = GetForegroundWindow();
    while (root.wnd && !root.done && !sub.done) {
        const BOOL g = GetMessageW(&m, 0, 0, 0);
        if (g <= 0) { if (!g) PostQuitMessage((int)m.wParam); break; }
        MenuPane* on = m.hwnd == root.wnd ? &root : sub.wnd && m.hwnd == sub.wnd ? &sub : 0;
        if (!on && (m.message == WM_LBUTTONDOWN || m.message == WM_RBUTTONDOWN || m.message == WM_MBUTTONDOWN || m.message == WM_NCLBUTTONDOWN)) { after = m; break; }
        if (m.message == WM_KEYDOWN || m.message == WM_SYSKEYDOWN) {
            MenuPane& p = sub.wnd && sub.pick >= 0 ? sub : root;
            const WPARAM k = m.wParam;
            if (k == VK_ESCAPE || k == VK_MENU || k == VK_F10) { if (&p == &sub && k == VK_ESCAPE) { sub.close(); root.open = -1; root.redraw(); } else break; }
            else if (k == VK_DOWN || k == VK_UP) { p.pick = nextRow(p, p.pick, k == VK_DOWN ? 1 : -1); p.redraw(); }
            else if ((k == VK_RETURN || k == VK_SPACE) && p.pick >= 0) { const bool more = !(*p.items)[p.pick].sub.empty(); p.choose(p.pick); if (more && sub.wnd) { sub.pick = nextRow(sub, -1, 1); sub.redraw(); } }
            else if (k == VK_RIGHT && &p == &root && root.pick >= 0 && !items[root.pick].sub.empty()) { root.openSub(root.pick); if (sub.wnd) { sub.pick = nextRow(sub, -1, 1); sub.redraw(); } }
            else if (k == VK_LEFT && &p == &sub) { sub.close(); root.pick = root.open; root.open = -1; root.redraw(); }
            continue;
        }
        if (m.message == WM_TIMER && m.wParam == 10 && on) { if (!root.held.id && !sub.held.id && WaitForSingleObject(news, 0) == WAIT_OBJECT_0) { KillTimer(m.hwnd, 10); change(); } continue; }
        if (m.message == WM_TIMER && m.wParam == 9 && on) {  // resting on a row opens or closes the menu next to it
            KillTimer(m.hwnd, 9);
            if (on == &root && root.at >= 0 && root.at != root.open) {
                if (!items[root.at].sub.empty()) root.openSub(root.at);
                else if (root.open >= 0) { sub.close(); root.open = -1; root.redraw(); }
            }
            continue;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
        if (on && on->wnd && (m.message == WM_MOUSEMOVE || m.message == WM_MOUSELEAVE)) on->hover(on->hot.id - 1);
        if (!root.wnd) break;
        const HWND f = GetForegroundWindow();
        if (f && f != first && f != root.wnd) break;  // the user went to another window
    }
    const int c = root.done ? root.result : sub.done ? sub.result : 0;
    const bool mine = root.wnd && GetForegroundWindow() == root.wnd;
    sub.close();
    if (mine && was && IsWindow(was)) SetForegroundWindow(was);
    root.close();
    g_menu = false;
    if (after.hwnd) PostMessageW(after.hwnd, after.message, after.wParam, after.lParam);
    return c;
}
