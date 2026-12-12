-- test_step_snapshot.lua: entries finished in part before step progress was installed, judged from the login snapshot alone.
--
--   cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_step_snapshot.lua
--
-- Real core/data and core/progress with the real mappings, no live history. The case that shipped wrong (2026-11-28): a character
-- on CoP 8-4 Dawn after the Promathia fight read 0 of 9 with no Next line. The retail CoP line moves inside a mission (it read
-- 844 there, not 840) and `known` wanted exactly 840; the Tear of Altana (key item 716) only counted as a live gain. Now the
-- line value is a range and the key item held at login proves the fight, so the strip reads 3 of 9 with the Ru'Lude Palace next.
-- Then every CoP mapping: a line value anywhere in its range makes its steps known, one before it does not, and one after it does
-- too (a value above `max` matches as inferred, behind the mission). At exactly its base id the list reads as it did before the
-- ranges (captured from the release), and at every other value of its range it reads the same. Three Paths: the card and the path
-- pages agree at every line value from 530 to 578. Last, every key item twin: the entry current, the key item held, nothing live
-- -> its step is done, and without the key item it is not; on a quest's completing step the log saying current wins instead
-- (issue 14), and the log saying completed shows it done.

local pass, fail = 0, 0
local function check(cond, what)
    if cond then pass = pass + 1 else fail = fail + 1; print('FAIL ' .. what) end
end

bit = bit or {band = function(a, b)
    local r, p = 0, 1
    while a > 0 and b > 0 do
        if a % 2 == 1 and b % 2 == 1 then r = r + p end
        a, b, p = math.floor(a / 2), math.floor(b / 2), p * 2
    end
    return r
end, lshift = function(a, n) return a * 2 ^ n end}

local tmp = (os.getenv('TEMP') or '.') .. '/cr_step_snapshot_test/'
os.execute('mkdir "' .. tmp:gsub('/', '\\') .. 'data\\progress" 2>nul')
windower = {
    addon_path = './',
    chronicle_data_dir = tmp,         -- the player's files go to the temp folder, never data/
    create_dir = function() end,
    add_to_chat = function() end,
    ffxi = {get_items = function() return {} end, get_key_items = function() return {} end},
}
package.path = './?.lua;' .. package.path

local data = require('core/data')
local E = require('core/progress_engine')

local function line_packet(cop, word)
    data.parse_packet({Type = 0xFFFF, Nation = 2, ['Current Nation Mission'] = 9999, ['Current ROZ Mission'] = 9999,
        ['Current COP Mission'] = cop, ['Current ACP Mission'] = 9999, ['Current MKD Mission'] = 9999,
        ['Current ASA Mission'] = 9999, ['Current SOA Mission'] = 9999, ['Current ROV Mission'] = 9999,
        _unknown1 = word})                -- the CoP progress word (nil: none)
end

-- 0x055 as XiPackets lays it out: GetItemFlag at 0x04 (64 bytes), LookItemFlag (64 bytes), TableIndex at 0x84
local function p055(table_i, kis)
    local flags = {}
    for i = 1, 64 do flags[i] = 0 end
    for _, id in ipairs(kis) do
        local i = id % 512
        local b = math.floor(i / 8) + 1
        flags[b] = flags[b] + 2 ^ (i % 8)
    end
    local s = {}
    for i = 1, 64 do s[i] = string.char(flags[i]) end
    return '\85\68\0\0' .. table.concat(s) .. string.rep('\0', 64) .. string.char(table_i % 256, math.floor(table_i / 256)) .. '\0\0'
end

local function login(name, cop, kis, word)
    package.loaded['core/progress'] = nil
    os.remove(tmp .. 'data/progress/' .. name .. '.tsv')
    line_packet(cop, word)
    local P = require('core/progress')
    P.debug = false
    P.init(data, function() end, name)
    P.on_log()
    for t = 0, 7 do
        local here = {}
        for _, id in ipairs(kis or {}) do if math.floor(id / 512) == t then here[#here + 1] = id end end
        P.on_0x055(p055(t, here))
    end
    return P
end

local function shown(P, key)
    local st = P.for_page(key)
    local out = {}
    for i, s in ipairs(st.steps) do out[i] = s.n .. '=' .. s.shown end
    return table.concat(out, ',')
end

local function sum_str(s)
    return s and (table.concat(s.states, ',') .. ' ' .. s.done .. '/' .. s.total .. (s.text and ' next' or '')) or 'nil'
end

---------------------------------------------------------------------------
-- Dawn after the fight: line 844, the Tear of Altana held, nothing seen live
---------------------------------------------------------------------------

local P = login('Snapper', 844, {716})
local s = P.summary('mission|cop|840')
check(s and s.done == 3 and s.total == 9, 'dawn at 844 with the Tear of Altana: 3 of 9, got '
    .. tostring(s and s.done) .. ' of ' .. tostring(s and s.total))
check(s and s.text and s.text:find("Ru'Lude Gardens", 1, true) ~= nil, 'dawn: the Next line is the Ru\'Lude Palace step, got '
    .. tostring(s and s.text))
local page = shown(P, 'mission|cop|840')
check(page:find('^1=done,3=done,9=done,13=next,') ~= nil, 'dawn: bullets 1, 3, 9 done and 13 next, got ' .. page)
local why = (P.for_page('mission|cop|840').steps[3] or {}).why or {}
check(tostring(why[1]):find('Tear of Altana held', 1, true) ~= nil,
    'dawn: bullet 9 is proved by the held key item')

-- the same line without the key item: nothing proves a step, so none is done (and none is next: the engine names a step next
-- only after one before it is proven)
P = login('Snapper', 844, {})
s = P.summary('mission|cop|840')
check(s and s.done == 0, 'dawn at 844 without the key item: 0 done, got ' .. tostring(s and s.done))

-- the line past Dawn (850): the card shows it completed and the whole strip is done
P = login('Snapper', 850, {716})
s = P.summary('mission|cop|840')
check(s and s.done == s.total, 'dawn at 850: every step done, got ' .. tostring(s and s.done) .. ' of ' .. tostring(s and s.total))

---------------------------------------------------------------------------
-- every CoP mapping's `known` range: the client's table bounds it
---------------------------------------------------------------------------

local ids = {}
for id in pairs(require('maps/missions/cop')) do ids[#ids + 1] = id end
table.sort(ids)
local function next_id(v)
    for _, i in ipairs(ids) do if i > v then return i end end
end

local n = 0
for _, key in ipairs(P.keys()) do
    local id = key:match('^mission|cop|(%d+)$')
    if id then
        n = n + 1
        local m = assert(loadfile('progress/missions/cop/' .. id .. '.lua'))()
        local k = m.known and m.known[1]
        check(k and k.t == 'mission' and k.line == 'cop' and k.eq == nil and k.min and k.max, key .. ': known is a cop range')
        if k and k.min and k.max then
            check(k.max == next_id(k.min) - 1, ('%s: known ends just before the next id in the client table (%s), got %s')
                :format(key, tostring(next_id(k.min)), tostring(k.max)))
            for v = k.min, k.max do
                local r = E.evaluate(m, {{t = 'mission', line = 'cop', current = v, snap = true}})
                if not r.known then check(false, key .. ': line ' .. v .. ' leaves the steps unknown') end
            end
            pass = pass + 1
            local below = E.evaluate(m, {{t = 'mission', line = 'cop', current = k.min - 1, snap = true}})
            check(not below.known, key .. ': a line value before the mission does not make its steps known')
            local above = E.evaluate(m, {{t = 'mission', line = 'cop', current = k.max + 1, snap = true}})
            check(above.known, key .. ': a line value after the range matches as inferred, so the steps are known')
        end
    end
end
check(n == 34, 'every CoP mapping is swept, got ' .. n)

---------------------------------------------------------------------------
-- at exactly each base id the list reads as before the ranges; at every other value of the range it reads the same
---------------------------------------------------------------------------

-- {base line value, states, done, total, has a Next line}: P.summary at the base id with no word and no key items, captured from
-- release 546c51c (every `known` and "current" matcher still `eq`)
local BEFORE = {
    [110] = {110, 'done,next,todo', 1, 3, true},
    [118] = {118, 'done,next,todo', 1, 3, true},
    [138] = {138, 'todo,todo', 0, 2, false},
    [218] = {218, 'todo,todo', 0, 2, false},
    [228] = {228, 'todo,todo,todo', 0, 3, false},
    [238] = {238, 'todo,todo,todo', 0, 3, false},
    [248] = {248, 'todo,todo,todo', 0, 3, false},
    [258] = {258, 'todo,todo,todo', 0, 3, false},
    [318] = {318, 'todo,todo', 0, 2, false},
    [325] = {325, 'next,todo,todo,todo,todo,next,todo,todo,todo,todo,todo,todo,todo,todo,todo,todo,todo,todo', 0, 18, true},
    [350] = {350, 'todo,todo', 0, 2, false},
    [358] = {358, 'todo,todo,todo,todo,todo', 0, 5, false},
    [368] = {368, 'todo,todo,todo', 0, 3, false},
    [428] = {428, 'todo,todo,todo,todo', 0, 4, false},
    [438] = {438, 'todo,todo', 0, 2, false},
    [448] = {448, 'todo,todo,todo,todo,todo,todo,todo,todo,todo', 0, 9, false},
    [518] = {518, 'todo,todo,todo', 0, 3, false},
    [530] = {530, 'next,todo,todo,todo,todo,todo,todo,todo,todo', 0, 9, true},
    [540] = {530, 'next,todo,todo,todo,todo,todo,todo,todo,todo', 0, 9, true},
    [550] = {530, 'next,todo,todo,todo,todo,todo,todo,todo,todo,todo', 0, 10, true},
    [560] = {530, 'next,todo,todo,todo,todo,todo,todo,todo', 0, 8, true},
    [578] = {578, 'todo,todo,todo', 0, 3, false},
    [618] = {618, 'todo,todo,todo', 0, 3, false},
    [628] = {628, 'todo,todo,todo', 0, 3, false},
    [638] = {638, 'todo,todo,todo,todo', 0, 4, false},
    [648] = {648, 'todo,todo', 0, 2, false},
    [718] = {718, 'todo,todo,todo,todo', 0, 4, false},
    [728] = {728, 'todo,todo', 0, 2, false},
    [738] = {738, 'next,next,next,todo,todo', 0, 5, true},
    [748] = {748, 'todo,todo', 0, 2, false},
    [800] = {800, 'todo,todo,todo,todo,todo', 0, 5, false},
    [818] = {818, 'done,next', 1, 2, true},
    [828] = {828, 'todo,todo,todo,todo,todo', 0, 5, false},
    [840] = {840, 'todo,todo,todo,todo,todo,todo,todo,todo,todo', 0, 9, false},
}

local base_of, range_of, at_base = {}, {}, {}
local nb = 0
for id, b in pairs(BEFORE) do
    nb = nb + 1
    local m = assert(loadfile('progress/missions/cop/' .. id .. '.lua'))()
    base_of[id], range_of[id] = b[1], {m.known[1].min, m.known[1].max}
    P = login('Snapper', b[1])
    at_base[id] = sum_str(P.summary('mission|cop|' .. id))
    check(at_base[id] == b[2] .. ' ' .. b[3] .. '/' .. b[4] .. (b[5] and ' next' or ''),
        ('cop %d at %d: unchanged from the release, got %s'):format(id, b[1], at_base[id]))
end
check(nb == 34, 'every CoP mapping has a release reading, got ' .. nb)
local by_value = {}                  -- one login per line value, for every mapping whose range holds it
for id, r in pairs(range_of) do
    for v = r[1], r[2] do
        if v ~= base_of[id] then by_value[v] = by_value[v] or {} table.insert(by_value[v], id) end
    end
end
local moved = 0
for v, list in pairs(by_value) do
    P = login('Snapper', v)
    for _, id in ipairs(list) do
        moved = moved + 1
        local got = sum_str(P.summary('mission|cop|' .. id))
        if got ~= at_base[id] then check(false, ('cop %d at %d reads %s, not as at %d (%s)'):format(id, v, got, base_of[id], at_base[id])) end
    end
end
pass = pass + 1
check(moved > 600, 'the moved values are swept, got ' .. moved)

-- a group start at a moved value: Three Paths at 534 opens its paths as at 530, the first path with its Next line
P = login('Snapper', 534)
s = P.summary('mission|cop|530')
check(s and s.text ~= nil and s.label ~= nil and s.states[1] == 'next', 'cop 530 at 534: a path open with its Next line, got ' .. sum_str(s))

---------------------------------------------------------------------------
-- Three Paths: the card and the three path pages agree at every line value from 530 to 578
---------------------------------------------------------------------------

local function card(id)
    for _, it in ipairs(data.get_area_status('mission', 'cop').items or {}) do if it.id == id then return it.status end end
end

-- at 534 (inside Three Paths) the card reads the paths from the word, as at 530
local WORD_DONE = 0x3FBEEEEE          -- the recorded word of a finished storyline
P = login('Snapper', 534, nil, 0)
for _, id in ipairs({530, 540, 550, 560}) do
    s = P.summary('mission|cop|' .. id)
    check(card(id) == 'active' and s and s.text ~= nil, ('cop %d at 534, word 0: card active and a Next line, got %s / %s')
        :format(id, tostring(card(id)), sum_str(s)))
end
P = login('Snapper', 534, nil, WORD_DONE)
for _, id in ipairs({540, 550, 560}) do
    s = P.summary('mission|cop|' .. id)
    check(card(id) == 'completed' and s and s.done == s.total,
        ('cop %d at 534, every path finished: card completed and the strip full, got %s / %s'):format(id, tostring(card(id)), sum_str(s)))
end

-- the strip never contradicts the card: no step next under "not started", none left to do under "completed". The word is absent or
-- 0 at every value; a path word (3, 5, 7) and the finished word are tried where the card reads the word (530 to 539) and at 578.
-- At 540 to 577 the card reads a path by its own id range and ignores the word, while the path steps' word matchers do not: with a
-- path word there the release already drew Next lines under not-started cards, and that is kept as it was.
local agree = 0
local PATH_WORD = 3 * 256 + 5 * 4096 + 7 * 65536
for v = 530, 578 do
    local wordset = {false, 0}
    if v <= 539 or v == 578 then wordset = {false, 0, PATH_WORD, WORD_DONE} end
    for _, w in ipairs(wordset) do
        P = login('Snapper', v, nil, w or nil)
        for _, id in ipairs({530, 540, 550, 560}) do
            local c, sm = card(id), P.summary('mission|cop|' .. id)
            local has_next = false
            for _, st in ipairs(sm and sm.states or {}) do if st == 'next' then has_next = true end end
            agree = agree + 1
            if c == 'not_started' and has_next then
                check(false, ('cop %d at %d word %s: Next under a card saying not started (%s)'):format(id, v, tostring(w), sum_str(sm)))
            elseif c == 'completed' and sm and sm.done ~= sm.total then
                check(false, ('cop %d at %d word %s: steps to do under a completed card (%s)'):format(id, v, tostring(w), sum_str(sm)))
            end
        end
    end
end
pass = pass + 1
check(agree == 4 * (49 * 2 + 11 * 2), 'every value and page is swept, got ' .. agree)

---------------------------------------------------------------------------
-- every key item twin: the entry current, the key item held, nothing live -> that step done (and not done without the key item)
---------------------------------------------------------------------------

local TWINS = {
    {'mission|cop|840', 's9', 716},
    {'mission|adoulin|346', 's3', 2627}, {'mission|adoulin|346', 's3', 2165}, {'mission|adoulin|244', 's1', 2509},
    {'mission|cop|358', 's3', 604}, {'mission|cop|428', 's15', 582}, {'mission|cop|530', 't7', 612}, {'mission|cop|530', 't11', 613},
    {'mission|cop|550', 's7', 612}, {'mission|cop|550', 's11', 613}, {'mission|cop|738', 's3', 669}, {'mission|cop|738', 's9', 701},
    {'mission|windurst|10', 's1', 36}, {'mission|windurst|19', 's5', 252}, {'mission|zilart|23', 's6', 452},
    {'mission|zilart|8', 's15', 246},
    {'quest|adoulin|126', 's2', 2504}, {'quest|adoulin|54', 's4', 2462}, {'quest|bastok|84', 's3', 754},
    {'quest|sandoria|113', 's3', 753}, {'quest|jeuno|0', 's2', 21}, {'quest|jeuno|136', 's18', 2052},
    {'quest|jeuno|167', 's2', 2059}, {'quest|jeuno|179', 's9', 3055}, {'quest|jeuno|179', 's9', 3073}, {'quest|jeuno|31', 's3', 46},
    {'quest|jeuno|32', 's3', 47}, {'quest|jeuno|4', 's5', 138}, {'quest|other|29', 's2', 509}, {'quest|other|29', 's3', 510},
    {'quest|outlands|165', 's3', 2051}, {'quest|sandoria|119', 's2', 2501}, {'quest|windurst|31', 's4', 1748},
    {'quest|windurst|7', 's5', 116}, {'quest|jeuno|18', 's4', 58}, {'quest|jeuno|22', 's2', 50}, {'quest|jeuno|23', 's2', 113},
    {'quest|jeuno|26', 's2', 19},
}
check(#TWINS == 38, 'the twin list holds Dawn and the 37 others, got ' .. #TWINS)
local completing = 0                -- twins on a quest's completing step
for _, t in ipairs(TWINS) do
    local key, sid, ki = t[1], t[2], t[3]
    local cat, area, id = key:match('^(%a+)|([%w_]+)|(%d+)$')
    local m = assert(loadfile(('progress/%ss/%s/%s.lua'):format(cat, area, id)))()
    local current                     -- the entry current: the quest log's current bit, or the mission line at its base value
    if cat == 'quest' then current = {t = 'quest', current = true, completed = false, snap = true}
    elseif m.known and m.known[1] and m.known[1].t == 'mission' then
        local k = m.known[1]
        current = {t = 'mission', line = k.line, current = k.eq or k.min, snap = true}
    end
    local idx
    for i, st in ipairs(m.steps) do if st.id == sid then idx = i end end
    local function evaluate(held)
        local obs = {}
        if current then obs[#obs + 1] = current end
        if held then obs[#obs + 1] = {t = 'ki_have', id = ki, have = true, snap = true} end
        local r = E.evaluate(m, obs)
        return r.steps[sid] and r.steps[sid].state, P._fold(m, r)[idx]
    end
    local state, sh = evaluate(true)
    if cat == 'quest' and sid == m.completes and not m.repeatable then
        -- the quest's completing step: the log saying current wins over the key item (issue 14, core/progress_engine.lua), and
        -- the log saying completed shows it done
        check(idx and state ~= 'done_observed' and state ~= 'done_inferred', ('%s %s: the log says current, so key item %d held does not complete it, got %s')
            :format(key, sid, ki, tostring(state)))
        current = {t = 'quest', current = false, completed = true, snap = true}
        state, sh = evaluate(true)
        check(idx and state ~= nil and state:find('^done') and sh == 'done', ('%s %s: the log says completed, got %s / %s')
            :format(key, sid, tostring(state), tostring(sh)))
        current = {t = 'quest', current = true, completed = false, snap = true}
        completing = completing + 1
    else
        check(idx and state == 'done_observed' and sh == 'done', ('%s %s: key item %d held proves the step, got %s / %s')
            :format(key, sid, ki, tostring(state), tostring(sh)))
    end
    state = evaluate(false)
    check(state ~= 'done_observed' and state ~= 'done_inferred', ('%s %s: without key item %d the step is not done, got %s')
        :format(key, sid, ki, tostring(state)))
end

check(completing == 20, 'twins on a quest completing step (jeuno 179 has two), got ' .. completing)
os.remove(tmp .. 'data/progress/Snapper.tsv')
print(('test_step_snapshot: %d passed, %d failed'):format(pass, fail))
if fail > 0 then os.exit(1) end
