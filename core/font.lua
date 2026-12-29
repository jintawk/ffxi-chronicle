--[[
    Chronicle: the font the body text is drawn in: the game's own, or a system (TrueType) font of this PC through the DLL's
    font(). One is open at a time. Headings and window titles are always the game's.

        font.supported(N)                 -- the DLL has system fonts (an older one does not: no Settings row, no command)
        font.use(N, name, size) -> true, old | nil, why       open it (name GAME: none). old: the handle that is no longer used;
                                          -- free it (font.free) once no layer names it. On a failure what was in use stays
        font.next(N, size) -> name        the next font for the Settings row that this PC has, GAME after the last
        font.metrics(N, game) -> table    for ops.set_metrics: `game` itself with the game's font, else a new table
        font.on() font.name() font.size(v)

    Opening a font takes the game's time (a millisecond or two, more the first time), so use, next and a change of the DLL's
    scale while a font is open never run in a packet, mouse or keyboard handler: chronicle.lua does them from prerender.
]]

local font = {}

font.GAME = 'game'
font.OFFER = {'Tahoma', 'Verdana', 'Segoe UI', 'Arial', 'DejaVu Sans', 'Liberation Sans'}
font.MIN, font.MAX, font.DEFAULT = 12, 15, 14           -- Text size: a line of any of them fits the 18 px rows
-- The game font's baseline, when the DLL's metrics() does not give it (base): under a text's y, the top of its 16 px cell,
-- the capitals fill rows 3 to 13 and rest on this
font.BASE = 14

local cur = nil                 -- {h, name, size}
local absent = {}               -- fonts of OFFER this PC does not have: asked once

function font.supported(N)
    return type(N) == 'table' and type(N.font) == 'function' and type(N.font_metrics) == 'function'
        and type(N.font_free) == 'function'
end

function font.on() return cur ~= nil end
function font.name() return cur and cur.name or font.GAME end

-- a Text size that can be used
function font.size(v)
    return math.max(font.MIN, math.min(font.MAX, math.floor((tonumber(v) or font.DEFAULT) + 0.5)))
end

local function usable(m) return type(m) == 'table' and type(m.adv) == 'table' and #m.adv == 96 and type(m.ascent) == 'number' end

function font.use(N, name, size)
    local old = cur and cur.h
    if name:lower() == font.GAME then
        cur = nil
        return true, old
    end
    local ok, h, m = pcall(N.font, name, size)
    if not ok then return nil, tostring(h) end
    if not h then return nil, (tostring(m):gsub('%s*%(Windows.*$', '')) end
    if not usable(m) then
        if h ~= old then font.free(N, h) end
        return nil, "font '" .. name .. "' has no metrics"
    end
    cur = {h = h, name = type(m.name) == 'string' and m.name ~= '' and m.name or name, size = size}
    return true, old ~= h and old or nil
end

function font.free(N, h) if h then pcall(N.font_free, h) end end

function font.next(N, size)
    local at = 0
    for i, n in ipairs(font.OFFER) do if cur and n:lower() == cur.name:lower() then at = i end end
    if cur and at == 0 then return font.GAME end        -- one chosen by name: back to the first
    for i = at + 1, #font.OFFER do
        local n = font.OFFER[i]
        if not absent[n] then
            local ok, h
            if type(N.font_have) == 'function' then     -- asks without opening it
                ok, h = pcall(N.font_have, n)
            else
                ok, h = pcall(N.font, n, size)          -- open now, and font.use gets the same handle
            end
            if ok and h then return n end
            absent[n] = true
        end
    end
    return font.GAME
end

-- The advances are whole pixels of the screen, so at a Size other than 1 they are fractions here. Kept to 1/256 they add up to
-- the same number in any order, and a text measured in two ways still fits the room made for it.
function font.metrics(N, game)
    if not cur then return game end
    local ok, m = pcall(N.font_metrics, cur.h)
    if not (ok and usable(m)) then return nil end
    local moji = {}
    for i = 1, 96 do moji[i] = math.floor(m.adv[i] * 256 + 0.5) / 256 end
    return {moji = moji, title = game.title, wtitle = game.wtitle, from_game = game.from_game, title_font = game.title_font,
            system = true, face = cur.h, dy = (tonumber(game.base) or font.BASE) - m.ascent}
end

return font
