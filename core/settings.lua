--[[
    Chronicle: the settings, one file per character: data/settings_<character>.lua, a flat table of numbers, booleans and
    short strings.

        settings.load(dir, char, defaults) -> values, why, held
            a new table with every key of `defaults`. A value of another type (or a number that is not finite) falls back to its
            default, and a key the defaults do not have is dropped. why: the file that could not be read (the values are then the
            defaults), else nil. held: that file is the character's own and could not be opened, so it may be whole. It never throws
            and never writes over a file it could not read.
        settings.save(dir, char, values, defaults) -> true | false

    Not Windower's config library: its parse() builds every character's section from the values in use, so a reload gave one
    character's settings to the others, and its one file was rewritten in place by every client. A character with no file of its own
    yet takes its values from the library's old data/settings.xml (the global section, then the character's own over it) and gets
    its file at once, so that happens once. The old file is only ever read.
]]

local fsave = require('core/fsave')

local settings = {}

local LEGACY = 'data/settings.xml'

local function file_of(char) return ('data/settings_%s.lua'):format(tostring(char):gsub('[^%w_%-]', '_')) end
settings.file_of = file_of

local function valid(v, default)
    if type(v) ~= type(default) then return false end
    return type(v) ~= 'number' or (v == v and v ~= math.huge and v ~= -math.huge)
end

-- defaults, with the values of `over` that are valid
local function merged(defaults, over)
    local out = {}
    for k, d in pairs(defaults) do
        if valid(over[k], d) then out[k] = over[k] else out[k] = d end
    end
    return out
end

local ENOENT = 2               -- the same number on Windows

-- -> the file's text (one that cannot be read is ''), or nil when there is no file, or nil and why when it cannot be opened
local function slurp(path)
    local f, msg, code = io.open(path, 'rb')
    if not f then
        msg = tostring(msg)
        if code == ENOENT or (not code and msg:find('No such file', 1, true)) then return nil end
        return nil, msg:match('([^:]*)$'):match('^%s*(.-)%s*$')
    end
    local s = f:read('*a')
    f:close()
    return s or ''
end

-- -> the file's table, or nil when it does not parse, and why when there is more to say
local function parse_own(src)
    if src:byte(1) == 27 then return nil, 'compiled Lua' end       -- loadstring would run it
    local fn = loadstring(src)
    if not fn then return nil end
    setfenv(fn, {})
    local ok, t = pcall(fn)
    return ok and type(t) == 'table' and t or nil
end

local ENTITY = {lt = '<', gt = '>', quot = '"', apos = "'", amp = '&'}

-- The old file: <settings>, a section per character, <key>value</key> in each. -> {section = {key = text}} (names in lower case), or
-- nil when it is not whole. A key with elements of its own (version 1 kept a few) is skipped with everything in it.
local function parse_legacy(src)
    src = src:gsub('<!%-%-.-%-%->', ''):gsub('<%?.-%?>', '')
    local out, stack, pos, whole = {}, {}, 1, false
    while true do
        local s, e, close, name, rest = src:find('<(/?)([%w_:%.%-]+)([^<>]*)>', pos)
        local text = src:sub(pos, (s or 0) - 1)
        if text:find('<', 1, true) then return nil end
        if not s then break end
        name = name:lower()
        if close == '' then
            if whole or (#stack == 0 and name ~= 'settings') then return nil end
            if #stack > 0 then stack[#stack].leaf = false end
            stack[#stack + 1] = {name = name, leaf = true}
            if #stack == 2 then out[name] = out[name] or {} end
        end
        if close == '/' or rest:sub(-1) == '/' then
            local top = stack[#stack]
            if not top or top.name ~= name then return nil end
            if #stack == 3 and top.leaf then
                local v = close == '/' and text:match('^%s*(.-)%s*$') or ''
                out[stack[2].name][name] = v:gsub('&(%a+);', ENTITY)
            end
            stack[#stack] = nil
            whole = #stack == 0
        end
        pos = e + 1
    end
    return whole and out or nil
end

-- a value of the old file, as the type of its default (nil: it is not one)
local function coerce(s, default)
    if type(default) == 'number' then return tonumber(s) end
    if type(default) == 'boolean' then
        s = s:lower()
        if s == 'true' then return true elseif s == 'false' then return false end
        return nil
    end
    return s
end

function settings.load(dir, char, defaults)
    dir = fsave.data_dir(dir)
    local function named(file, why) return why and ('%s (%s)'):format(file, why) or file end
    local src, why = slurp(dir .. file_of(char))
    if src then
        local own, bad = parse_own(src)
        return merged(defaults, own or {}), not own and named(file_of(char), bad) or nil
    end
    -- there, but not to be opened now: no import over it
    if why then return merged(defaults, {}), named(file_of(char), why), true end
    src, why = slurp(dir .. LEGACY)
    if not src then return merged(defaults, {}), why and named(LEGACY, why) or nil end
    local old = parse_legacy(src)
    -- not whole (an older version may be writing it now): no file is made of it, so the next login reads it again
    if not old then return merged(defaults, {}), LEGACY end
    local values = merged(defaults, {})
    for _, section in ipairs({'global', tostring(char):lower()}) do
        for k, d in pairs(defaults) do
            local s = old[section] and old[section][k]
            local v = s and coerce(s, d)
            if valid(v, d) then values[k] = v end
        end
    end
    settings.save(dir, char, values, defaults)
    return values
end

local function literal(v)
    if type(v) == 'string' then return ('%q'):format(v) end
    local s = tostring(v)
    if type(v) == 'number' and tonumber(s) ~= v then s = ('%.17g'):format(v) end
    return s
end

function settings.save(dir, char, values, defaults)
    values = merged(defaults, values)
    local ks = {}
    for k in pairs(defaults) do ks[#ks + 1] = k end
    table.sort(ks)
    local out = {'-- Chronicle settings, for one character (core/settings.lua)', 'return {'}
    for _, k in ipairs(ks) do out[#out + 1] = ('    [%q] = %s,'):format(k, literal(values[k])) end
    out[#out + 1] = '}'
    dir = fsave.data_dir(dir)
    fsave.mkdir(dir .. 'data')            -- io.open does not create folders
    return (fsave.write(dir .. file_of(char), table.concat(out, '\n') .. '\n'))
end

return settings
