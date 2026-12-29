--[[
    Chronicle: the window's place and size, per character and per logical screen size (the game's
    UI size under `scale ui`), in data/places_<character>.lua. A plain Lua table, like the settings
    (core/settings.lua).

    One file per character, saved through a temp file and a rename (review LIFE-6): six clients logging
    out together each rewrote one shared file in place, and one reading it mid-write wrote back only its
    own entry. The old shared data/places.lua is still read for a character with no file of its own
    yet, and its places are carried into that file on the first save; it is never rewritten.

        places.load(dir, char, sw, sh) -> place | nil, why      why: a file that is there but cannot be opened
        places.save(dir, char, sw, sh, place) -> true | false   false also after such a load or save: the file may be whole, with
                                                                other screens' places in it, so nothing is saved over it until
                                                                a load can open it
]]

local fsave = require('core/fsave')

local places = {}

local LEGACY = 'data/places.lua'

local function file_of(char) return ('data/places_%s.lua'):format(tostring(char):gsub('[^%w_%-]', '_')) end
places.file_of = file_of

local ENOENT = 2               -- the same number on Windows

-- -> the file's table (one that does not parse reads as {}), or nil when there is no file, or nil and why when it cannot be opened
local function read(path)
    local f, msg, code = io.open(path, 'rb')
    if not f then
        msg = tostring(msg)
        if code == ENOENT or (not code and msg:find('No such file', 1, true)) then return nil end
        return nil, msg:match('([^:]*)$'):match('^%s*(.-)%s*$')
    end
    local src = f:read('*a') or ''
    f:close()
    if src:byte(1) == 27 then return {} end        -- compiled Lua: loadstring would run it
    local fn = loadstring(src)
    if not fn then return {} end
    setfenv(fn, {})
    local ok, t = pcall(fn)
    return ok and type(t) == 'table' and t or {}
end

local function key(sw, sh) return ('%dx%d'):format(sw, sh) end

-- this character's places: its own file, else its entry in the old shared file; nil and why when one of them cannot be opened
local function mine(dir, char)
    dir = fsave.data_dir(dir)
    local own, why = read(dir .. file_of(char))
    if own then return own end
    if why then return nil, ('%s (%s)'):format(file_of(char), why) end
    local old
    old, why = read(dir .. LEGACY)
    if why then return nil, ('%s (%s)'):format(LEGACY, why) end
    local c = (old or {})[char]
    local out = {}
    if type(c) == 'table' then for k, v in pairs(c) do out[k] = v end end
    return out
end

local held = {}                 -- [dir .. char] = true: a file of theirs could not be opened

function places.load(dir, char, sw, sh)
    local all, why = mine(dir, char)
    held[dir .. char] = not all or nil
    if not all then return nil, why end
    local p = all[key(sw, sh)]
    if type(p) == 'table' and tonumber(p.x) and tonumber(p.y) and tonumber(p.w) and tonumber(p.h) then return p end
    return nil
end

function places.save(dir, char, sw, sh, p)
    local all = not held[dir .. char] and mine(dir, char)
    if not all then
        held[dir .. char] = true
        return false
    end
    all[key(sw, sh)] = {x = math.floor(p.x), y = math.floor(p.y), w = math.floor(p.w), h = math.floor(p.h)}
    local out = {'-- Chronicle window place and size per screen, for one character (core/places.lua)', 'return {'}
    local ks = {}
    for k in pairs(all) do ks[#ks + 1] = k end
    table.sort(ks)
    for _, k in ipairs(ks) do
        local v = all[k]
        if type(v) == 'table' and tonumber(v.x) and tonumber(v.y) and tonumber(v.w) and tonumber(v.h) then
            out[#out + 1] = ('    [%q] = {x = %d, y = %d, w = %d, h = %d},'):format(k, v.x, v.y, v.w, v.h)
        end
    end
    out[#out + 1] = '}'
    dir = fsave.data_dir(dir)
    fsave.mkdir(dir .. 'data')            -- io.open does not create folders
    return (fsave.write(dir .. file_of(char), table.concat(out, '\n') .. '\n'))
end

return places
