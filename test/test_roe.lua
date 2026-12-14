--[[
    test_roe.lua - the Records of Eminence tab.

    The catalogue the generator bakes (every tree id resolves to a record, the derived
    sub-category hints re-derive identically here in Lua, the cross-links point at entries
    Chronicle really has), the three packets parsed byte by byte against synthetic buffers and
    against the numbers a real capture reported, gate evaluation along the whole tree path
    against hand-built completion bitfields, the totals, and the four screens driven through the
    real addon at three window sizes down to the 480 px minimum.

        cd addons/chronicle && "/c/Program Files (x86)/Lua/5.1/lua.exe" test/test_roe.lua
]]

local H = dofile('test/harness.lua')

local pass, fail = 0, 0
local function check(name, cond, detail)
    if cond then pass = pass + 1 else
        fail = fail + 1
        print('FAIL ' .. name .. (detail ~= nil and (': ' .. tostring(detail)) or ''))
    end
end

local function read(path)
    local f = assert(loadfile(path), path .. ' is missing')
    return f()
end

---------------------------------------------------------------------------
-- 1. the catalogue
---------------------------------------------------------------------------

local ix = read('roe/index.lua')

check('index version', ix.version == 1, ix.version)
check('twelve categories', #ix.cats == 12, #ix.cats)

local subs, objs, seen = 0, 0, {}
local dupes = 0
for ci, c in ipairs(ix.cats) do
    check('category ' .. ci .. ' has a name', type(c.n) == 'string' and c.n ~= '')
    check('category ' .. ci .. ' names a file', type(c.f) == 'string' and c.f:find('^roe/c%d%d%.lua$') ~= nil, c.f)
    for si, s in ipairs(c.subs) do
        subs = subs + 1
        check('sub-category ' .. ci .. '/' .. si .. ' has a name', type(s.n) == 'string' and s.n ~= '')
        for _, oid in ipairs(s.o) do
            objs = objs + 1
            if seen[oid] then dupes = dupes + 1 end
            seen[oid] = {ci, si}
        end
    end
end
check('113 sub-categories', subs == 113, subs)
check('counts agree with the tree', ix.counts.objectives == objs and ix.counts.subcategories == subs,
      ix.counts.objectives .. ' vs ' .. objs)
check('no objective sits in two places', dupes == 0, dupes)

-- every id in the tree resolves to a record with a name
local nameless = 0
for oid in pairs(seen) do
    if type(ix.name[oid]) ~= 'string' or ix.name[oid] == '' then nameless = nameless + 1 end
end
check('every tree id has a record name', nameless == 0, nameless)

-- goals and repeat flags are only there when they say something
local bad_goal = 0
for oid, g in pairs(ix.goal) do
    if type(g) ~= 'number' or g <= 1 or not seen[oid] then bad_goal = bad_goal + 1 end
end
check('goal counts are above one and in the tree', bad_goal == 0, bad_goal)

-- every gate names a record or a zone that the index can name
local unnamed_gate, zone_gates = 0, 0
local function scan_gates(list)
    for _, packed in ipairs(list or {}) do
        local t, v = math.floor(packed / 0x10000), packed % 0x10000
        check('gate type is one the client has', t >= 1 and t <= 8, t)
        if t == 1 and not ix.gate_names[v] then unnamed_gate = unnamed_gate + 1 end
        if t == 4 then
            zone_gates = zone_gates + 1
            if not ix.zone_names[v] then unnamed_gate = unnamed_gate + 1 end
        end
    end
end
for _, c in ipairs(ix.cats) do
    scan_gates(c.g)
    for _, s in ipairs(c.subs) do scan_gates(s.g) end
end
for oid in pairs(seen) do scan_gates(ix.gates[oid]) end
check('every record and zone a gate names is named', unnamed_gate == 0, unnamed_gate)
check('the zone gates are there', zone_gates > 300, zone_gates)

-- every category file holds exactly its category's objectives
local wraps = {}
for ci, c in ipairs(ix.cats) do
    local d = read(c.f)
    local want, have = 0, 0
    for _, s in ipairs(c.subs) do
        for _, oid in ipairs(s.o) do
            want = want + 1
            if d[oid] then have = have + 1 end
            if d[oid] and d[oid].w then wraps[oid] = d[oid] end
        end
    end
    check('category ' .. ci .. ' file covers its objectives', want == have, want .. ' vs ' .. have)
    local stray = 0
    for oid in pairs(d) do if not seen[oid] or seen[oid][1] ~= ci then stray = stray + 1 end end
    check('category ' .. ci .. ' file holds nothing else', stray == 0, stray)
end

---------------------------------------------------------------------------
-- 2. the derived sub-category hints, re-derived here
---------------------------------------------------------------------------

-- The generator derives each sub-category's content hint in Python; the same rules again in
-- Lua, so a change to one without the other is caught rather than shipped.
local function strip_tag(s)
    local base, tag = s:match('^(.-)%s*%((%u+)%)%s*$')
    if base and (tag == 'D' or tag == 'W' or tag == 'M' or tag == 'VB' or tag == 'VBD' or tag == 'UC') then
        return (base:gsub('^%s+', ''):gsub('%s+$', ''))
    end
    return s
end

local function lead_strip(s)
    local rest = s:match('^[Ll][Ee][Vv][Ee][Ll]%s+%d+%s+(.*)$')
    if rest then return rest end
    return s:match('^[Ll][Vv]%.?%s*%d+%s+(.*)$')
end

local function is_numbering(s)
    if s:match('^[A-Fa-f]$') then return true end
    local body = s:match('^[Ll][Vv]%.?%s*(.*)$') or s
    local a = body:match('^([0-9IVXLCivxlc]+)%s*%-%s*[0-9IVXLCivxlc]+$')
    if a then return true end
    return body:match('^[0-9IVXLCivxlc]+$') ~= nil
end

local function trim(s) return (s:gsub('^%s+', ''):gsub('%s+$', '')) end

local function words_of(s)
    local w = {}
    for x in s:gmatch('%S+') do w[#w + 1] = x end
    return w
end

local function variants(names)
    local n = {}
    for i, x in ipairs(names) do n[i] = strip_tag(x) end
    local floor6 = math.max(2, math.floor(0.6 * #n))
    local colon = {}
    for _, x in ipairs(n) do if x:find(': ', 1, true) then colon[#colon + 1] = x end end
    if #colon >= floor6 then
        local out = {}
        for _, x in ipairs(colon) do
            local i = x:find(': ', 1, true)
            out[#out + 1] = trim(x:sub(i + 2))
        end
        return out
    end
    local led = 0
    for _, x in ipairs(n) do if lead_strip(x) then led = led + 1 end end
    if led >= floor6 then
        local out = {}
        for _, x in ipairs(n) do
            local r = lead_strip(x)
            if r then out[#out + 1] = trim(r) end
        end
        return out
    end
    if #n > 1 then
        local w = {}
        for i, x in ipairs(n) do w[i] = words_of(x) end
        local k = 0
        while true do
            local ok = true
            for _, x in ipairs(w) do if #x <= k + 1 then ok = false break end end
            if not ok then break end
            local first = w[1][k + 1]
            for _, x in ipairs(w) do if x[k + 1] ~= first then ok = false break end end
            if not ok then break end
            k = k + 1
        end
        if k > 0 then
            local out = {}
            for i, x in ipairs(w) do
                local parts = {}
                for j = k + 1, #x do parts[#parts + 1] = x[j] end
                out[i] = table.concat(parts, ' ')
            end
            return out
        end
    end
    return n
end

local function hint_of(names)
    local v = variants(names)
    local seen_v, out = {}, {}
    for _, x in ipairs(v) do
        if x ~= '' and not seen_v[x] then seen_v[x] = true out[#out + 1] = x end
    end
    if #out == 0 then return '' end
    if #out > 2 then
        local all = true
        for _, x in ipairs(out) do if not is_numbering(x) then all = false break end end
        if all then return out[1] .. ' -> ' .. out[#out] end
    end
    local shown = {}
    for i = 1, math.min(4, #out) do shown[i] = out[i] end
    local more = #out - #shown
    return table.concat(shown, ', ') .. (more > 0 and (' +' .. more .. ' more') or '')
end

local hint_bad = 0
for _, c in ipairs(ix.cats) do
    for _, s in ipairs(c.subs) do
        local names = {}
        for i, oid in ipairs(s.o) do names[i] = ix.name[oid] end
        local want = hint_of(names)
        if want ~= s.h then
            hint_bad = hint_bad + 1
            if hint_bad <= 3 then print('  hint ' .. s.n .. ': baked "' .. tostring(s.h) .. '" derived "' .. want .. '"') end
        end
    end
end
check('every baked hint re-derives identically', hint_bad == 0, hint_bad)
check('the opaque names got a hint', (function()
    for _, c in ipairs(ix.cats) do
        for _, s in ipairs(c.subs) do
            if s.n == 'Job Levels 1' then return s.h ~= '' and s.h:find('Warrior', 1, true) ~= nil end
        end
    end
end)())

---------------------------------------------------------------------------
-- 3. the cross-links
---------------------------------------------------------------------------

local pages_index = read('pages/index.lua')
local entry_index = read('meta/index.lua')

-- meta/index.lua is keyed by the entry's name lowered, punctuation and all
local function norm(n) return (n:lower():gsub('^%s+', ''):gsub('%s+$', '')) end

local n_wraps, no_entry, no_page, bad_shape, missing = 0, 0, 0, 0, {}
for oid, e in pairs(wraps) do
    n_wraps = n_wraps + 1
    local cat, area = e.w:match('^([^|]+)|([^|]+)|%-?%d+$')
    if not cat or (cat ~= 'mission' and cat ~= 'quest') or type(e.wn) ~= 'string' then
        bad_shape = bad_shape + 1
    else
        -- the link opens a Chronicle entry: the name has to be one the index lists, in that area
        local areas = entry_index[cat][norm(e.wn)]
        local ok = false
        for _, a in ipairs(areas or {}) do if a == area then ok = true end end
        if not ok then
            no_entry = no_entry + 1
            if no_entry <= 5 then print('  no entry for ' .. e.w .. ' (' .. e.wn .. ', record ' .. oid .. ')') end
        end
        if not pages_index[e.w] then
            no_page = no_page + 1
            missing[#missing + 1] = e.w .. ' (' .. e.wn .. ')'
        end
    end
end
check('every cross-link has a well-formed key and a name', bad_shape == 0, bad_shape)
check('there are the cross-links the research found', n_wraps >= 265, n_wraps)
check('every cross-link opens an entry Chronicle lists', no_entry == 0, no_entry)
-- Chronicle has an entry for every one of them; a couple of entries have no walkthrough page of
-- their own yet, and the link then opens that entry's card, which is still what it is for.
check('nearly all of them have a walkthrough page', no_page <= 2,
      no_page .. ': ' .. table.concat(missing, ', '))
print(('  cross-links: %d, %d with a walkthrough page'):format(n_wraps, n_wraps - no_page))

---------------------------------------------------------------------------
-- 4. the packets
---------------------------------------------------------------------------

local P = dofile('core/roe_packets.lua')

local function le32(v)
    return string.char(v % 256, math.floor(v / 256) % 256, math.floor(v / 65536) % 256,
                       math.floor(v / 16777216) % 256)
end
local function pkt110(sparks, deeds, bytes)
    local s = string.rep('\0', 4) .. le32(sparks)
          .. string.char(deeds % 256, math.floor(deeds / 256) % 256, 0, 0)
    for i = 0, P.GATE_BYTES - 1 do s = s .. string.char((bytes or {})[i] or 0) end
    return s
end
local function pkt111(slots)
    local s = string.rep('\0', 4)
    for i = 0, P.SLOTS - 1 do
        local e = slots[i]
        s = s .. le32(e and (e[1] + e[2] * 4096) or 0)
    end
    return s
end
local function pkt112(quarter, ids)
    local b = {}
    for i = 1, P.BITS_BYTES do b[i] = 0 end
    for _, id in ipairs(ids) do
        if math.floor(id / (P.BITS_BYTES * 8)) == quarter then
            local within = id % (P.BITS_BYTES * 8)
            local byte = math.floor(within / 8) + 1
            b[byte] = b[byte] + 2 ^ (within % 8)
        end
    end
    local s = string.rep('\0', 4)
    for i = 1, P.BITS_BYTES do s = s .. string.char(b[i]) end
    return s .. string.char(quarter, 0, 0, 0)
end

-- 0x110: the capture of 2026-04-13 reported 99,999 Sparks and a Unity (Person) designator of 3
local p110 = P.parse_0x110(pkt110(99999, 12, {[0] = 2, [1] = 3, [7] = 255}))
check('0x110 sparks', p110.sparks == 99999, p110.sparks)
check('0x110 deeds', p110.deeds == 12, p110.deeds)
check('0x110 Unity (Shared) byte', p110.bytes[P.GATE_UNITY_SHARED] == 2, p110.bytes[0])
check('0x110 Unity (Leader) byte', p110.bytes[P.GATE_UNITY_LEADER] == 3, p110.bytes[1])
check('0x110 keeps all eight gate bytes', p110.bytes[7] == 255, p110.bytes[7])
check('0x110 Sparks is 24 bit', P.parse_0x110(pkt110(0xFF123456, 0, {})).sparks == 0x123456)
check('0x110 refuses a short packet', P.parse_0x110(string.rep('\0', 12)) == nil)

-- 0x111: the capture's own slots, including the ones past the 30 the packet library declares
local p111 = P.parse_0x111(pkt111({[0] = {12, 79}, [1] = {16, 121}, [2] = {57, 9}, [3] = {137, 1},
                                   [29] = {3768, 0}, [30] = {3769, 5}, [42] = {999, 7},
                                   [50] = {4001, 2}, [63] = {4018, 0}}))
check('0x111 reads all 64 slots', #p111.slots == 9, #p111.slots)
check('0x111 id and count', p111.slots[1].id == 12 and p111.slots[1].count == 79)
check('0x111 20 bit count', P.parse_0x111(pkt111({[0] = {4095, 1048575}})).slots[1].count == 1048575)
local kinds = {}
for _, s in ipairs(p111.slots) do kinds[s.slot] = s.kind end
check('0x111 slot 29 is drawn', kinds[29] == 'active', kinds[29])
check('0x111 slot 30 is counted but not drawn', kinds[30] == 'extra', kinds[30])
check('0x111 slot 42 is the second special id', kinds[42] == 'special', kinds[42])
check('0x111 slot 50 is the unconfirmed block', kinds[50] == 'other', kinds[50])
check('0x111 slot 63 is the limited-time challenge', kinds[63] == 'limited', kinds[63])
check('0x111 skips empty slots', P.parse_0x111(pkt111({})) and #P.parse_0x111(pkt111({})).slots == 0)
check('0x111 refuses a short packet', P.parse_0x111(string.rep('\0', 0x80)) == nil)

-- 0x112: four quarters, ids 0-4095
local bits = P.bitfield()
check('nothing is completed before a quarter arrives', bits:has(1) == false)
check('and it is not complete', bits:complete() == false)
local ids = {0, 1, 7, 8, 1023, 1024, 2047, 2048, 3071, 3072, 4095}
for qn = 0, 3 do bits:put(P.parse_0x112(pkt112(qn, ids))) end
check('0x112 is complete after four quarters', bits:complete())
local missing = 0
for _, id in ipairs(ids) do if not bits:has(id) then missing = missing + 1 end end
check('0x112 every bit set is read back', missing == 0, missing)
check('0x112 a bit beside a set one is clear', bits:has(2) == false and bits:has(1022) == false)
check('0x112 counts what is set', bits:count() == #ids, bits:count())
check('0x112 is bounded', bits:has(-1) == false and bits:has(4096) == false and bits:has('x') == false)
check('0x112 refuses a fifth quarter', P.parse_0x112(string.rep('\0', 0x84) .. string.char(4, 0, 0, 0)) == nil)
check('0x112 refuses a short packet', P.parse_0x112(string.rep('\0', 0x40)) == nil)
-- the same quarter again with no change is not a change
check('0x112 an unchanged quarter reports no change', bits:put(P.parse_0x112(pkt112(0, ids))) == false)
check('0x112 a changed quarter reports a change', bits:put(P.parse_0x112(pkt112(0, {5}))) == true)

-- 0x061 carries the Unity the client's own Unity requirement compares against
check('0x061 unity', P.parse_0x061(string.rep('\0', 0x58) .. le32(8)).unity == 8)
check('0x061 is the low five bits', P.parse_0x061(string.rep('\0', 0x58) .. le32(0x120 + 9)).unity == 9)
check('0x061 refuses a short packet', P.parse_0x061(string.rep('\0', 0x20)) == nil)

---------------------------------------------------------------------------
-- 5. gates, status and totals
---------------------------------------------------------------------------

local roe = dofile('core/roe.lua')
roe.attach('')

-- a character who has done nothing at all
roe.reset()
for qn = 0, 3 do roe.on_packet(0x112, pkt112(qn, {})) end
local fresh = roe.summary()
-- open = what the game offers now; the total counts the locked ones too
local function open(t) return t.total - t.locked end
check('with nothing done the tree is nearly all locked', open(fresh) < 200 and open(fresh) > 0,
      open(fresh))
check('and the pool is still the whole catalogue', fresh.pool == 1511, fresh.pool)
check('the total counts the locked ones: the whole catalogue', fresh.total == 1511, fresh.total)
check('Tutorial is the category that is open', open(fresh.cats[1]) > 0 and fresh.cats[1].name == 'Tutorial',
      fresh.cats[1].name .. ' ' .. open(fresh.cats[1]))

-- record 1 ("First Step Forward") is what opens ten of the twelve categories
roe.reset()
for qn = 0, 3 do roe.on_packet(0x112, pkt112(qn, {1})) end
local one = roe.summary()
check('record 1 opens most of the tree', open(one) > open(fresh) * 3, open(one) .. ' vs ' .. open(fresh))
check('and it counts as done', roe.status(1) == 'completed', roe.status(1))

-- the Unity gate: 220 objectives are offered to one Unity each
roe.reset()
for qn = 0, 3 do roe.on_packet(0x112, pkt112(qn, {1, 5})) end
roe.on_packet(0x110, pkt110(0, 0, {[0] = 0, [1] = 0}))
local no_unity = roe.summary()
roe.on_packet(0x061, string.rep('\0', 0x58) .. le32(8))
local unity8 = roe.summary()
-- Before the character packet arrives nothing is known about the player's Unity, so nothing is
-- locked on it. Once it is known, the ones offered to the other eleven drop out: 220 objectives
-- carry a Unity requirement, but they also carry the leader's rotation byte, which at 0 leaves
-- 55 of them, five per Unity -- so a known Unity costs 50 of the 55.
check('an unknown Unity locks nothing', open(no_unity) > open(unity8),
      open(no_unity) .. ' vs ' .. open(unity8))
check("knowing it leaves one Unity's share of the slice", open(no_unity) - open(unity8) == 50,
      open(no_unity) - open(unity8))
roe.on_packet(0x061, string.rep('\0', 0x58) .. le32(9))
local unity9 = roe.summary()
check('a different Unity opens a different set, the same size', open(unity9) == open(unity8),
      open(unity9) .. ' vs ' .. open(unity8))

-- the gate byte: the Unity (Shared) rotation
roe.on_packet(0x110, pkt110(0, 0, {[0] = 3, [1] = 0}))
local rot3 = roe.summary()
roe.on_packet(0x110, pkt110(0, 0, {[0] = 4, [1] = 0}))
local rot4 = roe.summary()
check('the Unity (Shared) rotation changes which are offered, not how many',
      rot3.total == rot4.total and rot3.total > 0, rot3.total .. ' vs ' .. rot4.total)

-- a zone requirement never locks anything
local zone_gated = nil
for oid, g in pairs(ix.gates) do
    for _, packed in ipairs(g) do
        if math.floor(packed / 0x10000) == 4 then zone_gated = oid break end
    end
    if zone_gated then break end
end
check('there is a zone-gated objective to test', zone_gated ~= nil)
check('a zone requirement never locks', roe.locked(zone_gated) == nil)
local unk = roe.unknown_gates(zone_gated)
check('and the guide can name the zone', unk and unk[1] and unk[1].kind == 'zone' and unk[1].name,
      unk and unk[1] and unk[1].name)

-- the denominator: locked out, zone-gated in, and the parts add up to the whole
local sum = roe.summary()
local add_total, add_pool, add_done = 0, 0, 0
for ci, c in ipairs(sum.cats) do
    local st, sp = 0, 0
    for si = 1, #ix.cats[ci].subs do
        local s = roe.sub_summary(ci, si)
        st, sp = st + s.total, sp + s.pool
    end
    check('category ' .. ci .. ' is the sum of its sub-categories', st == c.total and sp == c.pool)
    add_total, add_pool, add_done = add_total + c.total, add_pool + c.pool, add_done + c.completed
end
check('the overall figure is the sum of the categories', add_total == sum.total and add_pool == sum.pool
      and add_done == sum.completed)
check('the total is the pool, locked ones included', sum.total == sum.pool and sum.locked < sum.pool,
      sum.total .. ' (' .. sum.locked .. ' locked) vs ' .. sum.pool)
check('the pool is the whole catalogue whatever the state', sum.pool == 1511, sum.pool)

-- status: the five states, and a repeatable that is done and running again
roe.reset()
for qn = 0, 3 do roe.on_packet(0x112, pkt112(qn, {1, 5, 16})) end
roe.on_packet(0x110, pkt110(0, 0, {[0] = 0, [1] = 0}))
roe.on_packet(0x061, string.rep('\0', 0x58) .. le32(8))
roe.on_packet(0x111, pkt111({[0] = {16, 53}, [1] = {12, 79}}))
check('ever completed', roe.status(1) == 'completed', roe.status(1))
check('completed and running again', roe.status(16) == 'repeat', roe.status(16))
check('slotted, never completed', roe.status(12) == 'active', roe.status(12))
check('the server count is the progress', roe.progress(12) == 79, roe.progress(12))
check('no count for an objective not slotted', roe.progress(11) == nil)
local some_locked = nil
for oid in pairs(seen) do if roe.status(oid) == 'locked' then some_locked = oid break end end
check('a locked objective says what unlocks it', some_locked and roe.locked(some_locked).kind ~= nil)

-- the category files are not all kept
local before = roe.loaded_categories()
for ci = 1, 12 do roe.cat_data(ci) end
check('at most two category files stay loaded', roe.loaded_categories() <= 2,
      roe.loaded_categories() .. ' (was ' .. before .. ')')

-- in progress
local prog = roe.in_progress()
check('in progress lists the slots', #prog == 2, #prog)
check('and names them from the catalogue', prog[1].name ~= nil and prog[1].name:find('%a') ~= nil)
roe.on_packet(0x111, pkt111({[63] = {4018, 3}}))
local lim = roe.in_progress()
check('a record in no menu category is still named', lim[1] and lim[1].name ~= 'Record 4018'
      and lim[1].known == false, lim[1] and lim[1].name)

-- the game's own order (Ui_RoeWnd_BuildActiveList): the limited-time challenge, then the second
-- special record, then slots 0-29 in slot order, which is the order they were accepted in
roe.on_packet(0x111, pkt111({[0] = {16, 1}, [5] = {12, 1}, [2] = {57, 1},
                             [35] = {3769, 1}, [42] = {11, 1}, [63] = {4018, 1}}))
local order = roe.in_progress()
local ids = {}
for i, e in ipairs(order) do ids[i] = e.id end
check('the limited-time challenge leads the list', ids[1] == 4018, ids[1])
check('then the second special record', ids[2] == 11, ids[2])
check('then the slots in slot order, not by progress', ids[3] == 16 and ids[4] == 57
      and ids[5] == 12, table.concat(ids, ','))
check('a slot the game draws nowhere is left out', #order == 5, #order)
check('and the count is the one the game prints', roe.active_count() == 5, roe.active_count())

---------------------------------------------------------------------------
-- 5b. daily, weekly and monthly records: shown by default, hidden by the setting
---------------------------------------------------------------------------

local ntimed, tagged = 0, 0
for oid in pairs(ix.timed or {}) do ntimed = ntimed + 1 end
for oid, nm in pairs(ix.name) do
    if nm:find('%(D%)$') or nm:find('%(W%)$') or nm:find('%(M%)$') or nm:find('%(Daily%)$') then
        tagged = tagged + 1
        check('timed: ' .. nm .. ' is in the set', ix.timed[oid] == true)
    end
end
-- 87 in any one month: the catalogue holds all three monthly groups, 6 of which are out of season.
-- Two more carry no tag: the non-daily Ambuscade primers, which rotate with the month (tools/gen_roe.py TIMED_IDS).
check('timed: 95 in the catalogue, 93 tagged by the client', ntimed == 95 and tagged == 93, ntimed .. ' / ' .. tagged)
check('timed: the untagged Ambuscade primers are in the set', ix.timed[3998] == true and ix.timed[3999] == true)

roe.reset()
for qn = 0, 3 do roe.on_packet(0x112, pkt112(qn, {1, 4082})) end
roe.on_packet(0x111, pkt111({[0] = {4082, 3}, [1] = {12, 5}, [2] = {3780, 1}}))
check('timed: shown by default', roe.show_timed() == true and roe.summary().pool == 1511, roe.summary().pool)
check('timed: a daily in a slot is in progress', #roe.in_progress() == 3, #roe.in_progress())
check('timed: the setting changes once', roe.set_show_timed(false) == true and roe.set_show_timed(false) == false)
local hid = roe.index()
local hsubs, hobjs, left = 0, 0, 0
for _, c in ipairs(hid.cats) do
    for _, s in ipairs(c.subs) do
        hsubs = hsubs + 1
        for _, oid in ipairs(s.o) do
            hobjs = hobjs + 1
            if hid.timed[oid] then left = left + 1 end
        end
    end
end
check('timed: hidden, none is left in the tree', left == 0, left)
check('timed: hidden, 1,422 objectives remain', hobjs == 1422 and roe.summary().pool == 1422,
      hobjs .. ' / ' .. roe.summary().pool)
check('timed: sub-categories of timed records only are gone (Daily, Monthly, RoE Quests 4, A.M.A.N. Trove, Content (Ambuscade))',
      hsubs == 108, hsubs)
check('timed: all twelve categories remain', #hid.cats == 12, #hid.cats)
local vag, ambu
for _, c in ipairs(hid.cats) do
    for _, s in ipairs(c.subs) do
        if s.n == 'Content (Vagary)' then vag = s end
        if s.n == 'Content (Ambuscade)' then ambu = s end
    end
end
check('timed: a mixed sub-category keeps the rest, with its own hint', vag and #vag.o == 5
      and vag.h == 'Putraxia, Rancibus, Palloritus, Perfidien +1 more', vag and vag.h)
check('timed: hidden, Content (Ambuscade) is gone (every record in it is timed)', ambu == nil)
check('timed: hidden, a daily is not in progress', #roe.in_progress() == 1 and roe.in_progress()[1].id == 12,
      #roe.in_progress())
check('timed: hidden, a timed record has no place in the tree', roe.locate(4082) == nil)
check('timed: every place still resolves', select(1, roe.locate(12)) ~= nil)
check('timed: the slot count is still the game\'s', roe.active_count() == 3, roe.active_count())
roe.set_show_timed(true)
check('timed: shown again, the whole catalogue is back', roe.summary().pool == 1511 and roe.locate(4082) ~= nil,
      roe.summary().pool)

---------------------------------------------------------------------------
-- 5c. the Monthly Objectives follow the calendar (three groups, Japan time)
---------------------------------------------------------------------------

do
    local function at(y, m, d, h)   -- a UTC time
        return os.time({year = y, month = m, day = d, hour = h or 12}) - (os.time() - os.time(os.date('!*t')))
    end
    check('monthly: January is A', roe.monthly_group(at(2027, 1, 15)) == 'A')
    check('monthly: February is B', roe.monthly_group(at(2027, 2, 15)) == 'B')
    check('monthly: December is C', roe.monthly_group(at(2026, 12, 15)) == 'C')
    check('monthly: October is A', roe.monthly_group(at(2026, 10, 15)) == 'A')
    check('monthly: 15:00 UTC on 31 December is already January in Japan',
          roe.monthly_group(at(2026, 12, 31, 15)) == 'A', roe.monthly_group(at(2026, 12, 31, 15)))
    check('monthly: 14:00 UTC on 31 December is still December in Japan',
          roe.monthly_group(at(2026, 12, 31, 14)) == 'C')

    local function monthly_ids()
        local ci, si = roe.locate(3788)
        local out = {}
        for _, oid in ipairs(roe.index().cats[ci].subs[si].o) do out[#out + 1] = oid end
        return table.concat(out, ','), roe.index().cats[ci].subs[si].h
    end
    local real = roe.now
    local t = at(2026, 12, 15)
    roe.now = function() return t end
    roe.set_show_timed(false) roe.set_show_timed(true)        -- read the index again under this clock
    local ids, h = monthly_ids()
    check('monthly: December shows group C and the battlefields', ids == '3780,3783,3786,3788', ids)
    check('monthly: with its own hint', h:find('Grow and Harvest', 1, true) == 1, h)
    check('monthly: the pool is the same size every month', roe.summary().pool == 1511, roe.summary().pool)
    t = at(2027, 1, 2)
    ids, h = monthly_ids()
    check('monthly: the month turns while running, and January shows group A', ids == '3781,3784,3787,3788', ids)
    check('monthly: with A\'s hint', h:find('Mog Garden Items', 1, true) == 1, h)
    check('monthly: an out-of-season record has no place', roe.locate(3780) == nil)
    check('monthly: and the pool is unchanged', roe.summary().pool == 1511, roe.summary().pool)
    local o = roe.objective(3787)
    check('monthly: Delve has its text and goal', o and o.goal == 2000 and o.desc and o.desc:find('mweya', 1, true) ~= nil)
    t = at(2027, 2, 2)
    ids = monthly_ids()
    check('monthly: February shows group B', ids == '3779,3782,3785,3788', ids)
    roe.now = real
    roe.set_show_timed(false) roe.set_show_timed(true)
end

---------------------------------------------------------------------------
-- 5d. the Monthly Objectives from the game's own files (core/roe_dat.lua)
---------------------------------------------------------------------------

do
    local D = dofile('core/roe_dat.lua')
    local UNIX = package.config:sub(1, 1) == '/'
    local function monthly()
        local ci, si = roe.locate(3788)
        local sub = roe.index().cats[ci].subs[si]
        return table.concat(sub.o, ','), sub.h
    end

    -- a fake install: VTABLE, FTABLE, and the two files, holding the records given
    local function enc(sv)
        local t = {}
        for i = 1, #sv do local b = sv:byte(i) t[i] = string.char(math.floor(b / 8) + (b * 32) % 256) end
        return table.concat(t)
    end
    local function le(n, w)
        local t = {}
        for i = 1, w do t[i] = string.char(n % 256) n = math.floor(n / 256) end
        return table.concat(t)
    end
    local function put(path, at, bytes)
        local f = io.open(path, 'r+b') or io.open(path, 'wb')
        f:seek('set', at) f:write(bytes) f:close()
    end
    local function fake_install(ids, recs)
        local S = UNIX and '/' or '\\'
        local dir = (os.getenv('TEMP') or os.getenv('TMPDIR') or '/tmp') .. S .. 'cr_roe_dat_' .. tostring(os.time())
                    .. '_' .. math.random(1e6)
        if UNIX then os.execute('mkdir -p "' .. dir .. '/ROM/1" >/dev/null 2>&1')
        else os.execute('mkdir "' .. dir .. '\\ROM\\1" >nul 2>nul') end
        put(dir .. S .. 'VTABLE.DAT', 0xD978, '\1\1')
        put(dir .. S .. 'FTABLE.DAT', 0xD978 * 2, le(128 + 2, 2) .. le(128 + 1, 2))
        local node = le(0xF2A9, 2) .. le(0, 2) .. le(#ids, 2) .. le(0, 2)
        for _, oid in ipairs(ids) do node = node .. le(0xE000 + oid, 2) .. string.rep('\0', 18) end
        put(dir .. S .. 'ROM' .. S .. '1' .. S .. '1.DAT', (0xF2A9 - 0xF200) * 0x1400, enc(node .. string.rep('\0', 0x1400 - #node)))
        for oid, r in pairs(recs) do
            local hdr = le(0xE000 + oid, 4) .. le(0, 4) .. le(0, 4) .. le(r.goal, 4) .. le(r.sparks, 4)
                        .. le(r.exp, 4) .. le(r.cp, 4) .. le(0, 4)
            local texts = {r.name, r.name, '.', '', r.desc}
            local block = le(#texts, 4)
            for k = 1, #texts do block = block .. le(0x40 + (k - 1) * 0x100, 4) .. le(0, 4) end
            block = block .. string.rep('\0', 0x40 + 0x1C - #block)
            for k = 1, #texts do
                local tx = texts[k] .. '\0'
                block = block .. tx .. string.rep('\0', 0x100 - #tx)
            end
            local rec = hdr .. block
            put(dir .. S .. 'ROM' .. S .. '1' .. S .. '2.DAT', oid * 0x1400, enc(rec .. string.rep('\0', 0x1400 - #rec)))
        end
        return dir
    end

    -- the real game, when CR_FFXI names its install folder
    local real = os.getenv('CR_FFXI')
    if real and D.path(real, 0xD979) and io.open(D.path(real, 0xD979), 'rb') then
        roe.set_game_dir(real)
        local ids = monthly()
        check('game: the monthly group comes from the installed client', roe.monthly_source() == 'game'
              and ids == table.concat(D.node(real, 0xF2A9), ','), ids)
        local o = roe.objective(3788)
        local r = D.record(real, 3788)
        check('game: High-Tier Mission Battlefields has this month\'s own text', o and r and o.desc == r.desc, o and o.desc)
    else
        print('  (CR_FFXI not set to a game install: the real-files checks are skipped)')
    end

    -- a client patched to group B in December: the files win over the calendar
    local real_now = roe.now
    roe.now = function() return os.time({year = 2026, month = 12, day = 3, hour = 12}) end
    local dirB = fake_install({3779, 3782, 3785, 3788}, {
        [3779] = {name = 'Gobbie Mystery Box (M)', desc = 'Spin it.', goal = 3, sparks = 50, exp = 500, cp = 500},
        [3782] = {name = 'Chocobo Races (M)', desc = 'Watch them.', goal = 1, sparks = 100, exp = 1000, cp = 1000},
        [3785] = {name = 'Walk of Echoes (M)', desc = 'Open coffers.', goal = 1, sparks = 200, exp = 2000, cp = 2000},
        [3788] = {name = 'High-Tier Mission Battlefields (M)', desc = 'Emerge victorious from \129\154Ark Angels 5.',
                  goal = 1, sparks = 1000, exp = 5000, cp = 5000},
    })
    roe.set_game_dir(dirB)
    local ids, h = monthly()
    check('files: early December, before the patch, still shows group B', ids == '3779,3782,3785,3788'
          and roe.monthly_source() == 'game', ids .. ' ' .. tostring(roe.monthly_source()))
    check('files: with group B\'s hint', h:find('Gobbie Mystery Box', 1, true) == 1, h)
    local o = roe.objective(3788)
    check('files: the record\'s text is the game\'s, marks folded to ASCII', o and o.desc == 'Emerge victorious from *Ark Angels 5.',
          o and o.desc)
    check('files: and the pool is the same size', roe.summary().pool == 1511, roe.summary().pool)

    -- a group the catalogue has never seen: named from the files, timed, counted
    local dirN = fake_install({3799 + 100, 3788}, {
        [3899] = {name = 'Something New (M)', desc = 'Do a new thing.', goal = 7, sparks = 10, exp = 10, cp = 10},
        [3788] = {name = 'High-Tier Mission Battlefields (M)', desc = 'Win.', goal = 1, sparks = 1, exp = 1, cp = 1},
    })
    roe.set_game_dir(dirN)
    ids, h = monthly()
    check('files: a record the catalogue lacks is shown, named from the files', ids == '3899,3788'
          and roe.index().name[3899] == 'Something New (M)' and roe.objective(3899).goal == 7, ids)
    check('files: its hint names it', h:find('Something New', 1, true) ~= nil, h)
    check('files: and it counts as timed', roe.index().timed[3899] == true)

    -- no files: the calendar
    roe.set_game_dir(dirB .. '_missing')
    ids = monthly()
    check('files: unreadable, the calendar decides (December is C)', ids == '3780,3783,3786,3788'
          and roe.monthly_source() == 'calendar', ids)
    roe.now = real_now
    roe.set_game_dir(nil)
    for _, d in ipairs({dirB, dirN}) do
        if UNIX then os.execute('rm -rf "' .. d .. '" >/dev/null 2>&1')
        else os.execute('rmdir /s /q "' .. d .. '" >nul 2>nul') end
    end
end

---------------------------------------------------------------------------
-- 6. the screens
---------------------------------------------------------------------------

local KEEP = {'data/places_berrant.lua', 'data/pages_berrant.lua', 'data/places.lua', 'data/pages.lua'}
local restore = H.protect(KEEP)

local env = H.load({settings = {visible_on_load = false, active_tab = 'records'}})
local app, N = env.app, env.N
env.cmd('show')
local win = env.win()

check('the tab row has all three tabs', N.layers[1].text:find('Records', 1, true) ~= nil
      and N.layers[1].text:find('Missions', 1, true) ~= nil)
check('Records waits for data', N.layers[2].text:find('Waiting for data') ~= nil)

local function feed()
    for qn = 0, 3 do env.fire('incoming chunk', 0x112, pkt112(qn, {1, 5, 16, 2, 3, 4, 11})) end
    env.fire('incoming chunk', 0x110, pkt110(99999, 7, {[0] = 0, [1] = 0}))
    env.fire('incoming chunk', 0x111, pkt111({[0] = {16, 53}, [1] = {12, 79}, [63] = {4018, 1}}))
    env.fire('incoming chunk', 0x061, string.rep('\0', 0x58) .. le32(8))
end
feed()
win:invalidate('all')
win:flush()

check('Home draws the categories', N.layers[2].text:find('Tutorial', 1, true) ~= nil
      and N.layers[2].text:find('Harvesting', 1, true) ~= nil)
check('Home draws the overall figure', N.layers[1].text:find('Overall Completion', 1, true) ~= nil)
check('Home draws what is in progress', N.layers[2].text:find('In progress', 1, true) ~= nil
      and N.layers[2].text:find('79', 1, true) ~= nil)

local function hits(id)
    local out = {}
    for _, h in ipairs(win.content_b.hits) do if h.id == id then out[#out + 1] = h end end
    return out
end
check('one hit per category card', #hits('rcard') == 12, #hits('rcard'))
check('the limited-time slot has no hit of its own', #hits('robj') == 2, #hits('robj'))

-- an In progress row is a click inside Chronicle, so back returns to Home
do
    local Shome = require('ui/screens/home')
    local row = hits('robj')[1]
    app:home()
    Shome.click(row, {app = app, win = win, scroll = 0}, app)
    check('an In progress row opens the record', app.view.name == 'robj', app.view.name)
    app:back()
    check('and back returns to Home, not to a list you never opened', app.view.name == 'home',
          app.view.name)
end

-- the lit tab follows the screen, not the setting: a cross-link can open a record while the
-- setting still says quests, and a tab that lied about the section would be worse than no tab
do
    local cm = package.loaded['ui/screens/common']
    app.settings.active_tab = 'quest'
    app:roe_cat(1)
    check('a record screen lights Records', cm.tab_index(app) == 3, cm.tab_index(app))
    app:go('area', {cat = 'mission', area = 'cop'})
    check('an area screen lights its own tab', cm.tab_index(app) == 1, cm.tab_index(app))
    app:home()
    check('home follows the setting', cm.tab_index(app) == 2, cm.tab_index(app))
    app.settings.active_tab = 'records'
    app:home()
end

-- a packet while another tab is open must not redraw it
app.settings.active_tab = 'mission'
app:home()
win:flush()
local sent = N.sent[2]
env.fire('incoming chunk', 0x111, pkt111({[0] = {16, 54}}))
check('a Records packet does not redraw the Missions tab', N.sent[2] == sent, N.sent[2] - sent)
app.settings.active_tab = 'records'
app:home()
win:flush()

-- down the four levels and back up
local card = hits('rcard')[1]
local S = require('ui/screens/home')
S.click(card, {app = app, win = win, scroll = 0}, app)
win:flush()
check('a card opens its category', app.view.name == 'rcat' and app.view.params.ci == card.ci,
      app.view.name)
check('the category screen draws its sub-categories as rows', #hits('sub') > 0, #hits('sub'))
check('and the rows carry the derived hint', N.layers[2].text:find('First Step Forward', 1, true) ~= nil)

local Scat = require('ui/screens/rcat')
Scat.click(hits('sub')[1], {app = app, win = win, scroll = 0}, app)
win:flush()
check('a row opens its sub-category', app.view.name == 'rsub', app.view.name)
check('the list draws objectives', #hits('obj') > 0, #hits('obj'))

local Ssub = require('ui/screens/rsub')
Ssub.click(hits('obj')[1], {app = app, win = win, scroll = 0}, app)
win:flush()
check('a row opens its objective', app.view.name == 'robj', app.view.name)
check('the objective screen draws the client description',
      N.layers[2].text:find('Rolandienne', 1, true) ~= nil or N.layers[2].text:find('Details', 1, true) ~= nil)
check('four crumbs', #app:crumbs() == 4, #app:crumbs())

-- right click walks back up, one level at a time
local Sobj = require('ui/screens/robj')
Sobj.right(nil, {app = app, win = win}, app)
check('back to the sub-category', app.view.name == 'rsub', app.view.name)
Scat.right(nil, {app = app, win = win}, app)
check('back to the category', app.view.name == 'rcat', app.view.name)
Scat.right(nil, {app = app, win = win}, app)
check('back to Home', app.view.name == 'home', app.view.name)

-- the breadcrumbs go back too
app:roe_objective(1)
win:flush()
local crumbs = app:crumbs()
check('the breadcrumb names the path', crumbs[2].label == 'Tutorial' and crumbs[3].label == 'Basics'
      and crumbs[4].label == 'First Step Forward',
      crumbs[2].label .. ' / ' .. crumbs[3].label .. ' / ' .. crumbs[4].label)
crumbs[3].go()
check('a crumb opens the sub-category', app.view.name == 'rsub', app.view.name)

-- A gate on a record no menu shows: the client's own flag ("Scenarios 15"), so the record names the step that sets it
-- (roe/unlocks.lua). Every hidden record the client gates on, at any of the three levels, has a step, and no step is a flag's name.
do
    local menu, hidden = {}, {}
    for _, c in ipairs(ix.cats) do for _, s in ipairs(c.subs) do for _, o in ipairs(s.o) do menu[o] = true end end end
    local function scan(list)
        for _, g in ipairs(list or {}) do
            local v = g % 0x10000
            if math.floor(g / 0x10000) == 1 and not menu[v] then hidden[v] = true end
        end
    end
    for _, c in ipairs(ix.cats) do scan(c.g) for _, s in ipairs(c.subs) do scan(s.g) end end
    for oid, gl in pairs(ix.gates) do if menu[oid] then scan(gl) end end
    local n, lacking, named = 0, {}, {}
    for v in pairs(hidden) do
        n = n + 1
        local step = app.roe.unlock_text(v)
        if not step then lacking[#lacking + 1] = v
        elseif step:find('Scenario') or (ix.gate_names[v] and ix.gate_names[v] ~= '?' and step:find(ix.gate_names[v], 1, true)) then
            named[#named + 1] = v
        end
    end
    table.sort(lacking) table.sort(named)
    check('hidden gates: the client gates on 46 records no menu shows', n == 46, n)
    check('hidden gates: each has the step that sets it (roe/unlocks.lua)', #lacking == 0, table.concat(lacking, ' '))
    check('hidden gates: no step is the name of its flag', #named == 0, table.concat(named, ' '))
    local unl = read('roe/unlocks.lua')
    local extra = {}
    for v in pairs(unl) do if not hidden[v] then extra[#extra + 1] = v end end
    check('hidden gates: the table names no record the client does not gate on', #extra == 0, table.concat(extra, ' '))
    -- A Thousand Cuts (928) waits on Scenarios 15 (4076): its lock line is the step, and a visible record still names itself
    local why = {kind = 'record', id = 4076, name = ix.gate_names[4076]}
    local line = Sobj.lock_text(app, why)
    check('A Thousand Cuts: the lock line is the step, not "Scenarios 15"', line:find('^To unlock: 800 unique objectives')
          and line:find('Brown Envelope') and not line:find('Scenarios'), line)
    check('a gate on a record in the menu still names that record', Sobj.lock_text(app, {kind = 'record', id = 1, name = 'First Step Forward'})
          == 'Unlocked by the record "First Step Forward"')
    check('a hidden record the table lacks says it is outside Records, never its id', Sobj.lock_text(app, {kind = 'record', id = 4095})
          == 'Unlocked by a step outside Records of Eminence')
    Sobj.HIDDEN_STEP = false
    check('self-test: without the rule the line names the flag (the fail before)', Sobj.lock_text(app, why) == 'Unlocked by the record "Scenarios 15"',
          Sobj.lock_text(app, why))
    Sobj.HIDDEN_STEP = true
    -- the reason is the deepest failing gate: A Thousand Cuts' own (4076), not its list's (4000), with neither completed
    env.packets(H.fixture_packets(530))
    local roe = app.roe
    roe.invalidate()
    local w = roe.locked(928)
    check('A Thousand Cuts names its own gate, not the gate of its list', w and w.kind == 'record' and w.id == 4076, w and w.id)
    roe.SPECIFIC_WHY = false
    roe.invalidate()
    local w0 = roe.locked(928)
    check('self-test: in tree order the gate of its list is named (the fail before)', w0 and w0.id == 4000, w0 and w0.id)
    roe.SPECIFIC_WHY = true
    roe.invalidate()
end

-- the cross-link opens the entry Chronicle already has
env.packets(H.fixture_packets(530))
local ci, si = app.roe.locate(1313)
app:go('robj', {ci = ci, si = si, id = 1313})
win:flush()
check('a wrapping objective offers the entry', N.layers[2].text:find('Smash the Orcish Scouts', 1, true) ~= nil)
local xl = hits('xlink')[1]
check('and it is clickable', xl ~= nil)
if xl then
    Sobj.click(xl, {app = app, win = win, scroll = 0}, app)
    check('which opens the mission', app.view.name == 'guide' and app.view.params.cat == 'mission'
          and app.view.params.area == 'sandoria', app.view.name .. ' ' .. tostring(app.view.params.area))
    -- the link is a step forward, so back comes back here, not to the mission's own area list
    local cm = package.loaded['ui/screens/common']
    check('and the tab follows it', cm.tab_index(app) == 1, cm.tab_index(app))
    app:back()
    check('back returns to the record, not the area it linked into',
          app.view.name == 'robj' and app.view.params.id == 1313,
          app.view.name .. ' ' .. tostring(app.view.params.id or app.view.params.area))
    check('and the tab comes back with it', cm.tab_index(app) == 3, cm.tab_index(app))
end

-- search, filter and sort on the list
app:roe_sub(1, 1)
win:flush()
local all = #hits('obj')
app.search = 'first step'
win:invalidate('all')
win:flush()
check('search narrows the list', #hits('obj') < all and #hits('obj') > 0, #hits('obj'))
app.search = ''
app.settings.roe_filter_mode = 2        -- Completed
win:invalidate('all')
win:flush()
local completed_rows = #hits('obj')
app.settings.roe_filter_mode = 5        -- Locked
win:invalidate('all')
win:flush()
check('the filters pick different rows', #hits('obj') ~= completed_rows or completed_rows == 0,
      completed_rows .. ' vs ' .. #hits('obj'))
app.settings.roe_filter_mode = 1
app.settings.roe_sort_mode = 2          -- Name
win:invalidate('all')
win:flush()
local items = app:roe_items(1, 1)
check('sorting by name is in order', items[1].name:lower() <= items[#items].name:lower())
app.settings.roe_sort_mode = 1

-- three window sizes, down to the minimum, on every new screen
local sizes = {{480, 360}, {620, 760}, {900, 900}}
local views = {{'home', {}}, {'rcat', {ci = 1}}, {'rsub', {ci = 1, si = 1}},
               {'robj', {ci = 1, si = 1, id = 1}}}
for _, sz in ipairs(sizes) do
    win.resize = {mode = 'xy', sx = 0, sy = 0, vw = win.w, vh = win.h, want = {sz[1], sz[2]}}
    env.frame()
    win.resize = nil
    for _, v in ipairs(views) do
        app:go(v[1], v[2])
        env.frame()
        win:flush()
        local ok = N.layers[1] and N.layers[2]
        check(('%s draws at %dx%d'):format(v[1], sz[1], sz[2]), ok)
        -- nothing drawn outside the window
        local over = 0
        for line in N.layers[2].text:gmatch('([^\n]+)') do
            local f = {}
            for t in (line .. '\t'):gmatch('([^\t]*)\t') do f[#f + 1] = t end
            if f[1] == 'T' and tonumber(f[2]) and tonumber(f[2]) > sz[1] then over = over + 1 end
        end
        check(('%s keeps its text inside %d px'):format(v[1], sz[1]), over == 0, over)
        app:home()
    end
end

-- the setting through the addon: off by default, the command, the Settings row, and a Records
-- screen that loses its sub-category
do
    check('timed: off by default in the addon', app.settings.show_timed == false and app.roe.show_timed() == false)
    check('timed: so the addon\'s catalogue is 1,422 objectives', app.roe.summary().pool == 1422, app.roe.summary().pool)
    env.cmd('timed', 'on')
    check('timed: //cr timed on shows them', app.settings.show_timed == true and app.roe.show_timed() == true
          and app.roe.summary().pool == 1511, app.roe.summary().pool)
    local daily_ci, daily_si
    for ci, c in ipairs(app.roe.index().cats) do
        for si, s in ipairs(c.subs) do if s.n == 'Daily Objectives' then daily_ci, daily_si = ci, si end end
    end
    app:roe_sub(daily_ci, daily_si)
    env.frame()
    env.cmd('timed', 'off')
    check('timed: //cr timed off hides them', app.settings.show_timed == false and app.roe.show_timed() == false)
    check('timed: a Records screen whose sub-category went is replaced by Home', app.view.name == 'home', app.view.name)
    env.frame()
    win:flush()
    check('timed: Home still draws', N.layers[2] ~= nil)
    env.cmd('timed')
    check('timed: //cr timed toggles', app.settings.show_timed == true and app.roe.show_timed() == true)
    app.prefs.change('show_timed')
    check('timed: the Settings row turns it off', app.settings.show_timed == false and app.roe.show_timed() == false)
    app.prefs.change('show_timed')
    check('timed: and on again', app.settings.show_timed == true)
end

restore()

---------------------------------------------------------------------------
print(('test_roe: %d passed, %d failed'):format(pass, fail))
os.exit(fail == 0 and 0 or 1)
