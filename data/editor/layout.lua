-- Script half of editor/layout.xml: the editor's context menus.
-- C++ calls Editor.menu(id, items); a chosen item calls fx.menu(id, index),
-- with index counted from 0.
Editor = {
	menuId = "",
}

-- With `anchor` (x, top, bottom, width of a field) the menu is that field's
-- drop-down list: under it and as wide, or over it when there is no room below.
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
	local x, y = area.position.x, area.position.y
	local width = area.width
	if anchor then
		x = anchor.x
		width = math.max(width, anchor.width)
		y = anchor.bottom + 2
		if y + area.height > root.height - 8 then y = anchor.top - area.height - 2 end
	end
	-- a menu at the mouse or under a field can run past the right or bottom
	-- edge: slide it back inside the window
	x = math.max(0, math.min(x, root.width - 8 - width))
	y = math.max(0, math.min(y, root.height - 8 - area.height))
	gui.menu.area = Rect(Point(x, y), Size(width, area.height))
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
