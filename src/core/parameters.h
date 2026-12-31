#pragma once

// The inputs a game sets on a playing effect (Effect::parameters): which
// properties they can act on, and a copy of the effect with their values in it.

#include "core/effect.h"
#include "core/properties.h"

#include <map>
#include <string>
#include <vector>

namespace fx {

/// Whether a parameter of that kind can act on a track's property: a number
/// on any number or curve a running effect can change, a colour on a colour.
bool linkable(const Property& property, ParameterKind kind);

/// The property a link acts on, as it is listed for the track; false when the
/// track or property is not there or the kinds do not fit, with `why` set.
bool findLinked(Effect& effect, const Parameter& parameter, const ParameterLink& link, Property& out, std::string* why = nullptr);

/// The parameter's link to a track's property; null for none.
const ParameterLink* linkTo(const Parameter& parameter, uint32_t track, const std::string& property);

/// Links a property to a parameter, by its index in the effect, or to a new
/// one named after the property when that is -1. As it starts out the link
/// changes nothing: a number multiplies by 1 at its top, a new colour is the
/// property's own. Returns the parameter's index, -1 when they do not fit.
int linkParameter(Effect& effect, int parameter, uint32_t track, const std::string& property);
void unlinkParameter(Effect& effect, int parameter, uint32_t track, const std::string& property);

/// Puts each parameter's `value` or `color` into the properties it is linked
/// to. Several parameters on one property act in their order.
void applyParameters(Effect& effect);

/// The parameter that text names: its number in the effect from 0, or its
/// name. -1 for none.
int findParameter(const Effect& effect, const std::string& text);

/// Sets a parameter's saved value from text: a number, "#rrggbb" or "r,g,b".
bool setParameterValue(Effect& effect, const std::string& name, const std::string& text, std::string& error);

/// An effect as its parameters shape it, kept up to date as values and the
/// effect itself change.
class LiveEffect {
public:
	/// Sets a value, kept within the parameter's range. False when the effect
	/// has no parameter of that name and kind.
	bool set(const Effect& effect, const std::string& name, float value);
	bool set(const Effect& effect, const std::string& name, const glm::vec3& color);
	/// Back to the values saved in the effect.
	void clear();
	void clear(const std::string& name);

	/// The value a parameter plays with now; 0 or black for none.
	float number(const Effect& effect, const std::string& name) const;
	glm::vec3 color(const Effect& effect, const std::string& name) const;

	/// The effect with the values in it: tracks in the same order with the
	/// same ids. It is `effect` itself when no parameter acts on anything.
	const Effect& resolve(const Effect& effect);

private:
	void setValues(Effect& to) const;

	struct Value {
		ParameterKind kind = ParameterKind::Number;
		float number = 0.f;
		glm::vec3 color{ 0.f };
	};
	const Value* find(const Parameter& p) const;
	Value& make(const Parameter& p);
	std::map<std::string, Value> m_values;
	Effect m_source;	///< what m_live was made from
	Effect m_live;
	bool m_ready = false;
	bool m_dirty = false;
};

} // namespace fx
