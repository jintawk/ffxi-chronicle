// host.cpp - see host.hpp
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d8.h>

#include "host.hpp"

#include "UiHook/UiHook.h"
#include "assets.hpp"
#include "cache.hpp"
#include "client.hpp"
#include "d3d8_backend.hpp"
#include "device.hpp"
#include "face.hpp"
#include "ops.hpp"
#include "key.hpp"
#include "pad.hpp"
#include "pages.hpp"
#include "textures.hpp"
#include "ui.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nui {
extern void* g_close_guard;               // the unload guard (guard_close, below)
void guard_close(lua_State* L);
namespace {

LuaApi& g_lua = lua();
HostConfig const* g_cfg = nullptr;

// ---------------------------------------------------------------------------------------------
// Threads (1.2.0). Windower runs each addon's Lua on its OWN worker thread (LuaCore.dll: one task
// queue per addon); the draw callback runs on the game's render thread, inside the EndScene
// wrapper. They are different threads, and the game thread waits for the worker on every incoming
// packet, mouse move, key and chat line (LuaCore posts those events and waits for the result), so
// neither side may hold a lock for long, and the render thread never reads a file:
//   g_lock   what the render thread draws from: g_layers[].used / z / dl / key, g_icons, g_be,
//            g_store's maps and pixels, g_assets (the pointer and its atlas pixels), g_want,
//            g_failed, the screen fields. The render thread holds it for its draw (once per
//            displayed frame); the worker only to swap in finished work (microseconds). Everything
//            slow (parse, layer build, DAT and file reads, Assets loads) runs on the worker first.
//   g_plock  the render thread's profiler counters (prof() copies and resets them).
//   g_qlock  (1.2.1) the decode thread's queues, its finished pixels and its counters. Taken alone or
//            inside g_lock (never the other way round); the decode thread takes nothing else.
// Worker-only (written only by the worker, so the worker reads them without a lock):
// g_layers[].cmds / ox / oy / clip / icons / places / extents, g_spare, g_icon_refs, g_assets' fonts and recipe, the pointers
// g_assets and g_pages themselves, which cell of g_pages has which icon and how many layers draw it, the
// structure of g_store's maps, g_window_type, what g_store knows of the icon DATs' sizes.
// ---------------------------------------------------------------------------------------------

CRITICAL_SECTION g_lock {};
CRITICAL_SECTION g_plock {};
bool g_lock_ready = false;
void lock() { if (g_lock_ready) EnterCriticalSection(&g_lock); }
void unlock() { if (g_lock_ready) LeaveCriticalSection(&g_lock); }

Assets* g_assets = nullptr;               // fonts, frame recipe, widths; its atlas pixels freed once the texture exists
TextureStore g_store;
D3D8Backend g_be;
std::unique_ptr<IconPages> g_pages;       // icon_pages(true): item icons on shared pages (pages.hpp), else null

constexpr int kLayers = 16;
struct Layer {
    bool used = false;
    int z = 0;
    std::vector<Cmd> cmds;
    DrawList dl;
    std::uint64_t key = 0;                // names dl's content for the backend's vertex cache (new on every build)
    std::vector<int> icons;               // item ids its I commands draw, sorted, unique (with pages: those without a cell)
    std::vector<IconPlace> places;        // with pages: the others and their cells
    float ox = 0, oy = 0;
    bool has_clip = false;
    Rect clip {0, 0, 0, 0};
    std::vector<Rect> extents;            // where each command draws (ops_replay), once the layer has been scrolled
};
Layer g_layers[kLayers + 1];              // 1..16
DrawList g_spare;                         // the list the last scroll step replaced: the next is built in it (worker)
std::uint64_t g_next_key = 0;             // worker

volatile bool g_running = false;
volatile DWORD g_lua_tid = 0;             // the thread start() was called on
// review HOST-4: the atlas's last upload failed; it is tried again after g_failed's backoff (before 1.2.6 a
// sticky flag left the window blank until a reload, while status() said "start again", which could not)
bool g_atlas_failed = false;
DeviceCheck g_devcheck;
std::set<int> g_icons;                    // item ids some layer draws (and that have an icon)
std::map<int, int> g_icon_refs;           // worker: item id -> layers drawing it
std::map<int, DWORD> g_failed;            // handle -> when to try making its texture again (NUICACHE_NOW)
std::map<int, DWORD> g_want;              // handle -> since when the render thread waits for the worker's pixels
NcRef g_atlas_held {};                    // 1.2.1: wintype's hold on the atlas another module made, until attached
volatile LONG g_want_flag = 0;            // g_want is not empty
constexpr DWORD kWantWaitMs = 1000;       // then the render thread reads the pixels itself (counted)

UiBus* g_bus = nullptr;
int g_slot = -1;
long g_order = 0;                         // where this module draws among the others (order())

// stats
unsigned long g_drawn_batches = 0;        // batches of the last frame drawn, after any fit (the backend's merge_moved)
unsigned long g_calls = 0, g_drawn = 0, g_rebuilds = 0, g_uploads = 0, g_no_device = 0;
unsigned long g_hits = 0, g_creates = 0, g_privates = 0, g_busy = 0, g_skipped = 0, g_resets = 0;
double g_last_us = 0, g_max_us = 0, g_build_us = 0, g_qpc_us = 0;
int g_rt_w = 0, g_rt_h = 0, g_screen_w = 0, g_screen_h = 0;
bool g_scale_auto = false;
float g_view_f = 1.0f;          // one of Lua's units in screen px (the UI scale, or a simulated screen)
double g_mouse_f = 0;           // worker: Lua units to one px of Windower's mouse event; 0: screen() was not given ui_w
float g_scale = 1.0f;
int g_window_type = 6;
std::uintptr_t g_last_device = 0;
char g_status[256] = "idle";
std::string g_ffxi;

// The back-buffer rule (1.2.0): the game ends a scene around every mid-frame Clear (the scene
// render target, effect targets, the shadow map, lens-flare occlusion tests), so the wrapper runs
// several times a frame and anything drawn before the last call is cleared. Draw only when the
// bound render target is the device's back buffer; when no call has had it bound for kBbFallbackMs,
// draw on every call (today's behaviour) until one has it again.
constexpr DWORD kBbFallbackMs = 500;
DWORD g_last_bb = 0;
bool g_bb_seen = false;                   // a call since start() (g_last_bb is set)
volatile bool g_fallback = false;

// Ticks, and tick deltas -> microseconds. Only deltas are ever converted: D3D8 puts the x87 FPU in
// 24-bit precision, so an absolute tick count as a double would be quantised to ~16 ms.
long long g_qpc_f = 1, g_qpc0 = 0;
long long qpc() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
double us_of(long long ticks) { return double(ticks) * g_qpc_us; }
double us_since(long long t0) { return us_of(qpc() - t0); }

// ---------------------------------------------------------------------------------------------
// Profiler (1.2.0): prof() returns these since the last prof() and resets them. Ticks, not us.
// ---------------------------------------------------------------------------------------------

struct RtSize { int w, h; unsigned long n; };
struct ProfRender {                        // render thread, under g_plock
    unsigned long calls, draws, calls_bb, calls_other, fallback_draws, bb_fallback_n, no_device;
    RtSize rt[8];
    unsigned long rt_more;
    long long t_draw, t_draw_max, t_skip;
    long long t_wait, t_wait_max;
    unsigned long waits_50;
    unsigned long batches, dps, verts, xform_builds;
    unsigned long uploads;
    long long t_upload_max;
    unsigned long reads;                   // files read on this thread (pixels the worker had not supplied)
    long long t_read, t_read_max;
    unsigned long wants;
    unsigned long held;                    // 1.2.1: holds attached (textures another module made, never decoded here)
    unsigned long capped, cell_fills;      // draws that left textures or cells for the next one; icons put on pages
    DWORD tid;
};
struct ProfWorker {                        // worker thread only
    long long t0;
    unsigned long layers, removes, layer_pos, pos_same, builds, cmds;
    long long t_layer, t_layer_max, t_build;
    unsigned long locks, waits_50;
    long long t_wait, t_wait_max, t_hold, t_hold_max;
    unsigned long reads;
    long long t_read, t_read_max;
    unsigned long tex_loads, holds, decodes;   // 1.2.1: pictures loaded, cache holds taken (no decode), decodes on this thread
    long long t_tex_load_max, t_decode, t_decode_max;
    std::size_t tex_read_max;              // 1.2.6: the most bytes one tex_load read on this thread (HOST-10)
    unsigned long font_opens;              // fonts opened (metrics and layout), and the longest
    long long t_font_max;
    DWORD tid;
};
ProfRender g_pr {};
ProfWorker g_pw {};

// The render thread's counters for one call, added under g_plock at its end.
struct CallProf {
    bool drawn = false, bb = false, fallback_draw = false, engaged = false, no_device = false;
    int rw = 0, rh = 0;
    long long t = 0, t_wait = 0;
    unsigned long uploads = 0, reads = 0, wants = 0, held = 0, cell_fills = 0;
    bool capped = false;
    long long t_upload_max = 0, t_read = 0, t_read_max = 0;
};
CallProf* g_call = nullptr;                // the render call in progress (render thread only)

void prof_render_add(CallProf const& c, unsigned long batches, unsigned long dps, unsigned long verts) {
    if (!g_lock_ready) return;
    EnterCriticalSection(&g_plock);
    ProfRender& p = g_pr;
    ++p.calls;
    p.tid = GetCurrentThreadId();
    if (c.no_device) ++p.no_device;
    if (c.bb) ++p.calls_bb; else if (!c.no_device) ++p.calls_other;
    if (c.engaged) ++p.bb_fallback_n;
    if (c.rw > 0) {
        int i = 0;
        while (i < 8 && p.rt[i].n && (p.rt[i].w != c.rw || p.rt[i].h != c.rh)) ++i;
        if (i < 8) { p.rt[i].w = c.rw; p.rt[i].h = c.rh; ++p.rt[i].n; } else ++p.rt_more;
    }
    if (c.drawn) {
        ++p.draws;
        if (c.fallback_draw) ++p.fallback_draws;
        p.t_draw += c.t;
        if (c.t > p.t_draw_max) p.t_draw_max = c.t;
        p.batches += batches;
        p.dps += dps;
        p.verts += verts;
    } else {
        p.t_skip += c.t;
    }
    p.t_wait += c.t_wait;
    if (c.t_wait > p.t_wait_max) p.t_wait_max = c.t_wait;
    if (us_of(c.t_wait) > 50) ++p.waits_50;
    p.uploads += c.uploads;
    if (c.t_upload_max > p.t_upload_max) p.t_upload_max = c.t_upload_max;
    p.reads += c.reads;
    p.t_read += c.t_read;
    if (c.t_read_max > p.t_read_max) p.t_read_max = c.t_read_max;
    p.wants += c.wants;
    p.held += c.held;
    if (c.capped) ++p.capped;
    p.cell_fills += c.cell_fills;
    LeaveCriticalSection(&g_plock);
}

// A file read on the render thread (pixels the worker had not supplied): timed and counted.
struct RenderRead {
    long long t0 = qpc();
    ~RenderRead() {
        if (!g_call) return;
        long long const t = qpc() - t0;
        ++g_call->reads;
        g_call->t_read += t;
        if (t > g_call->t_read_max) g_call->t_read_max = t;
    }
};
// A file read on the worker thread.
struct WorkerRead {
    long long t0 = qpc();
    ~WorkerRead() {
        long long const t = qpc() - t0;
        ++g_pw.reads;
        g_pw.t_read += t;
        if (t > g_pw.t_read_max) g_pw.t_read_max = t;
    }
};

// The worker's g_lock: how long it waited for the render thread, and how long it held the lock.
long long g_wlock_t1 = 0;
void wlock() {
    long long const t0 = qpc();
    lock();
    g_wlock_t1 = qpc();
    long long const w = g_wlock_t1 - t0;
    ++g_pw.locks;
    g_pw.t_wait += w;
    if (w > g_pw.t_wait_max) g_pw.t_wait_max = w;
    if (us_of(w) > 50) ++g_pw.waits_50;
    g_pw.tid = GetCurrentThreadId();
}
void wunlock() {
    long long const h = qpc() - g_wlock_t1;
    g_pw.t_hold += h;
    if (h > g_pw.t_hold_max) g_pw.t_hold_max = h;
    unlock();
}

// ---------------------------------------------------------------------------------------------
// The decode thread (1.2.1). A picture no module holds in the cache is decoded here, never on the Lua
// thread: stb_image plus the area-averaged fit took 6 ms for a typical map and up to 77 ms for a
// 2133 x 2133 one, inside handlers the game thread waits for. One thread at a time, started by the
// first job and gone as soon as the queue is empty. It takes a reference on this module
// (GetModuleHandleEx) and leaves with FreeLibraryAndExitThread, so a module unloaded without stop()
// stays mapped until the thread is out. It touches only g_qlock's state (the queue, the finished
// pixels, its counters): never g_lock, the store, the cache or a texture. The render thread moves
// finished pixels into the store at the top of its draw (drain_decodes); a picture whose job is not
// done is simply not drawn yet, as any texture before its upload. stop() cancels every job and waits
// for the thread.
//
// Item icons are cut here too, from a queue of their own that is served first: an icon takes
// microseconds (or one disk read), a picture milliseconds. The thread reads the icon DATs through its
// own open files, closed when it leaves. A cut that fails leaves the icon undrawn (prof icons_failed).
// ---------------------------------------------------------------------------------------------

struct DecodeJob {
    std::uint64_t id = 0;
    int handle = 0;
    std::string path;                     // read here when bytes is empty (a file over kReadAllBytes, or pixels asked again)
    std::vector<unsigned char> bytes;     // the file tex_load read and hashed
    int max_w = 0, max_h = 0;
    std::vector<FontPage> font;           // one page: its glyphs are drawn, there is no file
    std::list<struct DecodeDone> done;    // one, for the result: made with the job, so handing it over cannot fail
};
struct DecodeDone {
    std::uint64_t id = 0;
    int handle = 0;
    bool ok = false;
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    std::uint64_t hash = 0;               // 1.2.6: the file's hash when it was read here (the picture's cache key)
};
struct IconBatch {                        // the icons one Lua call asked for
    std::vector<IconJob> jobs;
    std::size_t next = 0;
    std::list<struct IconDone> done;      // one for each job from `next` on (queue_icons)
};
struct IconDone {
    IconJob job;
    bool ok = false;
    std::vector<uint32_t> px;
};

CRITICAL_SECTION g_qlock {};

// 1.2.5 (review HOST-1): a C++ exception (an allocation failing in a 32-bit client near its 2 GB)
// must never unwind into LuaCore or the game's EndScene frames, where it ends in std::terminate. Every
// Lua function, the draw callback and the cache create callbacks catch it at their edge. Whatever
// lock the throwing thread holds is left here (a critical section knows its owner), so the other
// threads are not deadlocked; the call returns nil plus a reason, or the frame is not drawn.
volatile LONG g_native_errors = 0;
#ifdef NUI_TEST_CLOCK                     // test (test_render "ex"): the driver makes one site throw once
extern "C" int __cdecl nui_test_throw(int site);
#define NUI_TEST_THROW(site) do { if (nui_test_throw(site)) throw std::bad_alloc(); } while (0)
extern "C" unsigned long __cdecl nui_test_decode_ms();     // 1.2.6 (test_render "tl"): a decode that takes long
extern "C" unsigned long __cdecl nui_test_icon_ms();       // an icon's cut that takes long
#else
#define NUI_TEST_THROW(site) ((void)0)
#endif
// 1.3.1 (review R2): the new Assets of start() and wintype() is owned until it is swapped in
#ifdef NUI_FAULT_LOAD_LEAKS               // self-test: one that throws while loading is never freed (before 1.3.1)
struct KeepAssets { void operator()(Assets*) const {} };
using AssetsPtr = std::unique_ptr<Assets, KeepAssets>;
#else
using AssetsPtr = std::unique_ptr<Assets>;
#endif
void leave_if_mine(CRITICAL_SECTION& cs) {
    HANDLE const me = reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(GetCurrentThreadId()));
    while (cs.OwningThread == me && cs.RecursionCount > 0) LeaveCriticalSection(&cs);
}
void leave_held_locks() {
#ifdef NUI_FAULT_NO_LOCK_LEAVE            // self-test: a throw leaves its locks held (before 1.2.5)
    return;
#endif
    if (!g_lock_ready) return;
    leave_if_mine(g_qlock);               // taken inside g_lock, so left first
    leave_if_mine(g_plock);
    leave_if_mine(g_lock);
}
std::list<DecodeJob> g_queue;             // g_qlock
std::list<DecodeDone> g_done;             // g_qlock
std::list<IconBatch> g_icon_queue;        // g_qlock: served before g_queue; no batch in it is empty
std::list<IconDone> g_icon_done;          // g_qlock
std::string g_icon_dir;                   // g_qlock: the install the queued icons are cut from
volatile LONG g_icon_jobs = 0;            // icons queued + being cut (also in g_jobs)
std::uint64_t g_inflight = 0;             // g_qlock: the job being decoded
bool g_inflight_cancel = false;           // g_qlock: its result is not wanted any more
bool g_thread_on = false;                 // g_qlock: a decode thread runs (or is being started)
volatile LONG g_jobs = 0;                 // queued + being decoded
LONG pictures_pending() {                 // the two are read one after the other, so never below 0
    LONG const icons = g_icon_jobs;
    return std::max(LONG(0), g_jobs - icons);
}
volatile LONG g_done_flag = 0;            // g_done is not empty
DWORD g_job_tid = 0;                      // the thread that queued the last job (the Lua thread)
std::uint64_t g_job_next = 0;             // worker: job ids, never reused (not even across stop/start)
std::vector<HANDLE> g_threads;            // worker: decode threads started and not yet seen gone
unsigned long g_dec_n = 0, g_dec_fail = 0, g_dec_cancel = 0;   // g_qlock: since the last prof()
unsigned long g_dec_font = 0;             // g_qlock: of those, font pages
long long g_dec_t = 0, g_dec_t_max = 0;
unsigned long g_cut_n = 0, g_cut_fail = 0;                     // g_qlock: icons, the same
long long g_cut_t = 0, g_cut_t_max = 0;

// The next icon cut and handed over; g_qlock held on the way in (an icon is queued), not on the way out.
void cut_one(IconDatReader& dat) {
    IconBatch& b = g_icon_queue.front();
    IconJob const job = b.jobs[b.next++];
    std::list<IconDone> one;              // the result, handed over without allocating
    one.splice(one.begin(), b.done, b.done.begin());
    std::list<IconBatch> spent;           // freed after the lock
    if (b.next == b.jobs.size()) spent.splice(spent.begin(), g_icon_queue, g_icon_queue.begin());
    if (!job.id) {                        // cancelled
        InterlockedDecrement(&g_jobs);
        InterlockedDecrement(&g_icon_jobs);
        LeaveCriticalSection(&g_qlock);
        return;
    }
    g_inflight = job.id;
    g_inflight_cancel = false;
    IconDone& d = one.front();
    d.job = job;
    std::string dir;
    try {                                 // nothing may escape a thread of the game's process
        dir = g_icon_dir;
    } catch (...) {
    }
    LeaveCriticalSection(&g_qlock);
#ifdef NUI_TEST_CLOCK
    if (unsigned long const ms = nui_test_icon_ms()) Sleep(ms);
#endif
    long long const t0 = qpc();
    try {
        NUI_TEST_THROW(6);
        d.px.resize(std::size_t(kIconCell) * kIconCell);
        d.ok = !dir.empty() && dat.read(dir, job.item, d.px.data());
    } catch (...) {
        d.ok = false;
    }
    if (!d.ok) std::vector<uint32_t>().swap(d.px);
    long long const t = qpc() - t0;
    bool const ok = d.ok;
    EnterCriticalSection(&g_qlock);
    g_inflight = 0;
    if (!g_inflight_cancel) {
        g_icon_done.splice(g_icon_done.end(), one);
        InterlockedExchange(&g_done_flag, 1);
    }
    ++g_cut_n;
    if (!ok) ++g_cut_fail;
    g_cut_t += t;
    if (t > g_cut_t_max) g_cut_t_max = t;
    InterlockedDecrement(&g_jobs);
    InterlockedDecrement(&g_icon_jobs);
    LeaveCriticalSection(&g_qlock);
}

// One job off the queue, decoded and handed over. false when the queue was empty (the thread is
// then marked gone in the same hold of g_qlock as the empty check, so a new job starts a new one).
bool decode_one(IconDatReader& dat) {
    std::list<DecodeJob> taken;
    EnterCriticalSection(&g_qlock);
#ifndef NUI_FAULT_ICON_AFTER_PICS         // self-test: icons wait for every queued picture
    if (!g_icon_queue.empty()) {
#else
    if (!g_icon_queue.empty() && g_queue.empty()) {
#endif
        cut_one(dat);
        return true;
    }
    if (g_queue.empty()) {
        g_thread_on = false;
        LeaveCriticalSection(&g_qlock);
        return false;
    }
    taken.splice(taken.begin(), g_queue, g_queue.begin());
    DecodeJob& job = taken.front();
    g_inflight = job.id;
    g_inflight_cancel = false;
    LeaveCriticalSection(&g_qlock);
#ifdef NUI_TEST_CLOCK
    if (unsigned long const ms = nui_test_decode_ms()) Sleep(ms);
#endif
    long long const t0 = qpc();
    DecodeDone& d = job.done.front();
    d.id = job.id;
    d.handle = job.handle;
    std::string err;
    try {                                 // nothing may escape a thread of the game's process
        if (!job.font.empty()) {
            d.w = job.font[0].w;
            d.h = job.font[0].h;
            NUI_TEST_THROW(22);
            d.ok = font_raster(job.font[0], d.px, err);
        } else if (job.bytes.empty()) {
            // read here: a file over kReadAllBytes (1.2.6, review HOST-10: hashed here, not on the Lua
            // thread) or pixels asked again; the hash names the picture in the cache
            std::vector<unsigned char> bytes;
            if (!job.path.empty() && read_file(job.path, bytes)) {
                d.hash = nc_fnv1a64(bytes.data(), bytes.size());
                d.ok = decode_image_mem(bytes.data(), bytes.size(), job.max_w, job.max_h, d.px, d.w, d.h, err);
            }
        } else {
            d.ok = decode_image_mem(job.bytes.data(), job.bytes.size(), job.max_w, job.max_h, d.px, d.w, d.h, err);
        }
    } catch (...) {
        d.ok = false;
        std::vector<uint32_t>().swap(d.px);
    }
    std::vector<unsigned char>().swap(job.bytes);
    long long const t = qpc() - t0;
    bool const ok = d.ok;
    EnterCriticalSection(&g_qlock);
    bool const keep = !g_inflight_cancel;
    g_inflight = 0;
    if (keep) {
        g_done.splice(g_done.end(), job.done);
        InterlockedExchange(&g_done_flag, 1);
    } else {
        ++g_dec_cancel;
    }
    ++g_dec_n;
    if (!job.font.empty()) ++g_dec_font;
    if (!ok) ++g_dec_fail;
    g_dec_t += t;
    if (t > g_dec_t_max) g_dec_t_max = t;
    InterlockedDecrement(&g_jobs);
    LeaveCriticalSection(&g_qlock);
    return true;                          // a cancelled result's pixels are freed here, on this thread
}

DWORD WINAPI decode_main(void* self) {
    {
        IconDatReader dat;                // its files are closed before the thread leaves
        while (decode_one(dat)) {}
    }
    if (self) FreeLibraryAndExitThread(static_cast<HMODULE>(self), 0);
    return 0;
}

// Worker: forget decode threads that are gone.
void prune_threads() {
    for (std::size_t i = 0; i < g_threads.size();) {
        if (WaitForSingleObject(g_threads[i], 0) == WAIT_OBJECT_0) {
            CloseHandle(g_threads[i]);
            g_threads[i] = g_threads.back();
            g_threads.pop_back();
        } else {
            ++i;
        }
    }
}

// Worker: waits (up to ms each) for every decode thread to be gone. -> true when none is left.
bool join_threads(DWORD ms) {
    for (HANDLE h : g_threads) WaitForSingleObject(h, ms);
    prune_threads();
    return g_threads.empty();
}

void start_decode_thread();

// Worker, no memory to queue a job its caller has noted: nobody will answer it, so whatever waits for it asks again
// (wait_for_pixels, IconPages::wants), as when its texture went with a device.
void lost_icon(IconJob const& j) {
    if (j.cell >= 0) {
        if (!g_pages || g_pages->cells[std::size_t(j.cell)].job != j.id) return;
        g_pages->cells[std::size_t(j.cell)].job = 0;
        g_pages->wants = true;
        return;
    }
    auto const it = g_store.icons.find(j.item);
    if (it != g_store.icons.end() && it->second.job == j.id) it->second.job = 0;
}
void lost_picture(int handle, std::uint64_t id) {
    auto const it = g_store.pics.find(handle);
    if (it != g_store.pics.end() && it->second.job == id) it->second.job = 0;
}

// Worker: icons to cut on the decode thread, one batch or none in `one`. Throws nothing, and nothing here
// allocates while it holds the lock, so no job is lost once the caller has noted it.
void queue_icons(std::list<IconBatch>& one) {
    if (one.empty() || one.front().jobs.empty()) return;
    LONG const n = LONG(one.front().jobs.size());
    try {
        NUI_TEST_THROW(8);
        one.front().done.resize(std::size_t(n));
    } catch (...) {
#ifdef NUI_FAULT_JOB_LOST                 // self-test: a job that could not be queued is waited for for ever
        throw;
#endif
        InterlockedIncrement(&g_native_errors);
        wlock();
        for (IconJob const& j : one.front().jobs) lost_icon(j);
        wunlock();
        return;
    }
    bool start = false;
    EnterCriticalSection(&g_qlock);
    g_icon_queue.splice(g_icon_queue.end(), one);
    InterlockedExchangeAdd(&g_jobs, n);
    InterlockedExchangeAdd(&g_icon_jobs, n);
    g_job_tid = GetCurrentThreadId();
    if (!g_thread_on) start = g_thread_on = true;
    LeaveCriticalSection(&g_qlock);
    if (start) start_decode_thread();
}

// Worker: icon cuts nobody waits for any more (scrolled past): queued, in progress, or done and not yet taken by a
// draw. While nothing is drawn (a minimised game) the done ones would otherwise pile up, 4 KB each.
void cancel_icons(std::vector<std::uint64_t>& ids) {
    if (ids.empty()) return;
    std::sort(ids.begin(), ids.end());
    std::list<IconDone> trash;            // freed after the lock
    EnterCriticalSection(&g_qlock);
    for (IconBatch& b : g_icon_queue)
        for (std::size_t i = b.next; i < b.jobs.size(); ++i)
            if (std::binary_search(ids.begin(), ids.end(), b.jobs[i].id)) b.jobs[i].id = 0;
#ifndef NUI_FAULT_ICON_DONE_KEPT          // self-test: a finished cut stays until the next draw
    if (std::binary_search(ids.begin(), ids.end(), g_inflight)) g_inflight_cancel = true;
    for (auto it = g_icon_done.begin(); it != g_icon_done.end();) {
        auto const at = it++;
        if (std::binary_search(ids.begin(), ids.end(), at->job.id)) trash.splice(trash.end(), g_icon_done, at);
    }
#endif
    LeaveCriticalSection(&g_qlock);
    ids.clear();
}

// Worker: a picture's decode, queued for the decode thread (started when none runs). Without a
// thread (CreateThread failed) it is decoded here, as before 1.2.1. Throws nothing (lost_picture).
void queue_decode(std::uint64_t id, int handle, std::string const& path, std::vector<unsigned char>&& bytes,
                  int max_w, int max_h, std::vector<FontPage> const& font = {}) {
    std::list<DecodeJob> one;
    try {
        NUI_TEST_THROW(7);
        one.emplace_back();
        DecodeJob& j = one.back();
        j.id = id;
        j.handle = handle;
        j.path = path;
        j.max_w = max_w;
        j.max_h = max_h;
        j.font = font;
        j.done.resize(1);
    } catch (...) {
#ifdef NUI_FAULT_JOB_LOST
        throw;
#endif
        InterlockedIncrement(&g_native_errors);
        wlock();
        lost_picture(handle, id);
        wunlock();
        return;
    }
    one.back().bytes.swap(bytes);
    bool start = false;
    EnterCriticalSection(&g_qlock);
    // a font page goes ahead of every picture: text is waiting for it
#ifndef NUI_FAULT_FONT_QUEUE_LAST         // self-test: behind the pictures already queued
    if (!one.back().font.empty()) g_queue.splice(g_queue.begin(), one);
    else
#endif
    g_queue.splice(g_queue.end(), one);
    InterlockedIncrement(&g_jobs);
    g_job_tid = GetCurrentThreadId();
    if (!g_thread_on) start = g_thread_on = true;
    LeaveCriticalSection(&g_qlock);
    if (start) start_decode_thread();
}

// Worker, g_thread_on just set: the thread for the queued work, or the work done here without one.
void start_decode_thread() {
#ifdef NUI_FAULT_ICON_LUA_READS           // self-test: icons cut on the Lua thread
    if (g_icon_jobs) {
        WorkerRead r;
        IconDatReader dat;
        while (decode_one(dat)) {}
        return;
    }
#endif
    prune_threads();
    HMODULE self = nullptr;
    HANDLE th = nullptr;
#ifndef NUI_FAULT_THREAD_NO_REF           // self-test: a thread that does not keep its module mapped
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCSTR>(&decode_main), &self))
        th = CreateThread(nullptr, 0, &decode_main, self, 0, nullptr);
#else
    th = CreateThread(nullptr, 0, &decode_main, nullptr, 0, nullptr);
#endif
    if (th) {
        try {
            g_threads.push_back(th);
        } catch (...) {                   // out of memory: it runs, and stop() does not wait for it
            CloseHandle(th);
        }
        return;
    }
    if (self) FreeLibrary(self);
    IconDatReader dat;
    while (decode_one(dat)) {}            // no thread: decode here
}

// Worker, inside wlock: the decode of `id` is not wanted (its picture was freed). What it took is
// moved to the trash vectors, freed by the caller after unlocking (here when they cannot grow). Throws nothing.
void cancel_decode(std::uint64_t id, std::vector<DecodeJob>& trash, std::vector<DecodeDone>& trash_done) {
    if (!id) return;
    EnterCriticalSection(&g_qlock);
    for (auto it = g_queue.begin(); it != g_queue.end(); ++it) {
        if (it->id != id) continue;
        try { trash.push_back(std::move(*it)); } catch (...) {}
        g_queue.erase(it);
        InterlockedDecrement(&g_jobs);
        ++g_dec_cancel;
        break;
    }
    if (g_inflight == id) g_inflight_cancel = true;
    for (auto it = g_done.begin(); it != g_done.end(); ++it) {
        if (it->id != id) continue;
        try { trash_done.push_back(std::move(*it)); } catch (...) {}
        g_done.erase(it);
        ++g_dec_cancel;
        break;
    }
    LeaveCriticalSection(&g_qlock);
}

// Render thread, g_lock held, top of a draw: finished pixels into their pictures. A result whose
// picture is gone or now waits for another job is dropped.
void drain_decodes() {
    if (!g_done_flag) return;
    std::list<DecodeDone> got;
    std::list<IconDone> icons;
    EnterCriticalSection(&g_qlock);
    got.swap(g_done);
    icons.swap(g_icon_done);
    InterlockedExchange(&g_done_flag, 0);
    LeaveCriticalSection(&g_qlock);
    for (IconDone& d : icons) {
        if (d.job.cell >= 0) {
            if (g_pages) g_pages->arrived(d.job.cell, d.job.id, d.ok, d.px);
            continue;
        }
        auto it = g_store.icons.find(d.job.item);
        if (it == g_store.icons.end() || it->second.job != d.job.id) continue;
        it->second.job = 0;
        if (d.ok) it->second.px.swap(d.px);
        else it->second.bad = true;       // not drawn (prof: icons_failed)
    }
    for (DecodeDone& d : got) {
        auto it = g_store.pics.find(d.handle);
        if (it == g_store.pics.end() || it->second.job != d.id) continue;
        Picture& p = it->second;
        p.job = 0;
        if (d.ok && d.w == p.w && d.h == p.h && (p.hash || d.hash)) {
            p.px.swap(d.px);
            if (!p.hash) p.hash = d.hash;     // 1.2.6: a file hashed on the decode thread
        } else {
            p.bad = true;                     // never drawn (prof: decode_failed)
        }
    }
}

// Offline harnesses draw their frames on the Lua thread itself; in game the render thread is never
// the Lua thread. Such a draw first lets this module's decodes finish (and their threads leave), so
// a frame drawn right after tex_load shows the picture exactly as when tex_load decoded it (QA frames
// do not move; a FreeLibrary right after a frame unloads at once). Such a harness must not draw between a
// FreeLibrary without stop() and the end of the decode: the thread waited for here then holds the last reference, and
// the module would go inside its own draw. In game nothing is waited for: the draw is never on the Lua thread.
void finish_decodes_on_lua_thread() {
#ifdef NUI_FAULT_NO_LUA_WAIT              // self-test: an offline frame drawn before the decode finished
    return;
#endif
    if (GetCurrentThreadId() != g_job_tid) return;     // g_threads is the Lua thread's: only it reads it
    if (g_threads.empty() && !g_jobs) return;
    join_threads(30000);
}

// Render thread, g_lock held: a hold the Lua thread took (nc_hold: a texture another module made),
// attached as this handle's texture. false when the device changed since (the ref is given back and
// the handle is made the usual way).
bool attach_held(int handle, NcRef& held) {
    NcRef r = held;
    held = NcRef {nullptr, -1, 0, 0, 0, 0};
    if (!r.obj) return false;
    if (LONG(r.gen) != nc_gen()) {
        nc_release(r);
        return false;
    }
    g_be.attach(handle, r);
    g_want.erase(handle);
    ++g_uploads;
    ++g_hits;
    if (g_call) ++g_call->held;
    return true;
}

void release_textures() {
    g_be.release();
    g_be.dev = nullptr;
    g_failed.clear();
    for (int i = 0; g_pages && i < kMaxPages; ++i) g_pages->lost(i);
}

// ---------------------------------------------------------------------------------------------
// The shared texture cache (cache.hpp): keys, "does a module hold it already", create callbacks
// ---------------------------------------------------------------------------------------------

bool have_picture(Picture const& p) { return !p.own && nc_has(key_of(p)); }
bool have_icon(int id, std::uint64_t install) { return nc_has(icon_key(id, install)); }

// The calls of the create callbacks below, counted: every one makes a texture, or tries to.
unsigned g_create_calls = 0;              // render thread

// Create callbacks: render thread, inside nc_acquire (outside the cache's lock), g_lock held. The
// pixels are normally there (decoded by the worker); reading them here is the fallback, counted.
void* create_atlas_body(void* device, NcKey const* key, NcMade* made) {
    NUI_TEST_THROW(4);
    std::vector<uint32_t> const* px = g_assets ? &g_assets->atlas : nullptr;
    Assets again;
    if (!px || px->empty()) {
        // not decoded at start (a module held it then) or dropped since, and the worker did not
        // supply it in time: read the game's art again here
        RenderRead r;
        if (!again.load(g_ffxi, int(key->a), 39542, true, g_assets)) return nullptr;
        px = &again.atlas;
    }
    IDirect3DTexture8* t = create_texture(static_cast<IDirect3DDevice8*>(device), px->data(), kAtlasW, kAtlasH);
    if (t) *made = NcMade {kAtlasW, kAtlasH, std::uint32_t(kAtlasW) * kAtlasH * 4};
    return t;
}

// Pixels the worker or the decode thread supplied are uploaded where they are, not copied first (review
// REND-12: a copy doubled the picture's memory on the render thread); only a read here makes a vector.
void* create_picture_body(void* ctx, void* device, NcMade* made) {
    NUI_TEST_THROW(3);
    std::vector<uint32_t> px;
    uint32_t const* src = nullptr;
    int w = 0, h = 0;
    int const handle = int(reinterpret_cast<std::intptr_t>(ctx));
    auto it = g_store.pics.find(handle);
    if (it == g_store.pics.end()) return nullptr;
    if (!it->second.px.empty() && it->second.px.size() == std::size_t(it->second.w) * std::size_t(it->second.h)) {
        src = it->second.px.data();
        w = it->second.w;
        h = it->second.h;
    } else {
        RenderRead r;
#ifdef NUI_FAULT_FONT_RENDER_RASTER       // self-test: GDI on the render thread
        std::string err;
        w = it->second.w;
        h = it->second.h;
        if (!it->second.font.empty()) font_raster(it->second.font[0], px, err);
        else
#endif
        if (!g_store.picture_pixels(handle, px, w, h)) return nullptr;
        src = px.data();
    }
    IDirect3DTexture8* t = create_texture(static_cast<IDirect3DDevice8*>(device), src, w, h);
    if (t) *made = NcMade {std::uint16_t(w), std::uint16_t(h), std::uint32_t(w) * h * 4};
    return t;
}

void* create_icon_body(void* ctx, void* device, NcMade* made) {
    std::vector<uint32_t> px;
    uint32_t const* src = nullptr;
    int const id = int(reinterpret_cast<std::intptr_t>(ctx));
    auto it = g_store.icons.find(id);
    if (it != g_store.icons.end() && it->second.px.size() == std::size_t(kIconCell) * kIconCell) {
        src = it->second.px.data();
    } else {
        RenderRead r;
        if (!g_store.icon_pixels(id, px)) return nullptr;
        src = px.data();
    }
    IDirect3DTexture8* t = create_texture(static_cast<IDirect3DDevice8*>(device), src, kIconCell, kIconCell);
    if (t) *made = NcMade {kIconCell, kIconCell, kIconCell * kIconCell * 4};
    return t;
}

// 1.2.5: an exception never leaves a create callback: it would unwind through nc_acquire and leave
// the entry being created, with this module's spin held (review HOST-1). Null = not made.
void* __cdecl create_atlas(void*, void* device, NcKey const* key, NcMade* made) {
    try { return create_atlas_body(device, key, made); } catch (...) { InterlockedIncrement(&g_native_errors); return nullptr; }
}
void* __cdecl create_picture(void* ctx, void* device, NcKey const*, NcMade* made) {
    ++g_create_calls;
#ifdef NUI_FAULT_CREATE_THROWS_THROUGH    // self-test: an exception leaves the create callback (before 1.2.5)
    return create_picture_body(ctx, device, made);
#endif
    try { return create_picture_body(ctx, device, made); } catch (...) { InterlockedIncrement(&g_native_errors); return nullptr; }
}
void* __cdecl create_icon(void* ctx, void* device, NcKey const*, NcMade* made) {
    ++g_create_calls;
    try { return create_icon_body(ctx, device, made); } catch (...) { InterlockedIncrement(&g_native_errors); return nullptr; }
}
// a page of icons, transparent (pages.hpp)
void* __cdecl create_page(void*, void* device, NcKey const*, NcMade* made) {
    ++g_create_calls;
    try {
        std::vector<uint32_t> const none(std::size_t(kPagePx) * kPagePx, 0u);
        IDirect3DTexture8* t = create_texture(static_cast<IDirect3DDevice8*>(device), none.data(), kPagePx, kPagePx);
        if (t) *made = NcMade {kPagePx, kPagePx, std::uint32_t(kPagePx) * kPagePx * 4};
        return t;
    } catch (...) {
        InterlockedIncrement(&g_native_errors);
        return nullptr;
    }
}

// A font page another module made is drawn with this module's glyph table, so it must at least be of this
// table's size (the key says it is; this is the net under it).
bool page_fits(Picture const& p, NcRef const& ref) {
#ifdef NUI_FAULT_FONT_TRUST_HIT           // self-test: whatever the cache holds is drawn
    return true;
#endif
    return ref.w == p.w && ref.h == p.h;
}

// The texture for a handle, from the cache (render thread, g_lock held).
NcResult acquire(IDirect3DDevice8* dev, int handle) {
    NcKey key;
    nc_create_fn fn = nullptr;
    void* ctx = nullptr;
    char label[32];
    Picture* page = nullptr;              // a font's page
    if (handle == kTexAtlas) {
        key = atlas_key(g_window_type, g_store.install);
        fn = &create_atlas;
        std::snprintf(label, sizeof(label), "atlas t%d", g_window_type);
    } else if (is_icon_handle(handle)) {
        int const id = icon_of(handle);
        key = icon_key(id, g_store.install);
        fn = &create_icon;
        ctx = reinterpret_cast<void*>(std::intptr_t(id));
        std::snprintf(label, sizeof(label), "icon %d", id);
    } else {
        auto it = g_store.pics.find(handle);
        if (it == g_store.pics.end()) return NC_FAILED;
        key = key_of(it->second);
        fn = &create_picture;
        page = it->second.font.empty() ? nullptr : &it->second;
        ctx = reinterpret_cast<void*>(std::intptr_t(handle));
        std::snprintf(label, sizeof(label), "pic %08lx%08lx", (unsigned long)(it->second.hash >> 32),
                      (unsigned long)it->second.hash);
    }
    NcRef ref;
    long long const t0 = qpc();
    NcResult r = page && page->own ? nc_detail::make_private(nc_detail::local(), key, dev, fn, ctx, &ref)
                                   : nc_acquire(key, dev, fn, ctx, label, NC_RENDER, &ref);
    if (r == NC_HIT && page && !page_fits(*page, ref)) {
        nc_release(ref);                  // another table's page under this key: from now on one of our own
        page->own = true;
        r = NC_BUSY;
    }
    if (r == NC_HIT || r == NC_CREATED || r == NC_PRIVATE) {
        g_be.attach(handle, ref);
        if (handle == kTexAtlas) {
            if (g_assets) std::vector<uint32_t>().swap(g_assets->atlas);
        } else {
            g_store.made(handle);
        }
        g_want.erase(handle);
        ++g_uploads;
        if (r == NC_HIT) ++g_hits;
        else if (r == NC_CREATED) ++g_creates;
        else ++g_privates;
        if (r != NC_HIT && g_call) {
            long long const t = qpc() - t0;
            ++g_call->uploads;
            if (t > g_call->t_upload_max) g_call->t_upload_max = t;
        }
    } else if (r == NC_BUSY) {
        ++g_busy;
    } else {
        g_failed[handle] = NUICACHE_NOW() + NUICACHE_BACKOFF_MS;
    }
    return r;
}

// Render thread, g_lock held: true when the texture's pixels are not here and no module holds it
// in the cache, i.e. making it now would read a file on this thread. The worker is asked for them
// (service_wants, on its next call into the module) and the texture waits; after kWantWaitMs
// without them it is made here after all (the read is counted in prof().reads_render).
bool wait_for_pixels(int handle) {
    DWORD const now = NUICACHE_NOW();
    bool missing = false;
    if (handle == kTexAtlas) {
        missing = (!g_assets || g_assets->atlas.empty()) && !nc_has(atlas_key(g_window_type, g_store.install));
    } else if (is_icon_handle(handle)) {
        auto it = g_store.icons.find(icon_of(handle));
        if (it != g_store.icons.end() && (it->second.job || it->second.bad)) return true;   // the decode thread's
        missing = it != g_store.icons.end() && it->second.exists && it->second.px.empty() &&
                  !nc_has(icon_key(icon_of(handle), g_store.install));
    } else {
        auto it = g_store.pics.find(handle);
        if (it != g_store.pics.end() && (it->second.job || it->second.bad)) return true;   // 1.2.1: the decode thread's
        missing = it != g_store.pics.end() && it->second.px.empty() && !have_picture(it->second);
    }
#ifdef NUI_FAULT_RENDER_READS             // self-test: a render thread that reads what it lacks itself
    missing = false;
#endif
    if (!missing) return false;
    auto w = g_want.find(handle);
    if (w == g_want.end()) {
        g_want[handle] = now;
        InterlockedExchange(&g_want_flag, 1);
        if (g_call) ++g_call->wants;
        return true;
    }
#ifndef NUI_FAULT_FONT_RENDER_RASTER
    // a font's page is never made here, however long the worker takes: no GDI on the render thread
    if (handle != kTexAtlas && !is_icon_handle(handle) && !g_store.pics[handle].font.empty()) return true;
#endif
    return LONG(now - w->second) < LONG(kWantWaitMs);
}

// What one draw may make: a first look at a bag must not cost the game one long frame. The rest is
// made in the next draws, and what has no texture yet is not drawn. One texture may always be made,
// so a picture above the byte limit still comes. The atlas is not counted: nothing draws without it.
// A draw on the Lua thread (offline harnesses) has no limit, so its frame is complete.
constexpr int kDrawTextures = 16;
constexpr std::size_t kDrawBytes = 4u << 20;
constexpr double kDrawUs = 2000;
constexpr int kDrawFills = 64;            // icons put on pages
constexpr int kDrawLookups = 64;          // once spent: how many of the rest are looked for in the cache (about 1 us each)
struct DrawBudget {
    bool limited = false, spent = false;  // spent: something was left for the next draw
    int made = 0, fills = 0, lookups = 0;
    std::size_t bytes = 0;
    long long t = 0;
    bool allows(std::size_t size) const {
        if (!limited) return true;
#ifndef NUI_FAULT_CAP_STARVES             // self-test: nothing over the byte limit is ever made
        if (made == 0) return true;
#endif
        return made < kDrawTextures && bytes + size <= kDrawBytes && us_of(t) < kDrawUs;
    }
    void add(std::size_t size, long long ticks) { ++made; bytes += size; t += ticks; }
    bool late(long long since) const {    // the time is used up, with what was begun at `since`
#ifdef NUI_FAULT_PAGE_NO_TIME             // self-test: the icon pages' work is only counted, not timed
        (void)since;
        return false;
#endif
        return limited && us_of(t + qpc() - since) >= kDrawUs;
    }
};

std::size_t texture_bytes(int handle) {
    if (is_icon_handle(handle)) return std::size_t(kIconCell) * kIconCell * 4;
    auto const it = g_store.pics.find(handle);
    return it == g_store.pics.end() ? 0 : std::size_t(it->second.w) * std::size_t(it->second.h) * 4;
}
bool in_cache(int handle) {
    if (is_icon_handle(handle)) return have_icon(icon_of(handle), g_store.install);
    auto const it = g_store.pics.find(handle);
    return it != g_store.pics.end() && have_picture(it->second);
}

void ensure(IDirect3DDevice8* dev, int handle, DWORD now, DrawBudget& budget) {
    if (g_be.has(handle)) return;
    auto f = g_failed.find(handle);
    if (f != g_failed.end()) {
        if (LONG(now - f->second) < 0) return;
        g_failed.erase(f);
    }
    if (handle >= 2 && !is_icon_handle(handle)) {          // 1.2.1: a picture tex_load found held: no pixels needed
        auto it = g_store.pics.find(handle);
        if (it != g_store.pics.end() && it->second.held.obj && attach_held(handle, it->second.held)) return;
    }
    if (wait_for_pixels(handle)) return;
    std::size_t const size = texture_bytes(handle);
    if (!budget.allows(size) && (budget.lookups++ >= kDrawLookups || !in_cache(handle))) {
        budget.spent = true;
        return;
    }
    unsigned const calls = g_create_calls;
    long long const t0 = qpc();
    acquire(dev, handle);
    if (g_create_calls != calls) budget.add(size, qpc() - t0);     // a texture from the cache costs nothing
}

// Render thread, g_lock held: the icon pages as this draw needs them (pages.hpp). A page nothing draws
// from any more goes; a page some layer draws from is made; cells given to another icon are cleared, all
// of them, before anything is drawn; then the icons cut since are filled in.
void draw_pages(IDirect3DDevice8* dev, DWORD now, DrawBudget& budget) {
    IconPages& P = *g_pages;
    if (P.wants) {                        // icons whose page went with its device: cut again, as wait_for_pixels asks
        if (!P.want_asked) {
            P.want_asked = true;
            P.want_since = now;
            InterlockedExchange(&g_want_flag, 1);
            if (g_call) ++g_call->wants;
        } else if (LONG(now - P.want_since) >= LONG(kWantWaitMs)) {
            int n = 0;                    // no call into this module for a second: cut here, some each draw,
            bool left = false;            // one at least
            long long const t0 = qpc();
            std::vector<uint32_t> px;
            for (int i = 0; i < kAllCells; ++i) {
                IconPages::Cell& c = P.cells[std::size_t(i)];
                if (!c.refs || c.state != IconPages::kWanted || c.job) continue;
                if (n >= kDrawFills || (n && budget.late(t0))) { left = budget.spent = true; break; }
                RenderRead r;
#ifdef NUI_TEST_CLOCK
                if (unsigned long const ms = nui_test_icon_ms()) Sleep(ms);
#endif
                px.resize(std::size_t(kIconCell) * kIconCell);
                bool const got = item_icon(g_store.ffxi, c.id, px.data());
                c.job = 1;                // answered at once
                P.arrived(i, 1, got, px);
                ++n;
            }
            budget.t += qpc() - t0;
            if (!left) P.wants = P.want_asked = false;
        }
    }
    for (int i = 0; i < kMaxPages; ++i) {
        IconPages::Page& pg = P.page[i];
        int const h = page_handle(i);
        if (P.idle(i, now)) {
            g_be.drop(h);
            P.give_back(i);
        }
        if (!g_be.has(h)) {
            if (!pg.drawn) continue;
            auto const f = g_failed.find(h);
            if (f != g_failed.end() && LONG(now - f->second) < 0) continue;
            std::size_t const size = std::size_t(kPagePx) * kPagePx * 4;
            if (!budget.allows(size)) { budget.spent = true; continue; }
            NcRef ref;
            long long const t0 = qpc();
            NcResult const r = nc_detail::make_private(nc_detail::local(), NcKey {}, dev, &create_page, nullptr, &ref);
            long long const t = qpc() - t0;
            budget.add(size, t);
            if (r != NC_PRIVATE) {
                g_failed[h] = now + NUICACHE_BACKOFF_MS;
                continue;
            }
            g_failed.erase(h);
            g_be.attach(h, ref);
            ++g_uploads;
            ++g_privates;
            if (g_call) {
                ++g_call->uploads;
                if (t > g_call->t_upload_max) g_call->t_upload_max = t;
            }
            P.lost(i);                    // a new page is blank
            pg.work = true;
        }
        if (!pg.work) continue;
        IDirect3DTexture8* const t = g_be.get(h);
        bool ok = true, more = false;
        long long const t0 = qpc();
        // These cannot wait for the next draw: a cell would show its former icon. Neighbours in a row go at once.
        for (int c = i * kPageCells; c < (i + 1) * kPageCells && ok;) {
            int run = 0;
            while (run < kPageCols - (c % kPageCells) % kPageCols && P.cells[std::size_t(c + run)].clear) ++run;
            if (run == 0) { ++c; continue; }
            ok = write_texture(t, cell_x(c), cell_y(c), run * kCellPx, kCellPx, nullptr);
            for (int k = 0; k < run && ok; ++k) P.cells[std::size_t(c + k)].clear = false;
            c += run;
        }
        bool full = false;
        for (int c = i * kPageCells; c < (i + 1) * kPageCells && ok && !full; ++c) {
            IconPages::Cell& k = P.cells[std::size_t(c)];
            if (k.state != IconPages::kReady) continue;
#ifndef NUI_FAULT_NO_FILL_CAP             // self-test: every icon that has arrived in one draw
            if (budget.limited && (budget.fills >= kDrawFills || (budget.fills && budget.late(t0)))) { more = full = budget.spent = true; continue; }
#endif
            uint32_t cell[kCellPx * kCellPx];
            cell_pixels(k.px.data(), cell);
            ok = write_texture(t, cell_x(c), cell_y(c), kCellPx, kCellPx, cell);
            if (!ok) continue;
            k.state = IconPages::kFilled;
            std::vector<uint32_t>().swap(k.px);
            ++budget.fills;
            if (g_call) ++g_call->cell_fills;
        }
        budget.t += qpc() - t0;
        pg.work = more;
        if (!ok) {                        // the page cannot be written: never draw what it still shows
            g_be.drop(h);
            P.lost(i);
            g_failed[h] = now + NUICACHE_BACKOFF_MS;
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Worker side: icons, pixels the render thread asked for, layer builds
// ---------------------------------------------------------------------------------------------

// Worker. Whether the item has an icon: its id and the size of its DAT say so, no pixel is read.
bool known_icon(int id) {
    if (id <= 0 || id > 65535 || g_store.ffxi.empty()) return false;
    auto it = g_store.icons.find(id);
    return it != g_store.icons.end() && !it->second.unsure ? it->second.exists : g_store.icon_in_dat(id);
}

// Worker: the icon cuts of one call, and the jobs it made pointless (cancel_icons).
std::uint64_t new_job(std::list<IconBatch>& one, int id) {
    if (one.empty()) one.emplace_back();
    one.front().jobs.push_back(IconJob {++g_job_next, id, -1});
    return g_job_next;
}
std::vector<std::uint64_t> g_icon_cancel;

// Worker, before a layer with these icon ids is built and swapped in: every id is known to the
// store (so the build only looks ids up), and an icon that is about to be drawn, and has no texture and
// no pixels, is cut on the decode thread (4 KB, dropped once its texture exists: from the cache or made
// from them, never from a file read on the render thread). The layer does not wait: an icon is drawn
// from the first frame after its cut.
void prefill_icons(std::vector<int> const& ids) {
    struct Learn { int id; bool exists, unsure; };
    std::vector<Learn> learn;
    std::vector<std::pair<int, std::uint64_t>> cut;
    std::list<IconBatch> one;
    for (int id : ids) {
        if (id <= 0 || id > 65535 || g_store.ffxi.empty()) continue;
        auto it = g_store.icons.find(id);
        if (it == g_store.icons.end() || it->second.unsure) {
            bool unsure = false;
            bool const exists = g_store.icon_in_dat(id, &unsure);
            learn.push_back(Learn {id, exists, unsure});
            if (exists) cut.emplace_back(id, new_job(one, id));
            continue;
        }
#ifndef NUI_FAULT_RENDER_READS
        if (!it->second.exists || g_icon_refs.count(id)) continue;   // drawn: the render thread's
        if (it->second.px.empty() && !it->second.job) cut.emplace_back(id, new_job(one, id));
#endif
    }
    if (learn.empty() && cut.empty()) return;
    wlock();
    for (Learn const& l : learn) {
        Icon& ic = g_store.icons[l.id];
        if (l.exists && g_icon_refs.count(l.id)) g_icons.insert(l.id);      // a layer has it since before it was known
        ic.exists = l.exists;             // after what can throw: else it would never be asked for again
        ic.unsure = l.unsure;
    }
    for (auto const& c : cut) {
        Icon& ic = g_store.icons[c.first];
        ic.bad = false;
        ic.job = c.second;
    }
    wunlock();
    queue_icons(one);
}

// Worker, before a layer is built, with pages: its icons that get a cell go from L.icons to L.places.
void plan_icons(Layer& L, PagePlan& plan) {
    if (g_pages->any_gone) {              // set by the render thread; only this thread clears it
        wlock();
        g_pages->close_gone();
        wunlock();
    }
    std::vector<int> have, rest;
    for (int id : L.icons) (id > 0 && id <= 65535 && g_store.icon_in_dat(id) ? have : rest).push_back(id);
    g_pages->plan(have, plan);
    L.places = plan.places;
    rest.insert(rest.end(), plan.over.begin(), plan.over.end());
    std::sort(rest.begin(), rest.end());
    L.icons.swap(rest);
}

// Worker, g_lock held: a layer's icon ids went from `was` to `now` (both sorted, unique).
void icons_changed(std::vector<int> const& was, std::vector<int> const& now) {
    std::vector<int> added, gone;
    std::set_difference(now.begin(), now.end(), was.begin(), was.end(), std::back_inserter(added));
    std::set_difference(was.begin(), was.end(), now.begin(), now.end(), std::back_inserter(gone));
    for (int id : added)
        if (++g_icon_refs[id] == 1) {
            auto it = g_store.icons.find(id);
            if (it != g_store.icons.end() && it->second.exists) g_icons.insert(id);
        }
    for (int id : gone) {
        auto r = g_icon_refs.find(id);
        if (r == g_icon_refs.end() || --r->second > 0) continue;
        // nothing draws it: its texture goes back to the cache (another module, or this one within
        // the grace time, finds it there) and its pixels are dropped
        g_icon_refs.erase(r);
        g_icons.erase(id);
        g_be.drop(icon_handle(id));
        g_want.erase(icon_handle(id));
        g_failed.erase(icon_handle(id));
        auto it = g_store.icons.find(id);
        if (it == g_store.icons.end()) continue;
        std::vector<uint32_t>().swap(it->second.px);
        if (it->second.job) g_icon_cancel.push_back(it->second.job);
        it->second.job = 0;
        it->second.bad = false;           // drawn again: tried again
    }
}

std::vector<int> icon_ids(std::vector<Cmd> const& cmds) {
    std::set<int> ids;
    ops_icons(cmds, ids);
    return std::vector<int>(ids.begin(), ids.end());
}

void fonts_follow(int again = 0);         // below, with the fonts

// Worker: pixels the render thread asked for (wait_for_pixels), read here and handed over.
void service_wants() {
    if (!g_want_flag) return;
    fonts_follow();                       // or the render target's size changed
    std::vector<int> hs;
    wlock();
    for (auto const& kv : g_want) hs.push_back(kv.first);
    wunlock();
    int const type = g_window_type;
    std::vector<uint32_t> atlas;
    std::vector<int> pics, icons;         // 1.2.1: pictures go to the decode thread, and so do icons
    for (int h : hs) {
        if (h == kTexAtlas) {
            Assets a;
            WorkerRead r;
            if (!g_ffxi.empty() && a.load(g_ffxi, type, 39542, true, g_assets)) atlas.swap(a.atlas);
            continue;
        }
        (is_icon_handle(h) ? icons : pics).push_back(h);
    }
    std::vector<DecodeJob> jobs;
    std::list<IconBatch> cuts(1);
    cuts.front().jobs.reserve(icons.size() + std::size_t(g_pages ? g_pages->drawn : 0));
    wlock();
    for (int h : hs) {
        g_want.erase(h);
        g_failed.erase(h);
    }
    for (int h : pics) {
        auto it = g_store.pics.find(h);
        if (it == g_store.pics.end() || !it->second.px.empty() || it->second.job || it->second.bad ||
            (it->second.path.empty() && it->second.font.empty()))
            continue;
        DecodeJob j;
        j.id = ++g_job_next;
        j.handle = h;
        j.path = it->second.path;
        j.max_w = it->second.max_w;
        j.max_h = it->second.max_h;
        j.font = it->second.font;
        jobs.push_back(std::move(j));
    }
    for (DecodeJob const& j : jobs) g_store.pics[j.handle].job = j.id;     // noted once nothing more is allocated
    if (!atlas.empty() && g_assets && g_window_type == type && g_assets->atlas.empty()) g_assets->atlas.swap(atlas);
    for (int h : icons) {
        auto it = g_store.icons.find(icon_of(h));
        if (it == g_store.icons.end() || !it->second.px.empty() || it->second.job || it->second.bad || !g_icons.count(icon_of(h))) continue;
        it->second.job = new_job(cuts, icon_of(h));
    }
    if (g_pages) g_pages->wanted(cuts.front().jobs, g_job_next);
    if (g_want.empty()) InterlockedExchange(&g_want_flag, 0);
    wunlock();
    queue_icons(cuts);
    for (DecodeJob& j : jobs) queue_decode(j.id, j.handle, j.path, std::move(j.bytes), j.max_w, j.max_h, j.font);
}

// Builds a layer's quads from its commands into out (worker, no lock: reads only worker-owned state
// and the store's ids, which prefill_icons made known).
std::map<int, FontFace> g_fonts;          // worker: font handle -> the font at the scale drawn in now
void build_layer(Layer const& L, DrawList& out, Assets const& assets, std::map<int, FontFace> const& fonts = g_fonts,
                 std::vector<Rect>* extents = nullptr) {
    long long const t0 = qpc();
    out.clear(L.has_clip ? Rect {L.clip.x0 + L.ox, L.clip.y0 + L.oy, L.clip.x1 + L.ox, L.clip.y1 + L.oy}
                         : Rect {-1e9f, -1e9f, 1e9f, 1e9f});
    out.ox = L.ox;
    out.oy = L.oy;
    Ui ui {assets, out, &fonts};
    g_store.places = &L.places;
    g_pw.cmds += static_cast<unsigned long>(ops_replay(ui, L.cmds, &g_store, &have_icon, extents));
    g_store.places = nullptr;
    ++g_pw.builds;
    g_pw.t_build += qpc() - t0;
}

// ---------------------------------------------------------------------------------------------
// System fonts (host.hpp font()). A font's page of glyphs is a picture of the store under the font's own handle: held
// from the cache, or drawn on the decode thread, then uploaded like any picture. The font itself (g_fonts: names,
// metrics, glyph tables) belongs to the worker. Pages are made for the size they are drawn at, so a change of scale
// makes new ones: at once in screen(), and on the next call into the module when the render thread
// finds a render target of another size (fonts_target raises the want flag, service_wants comes here).
// ---------------------------------------------------------------------------------------------

float g_font_f = 0, g_font_S = 0;         // the scales g_fonts is made for (worker, written under g_lock); S 0: no font
int g_font_rt = 0;                        // g_lock: the render target's width that S comes from
int g_font_rt_next = 0, g_font_rt_seen = 0;   // render thread: another width, and for how many draws in a row

// g_lock held: target px per Lua unit on a target of this width
float scale_for(int rt_w) {
    return ((g_scale_auto && g_screen_w > 0 && rt_w > 0) ? float(rt_w) / float(g_screen_w) : 1.0f) * g_view_f;
}
bool same_scale(float a, float b) { return std::fabs(a - b) <= 1e-6f * std::fabs(b); }

// Render thread, g_lock held, in a draw: does the target's size still fit the fonts? The back buffer's counts at once.
// While draws go to every target (the fallback) sizes alternate within a frame: only one that stays counts then.
void fonts_target(bool back_buffer) {
    if (g_rt_w == g_font_rt) {
        g_font_rt_seen = 0;
    } else {
        g_font_rt_seen = g_rt_w == g_font_rt_next ? g_font_rt_seen + 1 : 1;
        g_font_rt_next = g_rt_w;
        if (back_buffer || g_font_rt_seen >= 30) g_font_rt = g_rt_w;
    }
#ifndef NUI_FAULT_FONT_NO_FOLLOW          // self-test: pages stay at the size Lua knew
    if (g_font_S > 0 && !same_scale(scale_for(g_font_rt), g_font_S)) InterlockedExchange(&g_want_flag, 1);
#endif
}

// Pictures not in the store yet, or just taken out of it: their holds are given back however the call ends.
struct LoosePics {
    std::map<int, Picture> pics;
    ~LoosePics() { for (auto& kv : pics) nc_release(kv.second.held); }
};

// Worker: a page as a picture: held when a module has it in the cache, else with the id of its job (to be queued).
void page_picture(FontPage const& page, Picture& p) {
    p.font.assign(1, page);
    p.w = page.w;
    p.h = page.h;
    p.hash = page.key.hash;
    p.tried = std::uint32_t(NUICACHE_NOW());
    if (nc_hold(page.key, &p.held) == NC_HIT) {
        if (page_fits(p, p.held)) { ++g_pw.holds; return; }
        nc_release(p.held);
        p.own = true;
    }
#ifndef NUI_FAULT_FONT_LUA_RASTER
    p.job = ++g_job_next;
#else
    std::string err;                      // self-test: glyphs drawn on the Lua thread
    p.bad = !font_raster(page, p.px, err);
    ++g_pw.decodes;
#endif
}

bool open_face(std::string const& name, float size, int weight, float f, float S, FontFace& out, std::string& err) {
    long long const t0 = qpc();
    bool const ok = face_open(name, size, weight, f, S, out, err);
    long long const t = qpc() - t0;
    ++g_pw.font_opens;
    if (t > g_pw.t_font_max) g_pw.t_font_max = t;
    return ok;
}

bool draws_fonts(Layer const& l) {
    return l.used && std::any_of(l.cmds.begin(), l.cmds.end(), [](Cmd const& c) { return c.k == 'F'; });
}

// Worker: another set of fonts. The boxes of F commands were found with the old one, so the next scroll step of a
// layer that has any finds them again.
void fonts_changed() {
#ifndef NUI_FAULT_SCROLL_FONT_STALE       // self-test: the old fonts' boxes kept
    for (Layer& l : g_layers)
        if (draws_fonts(l)) l.extents.clear();
#endif
}

// Worker, no lock held: every font made again when the scale is not the one it was made for, and every layer
// (a build is cheap, and only one with F commands changes) swapped in with it. Handles stay. The text of a new page is
// missing until the page arrives, a frame or two later.
// again: only this font, whatever the scale, because its page could not be drawn (l_font).
void fonts_follow(int again) {
    if (g_fonts.empty()) return;
    wlock();
    float const f = g_view_f, S = scale_for(g_font_rt);
    wunlock();
    if (!again && same_scale(f, g_font_f) && same_scale(S, g_font_S)) return;
    std::map<int, FontFace> faces = g_fonts;
    LoosePics loose;
    for (auto& kv : faces) {
        if (again && kv.first != again) continue;
        FontFace n;
        std::string err;
        if (!open_face(kv.second.name, kv.second.size, kv.second.weight, f, S, n, err)) continue;   // gone: the old one stays
        if (again || n.page.px != kv.second.page.px || n.page.key.hash != kv.second.page.key.hash) page_picture(n.page, loose.pics[kv.first]);
        kv.second = std::move(n);
    }
    std::vector<std::pair<int, DrawList>> rebuilt;
    for (int i = 1; g_assets && i <= kLayers; ++i) {
        if (!draws_fonts(g_layers[i])) continue;
        rebuilt.emplace_back(i, DrawList());
        build_layer(g_layers[i], rebuilt.back().second, *g_assets, faces);
    }
    fonts_changed();
    std::vector<DecodeJob> jobs, trash;
    std::vector<DecodeDone> trash_done;
    for (auto const& kv : loose.pics) {
        if (!kv.second.job) continue;
        jobs.emplace_back();
        jobs.back().id = kv.second.job;
        jobs.back().handle = kv.first;
        jobs.back().font = kv.second.font;
    }
    wlock();
    for (auto& kv : loose.pics) {
        Picture& p = g_store.pics[kv.first];
        cancel_decode(p.job, trash, trash_done);
        std::swap(p, kv.second);
        g_be.drop(kv.first);
        g_want.erase(kv.first);
        g_failed.erase(kv.first);
    }
    g_fonts.swap(faces);
    for (auto& r : rebuilt) {
        std::swap(g_layers[r.first].dl, r.second);
        g_layers[r.first].key = ++g_next_key;
    }
    g_font_f = f;
    g_font_S = S;
    wunlock();
    for (DecodeJob& j : jobs) queue_decode(j.id, j.handle, j.path, std::move(j.bytes), 0, 0, j.font);
}

// ---------------------------------------------------------------------------------------------
// The draw callback (render thread)
// ---------------------------------------------------------------------------------------------

// 1.2.5 (review REND-5): the game's device is not created multithreaded, so a texture Release on the
// Lua thread can race the game's own drawing. Private textures dropped while running wait for the
// render thread (D3D8Backend::pending), and stop() hands its last give-back (every texture, the
// holds, the cache's last-client sweep) to the next draw call, waiting up to kFinalWaitMs. Only
// when nothing is drawing (no draw call for kFinalLiveMs: minimised, a lost device, the offline
// harnesses whose frames run on the Lua thread) does the Lua thread do it itself.
// g_final: 0 none, 1 asked by stop(), 2 the render thread is doing it, 3 done.
volatile LONG g_final = 0;
volatile DWORD g_render_tid = 0;          // the thread of the last draw call
volatile DWORD g_render_seen = 0;         // and when (GetTickCount)
volatile LONG g_final_render = 0;         // stops whose give-back the render thread did (status().final_render)
constexpr DWORD kFinalLiveMs = 500;
constexpr DWORD kFinalWaitMs = 250;
constexpr DWORD kStopJoinMs = 250;        // 1.2.6: stop()'s wait for a decode in progress (review HOST-10)

// g_lock held: every texture, hold and cache entry of this module given back, on the calling thread.
void give_back_textures() {
    release_textures();                   // shared: holder bits cleared; private: queued
    g_be.flush_pending();                 // private: Released
    for (auto& kv : g_store.pics) nc_release(kv.second.held);   // 1.2.1: holds never attached
    nc_release(g_atlas_held);
    nc_stop();                            // the last module out releases what nobody holds
}

// Render thread: stop()'s give-back, when asked.
void final_pass_here() {
    if (InterlockedCompareExchange(&g_final, 2, 1) != 1) return;
    lock();
    give_back_textures();
    unlock();
    InterlockedIncrement(&g_final_render);
    InterlockedExchange(&g_final, 3);
}

// Lua thread, in stop(), before anything is torn down: true when the render thread gave everything back.
bool render_final_pass() {
#ifdef NUI_FAULT_NO_FINAL_PASS            // self-test: stop() gives back on the Lua thread (before 1.2.5)
    return false;
#endif
    if (!g_running || !g_bus || g_slot < 0) return false;
    DWORD const tid = g_render_tid;
    if (!tid || tid == GetCurrentThreadId() || LONG(GetTickCount() - g_render_seen) > LONG(kFinalLiveMs)) return false;
    InterlockedExchange(&g_final, 1);
    DWORD const t0 = GetTickCount();
    for (;;) {
        LONG const f = g_final;
        if (f == 3) return true;
        if (f == 1 && LONG(GetTickCount() - t0) >= LONG(kFinalWaitMs) && InterlockedCompareExchange(&g_final, 0, 1) == 1)
            return false;                 // no draw call took it: the Lua thread gives back, as before 1.2.5
        Sleep(1);
    }
}

void ui_draw_body(void* device) {
    if (!g_running) return;
    g_render_tid = GetCurrentThreadId();
    g_render_seen = GetTickCount();
    if (g_final) { final_pass_here(); return; }
    long long const t0 = qpc();
    CallProf cp;
    ++g_calls;
    auto const dev_addr = reinterpret_cast<std::uintptr_t>(device);
    g_last_device = dev_addr;
    if (!device || !g_devcheck.plausible(dev_addr)) {
        ++g_no_device;
        cp.no_device = true;
        cp.t = qpc() - t0;
        prof_render_add(cp, 0, 0, 0);
        return;
    }
    auto* dev = static_cast<IDirect3DDevice8*>(device);

    // the back-buffer rule: is the bound render target the device's back buffer?
    {
        IDirect3DSurface8* rt = nullptr;
        IDirect3DSurface8* bb = nullptr;
        if (SUCCEEDED(dev->GetRenderTarget(&rt)) && rt) {
            D3DSURFACE_DESC d {};
            if (SUCCEEDED(rt->GetDesc(&d))) { cp.rw = int(d.Width); cp.rh = int(d.Height); }
            if (SUCCEEDED(dev->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) cp.bb = rt == bb;
        }
        if (bb) bb->Release();
        if (rt) rt->Release();
    }
    DWORD const tnow = NUICACHE_NOW();
    if (!g_bb_seen) { g_bb_seen = true; g_last_bb = tnow; }
    if (cp.bb) {
        g_last_bb = tnow;
        g_fallback = false;
    } else if (!g_fallback && LONG(tnow - g_last_bb) >= LONG(kBbFallbackMs)) {
        g_fallback = true;                // nothing had the back buffer bound for a while: draw on every call
        cp.engaged = true;
    }
    bool draw_now = cp.bb || g_fallback;
#if defined(NUI_FAULT_BB_ALWAYS)          // self-test: draws on every call (before 1.2.0)
    draw_now = true;
#elif defined(NUI_FAULT_BB_NO_FALLBACK)   // self-test: never falls back when no call has the back buffer
    draw_now = cp.bb;
#endif
    if (!draw_now) {
        cp.t = qpc() - t0;
        prof_render_add(cp, 0, 0, 0);
        return;
    }
    cp.fallback_draw = !cp.bb;
    finish_decodes_on_lua_thread();       // offline harnesses only (their frames run on the Lua thread)

    long long const tl = qpc();
    lock();
    cp.t_wait = qpc() - tl;
    if (!g_running || !g_assets) { unlock(); cp.t = qpc() - t0; prof_render_add(cp, 0, 0, 0); return; }
    g_call = &cp;
    NUI_TEST_THROW(2);
    g_be.flush_pending();                 // 1.2.5: private textures the Lua thread dropped, Released here
    // the cache first, before any texture is touched: a new device (any module may have released
    // the shared textures made on the old one) means forget them all and acquire them again
    NcFrame const fr = nc_frame(dev);
    bool drew = false;
    do {
        if (fr == NC_FRAME_SKIP) { ++g_skipped; break; }
#ifndef NUI_FAULT_NO_GEN_CHECK
        if (fr == NC_FRAME_RESET || g_be.dev != dev) {
#else
        if (fr == NC_FRAME_RESET) {           // self-test: a renderer that keeps textures across a device change
#endif
            if (!g_be.tex.empty()) ++g_resets;
            release_textures();
            g_be.flush_pending();
        }
        g_be.init(dev);
        drain_decodes();                  // 1.2.1: pixels the decode thread finished
        DWORD const now = NUICACHE_NOW();
        if (!g_be.has(kTexAtlas)) {
#ifdef NUI_FAULT_STICKY_UPLOAD            // self-test: one failed upload blanks the window until a reload (before 1.2.6)
            if (g_atlas_failed) break;
#endif
            // review HOST-4: a failed upload is tried again after the backoff, like any texture
            auto const f = g_failed.find(kTexAtlas);
            if (f != g_failed.end() && LONG(now - f->second) < 0) break;
            if (!attach_held(kTexAtlas, g_atlas_held)) {    // 1.2.1: wintype found it held: no pixels needed
                if (wait_for_pixels(kTexAtlas)) break;  // the worker reads the art again: next frames
                NcResult const r = acquire(dev, kTexAtlas);
                if (r == NC_BUSY) break;                       // being made, or the cache was busy: next frame
                if (r == NC_FAILED) {
                    g_atlas_failed = true;
                    std::snprintf(g_status, sizeof(g_status), "texture upload failed; nothing drawn, trying again");
                    break;
                }
            }
            g_failed.erase(kTexAtlas);
            g_atlas_failed = false;
            std::snprintf(g_status, sizeof(g_status), "drawing");
        }
        DrawBudget budget;
        budget.limited = GetCurrentThreadId() != g_lua_tid;
#if defined(NUI_FAULT_NO_CREATE_CAP)      // self-test: everything new in one draw
        budget.limited = false;
#elif defined(NUI_FAULT_CAP_OFFLINE)      // self-test: the limits also on the Lua thread
        budget.limited = true;
#endif
        if (g_pages) draw_pages(dev, now, budget);
        for (auto const& kv : g_store.pics) ensure(dev, kv.first, now, budget);
        for (int id : g_icons) ensure(dev, icon_handle(id), now, budget);
        cp.capped = budget.spent;

        g_rt_w = cp.rw;
        g_rt_h = cp.rh;
        g_be.rt_w = g_rt_w;
        g_be.rt_h = g_rt_h;
        g_scale = scale_for(g_rt_w);
        fonts_target(cp.bb);
        g_be.scale = g_scale;

        static std::vector<DrawList const*> order;
        static std::vector<std::uint64_t> keys;
        static std::vector<int> ids;
        order.clear();
        keys.clear();
        ids.clear();
        for (int i = 1; i <= kLayers; ++i)
            if (g_layers[i].used) ids.push_back(i);
        std::stable_sort(ids.begin(), ids.end(), [](int a, int b) { return g_layers[a].z < g_layers[b].z; });
        for (int i : ids) {
            order.push_back(&g_layers[i].dl);
            keys.push_back(g_layers[i].key);
        }
        unsigned long const xb = g_be.xform_builds;
        g_be.draw(order, &keys);
        g_drawn_batches = g_be.last_batches;
        if (g_be.last_failed) InterlockedIncrement(&g_native_errors);
        if (g_be.xform_builds != xb) {
            EnterCriticalSection(&g_plock);
            g_pr.xform_builds += g_be.xform_builds - xb;
            LeaveCriticalSection(&g_plock);
        }
        ++g_drawn;
        drew = true;
    } while (false);
    g_call = nullptr;
    unsigned long const batches = g_be.last_batches, dps = g_be.last_dps, verts = g_be.last_verts;
    unlock();
    cp.drawn = drew;
    cp.t = qpc() - t0;
    if (drew) {
        g_last_us = us_of(cp.t);
        if (g_last_us > g_max_us) g_max_us = g_last_us;
    }
    prof_render_add(cp, batches, dps, verts);
}

void UIHOOK_ALIGN_STACK __cdecl ui_draw(void* user, void* renderer, void* device) {
    (void)user;
    (void)renderer;
    try {
        ui_draw_body(device);
    } catch (...) {                       // 1.2.5 (review HOST-1): this frame is not drawn; the game goes on
        InterlockedIncrement(&g_native_errors);
        g_call = nullptr;
        leave_held_locks();
        if (g_final == 2) InterlockedExchange(&g_final, 3);
        std::snprintf(g_status, sizeof(g_status), "a draw ran out of memory; skipped");
    }
}

// ---------------------------------------------------------------------------------------------
// Lua functions
// ---------------------------------------------------------------------------------------------

int fail(lua_State* L, char const* msg) {
    std::snprintf(g_status, sizeof(g_status), "%s", msg);
    g_lua.pushboolean(L, 0);
    g_lua.pushstring(L, g_status);
    return 2;
}

int nil_why(lua_State* L, char const* msg) {
    g_lua.pushnil(L);
    g_lua.pushstring(L, msg);
    return 2;
}

int __cdecl l_version(lua_State* L) {
    g_lua.pushstring(L, g_cfg->version);
    return 1;
}

// start([ffxi_dir [, flags]]) -> ok, message [, retry_ms]. See host.hpp.
int __cdecl l_start(lua_State* L) {
    if (g_running) {
        g_lua.pushboolean(L, 1);
        g_lua.pushstring(L, "already running");
        return 2;
    }
#ifndef NUI_FAULT_GUARD_ONCE              // self-test: only luaopen makes a guard
    // the guard went with another Lua state that had this DLL open: this one needs its own
    if (!g_close_guard) guard_close(L);
#endif
    InterlockedExchange(&g_final, 0);
    g_lua_tid = GetCurrentThreadId();
    int const top = g_lua.gettop(L);
    if ((top >= 1 && g_lua.type(L, 1) != kTString && g_lua.type(L, 1) != kTNil) ||
        (top >= 2 && g_lua.type(L, 2) != kTString && g_lua.type(L, 2) != kTNil))
        return fail(L, "start expects ([ffxi_dir [, flags]]) as strings");
    std::size_t n = 0;
    char const* dir = top >= 1 && g_lua.type(L, 1) == kTString ? g_lua.tolstring(L, 1, &n) : nullptr;
    char const* flags = top >= 2 && g_lua.type(L, 2) == kTString ? g_lua.tolstring(L, 2, &n) : nullptr;
    bool const nosig = flags && std::strstr(flags, "nosig");
    bool const noshare = flags && std::strstr(flags, "noshare");

    std::string ffxi;
    if (dir && *dir) {
        ffxi = dir;
        if (ffxi.back() != '\\' && ffxi.back() != '/') ffxi += '\\';
    } else if (!find_ffxi_dir(ffxi)) {
        return fail(L, "FFXiMain.dll is not loaded (no game): nothing hooked, nothing drawn");
    }

    // the shared texture cache (private for this module with "noshare", or when it cannot attach);
    // left again on any failure below, so a module waiting for the hook holds no client slot
    nc_start(g_cfg->name, g_cfg->version, noshare);
    auto failed = [&](char const* msg) {
        if (!g_running) nc_stop();
        return fail(L, msg);
    };

    if (!g_assets || g_ffxi != ffxi) {
        // a module holds this window type's atlas already: load the metrics and the recipe only
        std::uint64_t const install = nc_hash_path(ffxi.c_str());
        bool const pixels = !nc_has(atlas_key(g_window_type, install));
        // owned until it is swapped in, so a throw from load (out of memory) frees it on the way to
        // the barrier (1.3.1, review R2: it leaked, with its 2 MiB atlas)
        AssetsPtr fresh(new Assets());
        if (!fresh->load(ffxi, g_window_type, 39542, pixels)) {
            std::string const msg = "assets missing: " + fresh->log;
            return failed(msg.c_str());
        }
        wlock();
        Assets* old = g_assets;
        g_assets = fresh.release();
        g_ffxi = ffxi;
        g_store.ffxi = ffxi;
        g_store.install = install;
        EnterCriticalSection(&g_qlock);
        g_icon_dir = ffxi;
        LeaveCriticalSection(&g_qlock);
        g_be.drop(kTexAtlas);
        wunlock();
        delete old;
    }

    if (!g_bus) g_bus = uihook_attach();
    if (!g_bus) return failed("UiHook bus unavailable");
    if (g_slot < 0) {
#ifndef NUI_FAULT_ORDER_NOT_JOINED
        int const r = uihook_join(g_bus, &ui_draw, nullptr, g_cfg->name, g_order, nosig);
#else
        int const r = uihook_join(g_bus, &ui_draw, nullptr, g_cfg->name, 0, nosig);   // self-test: joins at 0
#endif
        if (r == UIHOOK_JOIN_RETRY) {
            // not hooked yet: start again later (UIHOOK_RETRY_MS); another module may patch first
            char msg[256];
            std::snprintf(msg, sizeof(msg), "not hooked: %s", g_bus->status);
            failed(msg);
            g_lua.pushnumber(L, UIHOOK_RETRY_MS);
            return 3;
        }
        if (r == UIHOOK_JOIN_BLOCKED) {
            char msg[256];
            std::snprintf(msg, sizeof(msg), "not hooked: %s", g_bus->status);
            return failed(msg);
        }
        if (r < 0) return failed(r == UIHOOK_JOIN_FULL ? "UiHook is full" : "UiHook bus unavailable");
        g_slot = r;
    }

    wlock();
    g_atlas_failed = false;
    g_drawn_batches = 0;
    g_calls = g_drawn = g_rebuilds = g_no_device = 0;
    g_last_us = g_max_us = g_build_us = 0;
    g_bb_seen = false;
    g_fallback = false;
    g_running = true;
    wunlock();
    std::snprintf(g_status, sizeof(g_status), "hooked, waiting for a frame");
    g_lua.pushboolean(L, 1);
    g_lua.pushstring(L, g_status);
    return 2;
}

// order([n]) -> n: where this module draws among the others (UiHook.h's rules block), kept across stop/start.
int __cdecl l_order(lua_State* L) {
    if (g_lua.gettop(L) >= 1) {
        double const v = g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0.5;
#ifndef NUI_FAULT_ORDER_UNCHECKED         // self-test: whatever Lua passes
        if (!(v >= -1e6 && v <= 1e6) || v != static_cast<long>(v))
            return nil_why(L, "order expects a whole number from -1000000 to 1000000");
#endif
        g_order = static_cast<long>(v);
#ifndef NUI_FAULT_ORDER_NOT_LIVE          // self-test: a change counts from the next start() only
        uihook_set_order(g_bus, g_slot, g_order);
#endif
    }
    g_lua.pushnumber(L, g_bus && g_slot >= 0 ? g_bus->clients[g_slot].order : g_order);
    return 1;
}

int __cdecl l_stop(lua_State* L) {
    bool const handed = render_final_pass();   // 1.2.5: textures given back on the render thread (REND-5)
    g_running = false;
    pad_release();                        // the pad goes back to the game with the drawing
    key_release();                        // and the keys
    if (g_bus && g_slot >= 0) uihook_unregister(g_bus, g_slot, true);
    g_slot = -1;
#ifdef NUI_FAULT_ORDER_FORGOTTEN          // self-test: the order is lost at stop()
    g_order = 0;
#endif
    // 1.2.1: no decode is wanted any more; the one in progress (at most one picture) is waited for
    std::list<DecodeJob> queued;
    std::list<DecodeDone> done;
    std::list<IconBatch> icons_queued;
    std::list<IconDone> icons_done;
    EnterCriticalSection(&g_qlock);
    queued.swap(g_queue);
    InterlockedExchangeAdd(&g_jobs, -LONG(queued.size()));
    done.swap(g_done);
#ifndef NUI_FAULT_STOP_KEEPS_ICONS        // self-test: stop() leaves the queued icons to be cut
    icons_queued.swap(g_icon_queue);
#endif
    icons_done.swap(g_icon_done);
    for (IconBatch const& b : icons_queued) {
        InterlockedExchangeAdd(&g_jobs, -LONG(b.jobs.size() - b.next));
        InterlockedExchangeAdd(&g_icon_jobs, -LONG(b.jobs.size() - b.next));
    }
    InterlockedExchange(&g_done_flag, 0);
    if (g_inflight) g_inflight_cancel = true;
    LeaveCriticalSection(&g_qlock);
    queued.clear();
    done.clear();
    // review HOST-10: a decode in progress cannot be interrupted, and its result is not wanted; the
    // thread holds its own reference on this module, so stop() waits only briefly for it (before 1.2.6
    // up to 10 s, with the game thread waiting on this call)
#ifndef NUI_FAULT_STOP_WAITS_DECODE       // self-test: stop() waits for the decode to end (before 1.2.6)
    join_threads(kStopJoinMs);
#else
    join_threads(10000);
#endif
    wlock();
    if (!handed) give_back_textures();    // nothing is drawing: here, as before 1.2.5
    g_devcheck.reset();
    Assets* old = g_assets;
    g_assets = nullptr;
    g_ffxi.clear();
    g_store.clear();
    g_store.ffxi.clear();
    g_store.install = 0;
    g_icons.clear();
    g_icon_refs.clear();
    g_want.clear();
    InterlockedExchange(&g_want_flag, 0);
    for (Layer& l : g_layers) l = Layer();
    g_spare = DrawList();
    if (g_pages) g_pages->reset();
    g_fonts.clear();
    g_font_f = g_font_S = 0;
    wunlock();
    delete old;
    InterlockedExchange(&g_final, 0);
    std::snprintf(g_status, sizeof(g_status), "stopped");
    g_lua.pushstring(L, g_status);
    return 1;
}

bool layer_id(lua_State* L, int& id) {
    if (g_lua.gettop(L) < 1 || g_lua.type(L, 1) != kTNumber) return false;
    double const v = g_lua.tonumber(L, 1);
    if (!(v >= 1 && v <= kLayers && v == std::floor(v))) return false;
    id = int(v);
    return true;
}

// layer(id, z, text) -> commands | nil, why: draw this command list (ops.cpp format) as layer id
// (1-16) at depth z (back to front, then by id); layer(id) removes it. Parsed and built here, on
// the Lua thread, outside the lock; only the finished layer is swapped in under it.
int __cdecl l_layer(lua_State* L) {
    service_wants();
    int id = 0;
    if (!layer_id(L, id)) return nil_why(L, "layer expects (id 1-16, z, text) or (id)");
    long long const b0 = qpc();
    if (g_lua.gettop(L) < 2 || g_lua.type(L, 2) == kTNil) {
        Layer old;
        std::vector<IconJob> none;
        wlock();
        std::swap(g_layers[id], old);
        if (g_pages) g_pages->commit(PagePlan(), old.places, NUICACHE_NOW(), g_job_next, none, g_icon_cancel);
        icons_changed(old.icons, {});
        wunlock();
        cancel_icons(g_icon_cancel);
        ++g_pw.removes;
        g_lua.pushboolean(L, 1);
        return 1;
    }
    if (g_lua.type(L, 2) != kTNumber || g_lua.gettop(L) < 3 || g_lua.type(L, 3) != kTString)
        return nil_why(L, "layer expects (id 1-16, z, text) or (id)");
    double const z = g_lua.tonumber(L, 2);
    if (!(z >= -1000 && z <= 1000 && z == std::floor(z))) return nil_why(L, "layer: z must be an integer -1000..1000");
    if (!g_assets) return nil_why(L, "layer: start() first");
    std::size_t n = 0;
    char const* text = g_lua.tolstring(L, 3, &n);
    Layer fresh;
    std::string err;
    if (!ops_parse(text, n, fresh.cmds, err)) return nil_why(L, ("layer: " + err).c_str());
    Layer& cur = g_layers[id];
    fresh.used = true;
    fresh.z = int(z);
    fresh.ox = cur.ox;                    // a re-sent layer keeps its place and clip
    fresh.oy = cur.oy;
    fresh.has_clip = cur.has_clip;
    fresh.clip = cur.clip;
    fresh.icons = icon_ids(fresh.cmds);
    PagePlan plan;
    std::list<IconBatch> cuts;            // of the icons on pages; allocated here, filled in under the lock
    if (g_pages) {
        plan_icons(fresh, plan);
        cuts.emplace_back();
        cuts.front().jobs.reserve(plan.places.size());
        g_icon_cancel.reserve(g_icon_cancel.size() + plan.fresh.size());
    }
    prefill_icons(fresh.icons);           // cuts queued here, before the build
#if defined(NUI_FAULT_BUILD_IN_LOCK)      // self-test: the build under the lock (before 1.2.0)
    wlock();
    build_layer(fresh, fresh.dl, *g_assets);
    fresh.key = ++g_next_key;
    std::swap(cur, fresh);
#elif defined(NUI_FAULT_BUILD_IN_PLACE)   // self-test: the build straight into the list being drawn
    std::swap(cur.cmds, fresh.cmds);
    std::swap(cur.icons, fresh.icons);
    std::swap(cur.places, fresh.places);
    cur.extents.clear();
    cur.used = true;
    cur.z = fresh.z;
    build_layer(cur, cur.dl, *g_assets);
    wlock();
    cur.key = ++g_next_key;
#else
    build_layer(fresh, fresh.dl, *g_assets);
    fresh.key = ++g_next_key;
    wlock();
    NUI_TEST_THROW(1);
    std::swap(cur, fresh);
#endif
    if (g_pages) g_pages->commit(plan, fresh.places, NUICACHE_NOW(), g_job_next, cuts.front().jobs, g_icon_cancel);
    try {
        icons_changed(fresh.icons, cur.icons);
    } catch (...) {                       // the cells wait for these cuts already
        wunlock();
        queue_icons(cuts);
        throw;
    }
    ++g_rebuilds;
    wunlock();
    queue_icons(cuts);
    cancel_icons(g_icon_cancel);
    // fresh (the replaced layer) is freed here, outside the lock
    g_build_us = us_since(b0);
    long long const t = qpc() - b0;
    ++g_pw.layers;
    g_pw.t_layer += t;
    if (t > g_pw.t_layer_max) g_pw.t_layer_max = t;
    g_lua.pushnumber(L, double(cur.cmds.size()));
    return 1;
}

// layer_pos(id, ox, oy [, x0, y0, x1, y1]) -> true | nil, why: move a layer by (ox, oy) and clip it
// to the rectangle (in the layer's own coordinates; no rectangle = no clip). Replays the stored
// commands; nothing is parsed. The same place and clip again changes nothing (1.2.0: no rebuild).
int __cdecl l_layer_pos(lua_State* L) {
    service_wants();
    int id = 0;
    if (!layer_id(L, id) || g_lua.gettop(L) < 3 || g_lua.type(L, 2) != kTNumber || g_lua.type(L, 3) != kTNumber)
        return nil_why(L, "layer_pos expects (id, ox, oy [, x0, y0, x1, y1])");
    double v[6] = {g_lua.tonumber(L, 2), g_lua.tonumber(L, 3), 0, 0, 0, 0};
    bool const clip = g_lua.gettop(L) >= 7;
    for (int i = 0; clip && i < 4; ++i) {
        if (g_lua.type(L, 4 + i) != kTNumber) return nil_why(L, "layer_pos: the clip needs four numbers");
        v[2 + i] = g_lua.tonumber(L, 4 + i);
    }
    for (double x : v)
        if (!(x >= -32768 && x <= 32768)) return nil_why(L, "layer_pos: out of range");
    Layer& l = g_layers[id];
    if (!l.used) return nil_why(L, "layer_pos: no such layer");
    ++g_pw.layer_pos;
    float const ox = float(v[0]), oy = float(v[1]);
    Rect const c {float(v[2]), float(v[3]), float(v[4]), float(v[5])};
    // a build is a function of the commands, the offset, the clip and the assets (wintype rebuilds)
    bool same = l.ox == ox && l.oy == oy;
#ifndef NUI_FAULT_LP_IGNORE_CLIP          // self-test: a clip change alone is taken for no change
    same = same && l.has_clip == clip && (!clip || (l.clip.x0 == c.x0 && l.clip.y0 == c.y0 && l.clip.x1 == c.x1 && l.clip.y1 == c.y1));
#endif
    if (same) {
        ++g_pw.pos_same;
        g_lua.pushboolean(L, 1);
        return 1;
    }
    // the build reads the new place from the layer; one that ends early (out of memory) leaves the list of the old
    // place, so that place is put back: else the same call again would count as no change
    struct Place {
        Layer& l;
        float ox, oy;
        bool has_clip;
        Rect clip;
        bool built;
        ~Place() {
#ifndef NUI_FAULT_LP_HALF_MOVED           // self-test: the new place stays without its list
            if (!built) { l.ox = ox; l.oy = oy; l.has_clip = has_clip; l.clip = clip; }
#endif
        }
    } was {l, l.ox, l.oy, l.has_clip, l.clip, false};
    l.ox = ox;
    l.oy = oy;
    l.has_clip = clip;
    l.clip = c;
    long long const b0 = qpc();
    // a scroll step: only the commands in the clip are run, into the list the step before replaced
    DrawList once;
#ifndef NUI_FAULT_SCROLL_NO_CULL          // self-test: every command run on every step
    DrawList& dl = clip ? g_spare : once;
    build_layer(l, dl, *g_assets, g_fonts, clip ? &l.extents : nullptr);
#ifdef NUI_FAULT_SCROLL_NO_ORDER          // self-test: a scrolled list without its drawn order, which the fit needs
    dl.order.clear();
#endif
#else
    DrawList& dl = once;
    build_layer(l, dl, *g_assets);
#endif
    NUI_TEST_THROW(9);
    was.built = true;
    wlock();
    std::swap(l.dl, dl);
    l.key = ++g_next_key;
    wunlock();
    g_build_us = us_since(b0);
    g_lua.pushboolean(L, 1);
    return 1;
}

// tex_load(path [, max_w [, max_h]]) -> handle, w, h | nil, why: a PNG / JPEG / BMP, fitted inside
// max_w x max_h; uploaded on the next frame.
int __cdecl l_tex_load(lua_State* L) {
    service_wants();
    if (g_lua.gettop(L) < 1 || g_lua.type(L, 1) != kTString) return nil_why(L, "tex_load expects (path [, max_w, max_h])");
    double const mw = g_lua.gettop(L) >= 2 && g_lua.type(L, 2) == kTNumber ? g_lua.tonumber(L, 2) : 0;
    double const mh = g_lua.gettop(L) >= 3 && g_lua.type(L, 3) == kTNumber ? g_lua.tonumber(L, 3) : 0;
    if (!(mw >= 0 && mw <= 4096 && mh >= 0 && mh <= 4096)) return nil_why(L, "tex_load: size limit 0-4096");
    std::size_t n = 0;
    char const* path = g_lua.tolstring(L, 1, &n);
    std::string err;
    // 1.2.1: read, hash and size here (stb_image's info: the header only), never decoded on this
    // thread. A picture some module holds in the cache gets this module's hold too (nc_hold): no
    // decode at all, and no sweep can release it before this module's frame attaches it (1.1.0 only
    // asked nc_has and left a blank frame when that happened). Any other picture is decoded on the
    // decode thread; its quads are drawn from the first frame after its pixels arrive.
    long long const t0 = qpc();
    Picture pic;
    std::vector<unsigned char> bytes;
    {
        WorkerRead r;
        if (!TextureStore::prepare(std::string(path, n), int(mw), int(mh), pic, err, &bytes))
            return nil_why(L, err.c_str());
    }
    NcKey const key = picture_key(pic.max_w, pic.max_h, pic.hash);
    // 1.2.6: a deferred file has no hash yet (the decode thread reads it): no hold, it is decoded
#if defined(NUI_FAULT_NO_HOLD)            // self-test: 1.1.0's skip, a module holds it now but this one does not
    bool const hit = !pic.deferred && nc_has(key);
#else
    bool const hit = !pic.deferred && nc_hold(key, &pic.held) == NC_HIT;
#endif
    bool decode_here = false;
#if defined(NUI_FAULT_ALWAYS_DECODE)      // self-test: 1.2.0, every picture decoded on the Lua thread
    nc_release(pic.held);
    decode_here = true;
#elif defined(NUI_FAULT_SYNC_DECODE)      // self-test: a picture nobody holds decoded on the Lua thread
    decode_here = !hit;
#endif
    if (decode_here) {
        long long const d0 = qpc();
        int dw = 0, dh = 0;
        if (pic.deferred && read_file(pic.path, bytes)) pic.hash = nc_fnv1a64(bytes.data(), bytes.size());
        bool const ok = decode_image_mem(bytes.data(), bytes.size(), pic.max_w, pic.max_h, pic.px, dw, dh, err);
        long long const dt = qpc() - d0;
        ++g_pw.decodes;
        g_pw.t_decode += dt;
        if (dt > g_pw.t_decode_max) g_pw.t_decode_max = dt;
        if (!ok) return nil_why(L, decode_error(pic.path, err).c_str());   // review REND-4
    } else if (!hit) {
        pic.job = ++g_job_next;
    }
    int const w = pic.w, hh = pic.h;
    if (pic.read > g_pw.tex_read_max) g_pw.tex_read_max = pic.read;
    std::uint64_t const job = pic.job;
    std::string const file = job ? pic.path : std::string();
    wlock();
    int const handle = g_store.next++;
    g_store.pics[handle] = std::move(pic);
    wunlock();
    if (job) queue_decode(job, handle, file, std::move(bytes), int(mw), int(mh));
    ++g_pw.tex_loads;
    if (hit) ++g_pw.holds;
    long long const t = qpc() - t0;
    if (t > g_pw.t_tex_load_max) g_pw.t_tex_load_max = t;
    g_lua.pushnumber(L, handle);
    g_lua.pushnumber(L, w);
    g_lua.pushnumber(L, hh);
    return 3;
}

// tex_free(handle) -> true | nil
int __cdecl l_tex_free(lua_State* L) {
    double const h = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    if (!(h >= 2 && h == std::floor(h))) return nil_why(L, "tex_free expects a picture handle");
#ifndef NUI_FAULT_FONT_TEX_FREE           // self-test: a font's page freed under it
    if (h < kTexIconBase && g_fonts.count(int(h))) return nil_why(L, "tex_free: that is a font (font_free)");
#endif
    std::vector<DecodeJob> trash;
    std::vector<DecodeDone> trash_done;
    wlock();
    auto it = g_store.pics.find(int(h));
    if (it != g_store.pics.end()) {
        nc_release(it->second.held);      // 1.2.1: a hold never attached
        cancel_decode(it->second.job, trash, trash_done);
    }
    bool const ok = g_store.free(int(h));
    g_be.drop(int(h));
    g_want.erase(int(h));
    g_failed.erase(int(h));
    wunlock();
    if (!ok) return nil_why(L, "tex_free: no such texture");
    g_lua.pushboolean(L, 1);
    return 1;
}

// icon(item_id) -> true | false: whether the game has an icon for the item
int __cdecl l_icon(lua_State* L) {
    service_wants();
    double const id = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    bool const has = id >= 1 && id <= 65535 && id == std::floor(id) && known_icon(int(id));
    g_lua.pushboolean(L, has);
    return 1;
}

// icon_pages(on) -> true | nil, why: this module's item icons on shared pages, one batch per 225 of them
// instead of one each (pages.hpp), or (the default) a texture each, shared with other modules. Kept until
// changed, over stop() too. Not while a layer exists: its quads name the textures it was built for.
int __cdecl l_icon_pages(lua_State* L) {
    service_wants();
    if (g_lua.gettop(L) < 1 || g_lua.type(L, 1) == kTNil) return nil_why(L, "icon_pages expects (true or false)");
    bool const on = g_lua.toboolean(L, 1) != 0;
    if (on != (g_pages != nullptr)) {
        for (Layer const& l : g_layers)
            if (l.used) return nil_why(L, "icon_pages: call it before the first layer");
        std::unique_ptr<IconPages> p(on ? new IconPages() : nullptr);
        wlock();
        for (int i = 0; g_pages && i < kMaxPages; ++i) g_be.drop(page_handle(i));
        std::swap(g_pages, p);
        wunlock();                        // the old table is freed here, outside the lock
    }
    g_lua.pushboolean(L, 1);
    return 1;
}

// icon_pixels(item_id) -> 4096-byte BGRA string, 32 x 32 rows top first | nil (tests)
int __cdecl l_icon_pixels(lua_State* L) {
    double const id = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    uint32_t px[kIconCell * kIconCell];
    bool ok = false;
    if (!g_ffxi.empty() && id >= 1 && id <= 65535) {
        WorkerRead r;
        ok = item_icon(g_ffxi, int(id), px);
    }
    if (!ok) {
        g_lua.pushnil(L);
        return 1;
    }
    g_lua.pushlstring(L, reinterpret_cast<char const*>(px), sizeof(px));
    return 1;
}

// metrics() -> {moji = {96 advance widths}, base, title = {{w, h, top} x 95}, from_game} | nil: the fonts
// the DLL draws with, for Lua's layout (after start())
int __cdecl l_metrics(lua_State* L) {
    if (!g_assets) { g_lua.pushnil(L); return 1; }
    g_lua.createtable(L, 0, 3);
    g_lua.createtable(L, 96, 0);
    for (int i = 0; i < 96; ++i) {
        g_lua.pushnumber(L, g_assets->widths[i]);
        g_lua.rawseti(L, -2, i + 1);
    }
    g_lua.setfield(L, -2, "moji");
    g_lua.pushnumber(L, g_assets->base);
    g_lua.setfield(L, -2, "base");
    // review REND-9: without the title font every glyph is {0, 1, 0} (no width, a height to divide by;
    // the DLL draws no title text then) and title_font is false
    bool const title_ok = g_assets->title_ok();
    g_lua.createtable(L, 95, 0);
    for (int i = 0; i < 95; ++i) {
        g_lua.createtable(L, 3, 0);
        g_lua.pushnumber(L, title_ok ? g_assets->title[i].lw : 0); g_lua.rawseti(L, -2, 1);
        g_lua.pushnumber(L, title_ok ? g_assets->title[i].lh : 1); g_lua.rawseti(L, -2, 2);
        g_lua.pushnumber(L, title_ok ? g_assets->title[i].top : 0); g_lua.rawseti(L, -2, 3);
        g_lua.rawseti(L, -2, i + 1);
    }
    g_lua.setfield(L, -2, "title");
    g_lua.pushboolean(L, title_ok ? 1 : 0);
    g_lua.setfield(L, -2, "title_font");
    // 1.2.3: the window title font's advances (ASCII 0x20..0x7E); absent when the font is missing
    if (g_assets->have_wtitle) {
        g_lua.createtable(L, 95, 0);
        for (int i = 0; i < 95; ++i) {
            g_lua.pushnumber(L, g_assets->wtitle[i].adv);
            g_lua.rawseti(L, -2, i + 1);
        }
        g_lua.setfield(L, -2, "wtitle");
    }
    g_lua.pushboolean(L, g_assets->widths_from_game ? 1 : 0);
    g_lua.setfield(L, -2, "from_game");
    return 1;
}

void push_font_metrics(lua_State* L, FontFace const& face) {
    g_lua.createtable(L, 0, 8);
    g_lua.createtable(L, 96, 0);
    for (int i = 0; i < 96; ++i) {
        g_lua.pushnumber(L, double(face.adv[font_slot(std::uint32_t(0x20 + i))]) * face.unit);
        g_lua.rawseti(L, -2, i + 1);
    }
    g_lua.setfield(L, -2, "adv");
    auto num = [&](char const* k, double v) { g_lua.pushnumber(L, v); g_lua.setfield(L, -2, k); };
    num("height", double(face.height) * face.unit);
    num("ascent", double(face.ascent) * face.unit);
    num("descent", double(face.descent) * face.unit);
    num("cap", double(face.cap) * face.unit);
    num("px", face.page.px);
#ifndef NUI_FAULT_FONT_SHARP_ALWAYS       // self-test: a stretched font says it is sharp
    g_lua.pushboolean(L, face.texel == 1 ? 1 : 0);      // false: the page is at a size limit and stretched
#else
    g_lua.pushboolean(L, 1);
#endif
    g_lua.setfield(L, -2, "sharp");
    g_lua.pushstring(L, face.page.family.c_str());
    g_lua.setfield(L, -2, "name");
}

// the font whose handle is argument 1, or end()
std::map<int, FontFace>::iterator font_arg(lua_State* L) {
    double const h = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    return h >= 2 && h < kTexIconBase && h == std::floor(h) ? g_fonts.find(int(h)) : g_fonts.end();
}

// Whether the page of this font could not be drawn and it is time to try once more: at most every kFontRetryMs, so a
// font that always fails costs a caller who asks each frame one try in that time.
constexpr std::uint32_t kFontRetryMs = 2000;
bool font_retry_due(int handle) {
#ifdef NUI_FAULT_FONT_BAD_STAYS           // self-test: a page that failed once is never drawn
    (void)handle;
    return false;
#endif
    std::uint32_t const now = std::uint32_t(NUICACHE_NOW());
    wlock();
    auto const it = g_store.pics.find(handle);
#ifndef NUI_FAULT_FONT_RETRY_ALWAYS       // self-test: a try on every call
    bool const due = it != g_store.pics.end() && it->second.bad && now - it->second.tried >= kFontRetryMs;
#else
    bool const due = it != g_store.pics.end() && it->second.bad;
#endif
    if (due) it->second.tried = now;      // also when the font cannot be opened now
    wunlock();
    return due;
}

// font(name, size [, weight]) -> handle, metrics | nil, why: a system font for F commands. See host.hpp.
int __cdecl l_font(lua_State* L) {
    service_wants();
    int const top = g_lua.gettop(L);
    if (top < 2 || g_lua.type(L, 1) != kTString || g_lua.type(L, 2) != kTNumber ||
        (top >= 3 && g_lua.type(L, 3) != kTNumber && g_lua.type(L, 3) != kTNil))
        return nil_why(L, "font expects (name, size [, weight])");
    if (!g_running) return nil_why(L, "font: start() first");
    std::size_t n = 0;
    char const* const s = g_lua.tolstring(L, 1, &n);
    std::string const name(s, n);
    double const size = g_lua.tonumber(L, 2), weight = top >= 3 && g_lua.type(L, 3) == kTNumber ? g_lua.tonumber(L, 3) : 400;
    if (!(size >= kMinFontSize && size <= kMaxFontSize)) return nil_why(L, "font: size out of range (6 to 64)");
    if (!(weight == 400 || weight == 700)) return nil_why(L, "font: weight must be 400 or 700");
    fonts_follow();                       // one scale for all of them
    for (auto const& kv : g_fonts)
        if (kv.second.name == name && kv.second.size == float(size) && kv.second.weight == int(weight)) {
            if (font_retry_due(kv.first)) fonts_follow(kv.first);
            break;                        // g_fonts may be another map now
        }
    for (auto const& kv : g_fonts)
        if (kv.second.name == name && kv.second.size == float(size) && kv.second.weight == int(weight)) {
            g_lua.pushnumber(L, kv.first);
            push_font_metrics(L, kv.second);
            return 2;
        }
    if (int(g_fonts.size()) >= kMaxFonts) return nil_why(L, "font: too many fonts (8); font_free one first");
    wlock();
    float const f = g_fonts.empty() ? g_view_f : g_font_f, S = g_fonts.empty() ? scale_for(g_font_rt) : g_font_S;
    wunlock();
    FontFace face;
    std::string err;
    if (!open_face(name, float(size), int(weight), f, S, face, err)) return nil_why(L, err.c_str());
    LoosePics loose;
    int const handle = g_store.next;
    Picture& p = loose.pics[handle];
    page_picture(face.page, p);
    std::uint64_t const job = p.job;
    std::vector<FontPage> const page = p.font;
    fonts_changed();
    wlock();
    g_fonts[handle] = std::move(face);
    ++g_store.next;
    std::swap(g_store.pics[handle], p);
    g_font_f = f;
    g_font_S = S;
    wunlock();
    if (job) queue_decode(job, handle, std::string(), std::vector<unsigned char>(), 0, 0, page);
    g_lua.pushnumber(L, handle);
    push_font_metrics(L, g_fonts[handle]);
    return 2;
}

// font_have(name) -> true | false. It touches none of the module's state, so it neither waits for a lock nor makes the
// open fonts again (service_wants), and it answers before start() too.
int __cdecl l_font_have(lua_State* L) {
    std::size_t n = 0;
    char const* const s = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTString ? g_lua.tolstring(L, 1, &n) : nullptr;
    std::string err;
    g_lua.pushboolean(L, s && font_have(std::string(s, n), err) ? 1 : 0);
    return 1;
}

// font_metrics(handle) -> metrics | nil, why: again, after screen() changed the scale
int __cdecl l_font_metrics(lua_State* L) {
    service_wants();
    auto const it = font_arg(L);
    if (it == g_fonts.end()) return nil_why(L, "font_metrics: no such font");
    push_font_metrics(L, it->second);
    return 1;
}

// font_w(handle, text) -> the width of a UTF-8 string in Lua units | nil, why
int __cdecl l_font_w(lua_State* L) {
    auto const it = font_arg(L);
    if (it == g_fonts.end() || g_lua.gettop(L) < 2 || g_lua.type(L, 2) != kTString) return nil_why(L, "font_w expects (font, text)");
    std::size_t n = 0;
    char const* const s = g_lua.tolstring(L, 2, &n);
    g_lua.pushnumber(L, face_width(it->second, std::string(s, n)));
    return 1;
}

// font_free(handle) -> true | nil, why
int __cdecl l_font_free(lua_State* L) {
    auto const it = font_arg(L);
    if (it == g_fonts.end()) return nil_why(L, "font_free: no such font");
    int const h = it->first;
    fonts_changed();
    std::vector<DecodeJob> trash;
    std::vector<DecodeDone> trash_done;
    wlock();
    Picture& p = g_store.pics[h];
    nc_release(p.held);
    cancel_decode(p.job, trash, trash_done);
    g_store.free(h);
    g_be.drop(h);
    g_want.erase(h);
    g_failed.erase(h);
    g_fonts.erase(it);
    if (g_fonts.empty()) g_font_f = g_font_S = 0;
    wunlock();
    g_lua.pushboolean(L, 1);
    return 1;
}

// wintype(n) -> true | nil, why: draw in window type n (1-8) from now on: that type's art and frame
// recipe (ROM/0/(13+n).DAT), loaded here on the Lua thread; every layer is rebuilt with the new
// recipe (outside the lock, then swapped in) and the atlas re-uploaded on the next frame. Before
// start(), only remembered for it.
int __cdecl l_wintype(lua_State* L) {
    service_wants();
    double const n = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    if (!(n >= 1 && n <= 8 && n == std::floor(n))) return nil_why(L, "wintype expects 1-8");
    if (g_ffxi.empty()) {
        g_window_type = int(n);
        g_lua.pushboolean(L, 1);
        return 1;
    }
    // 1.2.1: a type's atlas some module holds in the cache is held for this module too (nc_hold) and
    // not decoded: no sweep can release it before this module's frame attaches it (1.2.0 decoded
    // every time for that reason: a run of type switches leaves unheld atlases over the budget).
    // Otherwise decoded here, as before (a window type switch is rare; the frame needs the atlas).
    NcRef held {nullptr, -1, 0, 0, 0, 0};
#if defined(NUI_FAULT_ALWAYS_DECODE)      // self-test: 1.2.0
    bool const hit = false;
#else
    bool const hit = nc_hold(atlas_key(int(n), g_store.install), &held) == NC_HIT;
#endif
    // 1.3.1 (review R2): a throw before the swap below (out of memory in the load or a layer rebuild)
    // frees the new Assets and gives the hold back on the way to the barrier; both used to stay until
    // stop(). On every other path the hold is already given back or swapped by then, and this is a no-op.
    struct GiveBack {
        NcRef& ref;
#ifndef NUI_FAULT_LOAD_LEAKS
        ~GiveBack() { nc_release(ref); }
#else
        ~GiveBack() {}                   // self-test: the hold is kept
#endif
    } give_back {held};
    AssetsPtr fresh(new Assets());
    bool const pixels = !hit;
    long long const d0 = qpc();
    // 1.2.10: the window art no longer has to be there (ui.cpp draws a plain frame without it), so
    // a type whose DAT cannot be read is still switched to rather than refused
    if (!fresh->load(g_ffxi, int(n), 39542, pixels, g_assets)) {
        std::string const msg = "wintype: assets missing: " + fresh->log;
        nc_release(held);
        return nil_why(L, msg.c_str());
    }
    if (pixels) {
        long long const dt = qpc() - d0;
        ++g_pw.decodes;
        g_pw.t_decode += dt;
        if (dt > g_pw.t_decode_max) g_pw.t_decode_max = dt;
    } else {
        ++g_pw.holds;
    }
    std::vector<std::pair<int, DrawList>> rebuilt;
    for (int i = 1; i <= kLayers; ++i)
        if (g_layers[i].used) {
            rebuilt.emplace_back(i, DrawList());
#ifndef NUI_FAULT_SCROLL_STALE            // self-test: the boxes of the old type's art kept
            g_layers[i].extents.clear();
#endif
            build_layer(g_layers[i], rebuilt.back().second, *fresh);
        }
    wlock();
    Assets* old = g_assets;
    g_assets = fresh.release();
    g_window_type = int(n);
    std::swap(g_atlas_held, held);       // the previous type's hold, if never attached, is given back below
    nc_release(held);
    g_be.drop(kTexAtlas);                // next frame: this type's atlas (the hold, or from the cache)
    g_want.erase(kTexAtlas);
    g_failed.erase(kTexAtlas);
    g_atlas_failed = false;
    for (auto& r : rebuilt) {
        std::swap(g_layers[r.first].dl, r.second);
        g_layers[r.first].key = ++g_next_key;
    }
    wunlock();
    delete old;
    g_lua.pushboolean(L, 1);
    return 1;
}

// Fallback if read_config fails on a future client: wtfind(v) narrows
// candidates in FFXiMain's writable sections as a memory scanner does: the first call (or
// wtfind(v, true)) keeps every byte equal to v (1-based) or v - 1 (0-based); each later call, made
// after switching the type in the game's Config, keeps those that now read the new value in the same
// encoding. -> count, {"rva:enc", ...} (up to 16). wtwatch(rva, enc) then follows one: wtread() ->
// the type (1-8) or nil.
struct Cand {
    std::uint32_t rva;
    unsigned char enc;                   // 1 = stored 1-based, 0 = stored 0-based
};
std::vector<Cand> g_cands;
bool g_cands_started = false;
std::uintptr_t g_wt_addr = 0;
int g_wt_enc = 1;

int __cdecl l_wtfind(lua_State* L) {
    double const v = g_lua.gettop(L) >= 1 && g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : 0;
    bool const restart = g_lua.gettop(L) >= 2 && g_lua.toboolean(L, 2);
    if (!(v >= 1 && v <= 8 && v == std::floor(v))) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "wtfind expects the window type now set in Config (1-8)");
        return 2;
    }
    std::uintptr_t const base = ffxi_base();
    if (!base) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "FFXiMain.dll is not loaded");
        return 2;
    }
    auto const one = static_cast<unsigned char>(v), zero = static_cast<unsigned char>(v - 1);
    if ((restart || !g_cands_started) && v == 1) {
        g_lua.pushnil(L);   // 0-based type 1 is a zero byte: most of .data
        g_lua.pushstring(L, "start the search from a window type other than 1");
        return 2;
    }
    if (restart || !g_cands_started) {
        g_cands.clear();
        g_cands_started = true;
        for (Section const& sec : ffxi_sections()) {
            if (!sec.write || sec.exec) continue;
            each_readable_run(sec.start, sec.start + sec.size, [&](std::uintptr_t a, unsigned char const* b, std::size_t n) {
                for (std::size_t i = 0; i < n; ++i) {
                    if (b[i] == one) g_cands.push_back({std::uint32_t(a + i - base), 1});
                    else if (b[i] == zero) g_cands.push_back({std::uint32_t(a + i - base), 0});
                }
            });
        }
    } else {
        std::vector<Cand> keep;
        for (Cand const& c : g_cands) {
            std::uintptr_t const a = base + c.rva;
            if (!span_readable(a, 1)) continue;
            unsigned char const b = *reinterpret_cast<unsigned char const*>(a);
            if ((c.enc == 1 && b == one) || (c.enc == 0 && b == zero)) keep.push_back(c);
        }
        g_cands.swap(keep);
    }
    g_lua.pushnumber(L, double(g_cands.size()));
    g_lua.createtable(L, 16, 0);
    for (std::size_t i = 0; i < g_cands.size() && i < 16; ++i) {
        char b[32];
        std::snprintf(b, sizeof(b), "%08lx:%d", (unsigned long)g_cands[i].rva, int(g_cands[i].enc));
        g_lua.pushstring(L, b);
        g_lua.rawseti(L, -2, int(i) + 1);
    }
    return 2;
}

// wtwatch(rva, enc) or wtwatch() to stop -> true | nil, why
int __cdecl l_wtwatch(lua_State* L) {
    if (g_lua.gettop(L) < 1 || g_lua.type(L, 1) == kTNil) {
        g_wt_addr = 0;
        g_lua.pushboolean(L, 1);
        return 1;
    }
    double const rva = g_lua.type(L, 1) == kTNumber ? g_lua.tonumber(L, 1) : -1;
    double const enc = g_lua.gettop(L) >= 2 && g_lua.type(L, 2) == kTNumber ? g_lua.tonumber(L, 2) : 1;
    std::uintptr_t const base = ffxi_base();
    if (!base || !(rva >= 0 && rva < 0x2000000 && rva == std::floor(rva)) || !(enc == 0 || enc == 1)) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "wtwatch expects (rva, enc 0|1) with the game loaded");
        return 2;
    }
    g_wt_addr = base + std::uintptr_t(rva);
    g_wt_enc = int(enc);
    g_lua.pushboolean(L, 1);
    return 1;
}

// wtread() -> the window type set in the game's Config (1-8), source ("config" | "watch") | nil
int __cdecl l_wtread(lua_State* L) {
    service_wants();
    int v = -1;
    if (!g_wt_addr && read_config(18, v) && v >= 0 && v <= 7) {
        g_lua.pushnumber(L, v + 1);
        g_lua.pushstring(L, "config");
        return 2;
    }
    if (!g_wt_addr || !span_readable(g_wt_addr, 1)) {
        g_lua.pushnil(L);
        return 1;
    }
    int const t = *reinterpret_cast<unsigned char const*>(g_wt_addr) + (g_wt_enc == 0 ? 1 : 0);
    if (t < 1 || t > 8) {
        g_lua.pushnil(L);
        return 1;
    }
    g_lua.pushnumber(L, t);
    g_lua.pushstring(L, "watch");
    return 2;
}

void set_num(lua_State* L, char const* k, double v) { g_lua.pushnumber(L, v); g_lua.setfield(L, -2, k); }
void set_str(lua_State* L, char const* k, char const* v) { g_lua.pushstring(L, v); g_lua.setfield(L, -2, k); }
void set_bool(lua_State* L, char const* k, bool v) { g_lua.pushboolean(L, v ? 1 : 0); g_lua.setfield(L, -2, k); }

char const* hook_state_name(int st) {
    switch (st) {
    case UIHOOK_LIVE: return "live";
    case UIHOOK_WAIT: return "waiting";
    case UIHOOK_BLOCKED: return "blocked";
    default: return "no bus";
    }
}

int __cdecl l_status(lua_State* L) {
    service_wants();
    char buf[64];
    g_lua.createtable(L, 0, 52);
    set_str(L, "version", g_cfg->version);
    set_bool(L, "running", g_running);
    set_str(L, "message", g_status);
    set_str(L, "hook", g_bus ? g_bus->status : "not attached");
    set_str(L, "hook_state", hook_state_name(uihook_state(g_bus)));
    {
        char line[512];
        uihook_describe(g_bus, line, sizeof(line));
        set_str(L, "describe", g_bus ? line : "not attached");
    }
    if (g_bus) {
        set_num(L, "clients", uihook_active_clients(g_bus));
        set_num(L, "installs", g_bus->installs);
        set_bool(L, "owner", g_slot >= 0 && g_bus->owner_slot == g_slot);
        set_num(L, "owner_rev", g_bus->owner_rev);
        set_num(L, "rev", UIHOOK_REV);
        std::snprintf(buf, sizeof(buf), "%08lx", (unsigned long)g_bus->site);
        set_str(L, "site", buf);
    }
    set_num(L, "slot", g_slot);
    set_num(L, "native_errors", g_native_errors);     // 1.2.5: calls and frames an exception ended (HOST-1)
#ifdef NUI_TEST_CLOCK
    set_num(L, "test_assets_live", assets_live());   // test (test_render "ex"): Assets objects alive
#endif
    set_num(L, "final_render", g_final_render);       // 1.2.5: stops given back on the render thread (REND-5)
    wlock();
    set_num(L, "pending_releases", double(g_be.pending.size()));   // 1.2.5: private textures waiting for a draw
    // 1.2.6 (review HOST-4): running, and not held back by a failed atlas upload (true again by itself
    // once the retry after the backoff succeeds). Consumers gate their input on it.
    set_bool(L, "drawing", g_running && !g_atlas_failed);
    wunlock();
    std::snprintf(buf, sizeof(buf), "%08lx", (unsigned long)g_last_device);
    set_str(L, "device", buf);
    set_bool(L, "device_ok", g_last_device != 0 && g_devcheck.ok);
    set_num(L, "calls", g_calls);
    set_num(L, "drawn", g_drawn);
    set_num(L, "no_device", g_no_device);
    set_num(L, "drawn_batches", g_drawn_batches);           // in the last frame drawn; `batches` below is what was built
    set_num(L, "uploads", g_uploads);
    set_num(L, "rebuilds", g_rebuilds);
    set_num(L, "last_us", g_last_us);
    set_num(L, "max_us", g_max_us);
    set_num(L, "build_us", g_build_us);
    set_str(L, "prof_rule", g_fallback ? "all" : "bb");     // 1.2.0: draw on the back-buffer call only, or on every call
    set_bool(L, "bb_fallback", g_fallback);
    {
        wlock();
        double quads = 0, batches = 0, vbytes = 0;
        int layers = 0;
        for (int i = 1; i <= kLayers; ++i)
            if (g_layers[i].used) {
                ++layers;
                quads += double(g_layers[i].dl.v.size() / 6);
                batches += double(g_layers[i].dl.batches.size());
                vbytes += double(g_layers[i].dl.v.capacity() * sizeof(Vtx));
            }
        for (auto const& x : g_be.xcache) vbytes += double(x.v.capacity() * sizeof(Vtx));
        double tex_kb = 0, cpu_kb = 0, shared_kb = 0;
        int n_shared = 0, n_private = 0;
        for (auto const& kv : g_be.tex) {
            double const kb = double(kv.second.w) * kv.second.h * 4 / 1024;
            tex_kb += kb;
            if (kv.second.ref.entry >= 0) { ++n_shared; shared_kb += kb; } else { ++n_private; }
        }
        for (auto const& kv : g_store.pics) cpu_kb += double(kv.second.px.capacity()) * 4 / 1024;
        for (auto const& kv : g_store.icons) cpu_kb += double(kv.second.px.capacity()) * 4 / 1024;
        int pages = 0, page_icons = 0;
        if (g_pages) {
            page_icons = g_pages->drawn;
            for (int i = 0; i < kMaxPages; ++i) pages += g_be.has(page_handle(i));
            for (auto const& c : g_pages->cells) cpu_kb += double(c.px.capacity()) * 4 / 1024;
        }
        if (g_assets) cpu_kb += double(g_assets->atlas.capacity()) * 4 / 1024;
        int const pics = int(g_store.pics.size());
        std::snprintf(buf, sizeof(buf), "%08lx", (unsigned long)reinterpret_cast<std::uintptr_t>(g_be.get(kTexAtlas)));
        std::string const atlas_ptr = buf;
        int const icons = int(g_icons.size());
        wunlock();
        // the shared texture cache (C.9): this module's view, then the process-wide counters
        NcStatus cs;
        nc_status(&cs);
        g_lua.createtable(L, 0, 24);
        set_bool(L, "shared", cs.shared != 0);
        set_str(L, "why", cs.why);
        set_num(L, "slot", cs.slot);
        set_num(L, "gen", cs.gen);
        set_num(L, "shared_textures", n_shared);
        set_num(L, "private_textures", n_private);
        set_num(L, "shared_kb", shared_kb);
        set_num(L, "my_shared_refs", cs.my_shared);
        set_num(L, "my_private_refs", cs.my_private);
        set_num(L, "hits", g_hits);
        set_num(L, "creates", g_creates);
        set_num(L, "privates", g_privates);
        set_num(L, "busy", g_busy);
        set_num(L, "skipped", g_skipped);
        set_num(L, "resets", g_resets);
        set_str(L, "atlas_ptr", atlas_ptr.c_str());
        set_num(L, "icons", icons);
        set_num(L, "live_entries", cs.live_entries);
        set_num(L, "live_kb", double(cs.live_bytes) / 1024);
        set_num(L, "unheld_kb", double(cs.unheld_bytes) / 1024);
        set_num(L, "all_creates", cs.creates);
        set_num(L, "all_hits", cs.hits);
        set_num(L, "fallbacks", cs.fallbacks);
        set_num(L, "max_rev", cs.max_rev);
        g_lua.createtable(L, int(cs.clients), 0);
        for (long i = 0; i < cs.clients; ++i) {
            g_lua.pushstring(L, cs.client_names[i]);
            g_lua.rawseti(L, -2, int(i) + 1);
        }
        g_lua.setfield(L, -2, "clients");
        g_lua.setfield(L, -2, "cache");
        set_num(L, "layers", layers);
        set_num(L, "quads", quads);
        set_num(L, "batches", batches);
        set_num(L, "grey_ok", g_be.grey_caps);        // 1.1.0: 1 grey drawn grey, 0 in colour (device lacks the ops), -1 no frame yet
        set_num(L, "vertex_kb", vbytes / 1024);
        set_num(L, "texture_kb", tex_kb);
        set_num(L, "cpu_pixels_kb", cpu_kb);
        set_num(L, "pictures", pics - int(g_fonts.size()));
        set_num(L, "fonts", double(g_fonts.size()));
        set_num(L, "decodes_pending", pictures_pending());       // 1.2.1: pictures queued for or on the decode thread
        set_num(L, "icons_pending", g_icon_jobs);     // icons, the same
        set_bool(L, "icon_pages", g_pages != nullptr);
        set_num(L, "pages", pages);                  // icon pages: textures now, and the icons layers draw from them
        set_num(L, "page_icons", page_icons);
    }
    set_num(L, "rt_w", g_rt_w);
    set_num(L, "rt_h", g_rt_h);
    set_num(L, "screen_w", g_screen_w);
    set_num(L, "screen_h", g_screen_h);
    set_num(L, "scale", g_scale);
    set_num(L, "view_f", g_view_f);
    set_num(L, "window_type", g_window_type);
    {
        int v = -1;
        set_bool(L, "config_read", read_config(18, v));        // also runs the one-time search
        std::snprintf(buf, sizeof(buf), "%08lx", (unsigned long)config_global());
        set_str(L, "cfg_ptr", buf);
    }
    {
        int uw = 0, uh = 0;
        set_bool(L, "ui_found", read_ui_size(uw, uh));
        set_num(L, "ui_w", uw);
        set_num(L, "ui_h", uh);
        std::snprintf(buf, sizeof(buf), "%08lx", (unsigned long)ui_size_global());
        set_str(L, "ui_ptr", buf);
    }
    set_bool(L, "scale_auto", g_scale_auto);
    set_str(L, "assets", g_assets ? g_assets->log.c_str() : "not loaded");
    return 1;
}

// prof() -> table (1.2.0): the profiler's counters since the last prof() (then reset). A copy of a
// few PODs; the render thread waits at most for that copy. See host.hpp for the fields.
int __cdecl l_prof(lua_State* L) {
    service_wants();
    ProfRender r;
    if (g_lock_ready) EnterCriticalSection(&g_plock);
    r = g_pr;
    std::memset(&g_pr, 0, sizeof(g_pr));
    g_pr.tid = r.tid;
    if (g_lock_ready) LeaveCriticalSection(&g_plock);
    ProfWorker const w = g_pw;
    long long const now = qpc();
    std::memset(&g_pw, 0, sizeof(g_pw));
    g_pw.t0 = now;
    g_pw.tid = w.tid;
    double const draws = r.draws ? double(r.draws) : 1.0;
    g_lua.createtable(L, 0, 64);
    set_num(L, "wall_ms", us_of(now - w.t0) / 1000);
    // render thread: calls into the wrapper and which of them drew
    set_num(L, "calls", r.calls);
    set_num(L, "draws", r.draws);
    set_num(L, "calls_bb", r.calls_bb);
    set_num(L, "calls_other", r.calls_other);
    set_num(L, "no_device", r.no_device);
    set_bool(L, "bb_fallback", g_fallback);
    set_num(L, "bb_fallback_n", r.bb_fallback_n);
    set_num(L, "fallback_draws", r.fallback_draws);
    g_lua.createtable(L, 8, 0);
    int k = 0;
    for (RtSize const& s : r.rt)
        if (s.n) {
            g_lua.createtable(L, 0, 3);
            set_num(L, "w", s.w);
            set_num(L, "h", s.h);
            set_num(L, "n", s.n);
            g_lua.rawseti(L, -2, ++k);
        }
    g_lua.setfield(L, -2, "rt_sizes");
    set_num(L, "rt_more", r.rt_more);
    set_num(L, "us_draw_avg", us_of(r.t_draw) / draws);
    set_num(L, "us_draw_max", us_of(r.t_draw_max));
    set_num(L, "us_skip", us_of(r.t_skip));
    set_num(L, "wait_avg_us", r.calls ? us_of(r.t_wait) / double(r.calls) : 0);
    set_num(L, "wait_max_us", us_of(r.t_wait_max));
    set_num(L, "waits_over_50", r.waits_50);
    set_num(L, "batches", double(r.batches) / draws);
    set_num(L, "draw_calls", double(r.dps) / draws);
    set_num(L, "verts", double(r.verts) / draws);
    set_num(L, "xform_builds", r.xform_builds);
    set_num(L, "uploads", r.uploads);
    set_num(L, "us_upload_max", us_of(r.t_upload_max));
    set_num(L, "reads_render", r.reads);
    set_num(L, "us_read_render", us_of(r.t_read));
    set_num(L, "us_read_render_max", us_of(r.t_read_max));
    set_num(L, "wants", r.wants);
    set_num(L, "held_attached", r.held);
    set_num(L, "capped", r.capped);                 // draws that left new textures or icons for the next one
    set_num(L, "cell_fills", r.cell_fills);         // icons put on pages
    set_num(L, "render_tid", r.tid);
    // worker (Lua) thread
    set_num(L, "layers", w.layers);
    set_num(L, "removes", w.removes);
    set_num(L, "layer_us_avg", w.layers ? us_of(w.t_layer) / double(w.layers) : 0);
    set_num(L, "layer_us_max", us_of(w.t_layer_max));
    set_num(L, "layer_pos", w.layer_pos);
    set_num(L, "pos_same", w.pos_same);
    set_num(L, "cmds", w.cmds);
    set_num(L, "builds", w.builds);
    set_num(L, "us_build", us_of(w.t_build));
    set_num(L, "w_locks", w.locks);
    set_num(L, "w_wait_avg_us", w.locks ? us_of(w.t_wait) / double(w.locks) : 0);
    set_num(L, "w_wait_max_us", us_of(w.t_wait_max));
    set_num(L, "w_waits_over_50", w.waits_50);
    set_num(L, "w_hold_avg_us", w.locks ? us_of(w.t_hold) / double(w.locks) : 0);
    set_num(L, "w_hold_max_us", us_of(w.t_hold_max));
    set_num(L, "reads_worker", w.reads);
    set_num(L, "us_read_worker", us_of(w.t_read));
    set_num(L, "us_read_worker_max", us_of(w.t_read_max));
    // 1.2.1: pictures and atlases: holds (no decode), decodes on this thread, the decode thread
    set_num(L, "tex_loads", w.tex_loads);
    set_num(L, "us_tex_load_max", us_of(w.t_tex_load_max));
    set_num(L, "tex_load_read_max", double(w.tex_read_max));     // 1.2.6: bytes, the most one tex_load read here
    set_num(L, "holds", w.holds);
    set_num(L, "decodes_worker", w.decodes);
    set_num(L, "us_decode_worker", us_of(w.t_decode));
    set_num(L, "us_decode_worker_max", us_of(w.t_decode_max));
    set_num(L, "font_opens", w.font_opens);
    set_num(L, "us_font_max", us_of(w.t_font_max));
    {
        EnterCriticalSection(&g_qlock);
        unsigned long const dn = g_dec_n, df = g_dec_fail, dc = g_dec_cancel;
        long long const dt = g_dec_t, dm = g_dec_t_max;
        unsigned long const dfont = g_dec_font;
        g_dec_n = g_dec_fail = g_dec_cancel = g_dec_font = 0;
        g_dec_t = g_dec_t_max = 0;
        unsigned long const cn = g_cut_n, cf = g_cut_fail;
        long long const ct = g_cut_t, cm = g_cut_t_max;
        g_cut_n = g_cut_fail = 0;
        g_cut_t = g_cut_t_max = 0;
        LeaveCriticalSection(&g_qlock);
        set_num(L, "decodes_bg", dn);
        set_num(L, "font_pages_bg", dfont);
        set_num(L, "us_decode_bg", us_of(dt));
        set_num(L, "us_decode_bg_max", us_of(dm));
        set_num(L, "decode_failed", df);
        set_num(L, "decode_cancelled", dc);
        set_num(L, "decodes_pending", pictures_pending());
        set_num(L, "icons_bg", cn);                  // icons cut there
        set_num(L, "us_icons_bg", us_of(ct));
        set_num(L, "us_icons_bg_max", us_of(cm));
        set_num(L, "icons_failed", cf);
        set_num(L, "icons_pending", g_icon_jobs);
        prune_threads();
        set_num(L, "decode_threads", double(g_threads.size()));
    }
    set_num(L, "worker_tid", GetCurrentThreadId());
    return 1;
}

// us() -> microseconds since the module was opened, from the performance counter (1.2.0). Whole
// microseconds converted in integers, so the number is exact whatever the thread's FPU precision;
// a difference of two readings is exact below 2^24 us (16 s) even at 24-bit precision.
int __cdecl l_us(lua_State* L) {
    long long const t = qpc() - g_qpc0;
    long long const us = (t / g_qpc_f) * 1000000 + ((t % g_qpc_f) * 1000000) / g_qpc_f;
    g_lua.pushnumber(L, double(us));
    return 1;
}

// screen(w, h [, auto [, f [, ui_w]]]) -> true, f | nil, why: the coordinate space Lua draws in (window px, Windower's
// x_res / y_res, when f is 1). With auto, the draw is scaled by render-target width / w; otherwise drawn
// 1:1. f (0.25-4) multiplies that: one of Lua's units is f screen px (the game's UI scale, or a simulated
// screen). Windower's mouse event is in UI px (ui_x_res), not window px: one mouse px is
// (x_res / ui_x_res) / f Lua units, the same only at UI Scale 1 (docs/lua-api.md, screen()); with ui_w (ui_x_res)
// mouse() does that. f outside its limits is the nearest one, and the f in use comes back.
int __cdecl l_screen(lua_State* L) {
    service_wants();
    if (g_lua.gettop(L) < 2 || g_lua.type(L, 1) != kTNumber || g_lua.type(L, 2) != kTNumber) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "screen expects (w, h [, auto])");
        return 2;
    }
    double const w = g_lua.tonumber(L, 1), h = g_lua.tonumber(L, 2);
    if (!(w >= 0 && w <= 16384 && h >= 0 && h <= 16384)) {
        g_lua.pushnil(L);
        g_lua.pushstring(L, "screen size out of range");
        return 2;
    }
    double f = 1.0, ui_w = 0;
    if (g_lua.gettop(L) >= 4 && g_lua.type(L, 4) != kTNil) {
        f = g_lua.type(L, 4) == kTNumber ? g_lua.tonumber(L, 4) : HUGE_VAL;
#ifndef NUI_FAULT_VIEW_F_ANY              // self-test: what is no number is let through
        if (!std::isfinite(f)) return nil_why(L, "screen: f must be a finite number");
#endif
#ifndef NUI_FAULT_VIEW_F_ONE
        f = std::min(4.0, std::max(0.25, f));
#else
        if (!(f >= 0.25 && f <= 4.0)) f = 1.0;     // self-test: outside the limits it silently counts as 1, as it did
#endif
    }
    if (g_lua.gettop(L) >= 5 && g_lua.type(L, 5) != kTNil) {
        ui_w = g_lua.type(L, 5) == kTNumber ? g_lua.tonumber(L, 5) : 0;
        if (!(ui_w > 0 && ui_w <= 16384)) return nil_why(L, "screen: ui_w must be Windower's ui_x_res");
    }
    wlock();
    g_screen_w = int(w);
    g_screen_h = int(h);
    g_scale_auto = g_lua.gettop(L) >= 3 && g_lua.toboolean(L, 3);
    g_view_f = float(f);
    wunlock();
#ifndef NUI_FAULT_MOUSE_UI_PX
    g_mouse_f = ui_w > 0 ? w / ui_w / f : 0;
#else
    g_mouse_f = ui_w > 0 ? 1 / f : 0;     // self-test: the event taken for window px
#endif
    fonts_follow();                       // fonts are made for the scale
    g_lua.pushboolean(L, 1);
    g_lua.pushnumber(L, f);
    return 2;
}

// mouse(x, y) -> x, y | nil, why: the position of Windower's mouse event in the units layers are drawn in. No lock,
// no file, nothing allocated: the game waits for the handler that calls it.
int __cdecl l_mouse(lua_State* L) {
    if (g_lua.gettop(L) < 2 || g_lua.type(L, 1) != kTNumber || g_lua.type(L, 2) != kTNumber)
        return nil_why(L, "mouse expects (x, y)");
    if (!(g_mouse_f > 0)) return nil_why(L, "mouse: screen() was not given ui_w, Windower's ui_x_res");
    g_lua.pushnumber(L, g_lua.tonumber(L, 1) * g_mouse_f);
    g_lua.pushnumber(L, g_lua.tonumber(L, 2) * g_mouse_f);
    return 2;
}

// 1.2.5 (review HOST-1): every Lua function is called through a guard. An exception (out of memory)
// leaves any lock the Lua thread holds and returns nil plus a reason, the API's usual failure shape.
int guard_call(lua_CFunction f, lua_State* L) {
    char const* why = "native error";
    try {
        return f(L);
    } catch (std::bad_alloc const&) {
        why = "out of memory";
    } catch (...) {
    }
    InterlockedIncrement(&g_native_errors);
    leave_held_locks();
    g_lua.pushnil(L);
    g_lua.pushstring(L, why);
    return 2;
}

template <lua_CFunction F>
int __cdecl guarded(lua_State* L) {
    return guard_call(F, L);
}

// the module's own functions (host_open's extra), each behind one of these fixed slots
constexpr int kExtraSlots = 16;
lua_CFunction g_extra_fn[kExtraSlots] = {};
template <int I>
int __cdecl guarded_extra(lua_State* L) {
    return guard_call(g_extra_fn[I], L);
}
lua_CFunction const g_extra_tramp[kExtraSlots] = {
    guarded_extra<0>, guarded_extra<1>, guarded_extra<2>, guarded_extra<3>, guarded_extra<4>, guarded_extra<5>,
    guarded_extra<6>, guarded_extra<7>, guarded_extra<8>, guarded_extra<9>, guarded_extra<10>, guarded_extra<11>,
    guarded_extra<12>, guarded_extra<13>, guarded_extra<14>, guarded_extra<15>};

}  // namespace

// The Lua state closing with the module still running: the addon's unload handler failed, or the addon had an error
// while it loaded. lua_close then frees the DLL (package's own __gc), and DllMain may not wait, so the code would
// go while the render thread is in a draw. A userdata made here is finalised before the DLL's handle, which require made
// first (Lua finalises in reverse order of creation): it stops the module as stop() does, on the Lua thread, with
// the waits. Only the last one made counts: a DLL opened by two states goes with the last to close, and start() makes
// another when the last one's state has closed. FreeLibrary by anything but lua_close has no such guard: do not call it
// while a frame can be drawn (nothing in the game does).
void* g_close_guard = nullptr;
int __cdecl l_closing(lua_State* L) {
    void* const* const ud = static_cast<void* const*>(g_lua.touserdata(L, 1));
    if (!ud || *ud != g_close_guard) return 0;
    g_close_guard = nullptr;
    // the process is ending: the render thread is gone, perhaps with a lock held, and nothing draws any more
    using ending_fn = BOOLEAN(WINAPI*)();
    ending_fn const ending = reinterpret_cast<ending_fn>(reinterpret_cast<void*>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlDllShutdownInProgress")));
    if (ending && ending()) return 0;
    l_stop(L);
#ifndef NUI_FAULT_CLOSE_NO_WAIT           // self-test: only stop()'s own wait
    // the render thread can still be in this module's dispatcher, in the draw of another module it calls: stop() gives up
    // on that after about 0.3 s, which a frame can pass while the game loads. Here the code goes, so longer
    if (g_bus && InterlockedCompareExchange(&g_bus->in_flight, 0, 0) != 0) {
        for (DWORD const t0 = GetTickCount(); GetTickCount() - t0 < 5000 && InterlockedCompareExchange(&g_bus->in_flight, 0, 0) != 0;) Sleep(1);
        Sleep(10);                        // and out of its last instructions
    }
#endif
    return 0;
}

void guard_close(lua_State* L) {
#ifdef NUI_FAULT_NO_CLOSE_GUARD           // self-test: a state that closes frees the DLL under a draw
    return;
#endif
    if (!g_lua.newuserdata || !g_lua.setmetatable || !g_lua.touserdata) return;
    int const top = g_lua.gettop(L);
    void** const ud = static_cast<void**>(g_lua.newuserdata(L, sizeof(void*)));
    *ud = g_close_guard = ud;
    g_lua.createtable(L, 0, 1);
    g_lua.pushcclosure(L, guarded<l_closing>, 0);
    g_lua.setfield(L, -2, "__gc");
    g_lua.setmetatable(L, -2);
    char key[32];                         // its own key, so none is ever collected before the state closes
    std::snprintf(key, sizeof(key), "nui %p", static_cast<void*>(ud));
    g_lua.setfield(L, kLuaRegistryIndex, key);
    g_lua.settop(L, top);
}

int host_open(lua_State* L, HostConfig const& cfg, HostFn const* extra, int n_extra) {
    if (!bind_lua()) return 0;
    g_cfg = &cfg;
    pad_set_name(cfg.name);
    key_set_name(cfg.name);
    if (!g_lock_ready) {
        InitializeCriticalSection(&g_lock);
        InitializeCriticalSection(&g_plock);
        InitializeCriticalSection(&g_qlock);
        g_lock_ready = true;
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        g_qpc_f = f.QuadPart > 0 ? f.QuadPart : 1;
        g_qpc_us = 1e6 / double(g_qpc_f);
        g_qpc0 = qpc();
        g_pw.t0 = g_qpc0;
    }
    guard_close(L);
    g_lua.createtable(L, 0, 40 + (n_extra > 0 ? n_extra : 0));
    static HostFn const fns[] = {{"version", guarded<l_version>}, {"start", guarded<l_start>}, {"stop", guarded<l_stop>},
                                 {"order", guarded<l_order>},
                                 {"status", guarded<l_status>}, {"screen", guarded<l_screen>}, {"mouse", guarded<l_mouse>}, {"layer", guarded<l_layer>},
                                 {"layer_pos", guarded<l_layer_pos>}, {"tex_load", guarded<l_tex_load>},
                                 {"tex_free", guarded<l_tex_free>},
                                 {"font", guarded<l_font>}, {"font_have", guarded<l_font_have>}, {"font_metrics", guarded<l_font_metrics>},
                                 {"font_w", guarded<l_font_w>}, {"font_free", guarded<l_font_free>},
                                 {"icon", guarded<l_icon>}, {"icon_pages", guarded<l_icon_pages>},
                                 {"icon_pixels", guarded<l_icon_pixels>}, {"metrics", guarded<l_metrics>},
                                 {"wintype", guarded<l_wintype>}, {"wtfind", guarded<l_wtfind>},
                                 {"wtwatch", guarded<l_wtwatch>}, {"wtread", guarded<l_wtread>},
                                 {"prof", guarded<l_prof>}, {"us", guarded<l_us>},
                                 // the controller (pad.hpp)
                                 {"pad_start", guarded<l_pad_start>}, {"pad", guarded<l_pad>},
                                 {"pad_capture", guarded<l_pad_capture>}, {"pad_chord", guarded<l_pad_chord>},
                                 {"pad_config", guarded<l_pad_config>},
                                 {"pad_status", guarded<l_pad_status>}, {"pad_stop", guarded<l_pad_stop>},
                                 // keys hidden from the game alone (key.hpp)
                                 {"key_start", guarded<l_key_start>}, {"key_hide", guarded<l_key_hide>},
                                 {"key_status", guarded<l_key_status>}, {"key_stop", guarded<l_key_stop>}};
    for (HostFn const& fn : fns) {
        g_lua.pushcclosure(L, fn.f, 0);
        g_lua.setfield(L, -2, fn.name);
    }
    for (int i = 0; extra && i < n_extra; ++i) {
        lua_CFunction f = extra[i].f;
        if (i < kExtraSlots) {            // more than 16 extra functions: the rest unguarded, as before 1.2.5
            g_extra_fn[i] = f;
            f = g_extra_tramp[i];
        }
        g_lua.pushcclosure(L, f, 0);
        g_lua.setfield(L, -2, extra[i].name);
    }
    return 1;
}

void host_detach() {
    // the one teardown that runs however the addon goes away; never wait here (loader lock). A Lua state that closed
    // has stopped the module already (guard_close), so no frame is in it now
    g_running = false;
    uihook_unregister(g_bus, g_slot, false);
    g_slot = -1;
    pad_detach();      // the pad hook's dispatch handed on before this code unmaps
    key_detach();      // and the key hook's
    nc_detach();       // holder bits and the cache client slot, lock-free; textures stay for a sweep
}

}  // namespace nui
