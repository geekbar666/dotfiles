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

-- ── Picker buttons (2026-12-10) ─────────────────────────────────────────
-- Only when yazi runs as the file picker (yazi-picker.sh sets YAZI_PICK_MODE=file|dir|save and
-- YAZI_PICK_OUT=<chooser file>). Clickable buttons on the bottom edge of the box:
--   file: [ Open ] = marked files, else the highlighted file (a highlighted folder is entered)
--         [ Choose this folder ] = the folder you're in
--   dir:  [ Choose selected ] = marked/highlighted folder   [ Choose this folder ] = the folder you're in
--   save: [ Save here ] = save with the suggested name in the folder you're in
-- Delete this block (and the PickerBar line in Tab:build) to remove them.
local PICK_MODE, PICK_OUT = os.getenv("YAZI_PICK_MODE"), os.getenv("YAZI_PICK_OUT")
local PICK_SAVE = os.getenv("YAZI_PICK_SAVE") -- save mode: the placeholder file the portal made

local function pick_write(paths)
	local f = io.open(PICK_OUT, "w")
	if not f then return ya.notify { title = "Picker", content = "can't write " .. PICK_OUT, timeout = 4, level = "error" } end
	f:write(table.concat(paths, "\n") .. "\n")
	f:close()
	ya.emit("quit", {})
end

local function pick_targets()
	local t = {}
	for _, u in pairs(cx.active.selected) do t[#t + 1] = tostring(u) end
	local h = cx.active.current.hovered
	if #t == 0 and h then t[1] = tostring(h.url) end
	return t, h
end

local PICK_ACTIONS = {
	open = function()
		local t, h = pick_targets()
		if #cx.active.selected == 0 and h and h.cha.is_dir then return ya.emit("enter", {}) end
		if #t > 0 then pick_write(t) end
	end,
	sel = function()
		local h = cx.active.current.hovered
		local t = pick_targets()
		if #cx.active.selected == 0 and not (h and h.cha.is_dir) then t = { tostring(cx.active.current.cwd) } end
		pick_write(t)
	end,
	cwd = function() pick_write { tostring(cx.active.current.cwd) } end,
	save = function()
		local cwd = tostring(cx.active.current.cwd)
		local name = PICK_SAVE:match("[^/]+$")
		local dest = cwd .. "/" .. name
		if dest ~= PICK_SAVE then
			local stem, ext = name:match("^(.+)(%.[^.]+)$")
			stem, ext = stem or name, stem and ext or ""
			local i = 1
			while io.open(dest, "r") do dest, i = cwd .. "/" .. stem .. "_" .. i .. ext, i + 1 end
			local ok = os.rename(PICK_SAVE, dest)
			if not ok then -- other filesystem: make a new placeholder instead
				local f = io.open(dest, "w")
				if not f then return ya.notify { title = "Picker", content = "can't save in " .. cwd, timeout = 4, level = "error" } end
				f:close()
			end
		end
		pick_write { dest }
	end,
	cancel = function() ya.emit("quit", {}) end,
}

local PICK_BUTTONS = ({
	file = { { "Cancel", "cancel" }, { "Choose this folder", "cwd" }, { "Open", "open", true } },
	dir  = { { "Cancel", "cancel" }, { "Choose selected", "sel" }, { "Choose this folder", "cwd", true } },
	save = { { "Cancel", "cancel" }, { "Save here", "save", true } },
})[PICK_MODE or ""]

PickerBar = { _id = "picker-bar" }
function PickerBar:new(area, tab) return setmetatable({ _area = area, _tab = tab }, { __index = self }) end
function PickerBar:reflow() return { self } end

-- buttons right-aligned on the row, one space apart: { x, w, action, primary, label }
function PickerBar:layout()
	local out, x = {}, self._area.x + self._area.w - 1
	for i = #PICK_BUTTONS, 1, -1 do
		local b = PICK_BUTTONS[i]
		local label = " " .. b[1] .. " "
		local w = ui.width(label)
		x = x - w
		if x < self._area.x + 1 then break end
		table.insert(out, 1, { x = x, w = w, action = b[2], primary = b[3], label = label })
		x = x - 1
	end
	return out
end

function PickerBar:redraw()
	local out = {}
	for _, b in ipairs(self:layout()) do
		local st = b.primary and ui.Style():fg("#000000"):bg("#ffffff"):bold() or ui.Style():fg("#ffffff"):bg("#3a3a3a")
		out[#out + 1] = ui.Line(ui.Span(b.label):style(st)):area(ui.Rect { x = b.x, y = self._area.y, w = b.w, h = 1 })
	end
	return out
end

function PickerBar:click(event, up)
	if up or event.is_middle or event.is_right then return end
	for _, b in ipairs(self:layout()) do
		if event.x >= b.x and event.x < b.x + b.w then return PICK_ACTIONS[b.action]() end
	end
end
function PickerBar:scroll(event, step) end
function PickerBar:touch(event, step) end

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
	if PICK_BUTTONS and PICK_OUT and box.h > 2 then
		local row = ui.Rect { x = box.x + 1, y = box.y + box.h - 1, w = math.max(0, box.w - 2), h = 1 }
		self._children[#self._children + 1] = PickerBar:new(row, self._tab)
	end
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
