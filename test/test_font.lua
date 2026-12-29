--[[
    test_font.lua - the option to draw body text in a system font (core/font.lua, chronicle.lua, Settings), on the real chronicle.lua
    through test/harness.lua, with made-up fonts (test/fonts.lua). What it saves is in test_settings.lua, a page's layout in
    test_doc.lua, every page's in test_pages.lua (CR_TEXT).

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_font.lua
]]

local execute = os.execute
if package.config:sub(1, 1) == '/' then os.execute = function() return 0 end end       -- no files are read back here
local H = dofile('test/harness.lua')
local F = dofile('test/fonts.lua')
local tooltip_fit = dofile('test/tooltip_fit.lua')

local pass, fail = 0, 0
local function check(name, cond, detail)
    if cond then pass = pass + 1 else
        fail = fail + 1
        print('FAIL ' .. name .. (detail ~= nil and (': ' .. tostring(detail)) or ''))
    end
end
local function near(a, b) return math.abs(a - b) < 1e-6 end

local HAVE = F.fake({Tahoma = F.NARROW, ['DejaVu Sans'] = F.WIDE, ['My Font'] = F.WIDE})
-- fonts: what this PC has (false: a DLL without system fonts)
local function load(settings, fonts, more)
    local opts = {settings = settings, fake = {metrics = F.GAME, fonts = fonts == nil and HAVE or fonts or nil}}
    for k, v in pairs(more or {}) do
        if k == 'fake' then for fk, fv in pairs(v) do opts.fake[fk] = fv end else opts[k] = v end
    end
    local env = H.load(opts)
    env.packets(H.fixture_packets(530))
    H.feed_roe(env)
    return env, env.win(), env.app
end
local function said(env, s)
    local n = 0
    for _, l in ipairs(env.chat) do if l:find(s, 1, true) then n = n + 1 end end
    return n
end
local function kinds(env)
    local n = {}
    for id = 1, 4 do
        local l = env.N.layers[id]
        for line in ((l and l.text or '') .. '\n'):gmatch('([^\n]*)\n') do
            local k = line:match('^%a')
            if k then n[k] = (n[k] or 0) + 1 end
        end
    end
    return n
end
local function row(key)
    for _, r in ipairs(require('ui/screens/settings').rows(CHRONICLE_TEST.app)) do if r.key == key then return r end end
end
local function click(env, win, key, step)
    for _, h in ipairs(win.content_b.hits) do
        if h.id == 'set' and h.key == key and h.step == step then
            local x, y = win:to_win((h.x0 + h.x1) / 2, (h.y0 + h.y1) / 2)
            local f = require('core/nui').view.f
            for _, t in ipairs({0, 1, 2}) do env.fire('mouse', t, (win.x + x) * f, (win.y + y) * f, 0, false) end
            return true
        end
    end
    return false
end
local INPUT = {mouse = true, keyboard = true, ['incoming chunk'] = true, ['incoming text'] = true}
local function never_in_input(tag, env)
    local bad = {}
    for _, o in ipairs(env.N.font_opens) do if INPUT[o.event] then bad[#bad + 1] = o.name .. ' in ' .. o.event end end
    check(tag .. ': no font opened in an input or packet handler', #bad == 0, table.concat(bad, ', '))
    check(tag .. ': no layer left with a freed font', #env.N.font_dead == 0, #env.N.font_dead)
end
-- every screen once; each(tag) after it
local function tour(env, win, app, each)
    app:home() env.frame() each('home')
    for i = 2, 3 do win:pad_click({id = 'navtab', i = i}) win:pad_leave('pad') each('tab ' .. i) end
    app:area_list('mission', 'cop') each('list')
    app:entry('mission', 'cop', 'Three Paths', 530)
    win:scroll_to(0) win:flush()        -- not where an earlier load left it
    each('page')
    for _, h in ipairs(win.content_b.hits) do
        if h.id == 'link' and h.y0 > 0 then
            win:scroll_to(math.max(0, h.y0 - 100)) win:flush()
            local x, y = win:to_win((h.x0 + h.x1) / 2, (h.y0 + h.y1) / 2)
            env.fire('mouse', 0, win.x + x, win.y + y, 0, false)
            break
        end
    end
    each('tooltip')
    env.fire('mouse', 0, 5, 5, 0, false)
    app:entry('quest', 'sandoria', 'Methods Create Madness') each('requirements')
    app:roe_cat(1) each('category')
    app:roe_sub(1, 1) each('sub-category')
    app:roe_objective(16) each('record')
    app:home()
end

---------------------------------------------------------------------------------------------------------------------------
-- off: nothing is asked of the DLL, and nothing drawn differs from a DLL without system fonts
do
    local shots = {{}, {}}
    for i, fonts in ipairs({HAVE, false}) do
        local env, win, app = load(nil, fonts)
        env.frame()
        tour(env, win, app, function(tag)
            for id = 1, 3 do shots[i][tag .. ' ' .. id] = env.N.layers[id] and env.N.layers[id].text or '' end
            check('off: ' .. tag .. ': no F command', not kinds(env).F)
        end)
        check('off: no font opened', #env.N.font_opens == 0)
    end
    for k, v in pairs(shots[2]) do check('off: the same text as an older DLL: ' .. k, shots[1][k] == v) end
end

---------------------------------------------------------------------------------------------------------------------------
-- on, with a font as wide as the game's: every command is the same but the body text's, moved by one offset
do
    local same = {tahoma = {name = 'Tahoma', px15 = F.GAME.moji}}
    local shots, seen = {{}, {}}, 0
    for i, name in ipairs({'game', 'Tahoma'}) do
        local env, win, app = load({font = name, text_size = 15}, same)
        env.frame()
        tour(env, win, app, function(tag)
            for id = 1, 3 do shots[i][tag .. ' ' .. id] = env.N.layers[id] and env.N.layers[id].text or '' end
        end)
    end
    local dy = 14 - 14           -- the game's baseline less the fake font's ascent at 15 px
    for k, off in pairs(shots[1]) do
        local want = off:gsub('[^\n]+', function(l)
            local x, y, rest = l:match('^T\t([^\t]+)\t([^\t]+)\t(.*)$')
            if not x then return nil end
            seen = seen + 1
            local col, s = rest:match('^(%x+)\t(.*)$')
            return ('F\t#\t%s\t%s\t%s\t2\t%s'):format(x, tonumber(y) + dy, col, s)
        end)
        local got = shots[2][k]:gsub('(%f[%w]F\t)%d+(\t)', '%1#%2')
        check('on: only body text differs: ' .. k, got == want)
    end
    check('on: body text was drawn', seen > 300, seen)
    local ops = require('ui/ops')
    ops.set_metrics({moji = F.GAME.moji, title = F.GAME.title, face = 7, dy = -2.5})
    local b = ops.new()
    b:text(10, 20, {255, 255, 255}, 'Caf\195\169\ta') b:text(1.25, 3, {1, 2, 3, 4}, 'x') b:text(0, 0, {0, 0, 0}, '')
    check('the F command', b:text_out() == 'F\t7\t10\t17.50\tFFFFFFFF\t2\tCafe a\nF\t7\t1.25\t0.50\t01020304\t2\tx', b:text_out())
end

---------------------------------------------------------------------------------------------------------------------------
-- a saved font: opened from prerender, everything drawn in it, titles in the game's
do
    local env, win, app = load({font = 'Tahoma', text_size = 13})
    env.frame()
    check('saved: opened once', #env.N.font_opens == 1 and env.N.font_opens[1].event == 'prerender', #env.N.font_opens)
    local h = next(env.N.fonts)
    check('saved: at its size', h and env.N.fonts[h].size == 13)
    tour(env, win, app, function(tag)
        local k = kinds(env)
        check('saved: ' .. tag .. ': all body text in it, titles in the game\'s', (k.F or 0) > 0 and not k.T and (k.H or 0) > 0 and k.W, k.F)
    end)
    check('saved: still opened once', #env.N.font_opens == 1, #env.N.font_opens)
    check('saved: nothing said', said(env, 'font') == 0)
    never_in_input('saved', env)
    env.cmd('hide') env.frame() env.cmd('show')
    check('saved: hidden and shown again', kinds(env).F and not kinds(env).T)
    env.cmd('status')
    check('saved: named in status', said(env, 'font Tahoma 13') == 1)
end

---------------------------------------------------------------------------------------------------------------------------
-- the Settings rows
do
    local env, win, app = load()
    env.frame()
    app:go('settings', {}, 0)
    check('rows: Font: Game', row('font') and row('font').value == 'Game' and row('font').section == 'Window')
    check('rows: Text size waits for a font', row('text_size').off and not click(env, win, 'text_size', 1))
    app.prefs.change('text_size', 1)
    check('rows: and changes nothing', app.settings.text_size == 14)
    local seen = {}
    for i = 1, 3 do
        check('rows: Font can be clicked', click(env, win, 'font'))
        env.frame()
        seen[i] = row('font').value
        check('rows: saved: ' .. seen[i], env.store.berrant.font == (seen[i] == 'Game' and 'game' or seen[i]), env.store.berrant.font)
        check('rows: one font open at most', (next(env.N.fonts) == nil) == (seen[i] == 'Game') and not (next(env.N.fonts) and next(env.N.fonts, (next(env.N.fonts)))))
        check('rows: drawn in it: ' .. seen[i], (kinds(env).F ~= nil) == (seen[i] ~= 'Game') and (kinds(env).T ~= nil) == (seen[i] == 'Game'))
    end
    check('rows: the fonts this PC has, then the game\'s', table.concat(seen, '|') == 'Tahoma|DejaVu Sans|Game', table.concat(seen, '|'))
    -- the hover's frame after a click that changed the button's width: round the button as it is drawn now, without a mouse move
    do
        local function button(key)
            for _, h in ipairs(win.content_b.hits) do if h.id == 'set' and h.key == key and not h.step then return h end end
        end
        local kit = require('ui/kit')
        local widths, stale = {}, 0
        for i = 1, 3 do
            click(env, win, 'font') env.frame()
            local h = button('font')
            widths[h.x1 - h.x0] = true
            if win.hover ~= h then stale = stale + 1 end
            local x0, y0 = win:to_win(h.x0, h.y0)
            local x1, y1 = win:to_win(h.x1, h.y1)
            local want = require('ui/ops').new()
            kit.frame(want, x0, y0, x1, y1, kit.C.hover_edge)
            check('hover: the frame is the button\'s after click ' .. i, win.overlay_b:text_out():find(want:text_out(), 1, true) ~= nil,
                (want:text_out():gsub('%s', ' ')))
        end
        local n = 0
        for _ in pairs(widths) do n = n + 1 end
        check('hover: the button changed width between fonts', n > 1)
        check('hover: it is the new layout\'s hit after every click', stale == 0, stale)
    end
    check('rows: nothing said about the others', said(env, 'installed') == 0)
    click(env, win, 'font') env.frame()
    for _ = 1, 3 do click(env, win, 'text_size', 1) env.frame() end
    check('rows: Text size stops at 15', app.settings.text_size == 15 and row('text_size').value == '15' and not row('text_size').off)
    for _ = 1, 5 do click(env, win, 'text_size', -1) env.frame() end
    check('rows: and at 12, saved', app.settings.text_size == 12 and env.store.berrant.text_size == 12)
    check('rows: drawn at that size', env.N.fonts[next(env.N.fonts)].size == 12)
    never_in_input('rows', env)

    -- the keyboard and the controller reach both rows
    local nav, keys = require('ui/nav'), {}
    for _, t in ipairs(nav.targets(win)) do if t.h.id == 'set' then keys[#keys + 1] = t.h.key .. tostring(t.h.step or '') end end
    local all = '|' .. table.concat(keys, '|') .. '|'
    check('rows: targets of the cursor', all:find('|wintype|font|text_size-1|text_size1|reset|', 1, true) ~= nil, all)
    env.N.font_opens = {}
    env.fire('keyboard', 0x1D, true, 0, false) env.fire('keyboard', 0x25, true, 0, false)
    env.fire('keyboard', 0x25, false, 0, false) env.fire('keyboard', 0x1D, false, 0, false)
    for _ = 1, 60 do
        if win.cursor and win.cursor.key == 'font' then break end
        env.fire('keyboard', 0xD0, true, 0, false) env.fire('keyboard', 0xD0, false, 0, false)
    end
    check('rows: Down gets to Font', win.cursor and win.cursor.key == 'font')
    env.fire('keyboard', 0x1C, true, 0, false) env.fire('keyboard', 0x1C, false, 0, false)
    env.frame()
    check('rows: Enter changes it', row('font').value == 'DejaVu Sans', row('font').value)
    check('rows: the cursor stays on it', win.cursor and win.cursor.key == 'font')
    never_in_input('rows, keyboard', env)
end

---------------------------------------------------------------------------------------------------------------------------
-- Size and Scale: the font is measured again, and not in the click
do
    local env, win, app = load({font = 'DejaVu Sans', text_size = 14})
    local ops = require('ui/ops')
    env.frame()
    local function f() return require('core/nui').view.f end
    local function fits(tag)
        local want, m = F.adv(F.WIDE, 14, f()), ops.metrics()
        local ok = m.face ~= nil
        for i = 1, 96 do ok = ok and math.abs(m.moji[i] - want[i]) <= 1 / 512 and m.moji[i] * 256 % 1 == 0 end
        check(tag .. ': the widths of this scale', ok)
        local asc = (math.floor(14 * f() + 0.5) - 1) / f()
        check(tag .. ': the baseline of this scale', near(m.dy, 14 - asc), m.dy)
    end
    fits('scale 1')
    app:go('settings', {}, 0)
    click(env, win, 'size', 1)
    check('size: a click waits', near(f(), 1) and near(app.settings.size, 1.1))
    env.frame()
    check('size: and is done in the next frame', near(f(), 1.1), f())
    fits('size 1.1')
    click(env, win, 'scale')
    env.frame()
    fits('scale row')
    env.cmd('scale', 'one') env.cmd('size', '0.8')
    check('size: a command acts at once', near(f(), 0.8))
    fits('size 0.8')
    env.fire('logout')
    env.store.aldreth = {size = 1.3, font = 'DejaVu Sans', text_size = 14, visible_on_load = true}
    env.fire('login', 'Aldreth')
    env.frame()
    fits('login at 1.3')
    env.fire('logout')
    env.store.cotillion = {visible_on_load = true}
    env.fire('login', 'Cotillion')
    env.frame()
    check('login: a character without one: the game\'s', not ops.metrics().face and not kinds(env).F and next(env.N.fonts) == nil)
    never_in_input('size', env)
    -- the same reading place on a page when the widths change
    env.cmd('font', 'Tahoma')
    app:entry('mission', 'cop', 'Three Paths', 530)
    win:scroll_to(900) win:flush()
    local a = win:anchor()
    env.cmd('font', 'DejaVu Sans')
    check('page: the reading place is kept', win:anchor().block == a.block, a.block .. ' ' .. win:anchor().block)
end

---------------------------------------------------------------------------------------------------------------------------
-- the layout of every kind of screen, its tooltips included, at six widths with the narrowest and the widest letters: no text
-- over another or outside its layer
do
    for _, c in ipairs({{'narrow', F.NARROW, 12}, {'wide', F.WIDE, 15}}) do
        local env, win, app = load({font = 'Tahoma', text_size = c[3]}, F.fake({Tahoma = c[2]}))
        local ops = require('ui/ops')
        env.frame()
        local texts, tips, first, n = 0, 0, nil, 0
        local function look(tag)
            local l = env.N.layers
            -- the overlay's tooltips may leave the window, not the screen: they are held to their own box below
            for id, w in pairs({win.w, win.vp and win.vp.x1 - win.vp.x0 or win.w, 1e6}) do
                if l[id] then
                    texts = texts + #F.boxes(l[id].text, ops)
                    for _, b in ipairs(F.overlaps(l[id].text, w, ops)) do
                        n, first = n + 1, first or ('%s, %d wide, layer %d: %s'):format(tag, win.w, id, b)
                    end
                end
            end
            if win.overlay_b and win.overlay_b:text_out():find('%f[^\n%z]W\t') then
                tips = tips + 1
                for _, p in ipairs(tooltip_fit.problems(win.overlay_b.o, ops, win.screen_w - win.x, win.screen_h - win.y)) do
                    n, first = n + 1, first or ('%s, %d wide: %s'):format(tag, win.w, p)
                end
            end
        end
        local function hover(tag)
            for _, b in ipairs({win.chrome_b, win.content_b}) do
                for i, h in ipairs(b.hits) do
                    if i > 60 then break end
                    local x, y = (h.x0 + h.x1) / 2, (h.y0 + h.y1) / 2
                    if b == win.content_b then x, y = win:to_win(x, y) end
                    env.fire('mouse', 0, win.x + x, win.y + y, 0, false)
                    look(tag .. ', hover')
                end
            end
            env.fire('mouse', 0, 5, 5, 0, false)
        end
        for _, w in ipairs({480, 560, 640, 740, 900, 1100}) do
            win.w = w
            win:invalidate('all') win:flush()
            tour(env, win, app, function(tag) look(tag) if w == 480 or w == 740 then hover(tag) end end)
            for _, cat in ipairs({'mission', 'quest'}) do
                for _, a in ipairs(app.data.get_summary()[cat].areas) do
                    app:area_list(cat, a.area) look('list ' .. a.area)
                    for i, it in ipairs(app.data.get_area_status(cat, a.area).items) do
                        if i % 12 == 1 then app:entry(cat, a.area, it.name, it.id) look('entry ' .. it.name) end
                    end
                end
            end
            for ci, cat in ipairs(app.roe.index().cats) do
                app:roe_cat(ci) look('category ' .. ci)
                for si in ipairs(cat.subs) do app:roe_sub(ci, si) look('sub-category ' .. ci .. ' ' .. si) end
            end
            app:go('settings', {}, 0) look('settings') hover('settings')
            app:home()
        end
        check(('layout, %s letters: %d texts, %d tooltips, none over another or outside'):format(c[1], texts, tips), n == 0 and texts > 20000 and tips > 100, n .. ', ' .. tostring(first))
        never_in_input('layout', env)
    end
    -- the check itself: two texts that overlap, and one outside
    local ops = require('ui/ops')
    check('layout: self-test', #F.overlaps('F\t9\t0\t0\tFFFFFFFF\t2\tOne long text\nF\t9\t20\t4\tFFFFFFFF\t2\tand another', 900, ops) == 1
        and #F.overlaps('T\t80\t0\tFFFFFFFF\tOutside', 90, ops) == 1)
end

---------------------------------------------------------------------------------------------------------------------------
-- the command
do
    local env, win, app = load()
    env.frame()
    env.cmd('font', 'my', 'font')
    check('command: any installed font, by its own name', app.settings.font == 'My Font' and said(env, 'font: My Font 14') == 1, app.settings.font)
    env.cmd('font')
    check('command: alone, it names it', said(env, 'font: My Font 14') == 2)
    env.cmd('font', 'Nowhere', 'Sans')
    check('command: not installed: said, the one in use stays', said(env, "'Nowhere Sans' is not installed") == 1
        and app.settings.font == 'My Font' and kinds(env).F ~= nil)
    app:go('settings', {}, 0)
    click(env, win, 'font') env.frame()
    check('command: from one of those the row goes to the game\'s', row('font').value == 'Game')
    env.cmd('font', 'Tahoma') env.cmd('font', 'GAME')
    check('command: game', app.settings.font == 'game' and not kinds(env).F and next(env.N.fonts) == nil and said(env, "font: the game's") == 1)
    env.cmd('help')
    check('command: in the help', said(env, '//' .. app.short .. ' font [game | <name>]') == 1)
    check('command: no dead text', #env.N.font_dead == 0)
end

---------------------------------------------------------------------------------------------------------------------------
-- what can go wrong: always the game's font, one line, no error, a window that draws
local function falls_back(tag, env, line)
    for _ = 1, 5 do env.frame() end
    local k = kinds(env)
    check(tag .. ': the game\'s font', (k.T or 0) > 0 and not k.F, k.F)
    check(tag .. ': one line', said(env, "the game's font is used") == 1 and said(env, line) == 1, env.chat[#env.chat])
end
do
    local env, win, app = load({font = 'Verdana', text_size = 15})
    falls_back('not installed', env, "font 'Verdana' is not installed; the game's font is used")
    check('not installed: the setting is kept for the PC that has it', app.settings.font == 'Verdana')
    app:go('settings', {}, 0)
    check('not installed: the row says what is drawn', row('font').value == 'Game' and row('text_size').off)
    env.cmd('size', '1.2') env.frame()
    check('not installed: not asked again', said(env, 'installed') == 1)

    falls_back('no font at all', (load({font = 'Tahoma'}, {})), 'not installed')
    env = load({}, {})
    env.app:go('settings', {}, 0)
    click(env, env.win(), 'font') env.frame()
    check('no font at all: the row stays at Game', row('font').value == 'Game' and said(env, 'installed') == 0)

    local function broken(tag, line, patch)
        local e = load({font = 'Tahoma', visible_on_load = true})
        patch(e.N)
        falls_back(tag, e, line)
    end
    broken('font() throws', 'boom', function(N) N.font = function() error('boom', 0) end end)
    broken('font() gives no metrics', 'has no metrics', function(N) N.font = function() return 9 end end)
    broken('font() gives a short table', 'has no metrics', function(N) N.font = function() return 9, {adv = {1, 2}, ascent = 3} end end)

    -- it goes away while in use
    env, win, app = load({font = 'Tahoma'})
    env.frame()
    env.N.font_metrics = function() return nil, 'font_metrics: no such font' end
    env.cmd('size', '1.2') env.frame()
    check('gone: the game\'s font', kinds(env).T and not kinds(env).F and #env.N.font_dead == 0)

    -- an older DLL: no rows, the command says so, a saved font is left alone and nothing is said
    env, win, app = load({font = 'Tahoma', text_size = 15}, false)
    for _ = 1, 3 do env.frame() end
    app:go('settings', {}, 0)
    check('older DLL: no rows', row('font') == nil and row('text_size') == nil and row('wintype') ~= nil)
    check('older DLL: the game\'s font, nothing said', kinds(env).T and not kinds(env).F and #env.chat == 1, env.chat[#env.chat])
    env.cmd('font', 'Tahoma')
    check('older DLL: the command says so', said(env, 'has no system fonts') == 1 and app.settings.font == 'Tahoma')

    -- the hook is not there: the command starts nothing and says why
    env = H.load({settings = {visible_on_load = false}, fake = {metrics = F.GAME, fonts = HAVE, fail = 'not hooked: signature not found'}})
    check('not hooked: no error', pcall(env.cmd, 'font', 'Tahoma') and said(env, 'not hooked') == 1 and env.app.settings.font == 'game')

    -- a Text size out of range or a fraction in the file
    for v, want in pairs({[40] = 15, [3] = 12, [13.4] = 13}) do
        env = load({font = 'Tahoma', text_size = v})
        env.frame()
        check('text size ' .. v .. ': ' .. want, env.N.fonts[next(env.N.fonts)].size == want)
    end
end

---------------------------------------------------------------------------------------------------------------------------
-- another screen, or another character, before the page that was to keep its reading place is drawn again
do
    local function on_page(more)
        local env, win, app = load({font = 'Tahoma'}, nil, more)
        env.frame()
        env.cmd('open', 'mission', 'cop', '530')
        env.frame()
        return env, win, app
    end
    local function draws(tag, env, win, act)
        local ok, why = pcall(function() act() for _ = 1, 3 do env.frame(0.1) end end)
        check('keep place: ' .. tag .. ': no error', ok, why)
        check('keep place: ' .. tag .. ': Home is drawn', win.visible and env.app.view.name == 'home' and env.N.layers[2] ~= nil)
    end
    local env, win, app = on_page()
    check('keep place: the page has blocks', win.blocks and #win.blocks > 0)
    draws('log out and in', env, win, function() env.fire('logout') env.frame() env.fire('login', 'Berrant') end)
    env, win, app = on_page()
    draws('hidden, size, home, show', env, win, function() env.cmd('hide') env.cmd('size', '+') env.cmd('home') env.cmd('show') end)
    env, win, app = on_page()
    win:scroll_to(900) win:flush()
    local a = win:anchor()
    env.cmd('hide') env.cmd('size', '+') env.cmd('show')
    check('keep place: hidden, size, show: the page keeps it', win:anchor().block == a.block, a.block .. ' ' .. win:anchor().block)
    -- a kept place on a screen that has no blocks
    app:home()
    win.keep_place, win.blocks = true, {0, 10}
    win:invalidate('content')
    check('keep place: a screen without blocks', pcall(win.flush, win))
end

-- a DLL that can say whether a font is installed, and that gives the game font's baseline
do
    local game = {}
    for k, v in pairs(F.GAME) do game[k] = v end
    game.base = 12
    local env, win, app = load(nil, nil, {fake = {font_have = true, metrics = game}})
    env.frame()
    app:go('settings', {}, 0)
    local seen = {}
    for i = 1, 3 do
        click(env, win, 'font') env.frame()
        seen[i] = row('font').value
    end
    check('font_have: the same fonts in the same order', table.concat(seen, '|') == 'Tahoma|DejaVu Sans|Game', table.concat(seen, '|'))
    check('font_have: asked for each font offered, once', env.N.font_asks == 6, env.N.font_asks)
    local names = {}
    for _, o in ipairs(env.N.font_opens) do names[#names + 1] = o.name end
    check('font_have: only the fonts drawn in were opened', table.concat(names, '|') == 'Tahoma|DejaVu Sans', table.concat(names, '|'))
    click(env, win, 'font') env.frame()
    local m, f = require('ui/ops').metrics(), require('core/nui').view.f
    local asc = (math.floor(14 * f + 0.5) - 1) / f
    check('base: the baseline the DLL gives is used', m.face ~= nil and near(m.dy, 12 - asc), m.dy)
    check('style: added, as the game\'s text is', (env.N.layers[2].text .. env.N.layers[3].text):find('\nF\t%d+\t[^\t]+\t[^\t]+\t%x+\t2\t') ~= nil)
    never_in_input('font_have', env)
end

os.execute = execute
print(('test_font: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
