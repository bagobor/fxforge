// FileDialogs in the browser build: a page has no system file dialogs. The
// editor never asks for one there (its dialogs are off, so the in-window
// menus take over); every call fails all the same, saying why.

#include "editor/file_dialog.h"

namespace fx {

namespace {
const char* kNoDialogs = "a browser has no file dialogs";
}

FileDialogs::~FileDialogs() = default;

void FileDialogs::attach(GLFWwindow* window) { m_window = window; }

bool FileDialogs::ready()
{
	m_error = kNoDialogs;
	return false;
}

Picked FileDialogs::open(const std::string&, const std::string&, const std::vector<FileFilter>&, const std::string&, std::string&)
{
	ready();
	return Picked::Failed;
}

Picked FileDialogs::save(const std::string&, const std::string&, const std::vector<FileFilter>&, const std::string&,
	const std::string&, std::string&)
{
	ready();
	return Picked::Failed;
}

Picked FileDialogs::folder(const std::string&, const std::string&, const std::string&, std::string&)
{
	ready();
	return Picked::Failed;
}

} // namespace fx
