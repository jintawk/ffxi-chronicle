-- test_step_snapshot.lua: a mission finished in part before step progress was installed, judged from the login snapshot alone.
--
--   cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_step_snapshot.lua
--
-- Real core/data and core/progress with the real mappings, no live history. The case that shipped wrong (2026-11-28): a character
-- on CoP 8-4 Dawn after the Promathia fight read 0 of 9 with no Next line. The retail CoP line moves inside a mission (it read
-- 844 there, not 840) and `known` wanted exactly 840; the Tear of Altana (key item 716) only counted as a live gain. Now the
-- line value is a range and the key item held at login proves the fight, so the strip reads 3 of 9 with the Ru'Lude Palace next.
-- Then every CoP mapping: a line value anywhere in its range leaves its steps known, and the first value past it does not.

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

local function line_packet(cop)
    data.parse_packet({Type = 0xFFFF, Nation = 2, ['Current Nation Mission'] = 9999, ['Current ROZ Mission'] = 9999,
        ['Current COP Mission'] = cop, ['Current ACP Mission'] = 9999, ['Current MKD Mission'] = 9999,
        ['Current ASA Mission'] = 9999, ['Current SOA Mission'] = 9999, ['Current ROV Mission'] = 9999})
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

local function login(name, cop, kis)
    package.loaded['core/progress'] = nil
    os.remove(tmp .. 'data/progress/' .. name .. '.tsv')
    line_packet(cop)
    local P = require('core/progress')
    P.debug = false
    P.init(data, function() end, name)
    P.on_log()
    for t = 0, 7 do
        local here = {}
        for _, id in ipairs(kis) do if math.floor(id / 512) == t then here[#here + 1] = id end end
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
        end
    end
end
check(n == 34, 'every CoP mapping is swept, got ' .. n)

os.remove(tmp .. 'data/progress/Snapper.tsv')
print(('test_step_snapshot: %d passed, %d failed'):format(pass, fail))
if fail > 0 then os.exit(1) end
