-- Enter: go into folders, open files (2026-12-01)
local hovered_is_dir = ya.sync(function()
	local h = cx.active.current.hovered
	return h and h.cha.is_dir
end)

return {
	entry = function()
		ya.emit(hovered_is_dir() and "enter" or "open", {})
	end,
}
