#include "editor/file_dialog.h"

#include <filesystem>
#include <system_error>

// The window's native handle makes the dialog a child of the editor's window.
// These headers pull in the platform's own (windows.h, Xlib), so they come
// last and stay in this file.
#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	define GLFW_EXPOSE_NATIVE_WIN32
#elif defined(__APPLE__)
#	define GLFW_EXPOSE_NATIVE_COCOA
#else
#	define GLFW_EXPOSE_NATIVE_X11
#	define GLFW_EXPOSE_NATIVE_WAYLAND
#endif
#define GLFW_INCLUDE_NONE
#include <nfd_glfw3.h>

namespace fx {

#if defined(__APPLE__)
// file_dialog_mac.mm
void macActivate(void* parentWindow);
Picked macSavePanel(void* parentWindow, const std::string& title, const std::string& accept,
	const std::vector<FileFilter>& filters, const std::string& startDir, const std::string& defaultName, std::string& path);
#endif

namespace {

namespace fs = std::filesystem;

/// The folder a dialog can open in: `dir` or the nearest folder above it
/// that exists. Empty when there is none.
std::string existing(const std::string& dir)
{
	if (dir.empty()) return {};
	std::error_code ec;
	fs::path at = fs::weakly_canonical(fs::path(dir), ec);
	if (ec) at = fs::path(dir);
	while (!at.empty() && !fs::is_directory(at, ec)) {
		const fs::path up = at.parent_path();
		if (up == at) return {};
		at = up;
	}
	return at.string();
}

std::vector<nfdu8filteritem_t> items(const std::vector<FileFilter>& filters)
{
	std::vector<nfdu8filteritem_t> out;
	out.reserve(filters.size());
	for (const FileFilter& f : filters)
		out.push_back({ f.name.c_str(), f.extensions.c_str() });
	return out;
}

nfdwindowhandle_t parentOf(GLFWwindow* window)
{
	nfdwindowhandle_t parent = {};
	if (window) NFD_GetNativeWindowFromGLFWWindow(window, &parent);
	return parent;
}

} // namespace

FileDialogs::~FileDialogs()
{
	if (m_started) NFD_Quit();
}

void FileDialogs::attach(GLFWwindow* window)
{
	m_window = window;
	// started here and not at the first dialog: see the header
	if (m_window) ready();
}

bool FileDialogs::ready()
{
	if (!m_window) {
		m_error = "no window to show a dialog over";
		return false;
	}
#if defined(__APPLE__)
	// every dialog: see macActivate
	if (m_started) macActivate(glfwGetCocoaWindow(m_window));
#endif
	if (m_started) return true;
	if (NFD_Init() != NFD_OKAY) {
		const char* why = NFD_GetError();
		m_error = why ? why : "the system's file dialogs did not start";
		NFD_ClearError();
		return false;
	}
	NFD_SetDisplayPropertiesFromGLFW();	// Wayland needs the display for a child dialog
	m_started = true;
	return true;
}

namespace {

/// Moves a dialog's answer into `path` and names its outcome.
Picked taken(nfdresult_t result, nfdu8char_t* chosen, std::string& path, std::string& error)
{
	if (result == NFD_OKAY && chosen) {
		path = chosen;
		NFD_FreePathU8(chosen);
		return Picked::Yes;
	}
	if (result == NFD_CANCEL) return Picked::Cancelled;
	const char* why = NFD_GetError();
	error = why ? why : "the dialog did not open";
	NFD_ClearError();
	return Picked::Failed;
}

} // namespace

Picked FileDialogs::open(const std::string& title, const std::string& accept, const std::vector<FileFilter>& filters,
	const std::string& startDir, std::string& path)
{
	if (!ready()) return Picked::Failed;
	const std::vector<nfdu8filteritem_t> list = items(filters);
	const std::string dir = existing(startDir);
	nfdopendialogu8args_t args = {};
	args.filterList = list.empty() ? nullptr : list.data();
	args.filterCount = nfdfiltersize_t(list.size());
	args.defaultPath = dir.empty() ? nullptr : dir.c_str();
	args.parentWindow = parentOf(m_window);
	args.title = title.empty() ? nullptr : title.c_str();
	args.acceptLabel = accept.empty() ? nullptr : accept.c_str();
	nfdu8char_t* chosen = nullptr;
	return taken(NFD_OpenDialogU8_With(&chosen, &args), chosen, path, m_error);
}

Picked FileDialogs::save(const std::string& title, const std::string& accept, const std::vector<FileFilter>& filters,
	const std::string& startDir, const std::string& defaultName, std::string& path)
{
	if (!ready()) return Picked::Failed;
	const std::string dir = existing(startDir);
#if defined(__APPLE__)
	return macSavePanel(glfwGetCocoaWindow(m_window), title, accept, filters, dir, defaultName, path);
#else
	const std::vector<nfdu8filteritem_t> list = items(filters);
	nfdsavedialogu8args_t args = {};
	args.filterList = list.empty() ? nullptr : list.data();
	args.filterCount = nfdfiltersize_t(list.size());
	args.defaultPath = dir.empty() ? nullptr : dir.c_str();
	args.defaultName = defaultName.empty() ? nullptr : defaultName.c_str();
	args.parentWindow = parentOf(m_window);
	args.title = title.empty() ? nullptr : title.c_str();
	args.acceptLabel = accept.empty() ? nullptr : accept.c_str();
	nfdu8char_t* chosen = nullptr;
	return taken(NFD_SaveDialogU8_With(&chosen, &args), chosen, path, m_error);
#endif
}

Picked FileDialogs::folder(const std::string& title, const std::string& accept, const std::string& startDir, std::string& path)
{
	if (!ready()) return Picked::Failed;
	const std::string dir = existing(startDir);
	nfdpickfolderu8args_t args = {};
	args.defaultPath = dir.empty() ? nullptr : dir.c_str();
	args.parentWindow = parentOf(m_window);
	args.title = title.empty() ? nullptr : title.c_str();
	args.acceptLabel = accept.empty() ? nullptr : accept.c_str();
	nfdu8char_t* chosen = nullptr;
	return taken(NFD_PickFolderU8_With(&chosen, &args), chosen, path, m_error);
}

} // namespace fx
