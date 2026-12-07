#pragma once

// The open document: the effect, its file, what is selected, the shared
// time axis of the timeline and curve views, and undo history.
//
// Undo works on snapshots: commit() compares the effect with the last
// committed state and, when they differ, pushes that state. The app commits
// whenever no drag is in progress, so one drag is one undo step.

#include "core/effect.h"
#include "core/properties.h"

#include <functional>
#include <string>
#include <vector>

namespace fx {

struct Selection {
	uint32_t track = 0;		///< 0 = none (the effect itself)
	std::vector<uint32_t> marked;	///< other tracks selected along with it
	std::string prop;		///< property id shown in the curve view
	int key = -1;			///< key of that property's curve
	int event = -1;			///< event of an event track
	int stage = -1;			///< stage of the effect, with no track selected
};

/// Maps effect time to x in the timeline and curve views.
struct TimeView {
	float t0 = -0.1f;			///< time at the left edge of the content
	float pxPerSec = 160.f;

	float toX(float t, float contentX0) const { return contentX0 + (t - t0) * pxPerSec; }
	float toTime(float x, float contentX0) const { return t0 + (x - contentX0) / pxPerSec; }
	/// Zooms by `steps` keeping time at x fixed.
	void zoom(float steps, float x, float contentX0);
};

class Document {
public:
	Effect effect;
	std::string path;		///< "" until saved
	Selection sel;
	TimeView view;
	float normTime = 0.5f;	///< probe for curves over particle age
	std::vector<Property> props;	///< of the selected track, or of the effect

	void reset(Effect e, const std::string& file);
	bool load(const std::string& file, std::string& error);
	bool save(const std::string& file, std::string& error);

	/// Records an undo step if the effect changed since the last commit.
	void commit();
	/// Applies `change` to the effect and to every state undo and redo can
	/// go back to, with no undo step of its own. For changes that must hold
	/// for the whole history, such as file names rewritten for a new folder.
	void rewrite(const std::function<void(Effect&)>& change);
	/// The effect as it is now was written to `file`.
	void markSaved(const std::string& file);
	bool undo();
	bool redo();
	/// Counts the changes to the effect: committed edits, undo, redo and
	/// rewrite. Starts at 1 for each document, so a client can say which
	/// state its edit was meant for.
	uint64_t revision() const { return m_revision; }
	/// Runs `change` on a copy of the effect and, if it returns true, takes
	/// the copy as one undo step called `label`. A false return leaves the
	/// effect as it was and gives `error`.
	bool apply(const std::string& label, const std::function<bool(Effect&, std::string& error)>& change, std::string& error);
	/// What the next undo or redo takes back; "" for edits made by hand.
	std::string undoLabel() const { return m_undo.empty() ? std::string() : m_undo.back().label; }
	std::string redoLabel() const { return m_redo.empty() ? std::string() : m_redo.back().label; }
	bool canUndo() const { return !m_undo.empty(); }
	bool canRedo() const { return !m_redo.empty(); }
	bool dirty() const { return m_snapshot != m_saved; }

	Track* track() { return effect.find(sel.track); }
	/// Selects one track, dropping any marks.
	void select(uint32_t trackId);
	/// The selected track, then the marked ones.
	std::vector<uint32_t> selected() const;
	void selectTracks(const std::vector<uint32_t>& ids);
	/// Adds a track to the selection or takes it out.
	void toggleMark(uint32_t id);
	/// Rebuilds props; keeps the selection valid. Call after structural edits
	/// and once a frame.
	void refresh();
	const Property* prop() const { return findProperty(props, sel.prop); }

	/// The time a property's curve is read at, for the current effect time.
	float propTime(const Property& p, float effectTime);

private:
	/// A state to go back (or forward) to, and the name of the change
	/// between it and its neighbour.
	struct Step {
		std::string snapshot, label;
	};
	void record(const std::string& label);
	void restore(const std::string& snapshot);

	std::string m_snapshot;	///< last committed state
	std::string m_saved;	///< state on disk
	std::vector<Step> m_undo, m_redo;
	uint64_t m_revision = 1;
};

} // namespace fx
