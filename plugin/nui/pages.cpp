// pages.cpp - see pages.hpp
#include "pages.hpp"

#include <algorithm>
#include <cstring>

namespace nui {

IconPlace const* find_place(std::vector<IconPlace> const& places, int id) {
    auto const it = std::lower_bound(places.begin(), places.end(), id, [](IconPlace const& p, int i) { return p.id < i; });
    return it != places.end() && it->id == id ? &*it : nullptr;
}

void cell_pixels(uint32_t const* icon, uint32_t out[kCellPx * kCellPx]) {
    for (int y = 0; y < kCellPx; ++y) {
        uint32_t const* const src = icon + std::min(std::max(y - 1, 0), kIconCell - 1) * kIconCell;
        uint32_t* const row = out + y * kCellPx;
        row[0] = src[0];
        std::memcpy(row + 1, src, kIconCell * 4);
        row[kCellPx - 1] = src[kIconCell - 1];
    }
#ifdef NUI_FAULT_PAGE_NO_GUTTER           // self-test: nothing around the icon
    for (int i = 0; i < kCellPx; ++i)
        out[i] = out[(kCellPx - 1) * kCellPx + i] = out[i * kCellPx] = out[i * kCellPx + kCellPx - 1] = 0;
#endif
}

int pages_for(int n) { return std::min(kMaxPages, (n + kPageCells - 1) / kPageCells + 1); }

IconPages::IconPages() : cells(std::size_t(kAllCells)), where(65536, short(-1)), mark(std::size_t(kAllCells), 0u) {}

// Every icon that has a cell keeps it, before any cell is taken. The others take a free cell; a page is opened
// while there are fewer than pages_for() the drawn icons; then the cell nothing has drawn for the longest time.
void IconPages::plan(std::vector<int> const& ids, PagePlan& out) {
    out.places.clear();
    out.fresh.clear();
    out.over.clear();
    out.places.reserve(ids.size());
    if (++builds == 0) {
        std::fill(mark.begin(), mark.end(), 0u);
        builds = 1;
    }
    int busy = drawn, open = 0;
    std::vector<int> missing;
    for (int id : ids) {
        int const c = where[std::size_t(id)];
        if (c < 0) { missing.push_back(id); continue; }
        out.places.push_back(IconPlace {id, c});
        mark[std::size_t(c)] = builds;
        if (cells[std::size_t(c)].refs == 0) ++busy;
    }
    if (missing.empty()) return;
    out.fresh.reserve(missing.size());
    std::vector<int> free;                // the next one last
    bool opened[kMaxPages] = {};
    for (int p = kMaxPages - 1; p >= 0; --p) {
        if (!page[p].open) continue;
        ++open;
        opened[p] = true;
        for (int c = (p + 1) * kPageCells - 1; c >= p * kPageCells; --c)
            if (cells[std::size_t(c)].id == 0) free.push_back(c);
    }
    std::vector<int> old;                 // cells no layer draws, the longest unused last
    bool have_old = false;
    for (int id : missing) {
        if (free.empty() && open < pages_for(busy + 1)) {
            int p = 0;
            while (opened[p]) ++p;
            opened[p] = true;
            ++open;
            for (int c = (p + 1) * kPageCells - 1; c >= p * kPageCells; --c) free.push_back(c);
        }
        int c = -1;
        if (!free.empty()) {
            c = free.back();
            free.pop_back();
        } else {
            if (!have_old) {
                have_old = true;
                for (int i = 0; i < kAllCells; ++i) {
                    Cell const& k = cells[std::size_t(i)];
                    bool take = k.id != 0 && k.refs == 0 && mark[std::size_t(i)] != builds;
#ifdef NUI_FAULT_PAGE_EVICT_DRAWN         // self-test: a cell a layer draws is taken
                    take = k.id != 0 && mark[std::size_t(i)] != builds;
#elif defined(NUI_FAULT_PAGE_EVICT_BUILD) // self-test: a cell the same layer was just given is taken
                    take = k.id != 0 && k.refs == 0;
#endif
                    if (take) old.push_back(i);
                }
                std::sort(old.begin(), old.end(), [this](int a, int b) { return cells[std::size_t(a)].used > cells[std::size_t(b)].used; });
            }
            if (!old.empty()) {
                c = old.back();
                old.pop_back();
            }
        }
        if (c < 0) { out.over.push_back(id); continue; }
        mark[std::size_t(c)] = builds;
        ++busy;
        out.places.push_back(IconPlace {id, c});
        out.fresh.push_back(IconPlace {id, c});
    }
    std::sort(out.places.begin(), out.places.end(), [](IconPlace const& a, IconPlace const& b) { return a.id < b.id; });
}

void IconPages::commit(PagePlan const& p, std::vector<IconPlace> const& was, std::uint32_t now, std::uint64_t& next_job,
                       std::vector<IconJob>& need, std::vector<std::uint64_t>& cancel) {
    for (IconPlace const& f : p.fresh) {
        Cell& c = cells[std::size_t(f.cell)];
        Page& pg = page[f.cell / kPageCells];
        if (c.id) where[std::size_t(c.id)] = -1;
        if (c.job) cancel.push_back(c.job);
        c.job = 0;
#ifndef NUI_FAULT_PAGE_NO_CLEAR           // self-test: the former icon stays on the page until the new one is filled in
        if (c.state == kFilled) c.clear = pg.work = true;
#endif
        std::vector<uint32_t>().swap(c.px);
        c.state = kWanted;
        c.id = f.id;
        where[std::size_t(f.id)] = short(f.cell);
        pg.open = true;
    }
    for (IconPlace const& q : p.places) {
        Cell& c = cells[std::size_t(q.cell)];
        Page& pg = page[q.cell / kPageCells];
        if (c.refs++ == 0) {
            ++drawn;
            ++pg.drawn;
            pg.gone = false;
            if (c.state == kBad) c.state = kWanted;            // shown again: tried again
        }
        if (c.state == kWanted && c.job == 0) {
            c.job = ++next_job;
            need.push_back(IconJob {c.job, c.id, q.cell});
        }
    }
    for (IconPlace const& q : was) {
        Cell& c = cells[std::size_t(q.cell)];
        Page& pg = page[q.cell / kPageCells];
        if (c.refs == 0 || --c.refs > 0) continue;
        c.used = ++uses;
        --drawn;
        if (--pg.drawn == 0) pg.idle = now;
    }
}

void IconPages::close_gone() {
    any_gone = false;
    for (int p = 0; p < kMaxPages; ++p) {
        if (!page[p].gone) continue;
        for (int i = p * kPageCells; i < (p + 1) * kPageCells; ++i) {
            Cell& c = cells[std::size_t(i)];
            if (c.id) where[std::size_t(c.id)] = -1;
            c = Cell();
        }
        page[p] = Page();
    }
}

int IconPages::wanted(std::vector<IconJob>& need, std::uint64_t& next_job) {
    int n = 0;
    for (int i = 0; wants && i < kAllCells; ++i) {
        Cell& c = cells[std::size_t(i)];
        if (c.refs == 0 || c.state != kWanted || c.job) continue;
        c.job = ++next_job;
        need.push_back(IconJob {c.job, c.id, i});
        ++n;
    }
    wants = want_asked = false;
    return n;
}

void IconPages::reset() {
    for (Cell& c : cells) {
        if (c.id) where[std::size_t(c.id)] = -1;
        c = Cell();
    }
    for (Page& p : page) p = Page();
    drawn = 0;
    any_gone = wants = want_asked = false;
}

bool IconPages::arrived(int cell, std::uint64_t job, bool ok, std::vector<uint32_t>& px) {
    if (cell < 0 || cell >= kAllCells) return false;
    Cell& c = cells[std::size_t(cell)];
#ifndef NUI_FAULT_PAGE_STALE_JOB          // self-test: a cut for the cell's former icon is taken
    if (c.job != job || job == 0) return false;
#endif
    c.job = 0;
    if (ok && px.size() == std::size_t(kIconCell) * kIconCell) {
        c.px.swap(px);
        c.state = kReady;
        page[cell / kPageCells].work = true;
    } else {
        c.state = kBad;                   // never drawn (prof: icons_failed)
    }
    return true;
}

void IconPages::lost(int pg) {
#ifdef NUI_FAULT_PAGE_KEEP_ON_DEVICE      // self-test: cells still count as filled when their texture has gone
    return;
#endif
    for (int i = pg * kPageCells; i < (pg + 1) * kPageCells; ++i) {
        Cell& c = cells[std::size_t(i)];
        c.clear = false;
        if (c.state != kFilled) continue;
        c.state = kWanted;
        if (c.refs) wants = true;
    }
}

int IconPages::live() const {
    int n = 0;
    for (Page const& p : page) n += p.open && !p.gone;
    return n;
}

bool IconPages::idle(int pg, std::uint32_t now) const {
#ifdef NUI_FAULT_PAGE_NO_IDLE             // self-test: pages are kept until stop()
    return false;
#endif
    Page const& p = page[pg];
    if (!p.open || p.gone || p.drawn || now - p.idle < kPageIdleMs) return false;
    return drawn == 0 || live() > pages_for(drawn);
}

void IconPages::give_back(int pg) {
    lost(pg);
    for (int i = pg * kPageCells; i < (pg + 1) * kPageCells; ++i) {
        Cell& c = cells[std::size_t(i)];
        if (c.state != kReady) continue;
        c.state = kWanted;
        std::vector<uint32_t>().swap(c.px);
    }
    page[pg].work = false;
    page[pg].gone = any_gone = true;
}

}  // namespace nui
