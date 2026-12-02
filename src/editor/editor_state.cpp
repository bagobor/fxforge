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
	m_saved = file.empty() ? std::string() : m_snapshot;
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
	if (!saveEffect(file, effect, error))
		return false;
	path = file;
	commit();
	m_saved = m_snapshot;
	return true;
}

void Document::commit()
{
	// Stage starts edited out of order (in the inspector) settle here, when
	// no edit is in progress.
	auto byStart = [](const Stage& a, const Stage& b) { return a.start < b.start; };
	if (!std::is_sorted(effect.stages.begin(), effect.stages.end(), byStart)) {
		const Stage selected = sel.stage >= 0 && sel.stage < int(effect.stages.size()) ? effect.stages[size_t(sel.stage)] : Stage{};
		effect.sortStages();
		for (size_t i = 0; i < effect.stages.size(); ++i)
			if (effect.stages[i] == selected) sel.stage = int(i);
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
