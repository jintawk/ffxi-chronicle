--[[
    test_settings.lua - the settings of each character (core/settings.lua), and what a change of Size or Scale does to the window's
    place. On the real chronicle.lua and the real store through test/harness.lua (fake Windower, fake DLL).

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_settings.lua
]]

-- the harness makes its data folder with Windows' mkdir, which elsewhere leaves junk in the current directory. These tests read
-- their files back, so elsewhere they make a folder of their own
local execute = os.execute
local UNIX = package.config:sub(1, 1) == '/'
if UNIX then os.execute = function() return 0 end end
local H = dofile('test/harness.lua')

local pass, fail = 0, 0
local function check(name, cond, detail)
    if cond then pass = pass + 1 else
        fail = fail + 1
        print('FAIL ' .. name .. (detail ~= nil and (': ' .. tostring(detail)) or ''))
    end
end

local ROOT = H.DATA_DIR
if UNIX then
    ROOT = os.tmpname()
    os.remove(ROOT)
    ROOT = ROOT .. '_chronicle/'
end
local dirs = 0
-- a new, empty data folder for one test -> its path (what windower.chronicle_data_dir is)
local function fresh()
    dirs = dirs + 1
    local d = ROOT .. 's' .. dirs .. '/'
    if UNIX then execute(('mkdir -p "%sdata/progress"'):format(d))
    else execute(('mkdir "%s" >nul 2>&1'):format((d .. 'data/progress'):gsub('/', '\\'))) end
    return d
end
local function slurp(p) local f = io.open(p, 'rb') if not f then return nil end local s = f:read('*a') f:close() return s end
local function write(p, s) local f = assert(io.open(p, 'wb')) f:write(s) f:close() end

local function load(d, opts)
    opts = opts or {}
    opts.store, opts.data_dir = 'file', d
    return H.load(opts)
end
local function said(env, s)
    for _, l in ipairs(env.chat) do if l:find(s, 1, true) then return true end end
    return false
end
local function near(a, b) return math.abs(a - b) < 1e-6 end

-- the store by itself
windower = nil
local store = dofile('core/settings.lua')
local DEF = {size = 1.0, wintype = 0, nav = true, auto_hide = false, nav_key = 'ctrl+k', active_tab = 'mission'}
local function same(a, b)
    for k in pairs(DEF) do if a[k] ~= b[k] then return false end end
    for k in pairs(a) do if DEF[k] == nil then return false end end
    return true
end
local function with(t)
    local o = {}
    for k, v in pairs(DEF) do o[k] = v end
    for k, v in pairs(t) do o[k] = v end
    return o
end
local function dump(t)
    local o = {}
    for k, v in pairs(t) do o[#o + 1] = k .. '=' .. tostring(v) end
    table.sort(o)
    return table.concat(o, ' ')
end

---------------------------------------------------------------------------------------------------------------------------
-- the store: round trip, validation
do
    local d = fresh()
    local v, why = store.load(d, 'berrant', DEF)
    check('store: no file: the defaults', same(v, DEF) and why == nil, dump(v))
    check('store: no file: none is made', slurp(d .. 'data/settings_berrant.lua') == nil)
    v.size = 9
    check('store: the defaults are not the table handed out', DEF.size == 1.0)
    local mine = with({size = 0.7, wintype = 5, nav = false, nav_key = 'a "quote" \\ and\na line', active_tab = ''})
    check('store: saved', store.save(d, 'berrant', mine, DEF))
    v, why = store.load(d, 'berrant', DEF)
    check('store: read back', same(v, mine) and why == nil, dump(v))
    check('store: another character has none of it', same(store.load(d, 'aldreth', DEF), DEF))
    mine.size = 1 / 3
    store.save(d, 'berrant', mine, DEF)
    check('store: a number comes back exactly', store.load(d, 'berrant', DEF).size == 1 / 3)
    check('store: the file name is made safe', store.file_of('a/b') == 'data/settings_a_b.lua')

    write(d .. 'data/settings_berrant.lua', 'return {size = "2", wintype = 0/0, nav = "true", auto_hide = 1, nav_key = 5, ' ..
        'active_tab = "quest", other = 3, [1] = 2}\n')
    v, why = store.load(d, 'berrant', DEF)
    check('store: a value of another type is its default, the rest is kept', same(v, with({active_tab = 'quest'})) and not why, dump(v))
    write(d .. 'data/settings_berrant.lua', 'return {size = 1/0, wintype = -1/0, nav = false}')
    check('store: numbers must be finite', same(store.load(d, 'berrant', DEF), with({nav = false})))
    store.save(d, 'berrant', {size = 0 / 0, extra = 1, nav = false}, DEF)
    check('store: nor is a bad value or an unknown key saved', same(store.load(d, 'berrant', DEF), with({nav = false}))
        and not slurp(d .. 'data/settings_berrant.lua'):find('extra', 1, true))

    for name, src in pairs({['cut short'] = 'return {\n    ["size"] = 0.7,\n    ["wint', empty = '', ['not a table'] = 'return 5',
                            ['an error'] = 'return {size = nothing.x}', ['a call'] = 'os.exit(3) return {}'}) do
        write(d .. 'data/settings_berrant.lua', src)
        local ok, t, w = pcall(store.load, d, 'berrant', DEF)
        check('store: ' .. name .. ': the defaults, and named', ok and same(t, DEF) and w == 'data/settings_berrant.lua', w or t)
        check('store: ' .. name .. ': the load leaves it alone', slurp(d .. 'data/settings_berrant.lua') == src)
    end
    store.save(d, 'berrant', with({size = 2}), DEF)
    check('store: the next save replaces it', same(store.load(d, 'berrant', DEF), with({size = 2})))
end

---------------------------------------------------------------------------------------------------------------------------
-- a character's file that is there but cannot be opened, and one of compiled Lua
local OWN = 'return {["size"] = 1.3, ["nav_key"] = "ctrl+n", ["wintype"] = 2}'
local OLD = '<settings><global><size>2</size><nav_key>f10</nav_key></global></settings>'
-- fn() while io.open cannot open the files whose name ends in `name`, as another program holding them open does
local function locked(name, fn)
    local open = io.open
    io.open = function(p, mode)
        if p:sub(-#name) == name then return nil, p .. ': Permission denied', 13 end
        return open(p, mode)
    end
    local r = {pcall(fn)}
    io.open = open
    if not r[1] then error(r[2], 0) end
    return unpack(r, 2, 4)
end
do
    local d = fresh()
    local path = d .. 'data/settings_berrant.lua'
    write(path, OWN)
    write(d .. 'data/settings.xml', OLD)
    local v, why, held = locked('settings_berrant.lua', function() return store.load(d, 'berrant', DEF) end)
    check('locked: the defaults, not the old file', same(v, DEF) and held == true, dump(v))
    check('locked: named, with the reason', why == 'data/settings_berrant.lua (Permission denied)', why)
    check('locked: the file is as it was', slurp(path) == OWN)
    check('locked: read once it can be opened', store.load(d, 'berrant', DEF).size == 1.3)
    v, why, held = locked('settings.xml', function() return store.load(d, 'aldreth', DEF) end)
    check('locked: the old file: the defaults, named, no file made', same(v, DEF) and not held
        and why == 'data/settings.xml (Permission denied)' and slurp(d .. 'data/settings_aldreth.lua') == nil, why)
    check('locked: the old file: imported later', store.load(d, 'aldreth', DEF).size == 2)

    -- in the addon: what the player does with the window leaves the file alone, a setting replaces it
    local env = locked('settings_berrant.lua', function() return load(d) end)
    check('locked: said so', said(env, 'data/settings_berrant.lua (Permission denied) unreadable, defaults in use'))
    check('locked: defaults in use', env.app.settings.size == 1 and env.app.settings.nav_key == 'ctrl+k')
    for _, c in ipairs({'hide', 'show', 'compact', 'compact', 'records'}) do env.cmd(c) end
    env.win():pad_click({id = 'navtab', i = 2})
    env.fire('logout')
    check('locked: the window and the tab save nothing', slurp(path) == OWN)
    env.fire('login', 'Berrant')
    check('locked: the next login reads it', env.app.settings.size == 1.3)
    env = locked('settings_berrant.lua', function() return load(d) end)
    env.cmd('wintype', '3')
    check('locked: a setting is saved', loadstring(slurp(path))().wintype == 3)
    env.cmd('hide')
    check('locked: and from then on the window too', loadstring(slurp(path))().visible_on_load == false)
    windower = nil                      -- the store by itself again

    local code = string.dump(loadstring(OWN))
    write(path, code)
    v, why = store.load(d, 'berrant', DEF)
    check('compiled Lua: refused', same(v, DEF) and why == 'data/settings_berrant.lua (compiled Lua)', why)
    check('compiled Lua: left alone', slurp(path) == code)
end

---------------------------------------------------------------------------------------------------------------------------
-- the window's place (core/places.lua): the same two, and the places of other screens stay in the file
do
    local d = fresh()
    local path = d .. 'data/places_berrant.lua'
    local PLACES = 'return {["3840x2160"] = {x = 11, y = 22, w = 633, h = 744}, ["2560x1440"] = {x = 5, y = 6, w = 500, h = 600}}'
    write(path, PLACES)
    package.loaded['core/places'] = nil
    local places = require('core/places')
    local at = {x = 1, y = 2, w = 500, h = 600}
    local p, why = locked('places_berrant.lua', function() return places.load(d, 'berrant', 3840, 2160) end)
    check('places, locked: none, and why', p == nil and why == 'data/places_berrant.lua (Permission denied)', why)
    check('places, locked: not saved over, also once it can be opened', places.save(d, 'berrant', 3840, 2160, at) == false and slurp(path) == PLACES)
    check('places, locked: another character saves', places.save(d, 'aldreth', 3840, 2160, at) == true)
    p, why = places.load(d, 'berrant', 3840, 2160)
    check('places, locked: read once it can be opened', p and p.x == 11 and why == nil, why)
    check('places: then saved, the other screen kept', places.save(d, 'berrant', 3840, 2160, at) == true
        and places.load(d, 'berrant', 3840, 2160).x == 1 and places.load(d, 'berrant', 2560, 1440).x == 5)
    write(path, PLACES)
    check('places, locked at the save only: not saved over',
        locked('places_berrant.lua', function() return places.save(d, 'berrant', 3840, 2160, at) end) == false and slurp(path) == PLACES)
    p, why = places.load(d, 'cobalt', 3840, 2160)
    check('places: no file is no fault', p == nil and why == nil, why)
    write(d .. 'data/places.lua', 'return {["cobalt"] = {["2560x1440"] = {x = 7, y = 8, w = 500, h = 600}}}')
    p, why = locked('data/places.lua', function() return places.load(d, 'cobalt', 3840, 2160) end)
    check('places, locked: the old shared file, named, no file made', p == nil and why == 'data/places.lua (Permission denied)'
        and places.save(d, 'cobalt', 3840, 2160, at) == false and slurp(d .. 'data/places_cobalt.lua') == nil, why)

    -- in the addon
    local env = locked('places_berrant.lua', function()
        local e = load(d)
        e.cmd('show')
        return e
    end)
    check('places, locked: said so', said(env, 'data/places_berrant.lua (Permission denied) unreadable, the window place is not saved'))
    check('places, locked: the default place', env.win() and env.win().x == 200, env.win() and env.win().x)
    env.fire('logout')
    check('places, locked: logout leaves the file alone', slurp(path) == PLACES)
    env.fire('login', 'Berrant')
    check('places, locked: the next login reads it', env.win().x == 11 and env.win().y == 22, env.win().x)
    windower = nil                      -- the store by itself again

    write(path, string.dump(loadstring(PLACES)))
    check('places, compiled Lua: refused', places.load(d, 'berrant', 3840, 2160) == nil)
end

---------------------------------------------------------------------------------------------------------------------------
-- the one-time import of data/settings.xml
local XML = [[
<?xml version="1.1" ?>
<settings>
    <!--
        <size>3</size> a comment
    -->
    <global>
        <active_tab>quest</active_tab>
        <auto_hide>TRUE</auto_hide>
        <nav_key>ctrl+n</nav_key>
        <size>1.5</size>
        <wintype>wide</wintype>
        <pos>
            <size>12</size>
            <wintype>8</wintype>
        </pos>
    </global>
    <berrant>
        <nav>false</nav>
        <size>0.7</size>
        <wintype>5</wintype>
        <unknown>1</unknown>
    </berrant>
    <Cotillion>
        <nav_key>ctrl+&lt;</nav_key>
        <size>big</size>
        <active_tab />
    </Cotillion>
</settings>
]]
do
    local d = fresh()
    write(d .. 'data/settings.xml', XML)
    local G = {active_tab = 'quest', auto_hide = true, nav_key = 'ctrl+n', size = 1.5}
    local v, why = store.load(d, 'berrant', DEF)
    local want = with(G) want.nav, want.size, want.wintype = false, 0.7, 5
    check('import: global, then the character over it', same(v, want) and not why, dump(v))
    check('import: a character without a section: global', same(store.load(d, 'aldreth', DEF), with(G)))
    want = with(G) want.nav_key, want.active_tab = 'ctrl+<', ''
    check('import: a section in capitals; a value of the wrong type leaves the global one', same(store.load(d, 'cotillion', DEF), want))
    local d2 = fresh()
    write(d2 .. 'data/settings.xml', XML)
    check('import: a name in capitals', store.load(d2, 'BERRANT', DEF).size == 0.7)
    check('import: written at once', slurp(d .. 'data/settings_berrant.lua') ~= nil and slurp(d .. 'data/settings_aldreth.lua') ~= nil)
    check('import: the old file is as it was', slurp(d .. 'data/settings.xml') == XML)
    write(d .. 'data/settings.xml', (XML:gsub('0%.7', '2.5')))
    check('import: once', store.load(d, 'berrant', DEF).size == 0.7)

    for name, src in pairs({['cut short'] = XML:sub(1, 400), ['cut in a tag'] = XML:sub(1, #XML - 4), empty = '', ['not xml'] = 'size = 2',
                            ['tags that do not match'] = '<settings><global><size>2</global></size></settings>'}) do
        local e = fresh()
        write(e .. 'data/settings.xml', src)
        local ok, t, w = pcall(store.load, e, 'berrant', DEF)
        check('import: ' .. name .. ': the defaults, and named', ok and same(t, DEF) and w == 'data/settings.xml', w or t)
        check('import: ' .. name .. ': no file is made of it', slurp(e .. 'data/settings_berrant.lua') == nil)
        write(e .. 'data/settings.xml', XML)
        check('import: ' .. name .. ': read again once it is whole', store.load(e, 'berrant', DEF).size == 0.7)
    end
end

---------------------------------------------------------------------------------------------------------------------------
-- issue 17: three characters on one client; each keeps exactly its own values, at every step and in every file
local function session(legacy)
    local tag = legacy and 'issue 17 (old file)' or 'issue 17'
    local d = fresh()
    if legacy then write(d .. 'data/settings.xml', legacy) end
    local env = load(d, {player = 'Berrant'})
    local held = env.app.settings
    local want, now = {}, 'berrant'
    local function values(char)
        want[char] = want[char] or {size = 1, wintype = 0, visible_on_load = true, auto_hide = false, active_tab = 'mission'}
        return want[char]
    end
    local function verify(step)
        local s = env.app.settings
        for k, v in pairs(values(now)) do check(('%s: %s: %s has its own %s'):format(tag, step, now, k), s[k] == v, s[k]) end
        for char, w in pairs(want) do
            local src = slurp(d .. 'data/settings_' .. char .. '.lua')
            if src then
                local t = loadstring(src)()
                for k, v in pairs(w) do check(('%s: %s: the file of %s: %s'):format(tag, step, char, k), t[k] == v, t[k]) end
            end
        end
        check(tag .. ': ' .. step .. ': the app holds the same table', s == held)
        check(tag .. ': ' .. step .. ': settings.xml untouched', slurp(d .. 'data/settings.xml') == legacy)
    end
    local function to(name)
        env.fire('logout')
        env.fire('login', name)
        now = name:lower()
        verify('login ' .. now)
    end
    if legacy then
        want.berrant = {size = 1, wintype = 2, visible_on_load = true, auto_hide = false, active_tab = 'mission'}
        want.aldreth = {size = 1, wintype = 0, visible_on_load = true, auto_hide = true, active_tab = 'mission'}
    end
    verify('load')
    env.cmd('size', '0.7')
    env.cmd('wintype', '5')
    values('berrant').size, values('berrant').wintype = 0.7, 5
    verify('A sets size and style')
    check(tag .. ': the view follows', near(require('core/nui').view.f, 0.7))
    to('Aldreth')
    check(tag .. ': the view follows B', near(require('core/nui').view.f, 1))
    env.cmd('autohide', legacy and 'off' or 'on')
    values('aldreth').auto_hide = not legacy
    verify('B changes another setting')
    to('Cotillion')
    env.cmd('size', '1.3')
    env.cmd('records')
    values('cotillion').size, values('cotillion').active_tab = 1.3, 'records'
    verify('C sets size and tab')
    to('Berrant')
    env.cmd('size', 'reset')
    env.cmd('wintype', 'auto')
    values('berrant').size, values('berrant').wintype = 1, 0
    verify('A resets')
    to('Aldreth')
    env.cmd('size', '+')
    values('aldreth').size = 1.1
    verify('B sets size')
    to('Cotillion')
    to('Berrant')
    env.fire('unload')
    -- the addon loaded again on each of them
    for _, name in ipairs({'Aldreth', 'Cotillion', 'Berrant'}) do
        env = load(d, {player = name})
        held, now = env.app.settings, name:lower()
        verify('reload on ' .. now)
        env.cmd('hide')
        env.cmd('show')
        verify('a save on ' .. now)
    end
end
session(nil)
session('<?xml version="1.1" ?>\n<settings>\n    <global>\n        <size>1</size>\n        <wintype>0</wintype>\n    </global>\n' ..
    '    <aldreth>\n        <auto_hide>true</auto_hide>\n    </aldreth>\n    <berrant>\n        <wintype>2</wintype>\n    </berrant>\n</settings>\n')

---------------------------------------------------------------------------------------------------------------------------
-- a broken file in the addon: it loads, says so, and the next change writes that character's file only
do
    local d = fresh()
    write(d .. 'data/settings_berrant.lua', 'return {["size"] = 0.')
    write(d .. 'data/settings_aldreth.lua', 'return {size = 2, wintype = 4}')
    local env = load(d, {player = 'Aldreth'})
    env.fire('logout')
    env.fire('login', 'Berrant')
    check('broken: said so', said(env, 'data/settings_berrant.lua unreadable, defaults in use'))
    check('broken: defaults, not the values of the character before', env.app.settings.size == 1 and env.app.settings.wintype == 0)
    check('broken: left alone until a change', slurp(d .. 'data/settings_berrant.lua') == 'return {["size"] = 0.')
    env.cmd('wintype', '3')
    check('broken: a change replaces it', loadstring(slurp(d .. 'data/settings_berrant.lua'))().wintype == 3)
    check('broken: the other file is as it was', slurp(d .. 'data/settings_aldreth.lua') == 'return {size = 2, wintype = 4}')
end

---------------------------------------------------------------------------------------------------------------------------
-- nobody logged in; the character's name not known yet
do
    local d = fresh()
    write(d .. 'data/settings_berrant.lua', 'return {size = 2}')
    local env = load(d, {logged_in = false})
    check('title screen: defaults', env.app.settings.size == 1)
    env.cmd('size', '0.7')
    env.cmd('show')
    env.win():on_place()
    env.fire('unload')
    check('title screen: nothing saved', env.saves == 0 and slurp(d .. 'data/settings_global.lua') == nil
        and slurp(d .. 'data/places_global.lua') == nil and slurp(d .. 'data/settings_nil.lua') == nil
        and slurp(d .. 'data/places_nil.lua') == nil)
    check('title screen: the file is as it was', slurp(d .. 'data/settings_berrant.lua') == 'return {size = 2}')
    env.fire('login', 'Berrant')
    check('title screen: then the character that logs in', env.app.settings.size == 2, env.app.settings.size)
    env.fire('logout')
    local saves = env.saves
    env.cmd('size', '0.7')
    check('after a logout: nothing saved', env.saves == saves and slurp(d .. 'data/settings_berrant.lua') == 'return {size = 2}')

    -- loaded between zones: logged in, but get_player() gives nothing for a while
    env = load(d, {unnamed = true})
    env.frame()
    check('between zones: not shown yet, defaults', env.win() == nil and env.app.settings.size == 1)
    env.cmd('compact')
    check('between zones: nothing saved', slurp(d .. 'data/settings_berrant.lua') == 'return {size = 2}')
    env.player = 'Berrant'
    env.frame(1.1)
    check('between zones: the character once it is named', env.app.settings.size == 2 and env.win() ~= nil and env.win().visible)
end

---------------------------------------------------------------------------------------------------------------------------
-- the window's place at logout goes to the character's own file
do
    local d = fresh()
    local env = load(d)
    local win = env.win()
    win.x, win.y = 321, 234
    env.fire('logout')
    local src = slurp(d .. 'data/places_berrant.lua')
    check('logout: the place is in the character\'s file', src and src:find('x = 321, y = 234', 1, true) ~= nil, src)
    check('logout: no places_global.lua', slurp(d .. 'data/places_global.lua') == nil)
    env.fire('login', 'Aldreth')
    win.x, win.y = 50, 60
    env.fire('logout')
    env.fire('login', 'Berrant')
    check('login: back at its own place', win.x == 321 and win.y == 234, win.x .. ',' .. win.y)
end

---------------------------------------------------------------------------------------------------------------------------
-- a change of Size or Scale: the window stays where it is on screen
local function f() return require('core/nui').view.f end
-- a Settings button in window px, and what is under a point of the screen now
local function button(win, key, step)
    for _, h in ipairs(win.content_b.hits) do
        if h.id == 'set' and h.key == key and h.step == step then
            local x, y = win:to_win((h.x0 + h.x1) / 2, (h.y0 + h.y1) / 2)
            return (win.x + x) * f(), (win.y + y) * f()
        end
    end
end
local function under(win, px, py)
    local h = win:hit_at(px / f() - win.x, py / f() - win.y)
    return h and h.id == 'set' and h.key .. tostring(h.step or '') or tostring(h and h.id)
end
-- a click at a point of the screen in window px, as Windower gives it: UI px (ui: window px per UI px)
local function click(env, px, py, ui)
    ui = ui or 1
    env.fire('mouse', 0, px / ui, py / ui, 0, false)
    env.fire('mouse', 1, px / ui, py / ui, 0, false)
    env.fire('mouse', 2, px / ui, py / ui, 0, false)
end
local function on_settings(d, opts)
    local env = load(d, opts)
    local win = env.win()
    win.x, win.y = 700, 500
    env.app:go('settings', {}, 0)
    win:invalidate('all') win:flush()
    return env, win
end
local function place_of(d, char, key)
    local src = slurp(d .. 'data/places_' .. char .. '.lua')
    return src and loadstring(src)()[key]
end

for _, ui in ipairs({1, 1.5}) do
    local d = fresh()
    local tag = ui == 1 and 'click: ' or 'click, game UI scaled: '
    local env, win = on_settings(d, ui ~= 1 and {ui_w = 2560, ui_h = 1440} or nil)
    local w, h = win.w, win.h
    local px, py = button(win, 'size', 1)
    local ox, oy = px / f() - win.x, py / f() - win.y
    for i = 1, 5 do
        click(env, px, py, ui)
        check(tag .. 'size up ' .. i, near(f(), 1 + i / 10), f())
        check(tag .. 'the same point of the window under the mouse ' .. i, near(px / f() - win.x, ox) and near(py / f() - win.y, oy))
        check(tag .. 'the button is still there ' .. i, under(win, px, py) == 'size1', under(win, px, py))
        check(tag .. 'drawn there ' .. i, env.N.pos[1][1] == win.x and env.N.pos[1][2] == win.y)
    end
    check(tag .. 'width and height unchanged', win.w == w and win.h == h, win.w .. 'x' .. win.h)
    local p = place_of(d, 'berrant', '2560x1440')
    check(tag .. 'the place is saved for the new screen', p and p.x == math.floor(win.x) and p.y == math.floor(win.y) and p.w == w and p.h == h)
    px, py = button(win, 'size', -1)
    for _ = 1, 8 do click(env, px, py, ui) end
    check(tag .. 'and down, the button under the mouse', near(f(), 0.7) and under(win, px, py) == 'size-1', f() .. ' ' .. under(win, px, py))
end

-- the Scale row keeps its button under the mouse too
do
    local env, win = on_settings(fresh(), {ui_w = 2560, ui_h = 1440})
    local px, py = button(win, 'scale')
    click(env, px, py, 1.5)
    check('click: scale: Game UI', env.app.settings.scale_mode == 'ui' and near(f(), 1.5), f())
    check('click: scale: the button is still under the mouse', under(win, px, py) == 'scale', under(win, px, py))
end

-- a command, the keyboard and the controller: the top-left corner stays
do
    local d = fresh()
    local env, win = on_settings(d)
    local w, h = win.w, win.h
    local function corner() return near(win.x * f(), 700) and near(win.y * f(), 500) end
    env.fire('mouse', 0, 900, 700, 0, false)              -- the mouse over the window is no click
    for _, c in ipairs({{'size', '1.3'}, {'size', '+'}, {'size', '0.6'}, {'scale', 'sim', '1920', '1080'}, {'scale', 'one'}, {'size', 'reset'}}) do
        local f0 = f()
        env.cmd(unpack(c))
        check('command: ' .. table.concat(c, ' ') .. ': the view changed', f() ~= f0)
        check('command: ' .. table.concat(c, ' ') .. ': the corner stays', corner(), win.x * f() .. ',' .. win.y * f())
    end
    check('command: width and height unchanged', win.w == w and win.h == h)
    check('command: back where it was', near(win.x, 700) and near(win.y, 500))
    for _, hit in ipairs(win.content_b.hits) do if hit.key == 'size' and hit.step == 1 then win.cursor = hit end end
    win.pad_mode = true
    win:pad_activate()
    check('keyboard or controller: the corner stays', near(f(), 1.1) and corner(), f() .. ' ' .. win.x * f())
    -- out of range: the view falls back to 1, and the corner stays with whatever factor that is
    env.cmd('size', '3')
    env.cmd('scale', 'sim', '1920', '1080')
    check('fallback: said so', said(env, 'scale out of range'))
    check('fallback: the corner stays', f() == 1 and corner(), f() .. ' ' .. win.x)
end

-- at the edge of the screen: the clamp of place_window
do
    local d = fresh()
    local env, win = on_settings(d)
    win.x, win.y = 3700, 2100
    env.cmd('size', '2')
    check('edge: only what does not fit is moved', win.x == 1850 and win.y == 1080 - 40, win.x .. ',' .. win.y)
    win.x, win.y = 1860, 1040
    env.cmd('size', '1')
    env.cmd('size', '3')
    check('edge: clamped to the new screen', win.x == 1280 - 60 and win.y == 720 - 40, win.x .. ',' .. win.y)
    check('edge: the size never exceeds the screen', win.w == 620 and win.h == 720, win.w .. 'x' .. win.h)
    local p = place_of(d, 'berrant', '1280x720')
    check('edge: the clamped place is the one saved', p and p.x == 1220 and p.y == 680)
    check('edge: with the size the player chose', p and p.w == 620 and p.h == 760, p and p.h)
end

-- a screen too small for the window: it is cut to fit, and the size the player chose comes back
do
    local d = fresh()
    local opts = {screen_w = 1920, screen_h = 1080}
    local env = load(d, opts)
    local win = env.win()
    win.x, win.y, win.w, win.h = 300, 100, 620, 900
    win.on_place()
    local function is(w, h) return win.w == w and win.h == h end
    local function size() return win.w .. 'x' .. win.h end
    env.cmd('size', '2')
    check('cut: to the smaller screen', is(620, 540), size())
    local p = place_of(d, 'berrant', '960x540')
    check('cut: the chosen size is saved', p and p.w == 620 and p.h == 900, p and p.h)
    env.cmd('size', '3')
    check('cut: further', is(620, 360), size())
    env.cmd('size', '1')
    check('cut: size 1 again: the chosen size', is(620, 900), size())
    env.cmd('scale', 'sim', '960', '540')
    check('cut: by Scale', is(620, 540), size())
    env.cmd('scale', 'one')
    check('cut: and back', is(620, 900), size())
    env.cmd('size', '2')
    env.fire('logout')
    env.fire('login', 'Berrant')
    check('cut: the same after a login', is(620, 540), size())
    env = load(d, opts)
    win = env.win()
    env.cmd('size', '1')
    check('cut: and after a reload', is(620, 900), size())

    -- the grip: what is dragged is the new size, a side that is not dragged keeps the chosen one
    local function drag(edge, dx, dy)
        for _, h in ipairs(win.chrome_b.hits) do
            if h.resize == edge then
                local x, y = (win.x + h.x0 + 2) * f(), (win.y + h.y0 + 2) * f()
                env.fire('mouse', 0, x, y, 0, false)
                env.fire('mouse', 1, x, y, 0, false)
                env.fire('mouse', 0, x + dx * f(), y + dy * f(), 0, false)
                env.fire('mouse', 2, x + dx * f(), y + dy * f(), 0, false)
                env.frame()
                return
            end
        end
    end
    env.cmd('size', '2')
    win.x, win.y = 100, 4
    win:invalidate('all') win:flush()
    drag('x', -50, 0)
    check('grip: the width is dragged', win.w == 570, size())
    env.cmd('size', '1')
    check('grip: the width is the new one, the height the chosen one', is(570, 900), size())
    env.cmd('size', '2')
    win.x, win.y = 100, 4
    win:invalidate('all') win:flush()
    local h0 = win.h
    drag('y', 0, -100)
    check('grip: the height is dragged', win.h == h0 - 100, size())
    env.cmd('size', '1')
    check('grip: and is the new one', is(570, h0 - 100), size())
end

-- //cr reset: the default size and place, saved
do
    local d = fresh()
    local env = load(d)
    local win = env.win()
    win.x, win.y, win.w, win.h = 700, 500, 1000, 1200
    win.on_place()
    env.cmd('reset')
    check('reset: size and place', win.w == 620 and win.h == 760 and win.x == 200 and win.y == 150, win.w .. 'x' .. win.h)
    local p = place_of(d, 'berrant', '3840x2160')
    check('reset: saved', p and p.w == 620 and p.h == 760 and p.x == 200 and p.y == 150)
    win.w, win.h = 1000, 1200
    env.cmd('size', '3')
    env.cmd('reset')
    env.cmd('size', '1')
    check('reset: the chosen size too, where the screen cuts it', win.w == 620 and win.h == 760, win.w .. 'x' .. win.h)
end

-- a place saved before for the new screen: not loaded by the change, loaded at login and at start
do
    local d = fresh()
    write(d .. 'data/places_berrant.lua', 'return {["1920x1080"] = {x = 11, y = 22, w = 500, h = 400}, ["3840x2160"] = {x = 700, y = 500, w = 620, h = 760}}')
    write(d .. 'data/places_aldreth.lua', 'return {["1920x1080"] = {x = 33, y = 44, w = 510, h = 410}}')
    write(d .. 'data/settings_aldreth.lua', 'return {size = 2}')
    local env = load(d)
    local win = env.win()
    check('saved place: loaded at start', win.x == 700 and win.y == 500)
    env.cmd('size', '2')
    check('saved place: not loaded by a change of Size', win.x == 350 and win.y == 250 and win.w == 620 and win.h == 760, win.x .. ',' .. win.y)
    local p = place_of(d, 'berrant', '1920x1080')
    check('saved place: replaced by where the window is', p and p.x == 350 and p.y == 250 and p.w == 620)
    p = place_of(d, 'berrant', '3840x2160')
    check('saved place: the other screen keeps its own', p and p.x == 700)
    env.fire('logout')
    env.fire('login', 'Aldreth')
    check('saved place: loaded at login', win.x == 33 and win.y == 44 and win.w == 510 and win.h == 410, win.x .. ',' .. win.y)
    env.fire('logout')
    env.fire('login', 'Berrant')
    check('saved place: the changed one at the next login', win.x == 350 and win.y == 250 and win.w == 620, win.x .. ',' .. win.y)
    env.cmd('reset')
    check('reset: as before', win.x == 200 and win.y == 150, win.x .. ',' .. win.y)
end

---------------------------------------------------------------------------------------------------------------------------
-- the text font (test_font.lua tests what it does): saved per character, and new in files of an earlier version
do
    local F = dofile('test/fonts.lua')
    local fonts = F.fake({['Segoe UI'] = F.WIDE, Tahoma = F.NARROW})
    local function pc(f) return {fake = {fonts = f, metrics = F.GAME}} end
    local d = fresh()
    write(d .. 'data/settings_berrant.lua', 'return {\n    ["size"] = 0.9,\n    ["visible_on_load"] = true,\n}\n')
    local env = load(d, pc(fonts))
    check('font: a file of an earlier version: the game\'s, size 14, the rest kept',
        env.app.settings.font == 'game' and env.app.settings.text_size == 14 and near(env.app.settings.size, 0.9))
    env.cmd('font', 'segoe', 'ui')
    env.app.prefs.change('text_size', 1)
    env.frame()
    check('font: saved, by the font\'s own name', slurp(d .. 'data/settings_berrant.lua'):find('"Segoe UI"', 1, true) ~= nil)
    env.fire('logout')
    env.fire('login', 'Aldreth')
    env.frame()
    check('font: another character has the game\'s', env.app.settings.font == 'game' and env.app.settings.text_size == 14)
    env = load(d, pc(fonts))
    env.frame()
    check('font: loaded again', env.app.settings.font == 'Segoe UI' and env.app.settings.text_size == 15
        and env.N.font_opens[1] and env.N.font_opens[1].name == 'Segoe UI')
    -- the file on a PC without the font: used as it is, not rewritten
    local file = slurp(d .. 'data/settings_berrant.lua')
    env = load(d, pc({}))
    env.frame() env.frame()
    check('font: on a PC without it: said', said(env, "font 'Segoe UI' is not installed"))
    env.app.prefs.change('nav')
    check('font: and kept when something else is saved', slurp(d .. 'data/settings_berrant.lua'):find('"Segoe UI"', 1, true) ~= nil and file ~= nil)
    write(d .. 'data/settings_berrant.lua', 'return {font = 5, text_size = "big", size = 0.9}')
    env = load(d, pc(fonts))
    env.frame()
    check('font: values of another type: the defaults', env.app.settings.font == 'game' and env.app.settings.text_size == 14)
end

os.execute = execute
if UNIX then os.execute(('rm -rf "%s"'):format(ROOT)) end
print(('test_settings: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
