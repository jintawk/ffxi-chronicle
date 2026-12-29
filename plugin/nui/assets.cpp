// assets.cpp - see assets.hpp. DAT reading follows the client's own chunked DAT layout (the chunk
// walk, DXT1/DXT3 decodes and the fontshp glyph table are the same code paths, made stand-alone).
#include "assets.hpp"

#include "client.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>

namespace nui {
namespace {

// The moji advance widths in FFXiMain.dll: 96 bytes after a pattern in its .data. Searched a window at a time,
// each starting before the end of the last by what a match needs, so 64 KB are held and not the whole 2.9 MB.
// False when the file cannot be read; `found` whether the pattern is there.
bool dll_widths(std::string const& path, signed char* widths, bool& found) {
    static unsigned char const pat[] = {0x0B, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x07, 0x07, 0x0A, 0x08, 0x0D, 0x0B, 0x05};
    constexpr size_t kWin = 65536, kNeed = sizeof(pat) + 96;
#ifndef NUI_FAULT_DLL_NO_OVERLAP          // self-test: windows end to end, a match across two is missed
    constexpr size_t kStep = kWin - (kNeed - 1);
#else
    constexpr size_t kStep = kWin;
#endif
    found = false;
    FileAt const f(path);
    if (!f.open || f.size > (256u << 20)) return false;
    std::vector<unsigned char> win(kWin);
    size_t const size = size_t(f.size);
    for (size_t at = 0; at + kNeed <= size; at += kStep) {
        size_t const n = std::min(kWin, size - at);
        if (!f.read(at, win.data(), n)) return false;
        for (size_t i = 0; i + kNeed <= n; ++i)
            if (win[i] == pat[0] && std::memcmp(&win[i], pat, sizeof(pat)) == 0) {
                std::memcpy(widths, &win[i + 8], 96);
                found = true;
                return true;
            }
    }
    return true;
}

// The moji advance widths found in FFXiMain.dll, per install directory (review HOST-5): read once, so
// a window type switch or the render thread's atlas fallback never reads the 2.9 MB DLL again.
struct WidthCache {
    volatile LONG lock = 0;
    std::string dir;
    signed char widths[96] {};
    bool from_game = false, valid = false;
};
WidthCache g_widths;
volatile LONG g_dll_reads = 0;

void wc_lock() { while (InterlockedCompareExchange(&g_widths.lock, 1, 0) != 0) Sleep(0); }
void wc_unlock() { InterlockedExchange(&g_widths.lock, 0); }

bool read_bytes(std::string const& path, size_t off, void* dst, size_t n) {
    return file_read_at(path, off, dst, n);
}

// ROM path of a DAT file id from VTABLE.DAT / FTABLE.DAT
std::string dat_path(std::string const& ffxi, unsigned fid) {
    unsigned char rom = 0;
    unsigned short e = 0;
    if (!read_bytes(ffxi + "VTABLE.DAT", fid, &rom, 1) || rom == 0) return {};
    if (!read_bytes(ffxi + "FTABLE.DAT", fid * 2, &e, 2)) return {};
    char p[64];
    if (rom == 1) std::snprintf(p, sizeof(p), "ROM\\%u\\%u.DAT", e >> 7, e & 0x7F);
    else std::snprintf(p, sizeof(p), "ROM%u\\%u\\%u.DAT", rom, e >> 7, e & 0x7F);
    return ffxi + p;
}

// a DAT path without the install folder in front of it, for a chat line that has to stay short
std::string short_path(std::string const& ffxi, std::string const& path) {
    return path.compare(0, ffxi.size(), ffxi) == 0 ? path.substr(ffxi.size()) : path;
}

uint32_t rgb565(unsigned c) {
    unsigned const r = ((c >> 11) & 0x1F) * 255 / 31;
    unsigned const g = ((c >> 5) & 0x3F) * 255 / 63;
    unsigned const b = (c & 0x1F) * 255 / 31;
    return (r << 16) | (g << 8) | b;
}

// The four colours of a DXT3 or DXT5 block from its two, kept while the next block has the same two (flat art:
// most of a font sheet, most of an enlarged texture).
struct Pal4 {
    uint32_t c[4] {};
    unsigned key = 0;
    bool set = false;
    void of(unsigned char const* b) {
        unsigned const k = b[0] | (b[1] << 8) | (b[2] << 16) | (unsigned(b[3]) << 24);
#ifndef NUI_FAULT_HD_PALETTE_KEPT         // self-test: the first block's colours for the whole strip
        if (set && k == key) return;
#else
        if (set) return;
#endif
        key = k;
        set = true;
        c[0] = rgb565(k & 0xFFFF);
        c[1] = rgb565(k >> 16);
        for (int i = 0; i < 2; ++i) {
            uint32_t const p0 = c[i], p1 = c[1 - i];
            uint32_t m = 0;
            for (int s = 0; s < 24; s += 8)
                m |= static_cast<uint32_t>((2 * ((p0 >> s) & 0xFF) + ((p1 >> s) & 0xFF) + 1) / 3) << s;
            c[2 + i] = m;
        }
    }
};

// DXT3 -> ARGB into dst (stride in pixels). FFXI alpha nibble: >= 8 opaque, else nibble << 5.
void dxt3(unsigned char const* src, uint32_t* dst, int width, int rows, int stride) {
    static uint32_t const kAlpha3[16] = {0, 0x20000000u, 0x40000000u, 0x60000000u, 0x80000000u, 0xA0000000u, 0xC0000000u, 0xE0000000u,
                                         0xFF000000u, 0xFF000000u, 0xFF000000u, 0xFF000000u, 0xFF000000u, 0xFF000000u, 0xFF000000u,
                                         0xFF000000u};
    int const bw = width / 4;
    Pal4 pal;
    for (int by = 0; by < rows / 4; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            unsigned char const* b = src + (by * bw + bx) * 16;
            pal.of(b + 8);
            uint32_t const bits = b[12] | (b[13] << 8) | (b[14] << 16) | (uint32_t(b[15]) << 24);
            uint32_t* out = dst + size_t(by * 4) * size_t(stride) + bx * 4;
            for (int y = 0; y < 4; ++y, out += stride) {
                unsigned const nibs = b[y * 2] | (b[y * 2 + 1] << 8), idx = bits >> (8 * y);
                for (int x = 0; x < 4; ++x) out[x] = kAlpha3[(nibs >> (4 * x)) & 0xF] | pal.c[(idx >> (2 * x)) & 3];
            }
        }
}

void dxt1(unsigned char const* src, uint32_t* dst, int width, int rows, int stride) {
    int const bw = width / 4;
    for (int by = 0; by < rows / 4; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            unsigned char const* b = src + (by * bw + bx) * 8;
            unsigned const c0 = b[0] | (b[1] << 8), c1 = b[2] | (b[3] << 8);
            uint32_t pal[4] = {rgb565(c0) | 0xFF000000u, rgb565(c1) | 0xFF000000u, 0, 0};
            bool const four = c0 > c1;
            uint32_t m2 = 0, m3 = 0;
            for (int s = 0; s < 24; s += 8) {
                unsigned const a = (pal[0] >> s) & 0xFF, c = (pal[1] >> s) & 0xFF;
                m2 |= uint32_t(four ? (2 * a + c + 1) / 3 : (a + c) / 2) << s;
                m3 |= uint32_t(four ? (2 * c + a + 1) / 3 : 0) << s;
            }
            pal[2] = m2 | 0xFF000000u;
            pal[3] = four ? (m3 | 0xFF000000u) : 0u;
            uint32_t const bits = b[4] | (b[5] << 8) | (b[6] << 16) | (uint32_t(b[7]) << 24);
            for (int i = 0; i < 16; ++i)
                dst[(by * 4 + (i >> 2)) * stride + bx * 4 + (i & 3)] = pal[(bits >> (2 * i)) & 3];
        }
}

struct Chunk {
    size_t off, len;
    unsigned type;
};

// A DAT read a piece at a time: its chunks' headers through a small buffer, then only the textures and sheets
// wanted. The menu DAT is 4.3 MB of which about 170 KB are drawn from (an HD texture pack's is several times that).
struct Dat {
    static constexpr size_t kHead = 0x21 + 52;     // chunk header, name and texture header
    static constexpr size_t kMax = 256u << 20;     // larger is no DAT of the client's
    FileAt f;
    size_t size;
    size_t& read_bytes;
    unsigned char buf[8192];
    size_t at = 0, have = 0;                       // the file's bytes in buf
    explicit Dat(std::string const& path, size_t& count)
        : f(path), size(f.open && f.size <= kMax ? size_t(f.size) : 0), read_bytes(count) {}
    bool ok() const { return f.open && f.size <= kMax; }
    bool read(size_t off, void* dst, size_t n) {
        read_bytes += n;
        return f.read(off, dst, n);
    }
    // n (up to kHead) bytes at off, or fewer at the file's end (got); null when the file cannot be read
    unsigned char const* peek(size_t off, size_t n, size_t& got) {
        got = off < size ? std::min(n, size - off) : 0;
        if (off < at || off + got > at + have) {
            // after a large chunk only its neighbour's header, in a run of small ones a buffer of them
            size_t const take = std::min(off - at > sizeof(buf) ? n : sizeof(buf), size - off);
            have = 0;
            if (!read(off, buf, take)) return nullptr;
            at = off;
            have = take;
        }
        return buf + (off - at);
    }
};

// One chunk's header, and the bytes after it that hold its name and a texture's size and format
struct Head {
    Chunk c {};
    unsigned char b[Dat::kHead] {};
    size_t got = 0;
    bool name_is(size_t at, char const* name16) const { return at + 16 <= got && std::memcmp(b + at, name16, 16) == 0; }
};

// The chunk at off. False at the end of the DAT; `bad` when it could not be read.
bool head_at(Dat& d, size_t off, Head& h, bool& bad) {
    if (off + 16 > d.size) return false;
    unsigned char const* const p = d.peek(off, sizeof(h.b), h.got);
    if (!p) { bad = true; return false; }
    std::memcpy(h.b, p, h.got);
    uint32_t info;
    std::memcpy(&info, h.b + 4, 4);
    size_t const len = ((info >> 7) & 0x7FFFF) * 16;
    if (len < 16 || off + len > d.size) return false;
    h.c = {off, len, info & 0x7F};
    return true;
}

// DXT5 -> ARGB into dst (stride in pixels): DXT3's colour block behind an interpolated alpha block.
// DXT4 is the same bits with the colour premultiplied by that alpha, and DXT2 is DXT3's; both are
// decoded as their straight-alpha twin, which is what they are apart from the premultiply.
void dxt5(unsigned char const* src, uint32_t* dst, int width, int rows, int stride) {
    int const bw = width / 4;
    Pal4 pal;
    for (int by = 0; by < rows / 4; ++by)
        for (int bx = 0; bx < bw; ++bx) {
            unsigned char const* b = src + (by * bw + bx) * 16;
            unsigned a[8] = {b[0], b[1], 0, 0, 0, 0, 0, 0};
            if (a[0] > a[1])
                for (int k = 1; k <= 6; ++k) a[1 + k] = ((7 - k) * a[0] + k * a[1] + 3) / 7;
            else {
                for (int k = 1; k <= 4; ++k) a[1 + k] = ((5 - k) * a[0] + k * a[1] + 2) / 5;
                a[6] = 0;
                a[7] = 255;
            }
            uint64_t abits = 0;
            for (int i = 0; i < 6; ++i) abits |= uint64_t(b[2 + i]) << (8 * i);
            pal.of(b + 8);
            uint32_t const bits = b[12] | (b[13] << 8) | (b[14] << 16) | (uint32_t(b[15]) << 24);
            for (int i = 0; i < 16; ++i)
                dst[(by * 4 + (i >> 2)) * stride + bx * 4 + (i & 3)] =
                    (a[(abits >> (3 * i)) & 7] << 24) | pal.c[(bits >> (2 * i)) & 3];
        }
}

// The client's alpha convention, the one DXT3 above uses too: 0x80 is opaque, so a byte doubles and
// clamps.
uint32_t alpha8(unsigned a) { return (a >= 0x80 ? 255u : a * 2) << 24; }

// An uncompressed image's top `rows` rows -> ARGB. Those rows are stored bottom to top, so row y
// here is stored row h - 1 - y; 4 and 8 bit are palette indices (the palette is 4 bytes a colour,
// B G R A), 16 bit is A1R5G5B5, 24 bit is B G R and 32 bit is B G R A.
void raw_rows(unsigned char const* px, unsigned char const* pal, unsigned bits, int w, int h, int rows,
              uint32_t* dst, int stride) {
    for (int y = 0; y < rows; ++y) {
        int const sy = h - 1 - y;
        uint32_t* out = dst + size_t(y) * stride;
        for (int x = 0; x < w; ++x) {
            size_t const p = size_t(sy) * size_t(w) + size_t(x);
            unsigned idx = 0;
            if (bits <= 8) {
                // the client reads a 4 bit row's even pixel from the high nibble, the odd one from
                // the low nibble of the same byte (Render_CreateTextureFromDat case 4)
                idx = bits == 4 ? ((px[p / 2] >> ((p & 1) ? 0 : 4)) & 0xF) : px[p];
                unsigned char const* e = pal + size_t(idx) * 4;
                out[x] = alpha8(e[3]) | (uint32_t(e[2]) << 16) | (uint32_t(e[1]) << 8) | e[0];
            } else if (bits == 16) {
                unsigned const v = px[p * 2] | (px[p * 2 + 1] << 8);
                uint32_t const r = ((v >> 10) & 0x1F) * 255 / 31, g = ((v >> 5) & 0x1F) * 255 / 31,
                               b = (v & 0x1F) * 255 / 31;
                out[x] = ((v & 0x8000) ? 0xFF000000u : 0u) | (r << 16) | (g << 8) | b;
            } else if (bits == 24) {
                unsigned char const* e = px + p * 3;
                out[x] = 0xFF000000u | (uint32_t(e[2]) << 16) | (uint32_t(e[1]) << 8) | e[0];
            } else {
                unsigned char const* e = px + p * 4;
                out[x] = alpha8(e[3]) | (uint32_t(e[2]) << 16) | (uint32_t(e[1]) << 8) | e[0];
            }
        }
    }
}

std::string hex32(uint32_t v) {
    char b[11];
    std::snprintf(b, sizeof(b), "%08lx", static_cast<unsigned long>(v));
    return b;
}

// The texture formats the game's own loader takes (Render_CreateTextureFromDat, FFXiMain
// 0x10039e50): a DXT fourcc, or an uncompressed image whose depth is the header's `bits` field.
// Before 1.2.10 only DXT1 and DXT3 were read, the two the author's own install happens to use for
// these pieces, so an install that stores the window art or the gauge any other way loaded none of
// it and the addon refused to draw at all (ffxi-chronicle issue 10).
struct TexInfo {
    int w = 0, h = 0;
    unsigned bits = 0;             // uncompressed depth; 0 = a DXT fourcc
    uint32_t fourcc = 0;
    size_t pal = 0, px = 0;        // palette and first pixel byte
};

// The texture header of a 0x20 chunk sits at chunk + 0x21: width at +4, height at +8, the
// uncompressed depth at +14, the fourcc at +40, then the palette (4 and 8 bit) or the pixels.
bool tex_info(Head const& head, size_t dat_size, int rows, TexInfo& t, std::string& why) {
    size_t const h = head.c.off + 0x21;
    if (h + 52 > dat_size || head.got < Dat::kHead) { why = "header past the end of the DAT"; return false; }
    unsigned char const* const b = head.b + 0x21;
    int32_t w = 0, hh = 0;
    uint16_t bits = 0;
    uint32_t fmt = 0;
    std::memcpy(&w, b + 4, 4);
    std::memcpy(&hh, b + 8, 4);
    std::memcpy(&bits, b + 14, 2);
    std::memcpy(&fmt, b + 40, 4);
    t.w = w;
    t.h = hh;
    // A size from the file bounds every count below: without this a header claiming 0x2000000 rows
    // makes `need` wrap to 0 in 32 bits, the byte check passes and the decode reads off the end.
    // 4096 is the client's own largest texture (the atlas is 1024 x 512). Every HD piece but the moji
    // fits in that even at 8x (the fonts are 256 wide, so 2048). 8192 admits a moji (1024 wide in the
    // game) up to 8x wide. The stock moji is 1024 x 2048: a full one at 2x fits in one DAT chunk (8 MiB
    // at most) only at 4 bits a texel (DXT1, or 4-bit paletted), and at 4x or more it fits in none. The
    // cap is a bound on the arithmetic below, not a promise that a real pack's moji loads.
    if (w <= 0 || hh <= 0 || w > 8192 || hh > 8192) {
        why = "size " + std::to_string(w) + "x" + std::to_string(hh);
        return false;
    }
    size_t need = 0;
#ifdef NUI_FAULT_DXT_ONLY                 // self-test: the two formats of before 1.2.10 (issue 10)
    if (fmt != 0x44585431 && fmt != 0x44585433) { why = "format " + hex32(fmt); return false; }
#endif
    if (fmt >= 0x44585431 && fmt <= 0x44585435) {                 // DXT1 .. DXT5
        t.fourcc = fmt;
        t.px = h + 44 + 8;
        need = size_t(w / 4) * size_t(rows / 4) * (fmt == 0x44585431 ? 8 : 16);   // only the rows read
    } else if (bits == 4 || bits == 8 || bits == 16 || bits == 24 || bits == 32) {
        t.bits = bits;
        t.pal = h + 44;
        t.px = t.pal + (bits == 4 ? 64 : bits == 8 ? 1024 : 0);
        need = (size_t(w) * size_t(hh) * bits) / 8;               // all of it: the rows run bottom to top
    } else {
        why = "format " + hex32(fmt) + " depth " + std::to_string(bits);
        return false;
    }
    if (t.px + need > dat_size) { why = "pixels past the end of the DAT"; return false; }
    return true;
}

// How many times larger than the game's own texture this one is: 1, or 2, 4 or 8 for an HD texture
// pack (2026-11-24: a pack's window art arrived as 'newtex 512x512 not 128x128', its gauge as
// 128x128, and the addon drew a plain frame and a flat bar in their place). 0: neither. At s > 1, a
// piece the game stores exactly `rows` tall (`exact`: every piece but the moji, which is 2048 rows of
// which 32 are read) must be exactly s times that too: a texture scaled more one way than the other
// would be read in part, the top of its art stretched over the whole piece, so it is refused instead.
// At the game's width a taller texture is read as before 1.3.1, its top `rows` rows.
int tex_scale(TexInfo const& t, int want_w, int rows, bool exact) {
#ifdef NUI_FAULT_HD_NO_SCALE              // self-test: the game's own size only (before 1.3.1)
    (void)exact;
    return t.w == want_w && t.h >= rows ? 1 : 0;
#endif
    for (int s = 1; s <= 8; s *= 2)
#ifdef NUI_FAULT_HD_EXACT_1X              // self-test: the exact height at the game's size too
        if (t.w == want_w * s && (exact ? t.h == rows * s : t.h >= rows * s)) return s;
#else
        if (t.w == want_w * s && (exact && s > 1 ? t.h == rows * s : t.h >= rows * s)) return s;
#endif
    return 0;
}

// An image s times the size wanted, boxed down to it: each texel the average of its s x s block, the
// colour weighted by alpha so a clear texel's colour does not darken an opaque edge next to it. A block
// with no opaque texel at all keeps its plain average colour: the stock decode keeps a clear texel's
// colour too, and linear filtering samples it at an edge (test/hd_linux: an enlarged texture boxes down
// to the stock texels exactly). Most blocks have one alpha throughout (all clear, all opaque): their
// weighted sums are the plain ones times that alpha, and those are added two channels at a time (64 x 255
// fits in 16 bits). The sums fit in 32 bits: 64 x 255 x 255.
void box_down(uint32_t const* src, int sw, int s, uint32_t* dst, int w, int rows, int stride) {
    unsigned const n = unsigned(s) * unsigned(s);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < w; ++x) {
            uint32_t const* const block = src + size_t(y * s) * size_t(sw) + size_t(x) * size_t(s);
            uint32_t rb = 0, ag = 0, any = 0, all = 0xFFFFFFFFu;
            for (int j = 0; j < s; ++j) {
                uint32_t const* row = block + size_t(j) * size_t(sw);
                for (int i = 0; i < s; ++i) {
                    uint32_t const p = row[i];
                    rb += p & 0xFF00FFu;
                    ag += (p >> 8) & 0xFF00FFu;
                    any |= p;
                    all &= p;
                }
            }
            uint32_t const pr = rb >> 16, pg = ag & 0xFFFF, pb = rb & 0xFFFF, sa = ag >> 16;
            uint32_t const a = (sa + n / 2) / n;
            uint32_t r, g, b;
            if (sa) {
                uint32_t sr = 0, sg = 0, sb = 0;
#ifdef NUI_FAULT_HD_MIXED_ALPHA           // self-test: every block taken for one of a single alpha
                any = all;
#endif
                if ((any ^ all) >> 24)
                    for (int j = 0; j < s; ++j) {
                        uint32_t const* row = block + size_t(j) * size_t(sw);
                        for (int i = 0; i < s; ++i) {
                            uint32_t const p = row[i], pa = p >> 24;
                            sr += ((p >> 16) & 0xFF) * pa;
                            sg += ((p >> 8) & 0xFF) * pa;
                            sb += (p & 0xFF) * pa;
                        }
                    }
                else
                    sr = pr * (all >> 24), sg = pg * (all >> 24), sb = pb * (all >> 24);
                r = (sr + sa / 2) / sa;
                g = (sg + sa / 2) / sa;
                b = (sb + sa / 2) / sa;
            } else {
                r = (pr + n / 2) / n;
                g = (pg + n / 2) / n;
                b = (pb + n / 2) / n;
            }
            dst[size_t(y) * size_t(stride) + size_t(x)] = (a << 24) | (r << 16) | (g << 8) | b;
        }
}

// Rows [y0, y0 + n) of t read from the DAT and decoded into dst (stride in pixels); y0 and n are multiples of
// 4, a DXT block row. `raw` holds the rows as stored. False when they cannot be read.
bool decode_rows(Dat& d, TexInfo const& t, unsigned char const* pal, int y0, int n, std::vector<unsigned char>& raw,
                 uint32_t* dst, int stride) {
    size_t first, bytes;
    if (t.fourcc) {
        size_t const row = size_t(t.w / 4) * (t.fourcc == 0x44585431 ? 8 : 16);
        first = size_t(y0 / 4) * row;
        bytes = size_t(n / 4) * row;
    } else {                            // stored bottom to top
        size_t const row = size_t(t.w) * t.bits / 8;
#ifndef NUI_FAULT_HD_STRIP_ORDER          // self-test: an uncompressed image's strips taken from its other end
        first = size_t(t.h - y0 - n) * row;
#else
        first = size_t(y0) * row;
#endif
        bytes = size_t(n) * row;
    }
    raw.resize(bytes);
    if (!d.read(t.px + first, raw.data(), bytes)) return false;
    switch (t.fourcc) {
        case 0x44585431: dxt1(raw.data(), dst, t.w, n, stride); break;
        case 0x44585432:                // premultiplied DXT3
        case 0x44585433: dxt3(raw.data(), dst, t.w, n, stride); break;
        case 0x44585434:                // premultiplied DXT5
        case 0x44585435: dxt5(raw.data(), dst, t.w, n, stride); break;
        default: raw_rows(raw.data(), pal, t.bits, t.w, n, n, dst, stride); break;
    }
    return true;
}

constexpr int kStripTexels = 32768;     // decoded at once: 128 KB, whatever the texture's size (8x: 2048 x 2048)

// a 0x20 texture chunk -> its top `rows` rows decoded into the atlas at (ax, ay); `why` takes the
// reason it could not be (assets missing: it names the piece that stopped the load), `scale` how many
// times the game's size it was stored at (an HD texture pack: boxed down to the game's size here, so
// every texel coordinate below and in ui.cpp stays the game's own)
bool blit_texture(Dat& d, Head const& c, int want_w, int rows, Assets& out, int ax, int ay, std::string* why = nullptr,
                  int* scale = nullptr, bool exact = true) {
    std::vector<uint32_t>& atlas = out.atlas;
    std::string reason;
    TexInfo t;
    if (!tex_info(c, d.size, rows, t, reason)) {
        if (why) *why = reason;
        return false;
    }
    int const s = tex_scale(t, want_w, rows, exact);
    if (s == 0) {
        if (why)
            *why = std::to_string(t.w) + "x" + std::to_string(t.h) + " not " + std::to_string(want_w) + "x" +
                   std::to_string(rows);
        return false;
    }
    // tex_info bounded the bytes for `rows` rows; an HD texture is read for rows * s of them
    if (s > 1 && !tex_info(c, d.size, rows * s, t, reason)) {
        if (why) *why = reason;
        return false;
    }
    if (scale) *scale = s;
    if (atlas.empty()) return true;     // metrics only (the atlas is in the shared cache): checked, not decoded
    uint32_t* dst = &atlas[size_t(ay) * kAtlasW + ax];
    unsigned char pal[1024];
    std::vector<unsigned char> raw;
    std::vector<uint32_t> big;           // a strip of an HD texture; at the game's size the atlas itself
    int const unit = std::max(4, s);     // whole DXT block rows, and whole rows of the atlas
#ifndef NUI_FAULT_HD_WHOLE_IMAGE          // self-test: the whole image decoded, then boxed down
    int const step = std::max(kStripTexels / t.w / unit, 1) * unit;
#else
    int const step = std::max(unit, rows * s);
#endif
    bool ok = t.fourcc || t.bits > 8 || d.read(t.pal, pal, t.px - t.pal);
    for (int y = 0; ok && y < rows * s; y += step) {
        int const n = std::min(step, rows * s - y);
        uint32_t* const to = dst + size_t(y / s) * kAtlasW;
        if (s > 1) big.resize(size_t(t.w) * size_t(n));
        ok = decode_rows(d, t, pal, y, n, raw, s > 1 ? big.data() : to, s > 1 ? t.w : kAtlasW);
        if (ok && s > 1) box_down(big.data(), t.w, s, to, want_w, n / s, kAtlasW);
        out.temp_bytes = std::max(out.temp_bytes, raw.capacity() + big.capacity() * 4);
    }
    if (!ok && why) *why = "pixels cannot be read";
    return ok;
}

// The texel rectangles of one piece of a sprite sheet whose texture an HD pack stored s times larger.
// A pack that scaled the sheet with its art has them in its texels, and they are put back in the
// game's, which is what the atlas holds; one that left the sheet alone is left alone. A piece at the
// game's own size is never touched, so a pack may enlarge some pieces and not others (a real one
// enlarged only newtex, 4x, and left the sheet alone).
//
// Decided per piece, and only on an axis where the game's own recipe keeps the piece's rectangles
// inside its texture (du, dv): elsewhere the stock recipe already runs past it (win00's rules tile,
// an 80 x 5 rectangle on the 32 x 32 hfr1, a 5 x 80 one on vfr1), so "past the texture" there says
// nothing about scaling. On a deciding axis the piece's largest stock extent E lies in (size / 2,
// size]: left alone the rectangles end at E <= size, scaled by s >= 2 they end at s E > size. So "a
// rectangle runs past the game's size on a deciding axis" is exactly "the pack scaled this piece's
// rectangles", and the verdict is applied to both of its axes. The deciding axes and stock extents
// (test_build's hd case asserts them for all eight window types and the menu DAT):
//   win00 newtex   u and v   128 of 128 (sprite 0, the body, is the whole tile)
//   win00 corner   u and v    31 of 32
//   win00 hfr1     v only     31 of 32 (u runs to 80: the top and bottom rules tile across)
//   win00 vfr1     u only     31 of 32 (v runs to 80: the side rules tile down)
//   fontshp font   u and v   253 and 254 of 256 (its 'menu    ustatsHD' quads are not read by nui)
// The gauge and the window title font have no sheet here: ui.cpp and kWCells draw them from fixed
// rectangles in the game's texels, which the boxed-down atlas keeps.
//
// What the rule cannot classify, and what it does then: (a) a sheet scaled by another factor than its
// texture (texture 4x, rectangles 2x) is called scaled and divided by the texture's s; (b) a whole
// sheet scaled while only some textures were enlarged leaves the pieces at 1x with scaled rectangles;
// (c) a sheet scaled by a fraction. Each draws wrong texels from the atlas, never more: the rectangles
// only become texture coordinates for the GPU (ui.cpp), nothing indexes CPU memory with them. Two of
// them show and are named in the log without guessing: a piece at 1x whose rectangles run past its
// texture on a deciding axis is (b), and a piece called scaled whose rectangles are not all multiples
// of s is (a) or (c). Neither can fire on the stock recipe (no deciding axis runs past, and nothing is
// called scaled at 1x) or on a pack that scaled its sheet by s (every value is a multiple of s). A
// fraction that leaves every rectangle inside its texture, or (a) on newtex, whose rectangles start at
// 0 and span the tile, cannot be told apart and is drawn as the rule reads it.
// Returns nullptr, or that note for the log.
template <class Match>
char const* unscale_sheet(std::vector<std::vector<SpriteQuad>>& sheet, int s, int w, int h, bool du, bool dv, Match match) {
    bool past = false;
    for (auto const& sp : sheet)
        for (SpriteQuad const& q : sp)
            if (match(q) && ((du && q.u + q.w > w) || (dv && q.vv + q.h > h))) past = true;
    if (s <= 1) return past ? "scaled, its texture is not" : nullptr;
#ifdef NUI_FAULT_HD_BOTH_AXES             // self-test: every axis decides (as first written)
    past = false;
    for (auto const& sp : sheet)
        for (SpriteQuad const& q : sp)
            if (match(q) && (q.u + q.w > w || q.vv + q.h > h)) past = true;
#endif
    if (!past) return nullptr;
    bool whole = true;
    for (auto& sp : sheet)
        for (SpriteQuad& q : sp)
            if (match(q)) {
                if (q.u % s || q.vv % s || q.w % s || q.h % s) whole = false;
                q.u = uint16_t(q.u / s);
                q.vv = uint16_t(q.vv / s);
                q.w = uint16_t(q.w / s);
                q.h = uint16_t(q.h / s);
            }
    return whole ? nullptr : "not at its texture's scale";
}

// the 8 byte name after a DAT name's 8 byte section, without its trailing spaces
std::string trimmed(char const* name8) {
    std::string n(name8, 8);
    while (!n.empty() && n.back() == ' ') n.pop_back();
    return n;
}

// a sprite's texture name is `name16` (16 bytes), ignoring case (window type 1 spells them "MENU    ")
bool tex_named(SpriteQuad const& q, char const* name16) {
    for (int i = 0; i < 16; ++i)
        if (std::tolower(static_cast<unsigned char>(q.tex[i])) != name16[i]) return false;
    return true;
}

// 0x31 sprite sheet payload -> sprites
std::vector<std::vector<SpriteQuad>> parse_sheet(Dat& d, Chunk const& c) {
    std::vector<std::vector<SpriteQuad>> out;
    std::vector<unsigned char> buf(c.len);
    if (!d.read(c.off, buf.data(), buf.size())) return out;
    size_t p = 16 + 16;
    size_t const end = c.len;
    if (p >= end) return out;
    unsigned const ntex = buf[p];
    p += 1 + 16 * ntex;
    if (p + 2 > end) return out;
    unsigned const n = buf[p] | (buf[p + 1] << 8);
    p += 2;
    for (unsigned i = 0; i < n && p < end; ++i) {
        unsigned const nq = buf[p++];
        std::vector<SpriteQuad> s;
        for (unsigned k = 0; k < nq && p + 61 <= end; ++k, p += 61) {
            SpriteQuad q {};
            std::memcpy(q.v, &buf[p], 16);
            std::memcpy(&q.w, &buf[p + 16], 2);
            std::memcpy(&q.h, &buf[p + 18], 2);
            std::memcpy(&q.u, &buf[p + 20], 2);
            std::memcpy(&q.vv, &buf[p + 22], 2);
            std::memcpy(q.col, &buf[p + 25], 16);
            std::memcpy(q.mode, &buf[p + 41], 4);
            std::memcpy(q.tex, &buf[p + 45], 16);
            s.push_back(q);
        }
        out.push_back(s);
    }
    return out;
}

signed char const kFallbackWidths[96] = {
    7, 7, 7, 10, 8, 13, 11, 5, 8, 8, 9, 9, 5, 8, 5, 7, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 5, 5,
    9, 9, 9, 9, 11, 11, 11, 10, 10, 10, 9, 11, 10, 6, 9, 11, 10, 12, 10, 11, 10, 12, 11, 10,
    10, 10, 11, 14, 11, 11, 11, 8, 8, 8, 9, 9, 7, 9, 9, 9, 9, 9, 7, 9, 9, 5, 6, 9, 5, 12, 9,
    10, 9, 9, 6, 8, 7, 9, 9, 11, 9, 9, 8, 7, 6, 7, 12, 7};

}  // namespace

// The window title font: 'menu    menu2fon' (256 x 256 DXT3, menu DAT), the slab serif of the game's window titles.
// The client has no glyph map for it in FFXiMain or a sheet (its fixed windows use pre-composed titles, 'menu
// windowps' / 'comwin'), so the cells are this font's own rows: capitals at v 161, 'YZ' and the lower case at
// v 173-175, the italic digits at v 101; cut at the columns where neighbouring outlines meet. top = the cell's top
// row against the window's top edge (lower case -1: their x-height on the top rule's five rows, as the log
// window's "Window2"; ascenders and capitals -3; descenders hang to +8); adv = the last bright column + 1, except
// 'W' 'd' 'w', set to where the game puts the next glyph: fitted on the log window's "Window2" and "Window1:Say"
// (4K shots of 2026-10-23, window types 2, 4 and 6 agree to the pixel). Anything else falls back to the 1:1
// punctuation of 'font    fontshp' (from 'font    font').
struct WCell { char c; unsigned char u, v, w, h; signed char top, adv; };
WCell const kWCells[] = {
    {'0', 148, 101, 7, 10, -3, 6}, {'1', 157, 101, 7, 10, -3, 5}, {'2', 164, 101, 8, 10, -3, 7},
    {'3', 173, 101, 8, 10, -3, 6}, {'4', 182, 101, 8, 10, -3, 6}, {'5', 191, 101, 7, 10, -3, 6},
    {'6', 200, 101, 7, 10, -3, 5}, {'7', 208, 101, 8, 10, -3, 7}, {'8', 216, 101, 8, 10, -3, 6},
    {'9', 225, 101, 8, 10, -3, 6},
    {'A', 2, 161, 10, 9, -3, 9}, {'B', 12, 161, 10, 9, -3, 9}, {'C', 23, 161, 10, 9, -3, 8},
    {'D', 33, 161, 11, 9, -3, 9}, {'E', 44, 161, 10, 9, -3, 9}, {'F', 54, 161, 10, 9, -3, 9},
    {'G', 65, 161, 10, 9, -3, 9}, {'H', 75, 161, 11, 9, -3, 10}, {'I', 86, 161, 7, 9, -3, 6},
    {'J', 93, 161, 10, 9, -3, 9}, {'K', 103, 161, 11, 9, -3, 10}, {'L', 114, 161, 9, 9, -3, 7},
    {'M', 123, 161, 13, 9, -3, 11}, {'N', 136, 161, 11, 9, -3, 9}, {'O', 147, 161, 10, 9, -3, 9},
    {'P', 157, 161, 10, 9, -3, 9}, {'Q', 168, 161, 10, 9, -3, 9}, {'R', 178, 161, 11, 9, -3, 9},
    {'S', 190, 161, 10, 9, -3, 7}, {'T', 199, 161, 10, 9, -3, 9}, {'U', 210, 161, 10, 9, -3, 8},
    {'V', 220, 161, 11, 9, -3, 9}, {'W', 231, 161, 11, 9, -3, 9}, {'X', 242, 161, 12, 9, -3, 10},
    {'Y', 2, 173, 10, 9, -3, 9}, {'Z', 12, 173, 10, 9, -3, 8},
    {'a', 22, 175, 8, 7, -1, 6}, {'b', 31, 173, 8, 9, -3, 7}, {'c', 40, 175, 8, 7, -1, 7},
    {'d', 49, 173, 8, 9, -3, 6}, {'e', 58, 175, 8, 7, -1, 7}, {'f', 67, 173, 7, 9, -3, 7},
    {'g', 74, 175, 9, 9, -1, 7}, {'h', 83, 173, 9, 9, -3, 7}, {'i', 93, 173, 6, 9, -3, 4},
    {'j', 100, 173, 6, 11, -3, 4}, {'k', 106, 173, 10, 9, -3, 8}, {'l', 116, 173, 6, 9, -3, 4},
    {'m', 122, 175, 12, 7, -1, 10}, {'n', 135, 175, 9, 7, -1, 8}, {'o', 145, 175, 9, 7, -1, 7},
    {'p', 155, 175, 8, 9, -1, 7}, {'q', 164, 175, 8, 9, -1, 7}, {'r', 173, 175, 8, 7, -1, 6},
    {'s', 181, 175, 8, 7, -1, 6}, {'t', 190, 174, 6, 8, -2, 5}, {'u', 197, 175, 8, 7, -1, 7},
    {'v', 206, 175, 10, 7, -1, 8}, {'w', 216, 175, 10, 7, -1, 10}, {'x', 226, 175, 10, 7, -1, 8},
    {'y', 236, 175, 9, 9, -1, 7}, {'z', 245, 175, 8, 7, -1, 7},
};

bool frame_recipe_ok(std::vector<std::vector<SpriteQuad>> const& frame) {
#ifdef NUI_FAULT_RECIPE_LAST              // self-test: only the sprite count (before 1.2.6)
    return frame.size() >= 9;
#endif
    if (frame.size() < 9) return false;
    for (std::size_t s = 0; s < frame.size() && s < 10; ++s)
        if (frame[s].empty()) return false;
    return true;
}

long assets_dll_reads() { return g_dll_reads; }

#ifdef NUI_TEST_CLOCK                     // test (test_render "ex"): count the objects, and throw from load
namespace {
volatile LONG g_assets_live = 0;
}  // namespace
extern "C" int __cdecl nui_test_throw(int site);
Assets::Assets() { InterlockedIncrement(&g_assets_live); }
Assets::Assets(Assets const& o) : atlas(o.atlas), widths_from_game(o.widths_from_game), base(o.base), have_wtitle(o.have_wtitle),
    have_title(o.have_title), have_gauge(o.have_gauge), have_window(o.have_window), have_moji(o.have_moji),
    frame(o.frame), log(o.log), menu(o.menu), read_bytes(o.read_bytes), temp_bytes(o.temp_bytes) {
    std::memcpy(widths, o.widths, sizeof widths);
    std::memcpy(title, o.title, sizeof title);
    std::memcpy(wtitle, o.wtitle, sizeof wtitle);
    InterlockedIncrement(&g_assets_live);
}
Assets::~Assets() { InterlockedDecrement(&g_assets_live); }
long assets_live() { return g_assets_live; }
#endif

namespace {
// The menu DAT's textures: name, size in the game, place in the atlas
struct MenuTex { char const* name16; int w, h, ax, ay; bool exact; };
MenuTex const kMenuTex[4] = {{"font    moji    ", 1024, 32, kMojiX, kMojiY, false}, {"menu    gauge   ", 64, 64, kGaugeX, kGaugeY, true},
                             {"font    font    ", 256, 256, kFontX, kFontY, true}, {"menu    menu2fon", 256, 256, kM2fX, kM2fY, true}};

// The text font's baseline, in the first 16 rows of `atlas` (ASCII 0x20-0x5F, a cell every 16 px): one more than the last
// row of the capitals that stand flat on it. A row counts from half of the letter's brightest texel, as T draws it (the
// colour times its alpha), so neither the glyphs' dark outline nor a soft edge does. kMojiBase when fewer than four of the
// six agree, or on a row no baseline can be on (the cell's last is for what hangs below).
int find_base(std::vector<uint32_t> const& atlas) {
#ifdef NUI_FAULT_BASE_FIXED               // self-test: the number, whatever the font
    (void)atlas;
    return kMojiBase;
#endif
    static_assert(kMojiX == 0 && kMojiY == 0, "the text font is read from the atlas's first rows");
    int votes[17] = {};
    for (char const* p = "HETILF"; *p; ++p) {
        int row[16] = {}, peak = 0;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                uint32_t const t = atlas[size_t(y) * kAtlasW + size_t(*p - 0x20) * 16 + size_t(x)];
                int const c = int(std::max({(t >> 16) & 0xFF, (t >> 8) & 0xFF, t & 0xFF}) * (t >> 24) / 255);
                row[y] = std::max(row[y], c);
                peak = std::max(peak, c);
            }
        int last = 15;
        while (last >= 0 && (row[last] == 0 || row[last] * 2 < peak)) --last;
        ++votes[last + 1];
    }
    for (int b = 8; b < 16; ++b)
        if (votes[b] >= 4) return b;
    return kMojiBase;
}

// a's baseline from the text font's chunk. Its pixels are in a's atlas, or, in a load without pixels, the cells of the
// capitals are read for this alone (16 of the 32 rows, 16 KB as the client stores them).
int moji_base(Dat& d, Head const& c, Assets const& a) {
    if (!a.atlas.empty()) return find_base(a.atlas);
#ifdef NUI_FAULT_BASE_NO_PIXELS           // self-test: not looked for without pixels
    return kMojiBase;
#endif
    Assets cells;
    cells.atlas.assign(size_t(kAtlasW) * 16, 0);
    return blit_texture(d, c, 1024, 16, cells, 0, 0, nullptr, nullptr, false) ? find_base(cells.atlas) : kMojiBase;
}

// a's menu part from `same`, a load of the same install: its metrics, and with pixels wanted the four textures
// from where they were. False when a file is not as it was (or cannot be read): then everything is looked for.
bool menu_from(Assets& a, Assets const& same) {
    if (!a.atlas.empty()) {
        Dat d(same.menu.path, a.read_bytes);
        if (!d.ok()) return false;
        for (int i = 0; i < 4; ++i) {
            MenuTex const& m = kMenuTex[i];
            Head h;
            bool bad = false;
#ifndef NUI_FAULT_MENU_NO_RECHECK          // self-test: the first texture found there, whatever its name
            if (!head_at(d, same.menu.off[i], h, bad) || h.c.type != 0x20 || !h.name_is(17, m.name16)) return false;
#else
            if (!head_at(d, same.menu.off[i], h, bad)) return false;
#endif
            if (!blit_texture(d, h, m.w, m.h, a, m.ax, m.ay, nullptr, nullptr, m.exact))
                return false;
        }
    }
    std::memcpy(a.title, same.title, sizeof a.title);
    std::memcpy(a.wtitle, same.wtitle, sizeof a.wtitle);
    a.base = same.base;
    a.have_moji = a.have_gauge = a.have_title = a.have_wtitle = true;
    a.menu = same.menu;
    return true;
}
}  // namespace

bool Assets::load(std::string const& ffxi, int window_type, unsigned menu_fid, bool want_pixels, Assets const* same) {
#ifdef NUI_TEST_CLOCK
    if (nui_test_throw(5)) throw std::bad_alloc();
#endif
    atlas.clear();
    menu = MenuPlace();
    base = kMojiBase;
    read_bytes = temp_bytes = 0;
    if (want_pixels) {
        atlas.assign(size_t(kAtlasW) * kAtlasH, 0);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) atlas[size_t(kWhiteY + y) * kAtlasW + kWhiteX + x] = 0xFFFFFFFFu;
    }

    // advance widths: the table is plain in FFXiMain.dll's .data; read once per install (HOST-5)
    std::memcpy(widths, kFallbackWidths, 96);
    bool cached = false;
#ifndef NUI_FAULT_NO_WIDTH_CACHE          // self-test: FFXiMain.dll read on every load (before 1.2.6)
    wc_lock();
    if (g_widths.valid && g_widths.dir == ffxi) {
        std::memcpy(widths, g_widths.widths, 96);
        widths_from_game = g_widths.from_game;
        cached = true;
    }
    wc_unlock();
#endif
    if (!cached) {
        InterlockedIncrement(&g_dll_reads);
        if (dll_widths(ffxi + "FFXiMain.dll", widths, widths_from_game)) {
            wc_lock();                    // a DLL that could not be read is not cached: tried again next load
            g_widths.dir = ffxi;
            std::memcpy(g_widths.widths, widths, 96);
            g_widths.from_game = widths_from_game;
            g_widths.valid = true;
            wc_unlock();
        }
    }
    log += widths_from_game ? "widths from FFXiMain.dll; " : "widths built-in; ";

    // window type pieces + recipe. `why` says what stopped it, so a report of a window that draws
    // nothing arrives with the file and the reason in it instead of only "missing" (issue 10).
    unsigned const wfid = unsigned(13 + window_type);
    std::string const wpath = dat_path(ffxi, wfid);
    std::string why, wnotes;
    Dat wb(wpath, read_bytes);
    if (wpath.empty()) why = "no DAT holds file " + std::to_string(wfid);
    else if (!wb.ok()) why = short_path(ffxi, wpath) + " cannot be read";
    else {
        int got = 0;
        // each piece's name, the game's size, the scale it was found at (an HD texture pack: 2-8) and
        // the axes on which the game's recipe keeps it inside its texture (unscale_sheet)
        struct Piece { char const* name16; int w, h, s; bool du, dv, ok = false; };
        Piece pieces[4] = {{"menu    newtex  ", 128, 128, 1, true, true}, {"menu    hfr1    ", 32, 32, 1, false, true},
                           {"menu    vfr1    ", 32, 32, 1, true, false}, {"menu    corner  ", 32, 32, 1, true, true}};
        auto one = [&](Head const& c, int k, int ax, int ay) {
            std::string r;
            Piece& p = pieces[k];
            if (blit_texture(wb, c, p.w, p.h, *this, ax, ay, &r, &p.s)) ++got, p.ok = true;
            else if (why.empty()) why = short_path(ffxi, wpath) + ": " + trimmed(p.name16 + 8) + " " + r;
        };
        Head c;
        bool bad = false;
        for (size_t off = 0; head_at(wb, off, c, bad); off += c.c.len) {
            if (c.c.type == 0x20) {
                if (c.name_is(17, pieces[0].name16)) one(c, 0, kBodyX, kBodyY);
                else if (c.name_is(17, pieces[1].name16)) one(c, 1, kHfrX, kHfrY);
                else if (c.name_is(17, pieces[2].name16)) one(c, 2, kVfrX, kVfrY);
                else if (c.name_is(17, pieces[3].name16)) one(c, 3, kCornerX, kCornerY);
            } else if (c.c.type == 0x31) {
#ifndef NUI_FAULT_RECIPE_LAST             // self-test: the last sprite sheet, whatever its name (before 1.2.6)
                if (c.name_is(16, "menu    win00   ")) frame = parse_sheet(wb, c.c);   // review REND-8: by name
#else
                frame = parse_sheet(wb, c.c);
#endif
            }
        }
        for (Piece const& p : pieces)
            if (char const* note = unscale_sheet(frame, p.s, p.w, p.h, p.du, p.dv,
                                                 [&](SpriteQuad const& q) { return tex_named(q, p.name16); }))
                if (p.ok) wnotes += " " + trimmed(p.name16 + 8) + " " + note + ";";
        if (bad && why.empty()) why = short_path(ffxi, wpath) + " cannot be read";
        have_window = got == 4 && frame_recipe_ok(frame);
        if (!have_window && why.empty())
            why = short_path(ffxi, wpath) + (got == 4 ? ": no win00 recipe" : ": " + std::to_string(got) + " of 4 pieces");
    }
    log += have_window ? "window type " + std::to_string(window_type) + " + win00 recipe; "
                       : "window art missing (" + why + "); ";
    if (!wnotes.empty()) log += "win00 rectangles:" + wnotes + " ";

    // menu DAT: fonts and gauge
    std::string mwhy, gwhy, wtwhy, twhy;
    bool reused = false;
#ifdef NUI_FAULT_MENU_REREAD              // self-test: the menu DAT read again by every load
    same = nullptr;
#endif
#ifndef NUI_FAULT_MENU_ANY_DIR            // self-test: another install's fonts taken for this one's
    if (same && !same->menu.path.empty() && same->menu.dir == ffxi && same->menu.fid == menu_fid)
#else
    if (same && !same->menu.path.empty())
#endif
        reused = menu_from(*this, *same);
    std::string const mpath = reused ? menu.path : dat_path(ffxi, menu_fid);
    bool have_font = false;              // 'font    font', the title font's texture
    int font_scale = 1;
    std::vector<std::vector<SpriteQuad>> fontshp;
    if (reused) log += menu.note;
    else if (mpath.empty()) mwhy = gwhy = wtwhy = twhy = "no DAT holds file " + std::to_string(menu_fid);
    else if (Dat mb(mpath, read_bytes); !mb.ok()) mwhy = gwhy = wtwhy = twhy = short_path(ffxi, mpath) + " cannot be read";
    else {
        std::string const sp = short_path(ffxi, mpath);
        mwhy = sp + ": no font    moji";
        gwhy = sp + ": no menu    gauge";
        wtwhy = sp + ": no menu    menu2fon";
        std::string fwhy = sp + ": no font    font", swhy = sp + ": no font    fontshp";
        auto const tex = [&](Head const& c, int i, std::string* w, int* scale = nullptr) {
            MenuTex const& m = kMenuTex[i];
            menu.off[i] = uint32_t(c.c.off);
            return blit_texture(mb, c, m.w, m.h, *this, m.ax, m.ay, w, scale, m.exact);
        };
        Head c;
        bool bad = false;
        for (size_t off = 0; head_at(mb, off, c, bad); off += c.c.len) {
            if (have_moji && have_gauge && have_font && have_wtitle && !fontshp.empty()) break;   // nothing left to find
            if (c.c.type == 0x20 && !have_moji && c.name_is(17, kMenuTex[0].name16)) {
                have_moji = tex(c, 0, &mwhy);
                if (have_moji) base = moji_base(mb, c, *this);
            }
            else if (c.c.type == 0x20 && !have_gauge && c.name_is(17, kMenuTex[1].name16)) have_gauge = tex(c, 1, &gwhy);
            else if (c.c.type == 0x20 && !have_font && c.name_is(17, kMenuTex[2].name16)) {
                have_font = tex(c, 2, &fwhy, &font_scale);
                if (!have_font) fwhy = sp + ": font " + fwhy;
            } else if (c.c.type == 0x20 && !have_wtitle && c.name_is(17, kMenuTex[3].name16)) {
                have_wtitle = tex(c, 3, &wtwhy);
                if (!have_wtitle) wtwhy = sp + ": menu2fon " + wtwhy;
            } else if (c.c.type == 0x31 && fontshp.empty() && c.name_is(16, "font    fontshp ")) {
                fontshp = parse_sheet(mb, c.c);
                swhy = sp + ": fontshp has " + std::to_string(fontshp.size()) + " glyphs";
            }
        }
        if (bad) mwhy = gwhy = wtwhy = fwhy = swhy = sp + " cannot be read";
        twhy = !have_font ? fwhy : swhy;
        // the glyph table: only with its texture, or the title would be drawn from empty atlas texels
        if (have_font) {
            auto& sh = fontshp;
            auto const font = [](SpriteQuad const& q) { return tex_named(q, "font    font    "); };
            if (char const* note = unscale_sheet(sh, font_scale, 256, 256, true, true, font))
                log += menu.note = std::string("fontshp rectangles: font ") + note + "; ";
            if (sh.size() >= 95) {
                have_title = true;
                for (int i = 0; i < 95; ++i) {
                    if (sh[i].empty()) { have_title = false; twhy = sp + ": fontshp glyph " + std::to_string(i) + " empty"; break; }
                    SpriteQuad const& q = sh[i][0];
                    Glyph& g = title[i];
                    g.u0 = float(kFontX + q.u);
                    g.v0 = float(kFontY + q.vv);
                    g.u1 = float(kFontX + q.u + q.w);
                    g.v1 = float(kFontY + q.vv + q.h);
                    g.lw = float(q.v[6] - q.v[0]);
                    g.lh = float(q.v[7] - q.v[1]);
                    g.top = float(q.v[1]);
                }
            }
        }
    }
    // the window title font: menu2fon's cells, the rest from fontshp's 1:1 (small) glyphs, spaces 4 px
    if (have_wtitle && !reused) {
        for (int i = 0; i < 95; ++i) {
            WGlyph& g = wtitle[i];
            g = WGlyph {0, 0, 0, 0, 0, 4};
            Glyph const& t = title[i];
            if (have_title && i > 0 && t.u1 - t.u0 == t.lw && t.v1 - t.v0 == t.lh)
                g = WGlyph {t.u0, t.v0, t.lw, t.lh, -3, t.lw - 1};
        }
        for (WCell const& c : kWCells)
            wtitle[c.c - 0x20] = WGlyph {float(kM2fX + c.u), float(kM2fY + c.v), float(c.w), float(c.h), float(c.top), float(c.adv)};
    }
    if (!reused && have_moji && have_gauge && have_title && have_wtitle) {
        menu.dir = ffxi;
        menu.path = mpath;
        menu.fid = menu_fid;
    }
    log += have_moji ? "moji; " : "moji missing (" + mwhy + "); ";
    log += have_wtitle ? "window title font; " : "window title font missing (" + wtwhy + "); ";
    log += have_title ? "title font; " : "title font missing (" + twhy + "); ";
    log += have_gauge ? "gauge" : "gauge missing (" + gwhy + ")";
    // Anything missing: say where the game was read from, so one chat line carries the whole answer.
    if (!(have_window && have_moji && have_wtitle && have_title && have_gauge)) log += "; in " + ffxi;
    // The floor is the text font: without it nothing can be read, and the module says so and draws
    // nothing. Everything else has a fallback - built-in advance widths, a plain frame in place of
    // the window art (ui.cpp), a flat bar in place of the gauge - so a client whose art cannot be
    // read still gets a usable window instead of no addon at all (1.2.10, issue 10).
    return have_moji;
}

}  // namespace nui
