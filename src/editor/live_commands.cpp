#include "editor/live_commands.h"

#include "core/edits.h"
#include "core/inspect.h"
#include "core/properties.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <optional>

namespace fx {

using nlohmann::json;

namespace {

/// Why a request was refused.
struct Refused {
	const char* code;
	std::string message;
};

/// A key nobody reads is a mistake worth saying: "track" for "trackId" would
/// otherwise edit something else.
void onlyKeys(const json& object, std::initializer_list<const char*> known, const char* code, const std::string& where)
{
	for (const auto& [key, value] : object.items()) {
		if (std::none_of(known.begin(), known.end(), [&key = key](const char* k) { return key == k; }))
			throw Refused{ code, where + "unknown key \"" + key + "\"" };
	}
}

uint32_t trackId(const json& value, const Effect& effect, const std::string& where)
{
	if (!value.is_number_integer() || value.get<long long>() <= 0
		|| value.get<long long>() > static_cast<long long>(std::numeric_limits<uint32_t>::max()))
		throw Refused{ "invalid_op", where + "a track id is a whole number above 0" };
	const uint32_t id = value.get<uint32_t>();
	if (!effect.find(id))
		throw Refused{ "invalid_op", where + "no track with id " + std::to_string(id) };
	return id;
}

std::vector<uint32_t> trackIds(const json& value, const Effect& effect, const std::string& where)
{
	if (!value.is_array())
		throw Refused{ "invalid_op", where + "a list of track ids is needed" };
	std::vector<uint32_t> ids;
	for (const json& v : value) ids.push_back(trackId(v, effect, where));
	return ids;
}

std::string textOf(const json& object, const char* key, const std::string& where)
{
	const auto it = object.find(key);
	if (it == object.end() || !it->is_string() || it->get_ref<const std::string&>().empty())
		throw Refused{ "invalid_op", where + "\"" + key + "\" is needed, as text" };
	return it->get<std::string>();
}

/// A client runs in a folder of its own: a path as the editor was given it
/// could lead elsewhere from there.
std::string fullPath(const std::string& path)
{
	if (path.empty()) return path;
	std::error_code ec;
	const std::filesystem::path full = std::filesystem::weakly_canonical(std::filesystem::absolute(path, ec), ec);
	return ec ? path : full.string();
}

json summary(LiveHost& host, const std::string& session)
{
	const Document& doc = host.doc();
	return { { "session", session }, { "document", host.documentId() }, { "name", doc.effect.name },
		{ "path", fullPath(doc.path) }, { "dirty", doc.dirty() }, { "revision", doc.revision() } };
}

json stateOf(LiveHost& host, const std::string& session)
{
	const Document& doc = host.doc();
	json out = summary(host, session);
	out["timeS"] = host.time();
	out["frame"] = nullptr;	// frames are a reference's: none yet
	out["playing"] = host.playing();
	out["viewMode"] = "effect";
	out["camera"] = host.camera();
	out["selected"] = doc.selected();
	out["solo"] = host.viewSolo();
	json groups = json::array();
	for (const TrackGroup& g : doc.effect.groups) groups.push_back({ { "name", g.name }, { "trackIds", g.tracks } });
	out["groups"] = std::move(groups);
	json tracks = json::array();
	for (const Track& t : doc.effect.tracks) {
		tracks.push_back({ { "id", t.id }, { "name", t.name }, { "type", toString(t.type()) },
			{ "enabled", t.enabled }, { "start", t.start }, { "end", t.end } });
		if (const auto* data = t.as<EventTrackData>()) {
			json events = json::array();
			for (const EventKey& e : data->events)
				events.push_back({ { "time", inspect::tidy(e.time) }, { "name", e.name }, { "payload", e.payload } });
			tracks.back()["events"] = std::move(events);
		}
	}
	out["durationS"] = doc.effect.duration;
	json shown = inspect::describeEffect(doc.effect);
	out["stages"] = std::move(shown["stages"]);
	out["parameters"] = shown.value("parameters", json::array());
	out["tracks"] = std::move(tracks);
	return out;
}

void checkRevision(const Document& doc, const json& params)
{
	const auto it = params.find("expectedRevision");
	if (it == params.end()) return;
	if (!it->is_number_integer())
		throw Refused{ "bad_request", "\"expectedRevision\" is a whole number" };
	if (it->get<long long>() != static_cast<long long>(doc.revision()))
		throw Refused{ "revision_conflict", "the document changed since that revision; read it again" };
}

float cameraNumber(const json& value, const char* key)
{
	const float v = value.is_number() ? value.get<float>() : std::numeric_limits<float>::quiet_NaN();
	if (!std::isfinite(v))
		throw Refused{ "bad_request", std::string("camera: \"") + key + "\" is a number" };
	return v;
}

CameraMove cameraMove(const json& camera)
{
	if (!camera.is_object())
		throw Refused{ "bad_request", "\"camera\" is { \"target\", \"distance\", \"yaw\", \"pitch\" }, any of them" };
	onlyKeys(camera, { "target", "distance", "yaw", "pitch" }, "bad_request", "camera: ");
	CameraMove move;
	if (const auto it = camera.find("target"); it != camera.end()) {
		if (!it->is_array() || it->size() != 3)
			throw Refused{ "bad_request", "camera: \"target\" is [x, y, z]" };
		move.target = { cameraNumber((*it)[0], "target"), cameraNumber((*it)[1], "target"), cameraNumber((*it)[2], "target") };
	}
	if (const auto it = camera.find("distance"); it != camera.end()) {
		move.distance = cameraNumber(*it, "distance");
		if (*move.distance <= 0.f)
			throw Refused{ "bad_request", "camera: \"distance\" is more than zero" };
	}
	if (const auto it = camera.find("yaw"); it != camera.end()) move.yaw = cameraNumber(*it, "yaw");
	if (const auto it = camera.find("pitch"); it != camera.end()) move.pitch = cameraNumber(*it, "pitch");
	return move;
}

json view(LiveHost& host, const std::string& session, const json& params)
{
	onlyKeys(params, { "document", "pause", "play", "timeS", "frame", "select", "solo", "camera" }, "bad_request", "");
	const Effect& effect = host.doc().effect;
	// everything is checked before anything changes
	auto flag = [&](const char* key) {
		const auto it = params.find(key);
		if (it == params.end()) return false;
		if (!it->is_boolean()) throw Refused{ "bad_request", std::string("\"") + key + "\" is true or false" };
		return it->get<bool>();
	};
	const bool play = flag("play"), pause = flag("pause");
	if (play && pause) throw Refused{ "bad_request", "play or pause, not both" };
	if (params.contains("frame"))
		throw Refused{ "no_reference", "frame numbers come from a reference, and this document has none; use \"timeS\"" };
	std::optional<float> time;
	if (const auto it = params.find("timeS"); it != params.end()) {
		if (!it->is_number() || !std::isfinite(it->get<double>()))
			throw Refused{ "bad_request", "\"timeS\" is a number of seconds" };
		time = it->get<float>();
	}
	std::optional<CameraMove> camera;
	if (const auto it = params.find("camera"); it != params.end())
		camera = cameraMove(*it);
	std::optional<std::vector<uint32_t>> select, solo;
	if (const auto it = params.find("select"); it != params.end())
		select = trackIds(*it, effect, "select: ");
	if (const auto it = params.find("solo"); it != params.end()) {
		if (it->is_null()) {
			solo.emplace();
		} else if (it->is_object() && it->size() == 1 && it->contains("trackIds")) {
			solo = trackIds((*it)["trackIds"], effect, "solo: ");
		} else if (it->is_object() && it->size() == 1 && it->contains("group")) {
			const std::string name = textOf(*it, "group", "solo: ");
			const TrackGroup* group = effect.findGroup(name);
			if (!group) throw Refused{ "invalid_op", "solo: no group \"" + name + "\"" };
			solo = group->tracks;
		} else {
			throw Refused{ "bad_request", "\"solo\" is { \"trackIds\" }, { \"group\" } or null" };
		}
	}

	if (solo) host.setViewSolo(*solo);
	if (select) host.doc().selectTracks(*select);
	if (time) host.seek(*time);
	if (play || pause) host.setPlaying(play);
	if (camera) host.moveCamera(*camera);
	return stateOf(host, session);
}

/// One call's operations on the copy of the effect.
struct Batch {
	Effect& effect;
	/// What `set` ops set, for the values in the answer: track (0 for the
	/// effect) and property.
	std::vector<std::pair<uint32_t, std::string>> set;
	/// Tracks this call made, with the name later ops call them by ("" for
	/// none).
	std::vector<std::pair<uint32_t, std::string>> made;

	/// A track an op names: its id, or the "as" of an op before it.
	uint32_t track(const json& op, const std::string& where) const
	{
		const auto it = op.find("trackId");
		if (it == op.end()) throw Refused{ "invalid_op", where + "\"trackId\" is needed" };
		return resolve(*it, where);
	}

	uint32_t resolve(const json& ref, const std::string& where) const
	{
		if (!ref.is_string()) return trackId(ref, effect, where);
		const std::string& name = ref.get_ref<const std::string&>();
		for (const auto& [id, as] : made) {
			if (!as.empty() && as == name) return trackId(id, effect, where);
		}
		throw Refused{ "invalid_op", where + "no op before this one made a track \"as\": \"" + name + "\"" };
	}

	void remember(const Track* track, const json& op, const std::string& error, const std::string& where)
	{
		if (!track) throw Refused{ "invalid_op", where + error };
		std::string as;
		if (op.contains("as")) {
			as = textOf(op, "as", where);
			if (std::any_of(made.begin(), made.end(), [&](const auto& m) { return m.second == as; }))
				throw Refused{ "invalid_op", where + "\"as\": \"" + as + "\" is taken by an op before it" };
		}
		made.push_back({ track->id, as });
	}
};

void applyOp(Batch& batch, const json& op, const std::string& where)
{
	Effect& effect = batch.effect;
	if (!op.is_object()) throw Refused{ "invalid_op", where + "an op is an object" };
	const std::string kind = textOf(op, "op", where);
	std::string error;
	auto check = [&](bool done) {
		if (!done) throw Refused{ "invalid_op", where + error };
	};
	if (kind == "set") {
		onlyKeys(op, { "op", "trackId", "id", "value" }, "invalid_op", where);
		const std::string id = textOf(op, "id", where);
		if (!op.contains("value")) throw Refused{ "invalid_op", where + "\"value\" is needed" };
		Track* track = nullptr;
		if (op.contains("trackId")) track = effect.find(batch.track(op, where));
		check(inspect::setProperty(effect, track, id, op["value"], error));
		batch.set.push_back({ track ? track->id : 0, id });
	} else if (kind == "group.set") {
		onlyKeys(op, { "op", "name", "trackIds" }, "invalid_op", where);
		const std::string name = textOf(op, "name", where);
		const auto list = op.find("trackIds");
		if (list == op.end() || !list->is_array())
			throw Refused{ "invalid_op", where + "a list of track ids is needed" };
		std::vector<uint32_t> ids;
		for (const json& v : *list) ids.push_back(batch.resolve(v, where));
		check(effect.setGroup(name, ids, error));
	} else if (kind == "group.remove") {
		onlyKeys(op, { "op", "name" }, "invalid_op", where);
		const std::string name = textOf(op, "name", where);
		if (!effect.removeGroup(name)) throw Refused{ "invalid_op", where + "no group \"" + name + "\"" };
	} else if (kind == "track.add") {
		onlyKeys(op, { "op", "type", "simulation", "name", "start", "end", "as" }, "invalid_op", where);
		batch.remember(edit::addTrack(effect, op, error), op, error, where);
	} else if (kind == "track.duplicate") {
		onlyKeys(op, { "op", "trackId", "name", "as" }, "invalid_op", where);
		batch.remember(edit::duplicateTrack(effect, batch.track(op, where), op, error), op, error, where);
	} else if (kind == "track.remove") {
		onlyKeys(op, { "op", "trackId" }, "invalid_op", where);
		effect.remove(batch.track(op, where));
	} else if (kind == "track.move") {
		onlyKeys(op, { "op", "trackId", "to" }, "invalid_op", where);
		check(edit::moveTrack(effect, batch.track(op, where), op.value("to", json()), error));
	} else if (kind == "stages.set") {
		onlyKeys(op, { "op", "stages" }, "invalid_op", where);
		check(edit::setStages(effect, op.value("stages", json()), error));
		for (const json& stage : op["stages"]) onlyKeys(stage, { "name", "start", "loop", "crossfade" }, "invalid_op", where + "stage: ");
	} else if (kind == "parameters.set") {
		onlyKeys(op, { "op", "parameters" }, "invalid_op", where);
		json list = op.value("parameters", json());
		// a link may name a track an op before this one made
		if (list.is_array())
			for (json& p : list) {
				if (!p.is_object()) continue;
				onlyKeys(p, { "name", "type", "value", "min", "max", "color", "links" }, "invalid_op", where + "parameter: ");
				const auto links = p.find("links");
				if (links == p.end() || !links->is_array()) continue;
				for (json& l : *links) {
					if (!l.is_object()) continue;
					onlyKeys(l, { "trackId", "property", "mode", "from", "to" }, "invalid_op", where + "link: ");
					if (l.contains("trackId")) l["trackId"] = batch.resolve(l["trackId"], where);
				}
			}
		check(edit::setParameters(effect, list, error));
	} else if (kind == "events.set") {
		onlyKeys(op, { "op", "trackId", "events" }, "invalid_op", where);
		check(edit::setEvents(*effect.find(batch.track(op, where)), op.value("events", json()), error));
		for (const json& event : op["events"]) onlyKeys(event, { "time", "name", "payload" }, "invalid_op", where + "event: ");
	} else {
		throw Refused{ "invalid_op", where + "unknown op \"" + kind
			+ "\" (set, track.add, track.duplicate, track.remove, track.move, stages.set, parameters.set, events.set, group.set, group.remove)" };
	}
}

/// The label is a line the user reads next to Undo, and it is printed.
bool isLabel(const std::string& text)
{
	size_t characters = 0;
	for (const unsigned char c : text) {
		if (c < 0x20 || c == 0x7f) return false;
		if ((c & 0xc0) != 0x80) ++characters;	// not a byte that continues one
	}
	return characters > 0 && characters <= 100;
}

json apply(LiveHost& host, const json& params)
{
	onlyKeys(params, { "document", "expectedRevision", "undoLabel", "ops" }, "bad_request", "");
	const auto label = params.find("undoLabel");
	const auto ops = params.find("ops");
	if (!params.contains("expectedRevision") || label == params.end() || !label->is_string()
		|| ops == params.end() || !ops->is_array() || ops->empty())
		throw Refused{ "bad_request", "apply needs \"expectedRevision\", \"undoLabel\" and a list of \"ops\"" };
	if (!isLabel(label->get_ref<const std::string&>()))
		throw Refused{ "bad_request", "\"undoLabel\" is one line of 1 to 100 characters" };
	Document& doc = host.doc();
	checkRevision(doc, params);

	std::vector<std::pair<uint32_t, std::string>> set, made;
	std::optional<Refused> refused;
	std::string error;
	doc.apply(label->get<std::string>(), [&](Effect& effect, std::string&) {
		try {
			Batch batch{ effect, {}, {} };
			size_t n = 0;
			for (const json& op : *ops)
				applyOp(batch, op, "op " + std::to_string(++n) + ": ");
			set = std::move(batch.set);
			made = std::move(batch.made);
		} catch (const Refused& r) {
			refused = r;
			return false;
		}
		return true;
	}, error);
	if (refused) throw *refused;

	// the values as they ended up, clamped to their ranges
	json values = json::array();
	for (const auto& [id, prop] : set) {
		Track* track = id ? doc.effect.find(id) : nullptr;
		if (id && !track) continue;	// a later op removed it
		const std::vector<Property> props = track ? trackProperties(*track) : effectProperties(doc.effect);
		if (const Property* p = findProperty(props, prop)) {
			json row = { { "id", prop }, { "value", inspect::describeProperty(*p).value("value", json()) } };
			if (id) row["trackId"] = id;
			values.push_back(std::move(row));
		}
	}
	json out = { { "revision", doc.revision() }, { "applied", ops->size() }, { "values", values } };
	json added = json::array();
	for (const auto& [id, as] : made) {
		const Track* track = doc.effect.find(id);
		if (!track) continue;
		json row = { { "id", id }, { "name", track->name } };
		if (!as.empty()) row["as"] = as;
		added.push_back(std::move(row));
	}
	if (!added.empty()) out["added"] = std::move(added);
	return out;
}

json action(LiveHost& host, const json& params)
{
	onlyKeys(params, { "document", "action", "expectedRevision" }, "bad_request", "");
	const std::string what = params.contains("action") && params["action"].is_string()
		? params["action"].get<std::string>() : std::string();
	if (what != "undo" && what != "redo" && what != "save")
		throw Refused{ "bad_request", "\"action\" is undo, redo or save" };
	Document& doc = host.doc();
	checkRevision(doc, params);
	std::string label;
	if (what == "save") {
		if (doc.path.empty())
			throw Refused{ "no_path", "this effect was never saved: save it in the editor first" };
		std::string error;
		if (!host.save(error)) throw Refused{ "save_failed", error };
	} else {
		label = what == "undo" ? doc.undoLabel() : doc.redoLabel();
		if (!(what == "undo" ? doc.undo() : doc.redo()))
			throw Refused{ "invalid_op", "nothing to " + what };
	}
	return { { "revision", doc.revision() }, { "dirty", doc.dirty() }, { "label", label } };
}

json answer(LiveHost& host, const std::string& session, const json& request)
{
	if (!request.is_object() || !request.contains("method") || !request["method"].is_string())
		throw Refused{ "bad_request", "a request is { \"method\", \"params\" }" };
	const std::string method = request["method"].get<std::string>();
	const json params = request.value("params", json::object());
	if (!params.is_object()) throw Refused{ "bad_request", "\"params\" is an object" };

	Document& doc = host.doc();
	if (method == "hello") {
		if (!host.editing()) doc.commit();
		return summary(host, session);
	}
	if (method != "state" && method != "view" && method != "apply" && method != "action" && method != "capture")
		throw Refused{ "bad_request", "unknown method \"" + method + "\"" };
	if (!params.contains("document") || !params["document"].is_string())
		throw Refused{ "bad_request", "\"document\" is needed" };
	if (params["document"] != host.documentId())
		throw Refused{ "document_unavailable", "that document is no longer open in this window" };

	if (method == "state") {
		if (!host.editing()) doc.commit();
		return stateOf(host, session);
	}
	if (method == "capture") {
		onlyKeys(params, { "document" }, "bad_request", "");
		if (!host.editing()) doc.commit();
		std::string image, error;
		uint32_t width = 0, height = 0;
		if (!host.snapshot(image, width, height, error))
			throw Refused{ "capture_unavailable", error };
		return { { "image", image }, { "width", width }, { "height", height }, { "timeS", host.time() },
			{ "revision", doc.revision() }, { "camera", host.camera() } };
	}
	// a field or a list left open in a window the user has left would keep the
	// client out until they came back
	if (host.editing() && !host.focused())
		host.endField();
	if (host.editing())
		throw Refused{ "editor_busy",
			"the editor is in the middle of a drag, a text field or an open list; finish that there, then retry" };
	doc.commit();	// so the revision stands for what is on screen
	if (method == "view") return view(host, session, params);
	if (method == "apply") return apply(host, params);
	return action(host, params);
}

} // namespace

json handleLive(LiveHost& host, const std::string& session, const json& request)
{
	try {
		return { { "ok", true }, { "result", answer(host, session, request) } };
	} catch (const Refused& r) {
		json error = { { "code", r.code }, { "message", r.message } };
		if (std::string(r.code) == "revision_conflict") error["revision"] = host.doc().revision();
		return { { "ok", false }, { "error", error } };
	} catch (const std::exception& e) {
		return { { "ok", false }, { "error", { { "code", "bad_request" }, { "message", e.what() } } } };
	}
}

} // namespace fx
