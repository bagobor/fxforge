// for VkPhysicalDevicePortabilitySubsetFeaturesKHR in gamegui's header
#define VK_ENABLE_BETA_EXTENSIONS

#include "editor/gui_host.h"

#include <guilib/guilib.h>
#include <guilib/src/menu.h>
#ifndef FXFORGE_NO_VULKAN
#include <guiplatform/renderer_vulkan.h>
#endif

#include <lua.h>
#include <lualib.h>

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>

namespace fx {

// ---------------------------------------------------------------------------
// file system and log
// ---------------------------------------------------------------------------

/// Reads GUI files from several folders, first match wins. The data files
/// name each other with Windows separators.
struct GuiHost::Fs : gui::filesystem {
	explicit Fs(const std::vector<std::string>& dirs)
	{
		for (std::string d : dirs) {
			if (!d.empty() && d.back() != '/')
				d += '/';
			m_roots.push_back(d);
		}
	}

	bool read(std::string name, std::string& out)
	{
		for (char& c : name)
			if (c == '\\') c = '/';
		for (const std::string& root : m_roots) {
			FILE* f = std::fopen((root + name).c_str(), "rb");
			if (!f)
				continue;
			char buf[8192];
			size_t n;
			while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
				out.append(buf, n);
			std::fclose(f);
			return true;
		}
		return false;
	}

	std::string load_text(const std::string& name) override
	{
		std::string out;
		read(name, out);
		return out;
	}

	gui::data_ptr load_binary(const std::string& name) override
	{
		std::string bytes;
		if (!read(name, bytes) || bytes.empty())
			return gui::data_ptr();
		gui::data_ptr out(new gui::data);
		out->ptr = new char[bytes.size()];
		out->size = bytes.size();
		std::memcpy(out->ptr, bytes.data(), bytes.size());
		return out;
	}
};

struct GuiHost::Log : gui::log {
	void write(level l, const std::string& msg) override
	{
		// gamegui is chatty at system level; keep warnings and errors
		if (l >= warning)
			std::cerr << "[gui] " << msg << "\n";
	}
};

// ---------------------------------------------------------------------------
// Lua
// ---------------------------------------------------------------------------

namespace {

GuiHost* hostOf(lua_State* L) { return static_cast<GuiHost*>(lua_touserdata(L, lua_upvalueindex(1))); }

std::string argString(lua_State* L, int i)
{
	size_t len = 0;
	const char* s = lua_tolstring(L, i, &len);
	return s ? std::string(s, len) : std::string();
}

int luaCmd(lua_State* L)
{
	const int n = lua_gettop(L);
	std::vector<std::string> args;
	for (int i = 2; i <= n; ++i)
		args.push_back(argString(L, i));
	hostOf(L)->dispatchCommand(argString(L, 1), args);
	return 0;
}

int luaDraw(lua_State* L)
{
	hostOf(L)->dispatchDraw(argString(L, 1));
	return 0;
}

int luaMenu(lua_State* L)
{
	hostOf(L)->dispatchCommand("menu", { argString(L, 1), argString(L, 2) });
	return 0;
}

std::string luaQuote(const std::string& s)
{
	std::string out = "\"";
	for (char c : s) {
		if (c == '"' || c == '\\') out += '\\';
		if (c == '\n') {
			out += "\\n";
			continue;
		}
		out += c;
	}
	return out + "\"";
}

/// GLFW keys to the Windows virtual-key codes gamegui uses.
bool translateKey(int key, gui::EventArgs::Keys& out)
{
	using K = gui::EventArgs;
	if ((key >= GLFW_KEY_A && key <= GLFW_KEY_Z) || (key >= GLFW_KEY_0 && key <= GLFW_KEY_9)) {
		out = K::Keys(key);
		return true;
	}
	if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F24) {
		out = K::Keys(K::K_F1 + (key - GLFW_KEY_F1));
		return true;
	}
	switch (key) {
	case GLFW_KEY_BACKSPACE: out = K::K_BACK; break;
	case GLFW_KEY_TAB: out = K::K_TAB; break;
	case GLFW_KEY_ENTER:
	case GLFW_KEY_KP_ENTER: out = K::K_RETURN; break;
	case GLFW_KEY_LEFT_SHIFT:
	case GLFW_KEY_RIGHT_SHIFT: out = K::K_SHIFT; break;
	case GLFW_KEY_LEFT_CONTROL:
	case GLFW_KEY_RIGHT_CONTROL: out = K::K_CONTROL; break;
	case GLFW_KEY_LEFT_ALT:
	case GLFW_KEY_RIGHT_ALT: out = K::K_MENU; break;
	case GLFW_KEY_ESCAPE: out = K::K_ESCAPE; break;
	case GLFW_KEY_SPACE: out = K::K_SPACE; break;
	case GLFW_KEY_PAGE_UP: out = K::K_PRIOR; break;
	case GLFW_KEY_PAGE_DOWN: out = K::K_NEXT; break;
	case GLFW_KEY_END: out = K::K_END; break;
	case GLFW_KEY_HOME: out = K::K_HOME; break;
	case GLFW_KEY_LEFT: out = K::K_LEFT; break;
	case GLFW_KEY_UP: out = K::K_UP; break;
	case GLFW_KEY_RIGHT: out = K::K_RIGHT; break;
	case GLFW_KEY_DOWN: out = K::K_DOWN; break;
	case GLFW_KEY_INSERT: out = K::K_INSERT; break;
	case GLFW_KEY_DELETE: out = K::K_DELETE; break;
	default: return false;
	}
	return true;
}

} // namespace

GuiHost::GuiHost() = default;
GuiHost::~GuiHost() { shutdown(); }

#ifndef FXFORGE_NO_VULKAN
bool GuiHost::init(vk::Context& ctx, const std::vector<std::string>& dataDirs, int width, int height, float pixelScale,
	std::string& error)
{
	gui::vulkan_platform::VulkanInitInfo info;
	info.physicalDevice = ctx.device().physical;
	info.device = ctx.device().device;
	info.queueFamily = ctx.device().queueFamily;
	info.queue = ctx.device().queue;
	info.renderPass = ctx.renderPass();
	info.framesInFlight = vk::Context::kFramesInFlight;
	info.portabilitySwizzle = ctx.portabilitySwizzle();
	auto make = [this, &info](std::shared_ptr<gui::filesystem> fs) -> std::shared_ptr<gui::RenderDevice> {
		auto device = std::make_shared<gui::vulkan_platform::RenderDeviceVulkan>(fs, info);
		if (!device->isValid())
			return nullptr;
		m_vulkan = device.get();
		return device;
	};
	if (!init(make, dataDirs, width, height, pixelScale, error)) {
		if (!m_device) error = "gamegui Vulkan device could not be created";
		return false;
	}
	return true;
}
#endif

bool GuiHost::init(const DeviceFactory& makeDevice, const std::vector<std::string>& dataDirs, int width, int height,
	float pixelScale, std::string& error)
{
	m_width = width;
	m_height = height;
	m_pixelScale = pixelScale;
	m_fs = std::make_shared<Fs>(dataDirs);
	m_log = std::make_unique<Log>();
	m_device = makeDevice(m_fs);
	if (!m_device) {
		error = "no gamegui render device";
		return false;
	}
	m_device->setViewport({ 0, 0, unsigned(width), unsigned(height) });
	m_renderer = std::make_shared<gui::Renderer>(*m_device, m_fs);
	m_renderer->setPixelScale(pixelScale);
	m_system = std::make_shared<gui::System>(*m_renderer, "default", nullptr, *m_log);
	m_system->getCursor().setType("CursorNormal");

	// a white image for the painter's solid shapes
	const uint8_t white[4 * 4 * 4] = {
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
		255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255 };
	gui::TexturePtr tex = m_renderer->createTexture(white, sizeof(white), 4, 4, gui::Texture::PF_RGBA8888);
	m_imageset = std::make_unique<gui::Imageset>("fxeditor");
	gui::SubImage sub{};
	sub.m_ordinal = m_imageset->AppendTexture(tex);
	// the middle texel only, so filtering never reaches an edge
	sub.m_src = gui::Rect(1.f, 1.f, 3.f, 3.f);
	sub.m_crop = gui::Rect(0.f, 0.f, 0.f, 0.f);
	sub.m_offset = gui::point(0.f, 0.f);
	gui::Image::SubImages subs{ sub };
	m_imageset->DefineImage("white", gui::Size(2.f, 2.f), subs);
	m_white = m_imageset->GetImage("white");

	// the distance field shapes: rounded boxes, circles and diamonds
	if (gui::TexturePtr field = m_renderer->createTexture("imageset/shapes_field.png"))
		m_shapes = std::make_unique<ShapeImages>(*m_imageset, m_imageset->AppendTexture(field), field->getWidth());
	else
		std::cerr << "fxforge: imageset/shapes_field.png not found; drawing shapes without distance fields\n";

	m_font = m_system->getWindowManager().getFont("editor");
	m_small = m_system->getWindowManager().getFont("editorsmall");
	if (!m_font)
		m_font = m_system->getWindowManager().getFont("");
	if (!m_white || !m_font) {
		error = "gamegui data not found (fonts / white image)";
		return false;
	}
	installLua();
	return true;
}

void GuiHost::shutdown()
{
	if (m_system) {
		m_system.reset();
		m_shapes.reset();
		m_imageset.reset();
		m_renderer.reset();
		m_device.reset();
		m_vulkan = nullptr;
	}
}

void GuiHost::installLua()
{
	lua_State* L = m_system->getScriptSystem().getLuaState();
	lua_getfield(L, LUA_REGISTRYINDEX, "gamegui.environment");
	if (!lua_istable(L, -1)) {
		lua_pop(L, 1);
		lua_pushvalue(L, LUA_GLOBALSINDEX);
	}
	lua_newtable(L);
	const struct { const char* name; lua_CFunction fn; } fns[] = {
		{ "cmd", luaCmd }, { "draw", luaDraw }, { "menu", luaMenu } };
	for (const auto& f : fns) {
		lua_pushlightuserdata(L, this);
		lua_pushcclosure(L, f.fn, f.name, 1);
		lua_rawsetfield(L, -2, f.name);
	}
	lua_rawsetfield(L, -2, "fx");
	lua_pop(L, 1);
}

bool GuiHost::loadLayout(const std::string& file)
{
	gui::WindowBase* w = m_system->loadXml(file);
	return w != nullptr;
}

void GuiHost::resize(int width, int height)
{
	m_width = width;
	m_height = height;
	m_device->setViewport({ 0, 0, unsigned(width), unsigned(height) });
	gui::event e{};
	e.type = gui::event_viewport_resize;
	m_system->handle_event(e);
}

bool GuiHost::setPixelScale(float scale)
{
	constexpr int kScaleRestFrames = 12;
	m_scaleHeld = scale == m_wantedScale ? m_scaleHeld + 1 : 0;
	m_wantedScale = scale;
	if (scale == m_pixelScale)
		return true;
	// At a fractional density the framebuffer is rounded to a whole pixel, so
	// the ratio moves a little with every resize. Glyphs made for the old
	// ratio come out unevenly spaced, but making them again on every frame of
	// a drag stalls it: wait until the window rests.
	const bool rounding = std::abs(scale - m_pixelScale) * float(m_width) < 2.f;
	if (rounding && m_scaleHeld < kScaleRestFrames)
		return false;
	m_pixelScale = scale;
	m_system->getWindowManager().setPixelScale(scale);
	return true;
}

#ifndef FXFORGE_NO_VULKAN
void GuiHost::beginFrame(VkCommandBuffer cmd, uint32_t frameIndex, VkExtent2D extent)
{
	if (m_vulkan) m_vulkan->beginFrame(cmd, frameIndex, extent);
}
#endif

void GuiHost::update(float dt)
{
	m_system->tick(dt);
	m_system->draw();
}

void GuiHost::render()
{
	m_renderer->setOriginalSize(gui::Size(float(m_width), float(m_height)));
	m_system->render();
}

#ifndef FXFORGE_NO_VULKAN
void GuiHost::endFrame()
{
	if (m_vulkan) m_vulkan->endFrame();
}

VkCommandBuffer GuiHost::commandBuffer() const { return m_vulkan ? m_vulkan->currentCommandBuffer() : VK_NULL_HANDLE; }
#endif

bool GuiHost::mouseMove(float x, float y)
{
	m_mouseX = x;
	m_mouseY = y;
	gui::event e{};
	e.type = gui::event_mouse | gui::mouse_move;
	e.mouse.x = int(x);
	e.mouse.y = int(y);
	return m_system->handle_event(e);
}

bool GuiHost::mouseButton(int button, bool down)
{
	static const int map[] = { gui::button_left, gui::button_right, gui::button_middle };
	if (button < 0 || button > 2)
		return false;
	gui::event e{};
	e.type = gui::event_mouse | gui::mouse_button | (down ? gui::event_key_down : gui::event_key_up);
	e.mouse.button = map[button];
	e.mouse.x = int(m_mouseX);
	e.mouse.y = int(m_mouseY);
	return m_system->handle_event(e);
}

bool GuiHost::mouseWheel(float delta)
{
	gui::event e{};
	e.type = gui::event_mouse | gui::mouse_wheel;
	e.mouse.delta = int(delta * 120.f);
	return m_system->handle_event(e);
}

bool GuiHost::key(int glfwKey, bool down)
{
	gui::EventArgs::Keys k;
	if (!translateKey(glfwKey, k))
		return false;
	gui::event e{};
	e.type = gui::event_keyboard | (down ? gui::event_key_down : gui::event_key_up);
	e.keyboard.key = k;
	return m_system->handle_event(e);
}

bool GuiHost::character(unsigned cp)
{
	gui::event e{};
	e.type = gui::event_char;
	e.text.code = cp;
	return m_system->handle_event(e);
}

void GuiHost::focusLost()
{
	gui::event e{};
	e.type = gui::event_focus;
	m_system->handle_event(e);
}

std::string GuiHost::windowAt(float x, float y) const
{
	gui::WindowBase* w = m_system->getTargetWindow(gui::point(x, y));
	if (!w)
		return {};
	if (std::strcmp(w->getType(), "Menu") == 0)
		return "#menu";
	return w->getName();
}

bool GuiHost::textInputActive() const
{
	gui::WindowBase* w = m_system->getWindowWithFocus();
	return w && std::strcmp(w->getType(), "Editbox") == 0;
}

bool GuiHost::menuVisible() const
{
	gui::Menu* m = m_system->getMenu();
	return m && m->getVisible();
}

bool GuiHost::animating() const { return m_system->animator().hasTracks(); }

void GuiHost::hideMenu()
{
	if (menuVisible())
		exec("gui.menu:hide()");
}

void GuiHost::showCursor(bool on) { m_system->setShowCursor(on); }

void GuiHost::showMenu(const std::string& id, const std::vector<std::string>& items, const Box* anchor)
{
	std::string list = "{";
	for (size_t i = 0; i < items.size(); ++i)
		list += (i ? "," : "") + luaQuote(items[i]);
	list += "}";
	std::string at;
	if (anchor)
		at = ", { x = " + std::to_string(anchor->x0) + ", top = " + std::to_string(anchor->y0) + ", bottom = "
			+ std::to_string(anchor->y1) + ", width = " + std::to_string(anchor->x1 - anchor->x0) + " }";
	exec("Editor.menu(" + luaQuote(id) + ", " + list + at + ")");
}

bool GuiHost::exec(const std::string& lua, const std::string& chunkName)
{
	gui::ScriptSystem& s = m_system->getScriptSystem();
	if (!s.ExecuteString(lua, chunkName)) {
		std::cerr << "[lua] " << s.GetLastError() << "\n";
		return false;
	}
	return true;
}

gui::WindowBase* GuiHost::find(const std::string& name) const { return m_system->find(name); }

void GuiHost::setText(const std::string& window, const std::string& text)
{
	if (auto* l = dynamic_cast<gui::Label*>(find(window)))
		if (l->getText() != text)
			l->setText(text);
}

void GuiHost::setArea(const std::string& window, const Box& b)
{
	if (gui::WindowBase* w = find(window))
		w->setArea(gui::Rect(b.x0, b.y0, b.x1, b.y1));
}

void GuiHost::setVisible(const std::string& window, bool visible)
{
	if (gui::WindowBase* w = find(window))
		if (w->getVisible() != visible)
			w->setVisible(visible);
}

Box GuiHost::area(const std::string& window) const
{
	gui::WindowBase* w = find(window);
	if (!w)
		return {};
	const gui::Rect a = w->getArea();
	const gui::point p = w->transformToRootCoord(a.getPosition());
	return { p.x, p.y, p.x + a.getWidth(), p.y + a.getHeight() };
}

Painter GuiHost::painter(const Box& clip)
{
	Painter p;
	p.begin(*m_renderer, m_white, m_shapes.get(), m_font, m_small, clip);
	return p;
}

void GuiHost::dispatchCommand(const std::string& name, const std::vector<std::string>& args)
{
	if (m_onCommand)
		m_onCommand(name, args);
}

void GuiHost::dispatchDraw(const std::string& panel)
{
	if (m_onDraw)
		m_onDraw(panel, area(panel));
}

} // namespace fx
