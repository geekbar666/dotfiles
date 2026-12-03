-- Windows-Explorer-style "details" view for yazi (2026-12-01).
-- Square box, column header (Name | Date modified | Type | Size); click a header to sort by it,
-- click it again to flip the order. The date header cycles modified ▼ ▲ → added ▼ ▲ (2026-12-03). Delete this file (and yazi.toml) to get stock yazi back.

local GAP = 2
local COLS = {
	{ key = "name", title = "Name",          sorts = { natural = true, alphabetical = true }, sort = "natural",   rev = false },
	{ key = "date", title = "Date modified", sorts = { mtime = true, btime = true },          sort = "mtime",     rev = true, w = 19 },
	{ key = "type", title = "Type",          sorts = { extension = true },                    sort = "extension", rev = false, w = 14 },
	{ key = "size", title = "Size",          sorts = { size = true },                         sort = "size",      rev = true, w = 9 },
}

-- visible columns for a row of width w: {i, x, w}. When the name would get too narrow,
-- hide Type first, then Date, then Size (like a narrow Explorer window).
local NAME_MIN = 22
local HIDE_ORDER = { 3, 2, 4 }
local function layout(w)
	local shown = { true, true, true, true }
	local function fixed()
		local n = 0
		for i = 2, #COLS do if shown[i] then n = n + COLS[i].w + GAP end end
		return n
	end
	for _, h in ipairs(HIDE_ORDER) do
		if w - fixed() >= NAME_MIN then break end
		shown[h] = false
	end
	local out, x = {}, 0
	for i, c in ipairs(COLS) do
		if shown[i] then
			local cw = i == 1 and math.max(8, w - fixed()) or c.w
			out[#out + 1] = { i = i, x = x, w = cw }
			x = x + cw + GAP
		end
	end
	return out
end

local function fit(s, w, right)
	s = ui.truncate(s, { max = w })
	local pad = string.rep(" ", math.max(0, w - ui.width(s)))
	return right and pad .. s or s .. pad
end

local function ftype(f)
	if f.cha.is_dir then return "File folder" end
	local ext = f.url.ext
	return ext and ext ~= "" and (ext:upper() .. " File") or "File"
end

-- the date column shows "Date added" (birth time: a copy or download gets a new one, a move keeps it) while
-- sorting by it, otherwise "Date modified"
local function by_added(pref) return pref.sort_by == "btime" end
local function fdate(f, added)
	local t = math.floor((added and f.cha.btime or f.cha.mtime) or 0)
	return t == 0 and "" or os.date("%m/%d/%Y %I:%M %p", t)
end

local function fsize(f)
	if f.cha.is_dir then return "" end
	local s = f:size()
	return s and ya.readable_size(s) or ""
end

-- ── Header row (clickable) ───────────────────────────────────────────────
DetailsHeader = { _id = "details-header" }

function DetailsHeader:new(area, tab) return setmetatable({ _area = area, _tab = tab }, { __index = self }) end
function DetailsHeader:reflow() return { self } end

function DetailsHeader:redraw()
	local pref, cols, spans = self._tab.pref, layout(self._area.w - 2), { " " }
	local dim, bright = ui.Style():fg("#808080"), ui.Style():fg("#ffffff"):bold()
	for n, col in ipairs(cols) do
		local c = COLS[col.i]
		local active = c.sorts[pref.sort_by]
		local title = c.key == "date" and by_added(pref) and "Date added" or c.title
		local label = title .. (active and (pref.sort_reverse and " ▼" or " ▲") or "")
		spans[#spans + 1] = ui.Span(fit(label, col.w, c.key == "size")):style(active and bright or dim)
		if n < #cols then spans[#spans + 1] = ui.Span(" │"):style(ui.Style():fg("#4d4d4d")) end
	end
	return { ui.Line(spans):area(self._area) }
end

function DetailsHeader:click(event, up)
	if up or event.is_middle then return end
	local x, cols = event.x - self._area.x - 1, layout(self._area.w - 2)
	for n, col in ipairs(cols) do
		if x < col.x + col.w + GAP or n == #cols then
			local c, pref = COLS[col.i], self._tab.pref
			local sort, rev = c.sort, c.rev
			if c.key == "date" then
				-- cycle: modified newest → oldest, modified oldest → newest, added newest → oldest, added oldest → newest
				local cur, r = pref.sort_by, pref.sort_reverse
				if cur == "mtime" and r then sort, rev = "mtime", false
				elseif cur == "mtime" then sort, rev = "btime", true
				elseif cur == "btime" and r then sort, rev = "btime", false
				else sort, rev = "mtime", true end
			elseif c.sorts[pref.sort_by] then
				rev = not pref.sort_reverse
			end
			ya.emit("sort", { sort, reverse = rev, dir_first = true })
			return
		end
	end
end

function DetailsHeader:scroll(event, step) end
function DetailsHeader:touch(event, step) end

-- ── Rows ────────────────────────────────────────────────────────────────
function Current:redraw()
	local files = self._folder.window
	if #files == 0 then return self:empty() end

	local cols = layout(self._area.w - 2)
	local name_w = cols[1].w + 1
	local added = by_added(self._tab.pref)
	local cell = { date = function(f) return fdate(f, added) end, type = ftype, size = fsize }
	local rows = {}
	for _, f in ipairs(files) do
		local entity = Entity:new(f)
		local name = entity:redraw()
		name:truncate { max = name_w, ellipsis = entity:ellipsis(name_w) }
		local rest = string.rep(" ", math.max(0, name_w - name:width()))
		for n = 2, #cols do
			local c = COLS[cols[n].i]
			rest = rest .. string.rep(" ", GAP) .. fit(cell[c.key](f), cols[n].w, c.key == "size")
		end
		local rest_style = f.is_hovered and entity:style() or ui.Style():fg("#808080")
		rows[#rows + 1] = ui.Line { name, ui.Span(rest .. " "):style(rest_style) }
	end

	return {
		ui.List(rows):area(self._area),
		table.unpack(Dnd:new(self._area):redraw()),
	}
end

-- ── Square box around header + list ─────────────────────────────────────
function Tab:build()
	local box = self._chunks[2]
	local inner = box:pad(ui.Pad(1, 1, 1, 1))
	local head = ui.Rect { x = inner.x, y = inner.y, w = inner.w, h = math.min(1, inner.h) }
	local list = ui.Rect { x = inner.x, y = inner.y + 2, w = inner.w, h = math.max(0, inner.h - 2) }
	self._box, self._sep = box, ui.Rect { x = box.x, y = inner.y + 1, w = box.w, h = 1 }
	self._pbox = self._chunks[3]

	local chunks = { self._chunks[1], list, self._chunks[3] }
	self._children = {
		Parent:new(self._chunks[1], self._tab),
		DetailsHeader:new(head, self._tab),
		Current:new(list, self._tab),
		Preview:new(self._pbox.w > 2 and self._pbox:pad(ui.Pad(1, 1, 1, 2)) or self._pbox, self._tab),
		Markers:new(chunks, self._tab),
	}
end

function Tab:redraw()
	local style = th.mgr.border_style
	local elements = {
		ui.Border(ui.Edge.ALL):area(self._box):type(ui.Border.PLAIN):style(style),
	}
	if self._pbox.w > 2 then
		elements[#elements + 1] = ui.Border(ui.Edge.ALL):area(self._pbox):type(ui.Border.PLAIN):style(style)
			:title(ui.Line(" Preview "):style(ui.Style():fg("#808080")))
	end
	if self._sep.w > 1 then
		local line = "├" .. string.rep("─", self._sep.w - 2) .. "┤"
		elements[#elements + 1] = ui.Line(line):area(self._sep):style(style)
	end
	for _, child in ipairs(self._children) do
		elements = ya.list_merge(elements, ui.redraw(child))
	end
	return elements
end

-- ── Right-click = "Open with" menu at the mouse (~/.local/bin/open-with, fuzzel) ──
local function shq(s) return "'" .. (tostring(s):gsub("'", "'\\''")) .. "'" end

function Entity:click(event, up)
	if up or event.is_middle then return end
	ya.emit("reveal", { self._file.url })
	if event.is_right then
		ya.emit("shell", { "$HOME/.local/bin/open-with " .. shq(self._file.url), orphan = true })
	end
end
