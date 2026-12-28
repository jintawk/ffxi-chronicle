--[[
    test_open.lua - //cr open: one quest, mission or record page by the game's own number, for other addons to link to. On the
    real chronicle.lua through test/harness.lua (fake Windower, fake DLL).

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_open.lua
]]

-- the harness makes its data folder with Windows' mkdir, which elsewhere leaves junk in the current directory; nothing here
-- reads a file back
local execute = os.execute
if package.config:sub(1, 1) == '/' then os.execute = function() return 0 end end
local H = dofile('test/harness.lua')

local pass, fail = 0, 0
local function check(name, cond, detail)
    if cond then pass = pass + 1 else
        fail = fail + 1
        print('FAIL ' .. name .. (detail ~= nil and (': ' .. tostring(detail)) or ''))
    end
end

local restore = H.protect({'data/places_berrant.lua', 'data/pages_berrant.lua', 'data/places.lua', 'data/pages.lua'})

-- opts.nodata: no quest log yet, as before the first zone. env.lines: the chat lines since the last env.open, with their colour
local function load(opts)
    opts = opts or {}
    opts.settings = opts.settings or {}
    if opts.settings.visible_on_load == nil then opts.settings.visible_on_load = false end
    local env = H.load(opts)
    windower.add_to_chat = function(col, s) env.lines[#env.lines + 1] = {col = col, s = s} end
    env.lines = {}
    if not opts.nodata then
        env.packets(H.fixture_packets(530))
        H.feed_roe(env)
    end
    function env.open(...)
        env.lines = {}
        env.cmd('open', ...)
        env.frame()
    end
    return env, env.app
end

local function visible(env) local w = env.win() return w ~= nil and w.visible and env.N.layers[1] ~= nil end
local function drawn(env, s)
    for _, l in pairs(env.N.layers) do if l.text:find(s, 1, true) then return true end end
    return false
end
local function on_guide(app, cat, area, id, name)
    local v = app.view
    return v.name == 'guide' and v.params.cat == cat and v.params.area == area and v.params.id == id and v.params.name == name
end
local function where(app)
    local p = app.view.params
    return table.concat({app.view.name, tostring(p.cat), tostring(p.area), tostring(p.id), tostring(p.name)}, ' ')
end

---------------------------------------------------------------------------------------------------------------------------
-- a quest, from a window that was never opened; Back
do
    local env, app = load()
    check('OPEN-1: no window yet', not visible(env))
    local saves = env.saves
    env.open('quest', 'sandoria', '84')
    check('OPEN-1: quest sandoria 84 is The Crimson Trial', on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial'), where(app))
    check('OPEN-1: the window is shown, with the page', visible(env) and drawn(env, 'The Crimson Trial'))
    check('OPEN-1: silent', #env.lines == 0, env.lines[1] and env.lines[1].s)
    check('OPEN-1: the section is Quests, saved', app.settings.active_tab == 'quest' and env.saves > saves, app.settings.active_tab)
    app:back()
    check('OPEN-1: Back: the area list', app.view.name == 'area' and app.view.params.cat == 'quest'
        and app.view.params.area == 'sandoria', where(app))
    app:back()
    check('OPEN-1: Back again: Home, and no further', app.view.name == 'home' and not app:back(), where(app))
end

---------------------------------------------------------------------------------------------------------------------------
-- a mission; two entries that share a name; every word for a category; upper case
do
    local env, app = load()
    env.open('mission', 'rov', '110')
    check('OPEN-2: mission rov 110 is Resonance', on_guide(app, 'mission', 'rov', 110, 'Resonance') and drawn(env, 'Resonance'), where(app))
    check('OPEN-2: the section is Missions', app.settings.active_tab == 'mission')
    for _, id in ipairs({130, 232}) do
        env.open('mission', 'rov', tostring(id))
        check('OPEN-3: rov ' .. id .. ' opens its own entry', on_guide(app, 'mission', 'rov', id, 'Eddies of Despair'), where(app))
    end
    for _, w in ipairs({'quest', 'quests', 'q', 'QUEST', 'Q'}) do
        app:home()
        env.open(w, 'SandOria', '84')
        check('OPEN-4: ' .. w, on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial'), where(app))
    end
    for _, w in ipairs({'mission', 'missions', 'm', 'Mission'}) do
        app:home()
        env.open(w, 'ROV', '110')
        check('OPEN-4: ' .. w, on_guide(app, 'mission', 'rov', 110, 'Resonance'), where(app))
    end
    app:home()
    env.fire('addon command', 'OPEN', 'quest', 'sandoria', '84')
    check('OPEN-4: OPEN', on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial'), where(app))
end

---------------------------------------------------------------------------------------------------------------------------
-- a record: the first of the catalogue's second category, whatever it is; the timed ones only while they are shown
do
    local env, app = load()
    local ix = app.roe.index()
    local oid = ix.cats[2].subs[1].o[1]
    for _, w in ipairs({'record', 'records', 'roe', 'r', 'Record'}) do
        app:home()
        app.settings.active_tab = 'quest'
        env.open(w, tostring(oid))
        check('OPEN-5: ' .. w .. ' ' .. oid, app.view.name == 'robj' and app.view.params.id == oid, where(app))
        check('OPEN-5: ' .. w .. ': the section is Records, silent', app.settings.active_tab == 'records' and #env.lines == 0)
    end
    check('OPEN-5: shown, with the record', visible(env) and drawn(env, ix.name[oid]:match('^%S+')))
    app:back()
    check('OPEN-5: Back: its sub-category', app.view.name == 'rsub' and app.view.params.ci == 2 and app.view.params.si == 1, where(app))
    app:back()
    app:back()
    check('OPEN-5: then its category, then Home', app.view.name == 'home' and not app:back(), where(app))

    app.roe.set_show_timed(true)
    local timed
    for id in pairs(app.roe.index().timed) do if app.roe.locate(id) and (not timed or id < timed) then timed = id end end
    app.roe.set_show_timed(false)
    env.open('record', tostring(timed))
    check('OPEN-6: a hidden timed record opens nothing and names the setting', app.view.name == 'home' and #env.lines == 1
        and env.lines[1].col == 167 and env.lines[1].s:find('timed on', 1, true), env.lines[1] and env.lines[1].s)
    env.cmd('timed', 'on')
    env.open('record', tostring(timed))
    check('OPEN-6: shown, it opens', app.view.name == 'robj' and app.view.params.id == timed and #env.lines == 0, where(app))
end

---------------------------------------------------------------------------------------------------------------------------
-- hidden, collapsed, both, and an entry the lists hide
do
    local env, app = load({settings = {collapsed_on_load = true}})
    env.open('quest', 'sandoria', '84')
    local win = env.win()
    check('OPEN-7: collapsed on load: opened expanded', visible(env) and not win.collapsed and win.vp ~= nil)
    env.cmd('compact')
    check('OPEN-7: collapsed by hand', win.collapsed)
    env.open('mission', 'rov', '110')
    check('OPEN-7: expanded', visible(env) and not win.collapsed and on_guide(app, 'mission', 'rov', 110, 'Resonance'), where(app))
    env.cmd('compact')
    env.cmd('hide')
    env.open('quest', 'sandoria', '84')
    check('OPEN-7: hidden and collapsed: shown and expanded', visible(env) and not win.collapsed and drawn(env, 'The Crimson Trial'))

    -- the reading place: a page left scrolled opens where it was left, also when the window was hidden in between
    win:scroll_to(60)
    local y = win.scroll
    app:home()
    env.cmd('hide')
    env.open('quest', 'sandoria', '84')
    check('OPEN-8: a page keeps its reading place', y > 0 and win.scroll == y, win.scroll .. ' ' .. y)

    local uc
    for _, area in ipairs({'sandoria', 'bastok', 'windurst', 'jeuno', 'other', 'outlands', 'toau', 'wotg', 'abyssea', 'adoulin'}) do
        for _, it in ipairs(app.data.get_area_status('quest', area).items) do
            if it.status == 'uncompletable' and not uc then uc = {area = area, id = it.id, name = it.name} end
        end
    end
    check('OPEN-9: the fixture has an uncompletable quest, hidden from its list', uc ~= nil and not app:show_uc())
    if uc then
        env.open('quest', uc.area, tostring(uc.id))
        check('OPEN-9: it opens', on_guide(app, 'quest', uc.area, uc.id, uc.name) and #env.lines == 0, where(app))
    end
end

---------------------------------------------------------------------------------------------------------------------------
-- the keyboard and the controller: never taken, and kept when Chronicle already holds them
do
    local env, app = load({fake = {key = true}})
    env.frame()
    local function hiding() return next(env.N.key_hidden) ~= nil end
    local caps = env.N.captures
    env.open('quest', 'sandoria', '84')
    check('OPEN-10: neither input is taken', not hiding() and not env.blockinput and not env.N.pad_holding
        and env.N.captures == caps and not env.win().pad_mode)
    env.cmd('nav')
    env.cmd('pad')
    env.frame()
    check('OPEN-10: both held now', hiding() and env.N.pad_holding and env.win().pad_mode)
    env.open('mission', 'rov', '110')
    check('OPEN-10: opening leaves both held', hiding() and env.N.pad_holding and env.win().pad_mode
        and on_guide(app, 'mission', 'rov', 110, 'Resonance'))
end

---------------------------------------------------------------------------------------------------------------------------
-- errors: one red line, and nothing moves
local USAGE = 'open quest | mission <area> <id>, open record <id>'
local BAD = {
    {USAGE}, {USAGE, ''}, {USAGE, 'quest'}, {USAGE, 'quest', 'sandoria'}, {USAGE, 'quest', 'sandoria', ''},
    {USAGE, 'quest', '84'}, {USAGE, 'npc', 'sandoria', '84'}, {USAGE, 'quest', 'sandoria', '84abc'},
    {USAGE, 'quest', 'sandoria', '-1'}, {USAGE, 'quest', 'sandoria', '1.5'}, {USAGE, 'quest', 'sandoria', '0x54'},
    {USAGE, 'quest', 'sandoria', '84', '85'}, {USAGE, 'record'}, {USAGE, 'record', 'abc'}, {USAGE, 'record', '-1'},
    {'no quest area "atlantis"', 'quest', 'atlantis', '84'},
    {'no quest area "rov"', 'quest', 'rov', '110'},                 -- a mission area is no quest area
    {'no mission area "jeuno"', 'mission', 'jeuno', '1'},
    {'no quest sandoria 99999', 'quest', 'sandoria', '99999'},
    {'no mission rov 111111111111111111111111', 'mission', 'rov', '111111111111111111111111'},
    {'no record 99999', 'record', '99999'},
}
do
    local env, app = load()
    local function try_all(state, unmoved)
        for _, b in ipairs(BAD) do
            local view, stack, depth, tab, saves = app.view, app.stack, #app.stack, app.settings.active_tab, env.saves
            env.open(unpack(b, 2))
            local name = 'OPEN-11: ' .. state .. ': open ' .. table.concat(b, ' ', 2)
            check(name .. ': one red line', #env.lines == 1 and env.lines[1].col == 167
                and env.lines[1].s:sub(-#b[1]) == b[1], env.lines[1] and env.lines[1].s)
            check(name .. ': nothing moves', app.view == view and app.stack == stack and #app.stack == depth
                and app.settings.active_tab == tab and env.saves == saves and unmoved())
        end
    end
    try_all('never started', function() return env.win() == nil and env.N.starts == 0 end)
    env.open('mission', 'rov', '110')
    local win = env.win()
    try_all('on a page', function() return visible(env) and not win.collapsed end)
    env.cmd('compact')
    try_all('collapsed', function() return visible(env) and win.collapsed end)
    env.cmd('hide')
    try_all('hidden', function() return not win.visible and env.N.layers[1] == nil end)
end

---------------------------------------------------------------------------------------------------------------------------
-- before the quest log has arrived; and a native layer that does not start
do
    local env, app = load({nodata = true})
    env.open('quest', 'sandoria', '84')
    check('OPEN-12: no data yet: the quest opens', on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial') and visible(env)
        and #env.lines == 0, where(app))
    local text = env.N.layers[2].text
    app:area_list('quest', 'sandoria')
    app:go('guide', {cat = 'quest', area = 'sandoria', name = 'The Crimson Trial', id = 84}, 0)
    env.frame()
    check('OPEN-12: the same page a list row opens', env.N.layers[2].text == text)
    env.open('mission', 'rov', '110')
    check('OPEN-12: no data yet: the mission opens', on_guide(app, 'mission', 'rov', 110, 'Resonance') and #env.lines == 0, where(app))
    local oid = app.roe.index().cats[1].subs[1].o[1]
    env.open('record', tostring(oid))
    check('OPEN-12: no data yet: the record opens', app.view.name == 'robj' and app.view.params.id == oid and #env.lines == 0, where(app))

    env, app = load({fake = {fail = 'no hook here'}})
    local view, tab = app.view, app.settings.active_tab
    env.open('quest', 'sandoria', '84')
    check('OPEN-13: start fails: its own line only', #env.lines == 1 and env.lines[1].s:find('no hook here', 1, true) ~= nil,
        #env.lines)
    check('OPEN-13: and nothing else', env.win() == nil and app.view == view and app.settings.active_tab == tab)
end

---------------------------------------------------------------------------------------------------------------------------
-- help
do
    local env = load()
    env.lines = {}
    env.cmd('help')
    local n = 0
    for _, l in ipairs(env.lines) do if l.s:find('//cr open quest | mission <area> <id>, open record <id>', 1, true) then n = n + 1 end end
    check('OPEN-14: help names it once', n == 1, n)
end

restore()
os.execute = execute
print(('test_open: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
