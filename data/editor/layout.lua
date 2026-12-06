-- Script half of editor/layout.xml: the editor's context menus.
-- C++ calls Editor.menu(id, items); a chosen item calls fx.menu(id, index),
-- with index counted from 0.
Editor = {
	menuId = "",
}

-- With `anchor` (x, top, bottom, width of a field) the menu is that field's
-- drop-down list: under it and as wide, or over it when there is more room
-- there. A list taller than the room it gets scrolls (wheel, arrows).
function Editor.menu(id, items, anchor)
	Editor.menuId = id
	-- The library's menu wears its light skin. Here it gets the editor's dark
	-- theme: the skin's images are near white, so the back colour tints them,
	-- and the items carry the editor's text colours.
	local menu = gui.menu
	menu:clear()
	menu.backcolor = Color(0.24, 0.25, 0.285, 1)
	for _, text in ipairs(items) do
		local item = MenuItem()
		item.text = text
		item.col = Color(0.86, 0.87, 0.9, 1)
		item.selcol = Color(1, 1, 1, 1)
		menu:addItem(item)
	end
	menu:show(Point(0, 0))
	local area = gui.menu.area
	local root = gui.root.area
	local margin = 8
	local x, y = area.position.x, area.position.y
	local width, height = area.width, area.height
	-- the room the list may take, top and bottom
	local top, bottom = margin, root.height - margin
	local above = false
	if anchor then
		x = anchor.x
		width = math.max(width, anchor.width)
		local below = bottom - (anchor.bottom + 2)
		local over = (anchor.top - 2) - top
		above = height > below and over > below
		if above then bottom = anchor.top - 2 else top = anchor.bottom + 2 end
	end
	-- whole items only: the menu scrolls through the rest. A room shorter
	-- than one item (a tiny window) gets the menu cut to it, not overrun.
	local room = math.max(1, bottom - top)
	if height > room then
		local row = menu.rowHeight
		height = room >= row and math.floor(room / row) * row or room
	end
	if anchor then
		y = above and bottom - height or top
	end
	-- a menu at the mouse or under a field can run past the right or bottom
	-- edge: slide it back inside the window
	x = math.max(0, math.min(x, root.width - margin - width))
	y = math.max(0, math.min(y, root.height - margin - height))
	gui.menu.area = Rect(Point(x, y), Size(width, height))
	gui.menu:addScriptEventHandler("On_MenuClicked", "Editor.onMenu()")
end

function Editor.onMenu()
	local args = to_menuargs(eventArgs)
	if args.mstate == EventArgs.Up then
		gui.menu:hide()
		fx.menu(Editor.menuId, args.id)
	end
	args.handled = true
end
