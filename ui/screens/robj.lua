--[[
    Chronicle, one Records objective.

    Most objectives need no walkthrough: the client's own description is the whole thing, and
    the screen is that description, the goal, the rewards, the repeat flag, and the server's own
    count while the objective is in one of your slots.

    About one in six wraps a quest or mission Chronicle already documents ("San d'Oria Rank 1-1"
    is "Smash the Orcish Scouts"). Those get a Walkthrough section: a link into that entry and
    that entry's own step progress. The others have no such section at all.

    A few have a BG-wiki page of their own: the RoE quests (Impermanence, Panta Rhei, the Ygnas and
    Arciela Directives; pages/records/roe/<id>.lua, keyed record|roe|<id>). The page is drawn under
    the details as a guide draws its walkthrough, its header leaving out what the details say.

    An objective the client would not offer yet says what unlocks it, by name, because the thing
    that unlocks it is another record and the client ships every record's name.
]]

local kit = require('ui/kit')
local ops = require('ui/ops')
local common = require('ui/screens/common')

local S = {}
-- a document: it opens with nothing under the controller's cursor and no tooltip; the first Down takes the first target (ui/window.lua)
S.open_idle = true
local C = kit.C

S.TITLE_PITCH = 20
S.TITLE_LINES = 2

local BADGE = {completed = 'COMPLETED', active = 'ACTIVE', ['repeat'] = 'COMPLETED & ACTIVE',
               not_started = 'NOT STARTED', locked = 'LOCKED'}

local function num(n)
    local s = tostring(n or 0)
    local out = s:reverse():gsub('(%d%d%d)', '%1,'):reverse():gsub('^,', '')
    return out
end
S.num = num

S.HIDDEN_STEP = true

-- what a failed requirement is waiting for, in one line
function S.lock_text(app, why)
    if not why then return nil end
    if why.kind == 'record' then
        -- A record no menu shows ("Scenarios 15", "Unlocking Scenarios IX", or no name at all) is the client's own flag, not
        -- something a player can look up: say what sets it (roe/unlocks.lua). S.HIDDEN_STEP = false is the line before.
        local roe = app and app.roe
        if S.HIDDEN_STEP and roe and not roe.locate(why.id) then
            local step = roe.unlock_text and roe.unlock_text(why.id)
            return step and ('To unlock: ' .. step) or 'Unlocked by a step outside Records of Eminence'
        end
        return 'Unlocked by the record "' .. (why.name or ('#' .. tostring(why.id))) .. '"'
    elseif why.kind == 'unity' then
        return 'Offered only to one Unity, which is not yours'
    elseif why.kind == 'rotation_shared' then
        return 'Part of a Unity (Shared) set that is not the one being offered'
    elseif why.kind == 'rotation_leader' then
        return "Part of a Unity set your leader is not offering"
    elseif why.kind == 'client_state' then
        return 'The client is not offering this at the moment'
    end
    return 'Not offered yet'
end

function S.chrome(b, ctx)
    local app = ctx.app
    local right = common.frame(b, ctx)
    local start = common.nav(b, ctx, app, right)
    if ctx.collapsed then return nil, 40 end
    local p = app.view.params
    local roe = app.roe
    local x0, x1 = common.PAD, ctx.w - common.PAD
    local y = start
    local name = roe and roe.index() and roe.index().name[p.id] or '?'
    local status = roe and roe.status(p.id) or 'not_started'
    local bw = kit.badge(b, x1, y + 2, BADGE[status] or 'UNKNOWN', C[status] or C.unknown)
    local lines = ops.wrap_title(name, 16, x1 - x0 - bw - 16, x1 - x0, S.TITLE_LINES)
    for i, l in ipairs(lines) do b:title(x0, y + 2 + (i - 1) * S.TITLE_PITCH, 16, C.bold, l) end
    local top = y + 32 + (#lines - 1) * S.TITLE_PITCH
    return {x0 = x0, y0 = top, x1 = x1, y1 = ctx.h - 18}, common.TOP + 30
end

local function heading(b, w, y, text)
    return y + kit.heading(b, 0, y, w, text)
end

-- wrapped body text, at an optional left inset; -> the y under it
local function para(b, w, y, text, col, x)
    for _, line in ipairs(ops.wrap(text, w)) do
        b:text(x or 0, y, col or C.text, line)
        y = y + kit.LINE
    end
    return y
end

-- "Label   value", a row of the details block
local function kv(b, w, y, label, value, col)
    b:text(0, y, C.dim, label)
    local vx = math.max(ops.text_w(label) + 14, math.min(130, math.floor(w * 0.34)))
    b:text(vx, y, col or C.text, ops.fit(value, w - vx))
    return y + kit.LINE
end

function S.content(b, ctx)
    local app = ctx.app
    local p = app.view.params
    local w = ctx.vw
    local roe = app.roe
    local o = roe and roe.objective(p.id)
    if not o then
        common.message(b, w, 30, 'No such record')
        return 80
    end
    local y = 0
    local why = roe.locked(p.id)
    if why then
        local text = S.lock_text(app, why)
        -- the text sits inside the frame, not against it: the same inset on both sides
        local pad = 8
        local h = kit.LINE * #ops.wrap(text, w - pad * 2) + 10
        b:rect(0, y, w, y + h, C.well)
        kit.frame(b, 0, y, w, y + h, kit.alpha(C.locked, 110))
        para(b, w - pad * 2, y + 5, text, C.locked, pad)
        y = y + h + 10
    end

    -- the description: the client's own text, which for most objectives is the whole guide
    if o.desc and o.desc ~= '' then
        for _, chunk in ipairs(S.split_lines(o.desc)) do
            y = para(b, w, y, chunk, C.text)
        end
        y = y + 8
    end

    -- progress: the server's exact count, which exists only while the objective is slotted. With
    -- no count there is no section: the goal is under Details as Required.
    local count = o.goal > 1 and roe.progress(p.id) or nil
    if count then
        y = heading(b, w, y + 4, 'Progress')
        local cs = num(count)
        local gs = ' / ' .. num(o.goal)
        local cw = ops.title_w(cs, 18)
        b:title(w - cw - ops.text_w(gs), y, 18, C.active, cs)
        b:text(w - ops.text_w(gs), y + 4, C.dim, gs)
        y = y + 24
        b:gauge(0, y, w, 7, math.max(0, math.min(1, count / o.goal)), C.active)
        y = y + 16
    end

    -- details
    y = heading(b, w, y + 6, 'Details')
    local ix = roe.index()
    local c = ix.cats[p.ci]
    y = kv(b, w, y, 'Category', (c and c.n or '?') .. '  >  ' .. ((c and c.subs[p.si] and c.subs[p.si].n) or '?'))
    y = kv(b, w, y, 'Required', o.goal > 1 and (num(o.goal) .. ' times') or 'Once')
    y = kv(b, w, y, 'Repeatable', o.repeatable and 'Yes' or 'No')
    local rw = {}
    if (o.sparks or 0) > 0 then rw[#rw + 1] = num(o.sparks) .. ' sparks' end
    if (o.exp or 0) > 0 then rw[#rw + 1] = num(o.exp) .. ' exp' end
    if (o.cp or 0) > 0 then rw[#rw + 1] = num(o.cp) .. ' capacity' end
    if (o.acc or 0) > 0 then rw[#rw + 1] = num(o.acc) .. ' accolades' end
    y = kv(b, w, y, 'Rewards', #rw > 0 and table.concat(rw, ' . ') or 'None',
           #rw > 0 and C.item or C.faint)

    -- a requirement Chronicle cannot read: say what it is, never that it is locked
    local unk = roe.unknown_gates(p.id)
    if unk then
        for _, g in ipairs(unk) do
            if g.kind == 'zone' then
                y = kv(b, w, y, 'Needs', 'a visit to '
                       .. (g.name or ('zone ' .. tostring(g.id))), C.zone)
            end
        end
    end
    y = y + 10

    -- the walkthrough: a link when the objective wraps an entry Chronicle documents. Most
    -- objectives wrap nothing and the description above is the whole record, so the section is
    -- not drawn at all rather than drawn empty.
    if o.wrap then
        y = heading(b, w, y, 'Walkthrough')
        local cat, area, id = o.wrap:match('^([^|]+)|([^|]+)|(%-?%d+)$')
        id = tonumber(id)
        local label = (cat == 'mission' and 'Mission' or 'Quest') .. ': ' .. (o.wrap_name or '?')
        local h = 26
        b:rect(0, y, w, y + h, C.well)
        kit.frame(b, 0, y, w, y + h, C.edge)
        -- the linked entry's own step progress, on the row that opens it
        local steps = app:step_summary(cat, area, id)
        local right = w - 8
        if steps then
            local cs = steps.done .. ' / ' .. steps.total
            right = right - ops.text_w(cs)
            b:text(right, y + 4, C.active, cs)
            local sw = kit.seg_w(steps.total, math.floor(w * 0.4), 9, 2)
            if sw then
                right = right - 10 - (steps.total * (sw + 2) - 2)
                for k, st in ipairs(steps.states) do
                    kit.step_seg(b, right + (k - 1) * (sw + 2), y + 4, sw, st)
                end
            end
        else                                  -- no steps mapped: the row still has to read as a link
            local open = 'open in Chronicle'
            right = right - ops.text_w(open)
            b:text(right, y + 4, C.faint, open)
        end
        b:text(8, y + 4, C.npc, ops.fit(label, right - 18))
        b:hit({x0 = 0, y0 = y, x1 = w, y1 = y + h, id = 'xlink', cat = cat, area = area,
               entry = id, name = o.wrap_name})
        y = y + h + 6
        if steps and steps.text then
            local lead = 'Next: '
            b:text(0, y, C.active, lead)
            b:text(ops.text_w(lead), y, C.text, ops.fit_words(steps.text, w - ops.text_w(lead)))
            y = y + kit.LINE
        end
    end
    -- a wiki page of the record's own (the RoE quests: "Impermanence", "Panta Rhei"): drawn here as a guide draws its walkthrough,
    -- its header leaving out what the details above already say (the description, the rewards, the repeat flag)
    if app.walkthrough then
        ctx.card = S.card(o)
        ctx.progress = nil
        local h = app.walkthrough(b, ctx, {cat = 'record', area = 'roe', id = p.id}, y, w)
        if h then return h + 10 end
    end
    return y + 10
end

-- the "card" a record page's header is checked against (ui/doc.lua D.head_hidden): the details block above prints the
-- description, the rewards and the client's own repeat flag, so the wiki's rows for them are not drawn again; a fame of unknown
-- level says nothing for a record and is left out too (`record`: ui/doc.lua D.head_hidden, rule 209)
function S.card(o)
    return {description = true, reward = true, record = true, printed = {repeatable = o.repeatable and 'Yes' or 'No'}}
end

-- The client's descriptions carry real newlines ("...complete \"Bat Hunt.\"\nRequirements: ...")
function S.split_lines(s)
    local out = {}
    for chunk in (s .. '\n'):gmatch('([^\n]*)\n') do
        if chunk ~= '' then out[#out + 1] = chunk end
    end
    if #out == 0 then out[1] = s end
    return out
end

function S.overlay(b, ctx, hit, to_win)
    if hit.id == 'xlink' then
        local x0, y0 = to_win(hit.x0, hit.y0)
        local x1, y1 = to_win(hit.x1, hit.y1)
        kit.frame(b, x0, y0, x1, y1, C.hover_edge)
        b:rect(x0 + 1, y0 + 1, x1 - 1, y1 - 1, {255, 255, 255, 22})
    elseif ctx.app.walkthrough_overlay then
        ctx.app.walkthrough_overlay(b, ctx, hit, to_win)
    end
end

-- the page's own hooks, as the guide screen has them: its links' tooltips, its sticky tab bar, a picture scrolled into view
function S.tooltip(b, ctx, hit, to_win)
    if hit.id ~= 'xlink' and ctx.app.walkthrough_tooltip then ctx.app.walkthrough_tooltip(b, ctx, hit, to_win) end
end
function S.sticky(b, ctx)
    if ctx.app.walkthrough_sticky then ctx.app.walkthrough_sticky(b, ctx) end
end
function S.scrolled(ctx)
    return ctx.app.walkthrough_view ~= nil and ctx.app.walkthrough_view(ctx) or false
end

function S.click(hit, ctx, app)
    if common.click(hit, ctx, app) then return end
    if hit.id ~= 'xlink' then
        if app.walkthrough_click then app.walkthrough_click(hit, ctx) end
    elseif hit.id == 'xlink' then
        -- A cross-link is a step forward inside Chronicle, not a jump in from a command, so it
        -- pushes: a right click comes back to this record. App:entry would replace the stack
        -- with Home > the quest's own area, and back would land you in a section you were never
        -- in, with the tab lit on it.
        app:go('guide', {cat = hit.cat, area = hit.area, name = hit.name, id = hit.entry}, ctx.scroll)
    end
end

function S.right(hit, ctx, app) app:back() end

return S
