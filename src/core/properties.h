#pragma once

// A flat, typed list of an effect's or a track's editable fields, so the
// inspector and the curve editor can work on any of them generically.
// Properties point into the effect: rebuild the list after structural edits.

#include "core/effect.h"

#include <string>
#include <vector>

namespace fx {

enum class PropKind : uint8_t {
	Section,	///< a heading, no value
	Float, Int, Uint, Bool, Text, Enum, Vec3,
	FloatCurve, Vec3Curve, ColorCurve,
};

struct Property {
	PropKind kind = PropKind::Section;
	std::string id;		///< stable path, e.g. "emitter.rate"; survives rebuilds
	std::string label;
	void* ptr = nullptr;
	float min = -1e9f, max = 1e9f;
	float step = 0.1f;	///< drag / wheel increment
	std::vector<std::string> options;	///< Enum names; suggestions for Text
	bool normalized = false;	///< curve over 0..1 (particle age) instead of track time
	bool readOnly = false;
	bool isColor = false;		///< Vec3 / ColorCurve shown as a colour
	bool isFile = false;		///< Text naming a file
};

std::vector<Property> effectProperties(Effect& effect);
std::vector<Property> trackProperties(Track& track);
const Property* findProperty(const std::vector<Property>& props, const std::string& id);

bool isCurve(const Property& p);
/// Components of the value: 1 (float), 3 (vec3) or 4 (colour).
int components(const Property& p);
/// The value at time t (curves) or the plain value, as up to 4 floats.
glm::vec4 getValue(const Property& p, float t);
/// Sets one component. On an animated curve this keys the value at t;
/// otherwise it changes the constant. Values are clamped to [min, max].
void setComponent(const Property& p, float t, int component, float value);
void setValue(const Property& p, float t, const glm::vec4& value);

std::string getText(const Property& p);
void setText(const Property& p, const std::string& text);
int getEnum(const Property& p);
void setEnum(const Property& p, int index);
bool getBool(const Property& p);
void setBool(const Property& p, bool v);

// ---- curve access, for curve properties ----------------------------------
bool curveAnimated(const Property& p);
size_t keyCount(const Property& p);
float keyTime(const Property& p, size_t i);
float keyValue(const Property& p, size_t i, int component);
Interp keyInterp(const Property& p, size_t i);
/// Keys the current value at t; returns the key's index.
size_t addKey(const Property& p, float t);
/// Moves a key; returns its index after re-sorting.
size_t moveKey(const Property& p, size_t i, float time, int component, float value);
void setKeyInterp(const Property& p, size_t i, Interp interp);
void removeKey(const Property& p, size_t i);
/// Drops all keys, keeping the value at t as the constant.
void clearKeys(const Property& p, float t);
/// Index of the key at t (within eps), or -1.
int keyAt(const Property& p, float t, float eps = 1e-3f);

} // namespace fx
