#include "core/properties.h"

#include "core/assets.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace fx {

namespace {
	/// Start-angle drag step, degrees.
	constexpr float kAngleStep = 5.f;

	struct Builder {
		std::vector<Property>& out;
		std::string prefix;

		Property& add(PropKind kind, const std::string& id, const std::string& label, void* ptr)
		{
			Property p;
			p.kind = kind;
			p.id = prefix + id;
			p.label = label;
			p.ptr = ptr;
			out.push_back(std::move(p));
			return out.back();
		}
		void section(const std::string& label) { add(PropKind::Section, "#" + label, label, nullptr); }
		Property& num(const std::string& id, const std::string& label, float* v, float mn = -1e9f, float mx = 1e9f, float step = 0.1f)
		{
			Property& p = add(PropKind::Float, id, label, v);
			p.min = mn;
			p.max = mx;
			p.step = step;
			return p;
		}
		Property& integer(const std::string& id, const std::string& label, int* v, int mn, int mx)
		{
			Property& p = add(PropKind::Int, id, label, v);
			p.min = float(mn);
			p.max = float(mx);
			p.step = 1.f;
			return p;
		}
		Property& flag(const std::string& id, const std::string& label, bool* v) { return add(PropKind::Bool, id, label, v); }
		Property& text(const std::string& id, const std::string& label, std::string* v) { return add(PropKind::Text, id, label, v); }
		template <class E>
		Property& enumeration(const std::string& id, const std::string& label, E* v)
		{
			static_assert(sizeof(E) == 1, "enums are stored as one byte");
			Property& p = add(PropKind::Enum, id, label, v);
			p.options.assign(std::begin(EnumNames<E>::names), std::end(EnumNames<E>::names));
			return p;
		}
		Property& vec3(const std::string& id, const std::string& label, glm::vec3* v, float step = 0.1f)
		{
			Property& p = add(PropKind::Vec3, id, label, v);
			p.step = step;
			return p;
		}
		Property& fcurve(const std::string& id, const std::string& label, FloatCurve* c, float mn = -1e9f, float mx = 1e9f, float step = 0.05f)
		{
			Property& p = add(PropKind::FloatCurve, id, label, c);
			p.min = mn;
			p.max = mx;
			p.step = step;
			return p;
		}
		Property& vcurve(const std::string& id, const std::string& label, Vec3Curve* c, float step = 0.1f)
		{
			Property& p = add(PropKind::Vec3Curve, id, label, c);
			p.step = step;
			return p;
		}
		Property& ccurve(const std::string& id, const std::string& label, ColorCurve* c)
		{
			Property& p = add(PropKind::ColorCurve, id, label, c);
			p.min = 0.f;
			p.max = 16.f;	// HDR colours for additive glow
			p.step = 0.05f;
			p.isColor = true;
			return p;
		}
	};

	Property& overLife(Property& p)
	{
		p.normalized = true;
		return p;
	}

	// The look of a particle: shared by dynamic emitters and by the source of
	// a baked track. A bake stores each particle's size, colour, atlas tile
	// and erosion, so a baked track lists only what is applied when drawing.
	void lookProps(Builder& b, EmitterParams& e, bool baked)
	{
		b.section("Look");
		if (!baked) {
			Property& tex = b.text("texture", "texture", &e.texture);
			tex.options = builtinParticleTextureNames();
			tex.isFile = true;
		}
		b.text("mesh", "mesh", &e.mesh).isFile = true;
		if (!baked) {
			overLife(b.fcurve("sizeOverLife", "size over life", &e.sizeOverLife, 0.f, 1000.f, 0.02f));
			b.num("sizeRandom", "size random", &e.sizeRandom, 0.f, 1.f, 0.05f);
			overLife(b.ccurve("colorOverLife", "color over life", &e.colorOverLife));
		}
		b.enumeration("orient", "orientation", &e.orient);
		if (!baked) b.num("stretch", "stretch", &e.stretch, 0.f, 100.f, 0.05f);

		b.section("Material");
		b.enumeration("shading", "shading", &e.shading);
		b.num("emissive", "emissive", &e.emissive, 0.f, 100.f, 0.1f);
		if (!baked) {
			b.integer("tilesX", "atlas columns", &e.tilesX, 1, 64);
			b.integer("tilesY", "atlas rows", &e.tilesY, 1, 64);
			b.enumeration("flipMode", "atlas frame", &e.flipMode);
			b.num("flipFps", "atlas fps", &e.flipFps, 0.f, 240.f, 1.f);
			overLife(b.fcurve("erosionOverLife", "erosion over life", &e.erosionOverLife, 0.f, 1.f, 0.02f));
		}
		b.num("softEdge", "erosion edge", &e.softEdge, 0.f, 1.f, 0.01f);
	}

	void emitterProps(Builder& b, EmitterParams& e)
	{
		b.section("Emission");
		b.fcurve("rate", "rate /s", &e.rate, 0.f, 10000.f, 1.f);
		b.fcurve("rateScale", "rate scale", &e.rateScale, 0.f, 100.f);
		b.integer("burstCount", "burst count", &e.burstCount, 0, 100000);
		b.num("burstTime", "burst time", &e.burstTime, 0.f, 1000.f, 0.05f);
		b.num("burstInterval", "burst every", &e.burstInterval, 0.f, 1000.f, 0.05f);
		b.integer("maxParticles", "max particles", &e.maxParticles, 1, e.solved() ? kMaxPhysicsParticles : 200000);
		Property& seed = b.add(PropKind::Uint, "seed", "seed", &e.seed);
		seed.min = 0.f;
		seed.max = 4e9f;
		seed.step = 1.f;

		// Only the rows the chosen shape reads.
		const EmitterShape s = e.shape;
		const bool round = s == EmitterShape::Sphere || s == EmitterShape::Hemisphere || s == EmitterShape::Cone
			|| s == EmitterShape::Ring || s == EmitterShape::Torus;
		b.section("Shape");
		b.enumeration("shape", "shape", &e.shape);
		if (s == EmitterShape::Mesh) b.text("shapeMesh", "emit from", &e.shapeMesh).isFile = true;
		if (round) b.fcurve("radius", "radius", &e.radius, 0.f, 1000.f, 0.02f);
		if (s == EmitterShape::Torus) b.num("tubeRadius", "tube radius", &e.tubeRadius, 0.f, 1000.f, 0.01f);
		if (s == EmitterShape::Cone || s == EmitterShape::Ring)
			b.fcurve("coneAngle", s == EmitterShape::Ring ? "tilt" : "cone angle", &e.coneAngle, 0.f, 180.f, 1.f);
		if (round && s != EmitterShape::Sphere) b.fcurve("arc", "arc", &e.arc, 0.f, 360.f, 5.f);
		if (s == EmitterShape::Box) b.vcurve("boxSize", "box size", &e.boxSize);
		if (s == EmitterShape::Line) b.num("length", "length", &e.length, 0.f, 1000.f, 0.05f);
		if (s == EmitterShape::Sphere || s == EmitterShape::Hemisphere || s == EmitterShape::Box || s == EmitterShape::Torus)
			b.flag("emitFromSurface", "surface only", &e.emitFromSurface);
		b.enumeration("direction", "direction", &e.direction);

		// Only the rows the chosen simulation reads.
		const bool solved = e.solved();
		b.section("Simulation");
		b.enumeration("simulation", "particles are", &e.simulation);
		if (solved) {
			ParticlePhysics& p = e.physics;
			b.num("physics.radius", "particle radius", &p.radius, 0.001f, 100.f, 0.005f);
			if (e.simulation == ParticleSimulation::Dynamic) {
				b.num("physics.friction", "friction", &p.friction, 0.f, 2.f, 0.05f);
				b.num("physics.bounce", "bounce", &p.bounce, 0.f, 1.f, 0.05f);
				b.num("physics.cohesion", "stickiness", &p.cohesion, 0.f, 1.f, 0.05f);
			} else {
				b.num("physics.viscosity", "viscosity", &p.viscosity, 0.f, 1.f, 0.05f);
				b.num("physics.cohesion", "surface tension", &p.cohesion, 0.f, 1.f, 0.05f);
				b.flag("physics.surface", "draw as liquid", &p.surface);
				if (p.surface) b.num("physics.smoothing", "smoothing", &p.smoothing, 0.f, 1.f, 0.05f);
			}
			b.integer("physics.substeps", "substeps", &p.substeps, 1, kMaxPhysicsSubsteps);
			b.integer("physics.iterations", "iterations", &p.iterations, 1, kMaxPhysicsIterations);
		}

		b.section("Motion");
		b.fcurve("lifeMin", "life min", &e.lifeMin, 0.01f, 1000.f, 0.05f);
		b.fcurve("lifeMax", "life max", &e.lifeMax, 0.01f, 1000.f, 0.05f);
		b.fcurve("speedMin", "speed min", &e.speedMin, -1000.f, 1000.f, 0.1f);
		b.fcurve("speedMax", "speed max", &e.speedMax, -1000.f, 1000.f, 0.1f);
		if (!solved) overLife(b.fcurve("speedOverLife", "speed over life", &e.speedOverLife, -100.f, 100.f, 0.05f));
		b.vcurve("gravity", "gravity", &e.gravity);
		b.fcurve("drag", "drag", &e.drag, 0.f, 100.f, 0.05f);
		b.fcurve("turbulence", "turbulence", &e.turbulence, 0.f, 1000.f, 0.1f);
		b.num("spinMin", "spin min", &e.spinMin, -10000.f, 10000.f, 5.f);
		b.num("spinMax", "spin max", &e.spinMax, -10000.f, 10000.f, 5.f);
		b.num("rotationMin", "start angle min", &e.rotationMin, -kFullTurnDegrees, kFullTurnDegrees, kAngleStep);
		b.num("rotationMax", "start angle max", &e.rotationMax, -kFullTurnDegrees, kFullTurnDegrees, kAngleStep);
		overLife(b.fcurve("spinOverLife", "spin over life", &e.spinOverLife, -100.f, 100.f, 0.05f));
		if (!solved) b.flag("worldSpace", "world space", &e.worldSpace);
		b.num("inheritVelocity", "inherit velocity", &e.inheritVelocity, 0.f, 10.f, 0.05f);

		b.section("Forces and collisions");
		b.num("forceScale", "force scale", &e.forceScale, -100.f, 100.f, 0.05f);
		b.flag("collide", "collide", &e.collide);
		if (!solved) b.num("collisionRadius", "collision radius", &e.collisionRadius, 0.f, 1000.f, 0.01f);

		lookProps(b, e, false);
	}

	template <class F>
	auto withCurve(const Property& p, F&& f)
	{
		switch (p.kind) {
		case PropKind::Vec3Curve: return f(*static_cast<Vec3Curve*>(p.ptr));
		case PropKind::ColorCurve: return f(*static_cast<ColorCurve*>(p.ptr));
		default: return f(*static_cast<FloatCurve*>(p.ptr));
		}
	}

	glm::vec4 toVec4(float v) { return glm::vec4(v, 0.f, 0.f, 0.f); }
	glm::vec4 toVec4(const glm::vec3& v) { return glm::vec4(v, 0.f); }
	glm::vec4 toVec4(const glm::vec4& v) { return v; }
	void fromVec4(const glm::vec4& v, float& out) { out = v.x; }
	void fromVec4(const glm::vec4& v, glm::vec3& out) { out = glm::vec3(v); }
	void fromVec4(const glm::vec4& v, glm::vec4& out) { out = v; }

	// NaN would pass std::clamp untouched: it becomes the lower bound.
	float clampTo(const Property& p, float v) { return std::isnan(v) ? p.min : std::clamp(v, p.min, p.max); }
}

std::vector<Property> effectProperties(Effect& e)
{
	std::vector<Property> props;
	Builder b{ props, "effect." };
	b.section("Effect");
	b.text("name", "name", &e.name);
	b.num("duration", "duration", &e.duration, 0.05f, 600.f, 0.1f);
	b.flag("loop", "loop", &e.loop);
	b.num("loopCrossfade", "loop crossfade", &e.loopCrossfade, 0.f, 300.f, 0.05f);
	Property& bg = b.vec3("background", "background", &e.previewBackground, 0.02f);
	bg.isColor = true;
	bg.min = 0.f;
	bg.max = 1.f;
	b.section("Glow");
	b.num("glow.strength", "strength", &e.glow.strength, 0.f, kMaxGlowStrength, 0.02f);
	b.num("glow.threshold", "threshold", &e.glow.threshold, 0.f, kMaxGlowThreshold, 0.02f);
	b.num("glow.radius", "radius", &e.glow.radius, 0.f, 1.f, 0.01f);
	for (size_t i = 0; i < e.stages.size(); ++i) {
		Stage& s = e.stages[i];
		b.prefix = "stage" + std::to_string(i) + ".";
		b.section("Stage " + std::to_string(i + 1));
		b.text("name", "name", &s.name);
		b.num("start", "start", &s.start, 0.f, 600.f, 0.05f);
		b.flag("loop", "loop", &s.loop);
		b.num("crossfade", "crossfade", &s.crossfade, 0.f, 300.f, 0.05f);
	}
	for (size_t i = 0; i < e.groups.size(); ++i) {
		b.prefix = "group" + std::to_string(i) + ".";
		b.section("Group " + std::to_string(i + 1));
		b.text("name", "name", &e.groups[i].name);
	}
	for (size_t i = 0; i < e.parameters.size(); ++i) {
		Parameter& p = e.parameters[i];
		const bool number = p.kind == ParameterKind::Number;
		b.prefix = "param" + std::to_string(i) + ".";
		b.section("Parameter " + std::to_string(i + 1));
		b.text("name", "name", &p.name);
		b.enumeration("kind", "kind", &p.kind);
		if (number) {
			b.num("value", "value", &p.value, p.min, std::max(p.min, p.max), std::max(0.001f, (p.max - p.min) * 0.02f));
			b.num("min", "min", &p.min, -1e6f, 1e6f, 0.05f);
			b.num("max", "max", &p.max, -1e6f, 1e6f, 0.05f);
		} else {
			Property& color = b.vec3("color", "color", &p.color, 0.02f);
			color.isColor = true;
			color.min = 0.f;
			color.max = 16.f;
		}
		for (size_t k = 0; k < p.links.size(); ++k) {
			ParameterLink& l = p.links[k];
			b.prefix = "param" + std::to_string(i) + ".link" + std::to_string(k) + ".";
			std::string what = l.property;
			if (Track* t = e.find(l.track)) {
				const auto rows = trackProperties(*t);
				if (const Property* row = findProperty(rows, l.property)) what = row->label;
				what = t->name + ": " + what;
			}
			b.section(p.name + " > " + what);
			b.enumeration("mode", "mode", &l.mode);
			if (number) {
				b.num("from", "at min", &l.from, -1e6f, 1e6f, 0.05f);
				b.num("to", "at max", &l.to, -1e6f, 1e6f, 0.05f);
			}
		}
	}
	return props;
}

std::vector<Property> trackProperties(Track& t)
{
	std::vector<Property> props;
	Builder b{ props, "track." };
	b.section("Track");
	b.text("name", "name", &t.name);
	b.flag("enabled", "enabled", &t.enabled);
	b.flag("solo", "solo", &t.solo);
	b.num("start", "start", &t.start, 0.f, 600.f, 0.05f);
	b.num("end", "end", &t.end, 0.f, 600.f, 0.05f);
	b.num("fadeIn", "fade in", &t.fadeIn, 0.f, 600.f, 0.05f);
	b.num("fadeOut", "fade out", &t.fadeOut, 0.f, 600.f, 0.05f);
	b.fcurve("weight", "weight", &t.weight, 0.f, 10.f);
	if (t.type() != TrackType::Sound && t.type() != TrackType::Events) {
		if (!t.affector()) {
			b.ccurve("tint", "tint", &t.tint);
			b.enumeration("blend", "blend", &t.blend);
		}
		b.section("Transform");
		b.vcurve("position", "position", &t.transform.position);
		b.vcurve("rotation", "rotation", &t.transform.rotation, 5.f);
		b.vcurve("scale", "scale", &t.transform.scale, 0.05f);
	}

	if (auto* p = t.as<ParticleTrackData>()) {
		b.prefix = "emitter.";
		emitterProps(b, p->emitter);
	} else if (auto* bk = t.as<BakedParticleTrackData>()) {
		b.prefix = "baked.";
		b.section("Baked particles");
		b.text("cache", "cache file", &bk->cacheFile).readOnly = true;
		b.num("fps", "bake fps", &bk->fps, 1.f, 240.f, 1.f);
		Property& tex = b.text("texture", "texture", &bk->texture);
		tex.options = builtinParticleTextureNames();
		tex.isFile = true;
		b.num("stretch", "stretch", &bk->stretch, 0.f, 100.f, 0.05f);
		b.flag("loopCache", "loop cache", &bk->loopCache);
		// The rest of the look is the source emitter's and needs no re-bake.
		b.prefix = "baked.source.";
		lookProps(b, bk->source, true);
	} else if (auto* m = t.as<MeshTrackData>()) {
		b.prefix = "mesh.";
		b.section("Mesh");
		b.text("model", "model", &m->model).isFile = true;
		b.text("clipA", "clip A", &m->clipA);
		b.text("clipB", "clip B", &m->clipB);
		b.fcurve("clipBlend", "clip blend", &m->clipBlend, 0.f, 1.f);
		b.fcurve("speed", "speed", &m->speed, -100.f, 100.f, 0.05f);
		b.num("clipOffset", "clip offset", &m->clipOffset, -1000.f, 1000.f, 0.05f);
		b.flag("loop", "loop clips", &m->loop);
		b.num("emissive", "emissive", &m->emissive, 0.f, 100.f, 0.1f);
		b.flag("unlit", "unlit", &m->unlit);
		b.num("glass", "glass", &m->glass, 0.f, 1.f, 0.05f);
		b.num("frost", "frost", &m->frost, 0.f, 1.f, 0.05f);
	} else if (auto* s = t.as<SoundTrackData>()) {
		b.prefix = "sound.";
		b.section("Sound");
		b.text("file", "file", &s->file).isFile = true;
		b.fcurve("volume", "volume", &s->volume, 0.f, 4.f);
		b.num("pitch", "pitch", &s->pitch, 0.05f, 8.f, 0.05f);
		b.flag("loop", "loop", &s->loop);
	} else if (auto* f = t.as<ForceTrackData>()) {
		b.prefix = "force.";
		b.section("Force");
		b.enumeration("kind", "kind", &f->kind);
		b.fcurve("strength", "strength", &f->strength, -1000.f, 1000.f, 0.1f);
		b.num("radius", "radius", &f->radius, 0.f, 1000.f, 0.05f);
		b.enumeration("falloff", "falloff", &f->falloff);
		b.num("absorbRadius", "absorb radius", &f->absorbRadius, 0.f, 1000.f, 0.02f);
	} else if (auto* c = t.as<ColliderTrackData>()) {
		b.prefix = "collider.";
		b.section("Collider");
		b.enumeration("shape", "shape", &c->shape);
		if (c->shape == ColliderShape::Sphere) b.num("radius", "radius", &c->radius, 0.f, 1000.f, 0.05f);
		if (c->shape == ColliderShape::Box) {
			Property& size = b.vec3("size", "size", &c->size);
			size.min = 0.f;
			size.max = 1000.f;
		}
		b.flag("inside", c->shape == ColliderShape::Plane ? "flip side" : "keep inside", &c->inside);
		b.num("bounce", "bounce", &c->bounce, 0.f, 1.f, 0.05f);
		b.num("friction", "friction", &c->friction, 0.f, 1.f, 0.05f);
		b.num("lifeLoss", "life loss", &c->lifeLoss, 0.f, 1.f, 0.05f);
	} else if (auto* dc = t.as<DecalTrackData>()) {
		b.prefix = "decal.";
		b.section("Decal");
		Property& tex = b.text("texture", "texture", &dc->texture);
		tex.options = builtinParticleTextureNames();
		tex.isFile = true;
		Property& size = b.vec3("size", "size", &dc->size);
		size.min = 0.001f;
		size.max = 1000.f;
		b.integer("tilesX", "tiles across", &dc->tilesX, 1, 64);
		b.integer("tilesY", "tiles down", &dc->tilesY, 1, 64);
		b.fcurve("frame", "tile", &dc->frame, 0.f, 4095.f, 1.f);
		b.fcurve("erosion", "erosion", &dc->erosion, 0.f, 1.f);
		b.num("softEdge", "edge width", &dc->softEdge, 0.f, 1.f, 0.02f);
		b.flag("lit", "lit", &dc->lit);
		b.flag("meshes", "on meshes", &dc->meshes);
		b.num("maxSlope", "max slope", &dc->maxSlope, 0.f, 90.f, 5.f);
		b.section("Surface");
		b.text("reliefMap", "relief map", &dc->reliefMap).isFile = true;
		b.num("relief", "relief", &dc->relief, 0.f, 10.f, 0.1f);
		b.num("depth", "depth", &dc->depth, 0.f, 10.f, 0.01f);
		b.text("surfaceMap", "surface map", &dc->surfaceMap).isFile = true;
		b.num("roughness", "roughness", &dc->roughness, 0.f, 1.f, 0.05f);
		b.text("glowMap", "glow map", &dc->glowMap).isFile = true;
		b.fcurve("glow", "glow", &dc->glow, 0.f, 100.f);
	} else if (auto* r = t.as<RibbonTrackData>()) {
		b.prefix = "ribbon.";
		b.section("Ribbon");
		b.text("source", "follows particles", &r->source);
		Property& tex = b.text("texture", "texture", &r->texture);
		tex.options = builtinParticleTextureNames();
		tex.isFile = true;
		b.num("trail", "trail seconds", &r->trail, kMinTrail, kMaxTrail, 0.05f);
		b.num("width", "width", &r->width, 0.f, 100.f, 0.02f);
		b.enumeration("facing", "facing", &r->facing);
		b.enumeration("mapping", "texture fit", &r->mapping);
		b.num("tiling", "repeats", &r->tiling, 0.f, 100.f, 0.1f);
		b.fcurve("scroll", "scroll", &r->scroll, -100.f, 100.f, 0.1f);
		b.num("softEdge", "edge width", &r->softEdge, 0.f, 1.f, 0.02f);
		if (!r->source.empty()) {
			b.flag("particleColor", "particle colour", &r->particleColor);
			b.flag("particleSize", "particle size", &r->particleSize);
		}
		b.section("Over the trail");
		overLife(b.fcurve("widthOverTrail", "width over trail", &r->widthOverTrail, 0.f, 10.f));
		overLife(b.ccurve("colorOverTrail", "color over trail", &r->colorOverTrail));
		overLife(b.fcurve("erosionOverTrail", "erosion over trail", &r->erosionOverTrail, 0.f, 1.f));
	} else if (auto* l = t.as<LightTrackData>()) {
		b.prefix = "light.";
		b.section("Light");
		b.enumeration("kind", "kind", &l->kind);
		b.fcurve("intensity", "intensity", &l->intensity, 0.f, 1000.f, 0.1f);
		b.fcurve("range", "range", &l->range, 0.01f, 1000.f, 0.1f);
		if (l->kind == LightKind::Spot) {
			b.num("cone", "cone angle", &l->cone, 1.f, 89.f, 1.f);
			b.num("softness", "cone softness", &l->softness, 0.f, 1.f, 0.05f);
		}
		b.num("flicker", "flicker", &l->flicker, 0.f, 1.f, 0.05f);
		b.num("flickerSpeed", "flicker speed", &l->flickerSpeed, 0.f, 60.f, 0.5f);
	} else if (auto* ev = t.as<EventTrackData>()) {
		for (size_t i = 0; i < ev->events.size(); ++i) {
			EventKey& k = ev->events[i];
			b.prefix = "event" + std::to_string(i) + ".";
			b.section("Event " + std::to_string(i + 1));
			b.num("time", "time", &k.time, 0.f, 600.f, 0.05f);
			b.text("name", "name", &k.name);
			b.text("payload", "payload", &k.payload);
		}
	}
	return props;
}

const Property* findProperty(const std::vector<Property>& props, const std::string& id)
{
	for (const auto& p : props)
		if (p.id == id) return &p;
	return nullptr;
}

bool isCurve(const Property& p)
{
	return p.kind == PropKind::FloatCurve || p.kind == PropKind::Vec3Curve || p.kind == PropKind::ColorCurve;
}

int components(const Property& p)
{
	switch (p.kind) {
	case PropKind::Vec3:
	case PropKind::Vec3Curve: return 3;
	case PropKind::ColorCurve: return 4;
	default: return 1;
	}
}

glm::vec4 getValue(const Property& p, float t)
{
	switch (p.kind) {
	case PropKind::Float: return toVec4(*static_cast<float*>(p.ptr));
	case PropKind::Int: return toVec4(float(*static_cast<int*>(p.ptr)));
	case PropKind::Uint: return toVec4(float(*static_cast<uint32_t*>(p.ptr)));
	case PropKind::Bool: return toVec4(*static_cast<bool*>(p.ptr) ? 1.f : 0.f);
	case PropKind::Enum: return toVec4(float(*static_cast<uint8_t*>(p.ptr)));
	case PropKind::Vec3: return toVec4(*static_cast<glm::vec3*>(p.ptr));
	case PropKind::FloatCurve:
	case PropKind::Vec3Curve:
	case PropKind::ColorCurve: return withCurve(p, [&](auto& c) { return toVec4(c.eval(t)); });
	default: return glm::vec4(0.f);
	}
}

void setValue(const Property& p, float t, const glm::vec4& v)
{
	if (p.readOnly || !p.ptr) return;
	switch (p.kind) {
	case PropKind::Float: *static_cast<float*>(p.ptr) = clampTo(p, v.x); break;
	case PropKind::Int: *static_cast<int*>(p.ptr) = int(std::lround(clampTo(p, v.x))); break;
	case PropKind::Uint: *static_cast<uint32_t*>(p.ptr) = uint32_t(std::llround(double(clampTo(p, v.x)))); break;
	case PropKind::Bool: *static_cast<bool*>(p.ptr) = v.x != 0.f; break;
	case PropKind::Enum: setEnum(p, int(std::lround(v.x))); break;
	case PropKind::Vec3: *static_cast<glm::vec3*>(p.ptr) = glm::clamp(glm::vec3(v), glm::vec3(p.min), glm::vec3(p.max)); break;
	case PropKind::FloatCurve:
	case PropKind::Vec3Curve:
	case PropKind::ColorCurve:
		withCurve(p, [&](auto& c) {
			using T = std::decay_t<decltype(c.constant)>;
			T value;
			fromVec4(glm::clamp(v, glm::vec4(p.min), glm::vec4(p.max)), value);
			if (c.animated()) c.setKey(t, value, Interp::Smooth);	// an existing key keeps its interpolation
			else c.constant = value;
		});
		break;
	default: break;
	}
}

void setComponent(const Property& p, float t, int component, float value)
{
	glm::vec4 v = getValue(p, t);
	v[std::clamp(component, 0, 3)] = value;
	setValue(p, t, v);
}

std::string getText(const Property& p)
{
	if (p.kind == PropKind::Text && p.ptr) return *static_cast<std::string*>(p.ptr);
	if (p.kind == PropKind::Enum) {
		const int i = getEnum(p);
		return i >= 0 && size_t(i) < p.options.size() ? p.options[size_t(i)] : std::string();
	}
	return {};
}

void setText(const Property& p, const std::string& text)
{
	if (p.readOnly || !p.ptr) return;
	if (p.kind == PropKind::Text) *static_cast<std::string*>(p.ptr) = text;
	else if (p.kind == PropKind::Enum) {
		for (size_t i = 0; i < p.options.size(); ++i)
			if (p.options[i] == text) setEnum(p, int(i));
	}
}

int getEnum(const Property& p)
{
	return p.kind == PropKind::Enum && p.ptr ? int(*static_cast<uint8_t*>(p.ptr)) : -1;
}

void setEnum(const Property& p, int index)
{
	if (p.kind != PropKind::Enum || !p.ptr || p.readOnly) return;
	if (index < 0 || size_t(index) >= p.options.size()) return;
	*static_cast<uint8_t*>(p.ptr) = uint8_t(index);
}

bool getBool(const Property& p) { return p.kind == PropKind::Bool && p.ptr && *static_cast<bool*>(p.ptr); }

void setBool(const Property& p, bool v)
{
	if (p.kind == PropKind::Bool && p.ptr && !p.readOnly) *static_cast<bool*>(p.ptr) = v;
}

bool curveAnimated(const Property& p)
{
	return isCurve(p) && withCurve(p, [](auto& c) { return c.animated(); });
}

size_t keyCount(const Property& p)
{
	return isCurve(p) ? withCurve(p, [](auto& c) { return c.keys.size(); }) : 0;
}

float keyTime(const Property& p, size_t i)
{
	return withCurve(p, [&](auto& c) { return i < c.keys.size() ? c.keys[i].time : 0.f; });
}

float keyValue(const Property& p, size_t i, int component)
{
	return withCurve(p, [&](auto& c) { return i < c.keys.size() ? toVec4(c.keys[i].value)[component] : 0.f; });
}

Interp keyInterp(const Property& p, size_t i)
{
	return withCurve(p, [&](auto& c) { return i < c.keys.size() ? c.keys[i].interp : Interp::Linear; });
}

size_t addKey(const Property& p, float t)
{
	if (!isCurve(p)) return 0;
	return withCurve(p, [&](auto& c) {
		const auto v = c.eval(t);
		Interp interp = Interp::Smooth;
		if (!c.keys.empty()) {
			// keep the interpolation of the segment the key splits
			size_t prev = 0;
			for (size_t k = 0; k < c.keys.size(); ++k)
				if (c.keys[k].time <= t) prev = k;
			interp = c.keys[prev].interp;
		}
		return c.setKey(t, v, interp);
	});
}

size_t moveKey(const Property& p, size_t i, float time, int component, float value)
{
	return withCurve(p, [&](auto& c) -> size_t {
		if (i >= c.keys.size()) return i;
		c.keys[i].time = time;
		glm::vec4 v = toVec4(c.keys[i].value);
		v[std::clamp(component, 0, 3)] = std::clamp(value, p.min, p.max);
		fromVec4(v, c.keys[i].value);
		return c.sort(i);
	});
}

void setKeyInterp(const Property& p, size_t i, Interp interp)
{
	withCurve(p, [&](auto& c) {
		if (i < c.keys.size()) c.keys[i].interp = interp;
	});
}

void removeKey(const Property& p, size_t i)
{
	withCurve(p, [&](auto& c) {
		if (i >= c.keys.size()) return;
		if (c.keys.size() == 1) c.constant = c.keys[0].value;	// last key: keep its value
		c.keys.erase(c.keys.begin() + std::ptrdiff_t(i));
	});
}

void clearKeys(const Property& p, float t)
{
	if (isCurve(p)) withCurve(p, [&](auto& c) { c.flatten(t); });
}

int keyAt(const Property& p, float t, float eps)
{
	if (!isCurve(p)) return -1;
	return withCurve(p, [&](auto& c) {
		for (size_t k = 0; k < c.keys.size(); ++k)
			if (std::abs(c.keys[k].time - t) <= eps) return int(k);
		return -1;
	});
}

} // namespace fx
