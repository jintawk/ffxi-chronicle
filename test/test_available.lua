--[[
    test_available.lua - the area lists' Show: Available, the order and the saved numbers of the Show button, and the fame label at the
    end of a quest's row. On the real chronicle.lua through test/harness.lua (fake Windower, fake DLL).

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_available.lua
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

local ALL, COMPLETED, ACTIVE, UNCOMPLETED, UNCOMPLETABLE, AVAILABLE = 1, 2, 3, 4, 5, 6
local QUESTS = {'sandoria', 'bastok', 'windurst', 'jeuno', 'other', 'outlands', 'toau', 'wotg', 'abyssea', 'adoulin', 'coalition'}

-- A character the test writes: every area has arrived with nothing done, and env.set(cat, area, name, status) says otherwise for one
-- entry (status 'none': the entry has no status at all). env.absent[cat|area]: that area has not arrived.
local function load(opts)
    opts = opts or {}
    opts.settings = opts.settings or {}
    opts.settings.visible_on_load = false
    local env = H.load(opts)
    local app, data = env.app, env.app.data
    if opts.nodata then return env, app, data end
    local list = H.fixture_packets(0)
    for _, p in ipairs(list) do
        for k, v in pairs(p) do
            if type(v) == 'string' then p[k] = ('\0'):rep(#v) elseif k ~= 'Type' and k ~= 'Nation' then p[k] = 0 end
        end
    end
    env.packets(list)
    local real, over = data.get_area_status, {}
    env.absent, env.asked = {}, {}
    function env.set(cat, area, name, status)
        local id = type(name) == 'number' and name or data.find_id(cat, area, name)
        assert(id, 'no entry ' .. tostring(name))
        over[cat .. '|' .. area .. '|' .. id] = status
    end
    function env.clear() over = {} end
    function data.get_area_status(cat, area)
        local k = cat .. '|' .. area
        env.asked[k] = (env.asked[k] or 0) + 1
        local s = real(cat, area)
        local items = {}
        for _, it in ipairs(s.items) do
            local st = over[k .. '|' .. it.id]
            if st then it.status = st end
            if st ~= 'none' then items[#items + 1] = it end
        end
        s.items = items
        if env.absent[k] then s.has_data = false end
        return s
    end
    return env, app, data
end

local function find(items, name)
    for _, it in ipairs(items) do if it.name == name or it.id == name then return it end end
end
local function listed(app, cat, area, name) return find((app:list_items(cat, area)), name) ~= nil end
local function chrome_hit(env, id)
    local win = env.win()
    for _, h in ipairs(win.chrome_b.hits) do
        if h.id == id then return win.x + math.floor((h.x0 + h.x1) / 2), win.y + math.floor((h.y0 + h.y1) / 2) end
    end
end
local function click(env, id)
    local x, y = chrome_hit(env, id)
    env.fire('mouse', 0, x, y, 0, false)
    env.fire('mouse', 1, x, y, 0, false)
    env.fire('mouse', 2, x, y, 0, false)
    env.frame()
end

---------------------------------------------------------------------------------------------------------------------------
-- the fame label's words
do
    load()
    local card = require('core/card')
    for _, c in ipairs({
        {"San d'Oria", '3', "San d'Oria", 'Fame 3'}, {'Norg', '3', 'Outlands', 'Norg 3'}, {'Jeuno', '5', 'Jeuno', 'Fame 5'},
        {"San d'Oria", '4', 'Jeuno', "San d'Oria 4"}, {'Bastok', '2', 'Jeuno', 'Bastok 2'}, {'Windurst', '2', 'Jeuno', 'Windurst 2'},
        {'Jeuno', '2', 'Bastok', 'Jeuno 2'}, {'Kazham', '7', 'Outlands', 'Kazham 7'}, {'Rabao', '6', 'Outlands', 'Rabao 6'},
        {'Selbina', '4', 'Other Areas', 'Selbina 4'}, {'Abyssea - Altepa', '4', 'Abyssea', 'Fame 4'}, {'Other', '5', 'Other Areas', 'Fame 5'},
        {'Outlands', '3', 'Outlands', 'Fame 3'}, {'Wings of the Goddess', '2', 'Crystal War', 'Fame 2'}, {'Adoulin', '4+', 'Adoulin', 'Fame 4'},
        {nil, '5', 'Jeuno', 'Fame 5'}, {'Norg', 3, 'Outlands', 'Norg 3'}, {'Adoulin', 'Probationer', 'Adoulin', 'Probationer'},
        {'Adoulin', 'Legend', 'Adoulin', 'Legend'}, {'Norg', '1', 'Outlands', nil}, {'Outlands', '1?', 'Outlands', nil},
        {'N/A', 'N/A', 'Other Areas', nil}, {'Jeuno', 'Unknown', 'Jeuno', nil}, {'Jeuno', 'None', 'Jeuno', nil}, {'Jeuno', '?', 'Jeuno', nil},
        {'Jeuno', '', 'Jeuno', nil}, {'Jeuno', nil, 'Jeuno', nil}, {nil, nil, 'Jeuno', nil},
    }) do
        local got = card.fame_label({fame = c[1], fame_level = c[2]}, c[3])
        check(('FAME-1: %s, %s in %s'):format(tostring(c[1]), tostring(c[2]), c[3]), got == c[4], got)
    end
    -- a region with no fame of its own: the town the entry starts in, when that town has one
    for _, c in ipairs({
        {'Outlands', '3', 'Norg', 'Outlands', 'Norg 3'}, {'Outlands', '3', 'Sea Serpent Grotto', 'Outlands', 'Fame 3'},
        {'Other', '2', 'Selbina', 'Other Areas', 'Selbina 2'}, {'Other', '2', 'Mhaura', 'Other Areas', 'Fame 2'},
        {'Kazham', '6', 'Norg', 'Outlands', 'Kazham 6'}, {'Outlands', '1', 'Norg', 'Outlands', nil},
        {"San d'Oria", '3', 'Selbina', "San d'Oria", 'Fame 3'}, {nil, '4', 'Rabao', 'Outlands', 'Rabao 4'},
    }) do
        local got = card.fame_label({fame = c[1], fame_level = c[2], start_zone = c[3]}, c[4])
        check(('FAME-1b: %s, %s, starts in %s, in %s'):format(tostring(c[1]), c[2], c[3], c[4]), got == c[5], got)
    end
    check('FAME-1: no entry', card.fame_label(nil, 'Jeuno') == nil)
end

---------------------------------------------------------------------------------------------------------------------------
-- on the lists: which rows have one, and that it agrees with the page
do
    local env, app, data = load({settings = {show_uncompletable = true}})
    local card = require('core/card')
    local by, n, ranks = {}, 0, 0
    for _, area in ipairs(QUESTS) do
        for _, it in ipairs((app:list_items('quest', area))) do
            if it.fame then
                n = n + 1
                by[area] = by[area] or it
                if not it.fame:find('%d') then ranks = ranks + 1 end
                local lvl = tostring(app:guide_entry({cat = 'quest', area = area, name = it.name, id = it.id}).fame_level)
                check('FAME-2: the page has the same level: ' .. it.name, lvl:find(it.fame:match('%d+$') or it.fame, 1, true), it.fame .. ' / ' .. lvl)
                check('FAME-2: only on a quest still to do: ' .. it.name, it.status == 'not_started')
            end
        end
    end
    check('FAME-2: many quests have one, some a rank', n > 100 and ranks > 5, n .. ' ' .. ranks)
    local norg = nil
    for _, it in ipairs((app:list_items('quest', 'outlands'))) do if it.fame and it.fame:match('^Norg %d$') then norg = it end end
    check('FAME-3: a Norg quest names Norg on the Outlands list', norg ~= nil)
    local it = by.sandoria
    check("FAME-3: San d'Oria's own fame is not named on its list", it.fame:match('^Fame %d$'), it.fame)
    for _, c in ipairs({{'active', true}, {'not_started', true}, {'completed', false}, {'repeat', false}, {'uncompletable', false}}) do
        env.set('quest', 'sandoria', it.id, c[1])
        check('FAME-4: ' .. c[1], (find((app:list_items('quest', 'sandoria')), it.id).fame ~= nil) == c[2])
    end
    -- a mission has none, even with a fame of its own in the data
    local real = data.get_quest_data
    local m = data.get_mission_data('rov', 'Resonance')
    m.fame, m.fame_level = 'Norg', '5'
    check('FAME-5: missions have none', find((app:list_items('mission', 'rov')), 'Resonance').fame == nil)
    -- a correction from the page is what the row says
    data.get_quest_data = function() return {fame = 'Selbina', fame_level = '6'} end
    env.clear()
    check("FAME-6: the level is the page's data", find((app:list_items('quest', 'sandoria')), it.id).fame == 'Selbina 6')
    data.get_quest_data = real
    check('FAME-6: and no more', card.fame_label(real('sandoria', it.name), "San d'Oria") == it.fame)
end

---------------------------------------------------------------------------------------------------------------------------
-- drawn: at the right of the first line, clear of a long name, of the "Next:" line and its count, dim whatever the status
do
    local env, app = load()
    local kit, ops = require('ui/kit'), require('ui/ops')
    local Area = require('ui/screens/area')
    local long = ('A Very Long Name For A Quest '):rep(6)
    -- what a builder was sent, as {x, y, right edge, colour, text}
    local function recorder()
        local b = ops.new()
        local texts, real = {}, b.text
        b.text = function(self, x, y, col, s, ...)
            texts[#texts + 1] = {x = x, y = y, r = x + ops.text_w(s), col = col, s = s}
            return real(self, x, y, col, s, ...)
        end
        return b, texts
    end
    app:area_list('quest', 'sandoria')
    local real, summary = app.list_items, app.step_summary
    for _, w in ipairs({440, 480, 620, 1060}) do
        for _, st in ipairs({'not_started', 'active'}) do
            app.list_items = function()
                local it = {id = 1, name = long, status = st, sub = ('SOMEONE - SOMEWHERE '):rep(9), fame = 'Probationer'}
                return {it}, {items = {it}, has_data = true}
            end
            app.step_summary = function() return {text = ('do this '):rep(40), done = 12, total = 34} end
            local b, texts = recorder()
            Area.content(b, {app = app, vw = w})
            local label
            for _, t in ipairs(texts) do if t.s == 'Probationer' then label = t end end
            local name = ('FAME-7: %s at %d: '):format(st, w)
            check(name .. 'drawn, dim, inside the row', label and label.col == kit.C.dim and label.r <= w - 8 + 0.5, label and label.r)
            local rows = {}
            for _, t in ipairs(texts) do
                rows[t.y] = (rows[t.y] or 0) + 1
                check(name .. 'inside: ' .. t.s:sub(1, 12), t.r <= w, t.r)
                if label and t ~= label then
                    check(name .. 'clear of "' .. t.s:sub(1, 12) .. '"', t.r + 8 <= label.x or math.abs(t.y - label.y) >= 17, t.r .. ' ' .. label.x)
                end
            end
            local lines = 0
            for _ in pairs(rows) do lines = lines + 1 end
            check(name .. (st == 'active' and 'three lines' or 'two lines'), lines == (st == 'active' and 3 or 2), lines)
        end
    end
    app.list_items, app.step_summary = real, summary
    env.cmd('show')
    app:area_list('quest', 'sandoria')
    env.frame()
    check('FAME-8: on the real list', env.N.layers[2].text:find('\tFame %d') ~= nil)
end

---------------------------------------------------------------------------------------------------------------------------
-- Available, quests
do
    local env, app, data = load({settings = {filter_mode = AVAILABLE}})
    local function avail(area, name) return listed(app, 'quest', area, name) end
    -- one before it, in its own area
    check('AV-1: the quest before is not done', not avail('jeuno', 'Save My Sister'))
    for _, c in ipairs({{'active', false}, {'uncompletable', false}, {'completed', true}, {'repeat', true}, {'none', true}}) do
        env.set('quest', 'jeuno', 'Crest of Davoi', c[1])
        check('AV-1: the quest before is ' .. c[1], avail('jeuno', 'Save My Sister') == c[2])
    end
    -- its own status
    for _, c in ipairs({{'not_started', true}, {'active', false}, {'completed', false}, {'repeat', false}, {'uncompletable', false}}) do
        env.set('quest', 'jeuno', 'Save My Sister', c[1])
        for _, uc in ipairs({false, true}) do
            app.settings.show_uncompletable = uc
            check('AV-2: itself ' .. c[1] .. ', uncompletable ' .. (uc and 'shown' or 'hidden'), avail('jeuno', 'Save My Sister') == c[2])
        end
    end
    app.settings.show_uncompletable = false
    env.clear()
    -- several before it, all wanted
    local two = {{'sandoria', "A Knight's Test"}, {'sandoria', 'Father and Son'}}
    for i, q in ipairs(two) do
        check('AV-3: ' .. (i - 1) .. ' of 2 done', not avail('sandoria', 'Sharpening the Sword'))
        env.set('quest', q[1], q[2], 'completed')
    end
    check('AV-3: 2 of 2 done', avail('sandoria', 'Sharpening the Sword'))
    -- a name with no entry in Chronicle
    check('AV-4: the quest before is one Chronicle does not have', avail('windurst', 'To Bee or Not to Bee?'))
    check('AV-4: one it does not have and one not done', not avail('jeuno', 'Shadows of the Departed'))
    env.set('quest', 'jeuno', 'Storms of Fate', 'completed')
    check('AV-4: one it does not have and one done', avail('jeuno', 'Shadows of the Departed'))
    -- in another area: six trials, spread over the lists
    local trials, areas = {'Earth', 'Fire', 'Ice', 'Lightning', 'Water', 'Wind'}, {}
    for i, t in ipairs(trials) do
        check('AV-5: ' .. (i - 1) .. ' trials done', not avail('windurst', 'The Moonlit Path'))
        local c, a = app:chain_target('quest', 'windurst', 'Trial by ' .. t)
        areas[a] = true
        env.set(c, a, 'Trial by ' .. t, 'completed')
    end
    areas.windurst = nil
    check('AV-5: some are in other areas', next(areas) ~= nil)
    check('AV-5: all six done', avail('windurst', 'The Moonlit Path'))
    env.clear()
    for a in pairs(areas) do env.absent['quest|' .. a] = true end
    env.absent['quest|windurst'] = true
    check('AV-5: areas that have not arrived hold nothing back', avail('windurst', 'The Moonlit Path'))
    env.absent = {}
    -- a mission before a quest
    check('AV-6: the mission before is not done', not avail('jeuno', 'Now Recording...'))
    env.set('mission', 'adoulin', 'The Geomagnetron', 'completed')
    check('AV-6: done', avail('jeuno', 'Now Recording...'))
    -- a choice of quests before it: any one will do
    for _, c in ipairs({{'wotg', 'Gifts of the Griffon', 'wotg', 'Snake on the Plains'}, {'wotg', 'Better Part of Valor', 'wotg', 'Steamed Rams'},
                        {'wotg', 'The Tigress Stirs', 'wotg', 'The Fighting Fourth'}, {'jeuno', 'New Worlds Await', 'jeuno', 'Shattering Stars'}}) do
        env.clear()
        check('AV-7: ' .. c[2] .. ': none done', not avail(c[1], c[2]))
        env.set('quest', c[3], c[4], 'completed')
        check('AV-7: ' .. c[2] .. ': one done is enough', avail(c[1], c[2]))
    end
    -- fame is not looked at
    local fame
    for _, it in ipairs((app:list_items('quest', 'sandoria'))) do if it.fame then fame = it end end
    check('AV-8: a quest that needs fame is listed, with its label', fame ~= nil)
end

-- App.ANY_PREVIOUS is what the pages say: every quest whose Previous Quest row offers a choice, and no other
do
    local _, app = load()
    local any, index = require('core/app').ANY_PREVIOUS, dofile('pages/index.lua')
    local seen = 0
    for _, area in ipairs(QUESTS) do
        for _, it in ipairs(app.data.get_area_status('quest', area).items) do
            local e = app:entry_data('quest', area, it.name, it.id)
            if e and e.previous and #e.previous > 1 then
                local file = index['quest|' .. area .. '|' .. it.id]
                local row = file and dofile(file).meta['Previous Quest'] or ''
                row = (row:gsub('%b{}', ' ')):lower()
                local choice = row:find('any ') ~= nil or row:find('one of') ~= nil or (' ' .. row .. ' '):find('%Wor%W') ~= nil
                local have = any['quest|' .. area] ~= nil and any['quest|' .. area][it.id] == true
                if have then seen = seen + 1 end
                check('AV-9: a choice or not, as the page: ' .. it.name, choice == have, row)
            end
        end
    end
    check('AV-9: all four seen', seen == 4, seen)
end

---------------------------------------------------------------------------------------------------------------------------
-- Available, missions
do
    local env, app, data = load({settings = {filter_mode = AVAILABLE}})
    local all = data.get_area_status('mission', 'rov').items
    local a, b, c = all[1], all[2], all[3]
    for _, it in ipairs(all) do env.set('mission', 'rov', it.id, 'not_started') end
    local function ids() local o = {} for _, it in ipairs((app:list_items('mission', 'rov'))) do o[#o + 1] = it.id end return table.concat(o, ' ') end
    check('AV-10: nothing done: the first', ids() == tostring(a.id), ids())
    env.set('mission', 'rov', a.id, 'active')
    check('AV-10: the current one, not the one after it', ids() == tostring(a.id), ids())
    env.set('mission', 'rov', a.id, 'completed')
    env.set('mission', 'rov', b.id, 'active')
    check('AV-10: one done: the second, now current', ids() == tostring(b.id), ids())
    env.set('mission', 'rov', b.id, 'completed')
    check('AV-10: two done, none current: the third', ids() == tostring(c.id), ids())
    for _, it in ipairs(all) do env.set('mission', 'rov', it.id, 'completed') end
    check('AV-10: all done: none', ids() == '', ids())
    -- a current mission is available whatever comes before it
    env.set('mission', 'rov', a.id, 'not_started')
    env.set('mission', 'rov', c.id, 'active')
    check('AV-11: current, with an earlier one not done', ids() == a.id .. ' ' .. c.id, ids())
    -- two missions of one name: the one after the second waits for the second
    env.clear()
    env.set('mission', 'rov', 'Pretender to the Throne', 'not_started')
    env.set('mission', 'rov', 130, 'completed')
    env.set('mission', 'rov', 232, 'not_started')
    check('AV-12: the first of the name is not the one before', not listed(app, 'mission', 'rov', 'Pretender to the Throne'))
    env.set('mission', 'rov', 232, 'completed')
    check('AV-12: the second is', listed(app, 'mission', 'rov', 'Pretender to the Throne'))
    -- a mission without data of its own takes the chain its page takes: the game's order
    local real = data.get_mission_data
    data.get_mission_data = function() return nil end
    app.prev_cache = {}
    env.clear()
    for _, it in ipairs(all) do env.set('mission', 'rov', it.id, 'not_started') end
    check("AV-13: no data: the game's order", ids() == tostring(a.id), ids())
    data.get_mission_data = real
end

---------------------------------------------------------------------------------------------------------------------------
-- Available, the nations' missions: only the player's own nation's
do
    local env, app, data = load({settings = {filter_mode = AVAILABLE}})
    local NATIONS = {[0] = 'sandoria', [1] = 'bastok', [2] = 'windurst'}
    local function count(area) return #app:list_items('mission', area) end
    for n = 0, 2 do
        env.packets({{Type = 0xFFFF, Nation = n, ['Current Nation Mission'] = 0}})
        for i = 0, 2 do
            check(('AV-14: of %s, the list of %s'):format(NATIONS[n], NATIONS[i]), (count(NATIONS[i]) > 0) == (i == n), count(NATIONS[i]))
        end
        check('AV-14: other lists as before', count('rov') > 0 and count('campaign') > 0 and #app:list_items('quest', 'windurst') > 0)
    end
    app.settings.filter_mode = ALL
    check('AV-14: All still has them', count('sandoria') > 0)
    app.settings.filter_mode = AVAILABLE
    env.packets({{Type = 0xFFFF}})
    for i = 0, 2 do check('AV-15: nation not known: ' .. NATIONS[i], count(NATIONS[i]) > 0) end
end

---------------------------------------------------------------------------------------------------------------------------
-- the saved numbers and the button
do
    local env, app = load({settings = {show_uncompletable = true}})
    env.set('quest', 'jeuno', 'Crest of Davoi', 'completed')
    env.set('quest', 'jeuno', 'Save My Sister', 'active')
    env.set('quest', 'jeuno', 'Storms of Fate', 'repeat')
    env.set('quest', 'jeuno', 'Rubbish Day', 'uncompletable')
    env.cmd('show')
    app:area_list('quest', 'jeuno')
    env.frame()
    local label = {'All', 'Completed', 'Active', 'Uncompleted', 'Uncompletable', 'Available'}
    local want = {
        [ALL] = {completed = true, ['repeat'] = true, active = true, not_started = true, uncompletable = true},
        [COMPLETED] = {completed = true, ['repeat'] = true}, [ACTIVE] = {active = true},
        [UNCOMPLETED] = {active = true, not_started = true}, [UNCOMPLETABLE] = {uncompletable = true}, [AVAILABLE] = {not_started = true},
    }
    local function statuses()
        local o = {}
        for _, it in ipairs((app:list_items('quest', 'jeuno'))) do o[it.status] = true end
        return o
    end
    local function same(x, y)
        for k in pairs(x) do if not y[k] then return false end end
        for k in pairs(y) do if not x[k] then return false end end
        return true
    end
    local function shown(f)
        env.win():invalidate('all')
        env.win():flush()
        return env.N.layers[1].text:match('Show: (%a+)') == label[f]
    end
    for f = 1, 6 do
        app.settings.filter_mode = f
        check('SHOW-1: saved ' .. f .. ' is ' .. label[f], same(statuses(), want[f]) and shown(f), env.N.layers[1].text:match('Show: [^\n]*'))
    end
    app.settings.show_uncompletable = false
    want[ALL].uncompletable = nil
    for f = 1, 6 do
        app.settings.filter_mode = f
        local is = f == UNCOMPLETABLE and ALL or f
        check('SHOW-2: uncompletable hidden: saved ' .. f .. ' is ' .. label[is], same(statuses(), want[is]) and shown(is))
    end
    for _, f in ipairs({0, 7, 99}) do
        app.settings.filter_mode = f
        check('SHOW-3: saved ' .. f .. ' is All', app:filter() == ALL and shown(ALL))
    end
    local function walk(from, n)
        app.settings.filter_mode = from
        env.win():invalidate('all')
        env.win():flush()
        local o = {}
        for i = 1, n do
            local saves = env.saves
            click(env, 'filter')
            o[i] = app.settings.filter_mode
            if env.saves ~= saves + 1 then o[i] = 'not saved' end
        end
        return table.concat(o, ' ')
    end
    check('SHOW-4: the order, uncompletable hidden', walk(ALL, 5) == '6 2 3 4 1', walk(ALL, 5))
    check('SHOW-4: from a saved Uncompletable, shown as All', walk(UNCOMPLETABLE, 1) == '6')
    app.settings.show_uncompletable = true
    check('SHOW-4: the order, uncompletable shown', walk(ALL, 6) == '6 2 3 4 5 1', walk(ALL, 6))
end

---------------------------------------------------------------------------------------------------------------------------
-- search and sort on top of it; nothing to show; the cost
do
    local env, app, data = load({settings = {filter_mode = AVAILABLE}})
    local items = app:list_items('quest', 'jeuno')
    app.search = 'the'
    local some = app:list_items('quest', 'jeuno')
    local ok = #some > 0 and #some < #items
    for _, it in ipairs(some) do ok = ok and it.name:lower():find('the', 1, true) ~= nil and find(items, it.id) ~= nil end
    check('LIST-1: search narrows it', ok, #some .. ' of ' .. #items)
    app.search = ''
    app.settings.sort_mode = 2
    local sorted = app:list_items('quest', 'jeuno')
    ok = #sorted == #items
    for i = 2, #sorted do ok = ok and sorted[i - 1].name:lower() <= sorted[i].name:lower() end
    check('LIST-1: sort orders it', ok)

    env.cmd('show')
    for _, it in ipairs(data.get_area_status('mission', 'rov').items) do env.set('mission', 'rov', it.id, 'completed') end
    for _, f in ipairs({ACTIVE, AVAILABLE}) do
        app.settings.filter_mode = f
        app:area_list('mission', 'rov')
        env.frame()
        check('LIST-2: nothing to show, filter ' .. f, env.N.layers[2].text:find('No matching missions', 1, true) ~= nil)
    end

    app.settings.filter_mode, app.settings.sort_mode = AVAILABLE, 1
    local lf, reads = loadfile, 0
    for _, a in ipairs({'jeuno', 'windurst', 'wotg', 'other'}) do
        app:list_items('quest', a)
        env.asked, reads = {}, 0
        loadfile = function(...) reads = reads + 1 return lf(...) end
        app:list_items('quest', a)
        loadfile = lf
        local most = 0
        for _, n in pairs(env.asked) do most = math.max(most, n) end
        check('LIST-3: ' .. a .. ': each area read once, no file', most == 1 and reads == 0, most .. ' ' .. reads)
    end
end

---------------------------------------------------------------------------------------------------------------------------
-- before the quest log has arrived
do
    local env, app = load({nodata = true, settings = {filter_mode = AVAILABLE}})
    env.cmd('show')
    app:area_list('quest', 'jeuno')
    env.frame()
    check('EARLY-1: waiting, as with any filter', env.N.layers[2].text:find('Waiting for data...', 1, true) ~= nil)
    local n = #app:list_items('quest', 'jeuno')
    app.settings.filter_mode = UNCOMPLETED
    check('EARLY-1: nothing is known to hold a quest back', n > 0 and n == #app:list_items('quest', 'jeuno'))
end

restore()
os.execute = execute
print(('test_available: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
