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
    -- a picture is loaded again when the page is opened again, so its quad names another texture: every other byte is compared
    local function drawn() return (env.N.layers[2].text:gsub('\nQ\t%d+\t', '\nQ\t#\t')) end
    local text = drawn()
    app:area_list('quest', 'sandoria')
    app:go('guide', {cat = 'quest', area = 'sandoria', name = 'The Crimson Trial', id = 84}, 0)
    env.frame()
    check('OPEN-12: the same page a list row opens', drawn() == text)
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
-- while the hook is awaited: the page opens once it is there, the last one asked for, unless the window was hidden since
do
    local function waiting()
        local env, app = load({fake = {fail = 'no hook yet', retry_ms = 1000}})
        env.open('quest', 'sandoria', '84')
        return env, app
    end
    local function hook(env) env.N.opts.fail = nil env.frame(200) env.frame() end
    local env, app = waiting()
    check('OPEN-20: no window yet', env.win() == nil and app.view.name == 'home')
    hook(env)
    check('OPEN-20: opened when the hook is there', visible(env) and on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial')
        and drawn(env, 'The Crimson Trial'), where(app))
    check('OPEN-20: remembered as any open', app.settings.active_tab == 'quest' and app.settings.visible_on_load == true)
    app:home()
    env.cmd('hide')
    env.cmd('show')
    check('OPEN-20: once', app.view.name == 'home', where(app))
    env, app = waiting()
    env.open('mission', 'rov', '110')
    hook(env)
    check('OPEN-20: a later one replaces it', on_guide(app, 'mission', 'rov', 110, 'Resonance') and #app.stack == 2, where(app))
    env, app = waiting()
    env.open('quest', 'atlantis', '84')
    hook(env)
    check('OPEN-20: a bad link does not', on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial'), where(app))
    env, app = waiting()
    env.cmd('hide')
    hook(env)
    check('OPEN-20: hide cancels it', not visible(env) and app.view.name == 'home', where(app))
    env, app = waiting()
    env.N.opts.fail = nil
    env.cmd('show')
    check('OPEN-20: a show that finds the hook opens it', visible(env) and on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial'), where(app))
    env, app = waiting()
    for _ = 1, 5 do env.frame(200) end
    env.N.opts.fail = nil
    env.cmd('show')
    check('OPEN-20: dropped once Chronicle has given up', visible(env) and app.view.name == 'home', where(app))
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

---------------------------------------------------------------------------------------------------------------------------
-- the reply word: '<word> chronicle' sent once, whatever becomes of the page
do
    local function said(env)
        local t = {}
        for i, l in ipairs(env.lines) do t[i] = l.col .. ' ' .. l.s end
        return table.concat(t, '\n')
    end
    -- the open command from a clean count of sent commands
    local function open(env, ...)
        env.commands = {}
        env.open(...)
        return table.concat(env.commands, '\n')
    end
    local function with(args, ...)
        local t = {unpack(args)}
        for _, w in ipairs({...}) do t[#t + 1] = w end
        return unpack(t)
    end
    -- the same command on two fresh addons, with and without the word: what they end up with
    local function outcome(opts, args, ...)
        local env, app = load(opts and opts() or nil)
        local sent = open(env, with(args, ...))
        local s, win, layers = app.settings, env.win(), {}
        for id, l in pairs(env.N.layers) do layers[#layers + 1] = id .. l.text end
        table.sort(layers)
        return sent, table.concat({where(app), #app.stack, tostring(win and win.visible), tostring(win and win.collapsed),
            tostring(s.visible_on_load), tostring(s.collapsed_on_load), s.active_tab, env.saves, env.N.starts, said(env),
            table.concat(layers, '\n')}, '|'), env
    end

    local oid
    do
        local _, app = load()
        oid = tostring(app.roe.index().cats[2].subs[1].o[1])
    end
    local FORMS = {{'quest', 'sandoria', '84'}, {'mission', 'rov', '110'}, {'record', oid}}
    local MISSING = {{'quest', 'sandoria', '99999'}, {'quest', 'atlantis', '84'}, {'mission', 'rov', '99999'}, {'record', '99999'}}
    local STATES = {
        {'ready', nil},
        {'hidden and collapsed', function() return {settings = {collapsed_on_load = true}} end},
        {'no data yet', function() return {nodata = true} end},
        {'the hook is not there yet', function() return {fake = {fail = 'no hook yet', retry_ms = 3}} end},
        {'start fails', function() return {fake = {fail = 'no hook here'}} end},
        {'logged out', function() return {logged_in = false, nodata = true} end},
    }
    for _, st in ipairs(STATES) do
        for _, list in ipairs({FORMS, MISSING}) do
            for _, f in ipairs(list) do
                local name = 'OPEN-15: ' .. st[1] .. ': open ' .. table.concat(f, ' ')
                local none, before = outcome(st[2], f)
                local sent, after, env = outcome(st[2], f, 'mm')
                check(name .. ': nothing sent without a word', none == '', none)
                check(name .. ' mm: answered once', sent == 'mm chronicle', sent)
                check(name .. ' mm: the same page, window, settings and lines', before == after)
                if list == FORMS and st[1] == 'ready' then
                    check(name .. ' mm: the page is open', visible(env) and env.app.view.name ~= 'home' and #env.lines == 0, where(env.app))
                elseif list == MISSING or st[2] and env.N.opts.fail then
                    check(name .. ' mm: no page is open', env.app.view.name == 'home' and #env.lines == 1, where(env.app))
                end
            end
        end
    end

    -- a hook that comes later does not answer again
    do
        local env = load({fake = {fail = 'no hook yet', retry_ms = 3}})
        check('OPEN-16: answered while the hook is awaited', open(env, 'quest', 'sandoria', '84', 'mm') == 'mm chronicle')
        env.N.opts.fail = nil
        env.frame(200)
        env.frame()
        check('OPEN-16: hooked later: not answered again', env.win() ~= nil and #env.commands == 1, #env.commands)
    end

    local env, app = load()
    for _, w in ipairs({'mm', 'MM', '_', '_a1', 'a1_', ('a'):rep(32), 'chronicles', 'crx'}) do
        app:home()
        local sent = open(env, 'quest', 'sandoria', '84', w)
        check('OPEN-17: ' .. w .. ' is answered as written', sent == w .. ' chronicle', sent)
        check('OPEN-17: ' .. w .. ': the page opens, silent', on_guide(app, 'quest', 'sandoria', 84, 'The Crimson Trial') and #env.lines == 0)
    end
    app:home()
    env.commands = {}
    env.fire('addon command', 'OPEN', 'Quest', 'SandOria', '84', 'mm')
    check('OPEN-17: OPEN Quest is answered', #env.commands == 1 and env.commands[1] == 'mm chronicle')

    -- Chronicle's own commands: the page opens, and nothing is sent
    local own = {'CR', 'Chronicle', app.short}
    for _, c in ipairs(_addon.commands) do own[#own + 1] = c end
    for _, w in ipairs(own) do
        for _, f in ipairs(FORMS) do
            app:home()
            local sent = open(env, with(f, w))
            check('OPEN-18: ' .. f[1] .. ' ' .. w .. ': not answered', sent == '', sent)
            check('OPEN-18: ' .. f[1] .. ' ' .. w .. ': the page opens, silent', app.view.name ~= 'home' and #env.lines == 0, where(app))
        end
    end

    -- anything else is the usage line, and nothing is sent
    local function refused(name, ...)
        app:home()
        local view = app.view
        local sent = open(env, ...)
        check('OPEN-19: ' .. name .. ': nothing sent', sent == '', sent)
        check('OPEN-19: ' .. name .. ': the usage line, no page', app.view == view and #env.lines == 1 and env.lines[1].col == 167
            and env.lines[1].s:sub(-#USAGE) == USAGE, said(env))
    end
    local WORDS = {'', ' ', 'a b', 'mm ', ' mm', 'a;b', 'mm;', ';', '1abc', '85', ('a'):rep(33), 'a"b', "a'b", 'a|b', 'a&b', 'a&&b',
                   'a<b', 'a>b', '<t>', 'a-b', 'a.b', 'a/b', '//mm', 'a\\b', 'a%b', 'a$b', 'a\nb', 'mm\n', 'mm\r', 'a\tb', 'a\0b', 'mm\0',
                   'caf\195\169', '\227\131\159', '\131\126', 'a\233', '\255'}
    -- every single byte that may not be in a word, inside one and at its end
    for b = 0, 255 do
        local c = string.char(b)
        if not ('ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_'):find(c, 1, true) then
            WORDS[#WORDS + 1] = 'a' .. c .. 'b'
            WORDS[#WORDS + 1] = 'ab' .. c
        end
    end
    for _, w in ipairs(WORDS) do
        for _, f in ipairs(FORMS) do refused(('%s with the word %q'):format(f[1], w), with(f, w)) end
    end
    for _, f in ipairs(FORMS) do
        refused(f[1] .. ': a second word', with(f, 'mm', 'mm'))
        refused(f[1] .. ': an empty second word', with(f, 'mm', ''))
        refused(f[1] .. ': a bad second word', with(f, 'mm', 'a;b'))
    end
    refused('unknown kind', 'npc', 'sandoria', '84', 'mm')
    refused('no kind', 'mm')
    refused('quest without an id', 'quest', 'sandoria', 'mm')
    refused('quest without an area', 'quest', '84', 'mm')
    refused('mission with a bad id', 'mission', 'rov', '110x', 'mm')
    refused('record without an id', 'record', 'mm')
    refused('record with an area', 'record', 'roe', oid, 'mm')
    refused('an area of two words', 'quest', 'san', 'doria', '84', 'mm')
end

restore()
os.execute = execute
print(('test_open: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
