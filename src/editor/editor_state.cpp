#include "editor/editor_state.h"

#include "core/serialize.h"

#include <algorithm>
#include <cmath>

namespace fx {

void TimeView::zoom(float steps, float x, float contentX0)
{
	const float t = toTime(x, contentX0);
	pxPerSec = std::clamp(pxPerSec * std::pow(1.15f, steps), 10.f, 4000.f);
	t0 = t - (x - contentX0) / pxPerSec;
}

void Document::reset(Effect e, const std::string& file)
{
	effect = std::move(e);
	path = file;
	sel = {};
	m_undo.clear();
	m_redo.clear();
	m_revision = 1;
	m_snapshot = saveEffectString(effect);
	// a new effect starts clean too: nothing is lost by leaving it untouched
	m_saved = m_snapshot;
	if (!effect.tracks.empty())
		sel.track = effect.tracks.front().id;
	refresh();
}

bool Document::load(const std::string& file, std::string& error)
{
	Effect e;
	if (!loadEffect(file, e, error))
		return false;
	reset(std::move(e), file);
	return true;
}

bool Document::save(const std::string& file, std::string& error)
{
	// settle first (stages edited out of order), so the file holds the state
	// that is then marked saved
	commit();
	if (!saveEffect(file, effect, error))
		return false;
	markSaved(file);
	return true;
}

void Document::markSaved(const std::string& file)
{
	path = file;
	commit();
	m_saved = m_snapshot;
}

void Document::rewrite(const std::function<void(Effect&)>& change)
{
	commit();
	auto rewriteState = [&](std::string& snapshot) {
		Effect e;
		std::string error;
		if (!loadEffectString(snapshot, e, error))
			return;
		change(e);
		snapshot = saveEffectString(e);
	};
	for (Step& s : m_undo) rewriteState(s.snapshot);
	for (Step& s : m_redo) rewriteState(s.snapshot);
	change(effect);
	m_snapshot = saveEffectString(effect);
	++m_revision;
	refresh();
}

void Document::commit()
{
	record({});
}

bool Document::apply(const std::string& label, const std::function<bool(Effect&, std::string& error)>& change, std::string& error)
{
	commit();	// an edit made by hand keeps its own step
	Effect copy = effect;
	if (!change(copy, error))
		return false;
	effect = std::move(copy);
	refresh();	// the properties point into the effect just replaced
	record(label);
	return true;
}

void Document::record(const std::string& label)
{
	// Stage starts edited out of order (in the inspector) settle here, when
	// no edit is in progress.
	// So do stages left on top of each other or past a shortened effect.
	if (!effect.settled()) {
		effect.settle(&sel.stage);
		refresh();
	}
	std::string now = saveEffectString(effect);
	if (now == m_snapshot)
		return;
	m_undo.push_back({ std::move(m_snapshot), label });
	if (m_undo.size() > 200)
		m_undo.erase(m_undo.begin());
	m_redo.clear();
	m_snapshot = std::move(now);
	++m_revision;
}

void Document::restore(const std::string& snapshot)
{
	Effect e;
	std::string error;
	if (loadEffectString(snapshot, e, error))
		effect = std::move(e);
	m_snapshot = snapshot;
	refresh();
}

bool Document::undo()
{
	commit();
	if (m_undo.empty())
		return false;
	const Step s = std::move(m_undo.back());
	m_undo.pop_back();
	m_redo.push_back({ m_snapshot, s.label });
	restore(s.snapshot);
	++m_revision;
	return true;
}

bool Document::redo()
{
	if (m_redo.empty())
		return false;
	const Step s = std::move(m_redo.back());
	m_redo.pop_back();
	m_undo.push_back({ m_snapshot, s.label });
	restore(s.snapshot);
	++m_revision;
	return true;
}

std::vector<uint32_t> Document::selected() const
{
	std::vector<uint32_t> out;
	if (sel.track) out.push_back(sel.track);
	out.insert(out.end(), sel.marked.begin(), sel.marked.end());
	return out;
}

void Document::selectTracks(const std::vector<uint32_t>& ids)
{
	select(ids.empty() ? 0 : ids.front());
	for (uint32_t id : ids)
		if (id != sel.track && effect.find(id) && std::find(sel.marked.begin(), sel.marked.end(), id) == sel.marked.end())
			sel.marked.push_back(id);
}

void Document::toggleMark(uint32_t id)
{
	std::vector<uint32_t> ids = selected();
	if (auto it = std::find(ids.begin(), ids.end(), id); it != ids.end())
		ids.erase(it);
	else
		ids.push_back(id);
	selectTracks(ids);
}

void Document::select(uint32_t trackId)
{
	sel.marked.clear();
	if (sel.track == trackId)
		return;
	sel.track = trackId;
	sel.key = -1;
	sel.event = -1;
	sel.stage = -1;
	refresh();
	// keep the curve view on the same kind of property when it exists
	if (!prop())
		sel.prop.clear();
}

void Document::refresh()
{
	if (sel.track && !effect.find(sel.track))
		sel.track = 0;
	std::erase_if(sel.marked, [&](uint32_t id) { return !effect.find(id); });
	if (!sel.track && !sel.marked.empty()) {
		sel.track = sel.marked.front();
		sel.marked.erase(sel.marked.begin());
	}
	Track* t = track();
	props = t ? trackProperties(*t) : effectProperties(effect);
	const Property* p = prop();
	if (!p || !isCurve(*p)) {
		if (!sel.prop.empty() && !p)
			sel.prop.clear();
		sel.key = -1;
	} else if (sel.key >= int(keyCount(*p))) {
		sel.key = -1;
	}
	if (t) {
		auto* ev = t->as<EventTrackData>();
		if (!ev || sel.event >= int(ev->events.size()))
			sel.event = -1;
	} else {
		sel.event = -1;
	}
	if (t || sel.stage >= int(effect.stages.size()))
		sel.stage = -1;
}

float Document::propTime(const Property& p, float effectTime)
{
	if (p.normalized)
		return normTime;
	const Track* t = track();
	return t ? effectTime - t->start : effectTime;
}

} // namespace fx
