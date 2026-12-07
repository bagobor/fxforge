#pragma once

// What a client may ask of an open editor window: read its state, drive the
// view and see it, edit the document through its own undo history, and save.
// Works on
// the Document and a small host, with no window or GPU of its own.

#include "editor/editor_state.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace fx {

/// Where a client wants a window to look from: the parts it names.
struct CameraMove {
	std::optional<std::array<float, 3>> target;
	std::optional<float> distance, yaw, pitch;	///< angles in degrees
};

/// The editor, as the requests see it.
struct LiveHost {
	virtual ~LiveHost() = default;
	virtual Document& doc() = 0;
	/// "D1", and a new one on every open or new, so that a request cannot
	/// land in a document its sender never saw.
	virtual std::string documentId() const = 0;
	virtual float time() const = 0;
	virtual bool playing() const = 0;
	virtual void seek(float t) = 0;	///< pauses
	virtual void setPlaying(bool on) = 0;
	virtual std::vector<uint32_t> viewSolo() const = 0;
	virtual void setViewSolo(std::vector<uint32_t> ids) = 0;
	virtual nlohmann::json camera() const = 0;
	/// Within the limits the mouse has; the rest of the camera stays.
	virtual void moveCamera(const CameraMove& move) = 0;
	/// A drag, a text field or an open list: nothing may change under it.
	virtual bool editing() const = 0;
	/// The window has the keyboard, or is run by a script that stands for it.
	virtual bool focused() const = 0;
	/// Ends a text field, keeping its value, and closes a list. A drag goes on.
	virtual void endField() = 0;
	virtual bool save(std::string& error) = 0;
	/// Draws the viewport as it stands, without its overlay, into a PNG file.
	/// False, with `error`, when nothing can be drawn.
	virtual bool snapshot(std::string& image, uint32_t& width, uint32_t& height, std::string& error) = 0;
};

/// Answers one request, { "method", "params" }, with { "ok": true, "result" }
/// or { "ok": false, "error": { "code", "message", "revision"? } }.
nlohmann::json handleLive(LiveHost& host, const std::string& session, const nlohmann::json& request);

} // namespace fx
