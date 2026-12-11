--[[
    Chronicle, Records of Eminence: a few records read straight out of the game's own data files.

    The game ships its whole Records of Eminence menu in two files, and each monthly version update
    rewrites them: the Monthly Objectives node of the menu tree lists this month's objectives, and
    only those objectives' records carry text (the other months' are blank). Reading them tells
    Chronicle which monthly objectives the game is offering now, from the day the client is
    patched, not from the calendar. tools/gen_roe.py reads the same files to build roe/.

        roe_dat.node(dir, node_id)    -> the objective ids under one menu-tree node, or nil
        roe_dat.record(dir, oid)      -> {name, desc, goal, sparks, exp, cp, acc}, or nil when blank
        roe_dat.path(dir, file_id)    -> the file a file id lives in, or nil

    `dir` is the game's install folder (windower.ffxi_path). Every read is a seek and at most one
    record, and any failure returns nil: the caller falls back to the calendar.
]]

local roe_dat = {}

local REC = 0x1400              -- one record, in both files
local TREE_FILE = 0xD979        -- the menu tree: node id - 0xF200 is the record
local TREE_FIRST = 0xF200
local RECORD_FILE = 0xD978      -- the objectives: objective id is the record
local ROE_BASE = 0xE000         -- an objective's id in the tree is 0xE000 + its number
local TEXT = 0x20               -- an objective record's text block

local SEP = package.config:sub(1, 1)       -- '\\' in the game; '/' where the tests run on Linux

local function slash(dir)
    if not dir or dir == '' then return nil end
    local last = dir:sub(-1)
    if last ~= '\\' and last ~= '/' then dir = dir .. SEP end
    return dir
end

local function read_at(path, at, n)
    local f = io.open(path, 'rb')
    if not f then return nil end
    local ok = f:seek('set', at)
    local s = ok and f:read(n) or nil
    f:close()
    if not s or #s < n then return nil end
    return s
end

function roe_dat.path(dir, fid)
    dir = slash(dir)
    if not dir then return nil end
    local v = read_at(dir .. 'VTABLE.DAT', fid, 1)
    local rom = v and v:byte(1) or 0
    if rom == 0 then return nil end
    local e = read_at(dir .. 'FTABLE.DAT', fid * 2, 2)
    if not e then return nil end
    local packed = e:byte(1) + e:byte(2) * 256
    local folder, file = math.floor(packed / 128), packed % 128
    local rom_dir = rom == 1 and 'ROM' or ('ROM' .. rom)
    return dir .. rom_dir .. SEP .. folder .. SEP .. file .. '.DAT'
end

-- the first n bytes of one record, decoded: every byte is rotated right by five bits
local function record_bytes(path, index, n)
    local raw = read_at(path, index * REC, n)
    if not raw then return nil end
    local out = {}
    for i = 1, #raw do
        local b = raw:byte(i)
        out[i] = string.char(math.floor(b / 32) + (b * 8) % 256)
    end
    return table.concat(out)
end

local function u16(s, at) return s:byte(at + 1) + s:byte(at + 2) * 256 end
local function u32(s, at) return u16(s, at) + u16(s, at + 2) * 65536 end

function roe_dat.node(dir, node_id)
    local path = roe_dat.path(dir, TREE_FILE)
    if not path or node_id < TREE_FIRST then return nil end
    local r = record_bytes(path, node_id - TREE_FIRST, REC)
    if not r or u16(r, 0) ~= node_id then return nil end
    local n = u16(r, 4)
    if n == 0 or n >= 255 then return nil end
    local ids = {}
    for k = 0, n - 1 do
        local child = u16(r, 8 + 20 * k)
        if child >= ROE_BASE and child < ROE_BASE + 0x1000 then ids[#ids + 1] = child - ROE_BASE end
    end
    return ids
end

-- The few Shift-JIS marks the Records text uses, folded to ASCII as tools/gen_roe.py does.
local FOLD = {
    ['\129\64'] = ' ', ['\129\65'] = ',', ['\129\66'] = '.', ['\129\67'] = ',', ['\129\68'] = '.',
    ['\129\69'] = '-', ['\129\70'] = ':', ['\129\71'] = ';', ['\129\72'] = '?', ['\129\73'] = '!',
    ['\129\91'] = '-', ['\129\96'] = '~', ['\129\109'] = '[', ['\129\110'] = ']',
    ['\129\117'] = '"', ['\129\118'] = '"', ['\129\154'] = '*', ['\129\153'] = '*',
}
local function fold(s)
    s = s:gsub('\129[%z\1-\255]', function(p) return FOLD[p] or '?' end)
    return (s:gsub('[\128-\255]', '?'))
end

function roe_dat.record(dir, oid)
    local path = roe_dat.path(dir, RECORD_FILE)
    if not path then return nil end
    local r = record_bytes(path, oid, REC)          -- the file's first record is objective 0
    if not r or u32(r, 0) ~= ROE_BASE + oid then return nil end
    local n = u32(r, TEXT)
    if n == 0 or n >= 16 then return nil end
    local text = {}
    for k = 0, n - 1 do
        local off, kind = u32(r, TEXT + 4 + 8 * k), u32(r, TEXT + 8 + 8 * k)
        if kind == 0 then
            local p = TEXT + off + 0x1C + 1
            if p > #r then return nil end
            local z = r:find('\0', p, true)
            text[k + 1] = fold(r:sub(p, (z or #r + 1) - 1))
        end
    end
    local name = text[1]
    if not name or name == '' or name == '.' then return nil end     -- a blank: not offered now
    return {name = name, desc = text[5] or '', goal = u32(r, 12),
            sparks = u32(r, 16), exp = u32(r, 20), cp = u32(r, 24), acc = u32(r, 28)}
end

return roe_dat
