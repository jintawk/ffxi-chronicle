--[[
    test_remember.lua - the window comes back as the player left it: shown or hidden, collapsed or not, for each character. On the
    real chronicle.lua and the real settings files through test/harness.lua (fake Windower, fake DLL).

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_remember.lua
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
-- a new, empty data folder for one test -> its path
local function fresh()
    dirs = dirs + 1
    local d = ROOT .. 'r' .. dirs .. '/'
    if UNIX then execute(('mkdir -p "%sdata/progress"'):format(d))
    else execute(('mkdir "%s" >nul 2>&1'):format((d .. 'data/progress'):gsub('/', '\\'))) end
    return d
end
local function write(p, s) local f = assert(io.open(p, 'wb')) f:write(s) f:close() end
local function file(d, char) return d .. 'data/settings_' .. char .. '.lua' end
-- the character's file as a table, empty when there is none
local function saved(d, char)
    local f = io.open(file(d, char), 'rb')
    if not f then return {} end
    local s = f:read('*a')
    f:close()
    return loadstring(s)()
end

local function load(d, opts)
    opts = opts or {}
    opts.store, opts.data_dir = 'file', d
    return H.load(opts)
end
local function shown(env) local w = env.win() return w ~= nil and w.visible and env.N.layers[1] ~= nil end
local function hidden(env) local w = env.win() return (w == nil or not w.visible) and env.N.layers[1] == nil end
local function to(env, name) env.fire('logout') env.fire('login', name) end

package.path = './?.lua;' .. package.path
local B = require('ui/pad').B
local K, LCTRL, ESC, BKSP = 0x25, 0x1D, 0x01, 0x0E

local function press(env, buttons)
    local p = env.N.padstate
    p.buttons, p.seq = buttons, p.seq + 1
    env.frame()
end
local function tap(env, buttons) press(env, buttons) press(env, 0) end
local function chord(env) press(env, B.l3) press(env, B.l3 + B.r3) press(env, 0) end
local function key(env, dik) env.fire('keyboard', dik, true, 0, false) env.fire('keyboard', dik, false, 0, false) end
local function nav_key(env)
    env.fire('keyboard', LCTRL, true, 0, false)
    key(env, K)
    env.fire('keyboard', LCTRL, false, 0, false)
end
-- a click on one of the window's own buttons
local function click(env, id)
    local win = env.win()
    for _, h in ipairs(win.chrome_b.hits) do
        if h.id == id then
            local x, y = win.x + (h.x0 + h.x1) / 2, win.y + (h.y0 + h.y1) / 2
            env.fire('mouse', 0, x, y, 0, false)
            env.fire('mouse', 1, x, y, 0, false)
            env.fire('mouse', 2, x, y, 0, false)
            return
        end
    end
    error('no button ' .. id)
end
-- the cursor on one of them, then the controller's Confirm
local function confirm_on(env, id)
    local win = env.win()
    for _, h in ipairs(win.chrome_b.hits) do if h.id == id then win.cursor = h end end
    tap(env, B.a)
end

---------------------------------------------------------------------------------------------------------------------------
-- hidden stays hidden, shown stays shown, over a logout and over a reload
do
    local d = fresh()
    local env = load(d)
    check('new: shown at load', shown(env))
    check('new: nothing written by the load', env.saves == 0 and next(saved(d, 'berrant')) == nil, env.saves)
    env.cmd('hide')
    check('hide: saved at once', saved(d, 'berrant').visible_on_load == false)
    local saves = env.saves
    env.fire('logout')
    check('logout: writes no settings', env.saves == saves)
    env.fire('login', 'Berrant')
    check('hidden, log out and in: hidden', hidden(env))
    check('login: writes no settings', env.saves == saves)
    env.fire('unload')
    env = load(d)
    env.frame()
    check('hidden, reload: hidden', hidden(env) and env.saves == 0)
    env.cmd('show')
    check('show: saved at once', shown(env) and saved(d, 'berrant').visible_on_load == true)
    saves = env.saves
    env.fire('logout')
    check('logout: hides the window', hidden(env))
    check('logout: the hide is not remembered', saved(d, 'berrant').visible_on_load == true and env.saves == saves
        and env.app.settings.visible_on_load == true)
    env.fire('login', 'Berrant')
    check('shown, log out and in: shown', shown(env) and env.saves == saves)
    env.fire('unload')
    env = load(d)
    check('shown, reload: shown', shown(env) and env.saves == 0)
    env.fire('lose focus')
    env.fire('gain focus')
    check('focus lost and back: nothing remembered', shown(env) and env.saves == 0)
end

---------------------------------------------------------------------------------------------------------------------------
-- each character its own, shown and collapsed
do
    local d = fresh()
    local env = load(d)
    env.cmd('hide')
    to(env, 'Aldreth')
    check('two: a new character starts shown, expanded', shown(env) and not env.win().collapsed)
    env.cmd('compact')
    check('two: collapsed: saved at once, for that one', saved(d, 'aldreth').collapsed_on_load == true
        and saved(d, 'berrant').collapsed_on_load == false)
    local saves = env.saves
    for i = 1, 2 do
        to(env, 'Berrant')
        check('two: A hidden and expanded ' .. i, hidden(env) and not env.win().collapsed)
        to(env, 'Aldreth')
        check('two: B shown and collapsed ' .. i, shown(env) and env.win().collapsed and env.N.layers[2] == nil)
    end
    check('two: the switches write nothing', env.saves == saves)
    env = load(d, {player = 'Aldreth'})
    check('two: reload on B: shown and collapsed', shown(env) and env.win().collapsed)
    env.cmd('compact')
    check('two: expanded: saved at once', saved(d, 'aldreth').collapsed_on_load == false)
    env = load(d, {player = 'Aldreth'})
    check('two: reload on B: expanded', shown(env) and not env.win().collapsed)
    env = load(d, {player = 'Berrant'})
    check('two: reload on A: hidden', hidden(env))
    env.cmd('show')
    env.cmd('compact')
    env.cmd('hide')
    to(env, 'Berrant')
    check('two: hidden and collapsed: hidden', hidden(env))
    env.cmd('show')
    check('two: then shown, still collapsed', shown(env) and env.win().collapsed)
end

---------------------------------------------------------------------------------------------------------------------------
-- every way the player shows, hides, collapses or expands the window: saved once, and there after a reload
local function path(name, before, act, want)
    local d = fresh()
    write(file(d, 'berrant'), ('return {visible_on_load = %s, collapsed_on_load = %s, auto_hide = true, active_tab = "%s"}')
        :format(tostring(before.visible), tostring(before.collapsed == true), before.tab or 'mission'))
    local env = load(d)
    env.packets(H.fixture_packets(530))
    H.feed_roe(env)
    env.frame()
    if before.setup then before.setup(env) end
    local saves = env.saves
    act(env)
    local s = saved(d, 'berrant')
    local function is(e) return shown(e) == want.visible and (not e.win() or e.win().collapsed == want.collapsed) end
    check('path: ' .. name .. ': it does so', is(env))
    check('path: ' .. name .. ': saved', s.visible_on_load == want.visible and s.collapsed_on_load == want.collapsed)
    check('path: ' .. name .. ': one save', env.saves == saves + 1, env.saves - saves)
    check('path: ' .. name .. ': back after a reload', is(load(d)))
end
local function cmd(...)
    local a = {...}
    return function(env) env.cmd(unpack(a)) end
end
local HID, SHOWN, COLL = {visible = false, collapsed = false}, {visible = true, collapsed = false}, {visible = true, collapsed = true}

path('//cr', SHOWN, function(env) env.cmd() end, HID)
path('//cr toggle', SHOWN, cmd('toggle'), HID)
path('//cr hide', SHOWN, cmd('hide'), HID)
path('the close button', SHOWN, function(env) click(env, 'close') end, HID)
path('the close button, from the controller', {visible = true, setup = chord}, function(env) confirm_on(env, 'close') end, HID)
path('the controller\'s Cancel at the root', {visible = true, setup = chord}, function(env) tap(env, B.b) end, HID)
path('Escape at the root', {visible = true, setup = nav_key}, function(env) key(env, ESC) end, HID)
path('Backspace at the root', {visible = true, setup = nav_key}, function(env) key(env, BKSP) end, HID)

path('//cr, hidden', HID, function(env) env.cmd() end, SHOWN)
path('//cr toggle, hidden', HID, cmd('toggle'), SHOWN)
path('//cr show', HID, cmd('show'), SHOWN)
-- the controller is only there once the window has been made: hidden by the player first
local MADE = {visible = true, setup = cmd('hide')}
path('the chord', MADE, chord, SHOWN)
path('//cr pad', MADE, cmd('pad'), SHOWN)
path('the nav key', HID, nav_key, SHOWN)
path('//cr nav', HID, cmd('nav'), SHOWN)
path('//cr open quest', HID, cmd('open', 'quest', 'sandoria', '84'), SHOWN)
path('//cr open record', HID, cmd('open', 'record', '16'), SHOWN)
path('//cr records', {visible = false, tab = 'records'}, cmd('records'), SHOWN)

path('//cr compact', SHOWN, cmd('compact'), COLL)
path('//cr compact, collapsed', COLL, cmd('compact'), SHOWN)
path('the collapse button', SHOWN, function(env) click(env, 'collapse') end, COLL)
path('the expand button', COLL, function(env) click(env, 'collapse') end, SHOWN)
path('the collapse button, from the controller', {visible = true, setup = chord}, function(env) confirm_on(env, 'collapse') end, COLL)
path('the controller\'s Back', {visible = true, setup = chord}, function(env) tap(env, B.back) end, COLL)
path('//cr open, collapsed', COLL, cmd('open', 'quest', 'sandoria', '84'), SHOWN)
path('//cr open, hidden and collapsed', {visible = false, collapsed = true}, cmd('open', 'mission', 'rov', '110'), SHOWN)

---------------------------------------------------------------------------------------------------------------------------
-- what changes nothing writes nothing
do
    local d = fresh()
    local env = load(d)
    env.cmd('show')
    env.cmd('show')
    chord(env)
    chord(env)
    nav_key(env)
    nav_key(env)
    check('no change: shown already', shown(env) and env.saves == 0, env.saves)
    env.cmd('records')
    local saves = env.saves
    env.cmd('records')
    env.cmd('open', 'record', '16')
    env.cmd('open', 'record', '16')
    check('no change: records and open on the same tab', shown(env) and env.saves == saves, env.saves - saves)
    env.cmd('hide')
    env.cmd('hide')
    check('no change: hidden already', env.saves == saves + 1, env.saves - saves)
    env.cmd('open', 'quest', 'atlantis', '1')
    check('no change: a bad link', hidden(env) and env.saves == saves + 1)

    saves = env.saves
    local n = #env.chat
    env.cmd('autoshow')
    check('autoshow: one line', #env.chat == n + 1 and env.chat[n + 1]:find('the window opens as you left it', 1, true) ~= nil,
        env.chat[n + 1])
    check('autoshow: changes nothing', env.saves == saves and hidden(env) and env.app.settings.visible_on_load == false)
    env.cmd('help')
    for i = n + 2, #env.chat do check('help: no autoshow', not env.chat[i]:find('autoshow', 1, true), env.chat[i]) end

    env.cmd('show')
    env.app:go('settings', {}, 0)
    env.frame()
    local rows = require('ui/screens/settings').rows(env.app)
    for _, r in ipairs(rows) do check('Settings: no row for ' .. r.key, r.key ~= 'visible_on_load' and r.key ~= 'collapsed_on_load') end
    check('Settings: the row is not drawn', #rows > 0 and env.N.layers[2].text:find('Open when you log in', 1, true) == nil)
end

---------------------------------------------------------------------------------------------------------------------------
-- while the hook is awaited: the retry shows the window and remembers nothing; what the player asks for meanwhile counts
do
    local function waiting(src, opts)
        local d = fresh()
        if src then write(file(d, 'berrant'), src) end
        opts = opts or {}
        opts.fake = {fail = 'not hooked: signature not found', retry_ms = 1000}
        return load(d, opts), d
    end
    local function hook(env) env.fake_opts.fail = nil env.frame(1.1) end
    local env, d = waiting()
    hook(env)
    check('retry: shown, nothing written', shown(env) and env.saves == 0 and next(saved(d, 'berrant')) == nil)
    env, d = waiting()
    env.cmd('hide')
    check('retry: a hide meanwhile is saved', saved(d, 'berrant').visible_on_load == false)
    hook(env)
    check('retry: and holds', hidden(env))
    env, d = waiting('return {visible_on_load = false}')
    env.cmd('show')
    check('retry: a show meanwhile is saved', saved(d, 'berrant').visible_on_load == true)
    hook(env)
    check('retry: and is done', shown(env) and env.saves == 1)
    env, d = waiting('return {visible_on_load = false}')
    env.cmd('records')
    hook(env)
    check('retry: a tab that could not open is not a window shown', hidden(env) and saved(d, 'berrant').visible_on_load == false)
    env, d = waiting('return {visible_on_load = false}')
    env.cmd('open', 'quest', 'sandoria', '84')
    check('retry: a page asked for: nothing saved yet', env.saves == 0)
    hook(env)
    check('retry: then opened, and the window is remembered shown', shown(env) and env.app.view.name == 'guide'
        and saved(d, 'berrant').visible_on_load == true)

    -- asked for at the title screen, then a character who left it hidden
    env, d = waiting('return {visible_on_load = false}', {logged_in = false})
    env.cmd('show')
    env.fire('login', 'Berrant')
    hook(env)
    check('retry: a show at the title screen does not outlive the login', hidden(env) and env.saves == 0)
end

---------------------------------------------------------------------------------------------------------------------------
-- loaded before the game names the player: a show or hide meanwhile holds and is saved for that character; with none, the window
-- is as the character left it. The step progress and the data get the name once, as at a login
do
    local function named(src, cmds)
        local d = fresh()
        if src then write(file(d, 'berrant'), src) end
        local env = load(d, {unnamed = true})
        env.frame()
        for _, c in ipairs(cmds) do env.cmd(unpack(c)) end
        local names = {}
        for _, m in ipairs({require('core/progress'), require('core/data')}) do
            local real = m.on_login
            m.on_login = function(name) names[#names + 1] = tostring(name) return real(name) end
        end
        env.player = 'Berrant'
        for _ = 1, 4 do env.frame(1.1) end
        return env, d, names
    end
    local env, d, names = named(nil, {{'hide'}})
    check('unnamed: hidden meanwhile: hidden', hidden(env))
    check('unnamed: and saved', saved(d, 'berrant').visible_on_load == false)
    check('unnamed: progress and data get the name, once each', table.concat(names, ' ') == 'Berrant Berrant', table.concat(names, ' '))
    env, d = named('return {visible_on_load = false, size = 0.7}', {{'hide'}, {'show'}})
    check('unnamed: shown meanwhile: shown', shown(env))
    check('unnamed: saved, the other settings kept', saved(d, 'berrant').visible_on_load == true and saved(d, 'berrant').size == 0.7)
    env, d = named('return {visible_on_load = false}', {})
    check('unnamed: nothing chosen: as left, nothing saved', hidden(env) and env.saves == 0)
    env, d = named(nil, {})
    check('unnamed: nothing chosen: shown, nothing saved', shown(env) and env.saves == 0)
    -- the choice is that character's only
    env, d = named(nil, {{'hide'}})
    to(env, 'Aldreth')
    check('unnamed: not for the next character', shown(env) and next(saved(d, 'aldreth')) == nil)
    env = load(fresh(), {unnamed = true})
    env.cmd('hide')
    to(env, 'Aldreth')
    check('unnamed: nor after a logout', shown(env) and env.saves == 0)
end

---------------------------------------------------------------------------------------------------------------------------
-- nobody logged in: nothing is saved
do
    local d = fresh()
    write(file(d, 'berrant'), 'return {visible_on_load = false, collapsed_on_load = true}')
    local env = load(d, {logged_in = false})
    for _, c in ipairs({'show', 'compact', 'hide', 'show'}) do env.cmd(c) end
    check('title screen: nothing saved', env.saves == 0)
    env.fire('login', 'Berrant')
    check('title screen: then as the character left it', hidden(env) and env.win().collapsed)
    env.fire('logout')
    env.cmd('show')
    env.cmd('compact')
    check('after a logout: nothing saved', env.saves == 0 and saved(d, 'berrant').visible_on_load == false
        and saved(d, 'berrant').collapsed_on_load == true)
    env.fire('login', 'Berrant')
    check('after a logout: then as the character left it', hidden(env) and env.win().collapsed)
end

os.execute = execute
if UNIX then os.execute(('rm -rf "%s"'):format(ROOT)) end
print(('test_remember: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
