#pragma once
// Engine::UI::Widget and Engine::UI::WidgetElement (docs/engine-api-inventory/UI.md):
// the in-game widgets. Two handles travel through the API:
//
// - ::Engine::Widget: a live widget (the reference a Create Widget node hands
//   out; widget id == its logic's instance id). A list row and a component in a
//   slot are widgets too. 0 is none: isValid() false.
// - ::Engine::WidgetElement: one designer element inside a widget (a button, a
//   slider, a list…), as Widget::element(name) answers it and as every widget
//   event names its sender. Equal elements are equal handles, so
//   `element == self().element("Play")` tells the senders apart.
//
// UI::Widget is also the logic class of a widget asset: a native widget derives
// from it and overrides its events. Its statics are the UI.Widget functions.
#include <Engine/Content/Asset.h>
#include <Engine/EngineTypes.h>
#include <Engine/Scripting/Object.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine { class Entity; }

namespace Engine::UI {

// The curve of a property animation (HE::UIEase, same order).
HE_ENGINE_ENUM(UIEase, "UI", Linear, InQuad, OutQuad, InOutQuad, InCubic, OutCubic, InOutCubic, OutBack)
// Which way an authored clip plays (HE::UIAnimDirection, same order).
HE_ENGINE_ENUM(WidgetAnimDirection, "UI", Forward, Backward, PingPong)
// How a ListView selects: not at all, one row, several rows (its "Selection").
HE_ENGINE_ENUM(ListSelectionMode, "UI", None, Single, Multiple)
// The animatable properties of the designer's elements (the number, colour and
// position properties), named like the designer's rows without the spaces
// ("Text Color" is TextColor). An element animates only the ones it has.
// Append-only; test_engine_api_modules.cpp checks it against every element type.
HE_ENGINE_ENUM(WidgetProperty, "UI",
    RenderOpacity, Transition, SlotFill, SlotPadding, SlotPaddingLeft, SlotPaddingTop,
    SlotPaddingRight, SlotPaddingBottom, Rotation, Position, Size, MinSize, MaxSize,
    CornerRadius, CornerTL, CornerTR, CornerBR, CornerBL, BorderWidth, BorderColor,
    GradientColor, GradientAngle, ShadowColor, ShadowBlur, ShadowOffset,
    InnerShadowColor, InnerShadowBlur,
    ActiveTabColor, ArrowColor, BackColor, BarColor, BarWidth, BodyColor, BoxColor,
    CheckColor, Color, DividerColor, DividerSize, FillColor, FontSize, Gap, HandleColor,
    HeaderColor, HeaderFontSize, HeaderHeight, HeaderTextColor, HighlightColor,
    HoverColor, HoveredColor, Indent, LineSpacing, Max, MaxValue, Min, MinFirst,
    MinSecond, MinValue, MutedColor, NormalColor, OpenHeaderColor, Padding, PageColor,
    PressedColor, Ratio, RowHeight, RowHoverColor, RowSelectedColor, RowSpacing,
    SelectedColor, SelectionColor, SheetFPS, SliceBottom, SliceLeft, SliceRight,
    SliceTop, Spacing, Step, StripColor, TabColor, TabHeight, TabPadding, TextColor,
    TextIndent, Tint, TrackColor, Value,
    HoveredScale, HoveredTint, HoveredOffset, PressedScale, PressedTint, PressedOffset,
    FocusedScale, FocusedTint, FocusedOffset, DisabledScale, DisabledTint, DisabledOffset,
    HoveredGlow, HoveredSheen, HoveredDesaturate, PressedGlow, PressedSheen, PressedDesaturate,
    FocusedGlow, FocusedSheen, FocusedDesaturate, DisabledGlow, DisabledSheen, DisabledDesaturate,
    StartAngle, Thickness, Overscan, ValueLow, Duration, Fade,
    ArrowSize, DotSize, DotColor, ActiveDotColor,
    PaddingLeft, PaddingTop, PaddingRight, PaddingBottom,
    TextShadowOffset, TextShadowColor, OutlineWidth, OutlineColor)

} // namespace Engine::UI

namespace Engine {

namespace Content {
using WidgetAsset   = Asset<AssetKind::Widget>;
using TextureAsset  = Asset<AssetKind::Texture>;
using MaterialAsset = Asset<AssetKind::Material>;
using FontAsset     = Asset<AssetKind::Font>;
}

class WidgetElement;

class Widget
{
public:
    constexpr Widget() = default;
    constexpr Widget(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    // UI::Widget's functions on the handle (UI.md "Handles").
    void destroy() const;
    void show() const;
    void hide() const;
    bool isVisible() const;
    void setZOrder(int z) const;
    bool callFunction(const std::string& name) const;
    void showModal() const;
    void openPopup(Vec2 position) const;
    void openPopupAtPointer() const;
    bool removeChild(const Widget& child) const;
    int  clearChildren(const std::string& parent) const;
    Widget child(const std::string& element) const;
    WidgetElement element(const std::string& name) const;
    WidgetElement focusedElement() const;
    bool setListCount(const std::string& list, int count) const;
    int  listCount(const std::string& list) const;
    Widget listRow(const std::string& list, int index) const;
    bool refreshList(const std::string& list) const;
    // Opens the Context Menu element of that name at the pointer.
    bool openMenu(const std::string& menu) const;
    // Shows a message on the Toast element of that name.
    bool showToast(const std::string& toast, const std::string& text) const;
    bool setListSelected(const std::string& list, int index, bool selected) const;
    int  selectedIndex(const std::string& list) const;
    bool scrollListToItem(const std::string& list, int index) const;
    UI::ListSelectionMode selectionMode(const std::string& list) const;
    bool setSelectionMode(const std::string& list, UI::ListSelectionMode mode) const;
    bool playClip(const std::string& clip, bool restoreAfterCompleted = false,
                  UI::WidgetAnimDirection direction = UI::WidgetAnimDirection::Forward) const;
    bool playClipLooped(const std::string& clip, bool loop,
                        UI::WidgetAnimDirection direction = UI::WidgetAnimDirection::Forward) const;
    int  stopClip(const std::string& clip) const;
    bool isClipPlaying(const std::string& clip) const;
    int  stopAllAnimations() const;
    int  restoreOriginalState() const;

private:
    uint32_t m_id = 0;
};

class WidgetElement
{
public:
    constexpr WidgetElement() = default;
    constexpr WidgetElement(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }

    // UI::WidgetElement's functions on the handle.
    std::string name() const;
    WidgetElement parent() const;
    std::string text() const;
    void setText(const std::string& text) const;
    void setVisible(bool visible) const;
    bool isEnabled() const;
    void setEnabled(bool enabled) const;
    float opacity() const;
    void setOpacity(float opacity) const;
    bool setImage(const Content::TextureAsset& texture) const;
    bool setMaterial(const Content::MaterialAsset& material) const;
    bool setFont(const Content::FontAsset& font) const;
    bool focus() const;
    void setItems(const std::vector<std::string>& items) const;
    int  selectedIndex() const;
    std::string selectedText() const;
    float value() const;
    void setValue(float value) const;
    Widget addChild(const Content::WidgetAsset& widgetTemplate) const;
    bool animate(UI::WidgetProperty property, float to, float seconds,
                 UI::UIEase ease = UI::UIEase::Linear) const;
    bool animateColor(UI::WidgetProperty property, Color to, float seconds,
                      UI::UIEase ease = UI::UIEase::Linear) const;
    bool animateVec2(UI::WidgetProperty property, Vec2 to, float seconds,
                     UI::UIEase ease = UI::UIEase::Linear) const;
    int  stopAnimation(UI::WidgetProperty property) const;
    int  stopAllAnimations() const;

private:
    // An interned (widget, element) pair (UI.cpp), so it fits the Int pin a
    // HorizonCode graph, Lua and Python carry it on; 0 is none.
    uint32_t m_id = 0;
};

namespace detail {
// The handle of element `element` (an id in `widget`'s own tree) of the widget
// the calling script belongs to: what a widget event hands its handler.
WidgetElement widgetElementOfCaller(int element);
// The WidgetProperty of a designer property name ("Text Color"); false for one
// that is not animatable.
bool widgetPropertyOf(const std::string& designerName, UI::WidgetProperty& out);
} // namespace detail

} // namespace Engine

namespace Engine::UI {

namespace WidgetElement {
// Its designer name; "" for none.
std::string name(::Engine::WidgetElement element);
// The element it sits in; invalid for a direct child of the canvas.
::Engine::WidgetElement parent(::Engine::WidgetElement element);
// The text of a Text, Button, TextInput or CheckBox label; "" for other elements.
std::string text(::Engine::WidgetElement element);
void setText(::Engine::WidgetElement element, const std::string& text);
// Hiding a container hides what is in it.
void setVisible(::Engine::WidgetElement element, bool visible);
// The element's own Enabled. Off, it and everything in it is drawn dimmed and
// takes no clicks, keys or focus; a disabled parent does that to it as well.
bool isEnabled(::Engine::WidgetElement element);
void setEnabled(::Engine::WidgetElement element, bool enabled);
// Render Opacity, 0..1, for the element and everything in it. Setting it stops
// a tween running on it. An element drawn with a material ignores it.
float opacity(::Engine::WidgetElement element);
void  setOpacity(::Engine::WidgetElement element, float opacity);
// The picture of an Image, Panel or Button, its material, or the font of an
// element with text (a Button's caption is an element of its own). An empty
// asset clears it. A material covers the picture. False, and nothing changes,
// when the element has no such slot or the asset does not load.
bool setImage(::Engine::WidgetElement element, const Content::TextureAsset& texture);
bool setMaterial(::Engine::WidgetElement element, const Content::MaterialAsset& material);
bool setFont(::Engine::WidgetElement element, const Content::FontAsset& font);
// Puts the keyboard and gamepad on it, as walking there with the arrows would.
// Call it after show, showModal or openPopup: the last two start with nothing
// focused. False when it cannot take them: disabled, hidden, at opacity 0,
// scrolled out of its list, nothing to press, its widget not shown, or another
// modal or popup open above it.
bool focus(::Engine::WidgetElement element);
// A ComboBox's options. The selection stays when it still fits, else it clears.
// A ListView holds a count, not items: Widget::setListCount there.
void setItems(::Engine::WidgetElement element, const std::vector<std::string>& items);
// A ComboBox's or ListView's selection; -1 when nothing is selected.
int  selectedIndex(::Engine::WidgetElement element);
// The ComboBox option at selectedIndex(); "" when none.
std::string selectedText(::Engine::WidgetElement element);
// A Slider's, ProgressBar's or SpinBox's value. Setting it does not fire
// onValueChanged (that is the user's input only).
float value(::Engine::WidgetElement element);
void  setValue(::Engine::WidgetElement element, float value);
// A live widget made from `widgetTemplate`, placed inside this element (a
// container); invalid when it could not be made.
::Engine::Widget addChild(::Engine::WidgetElement element, const Content::WidgetAsset& widgetTemplate);
// Tween `property` to `to` over `seconds` (0 = at once); a new tween on the same
// property starts from where the old one got to. onAnimationFinished says when
// it lands. False when the element has no such property of that type.
bool animate(::Engine::WidgetElement element, WidgetProperty property, float to, float seconds,
             UIEase ease = UIEase::Linear);
bool animateColor(::Engine::WidgetElement element, WidgetProperty property, Color to, float seconds,
                  UIEase ease = UIEase::Linear);
bool animateVec2(::Engine::WidgetElement element, WidgetProperty property, Vec2 to, float seconds,
                 UIEase ease = UIEase::Linear);
// Stops the tween on `property` where it is; no onAnimationFinished. Answers how many stopped.
int  stopAnimation(::Engine::WidgetElement element, WidgetProperty property);
// Every tween of the element, the same way (no property: the whole element).
int  stopAllAnimations(::Engine::WidgetElement element);
inline int stopAnimation(::Engine::WidgetElement element) { return stopAllAnimations(element); }
} // namespace WidgetElement

class Widget : public Scripting::Object
{
public:
    static constexpr const char* kEngineBase = "Widget";

    // ── UI.Widget's functions ────────────────────────────────────────────────
    // Lifecycle. A new widget is hidden until show (or showModal/openPopup).
    static ::Engine::Widget create(const Content::WidgetAsset& asset);
    static void destroy(::Engine::Widget widget);
    static void show(::Engine::Widget widget);
    // Also closes it when it is open as a modal or popup.
    static void hide(::Engine::Widget widget);
    static bool isVisible(::Engine::Widget widget);
    // Higher is nearer the front.
    static void setZOrder(::Engine::Widget widget, int z);
    // Calls the widget's PUBLIC function `name`; false when it has none.
    static bool callFunction(::Engine::Widget widget, const std::string& name);
    // True only while the widget designer runs PreConstruct to draw it.
    static bool isDesignTime();
    // Layers: a modal dims what is beneath and takes the input until it closes
    // (closeTopLayer, Escape, Back); a popup closes on a click outside it.
    static void showModal(::Engine::Widget widget);
    // At `position` in render-target pixels.
    static void openPopup(::Engine::Widget widget, Vec2 position);
    static void openPopupAtPointer(::Engine::Widget widget);
    // Closes the topmost modal/popup (it hears onDismissed); false when none was open.
    static bool closeTopLayer();

    // Children. A child is a live widget.
    static bool removeChild(::Engine::Widget widget, ::Engine::Widget child);
    // Removes every live child of the element `parent`; answers how many.
    static int  clearChildren(::Engine::Widget widget, const std::string& parent);
    // The component in the slot `element`; invalid when the slot is empty.
    static ::Engine::Widget child(::Engine::Widget widget, const std::string& element);
    // The element called `name`; invalid when there is none.
    static ::Engine::WidgetElement element(::Engine::Widget widget, const std::string& name);
    // The element the keyboard and gamepad are on; invalid when they are in
    // another widget or nowhere, or this widget is hidden.
    static ::Engine::WidgetElement focusedElement(::Engine::Widget widget);
    // The widget a HorizonCode object is the logic of (an embedded component's
    // self is the page it sits in); invalid for any other object.
    static ::Engine::Widget ofScript(const ::Engine::Object& script);

    // Lists (a ListView named `list`): it holds a count, onRowBind fills a row.
    static bool setListCount(::Engine::Widget widget, const std::string& list, int count);
    static int  listCount(::Engine::Widget widget, const std::string& list);
    // The live row showing item `index`; invalid when scrolled out. Rows are
    // reused: do not keep it.
    static ::Engine::Widget listRow(::Engine::Widget widget, const std::string& list, int index);
    static bool refreshList(::Engine::Widget widget, const std::string& list);
    static bool openMenu(::Engine::Widget widget, const std::string& menu);
    static bool showToast(::Engine::Widget widget, const std::string& toast, const std::string& text);
    // The live widget of the entity's World Widget component (its name plate),
    // to set its texts; invalid before the component has made it.
    static ::Engine::Widget ofEntity(const ::Engine::Entity& entity);
    // Index -1 clears the selection; nothing happens with ListSelectionMode::None.
    static bool setListSelected(::Engine::Widget widget, const std::string& list, int index, bool selected);
    // -1 when none; the lowest selected index with Multiple.
    static int  selectedIndex(::Engine::Widget widget, const std::string& list);
    static bool scrollListToItem(::Engine::Widget widget, const std::string& list, int index);
    static ListSelectionMode selectionMode(::Engine::Widget widget, const std::string& list);
    // Switching to None clears the selection. False when the list is unknown.
    static bool setSelectionMode(::Engine::Widget widget, const std::string& list, ListSelectionMode mode);

    // Authored clips, by name. playClip lets the clip's own Loop decide;
    // playClipLooped overrides it.
    static bool playClip(::Engine::Widget widget, const std::string& clip, bool restoreAfterCompleted = false,
                         WidgetAnimDirection direction = WidgetAnimDirection::Forward);
    static bool playClipLooped(::Engine::Widget widget, const std::string& clip, bool loop,
                               WidgetAnimDirection direction = WidgetAnimDirection::Forward);
    // "" stops every clip of the widget; no onClipFinished.
    static int  stopClip(::Engine::Widget widget, const std::string& clip);
    static bool isClipPlaying(::Engine::Widget widget, const std::string& clip);
    // Clips and property tweens; values stay where they are.
    static int  stopAllAnimations(::Engine::Widget widget);
    // Stops everything and puts back the values from before any animation.
    static int  restoreOriginalState(::Engine::Widget widget);

    // ── On this object (valid inside its events) ─────────────────────────────
    ::Engine::Widget self() const;

    // ── Events ───────────────────────────────────────────────────────────────
    // `element` is the sender; compare it with self().element("Name").
    // Before ANY Construct of the widget family (host and embeds).
    virtual void onPreConstruct() {}
    virtual void onClicked(::Engine::WidgetElement element)    { (void)element; }
    virtual void onPressed(::Engine::WidgetElement element)    { (void)element; }
    virtual void onReleased(::Engine::WidgetElement element)   { (void)element; }
    virtual void onHoverEnter(::Engine::WidgetElement element) { (void)element; }
    virtual void onHoverExit(::Engine::WidgetElement element)  { (void)element; }
    virtual void onFocused(::Engine::WidgetElement element)    { (void)element; }
    virtual void onUnfocused(::Engine::WidgetElement element)  { (void)element; }
    virtual void onRightClicked(::Engine::WidgetElement element) { (void)element; }
    virtual void onTextChanged(::Engine::WidgetElement element, const std::string& text)   { (void)element; (void)text; }
    // Enter or leaving the field.
    virtual void onTextCommitted(::Engine::WidgetElement element, const std::string& text) { (void)element; (void)text; }
    virtual void onValueChanged(::Engine::WidgetElement element, float value)    { (void)element; (void)value; }
    virtual void onCheckChanged(::Engine::WidgetElement element, bool checked)   { (void)element; (void)checked; }
    virtual void onSelectionChanged(::Engine::WidgetElement element, int index)  { (void)element; (void)index; }
    // A calendar's day, as "YYYY-MM-DD".
    virtual void onDateChanged(::Engine::WidgetElement element, const std::string& date) { (void)element; (void)date; }
    virtual void onColorChanged(::Engine::WidgetElement element, Color color)    { (void)element; (void)color; }
    // A tween of `property` on `element` reached its target (not an authored clip).
    virtual void onAnimationFinished(::Engine::WidgetElement element, WidgetProperty property)
    { (void)element; (void)property; }
    // An authored clip ended.
    virtual void onClipFinished(const std::string& clip) { (void)clip; }
    // A ListView asks for item `item` to be filled into its row.
    virtual void onRowBind(::Engine::WidgetElement element, int item)      { (void)element; (void)item; }
    virtual void onRowActivated(::Engine::WidgetElement element, int item) { (void)element; (void)item; }
    virtual void onHeaderClicked(::Engine::WidgetElement element, int column) { (void)element; (void)column; }
    virtual void onNodeToggled(::Engine::WidgetElement element, int node)  { (void)element; (void)node; }
    // One event per file dropped from the desktop.
    virtual void onFileDropped(::Engine::WidgetElement element, const std::string& path) { (void)element; (void)path; }
    virtual void onLinkClicked(::Engine::WidgetElement element, const std::string& linkId) { (void)element; (void)linkId; }
    virtual void onDragStarted(::Engine::WidgetElement element) { (void)element; }
    // The pointer, in the source's canvas units.
    virtual void onDragMoved(::Engine::WidgetElement element, Vec2 position) { (void)element; (void)position; }
    virtual void onDragEnded(::Engine::WidgetElement element, bool accepted) { (void)element; (void)accepted; }
    virtual void onDragEnter(::Engine::WidgetElement element, const std::string& payload) { (void)element; (void)payload; }
    virtual void onDragLeave(::Engine::WidgetElement element) { (void)element; }
    virtual void onDrop(::Engine::WidgetElement element, const std::string& payload) { (void)element; (void)payload; }
    // This widget was closed as a layer (Escape, a click outside, a script).
    virtual void onDismissed() {}
};

} // namespace Engine::UI

namespace Engine {

inline void Widget::destroy() const { UI::Widget::destroy(*this); }
inline void Widget::show() const { UI::Widget::show(*this); }
inline void Widget::hide() const { UI::Widget::hide(*this); }
inline bool Widget::isVisible() const { return UI::Widget::isVisible(*this); }
inline void Widget::setZOrder(int z) const { UI::Widget::setZOrder(*this, z); }
inline bool Widget::callFunction(const std::string& n) const { return UI::Widget::callFunction(*this, n); }
inline void Widget::showModal() const { UI::Widget::showModal(*this); }
inline void Widget::openPopup(Vec2 p) const { UI::Widget::openPopup(*this, p); }
inline void Widget::openPopupAtPointer() const { UI::Widget::openPopupAtPointer(*this); }
inline bool Widget::removeChild(const Widget& c) const { return UI::Widget::removeChild(*this, c); }
inline int  Widget::clearChildren(const std::string& p) const { return UI::Widget::clearChildren(*this, p); }
inline Widget Widget::child(const std::string& e) const { return UI::Widget::child(*this, e); }
inline WidgetElement Widget::element(const std::string& n) const { return UI::Widget::element(*this, n); }
inline WidgetElement Widget::focusedElement() const { return UI::Widget::focusedElement(*this); }
inline bool Widget::setListCount(const std::string& l, int c) const { return UI::Widget::setListCount(*this, l, c); }
inline int  Widget::listCount(const std::string& l) const { return UI::Widget::listCount(*this, l); }
inline Widget Widget::listRow(const std::string& l, int i) const { return UI::Widget::listRow(*this, l, i); }
inline bool Widget::refreshList(const std::string& l) const { return UI::Widget::refreshList(*this, l); }
inline bool Widget::openMenu(const std::string& m) const { return UI::Widget::openMenu(*this, m); }
inline bool Widget::showToast(const std::string& n, const std::string& t) const { return UI::Widget::showToast(*this, n, t); }
inline bool Widget::setListSelected(const std::string& l, int i, bool s) const { return UI::Widget::setListSelected(*this, l, i, s); }
inline int  Widget::selectedIndex(const std::string& l) const { return UI::Widget::selectedIndex(*this, l); }
inline bool Widget::scrollListToItem(const std::string& l, int i) const { return UI::Widget::scrollListToItem(*this, l, i); }
inline UI::ListSelectionMode Widget::selectionMode(const std::string& l) const { return UI::Widget::selectionMode(*this, l); }
inline bool Widget::setSelectionMode(const std::string& l, UI::ListSelectionMode m) const { return UI::Widget::setSelectionMode(*this, l, m); }
inline bool Widget::playClip(const std::string& c, bool r, UI::WidgetAnimDirection d) const { return UI::Widget::playClip(*this, c, r, d); }
inline bool Widget::playClipLooped(const std::string& c, bool l, UI::WidgetAnimDirection d) const { return UI::Widget::playClipLooped(*this, c, l, d); }
inline int  Widget::stopClip(const std::string& c) const { return UI::Widget::stopClip(*this, c); }
inline bool Widget::isClipPlaying(const std::string& c) const { return UI::Widget::isClipPlaying(*this, c); }
inline int  Widget::stopAllAnimations() const { return UI::Widget::stopAllAnimations(*this); }
inline int  Widget::restoreOriginalState() const { return UI::Widget::restoreOriginalState(*this); }

inline std::string WidgetElement::name() const { return UI::WidgetElement::name(*this); }
inline WidgetElement WidgetElement::parent() const { return UI::WidgetElement::parent(*this); }
inline std::string WidgetElement::text() const { return UI::WidgetElement::text(*this); }
inline void WidgetElement::setText(const std::string& t) const { UI::WidgetElement::setText(*this, t); }
inline void WidgetElement::setVisible(bool v) const { UI::WidgetElement::setVisible(*this, v); }
inline bool WidgetElement::isEnabled() const { return UI::WidgetElement::isEnabled(*this); }
inline void WidgetElement::setEnabled(bool v) const { UI::WidgetElement::setEnabled(*this, v); }
inline float WidgetElement::opacity() const { return UI::WidgetElement::opacity(*this); }
inline void WidgetElement::setOpacity(float v) const { UI::WidgetElement::setOpacity(*this, v); }
inline bool WidgetElement::setImage(const Content::TextureAsset& t) const { return UI::WidgetElement::setImage(*this, t); }
inline bool WidgetElement::setMaterial(const Content::MaterialAsset& m) const { return UI::WidgetElement::setMaterial(*this, m); }
inline bool WidgetElement::setFont(const Content::FontAsset& f) const { return UI::WidgetElement::setFont(*this, f); }
inline bool WidgetElement::focus() const { return UI::WidgetElement::focus(*this); }
inline void WidgetElement::setItems(const std::vector<std::string>& i) const { UI::WidgetElement::setItems(*this, i); }
inline int  WidgetElement::selectedIndex() const { return UI::WidgetElement::selectedIndex(*this); }
inline std::string WidgetElement::selectedText() const { return UI::WidgetElement::selectedText(*this); }
inline float WidgetElement::value() const { return UI::WidgetElement::value(*this); }
inline void WidgetElement::setValue(float v) const { UI::WidgetElement::setValue(*this, v); }
inline Widget WidgetElement::addChild(const Content::WidgetAsset& t) const { return UI::WidgetElement::addChild(*this, t); }
inline bool WidgetElement::animate(UI::WidgetProperty p, float to, float s, UI::UIEase e) const
{ return UI::WidgetElement::animate(*this, p, to, s, e); }
inline bool WidgetElement::animateColor(UI::WidgetProperty p, Color to, float s, UI::UIEase e) const
{ return UI::WidgetElement::animateColor(*this, p, to, s, e); }
inline bool WidgetElement::animateVec2(UI::WidgetProperty p, Vec2 to, float s, UI::UIEase e) const
{ return UI::WidgetElement::animateVec2(*this, p, to, s, e); }
inline int  WidgetElement::stopAnimation(UI::WidgetProperty p) const { return UI::WidgetElement::stopAnimation(*this, p); }
inline int  WidgetElement::stopAllAnimations() const { return UI::WidgetElement::stopAllAnimations(*this); }

} // namespace Engine
