// assets.hpp - the game's own UI art, read from the install (read-only) into one CPU atlas.
//
// Everything here is the client's pixels and the client's recipes:
//   - window type N frame + body: ROM/0/(13+N).DAT ('menu    newtex', 'hfr1', 'vfr1', 'corner') and
//     the frame recipe in the same file, the 0x31 sprite sheet 'menu    win00' (10 sprites: body
//     with vertex colours, four corners with alpha fades, top/bottom rules, side rules);
//   - the chat / menu text font 'font    moji' (ASCII rows) + its advance widths from FFXiMain.dll;
//   - the italic serif title / nameplate font 'font    font' + 'font    fontshp' glyph table;
//   - the window title font 'menu    menu2fon' (the log window's "window1:say"), glyph cells below;
//   - the HUD gauge 'menu    gauge'.
// Nothing decoded is ever written to disk by the renderer itself.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace nui {

// Atlas layout (1024 x 512, A8R8G8B8, origin top-left)
constexpr int kAtlasW = 1024, kAtlasH = 512;
constexpr int kMojiX = 0, kMojiY = 0;                 // 1024 x 32: ASCII 0x20-0x7F, 16 px cells
constexpr int kBodyX = 0, kBodyY = 32;                // 128 x 128 newtex
constexpr int kHfrX = 128, kHfrY = 32;                // 32 x 32
constexpr int kVfrX = 160, kVfrY = 32;                // 32 x 32
constexpr int kCornerX = 192, kCornerY = 32;          // 32 x 32
constexpr int kGaugeX = 224, kGaugeY = 32;            // 64 x 64
constexpr int kWhiteX = 296, kWhiteY = 40;            // 8 x 8 opaque white
constexpr int kFontX = 512, kFontY = 32;              // 256 x 256 'font    font'
constexpr int kM2fX = 768, kM2fY = 32;                // 256 x 256 'menu    menu2fon' (window titles, 1.2.3)

// One quad of a 0x31 sprite: logical vertices TL TR BL BR, texel rect, 4 vertex colours
// (FFXI convention: 0x80 = 1.0 for colour and alpha).
struct SpriteQuad {
    int16_t v[8];
    uint16_t w, h, u, vv;
    uint8_t col[4][4];      // per vertex R G B A
    // the PS2 blend the client draws the quad with (record bytes 41-44, copied to the cell's +0x2D..+0x30 and
    // handed to the client's blend setup 0x1011F300): blending on, then the selectors A, B, D of
    // (A - B) * As + D, each 0 = the texture (source), 1 = the frame buffer, 2 = zero
    uint8_t mode[4];
    char tex[17];
};

struct Glyph {                 // title font glyph (ASCII 0x20 + i)
    float u0, v0, u1, v1;      // atlas pixels
    float lw, lh, top;         // logical size and top offset
};

struct WGlyph {                // window title glyph (ASCII 0x20 + i): the font of the game's own window titles
    float u0, v0;              // atlas pixels (top-left); drawn 1:1, w x h texels
    float w, h, top, adv;      // size, top relative to the window's top edge, advance; w == 0: none (spaces advance)
};

// The baseline of the text font in its 16 px cell on the client this was written against (rows from the cell's top, which
// is a T command's y): what Assets::base is when it cannot be found in the font itself.
constexpr int kMojiBase = 14;

struct Assets {
#ifdef NUI_TEST_CLOCK                       // test (test_render "ex"): how many are alive in this module
    Assets();
    Assets(Assets const& o);
    ~Assets();
#endif
    std::vector<uint32_t> atlas;            // kAtlasW * kAtlasH, 0xAARRGGBB
    signed char widths[96] {};              // moji advance widths, ASCII 0x20..0x7F
    bool widths_from_game = false;
    int base = kMojiBase;                   // moji: rows from the cell's top to the baseline, found in the font's pixels
    Glyph title[95] {};
    WGlyph wtitle[95] {};
    bool have_wtitle = false;
    bool have_title = false, have_gauge = false, have_window = false, have_moji = false;
    std::vector<std::vector<SpriteQuad>> frame;   // 'menu    win00' sprites
    std::string log;

    // Where the menu DAT's pieces were found, for a later load of the same install (`same`, below)
    struct MenuPlace {
        std::string dir, path;              // the install, the menu DAT; path empty: not every piece was there
        unsigned fid = 0;
        uint32_t off[4] {};                 // the chunks of moji, gauge, font and menu2fon
        std::string note;                   // what the log said of the title font's sheet
    } menu;
    // What this load cost: bytes read from the window DAT and the menu DAT, the largest temporary for a texture
    std::size_t read_bytes = 0, temp_bytes = 0;

    // ffxi_dir ends with a backslash; window_type 1-8. want_pixels false: everything but the atlas
    // pixels (fonts' widths and glyph table, the frame recipe; atlas stays empty), for a module that
    // finds the atlas in the shared cache (cache.hpp).
    // True once the text font is there, which is the floor: everything else falls back (built-in
    // advance widths, a plain frame for missing window art, a flat bar for a missing gauge), and
    // `log` names each piece that is missing, why, and the folder it was read from.
    // same: an Assets loaded before, or null. The menu DAT (fonts, gauge) is the same for every window type,
    // so when `same` holds all of it from this install its metrics are copied and only the pixels are read, each
    // from where it was found; without pixels the menu DAT is not opened.
    bool load(std::string const& ffxi_dir, int window_type, unsigned menu_fid = 39542, bool want_pixels = true,
              Assets const* same = nullptr);
    // the title font can be drawn: its glyphs were read and 'M' has a height (review REND-9)
    bool title_ok() const { return have_title && title['M' - 0x20].lh > 0; }
};

// The frame recipe Ui::window can draw from (review REND-8): sprites 0-8 each have a quad, and sprite 9
// (the active window's body) either has one or is absent.
bool frame_recipe_ok(std::vector<std::vector<SpriteQuad>> const& frame);

// Times FFXiMain.dll was read for the font's advance widths in this module (tests). 1.2.6 (review
// HOST-5): read once per install directory, then kept.
long assets_dll_reads();
#ifdef NUI_TEST_CLOCK
long assets_live();                         // test: Assets objects alive in this module
#endif

}  // namespace nui
