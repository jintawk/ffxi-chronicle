// face.hpp - a system font as an addon uses it: a name, a size in Lua units and a weight, at the scale the module
// draws in now. font.hpp makes the page of glyphs, this lays text out and draws it.
//
// Two scales. f is Lua's own (screen()'s f): one Lua unit is f px of the screen Lua knows. S is one Lua unit in
// pixels of the render target, which is f unless the game renders larger than the window (supersampling). Lua
// cannot know S before the first frame, so what it lays out with (advances, line height) comes from f alone: the
// font's own whole-pixel advances at round(size x f) px. The page is made at round(size x S) px, so its texels are
// drawn one to a pixel, and every glyph is put on a whole pixel of the target: sharp at any scale.
#pragma once
#include "font.hpp"
#include "ui.hpp"

#include <string>

namespace nui {

constexpr int kMaxFonts = 8;                             // per module
constexpr float kMinFontSize = 6, kMaxFontSize = 64;     // Lua units

struct FontFace {
    std::string name;                          // as asked for
    float size = 0;
    int weight = 0;
    float f = 0, S = 0;
    FontPage page;                             // the glyphs, at the target's size
    float texel = 1;                           // target px per texel: 1 unless the size is outside the page limits
    // for the layout, in px at f; unit = one of them in Lua units
    std::int16_t adv[kFontGlyphs] {};
    int ascent = 0, descent = 0, height = 0, cap = 0;
    float unit = 1;
    float step = 1;                            // and in target px (exactly 1 when S = f)
    // how far a glyph reaches, in target px: left of its pen, over the baseline, right of its advance, under it
    Rect over {0, 0, 0, 0};
};

// Opens the font for these scales (font_open, twice when f and S need two sizes): its errors, its threads.
bool face_open(std::string const& name, float size, int weight, float f, float S, FontFace& out, std::string& err);

float face_width(FontFace const& face, std::string const& text);      // Lua units

// The F command's style, bits.
enum FaceStyle : int {
    kFaceShadow = 1,       // every glyph first in black at the colour's alpha, one target pixel right and down
    kFaceAdd = 2,          // the glyphs added to what is under them, as Ui::text's are, and not blended; a shadow stays blended
};

// Draws UTF-8 text from x with the line's top at y (Lua units); tex = the page's texture handle, style: FaceStyle bits.
void face_text(DrawList& dl, int tex, FontFace const& face, float x, float y, std::string const& text, uint32_t col, int style);

// A box around everything face_text draws for this text, whatever the list's offset (Lua units).
Rect face_box(FontFace const& face, float x, float y, std::string const& text, bool shadow);

}  // namespace nui
