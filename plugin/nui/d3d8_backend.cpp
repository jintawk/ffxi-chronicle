// d3d8_backend.cpp - see d3d8_backend.hpp
#include "d3d8_backend.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace nui {

bool D3D8Backend::init(IDirect3DDevice8* d) {
    if (d != dev || grey_caps < 0) {
        // the grey stages (grey_on below) need MULTIPLYADD + DOTPRODUCT3 and three blend stages;
        // without them a grey batch is drawn in colour (status().grey_ok says which)
        grey_caps = 0;
        D3DCAPS8 c {};
        if (d && SUCCEEDED(d->GetDeviceCaps(&c)))
            grey_caps = (c.TextureOpCaps & D3DTEXOPCAPS_MULTIPLYADD) && (c.TextureOpCaps & D3DTEXOPCAPS_DOTPRODUCT3) &&
                        c.MaxTextureBlendStages >= 3 && c.MaxSimultaneousTextures >= 3 ? 1 : 0;
    }
    dev = d;
    return dev != nullptr;
}

IDirect3DTexture8* create_texture(IDirect3DDevice8* dev, uint32_t const* argb, int w, int h) {
    if (!dev || !argb || w <= 0 || h <= 0) return nullptr;
    IDirect3DTexture8* t = nullptr;
    // MANAGED, never DEFAULT: we never see the game's Reset, and a DEFAULT resource alive across it
    // makes Reset fail
    if (FAILED(dev->CreateTexture(w, h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t))) return nullptr;
    D3DLOCKED_RECT lr;
    if (FAILED(t->LockRect(0, &lr, nullptr, 0))) { t->Release(); return nullptr; }
    for (int y = 0; y < h; ++y)
        std::memcpy(static_cast<char*>(lr.pBits) + y * lr.Pitch, argb + size_t(y) * w, size_t(w) * 4);
    t->UnlockRect(0);
    return t;
}

bool write_texture(IDirect3DTexture8* t, int x, int y, int w, int h, uint32_t const* argb) {
    RECT const r {x, y, x + w, y + h};
    D3DLOCKED_RECT lr;
    if (!t || FAILED(t->LockRect(0, &lr, &r, 0))) return false;
    for (int j = 0; j < h; ++j) {
        char* const row = static_cast<char*>(lr.pBits) + j * lr.Pitch;
        if (argb) std::memcpy(row, argb + size_t(j) * w, size_t(w) * 4);
        else std::memset(row, 0, size_t(w) * 4);
    }
    t->UnlockRect(0);
    return true;
}

void D3D8Backend::attach(int handle, NcRef const& ref) {
    drop(handle);
    ++tex_gen;
    if (!ref.obj) return;
    Tex t;
    t.t = static_cast<IDirect3DTexture8*>(ref.obj);
    t.w = ref.w;
    t.h = ref.h;
    t.ref = ref;
    tex[handle] = t;
}

namespace {
// a private ref waits for the render thread (flush_pending); a shared one is given back now
void give_back([[maybe_unused]] std::vector<NcRef>& pending, NcRef& ref) {
    if (!ref.obj) return;
#ifndef NUI_FAULT_RELEASE_ON_LUA          // self-test: private textures Released by the caller's thread (before 1.2.5)
    if (ref.entry < 0) {
        try {
            pending.push_back(ref);
            ref = NcRef {nullptr, -1, 0, 0, 0, 0};
            return;
        } catch (...) {           // out of memory: released here, as before 1.2.5
        }
    }
#endif
    nc_release(ref);
}
}  // namespace

void D3D8Backend::drop(int handle) {
    auto it = tex.find(handle);
    if (it == tex.end()) return;
    give_back(pending, it->second.ref);
    tex.erase(it);
    ++tex_gen;
}

void D3D8Backend::flush_pending() {
    for (NcRef& r : pending) nc_release(r);
    pending.clear();
}

namespace {
D3DRENDERSTATETYPE const kRs[] = {
    D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_ZENABLE, D3DRS_ZWRITEENABLE,
    D3DRS_LIGHTING, D3DRS_CULLMODE, D3DRS_FOGENABLE, D3DRS_ALPHATESTENABLE, D3DRS_STENCILENABLE,
    D3DRS_SPECULARENABLE, D3DRS_COLORVERTEX, D3DRS_FILLMODE, D3DRS_SHADEMODE, D3DRS_COLORWRITEENABLE,
    D3DRS_BLENDOP, D3DRS_WRAP0};
D3DTEXTURESTAGESTATETYPE const kTss[] = {
    D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2,
    D3DTSS_MINFILTER, D3DTSS_MAGFILTER, D3DTSS_MIPFILTER, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV,
    D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};
constexpr int kNRs = sizeof(kRs) / sizeof(kRs[0]), kNTss = sizeof(kTss) / sizeof(kTss[0]);

// Grey (1.1.0). Saved on the frame's first grey batch, restored after the last list; a frame with no
// grey batch makes exactly the calls it made before 1.1.0. Fixed function, three stages:
//   0  MULTIPLYADD  0.5 + 0.5 * tex                      (TFACTOR alpha 128 replicated: the 0.5s)
//   1  DOTPRODUCT3  4 * sum((cur - 0.5) * (tf - 0.5)) = sum(w * tex), with tf = 0.5 + w / 2, w Rec. 601
//   2  MODULATE     luma * diffuse; alpha = tex.a * diffuse.a (stage 2 samples the texture again:
//                   DOTPRODUCT3 writes its sum into the stage's alpha too)
// TFACTOR = A 128, R 166, G 202, B 142 (w = 0.302, 0.584, 0.114).
constexpr DWORD kGreyFactor = 0x80A6CA8Eu;
D3DTEXTURESTAGESTATETYPE const kTssGrey[] = {
    D3DTSS_COLOROP, D3DTSS_COLORARG1, D3DTSS_COLORARG2, D3DTSS_ALPHAOP, D3DTSS_ALPHAARG1, D3DTSS_ALPHAARG2,
    D3DTSS_MINFILTER, D3DTSS_MAGFILTER, D3DTSS_MIPFILTER, D3DTSS_ADDRESSU, D3DTSS_ADDRESSV,
    D3DTSS_TEXCOORDINDEX, D3DTSS_TEXTURETRANSFORMFLAGS};
constexpr int kNTssGrey = sizeof(kTssGrey) / sizeof(kTssGrey[0]);

struct GreySave {
    bool saved = false;
    DWORD tf = 0, arg0 = 0, s1[kNTssGrey] {}, s2[kNTssGrey] {}, s3c = 0, s3a = 0;
    IDirect3DBaseTexture8* t1 = nullptr;
    IDirect3DBaseTexture8* t2 = nullptr;
    void save(IDirect3DDevice8* d) {
        if (saved) return;
        saved = true;
        d->GetRenderState(D3DRS_TEXTUREFACTOR, &tf);
        d->GetTextureStageState(0, D3DTSS_COLORARG0, &arg0);
        for (int i = 0; i < kNTssGrey; ++i) d->GetTextureStageState(1, kTssGrey[i], &s1[i]);
        for (int i = 0; i < kNTssGrey; ++i) d->GetTextureStageState(2, kTssGrey[i], &s2[i]);
        d->GetTextureStageState(3, D3DTSS_COLOROP, &s3c);
        d->GetTextureStageState(3, D3DTSS_ALPHAOP, &s3a);
        d->GetTexture(1, &t1);
        d->GetTexture(2, &t2);
    }
    // before the colour restore, which then puts back stage 1's COLOROP / ALPHAOP over this copy
    void restore([[maybe_unused]] IDirect3DDevice8* d) {
        if (!saved) return;
#ifndef NUI_FAULT_GREY_NO_RESTORE         // self-test: a renderer that leaves its grey stages behind
        d->SetRenderState(D3DRS_TEXTUREFACTOR, tf);
        d->SetTextureStageState(0, D3DTSS_COLORARG0, arg0);
        for (int i = 0; i < kNTssGrey; ++i) d->SetTextureStageState(1, kTssGrey[i], s1[i]);
        for (int i = 0; i < kNTssGrey; ++i) d->SetTextureStageState(2, kTssGrey[i], s2[i]);
        d->SetTextureStageState(3, D3DTSS_COLOROP, s3c);
        d->SetTextureStageState(3, D3DTSS_ALPHAOP, s3a);
        d->SetTexture(1, t1);
        d->SetTexture(2, t2);
#endif
        if (t1) t1->Release();
        if (t2) t2->Release();
        t1 = t2 = nullptr;
        saved = false;
    }
};

// the stages for a grey batch of texture t drawn with filter f (stage 0's texture and filters are the caller's)
void grey_on(IDirect3DDevice8* d, IDirect3DTexture8* t, DWORD f) {
    d->SetRenderState(D3DRS_TEXTUREFACTOR, kGreyFactor);
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MULTIPLYADD);
    d->SetTextureStageState(0, D3DTSS_COLORARG0, D3DTA_TFACTOR | D3DTA_ALPHAREPLICATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TFACTOR | D3DTA_ALPHAREPLICATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DOTPRODUCT3);
    d->SetTextureStageState(1, D3DTSS_COLORARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_COLORARG2, D3DTA_TFACTOR);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    d->SetTextureStageState(1, D3DTSS_ALPHAARG1, D3DTA_CURRENT);
    d->SetTextureStageState(1, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(1, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTexture(1, nullptr);
    d->SetTextureStageState(2, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(2, D3DTSS_COLORARG1, D3DTA_CURRENT);
    d->SetTextureStageState(2, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(2, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(2, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(2, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(2, D3DTSS_MINFILTER, f);
    d->SetTextureStageState(2, D3DTSS_MAGFILTER, f);
    d->SetTextureStageState(2, D3DTSS_MIPFILTER, D3DTEXF_NONE);
    d->SetTextureStageState(2, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    d->SetTextureStageState(2, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    d->SetTextureStageState(2, D3DTSS_TEXCOORDINDEX, 0);
    d->SetTextureStageState(2, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    d->SetTexture(2, t);
    d->SetTextureStageState(3, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetTextureStageState(3, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
}
// back to the colour stages draw() set up (stage 1 disabled ends the cascade)
void grey_off(IDirect3DDevice8* d) {
#ifndef NUI_FAULT_GREY_STICKY             // self-test: a colour batch after a grey one stays grey
    d->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    d->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    d->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    d->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    d->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    d->SetTexture(2, nullptr);
#else
    (void)d;
#endif
}

// Quads at a fractional scale. At 1.1, say, many pixel centres fall exactly on a texel edge (every 11th row of a
// window placed on whole units), and a point-filtered sample there takes the texel on either side by the
// rounding of its triangle's interpolation. So the same row of a window's body showed one texel row in one
// tile (or one half of a tile) and the next in another, and the first column of a tile could show the texel
// left of its piece in the atlas: short lines along the tiles. The texture coordinates are moved so that the
// samples lie kNudge px further along the quad: a tie always takes the texel after the edge, and the last
// sample still stays inside the quad's own texels. Positions and colours are not touched.
constexpr float kTie = 1.0f / 1024;       // px: an edge this close to a pixel centre is on it
constexpr float kNudge = 1.0f / 64;       // px: well above the rasteriser's 1/256 px grid, well below a texel
constexpr float kInside = 1.0f / 128;     // px: the last sample's least distance from the quad's end

// one axis of a quad: edges e0 < e1 (px), texels t0, t1
void nudge_axis(float e0, float e1, float& t0, float& t1) {
    float const a = std::ceil(e0 - 0.5f - kTie), b = std::ceil(e1 - 0.5f - kTie);   // the first pixel in, the first one out
    if (!(b > a)) return;                 // no pixel centre between them: draws nothing
    float const len = e1 - e0, k = (t1 - t0) / len;
    float const c0 = a + 0.5f - e0, c1 = b - 0.5f - e0;                             // the end pixels' centres, from e0
    float const s0 = std::min(c0 + kNudge, len - kInside), s1 = std::min(c1 + kNudge, len - kInside);   // where they sample
    float const step = c1 > c0 ? (s1 - s0) / (c1 - c0) : 1.0f;
    t1 = t0 + (s0 + (len - c0) * step) * k;
    t0 = t0 + (s0 - c0 * step) * k;
}

// v: a list's vertices in render-target pixels, before D3D8's half pixel
[[maybe_unused]] void nudge_texels(std::vector<Vtx>& v, std::vector<Batch> const& batches) {
    for (Batch const& b : batches) {
        if (b.filter & kLinear) continue;
        for (uint32_t i = b.first; i + 6 <= b.first + b.count; i += 6) {
            Vtx* const q = &v[i];         // DrawList::quad's six: TL TR BL, BL TR BR
            float const x0 = q[0].x, y0 = q[0].y, x1 = q[5].x, y1 = q[5].y;
            if (!(x0 < x1 && y0 < y1 && q[1].x == x1 && q[1].y == y0 && q[2].x == x0 && q[2].y == y1)) continue;
            float u0 = q[0].u, v0 = q[0].v, u1 = q[5].u, v1 = q[5].v;
            nudge_axis(x0, x1, u0, u1);
            nudge_axis(y0, y1, v0, v1);
            q[0].u = q[2].u = q[3].u = u0;
            q[1].u = q[4].u = q[5].u = u1;
            q[0].v = q[1].v = q[4].v = v0;
            q[2].v = q[3].v = q[5].v = v1;
        }
    }
}

// Thin plain-colour quads (separators, outlines, bars). At a fractional scale a 1 px line covers no pixel centre
// at some places and two at others, so lines vanished below scale 1 and differed in thickness above it. As a font
// fits its stems to the grid, each axis gets one table from the edges of the list's plain-colour quads to whole
// pixels: normally the pixel an edge has anyway, but the far edge of a thin quad goes round(thickness * scale)
// pixels, at least one, after its near edge. Where a picture begins at the far edge (the top and left lines of a
// frame round an icon), that edge stays and the near one moves, so the line does not cover the picture. Quads that share an edge still share it (an outline keeps its
// corners), the order of the edges is kept, and no edge goes more than one pixel from its own place; where rows
// are stacked closer than the pixels allow, that limit wins and fit() still gives each quad a pixel at least.
constexpr float kThin = 4.0f;             // list pixels: the thickest quad that is fitted
constexpr float kSame = 1.0f / 128;       // list pixels: edges this close are one edge
constexpr float kPast = 1.0f / 16;       // px: how far past a pixel centre a moved edge goes
constexpr float kFitMin = 0.5f;           // the smallest scale at which quads are fitted

int pixel_of(float e) { return int(std::ceil(e - 0.5f - kTie)); }     // the first pixel at or after an edge

struct FitAxis {
    struct Edge { float at; int own, to; float thin; int from; bool art; };    // thin: the thinnest quad ending here, from: its near edge, art: a picture begins here
    std::vector<Edge> e;
    int find(float at) const {            // the edge at `at`, which is in the table
        auto it = std::lower_bound(e.begin(), e.end(), at - kSame, [](Edge const& x, float y) { return x.at < y; });
        if (it == e.end()) --it;
        auto const next = it + 1;
        if (next != e.end() && std::fabs(next->at - at) < std::fabs(it->at - at)) it = next;
        return int(it - e.begin());
    }
    static int pixels(float thin, float scale) { return std::max(1, int(std::floor(thin * scale + 0.5f + kSame))); }
    // quads: near and far edge in list pixels; art: near edges of the pictures and icons
    void build(std::vector<std::pair<float, float>> const& quads, std::vector<float> const& art, float scale) {
        e.clear();
        for (auto const& q : quads)
            for (float at : {q.first, q.second}) e.push_back(Edge {at, 0, 0, 0, -1, false});
        std::sort(e.begin(), e.end(), [](Edge const& a, Edge const& b) { return a.at < b.at; });
        e.erase(std::unique(e.begin(), e.end(), [](Edge const& a, Edge const& b) { return b.at - a.at < kSame; }), e.end());
        for (Edge& x : e) x.own = x.to = pixel_of(x.at * scale);
        for (auto const& q : quads) {
            float const t = q.second - q.first;
            if (t > kThin + kSame || pixel_of(q.second) == pixel_of(q.first)) continue;    // thick, or nothing at scale 1 either
            Edge& stop = e[std::size_t(find(q.second))];
            if (stop.from < 0 || t < stop.thin) { stop.thin = t; stop.from = find(q.first); }
        }
#ifndef NUI_FAULT_FIT_OVER_ART            // self-test: a line's far edge moved over the picture that begins there
        for (float at : art) {
            Edge& x = e[std::size_t(find(at))];
            if (std::fabs(x.at - at) < kSame) x.art = true;
        }
        for (Edge const& x : e) {
            if (!x.art || x.from < 0) continue;
            Edge& a = e[std::size_t(x.from)];
            if (a.from < 0) a.to = std::min(a.own + 1, std::max(a.own - 1, x.own - pixels(x.thin, scale)));
        }
#else
        (void)art;
#endif
        for (std::size_t i = 1; i < e.size(); ++i) {
            Edge& x = e[i];
            if (x.from >= 0)
                x.to = std::min(x.own + 1, std::max(x.own - 1, e[std::size_t(x.from)].to + pixels(x.thin, scale)));
            x.to = std::max(x.to, e[i - 1].to);
        }
    }
    // one quad's edges (list pixels) -> pixels
    void fit(float a, float b, int& pa, int& pb) const {
        Edge const& x = e[std::size_t(find(a))];
        Edge const& y = e[std::size_t(find(b))];
        pa = x.to;
        pb = y.to;
        if (pb <= pa && pixel_of(b) > pixel_of(a)) {                  // seen at scale 1: a pixel at least
            if (pa <= y.own) pb = pa + 1; else pa = pb - 1;
        }
    }
};

// v: the list's vertices in list pixels; scaled here, plain-colour quads fitted. moved: the first vertex of each
// quad placed anew.
void scale_and_fit(std::vector<Vtx>& v, [[maybe_unused]] std::vector<Batch> const& batches, float scale,
                   std::vector<uint32_t>& moved) {
    moved.clear();
    std::vector<uint32_t> solid;          // first vertex of each plain-colour quad
    std::vector<float> art_x, art_y;      // where the pictures and icons begin
#ifndef NUI_FAULT_THIN_LOST               // self-test: thin quads left to the pixel centres, as before
    if (scale >= kFitMin && scale != std::floor(scale)) {
        for (Batch const& b : batches)
            for (uint32_t i = b.first; i + 6 <= b.first + b.count; i += 6) {
                Vtx const* const q = &v[i];
                if (b.tex != kTexAtlas) { art_x.push_back(q[0].x); art_y.push_back(q[0].y); }
                if (solid_quad(b, q) && q[0].x < q[5].x && q[0].y < q[5].y && q[1].x == q[5].x && q[1].y == q[0].y &&
                    q[2].x == q[0].x && q[2].y == q[5].y) solid.push_back(i);
            }
    }
#endif
    std::vector<int> to;                  // x0 y0 x1 y1 per quad, whole pixels
    if (!solid.empty()) {
        std::vector<std::pair<float, float>> xs, ys;
        for (uint32_t i : solid) {
            xs.emplace_back(v[i].x, v[i + 5].x);
            ys.emplace_back(v[i].y, v[i + 5].y);
        }
        FitAxis fx, fy;
        fx.build(xs, art_x, scale);
        fy.build(ys, art_y, scale);
        to.resize(solid.size() * 4);
        for (std::size_t k = 0; k < solid.size(); ++k) {
            fx.fit(xs[k].first, xs[k].second, to[k * 4], to[k * 4 + 2]);
            fy.fit(ys[k].first, ys[k].second, to[k * 4 + 1], to[k * 4 + 3]);
        }
    }
    for (auto& p : v) { p.x *= scale; p.y *= scale; }
    for (std::size_t k = 0; k < solid.size(); ++k) {
        int const* const t = &to[k * 4];
        Vtx* const q = &v[solid[k]];
        // only an edge that changes pixel, or lies so little after a pixel centre that the rasteriser's rounding would
        // decide (one on the centre is certain, and stays with the edges of its neighbours), is placed anew, and no further than it takes: just past the last pixel centre in (far edge), just before the
        // first (near edge), so the quad overlaps no neighbour for nothing
        float at[4] = {q[0].x, q[0].y, q[5].x, q[5].y};
        bool any = false;
        for (int e = 0; e < 4; ++e) {
            float const past = at[e] - 0.5f - std::floor(at[e]);
            if (t[e] == pixel_of(at[e]) && !(past > kTie && past <= kInside)) continue;
            any = true;
            at[e] = float(t[e]) + (e < 2 ? 0.5f - kPast : kPast - 0.5f);
        }
        if (!any || !(at[0] < at[2] && at[1] < at[3])) continue;
        moved.push_back(solid[k]);
        for (int c = 0; c < 6; ++c) {     // TL TR BL, BL TR BR
            q[c].x = at[c == 1 || c == 4 || c == 5 ? 2 : 0];
            q[c].y = at[c == 2 || c == 3 || c == 5 ? 3 : 1];
        }
    }
}

// Whether a moved quad now overlaps a quad that merge_batches put on the other side of it than it was drawn: one
// before it in the list and drawn after it, or the reverse (the quads of one batch are in their drawn order, so it is
// always one of another batch). Every scroll step at a fractional scale asks this inside a draw, and nearly always
// for nothing, so the list is looked at in chunks of kChunk quads: one that has no quad on the wrong side, or lies
// elsewhere, is passed over whole, first for a run of kRun moved quads (neighbours in the list are mostly
// neighbours on the screen), then for each of them.
struct Chunk { float x0, y0, x1, y1; uint32_t lo, hi; };     // the box of its quads, and their first and last drawn place
constexpr uint32_t kChunk = 32;
constexpr std::size_t kRun = 16;

#ifndef NUI_FAULT_ORDER_SLOW
[[maybe_unused]] bool order_broken(std::vector<Vtx> const& v, std::vector<Batch> const& batches,
                                   std::vector<uint32_t> const& order, std::vector<uint32_t> const& moved) {
    if (moved.empty() || order.size() != v.size() / 6) return false;      // nothing moved, or never reordered
    for (Batch const& b : batches)                         // merged twice before: not sure, so merge again
        if (!std::is_sorted(order.begin() + b.first / 6, order.begin() + (b.first + b.count) / 6)) return true;
    uint32_t const n = uint32_t(order.size());
    static std::vector<Chunk> chunks;     // render thread
    static std::vector<uint32_t> hits;
    chunks.clear();
    for (uint32_t q = 0; q < n; ++q) {
        if (q % kChunk == 0) chunks.push_back(Chunk {v[q * 6].x, v[q * 6].y, v[q * 6].x, v[q * 6].y, order[q], order[q]});
        Chunk& c = chunks.back();
#ifndef NUI_FAULT_ORDER_CORNER            // self-test: a chunk's box from its quads' first corners only
        for (uint32_t k = q * 6; k < q * 6 + 6; ++k) {
#else
        for (uint32_t k = q * 6; k < q * 6 + 1; ++k) {
#endif
            c.x0 = std::min(c.x0, v[k].x); c.y0 = std::min(c.y0, v[k].y);
            c.x1 = std::max(c.x1, v[k].x); c.y1 = std::max(c.y1, v[k].y);
        }
        c.lo = std::min(c.lo, order[q]);
        c.hi = std::max(c.hi, order[q]);
    }
    for (std::size_t r = 0; r < moved.size(); r += kRun) {
        std::size_t const end = std::min(moved.size(), r + kRun);
        Chunk run {v[moved[r]].x, v[moved[r]].y, v[moved[r] + 5].x, v[moved[r] + 5].y, order[moved[r] / 6], order[moved[r] / 6]};
        uint32_t first = moved[r] / 6, last = first;
        for (std::size_t i = r + 1; i < end; ++i) {
            uint32_t const m = moved[i], q = m / 6;
            run.x0 = std::min(run.x0, v[m].x); run.y0 = std::min(run.y0, v[m].y);
            run.x1 = std::max(run.x1, v[m + 5].x); run.y1 = std::max(run.y1, v[m + 5].y);
            run.lo = std::min(run.lo, order[q]); run.hi = std::max(run.hi, order[q]);
            first = std::min(first, q); last = std::max(last, q);
        }
        hits.clear();
        for (uint32_t c = 0; c < chunks.size(); ++c) {
            Chunk const& k = chunks[c];
            if (k.x0 >= run.x1 || k.x1 <= run.x0 || k.y0 >= run.y1 || k.y1 <= run.y0) continue;
            if ((c * kChunk < last && k.hi > run.lo) || ((c + 1) * kChunk > first && k.lo < run.hi)) hits.push_back(c);
        }
        for (std::size_t i = r; i < end; ++i) {
            uint32_t const m = moved[i], q = m / 6, mine = order[q];
            float const x0 = v[m].x, y0 = v[m].y, x1 = v[m + 5].x, y1 = v[m + 5].y;
            for (uint32_t c : hits) {
                Chunk const& k = chunks[c];
                if (k.x0 >= x1 || k.x1 <= x0 || k.y0 >= y1 || k.y1 <= y0) continue;
                for (uint32_t j = c * kChunk; j < std::min(n, (c + 1) * kChunk); ++j) {
                    if (j == q || (j < q) == (order[j] < mine)) continue;      // on the side it was drawn
                    float ax = v[j * 6].x, ay = v[j * 6].y, bx = ax, by = ay;
                    for (uint32_t e = j * 6 + 1; e < j * 6 + 6; ++e) {
                        ax = std::min(ax, v[e].x); ay = std::min(ay, v[e].y);
                        bx = std::max(bx, v[e].x); by = std::max(by, v[e].y);
                    }
                    if (!(ax >= x1 || bx <= x0 || ay >= y1 || by <= y0)) return true;
                }
            }
        }
    }
    return false;
}
#else                                     // self-test: every moved quad against every quad
[[maybe_unused]] bool order_broken(std::vector<Vtx> const& v, std::vector<Batch> const& batches,
                                   std::vector<uint32_t> const& order, std::vector<uint32_t> const& moved) {
    if (moved.empty() || order.size() != v.size() / 6) return false;      // nothing moved, or never reordered
    for (Batch const& b : batches)                         // merged twice before: not sure, so merge again
        if (!std::is_sorted(order.begin() + b.first / 6, order.begin() + (b.first + b.count) / 6)) return true;
    for (uint32_t m : moved) {
        float x0 = v[m].x, y0 = v[m].y, x1 = v[m + 5].x, y1 = v[m + 5].y;
        uint32_t const mine = order[m / 6];
        for (Batch const& b : batches) {
            uint32_t from = b.first / 6, to = (b.first + b.count) / 6;
            if (m >= b.first && m < b.first + b.count) continue;
            auto const at = uint32_t(std::lower_bound(order.begin() + from, order.begin() + to, mine) - order.begin());
            if (b.first < m) from = at; else to = at;
            for (uint32_t i = from * 6; i < to * 6; i += 6) {
                float ax = v[i].x, ay = v[i].y, bx = ax, by = ay;
                for (uint32_t k = i + 1; k < i + 6; ++k) {
                    ax = std::min(ax, v[k].x); ay = std::min(ay, v[k].y);
                    bx = std::max(bx, v[k].x); by = std::max(by, v[k].y);
                }
                if (!(ax >= x1 || bx <= x0 || ay >= y1 || by <= y0)) return true;
            }
        }
    }
    return false;
}
#endif

// merge_batches put quads that do not overlap out of their drawn order; quads moved since may overlap now. So the
// list goes back to the drawn order and is merged again where the quads are now: its rule holds as it stands. This is
// the merge's whole cost inside a draw, so only a list whose order is broken (order_broken) goes through it.
[[maybe_unused]] void merge_moved(std::vector<Vtx>& v, std::vector<Batch>& batches, std::vector<uint32_t> const& order) {
    std::size_t const n = v.size() / 6;
    if (order.size() != n) return;
    struct At { uint32_t first; Batch const* b; };
    std::vector<At> drawn(n, At {0, nullptr});
    for (Batch const& b : batches)
        for (uint32_t i = b.first; i < b.first + b.count; i += 6) drawn[order[i / 6]] = At {i, &b};
    DrawList dl;
    dl.v.reserve(v.size());
    for (At const& a : drawn) {
        if (dl.batches.empty() || dl.batches.back().tex != a.b->tex || dl.batches.back().filter != a.b->filter ||
            dl.batches.back().blend != a.b->blend)
            dl.batches.push_back(Batch {a.b->tex, a.b->filter, a.b->blend, uint32_t(dl.v.size()), 0});
        dl.v.insert(dl.v.end(), v.begin() + a.first, v.begin() + a.first + 6);
        dl.batches.back().count += 6;
    }
    merge_batches(dl);
    v.swap(dl.v);
    batches.swap(dl.batches);
}
}  // namespace

void D3D8Backend::draw(std::vector<DrawList const*> const& lists, std::vector<std::uint64_t> const* keys) {
    last_batches = last_dps = last_verts = 0;
    bool any = false;
    for (DrawList const* dl : lists) any = any || !dl->v.empty();
    if (!dev || !any) return;
    if (keys && keys->size() != lists.size()) keys = nullptr;
    DWORD rs[kNRs], tss[kNTss], t1c, t1a, vs, ps = 0;
    IDirect3DBaseTexture8* old_tex = nullptr;
    D3DVIEWPORT8 old_vp {};
    bool const set_vp = rt_w > 0 && rt_h > 0 && SUCCEEDED(dev->GetViewport(&old_vp));
    for (int i = 0; i < kNRs; ++i) dev->GetRenderState(kRs[i], &rs[i]);
    for (int i = 0; i < kNTss; ++i) dev->GetTextureStageState(0, kTss[i], &tss[i]);
    dev->GetTextureStageState(1, D3DTSS_COLOROP, &t1c);
    dev->GetTextureStageState(1, D3DTSS_ALPHAOP, &t1a);
    dev->GetVertexShader(&vs);
    dev->GetPixelShader(&ps);
    dev->GetTexture(0, &old_tex);
    // review REND-6: DrawPrimitiveUP leaves stream 0 unbound; the game's stream goes back afterwards
    IDirect3DVertexBuffer8* old_vb = nullptr;
    UINT old_stride = 0;
    if (FAILED(dev->GetStreamSource(0, &old_vb, &old_stride))) old_vb = nullptr;
    if (set_vp) {
        D3DVIEWPORT8 vp {0, 0, DWORD(rt_w), DWORD(rt_h), 0.0f, 1.0f};
        dev->SetViewport(&vp);
    }

    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
    dev->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    dev->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_LIGHTING, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORVERTEX, TRUE);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    dev->SetRenderState(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    dev->SetRenderState(D3DRS_WRAP0, 0);
    dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    dev->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
    dev->SetTextureStageState(0, D3DTSS_MIPFILTER, D3DTEXF_NONE);
    dev->SetTextureStageState(0, D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetTextureStageState(0, D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0);
    dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
    dev->SetVertexShader(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    dev->SetPixelShader(0);

    // D3D8 samples pixel centres at integer coordinates: shift by half a pixel so texel (u, v)
    // lands exactly on pixel (x, y) and 1:1 art stays crisp.
    static std::vector<Vtx> buf;
    static std::vector<Batch> buf_batches;
    GreySave grey;
    bool grey_now = false;
    last_failed = false;
    try {                        // 1.2.5: an allocation failing below must not skip the restore (review HOST-1)
    for (Xform& x : xcache) x.used = false;
    for (std::size_t li = 0; li < lists.size(); ++li) {
    DrawList const& dl = *lists[li];
    // the list's vertices as drawn: kept from an earlier draw (keys), or made now
    Xform* xf = nullptr;
    bool fresh = true;
    if (keys) {
        std::uint64_t const k = (*keys)[li];
        for (std::size_t j = 0; j < xcache.size() && !xf; ++j) {
#ifndef NUI_FAULT_VC_NO_KEY              // self-test: a cache that matches lists by position, not content
            if (xcache[j].key == k) xf = &xcache[j];
#else
            if (j == li) xf = &xcache[j];
#endif
        }
        if (!xf) {
            xcache.emplace_back();
            xf = &xcache.back();
            xf->key = k + 1;             // not this list yet: made below
        }
        bool stale = xf->v.size() != dl.v.size();
#ifndef NUI_FAULT_VC_NO_KEY
        stale = stale || xf->key != k;
#endif
#ifndef NUI_FAULT_VC_NO_SCALE            // self-test: a cache that keeps vertices across a scale change
        stale = stale || xf->scale != scale;
#endif
#ifndef NUI_FAULT_VC_NO_TEXGEN           // self-test: a cache that keeps UVs across a texture change
        stale = stale || xf->tex_gen != tex_gen;
#endif
        fresh = stale;
        xf->key = k;
        xf->scale = scale;
        xf->tex_gen = tex_gen;
        xf->used = true;
    }
    std::vector<Vtx>& out = xf ? xf->v : buf;
    std::vector<Batch>& batches = xf ? xf->batches : buf_batches;
    if (fresh) {
        ++xform_builds;
        out.assign(dl.v.begin(), dl.v.end());
        batches.assign(dl.batches.begin(), dl.batches.end());
        if (scale == 1.0f) {
            for (auto& p : out) { p.x -= 0.5f; p.y -= 0.5f; }
        } else {
            static std::vector<uint32_t> moved;
            scale_and_fit(out, batches, scale, moved);
#ifndef NUI_FAULT_MERGE_FIT               // self-test: moved quads left in the order merged for their old places
            if (order_broken(out, batches, dl.order, moved)) merge_moved(out, batches, dl.order);
#endif
#ifndef NUI_FAULT_SCALE_TIES              // self-test: texel ties left to the rasteriser: lines at fractional scales
#ifndef NUI_FAULT_NUDGE_WHOLE             // self-test: whole scales moved too
            if (scale != std::floor(scale))    // at a whole scale the art has no ties of its own: drawn as at scale 1
#endif
                nudge_texels(out, batches);
#endif
            for (auto& p : out) { p.x -= 0.5f; p.y -= 0.5f; }
        }
        // texels -> normalised, per batch (the list does not know texture sizes). A batch whose
        // texture is missing is skipped below and stays in texels; tex_gen changes when it arrives.
        for (Batch const& b : batches) {
            auto const it = tex.find(b.tex);
            if (it == tex.end() || !it->second.t) continue;
            float const iw = 1.0f / float(it->second.w), ih = 1.0f / float(it->second.h);
            for (uint32_t i = b.first; i < b.first + b.count; ++i) { out[i].u *= iw; out[i].v *= ih; }
        }
    }
    for (Batch const& b : batches) {
        auto const it = tex.find(b.tex);
        if (it == tex.end() || !it->second.t) continue;     // a texture not uploaded (yet): skip its quads
        dev->SetTexture(0, it->second.t);
        dev->SetRenderState(D3DRS_DESTBLEND, b.blend ? D3DBLEND_ONE : D3DBLEND_INVSRCALPHA);
        DWORD const f = (b.filter & kLinear) ? D3DTEXF_LINEAR : D3DTEXF_POINT;
        dev->SetTextureStageState(0, D3DTSS_MINFILTER, f);
        dev->SetTextureStageState(0, D3DTSS_MAGFILTER, f);
        if ((b.filter & kGrey) && grey_caps > 0) {
            grey.save(dev);
            grey_on(dev, it->second.t, f);
            grey_now = true;
        } else if (grey_now) {
            grey_off(dev);
            grey_now = false;
        }
        ++last_batches;
        last_verts += b.count;
        for (uint32_t done = 0; done < b.count;) {
            uint32_t const n = std::min<uint32_t>(b.count - done, 3 * 20000);
            dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, n / 3, &out[b.first + done], sizeof(Vtx));
            ++last_dps;
            done += n;
        }
    }
    }
    // lists not drawn this time are forgotten (a layer removed, or rebuilt under a new key)
    if (keys) {
        std::size_t w = 0;
        for (std::size_t j = 0; j < xcache.size(); ++j)
            if (xcache[j].used) {
                if (w != j) xcache[w] = std::move(xcache[j]);
                ++w;
            }
        xcache.resize(w);
    }
    } catch (...) {
        last_failed = true;
        xcache.clear();          // a list may be half made: every list is made again next time
        std::vector<Vtx>().swap(buf);
    }

    // grey first: its stage 1 copy was taken mid-frame (COLOROP / ALPHAOP already ours), so the
    // colour restore below must come after it and put the game's stage 1 ops back
    grey.restore(dev);
    for (int i = 0; i < kNRs; ++i) dev->SetRenderState(kRs[i], rs[i]);
    for (int i = 0; i < kNTss; ++i) dev->SetTextureStageState(0, kTss[i], tss[i]);
    dev->SetTextureStageState(1, D3DTSS_COLOROP, t1c);
    dev->SetTextureStageState(1, D3DTSS_ALPHAOP, t1a);
    dev->SetVertexShader(vs);
    dev->SetPixelShader(ps);
    dev->SetTexture(0, old_tex);
#ifndef NUI_FAULT_NO_STREAM_RESTORE       // self-test: stream 0 left unbound (before 1.2.6)
    dev->SetStreamSource(0, old_vb, old_stride);
#endif
    if (set_vp) dev->SetViewport(&old_vp);
    if (old_tex) old_tex->Release();
    if (old_vb) old_vb->Release();
}

void D3D8Backend::release() {
    for (auto& kv : tex) give_back(pending, kv.second.ref);
    tex.clear();
    ++tex_gen;
    std::vector<Xform>().swap(xcache);
}

}  // namespace nui
