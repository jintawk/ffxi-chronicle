// font.cpp - see font.hpp. GetGlyphOutline(GGO_GRAY8_BITMAP) rather than text drawn into a bitmap: the text
// calls obey the font's 'gasp' table, which in common fonts asks for no smoothing at 9 to 17 px, so they give
// one-bit text at exactly the sizes used here. The glyph call gives 65 grey levels at every size.
#include "font.hpp"

#include <algorithm>
#include <utility>

namespace nui {

namespace {

constexpr DWORD sfnt_tag(char a, char b, char c, char d) {      // GetFontData wants the first letter lowest
    return DWORD(std::uint8_t(a)) | DWORD(std::uint8_t(b)) << 8 | DWORD(std::uint8_t(c)) << 16 | DWORD(std::uint8_t(d)) << 24;
}
constexpr DWORD kHeadBytes = 54;
constexpr DWORD kMaxNameTable = 1u << 20;
#ifndef NUI_FAULT_FONT_NAMES_UNBOUNDED          // self-test: a table of many long names is read whole
constexpr std::size_t kMaxNameChars = 255;      // UTF-16 units of a font's name: the asked one and those in the file
constexpr int kMaxNames = 1024;                 // names of one font looked at; fonts with every language have about 150
#else
constexpr std::size_t kMaxNameChars = 0x10000;
constexpr int kMaxNames = 0x10000;
#endif
constexpr std::size_t kGdiNameChars = LF_FACESIZE - 1;     // what GDI takes, and what it calls a font with a longer name
constexpr UINT kGrey = GGO_GRAY8_BITMAP | GGO_GLYPH_INDEX;
MAT2 const kIdentity {{0, 1}, {0, 0}, {0, 0}, {0, 1}};

std::uint32_t const kPunctuation[] = {0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC, 0x2122};
constexpr int kAscii = 0x7E - 0x21 + 1, kLatin1 = 0xFF - 0xA1 + 1;
static_assert(kAscii + kLatin1 + int(sizeof kPunctuation / sizeof kPunctuation[0]) == kFontInked, "the page's characters");
constexpr int kQuery = '?' - 0x21;

FontGdi g_gdi {};
volatile LONG g_gdi_state = 0;                  // 0 not bound, 1 being bound, 2 bound

template <typename T>
bool bind(HMODULE m, T& fn, char const* name) {
    fn = reinterpret_cast<T>(reinterpret_cast<void*>(GetProcAddress(m, name)));
    return fn != nullptr;
}

// A font selected into a memory context of its own; everything is given back on every way out.
struct OpenFont {
    FontGdi const& g;
    HDC dc = nullptr;
    HFONT font = nullptr;
    HGDIOBJ old = nullptr;

    explicit OpenFont(FontGdi const& gdi) : g(gdi) {}
    OpenFont(OpenFont const&) = delete;
    OpenFont& operator=(OpenFont const&) = delete;
    ~OpenFont() {
        if (old) g.select(dc, old);
#ifndef NUI_FAULT_FONT_LEAK                     // self-test: the font object is never deleted
        if (font) g.delete_object(font);
#endif
        if (dc) g.delete_dc(dc);
    }
    bool open(std::wstring const& name, int px, int weight) {
        std::wstring const cut = name.substr(0, kGdiNameChars);
        dc = g.create_dc(nullptr);
        if (!dc) return false;
        font = g.create_font(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                             CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, cut.c_str());
        if (!font) return false;
        old = g.select(dc, font);
        return old != nullptr;
    }
};

wchar_t fold(wchar_t c) { return c >= L'A' && c <= L'Z' ? wchar_t(c + 32) : c; }
bool same_name(std::wstring const& a, std::wstring const& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) { return fold(x) == fold(y); });
}

// Is `asked` a font's own name? GDI knows a font whose name has 32 characters or more by the first 31 of them.
bool is_name(std::wstring const& own, std::wstring const& asked) {
#ifndef NUI_FAULT_FONT_LONG_NAME                // self-test: the name GDI lists such a font under is refused
    if (own.size() > kGdiNameChars && asked.size() == kGdiNameChars) return same_name(own.substr(0, kGdiNameChars), asked);
#endif
    return same_name(own, asked);
}

std::string to_utf8(std::wstring const& w) {
    int const n = w.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(std::size_t((std::max)(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

unsigned be16(unsigned char const* p) { return unsigned(p[0]) << 8 | p[1]; }

std::wstring gdi_face(OpenFont const& f) {
    wchar_t b[LF_FACESIZE + 1] {};
    f.g.text_face(f.dc, LF_FACESIZE, b);
    return b;
}

// What the font in the context calls itself.
struct Identity {
    std::wstring family;                        // its English family name (else its first; else GetTextFace's)
    bool match = false;                         // the name asked for is one of its own, in any language
    std::uint64_t hash = 0;
};

// false: not an outline font (it has no tables). The names come from the font's own 'name' table, not from
// GetTextFace: that repeats an alias the registry points at another font ("MS Shell Dlg" for Tahoma), so it
// would take a substitute for the font asked for, and it may answer in the system's language.
// Only names 1 and 4 count: GDI opens a font by no other (not by 16 and 17, the family and style of newer programs, nor
// by a named instance of a variable font), it gives a substitute for those. The table is the file's word: every length
// and offset in it is 16 bits, so no sum below can wrap, and the work is bounded whatever they say.
bool identify(OpenFont const& f, std::wstring const& asked, Identity& out) {
    unsigned char head[kHeadBytes];
    if (f.g.font_data(f.dc, sfnt_tag('h', 'e', 'a', 'd'), 0, head, kHeadBytes) != kHeadBytes) return false;
    DWORD const tag = sfnt_tag('n', 'a', 'm', 'e');
    DWORD const n = f.g.font_data(f.dc, tag, 0, nullptr, 0);
    if (n != GDI_ERROR && n >= 6 && n <= kMaxNameTable) {
        std::vector<unsigned char> d(n);
        if (f.g.font_data(f.dc, tag, 0, d.data(), n) == n) {
            std::size_t const count = be16(&d[2]), base = be16(&d[4]);
            bool english = false;
            int names = 0;
            for (std::size_t i = 0; i < count && 6 + 12 * (i + 1) <= n && names < kMaxNames; ++i) {
                unsigned char const* r = &d[6 + 12 * i];
                unsigned const id = be16(r + 6);        // 1 family, 4 full name ("Arial Bold"): GDI finds a font by both
                std::size_t const len = be16(r + 8), at = base + be16(r + 10);
                if (be16(r) != 3 || (id != 1 && id != 4) || at + len > n) continue;       // 3 = Windows, UTF-16
                if (len / 2 > kMaxNameChars) continue;
                ++names;
                std::wstring s;
                s.reserve(len / 2);
                for (std::size_t k = 0; k + 1 < len; k += 2) s += wchar_t(be16(&d[at + k]));
                if (is_name(s, asked)) out.match = true;
                bool const en = be16(r + 4) == 0x409;
                if (id == 1 && !s.empty() && (out.family.empty() || (en && !english))) {
                    out.family = s;
                    english = en;
                }
            }
        }
    }
    if (out.family.empty()) {                   // no name for Windows in it: GDI's word is all there is
        out.family = gdi_face(f);
        out.match = same_name(out.family, asked);
    }
    out.hash = font_hash(out.family, head, kHeadBytes);
    return true;
}

// A font's name in UTF-16, up to its first NUL; false with err when it cannot be one.
bool wide_name(std::string const& name, std::wstring& out, std::string& err) {
    out.clear();
    for (char const *p = name.data(), *end = p + name.size(); p < end && out.size() <= kMaxNameChars;) {
        std::uint32_t const c = utf8_next(p, end);
        if (!c) break;
        if (c >= 0x10000) out += wchar_t(0xD7C0 + (c >> 10));
        out += wchar_t(c >= 0x10000 ? 0xDC00 + (c & 0x3FF) : c);
    }
    if (!out.empty() && out.size() <= kMaxNameChars) return true;
    err = out.empty() ? "no font name" : "font name too long (" + std::to_string(kMaxNameChars) + " characters at most)";
    return false;
}

// The one rule of which font a name is, for font_open and font_have. Selects the font GDI gives for the name into f and
// refuses what is not the font asked for, is no outline font or has no Latin letters. asked: the name in UTF-16, index:
// the glyph numbers of a page's characters.
bool open_named(OpenFont& f, std::string const& name, int px, int weight, std::wstring& asked, Identity& id,
                std::uint16_t (&index)[kFontGlyphs], std::string& err) {
    if (!wide_name(name, asked, err)) return false;
    if (!f.open(asked, px, weight)) {
        err = "Windows could not make the font '" + name + "'";
        return false;
    }
    if (!identify(f, asked, id)) {
        std::wstring const got = gdi_face(f);
        err = same_name(got, asked.substr(0, kGdiNameChars))
                  ? "'" + name + "' is not an outline (TrueType) font"
                  : "font '" + name + "' is not installed (Windows would use '" + to_utf8(got) + "')";
        return false;
    }
#ifndef NUI_FAULT_FONT_SUBST                    // self-test: whatever GDI offers is taken
    if (!id.match) {
        err = "font '" + name + "' is not installed (Windows would use '" + to_utf8(id.family) + "')";
        return false;
    }
#endif
    wchar_t chars[kFontGlyphs];
    for (int i = 0; i < kFontGlyphs; ++i) chars[i] = wchar_t(font_char(i));
#ifndef NUI_FAULT_FONT_MISSING_BOX              // self-test: a character the font lacks is its empty box
    DWORD const mark = GGI_MARK_NONEXISTING_GLYPHS;
#else
    DWORD const mark = 0;
#endif
    if (f.g.glyph_indices(f.dc, chars, kFontGlyphs, index, mark) == GDI_ERROR || index[kQuery] == kFontNoGlyph) {
        err = "font '" + name + "' has no Latin letters";
        return false;
    }
    return true;
}

// The box and advance of one glyph as its grey bitmap has them (GGO_METRICS is allowed to give the one-bit
// glyph's box instead). -> the bitmap's size in bytes, 0 = no ink, GDI_ERROR = failed
DWORD grey_metrics(OpenFont const& f, std::uint16_t index, GLYPHMETRICS& m) {
    m = {};
    DWORD const n = f.g.glyph_outline(f.dc, index, kGrey, &m, 0, nullptr, &kIdentity);
    if (n == 0) m.gmBlackBoxX = m.gmBlackBoxY = 0;         // a space has a 1 x 1 box and no bitmap
    return n;
}
std::size_t grey_stride(std::size_t w) {
#ifdef NUI_FAULT_FONT_STRIDE                    // self-test: rows taken as packed; GDI pads them to 4 bytes
    return w;
#else
    return (w + 3) & ~std::size_t(3);
#endif
}

}  // namespace

FontGdi* font_gdi() {
    for (;;) {
        LONG const s = InterlockedCompareExchange(&g_gdi_state, 1, 0);
        if (s == 2) return &g_gdi;
        if (s == 0) break;
        Sleep(0);
    }
    HMODULE const m = LoadLibraryA("gdi32.dll");           // kept: any process with a window has it anyway
    bool const ok = m && bind(m, g_gdi.create_dc, "CreateCompatibleDC") && bind(m, g_gdi.delete_dc, "DeleteDC") &&
                    bind(m, g_gdi.create_font, "CreateFontW") && bind(m, g_gdi.select, "SelectObject") &&
                    bind(m, g_gdi.delete_object, "DeleteObject") && bind(m, g_gdi.text_face, "GetTextFaceW") &&
                    bind(m, g_gdi.text_metrics, "GetTextMetricsW") && bind(m, g_gdi.font_data, "GetFontData") &&
                    bind(m, g_gdi.glyph_indices, "GetGlyphIndicesW") && bind(m, g_gdi.glyph_outline, "GetGlyphOutlineW");
    if (!ok && m) FreeLibrary(m);
    InterlockedExchange(&g_gdi_state, ok ? 2 : 0);
    return ok ? &g_gdi : nullptr;
}
bool font_gdi_bound() { return InterlockedCompareExchange(&g_gdi_state, 0, 0) == 2; }

#ifdef NUI_FAULT_FONT_EAGER                     // self-test: gdi32 bound at load, fonts used or not
FontGdi* const g_eager = font_gdi();
#endif

// ---- characters ------------------------------------------------------------------------------------------

std::uint32_t utf8_next(char const*& p, char const* end) {
    constexpr std::uint32_t kBad = 0xFFFD;
    std::uint32_t const b = std::uint8_t(*p++);
    if (b < 0x80) return b;
    if (b < 0xC2 || b > 0xF4) return kBad;                 // a stray continuation byte, or never valid
    int const more = b < 0xE0 ? 1 : b < 0xF0 ? 2 : 3;
    std::uint32_t c = b & (0x3Fu >> more);
    for (int i = 0; i < more; ++i) {
        if (p == end) return kBad;
        std::uint32_t const t = std::uint8_t(*p);
        std::uint32_t lo = 0x80, hi = 0xBF;
#ifndef NUI_FAULT_FONT_UTF8_LAX                 // self-test: overlong forms and surrogates accepted
        if (i == 0) {
            if (b == 0xE0) lo = 0xA0;                      // overlong
            if (b == 0xED) hi = 0x9F;                      // surrogates
            if (b == 0xF0) lo = 0x90;                      // overlong
            if (b == 0xF4) hi = 0x8F;                      // above U+10FFFF
        }
#endif
        if (t < lo || t > hi) return kBad;                 // that byte starts the next character
        c = c << 6 | (t & 0x3F);
        ++p;
    }
    return c;
}

std::uint32_t font_char(int slot) {
    if (slot < 0 || slot >= kFontInked) return ' ';
    if (slot < kAscii) return 0x21 + std::uint32_t(slot);
    if (slot < kAscii + kLatin1) return 0xA1 + std::uint32_t(slot - kAscii);
    return kPunctuation[slot - kAscii - kLatin1];
}

int font_slot(std::uint32_t c) {
    if (c == ' ' || c == 0xA0) return kFontSpace;
    if (c >= 0x21 && c <= 0x7E) return int(c) - 0x21;
    if (c >= 0xA1 && c <= 0xFF) return kAscii + int(c) - 0xA1;
    if (c >= 0x2013 && c <= 0x2122)
        for (int i = 0; i < kFontInked - kAscii - kLatin1; ++i)
            if (kPunctuation[i] == c) return kAscii + kLatin1 + i;
    return kQuery;
}

int font_width(FontPage const& page, char const* text, std::size_t n) {
    int w = 0;
    for (char const *p = text, *end = text + n; p < end;) w += page.glyph[font_slot(utf8_next(p, end))].adv;
    return w;
}

// ---- layout ----------------------------------------------------------------------------------------------

bool font_pack(FontGlyph* g, int n, int& w, int& h) {
    static int const sizes[][2] = {{256, 128}, {256, 256}, {512, 256}, {512, 512}, {1024, 512}, {kFontMaxPage, kFontMaxPage}};
#ifdef NUI_FAULT_FONT_NO_GUTTER                 // self-test: glyphs side by side
    int const pad = 0;
#else
    int const pad = kFontGutter;
#endif
    for (auto const& s : sizes) {
#ifdef NUI_FAULT_FONT_BIG_PAGE                  // self-test: not the first size that fits
        if (s[0] < 512) continue;
#endif
        int x = 0, y = 0, shelf = 0, i = 0;
        for (; i < n; ++i) {
            if (!g[i].w || !g[i].h) continue;
            int const cw = g[i].w + 2 * pad, ch = g[i].h + 2 * pad;
            if (x + cw > s[0]) {
                y += shelf;
                x = shelf = 0;
            }
            if (cw > s[0] || y + ch > s[1]) break;
            g[i].u = std::uint16_t(x + pad);
            g[i].v = std::uint16_t(y + pad);
            x += cw;
            shelf = (std::max)(shelf, ch);
        }
        if (i == n) {
            w = s[0];
            h = s[1];
            return true;
        }
    }
    return false;
}

std::uint64_t font_hash(std::wstring const& family, unsigned char const* head, std::size_t n) {
    std::uint64_t h = nc_fnv1a64(nullptr, 0);
#ifndef NUI_FAULT_FONT_KEY_NO_NAME
    for (std::size_t i = 0; i <= family.size(); ++i) {     // with an end mark: name and table cannot run together
        std::uint16_t const c = i < family.size() ? std::uint16_t(fold(family[i])) : std::uint16_t(0);
        h = nc_fnv1a64(&c, sizeof c, h);
    }
#else
    (void)family;
#endif
#ifdef NUI_FAULT_FONT_KEY_NO_HEAD
    n = 0;
#endif
    return nc_fnv1a64(head, n, h);
}

// ---- the two halves --------------------------------------------------------------------------------------

bool font_open(std::string const& name, int px, int weight, FontPage& out, std::string& err) {
    if (px < kFontMinPx || px > kFontMaxPx) {
        err = "font size out of range: " + std::to_string(px) + " px (" + std::to_string(kFontMinPx) + " to " +
              std::to_string(kFontMaxPx) + ")";
        return false;
    }
    if (weight != 400 && weight != 700) {
        err = "font weight must be 400 or 700";
        return false;
    }
    FontPage pg;
    pg.px = px;
    pg.weight = weight;
    FontGdi const* const gdi = font_gdi();
    if (!gdi) {
        err = "gdi32 is not available";
        return false;
    }
    OpenFont f(*gdi);
    Identity id;
    if (!open_named(f, name, px, weight, pg.name, id, pg.index, err)) return false;
    TEXTMETRICW tm {};
    if (!gdi->text_metrics(f.dc, &tm)) {
        err = "Windows gave no metrics for the font '" + name + "'";
        return false;
    }
    pg.family = to_utf8(id.family);
    pg.ascent = int(tm.tmAscent);
    pg.descent = int(tm.tmDescent);
    pg.height = pg.ascent + pg.descent;

    for (int i = 0; i < kFontGlyphs; ++i) {
        if (pg.index[i] == kFontNoGlyph) continue;
        GLYPHMETRICS m;
        DWORD const n = grey_metrics(f, pg.index[i], m);
        if (n == GDI_ERROR || m.gmBlackBoxX > unsigned(kFontMaxPage) || m.gmBlackBoxY > unsigned(kFontMaxPage) ||
            n < grey_stride(m.gmBlackBoxX) * m.gmBlackBoxY) {
            err = "Windows gave no glyphs for the font '" + name + "'";
            return false;
        }
        FontGlyph& g = pg.glyph[i];
        g.w = std::uint16_t(m.gmBlackBoxX);
        g.h = std::uint16_t(m.gmBlackBoxY);
        g.left = std::int16_t(m.gmptGlyphOrigin.x);
        g.top = std::int16_t(m.gmptGlyphOrigin.y);
        g.adv = m.gmCellIncX;
    }
    FontGlyph& space = pg.glyph[kFontSpace];
    space.w = space.h = 0;                                 // never drawn, whatever the font has there
    if (pg.index[kFontSpace] == kFontNoGlyph) space.adv = std::int16_t((px + 2) / 4);
    if (!font_pack(pg.glyph, kFontInked, pg.w, pg.h)) {
        err = "the glyphs of the font '" + name + "' are too large at " + std::to_string(px) + " px";
        return false;
    }
    for (int i = 0; i < kFontInked; ++i)
        if (pg.index[i] == kFontNoGlyph) pg.glyph[i] = pg.glyph[kQuery];
    pg.cap = pg.glyph['H' - 0x21].top;
    pg.key = font_key(px, weight, id.hash);
    out = std::move(pg);
    return true;
}

bool font_have(std::string const& name, std::string& err) {
    FontGdi const* const gdi = font_gdi();
    if (!gdi) {
        err = "gdi32 is not available";
        return false;
    }
    OpenFont f(*gdi);
    std::wstring asked;
    constexpr int kAnyPx = 16;                             // any size: an outline font has them all
#ifndef NUI_FAULT_FONT_HAVE_OWN_RULE
    Identity id;
    std::uint16_t index[kFontGlyphs];
    return open_named(f, name, kAnyPx, 400, asked, id, index, err);
#else
    return wide_name(name, asked, err) && f.open(asked, kAnyPx, 400) && same_name(gdi_face(f), asked);      // self-test: GDI's word, an alias included
#endif
}

// GDI's coverage (0 to 64) to a texel's alpha. This table is the whole weight of the text: a curve that makes light
// text on a dark window bolder or thinner goes here and nowhere else. Now it is a straight line. A change of it
// changes the pages' pixels: bump kFmtFont (cache.hpp).
static std::uint8_t const kCoverage[65] = {
    0, 3, 7, 11, 15, 19, 23, 27, 31, 35, 39, 43, 47, 51, 55, 59, 63,
    67, 71, 75, 79, 83, 87, 91, 95, 99, 103, 107, 111, 115, 119, 123, 127, 131,
    135, 139, 143, 147, 151, 155, 159, 163, 167, 171, 175, 179, 183, 187, 191, 195, 199,
    203, 207, 211, 215, 219, 223, 227, 231, 235, 239, 243, 247, 251, 255};

bool font_raster(FontPage const& page, std::vector<std::uint32_t>& px, std::string& err) {
    FontGdi const* const gdi = font_gdi();
    if (!gdi || page.w <= 0 || page.h <= 0) {
        err = gdi ? "no font page" : "gdi32 is not available";
        return false;
    }
    OpenFont f(*gdi);
    if (!f.open(page.name, page.px, page.weight)) {
        err = "Windows could not make the font '" + page.family + "'";
        return false;
    }
#ifndef NUI_FAULT_FONT_NO_RECHECK               // self-test: another font's pixels under this page's key
    Identity id;
    if (!identify(f, page.name, id) || id.hash != page.key.hash) {
        err = "the font '" + page.family + "' was changed or removed";
        return false;
    }
#endif
    // clear texels are white too: a filtered edge then fades out instead of darkening
    std::vector<std::uint32_t> out(std::size_t(page.w) * std::size_t(page.h), 0x00FFFFFFu);
    std::vector<unsigned char> grey;
    for (int i = 0; i < kFontInked; ++i) {
        FontGlyph const& g = page.glyph[i];
        if (page.index[i] == kFontNoGlyph || !g.w || !g.h) continue;
        std::size_t const stride = grey_stride(g.w);
        GLYPHMETRICS m;
        DWORD const n = grey_metrics(f, page.index[i], m);
#ifdef NUI_FAULT_FONT_TRUST_BOX                 // self-test: a glyph that changed its box is copied all the same
        bool const same_box = true;
#else
        bool const same_box = m.gmBlackBoxX == g.w && m.gmBlackBoxY == g.h;
#endif
        if (n == GDI_ERROR || !same_box || n < stride * g.h) {
            err = "Windows gave another glyph than before for the font '" + page.family + "'";
            return false;
        }
        grey.assign(n, 0);
        if (gdi->glyph_outline(f.dc, page.index[i], kGrey, &m, n, grey.data(), &kIdentity) == GDI_ERROR) {
            err = "Windows gave no glyphs for the font '" + page.family + "'";
            return false;
        }
        for (int y = 0; y < g.h; ++y) {
            std::uint32_t* const d = &out[std::size_t(g.v + y) * std::size_t(page.w) + g.u];
            unsigned char const* const s = &grey[std::size_t(y) * stride];
#ifdef NUI_FAULT_FONT_ALPHA                     // self-test: full coverage (64) is not quite opaque
            for (int x = 0; x < g.w; ++x) d[x] |= (std::min)(255u, s[x] * 255u / 65u) << 24;
#else
            for (int x = 0; x < g.w; ++x) d[x] |= std::uint32_t(kCoverage[(std::min)(s[x], (unsigned char)64)]) << 24;
#endif
        }
    }
    px.swap(out);
    return true;
}

}  // namespace nui
