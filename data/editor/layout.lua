-- Script half of editor/layout.xml: the editor's context menus.
-- C++ calls Editor.menu(id, items); a chosen item calls fx.menu(id, index),
-- with index counted from 0.
Editor = {
	menuId = "",
}

function Editor.menu(id, items)
	Editor.menuId = id
	ContextMenu.show(items)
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
