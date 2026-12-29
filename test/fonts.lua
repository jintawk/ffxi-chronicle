--[[
    test/fonts.lua - made-up system fonts for the tests, so none depends on what this PC has installed.

        local F = dofile('test/fonts.lua')
        F.NARROW, F.WIDE          96 advances each (0x20-0x7F) of a 15 px font: about as narrow as Arial, about as wide as Verdana
        F.GAME                    a metrics table standing in for the game's fonts (the built-in body widths, a made-up title font)
        F.adv(px15, size, f)      those at another size and scale: whole pixels of the screen, in Lua units, as the DLL gives them
        F.fake({Name = px15})     for test/harness.lua's opts.fake.fonts: the fonts this PC "has"
        F.metrics(px15, size, game)   the metrics table of core/font.lua, without a face: laid out with the font's widths, written as T
        F.overlaps(text, w, widths_of) -> a list of what is wrong in a layer's text: text over text, or outside 0..w
]]

local F = {}

F.NARROW = {4, 4, 5, 8, 8, 13, 10, 3, 5, 5, 6, 9, 4, 5, 4, 4, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 4, 4, 9, 9, 9, 8, 15, 10, 10, 11, 11, 10,
    9, 12, 11, 4, 8, 10, 8, 13, 11, 12, 10, 12, 11, 10, 9, 11, 10, 14, 10, 10, 9, 4, 4, 4, 7, 8, 5, 8, 8, 8, 8, 8, 4, 8, 8, 3, 3, 8,
    3, 13, 8, 8, 8, 8, 5, 8, 4, 8, 8, 11, 8, 8, 8, 5, 4, 5, 9, 8}
F.WIDE = {5, 6, 7, 13, 10, 16, 12, 4, 7, 7, 10, 13, 6, 7, 6, 7, 10, 10, 10, 10, 10, 10, 10, 10, 10, 10, 7, 7, 13, 13, 13, 8, 15, 11, 11, 11,
    12, 10, 9, 12, 12, 7, 7, 11, 9, 13, 12, 12, 10, 12, 11, 11, 10, 11, 11, 15, 11, 10, 11, 7, 7, 7, 13, 10, 10, 10, 10, 8, 10, 9, 6, 10,
    10, 4, 6, 9, 4, 15, 10, 10, 10, 10, 7, 8, 6, 10, 9, 13, 9, 9, 8, 10, 7, 10, 13, 10}

do
    local title = {}
    for i = 1, 95 do title[i] = {7 + i % 5, 14, 1} end
    F.GAME = {title = title, from_game = false, title_font = true,
        moji = {7, 7, 7, 10, 8, 13, 11, 5, 8, 8, 9, 9, 5, 8, 5, 7, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 5, 5, 9, 9, 9, 9, 11, 11, 11, 10, 10, 10,
            9, 11, 10, 6, 9, 11, 10, 12, 10, 11, 10, 12, 11, 10, 10, 10, 11, 14, 11, 11, 11, 8, 8, 8, 9, 9, 7, 9, 9, 9, 9, 9, 7, 9, 9, 5,
            6, 9, 5, 12, 9, 10, 9, 9, 6, 8, 7, 9, 9, 11, 9, 9, 8, 7, 6, 7, 12, 7}}
end

function F.adv(px15, size, f)
    f = f or 1
    local out = {}
    for i = 1, 96 do out[i] = math.floor(px15[i] * size / 15 * f + 0.5) / f end
    return out
end

function F.fake(list)
    local out = {}
    for name, px15 in pairs(list) do out[name:lower()] = {name = name, px15 = px15} end
    return out
end

function F.metrics(px15, size, game)
    local moji = F.adv(px15, size)
    return {system = true, moji = moji, title = game and game.title, wtitle = game and game.wtitle}
end

-- a layer's body text and titles as boxes; ops: the loaded ui/ops, for the widths in use
function F.boxes(text, ops)
    local out = {}
    for l in text:gmatch('[^\n]+') do
        local x, y, s = l:match('^T\t([%-%d%.]+)\t([%-%d%.]+)\t%x+\t(.*)$')
        if not x then x, y, s = l:match('^F\t%d+\t([%-%d%.]+)\t([%-%d%.]+)\t%x+\t%d\t(.*)$') end
        if x then
            out[#out + 1] = {x0 = tonumber(x), y = tonumber(y), x1 = tonumber(x) + ops.text_w(s), h = 16, s = s}
        else
            local px
            x, y, px, s = l:match('^H\t([%-%d%.]+)\t([%-%d%.]+)\t([%d%.]+)\t%x+\t(.*)$')
            if x then out[#out + 1] = {x0 = tonumber(x), y = tonumber(y), x1 = tonumber(x) + ops.title_w(s, tonumber(px)), h = tonumber(px), s = s} end
        end
    end
    return out
end

function F.overlaps(text, w, ops)
    local bad, B = {}, F.boxes(text, ops)
    table.sort(B, function(a, b) return a.y < b.y end)
    for i, a in ipairs(B) do
        if a.x0 < 0 or a.x1 > w + 1 then bad[#bad + 1] = ('"%s" at %.0f to %.0f of %d'):format(a.s, a.x0, a.x1, w) end
        for k = i + 1, #B do
            local b = B[k]
            if b.y >= a.y + a.h - 2 then break end
            -- the last letter's own space may touch what follows
            if a.x0 < b.x1 - 1 and b.x0 < a.x1 - 1 and not (a.s:find('^%s*$') or b.s:find('^%s*$')) then
                bad[#bad + 1] = ('"%s" over "%s" by %.0f'):format(a.s, b.s, math.min(a.x1, b.x1) - math.max(a.x0, b.x0))
            end
        end
    end
    return bad
end

return F
