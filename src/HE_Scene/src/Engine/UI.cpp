// Engine::UI (Thema 360, UI.md). Widget, Hud, Theme, Cursor and Dialog forward to
// HE::impl; the element rows read and write the live element through the
// caller's WidgetManager, the way a graph's Get/Set Property nodes do.
#include <Engine/UI/Widget.h>
#include <Engine/UI/Hud.h>
#include <Engine/UI/Theme.h>
#include <Engine/UI/Cursor.h>
#include <Engine/UI/Dialog.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/UISystem.h"
#include "HorizonScene/Components/UIElementComponent.h"
#include "HorizonScene/Components/UIImageComponent.h"
#include "ContentManager/ContentManager.h"
#include "UIWidget/WidgetManager.h"
#include "HorizonScene/ScriptContext.h"
#include <cctype>

namespace Engine {

namespace wi = HE::impl::widget;

namespace {

// WidgetElement handles: WidgetManager's table (one number per (widget, element)
// pair), so the handle an Event node's Element pin carries is this one.
struct ElementKey { uint32_t widget = 0; int elem = 0; };

::Engine::WidgetElement intern(uint32_t widget, int elem)
{ return ::Engine::WidgetElement(WidgetManager::elementHandle(static_cast<int>(widget), elem)); }

ElementKey keyOf(::Engine::WidgetElement e)
{
    int widget = 0, elem = 0;
    WidgetManager::elementOfHandle(e.id(), widget, elem);
    return { static_cast<uint32_t>(widget), elem };
}

WidgetManager* manager() { return detail::ctx().world ? &detail::ctx().world->widgets() : nullptr; }

// The live element behind a handle, or null (gone widget, no world).
const HE::UIElement* live(::Engine::WidgetElement e, ElementKey& k)
{
    k = keyOf(e);
    WidgetManager* m = manager();
    const HE::UIWidgetTree* t = m && k.widget ? m->tree(static_cast<int>(k.widget)) : nullptr;
    return t ? t->find(k.elem) : nullptr;
}

bool has(const HE::UIElement& el, const char* prop, HE::UIPropType type)
{
    for (const HE::UIPropDesc& d : el.allProperties())
        if (d.name == prop && d.type == type) return true;
    return false;
}

// The designer row a WidgetProperty names on this element ("TextColor" → "Text Color").
std::string designerName(const HE::UIElement& el, UI::WidgetProperty p)
{
    const std::string& want = enumName(p);
    for (const HE::UIPropDesc& d : el.allProperties())
    {
        std::string bare;
        for (char ch : d.name) if (ch != ' ') bare += ch;
        if (bare == want) return d.name;
    }
    return {};
}

// Where an element's text lives: its own Text or Label, else (a Button) the
// caption Text that is its first child.
const HE::UIElement* textHolder(const HE::UIElement& el, const HE::UIWidgetTree& t, const char*& prop)
{
    for (const char* p : { "Text", "Label" })
        if (has(el, p, HE::UIPropType::String)) { prop = p; return &el; }
    for (int c : t.childrenOf(el.id))
        if (const HE::UIElement* ch = t.find(c); ch && has(*ch, "Text", HE::UIPropType::String))
        { prop = "Text"; return ch; }
    return nullptr;
}

bool tween(::Engine::WidgetElement e, UI::WidgetProperty p, const HE::UIPropValue& to, float seconds, UI::UIEase ease)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    const std::string prop = el ? designerName(*el, p) : std::string();
    return !prop.empty() && manager()->animate(static_cast<int>(k.widget), k.elem, prop, to, seconds,
                                               static_cast<HE::UIEase>(ease));
}

bool setAsset(::Engine::WidgetElement e, const char* prop, HE::AssetType type, const std::string& path)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    if (!el || !has(*el, prop, HE::UIPropType::String)) return false;
    ContentManager* content = detail::ctx().content;
    if (!path.empty() && (!content || content->assetType(content->loadAsset(path)) != type)) return false;
    return manager()->setElementProp(static_cast<int>(k.widget), k.elem, prop, HE::UIPropValue::ofString(path));
}

} // namespace

namespace detail {

WidgetElement widgetElementOfCaller(int element)
{
    HE::impl::Ctx& c = ctx();
    if (!c.world || element == 0) return {};
    const WidgetManager& m = c.world->widgets();
    return intern(static_cast<uint32_t>(m.widgetIdForScript(c.self)), m.hostElementId(c.self, element));
}

bool widgetPropertyOf(const std::string& designerName, UI::WidgetProperty& out)
{
    std::string bare;
    for (char ch : designerName) if (ch != ' ') bare += ch;
    return enumFromName(bare, out);
}

} // namespace detail

namespace UI {

static_assert(static_cast<int>(HE::UIEase::COUNT) == 8, "UI::UIEase mirrors HE::UIEase");
static_assert(static_cast<int>(HE::UIAnimDirection::COUNT) == 3, "UI::WidgetAnimDirection mirrors HE::UIAnimDirection");

namespace {
int  w(::Engine::Widget x) { return static_cast<int>(x.id()); }
HE::impl::Ctx& c() { return detail::ctx(); }
const char* dirName(WidgetAnimDirection d) { return HE::uiAnimDirectionName(static_cast<HE::UIAnimDirection>(d)); }
}

::Engine::Widget Widget::create(const Content::WidgetAsset& a)
{
    const int id = wi::create(c(), a.path());
    // Made inside a Lua/Python callback: that script owns it and hears its events.
    if (id && c().world)
        if (const uint64_t caller = ScriptContext::callingInstance())
            c().world->widgets().setScriptOwner(id, caller);
    return ::Engine::Widget(static_cast<uint32_t>(id));
}
void Widget::destroy(::Engine::Widget x)   { wi::destroy(c(), w(x)); }
void Widget::show(::Engine::Widget x)      { wi::show(c(), w(x)); }
void Widget::hide(::Engine::Widget x)      { wi::hide(c(), w(x)); }
bool Widget::isVisible(::Engine::Widget x) { return wi::isVisible(c(), w(x)); }
void Widget::setZOrder(::Engine::Widget x, int z) { wi::setZOrder(c(), w(x), z); }
bool Widget::callFunction(::Engine::Widget x, const std::string& n) { return wi::callFunction(c(), w(x), n); }
bool Widget::isDesignTime() { return wi::isDesignTime(c()); }
void Widget::showModal(::Engine::Widget x) { wi::showModal(c(), w(x)); }
void Widget::openPopup(::Engine::Widget x, Vec2 p) { wi::openPopup(c(), w(x), p.x, p.y); }
void Widget::openPopupAtPointer(::Engine::Widget x) { wi::openPopupAtPointer(c(), w(x)); }
bool Widget::closeTopLayer() { return wi::closeTopLayer(c()); }

bool Widget::removeChild(::Engine::Widget x, ::Engine::Widget ch) { return wi::removeChild(c(), w(x), w(ch)); }
int  Widget::clearChildren(::Engine::Widget x, const std::string& p) { return wi::clearChildren(c(), w(x), p); }
::Engine::Widget Widget::child(::Engine::Widget x, const std::string& e) { return ::Engine::Widget(wi::childRef(c(), w(x), e)); }
::Engine::WidgetElement Widget::element(::Engine::Widget x, const std::string& name)
{
    WidgetManager* m = manager();
    const HE::UIWidgetTree* t = m ? m->tree(w(x)) : nullptr;
    if (!t || name.empty()) return {};
    for (const auto& el : t->elements)
        if (el && el->name == name) return intern(x.id(), el->id);
    return {};
}
::Engine::WidgetElement Widget::focusedElement(::Engine::Widget x)
{
    WidgetManager* m = manager();
    // A hidden widget keeps the focus for when it is shown again, but no key reaches it.
    const int elem = m && m->isVisible(w(x)) && m->focusedWidget() == w(x) ? m->focusedElement() : 0;
    return elem ? intern(x.id(), elem) : ::Engine::WidgetElement{};
}

::Engine::Widget Widget::ofScript(const ::Engine::Object& script)
{
    WidgetManager* m = manager();
    return ::Engine::Widget(m ? static_cast<uint32_t>(m->widgetIdForScript(script.id())) : 0u);
}

bool Widget::setListCount(::Engine::Widget x, const std::string& l, int n) { return wi::setListCount(c(), w(x), l, n); }
int  Widget::listCount(::Engine::Widget x, const std::string& l) { return wi::listCount(c(), w(x), l); }
::Engine::Widget Widget::listRow(::Engine::Widget x, const std::string& l, int i)
{ return ::Engine::Widget(static_cast<uint32_t>(wi::listRow(c(), w(x), l, i))); }
bool Widget::refreshList(::Engine::Widget x, const std::string& l) { return wi::refreshList(c(), w(x), l); }
bool Widget::openMenu(::Engine::Widget x, const std::string& m) { return wi::openMenu(c(), w(x), m); }
bool Widget::showToast(::Engine::Widget x, const std::string& n, const std::string& t) { return wi::showToast(c(), w(x), n, t); }
::Engine::Widget Widget::ofEntity(const ::Engine::Entity& e)
{ return ::Engine::Widget(static_cast<uint32_t>(wi::ofEntity(c(), e.id()))); }
bool Widget::setListSelected(::Engine::Widget x, const std::string& l, int i, bool s) { return wi::setListSelected(c(), w(x), l, i, s); }
int  Widget::selectedIndex(::Engine::Widget x, const std::string& l) { return wi::listSelected(c(), w(x), l); }
bool Widget::scrollListToItem(::Engine::Widget x, const std::string& l, int i) { return wi::scrollListToItem(c(), w(x), l, i); }
// The ListView's "Selection" row: 0 None, 1 Single, 2 Multiple.
ListSelectionMode Widget::selectionMode(::Engine::Widget x, const std::string& l)
{
    ElementKey k;
    const HE::UIElement* el = live(element(x, l), k);
    if (!el || !has(*el, "Selection", HE::UIPropType::Int)) return ListSelectionMode::None;
    const int v = el->getPropAny("Selection").i;
    return v >= 0 && v <= 2 ? static_cast<ListSelectionMode>(v) : ListSelectionMode::None;
}
bool Widget::setSelectionMode(::Engine::Widget x, const std::string& l, ListSelectionMode mode)
{
    ElementKey k;
    const HE::UIElement* el = live(element(x, l), k);
    if (!el || !has(*el, "Selection", HE::UIPropType::Int)) return false;
    // Cleared first: with None set, setListSelected does nothing.
    if (mode == ListSelectionMode::None) wi::setListSelected(c(), w(x), l, -1, false);
    return manager()->setElementProp(w(x), k.elem, "Selection", HE::UIPropValue::ofInt(static_cast<int>(mode)));
}

bool Widget::playClip(::Engine::Widget x, const std::string& clip, bool restore, WidgetAnimDirection d)
{ return wi::playAnimation(c(), w(x), clip, restore, dirName(d)); }
bool Widget::playClipLooped(::Engine::Widget x, const std::string& clip, bool loop, WidgetAnimDirection d)
{ return wi::playAnimationLooped(c(), w(x), clip, loop, dirName(d)); }
int  Widget::stopClip(::Engine::Widget x, const std::string& clip) { return wi::stopAnimationClip(c(), w(x), clip); }
bool Widget::isClipPlaying(::Engine::Widget x, const std::string& clip) { return wi::isPlayingAnimation(c(), w(x), clip); }
int  Widget::stopAllAnimations(::Engine::Widget x) { return wi::stopAllAnimations(c(), w(x)); }
int  Widget::restoreOriginalState(::Engine::Widget x) { return wi::restoreOriginalState(c(), w(x)); }

::Engine::Widget Widget::self() const
{ return ::Engine::Widget(HE::impl::widgetOrSelf(c(), 0u, "UI.Widget.self")); }

namespace WidgetElement {

std::string name(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el ? el->name : std::string();
}
::Engine::WidgetElement parent(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el ? intern(k.widget, el->parentId) : ::Engine::WidgetElement{};
}
std::string text(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    const char* prop = nullptr;
    const HE::UIElement* h = el ? textHolder(*el, *manager()->tree(static_cast<int>(k.widget)), prop) : nullptr;
    return h ? h->getPropAny(prop).s : std::string();
}
void setText(::Engine::WidgetElement e, const std::string& t)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    const char* prop = nullptr;
    if (const HE::UIElement* h = el ? textHolder(*el, *manager()->tree(static_cast<int>(k.widget)), prop) : nullptr)
        manager()->setElementProp(static_cast<int>(k.widget), h->id, prop, HE::UIPropValue::ofString(t));
}
void setVisible(::Engine::WidgetElement e, bool v)
{
    ElementKey k;
    if (live(e, k)) manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Visible", HE::UIPropValue::ofBool(v));
}
bool isEnabled(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el && el->enabled;
}
void setEnabled(::Engine::WidgetElement e, bool v)
{
    ElementKey k;
    if (live(e, k)) manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Enabled", HE::UIPropValue::ofBool(v));
}
float opacity(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el ? el->renderOpacity : 0.0f;
}
void setOpacity(::Engine::WidgetElement e, float v)
{
    ElementKey k;
    if (!live(e, k)) return;
    // Or a fade still running would write over it on the next tick.
    manager()->stopAnimations(static_cast<int>(k.widget), k.elem, "Render Opacity");
    manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Render Opacity", HE::UIPropValue::ofFloat(v));
}
bool setImage(::Engine::WidgetElement e, const Content::TextureAsset& t)     { return setAsset(e, "Texture", HE::AssetType::Texture, t.path()); }
bool setMaterial(::Engine::WidgetElement e, const Content::MaterialAsset& m) { return setAsset(e, "Material", HE::AssetType::Material, m.path()); }
bool setFont(::Engine::WidgetElement e, const Content::FontAsset& f)         { return setAsset(e, "Font", HE::AssetType::Font, f.path()); }
bool focus(::Engine::WidgetElement e)
{
    ElementKey k;
    return live(e, k) && manager()->focusIfUsable(static_cast<int>(k.widget), k.elem);
}
void setItems(::Engine::WidgetElement e, const std::vector<std::string>& items)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    if (!el || !has(*el, "Options", HE::UIPropType::StringList)) return;
    HE::UIPropValue v; v.type = HE::UIPropType::StringList; v.list = items;
    const int sel = el->getPropAny("Selected Index").i;
    manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Options", v);
    if (sel >= static_cast<int>(items.size()))
        manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Selected Index", HE::UIPropValue::ofInt(-1));
}
int selectedIndex(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    if (!el) return -1;
    if (has(*el, "Selected Index", HE::UIPropType::Int)) return el->getPropAny("Selected Index").i;
    if (has(*el, "Selected", HE::UIPropType::Int)) return el->getPropAny("Selected").i;
    if (has(*el, "Selection", HE::UIPropType::Int))   // a ListView: its selection is the manager's
        return wi::listSelected(detail::ctx(), static_cast<int>(k.widget), el->name);
    return -1;
}
std::string selectedText(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    if (!el || !has(*el, "Options", HE::UIPropType::StringList)) return {};
    const std::vector<std::string> opts = el->getPropAny("Options").list;
    const int i = el->getPropAny("Selected Index").i;
    return i >= 0 && i < static_cast<int>(opts.size()) ? opts[static_cast<size_t>(i)] : std::string();
}
float value(::Engine::WidgetElement e)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el && has(*el, "Value", HE::UIPropType::Float) ? el->getPropAny("Value").f : 0.0f;
}
void setValue(::Engine::WidgetElement e, float v)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    if (el && has(*el, "Value", HE::UIPropType::Float))
        manager()->setElementProp(static_cast<int>(k.widget), k.elem, "Value", HE::UIPropValue::ofFloat(v));
}
::Engine::Widget addChild(::Engine::WidgetElement e, const Content::WidgetAsset& tpl)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    return el ? ::Engine::Widget(static_cast<uint32_t>(wi::addChild(detail::ctx(), static_cast<int>(k.widget), el->name, tpl.path())))
              : ::Engine::Widget{};
}
bool animate(::Engine::WidgetElement e, WidgetProperty p, float to, float s, UIEase ease)
{ return tween(e, p, HE::UIPropValue::ofFloat(to), s, ease); }
bool animateColor(::Engine::WidgetElement e, WidgetProperty p, Color to, float s, UIEase ease)
{ return tween(e, p, HE::UIPropValue::ofColor(to), s, ease); }
bool animateVec2(::Engine::WidgetElement e, WidgetProperty p, Vec2 to, float s, UIEase ease)
{ return tween(e, p, HE::UIPropValue::ofVec2(to), s, ease); }
int stopAnimation(::Engine::WidgetElement e, WidgetProperty p)
{
    ElementKey k;
    const HE::UIElement* el = live(e, k);
    const std::string prop = el ? designerName(*el, p) : std::string();
    return prop.empty() ? 0 : manager()->stopAnimations(static_cast<int>(k.widget), k.elem, prop);
}
int stopAllAnimations(::Engine::WidgetElement e)
{
    ElementKey k;
    return live(e, k) ? manager()->stopAnimations(static_cast<int>(k.widget), k.elem) : 0;
}

} // namespace WidgetElement

} // namespace UI

} // namespace Engine

namespace Engine::UI {

namespace Hud {
namespace { HE::impl::Entity id(const ::Engine::Entity& e) { return e.id(); } }
std::string text(const ::Engine::Entity& e)            { return HE::impl::ui::getText(detail::ctx(), id(e)); }
void setText(const ::Engine::Entity& e, const std::string& t) { HE::impl::ui::setText(detail::ctx(), id(e), t); }
Color color(const ::Engine::Entity& e)                 { return HE::impl::ui::getColor(detail::ctx(), id(e)); }
void  setColor(const ::Engine::Entity& e, Color c)     { HE::impl::ui::setColor(detail::ctx(), id(e), c); }
bool isVisible(const ::Engine::Entity& e)              { return HE::impl::ui::getVisible(detail::ctx(), id(e)); }
void setVisible(const ::Engine::Entity& e, bool v)     { HE::impl::ui::setVisible(detail::ctx(), id(e), v); }
Vec2 position(const ::Engine::Entity& e)               { return HE::impl::ui::getPosition(detail::ctx(), id(e)); }
void setPosition(const ::Engine::Entity& e, Vec2 p)    { HE::impl::ui::setPosition(detail::ctx(), id(e), p); }
Vec2 size(const ::Engine::Entity& e)                   { return HE::impl::ui::getSize(detail::ctx(), id(e)); }
void setSize(const ::Engine::Entity& e, Vec2 s)        { HE::impl::ui::setSize(detail::ctx(), id(e), s); }
bool setMaterialParam(const ::Engine::Entity& e, const std::string& n, Color v)
{ return HE::impl::ui::setMaterialParam(detail::ctx(), id(e), n, v); }
namespace {
// The entity's component, or null (gone entity, no world, none on it).
template <typename T> T* component(const ::Engine::Entity& e)
{
    return e.isValid() ? detail::ctx().world->registry().try_get<T>(static_cast<entt::entity>(e.id())) : nullptr;
}
} // namespace
bool setImage(const ::Engine::Entity& e, const Content::TextureAsset& t)
{
    auto* img = component<UIImageComponent>(e);
    if (!img) return false;
    HE::UUID texture;
    if (t.isValid())
    {
        ContentManager* content = detail::ctx().content;
        texture = content ? content->loadAsset(t.path()) : HE::UUID{};
        if (texture == HE::UUID{} || !content->getTexture(texture)) return false;
    }
    img->textureAssetId = texture;
    return true;
}
float rotation(const ::Engine::Entity& e)
{
    const auto* el = component<UIElementComponent>(e);
    return el ? el->rotation : 0.0f;
}
void setRotation(const ::Engine::Entity& e, float degrees)
{ if (auto* el = component<UIElementComponent>(e)) el->rotation = degrees; }
Vec2 textSize(const ::Engine::Entity& e)
{
    HE::impl::Ctx& c = detail::ctx();
    return c.world ? UISystem::textSize(*c.world, static_cast<entt::entity>(e.id()), c.content) : Vec2(0.0f);
}
} // namespace Hud

EntityHud::EntityHud(const ::Engine::Entity& e) : m_entity(e.id()) {}
std::string EntityHud::text() const { return Hud::text(m_entity); }
void EntityHud::setText(const std::string& t) const { Hud::setText(m_entity, t); }
Color EntityHud::color() const { return Hud::color(m_entity); }
void  EntityHud::setColor(Color c) const { Hud::setColor(m_entity, c); }
bool EntityHud::isVisible() const { return Hud::isVisible(m_entity); }
void EntityHud::setVisible(bool v) const { Hud::setVisible(m_entity, v); }
Vec2 EntityHud::position() const { return Hud::position(m_entity); }
void EntityHud::setPosition(Vec2 p) const { Hud::setPosition(m_entity, p); }
Vec2 EntityHud::size() const { return Hud::size(m_entity); }
void EntityHud::setSize(Vec2 s) const { Hud::setSize(m_entity, s); }
bool EntityHud::setMaterialParam(const std::string& n, Color v) const { return Hud::setMaterialParam(m_entity, n, v); }
bool EntityHud::setImage(const Content::TextureAsset& t) const { return Hud::setImage(m_entity, t); }
float EntityHud::rotation() const { return Hud::rotation(m_entity); }
void  EntityHud::setRotation(float d) const { Hud::setRotation(m_entity, d); }
Vec2 EntityHud::textSize() const { return Hud::textSize(m_entity); }

namespace Theme {
// The preference is kept by NAME in the engine (and its save files); the enum's
// names are those names.
bool set(const Content::ThemeAsset& t) { return HE::impl::theme::set(detail::ctx(), t.path()); }
void setPreference(ThemePreference p)  { HE::impl::theme::setMode(detail::ctx(), enumName(p)); }
ThemePreference preference()
{
    ThemePreference p = ThemePreference::System;
    enumFromName(HE::impl::theme::preference(detail::ctx()), p);
    return p;
}
ThemeMode mode()
{
    ThemeMode m = ThemeMode::Dark;
    enumFromName(HE::impl::theme::mode(detail::ctx()), m);
    return m;
}
void  setFontScale(float s) { HE::impl::theme::setFontScale(detail::ctx(), s); }
float fontScale()           { return HE::impl::theme::fontScale(detail::ctx()); }
} // namespace Theme

namespace Cursor {
void setVisible(bool v) { HE::impl::cursor::setVisible(detail::ctx(), v); }
bool isVisible()        { return HE::impl::cursor::isVisible(detail::ctx()); }
bool isPointerOverUI()  { return HE::impl::ui::pointerOverUI(detail::ctx()); }
} // namespace Cursor

namespace Dialog {
void showMessage(const std::string& title, const std::string& text, MessageKind kind)
{ HE::impl::dialog::message(detail::ctx(), title, text, static_cast<int>(kind)); }
bool confirm(const std::string& title, const std::string& text, const std::string& yes, const std::string& no)
{ return HE::impl::dialog::confirm(detail::ctx(), title, text, yes, no); }
std::string openFile(const std::string& filter) { return HE::impl::dialog::openFile(detail::ctx(), filter); }
std::string saveFile(const std::string& filter) { return HE::impl::dialog::saveFile(detail::ctx(), filter); }
std::string pickFolder() { return HE::impl::dialog::pickFolder(detail::ctx()); }
} // namespace Dialog

} // namespace Engine::UI
