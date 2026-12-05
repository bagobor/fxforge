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
	auto apply = [&](std::string& snapshot) {
		Effect e;
		std::string error;
		if (!loadEffectString(snapshot, e, error))
			return;
		change(e);
		snapshot = saveEffectString(e);
	};
	for (std::string& s : m_undo) apply(s);
	for (std::string& s : m_redo) apply(s);
	change(effect);
	m_snapshot = saveEffectString(effect);
	refresh();
}

void Document::commit()
{
	// Stage starts edited out of order (in the inspector) settle here, when
	// no edit is in progress.
	// So do stages left on top of each other or past a shortened effect.
	if (!effect.stagesSettled()) {
		effect.sortStages(&sel.stage);
		refresh();
	}
	std::string now = saveEffectString(effect);
	if (now == m_snapshot)
		return;
	m_undo.push_back(std::move(m_snapshot));
	if (m_undo.size() > 200)
		m_undo.erase(m_undo.begin());
	m_redo.clear();
	m_snapshot = std::move(now);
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
	m_redo.push_back(m_snapshot);
	std::string s = std::move(m_undo.back());
	m_undo.pop_back();
	restore(s);
	return true;
}

bool Document::redo()
{
	if (m_redo.empty())
		return false;
	m_undo.push_back(m_snapshot);
	std::string s = std::move(m_redo.back());
	m_redo.pop_back();
	restore(s);
	return true;
}

void Document::select(uint32_t trackId)
{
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
