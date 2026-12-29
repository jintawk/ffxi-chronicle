// font.hpp - a page of glyphs of a system (TrueType) font, made with GDI: which characters, where each one is
// in the page, its metrics, and the page's pixels.
//
//   FontPage page;                                                  // the Lua (worker) thread
//   if (font_open("Tahoma", 14, 400, page, err)) ...                // metrics and layout, no pixels
//   font_raster(page, px, err);                                     // the decode thread: the pixels
//
// A page holds a fixed set of 199 characters at one pixel size and weight, and it is a function of its cache
// key (page.key): every module that opens the same font gets the same table, so a page another module made is
// drawn with this module's own. Open a font when the setting changes, never from a packet or mouse handler.
//
// Threads: each call makes its own device context and font, uses them on the calling thread only and deletes
// them before it returns (also when it throws: an owner struct holds them), so font_open and font_raster may run
// at the same time on two threads. A context may not be used by two threads at once and a memory context dies
// with the thread that made it, which is why none is kept. Nothing here may run on the render thread.
//
// gdi32 is bound by name on the first call: a consumer's build links nothing new, and a module that never opens
// a font neither imports nor loads it.
#pragma once
#include "cache.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace nui {

// The characters of a page, in page order: U+0021-007E, U+00A1-00FF, then en and em dash, the four curly
// quotes, bullet, ellipsis, euro, trade mark. The space (and U+00A0) has an advance and no ink.
constexpr int kFontInked = 199, kFontSpace = kFontInked, kFontGlyphs = kFontInked + 1;
constexpr int kFontMinPx = 4, kFontMaxPx = 48;
constexpr int kFontGutter = 1;                 // clear texels on each side of a glyph's box
constexpr int kFontMaxPage = 1024;             // the largest page is 1024 x 1024
constexpr std::uint16_t kFontNoGlyph = 0xFFFF;

// A glyph's box in the page (u, v = its first texel, the gutter is outside it) and where it goes: the box's
// left edge is `left` px right of the pen, its top edge `top` px above the baseline. w = 0: nothing to draw.
struct FontGlyph {
    std::uint16_t u = 0, v = 0, w = 0, h = 0;
    std::int16_t left = 0, top = 0, adv = 0;
};

struct FontPage {
    NcKey key {};
    std::wstring name;                         // as asked for: what GDI is given again by font_raster
    std::string family;                        // the font's own name, UTF-8
    int px = 0, weight = 0;                    // em height in pixels; 400 or 700
    int ascent = 0, descent = 0, height = 0;   // of a line, in px (height = ascent + descent)
    int cap = 0;                               // the height of 'H'
    int w = 0, h = 0;                          // the page's size in texels
    FontGlyph glyph[kFontGlyphs];              // a character the font lacks has the glyph of '?'
    std::uint16_t index[kFontGlyphs] {};       // the font's own glyph numbers, kFontNoGlyph = lacking
};

// The code point at p (p < end), moving p past it. Malformed UTF-8 (a stray or missing continuation byte, an
// overlong form, a surrogate, above U+10FFFF) gives U+FFFD once for each broken piece.
std::uint32_t utf8_next(char const*& p, char const* end);
std::uint32_t font_char(int slot);             // the character of a slot, 0 to kFontSpace
int font_slot(std::uint32_t c);                // its slot; that of '?' for a character not in the set
int font_width(FontPage const& page, char const* text, std::size_t n);     // sum of the advances, px

// Places every glyph with ink in the first page size that holds them all, on shelves in slot order, each in a
// cell with its gutter. false when even the largest is too small.
bool font_pack(FontGlyph* g, int n, int& w, int& h);

// Which font it is, for the key: its own name (case ignored) and its 54-byte 'head' table, which carries a
// checksum of the whole file, so two files under one name differ.
std::uint64_t font_hash(std::wstring const& family, unsigned char const* head, std::size_t n);

// Opens a font by name (UTF-8; font_have has the rule). false with err when it is not installed (GDI quietly
// offers another one: err names it), is not an outline font, or does not fit. Throws only for lack of memory;
// `out` is set on success only.
bool font_open(std::string const& name, int px, int weight, FontPage& out, std::string& err);

// Whether font_open would find a font under this name (UTF-8): one function decides for both. No page, no metrics,
// nothing kept. false with err, the reason font_open gives. A name it takes can still fail in font_open for its size,
// weight or glyphs.
//
// The names that count are those GDI opens a font by, as the font's file has them for Windows, in any language, case
// ignored: its family name ("Arial") and its full name ("Arial Bold"). A name of 32 characters or more is found whole
// or by its first 31, which is what Windows lists it under. Anything else (a typographic family, a named instance of a
// variable font, a name that Windows maps to another font) makes GDI give a substitute, and that is refused: the text
// would be in a font nobody chose, and another one on every system.
bool font_have(std::string const& name, std::string& err);

// The page's pixels, page.w x page.h ARGB, top row first: white, alpha = coverage. false with err when GDI fails
// or the font under that name is no longer the one the page was laid out for. Throws as font_open does.
bool font_raster(FontPage const& page, std::vector<std::uint32_t>& px, std::string& err);

// The gdi32 functions used, bound by the first call; null when that failed. The tests put their own in.
struct FontGdi {
    decltype(&::CreateCompatibleDC) create_dc;
    decltype(&::DeleteDC) delete_dc;
    decltype(&::CreateFontW) create_font;
    decltype(&::SelectObject) select;
    decltype(&::DeleteObject) delete_object;
    decltype(&::GetTextFaceW) text_face;
    decltype(&::GetTextMetricsW) text_metrics;
    decltype(&::GetFontData) font_data;
    decltype(&::GetGlyphIndicesW) glyph_indices;
    decltype(&::GetGlyphOutlineW) glyph_outline;
};
FontGdi* font_gdi();
bool font_gdi_bound();                         // whether anything has asked for it yet

}  // namespace nui
