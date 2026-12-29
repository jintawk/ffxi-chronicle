--[[
    Chronicle, Settings: what v1 set only by commands, in one place. Each row is a label and a
    button that changes it; everything is saved at once. The rows come in four sections (General,
    Window, Controller, Keyboard), each under its own heading.
]]

local kit = require('ui/kit')
local ops = require('ui/ops')
local common = require('ui/screens/common')

local S = {}
local C = kit.C

local ROW = 34
local HEAD = 30                 -- a section heading: its title and the rule under it

-- the sections and their rows: label, current value text, what a click does (app.prefs holds the actions)
local function sections(app)
    local s, pr = app.settings, app.prefs
    local face = pr.font and pr.font()           -- the font's name, nil when the DLL has no system fonts: no rows then
    local on = function(v) return v and 'On' or 'Off' end
    local list = {
        {title = 'General', rows = {
            {key = 'show_uncompletable', label = 'Quests you can no longer do', value = s.show_uncompletable and 'Shown' or 'Hidden'},
            {key = 'show_timed', label = 'Daily, weekly, monthly records', value = s.show_timed == true and 'Shown' or 'Hidden'},
            {key = 'auto_hide', label = 'Back on a section\'s home', value = s.auto_hide == true and 'Closes window' or 'Releases input'},
        }},
        {title = 'Window', rows = {
            {key = 'size', label = 'Size', value = string.format('%.1f', s.size or 1), steps = true},
            {key = 'scale', label = 'Scale', value = pr.scale_name()},
            {key = 'wintype', label = 'Window style', value = pr.wintype()},
            {key = 'reset', label = 'Position and size', value = 'Reset'},
        }},
        {title = 'Controller', rows = {
            {key = 'pad', label = 'Use a controller', value = on(s.pad ~= false)},
            {key = 'pad_chord', label = 'Buttons that open Chronicle', value = pr.pad_chord and pr.pad_chord() or 'L3+R3'},
        }},
        {title = 'Keyboard', rows = {
            {key = 'nav', label = 'Use the keyboard', value = on(s.nav ~= false)},
            {key = 'nav_key', label = 'Keys that open Chronicle', value = pr.nav_key and pr.nav_key() or 'Ctrl+K'},
        }},
    }
    if face then
        local win = list[2].rows
        table.insert(win, 4, {key = 'font', label = 'Font', value = face})
        table.insert(win, 5, {key = 'text_size', label = 'Text size', value = tostring(pr.text_size()), steps = true, off = not pr.font_on()})
    end
    return list
end
S.sections = sections

-- every row in screen order, with its section's title (the tests and the Settings commands read this)
local function rows(app)
    local out = {}
    for _, sec in ipairs(sections(app)) do
        for _, r in ipairs(sec.rows) do r.section = sec.title out[#out + 1] = r end
    end
    return out
end
S.rows = rows

function S.chrome(b, ctx)
    local right = common.frame(b, ctx)
    common.nav(b, ctx, ctx.app, right)
    if ctx.collapsed then return nil, 40 end
    local y = common.TOP + 34
    return {x0 = common.PAD, y0 = y, x1 = ctx.w - common.PAD, y1 = ctx.h - 18}, common.TOP + 30
end

function S.content(b, ctx)
    local app = ctx.app
    local w = ctx.vw
    local y = 0
    for si, sec in ipairs(sections(app)) do
        if si > 1 then y = y + 10 end
        b:title(10, y + 4, 11, C.gold, sec.title)
        b:rect(10, y + HEAD - 6, w - 10, y + HEAD - 5, C.rule)
        y = y + HEAD
        for n, r in ipairs(sec.rows) do
            if n % 2 == 0 then b:rect(0, y, w, y + ROW - 2, C.stripe) end
            local bw = math.max(90, kit.button_w(r.value, 10))
            local x = w - 10 - bw
            if r.steps then x = x - 30 end
            -- the label gives way to the button at a narrow window, never the other way round
            local lx1 = (r.steps and x - 34 or x) - 8
            b:text(10, y + 8, r.off and C.dim or C.bold, ops.fit(r.label, lx1 - 10))
            if r.steps then
                -- a row that does nothing now: dim, and nothing to click
                local st, id = {dim = r.off}, r.off and 'noop' or 'set'
                kit.button(b, x - 30, y + 5, 26, 22, '-', st, {id = id, key = r.key, step = -1})
                kit.button(b, x, y + 5, bw, 22, r.value, {dim = true}, {id = 'noop'})
                kit.button(b, x + bw + 4, y + 5, 26, 22, '+', st, {id = id, key = r.key, step = 1})
            else
                kit.button(b, x, y + 5, bw, 22, r.value, {}, {id = 'set', key = r.key})
            end
            y = y + ROW
        end
    end
    y = y + 12
    b:text(10, y, C.faint, 'Right-click: back.  //' .. (app.short or 'cr') .. ' help: commands.')
    return y + 30
end

function S.overlay(b, ctx, hit, to_win)
    if hit.id == 'set' then
        local x0, y0 = to_win(hit.x0, hit.y0)
        local x1, y1 = to_win(hit.x1, hit.y1)
        kit.frame(b, x0, y0, x1, y1, C.hover_edge)
    end
end

function S.click(hit, ctx, app)
    if common.click(hit, ctx, app) then return end
    if hit.id == 'set' then
        app.prefs.change(hit.key, hit.step, ctx.mouse)
        ctx.win:invalidate('all')
    end
end

function S.right(hit, ctx, app) app:back() end

return S
