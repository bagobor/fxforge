-- Script half of editor/layout.xml: the editor's context menus.
-- C++ calls Editor.menu(id, items); a chosen item calls fx.menu(id, index),
-- with index counted from 0.
Editor = {
	menuId = "",
}

function Editor.menu(id, items)
	Editor.menuId = id
	ContextMenu.show(items)
	-- the menu opens at the mouse: slide it back inside the window when it
	-- would run past the right or bottom edge
	local area = gui.menu.area
	local root = gui.root.area
	local dx = math.min(0, root.width - 8 - (area.position.x + area.width))
	local dy = math.min(0, root.height - 8 - (area.position.y + area.height))
	if dx < 0 or dy < 0 then
		local x = math.max(0, area.position.x + dx)
		local y = math.max(0, area.position.y + dy)
		gui.menu.area = Rect(Point(x, y), area.size)
	end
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
