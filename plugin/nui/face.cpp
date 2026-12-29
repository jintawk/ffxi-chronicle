// face.cpp - see face.hpp
#include "face.hpp"

#include <algorithm>
#include <cmath>

namespace nui {
namespace {

// halves up, whatever the sign: text moves by whole pixels together with what it stands on
float whole(float v) { return std::floor(v + 0.5f); }

int page_px(float want) { return int((std::max)(float(kFontMinPx), (std::min)(float(kFontMaxPx), whole(want)))); }

}  // namespace

bool face_open(std::string const& name, float size, int weight, float f, float S, FontFace& out, std::string& err) {
    FontFace n;
    n.name = name;
    n.size = size;
    n.weight = weight;
    n.f = f;
    n.S = S;
#ifdef NUI_FAULT_FONT_STRETCH                   // self-test: the page made for scale 1 and stretched
    int const px = page_px(size);
#else
    int const px = page_px(size * S);
#endif
#ifdef NUI_FAULT_FONT_ADV_TARGET                // self-test: advances from the target's size: they move with supersampling
    int const lay = px;
    float const lf = S;
#else
    int const lay = page_px(size * f);
    float const lf = f;
#endif
    if (!font_open(name, px, weight, n.page, err)) return false;
    n.texel = float(px) == whole(size * S) ? 1.0f : size * S / float(px);
    FontPage other;
    if (lay != px && !font_open(name, lay, weight, other, err)) return false;
    FontPage const& l = lay != px ? other : n.page;
    for (int i = 0; i < kFontGlyphs; ++i) n.adv[i] = l.glyph[i].adv;
    n.ascent = l.ascent;
    n.descent = l.descent;
    n.height = l.height;
    n.cap = l.cap;
    bool const fits = float(lay) == whole(size * lf);          // else the size is outside the page limits
    n.unit = fits ? 1.0f / lf : size / float(lay);
    n.step = !fits ? size * S / float(lay) : lf == S ? 1.0f : S / lf;
    float const t = n.texel, soft = t == 1.0f ? 0.0f : 0.5f;   // as face_text places a glyph
    for (int i = 0; i < kFontGlyphs; ++i) {
        FontGlyph const& g = n.page.glyph[i];
        if (!g.w || !g.h) continue;
        float const gx = (float(g.left) - soft) * t, gy = -(float(g.top) + soft) * t;
        n.over.x0 = (std::min)(n.over.x0, gx);
        n.over.y0 = (std::min)(n.over.y0, gy);
        n.over.x1 = (std::max)(n.over.x1, gx + (float(g.w) + 2 * soft) * t - float(n.adv[i]) * n.step);
        n.over.y1 = (std::max)(n.over.y1, gy + (float(g.h) + 2 * soft) * t);
    }
    out = std::move(n);
    return true;
}

float face_width(FontFace const& face, std::string const& text) {
    int w = 0;
    for (char const *p = text.data(), *end = p + text.size(); p < end;) w += face.adv[font_slot(utf8_next(p, end))];
    return float(w) * face.unit;
}

void face_text(DrawList& dl, int tex, FontFace const& face, float x, float y, std::string const& text, uint32_t col, int style) {
    float const S = face.S;
    if (!(S > 0)) return;
    // the pen starts on a whole pixel and moves by whole layout pixels: with S = f every glyph is then exactly
    // where the font's own spacing puts it, wherever the text starts
#ifndef NUI_FAULT_FONT_NO_SNAP
    auto snap = [](float v) { return whole(v); };
#else
    auto snap = [](float v) { return v; };                   // self-test: glyphs between pixels
#endif
    float const x0 = snap((x + dl.ox) * S), base = snap((y + dl.oy) * S) + snap(float(face.ascent) * face.step);
    bool const exact = face.texel == 1.0f;
    int const old = dl.blend;
    auto glyph = [&](int slot, int pen, float off, uint32_t c) {
        FontGlyph const& g = face.page.glyph[slot];
        if (!g.w || !g.h) return;
        float gx = x0 + (face.step == 1.0f ? float(pen) : snap(float(pen) * face.step)) + off, gy = base + off, gw = g.w, gh = g.h;
        float u0 = g.u, v0 = g.v, u1 = float(g.u + g.w), v1 = float(g.v + g.h);
        if (exact) {
            gx += g.left;
            gy -= g.top;
        } else {                                             // stretched: half a clear texel around it, for the filter
            float const t = face.texel;
            gx += (float(g.left) - 0.5f) * t;
            gy -= (float(g.top) + 0.5f) * t;
            gw = (gw + 1) * t;
            gh = (gh + 1) * t;
            u0 -= 0.5f; v0 -= 0.5f; u1 += 0.5f; v1 += 0.5f;
        }
        // Linear, though a texel lands on a pixel and point gives the same pixels: when the target's size changes, or
        // something behind the device enlarges the picture, the text is soft until its page fits, not broken.
        dl.quad(tex, kLinear, gx / S - dl.ox, gy / S - dl.oy, (gx + gw) / S - dl.ox, (gy + gh) / S - dl.oy,
                u0, v0, u1, v1, c);
    };
    auto run = [&](float off, uint32_t c, int blend) {
        dl.blend = blend;
        int pen = 0;
        for (char const *p = text.data(), *end = p + text.size(); p < end;) {
            int const slot = font_slot(utf8_next(p, end));
            glyph(slot, pen, off, c);
            pen += face.adv[slot];
        }
    };
    bool const shadow = (style & kFaceShadow) != 0;
#ifndef NUI_FAULT_FONT_ADD_IGNORED
    int const ink = style & kFaceAdd ? 1 : 0;
#else
    int const ink = 0;                                       // self-test: added text is blended
#endif
#ifndef NUI_FAULT_FONT_ADD_SHADOW
    int const dark = 0;                                      // black added would be nothing
#else
    int const dark = ink;                                    // self-test: the shadow added with the text
#endif
#ifndef NUI_FAULT_FONT_SHADOW_OVER
    if (shadow) run(1.0f, col & 0xFF000000u, dark);          // all of it first: no glyph's shadow on its neighbour
    run(0.0f, col, ink);
#else
    run(0.0f, col, ink);                                     // self-test: the shadow over the text
    if (shadow) run(1.0f, col & 0xFF000000u, dark);
#endif
    dl.blend = old;
}

// The pen's whole way and the furthest any glyph of the font reaches out of it (over), so a line costs its bytes, not
// its glyphs. In target px, with a pixel on every side for the roundings that see the offset (the pen's start and the
// line's top, half a pixel each), half a one for the pen's own, and a pixel right and down for the shadow.
Rect face_box(FontFace const& face, float x, float y, std::string const& text, bool shadow) {
    float const S = face.S;
    if (!(S > 0)) return Rect {1e9f, 1e9f, -1e9f, -1e9f};    // face_text draws nothing
    int pen = 0, lo = 0, hi = 0;
    for (char const *p = text.data(), *end = p + text.size(); p < end;) {
        pen += face.adv[font_slot(utf8_next(p, end))];
        lo = (std::min)(lo, pen);
        hi = (std::max)(hi, pen);
    }
    float const base = whole(float(face.ascent) * face.step), more = shadow ? 2.5f : 1.5f;
#ifndef NUI_FAULT_SCROLL_FONT_TIGHT       // self-test: what hangs below the line's letters is not in the box
    float const below = face.over.y1 + more;
#else
    float const below = 0;
#endif
    return Rect {x + (float(lo) * face.step + face.over.x0 - 1.5f) / S, y + (base + face.over.y0 - 1.5f) / S,
                 x + (float(hi) * face.step + face.over.x1 + more) / S, y + (base + below) / S};
}

}  // namespace nui
