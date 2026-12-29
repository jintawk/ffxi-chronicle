// pages.hpp - item icons on shared pages, for a module that opts in (nui.icon_pages(true)): one texture and one
// batch per 225 icons instead of one per icon. A page is 512 x 512, private to the module (never in the shared
// cache), and holds 15 x 15 cells of 34 x 34: the 32 x 32 icon with its edge texels repeated once around it, so
// a linear sample at an icon's edge reads what CLAMP reads on a texture of its own.
//
// IconPages is the table of cells: no Direct3D and no lock of its own here (host.cpp owns both).
//   plan()     the Lua thread, no lock: a cell for every icon of a layer about to be built. Changes nothing.
//   commit()   the Lua thread, with the layer's swap, g_lock held: the plan takes effect. Never allocates.
//   the rest   g_lock held, by either thread as noted.
// A cell some layer draws is never given to another icon, so a layer that is drawn or moved keeps its quads. A
// cell given to another icon is cleared before the new layer is first drawn; until its icon is cut and filled in,
// it is transparent and its quad draws nothing.
#pragma once
#include "textures.hpp"

#include <cstdint>
#include <vector>

namespace nui {

constexpr int kPagePx = 512;
constexpr int kCellPx = kIconCell + 2;
constexpr int kPageCols = kPagePx / kCellPx;                  // 15
constexpr int kPageCells = kPageCols * kPageCols;             // 225
constexpr int kMaxPages = 8;                                  // 8 MiB, 1,800 icons; more are drawn one texture each
constexpr int kAllCells = kMaxPages * kPageCells;
constexpr std::uint32_t kPageIdleMs = 10000;                  // a page nothing draws from is given back after this
constexpr int kTexPageBase = 0x02000000;                      // page handles, above every icon handle
inline int page_handle(int page) { return kTexPageBase + page; }

struct IconPlace { int id; int cell; };                       // cell: page * kPageCells + index on the page
inline int cell_x(int cell) { return cell % kPageCells % kPageCols * kCellPx; }       // the cell's corner, px on its page;
inline int cell_y(int cell) { return cell % kPageCells / kPageCols * kCellPx; }       // the icon is at +1, +1
IconPlace const* find_place(std::vector<IconPlace> const& places, int id);            // sorted by id; null when not there

// An icon's 32 x 32 pixels -> its 34 x 34 cell.
void cell_pixels(uint32_t const* icon, uint32_t out[kCellPx * kCellPx]);

// One icon to cut on the decode thread: for a cell, or (cell -1) for the icon's own texture.
struct IconJob {
    std::uint64_t id = 0;            // never reused; 0 = cancelled
    int item = 0;
    int cell = -1;
};

struct PagePlan {
    std::vector<IconPlace> places;   // the layer's icons that have a cell, sorted by id
    std::vector<IconPlace> fresh;    // of those, the cells that change to this icon
    std::vector<int> over;           // icons without one (every page is full of drawn icons), sorted
};

struct IconPages {
    enum State : unsigned char { kFree, kWanted, kReady, kFilled, kBad };
    struct Cell {
        int id = 0;                  // the Lua thread's (read by the render thread under g_lock), as refs and used
        int refs = 0;                // layers drawing it
        std::uint64_t used = 0;      // when its last layer went, as a count
        // under g_lock, both threads:
        std::uint64_t job = 0;       // the cut this cell waits for; a result with another number is an older icon's
        State state = kFree;
        bool clear = false;          // the page still shows this cell's former icon
        std::vector<uint32_t> px;    // kReady
    };
    struct Page {
        bool open = false;           // the Lua thread's: its cells may be given out
        int drawn = 0;               // its cells with refs, written by the Lua thread under g_lock
        bool gone = false;           // under g_lock: the render thread gave its texture back (idle): close it
        bool work = false;           // under g_lock: a cell to clear or fill
        std::uint32_t idle = 0;      // when drawn became 0
    };
    std::vector<Cell> cells;
    Page page[kMaxPages];
    int drawn = 0;                   // cells with refs, all pages
    bool any_gone = false;           // some page is gone
    // icons a layer draws whose pixels went with a texture, and nobody cuts them yet
    bool wants = false, want_asked = false;
    std::uint32_t want_since = 0;

    IconPages();

    void plan(std::vector<int> const& ids, PagePlan& out);     // ids sorted, unique, each with an icon
    // The layer that drew `was` now draws p.places. next_job counts up. need gets the cuts to queue and cancel the
    // jobs no longer wanted: the caller has reserved p.places.size() and p.fresh.size() for them.
    void commit(PagePlan const& p, std::vector<IconPlace> const& was, std::uint32_t now, std::uint64_t& next_job,
                std::vector<IconJob>& need, std::vector<std::uint64_t>& cancel);
    void close_gone();                                         // the Lua thread: pages the render thread gave back
    int wanted(std::vector<IconJob>& need, std::uint64_t& next_job);   // jobs for `wants`; need has room for `drawn`
    void reset();                                              // stop(): every cell free

    // a finished cut; false when the cell no longer waits for it
    bool arrived(int cell, std::uint64_t job, bool ok, std::vector<uint32_t>& px);
    void lost(int pg);                                         // the page's texture went: what was on it is wanted again
    int live() const;                                          // pages in use
    bool idle(int pg, std::uint32_t now) const;                // nothing has drawn from it for kPageIdleMs and it is not needed
    void give_back(int pg);                                    // the render thread released an idle page

private:
    std::vector<short> where;        // item id -> cell, or -1
    std::vector<unsigned> mark;      // plan(): cells of the build in progress carry its number
    unsigned builds = 0;
    std::uint64_t uses = 0;
};

// pages for n drawn icons: enough for them and one spare, so icons just scrolled past come back at once
int pages_for(int n);

}  // namespace nui
