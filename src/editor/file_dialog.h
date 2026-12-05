#pragma once

// The system's own file dialogs, through nativefiledialog-extended: the
// panels every other app on the machine shows, with its places, search and
// recent folders. A dialog blocks until it is closed, so the app opens one
// from its frame loop and never from inside an input callback.

#include <string>
#include <vector>

struct GLFWwindow;

namespace fx {

/// One line of a dialog's file type list: "Images", "png,jpg".
struct FileFilter {
	std::string name;
	std::string extensions;	///< comma separated, no dots
};

enum class Picked {
	Yes,		///< `path` holds the choice
	Cancelled,	///< the user closed the dialog
	Failed		///< no dialog could open: see FileDialogs::error()
};

class FileDialogs {
public:
	FileDialogs() = default;
	~FileDialogs();
	FileDialogs(const FileDialogs&) = delete;
	FileDialogs& operator=(const FileDialogs&) = delete;

	/// Dialogs open over this window. Until this is called every dialog fails.
	/// Call it before anything else on this thread starts COM (the sound
	/// library does): Windows shows its file dialogs only on a thread in
	/// COM's single-threaded mode, and the first one to start COM on a
	/// thread picks the mode. A dialog opened in the other mode hangs.
	void attach(GLFWwindow* window);

	/// `accept` is the word on the button that takes the choice ("Open",
	/// "Save", "Export"): the system's own word for a folder is "Open",
	/// which reads wrong where the folder is written to. `startDir` is where
	/// the dialog opens; a folder that does not exist yet gives its nearest
	/// one that does, and "" leaves it to the system.
	Picked open(const std::string& title, const std::string& accept, const std::vector<FileFilter>& filters,
		const std::string& startDir, std::string& path);
	Picked save(const std::string& title, const std::string& accept, const std::vector<FileFilter>& filters,
		const std::string& startDir, const std::string& defaultName, std::string& path);
	Picked folder(const std::string& title, const std::string& accept, const std::string& startDir, std::string& path);

	const std::string& error() const { return m_error; }

private:
	bool ready();

	GLFWwindow* m_window = nullptr;
	bool m_started = false;
	std::string m_error;
};

} // namespace fx
