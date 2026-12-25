#include <UIWidget/UIElements.h>
#include <Renderer/UIFont.h>
#include <Localization/Localization.h>
#include <Application/InputAssets.h>   // inputActionNameFromPath
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <string_view>
#include <unordered_map>

namespace HE {

// ── The scrollbar, worked out once ───────────────────────────────────────────
// Everything the thumb needs, in the element's pixel space. Both the drawing
// and the grab go through this, and the offset↔thumb conversion below is it
// read backwards — which is the whole point of it being one function.

namespace {

struct ScrollTrack
{
    float x = 0.0f;      // left edge of the bar, pixels
    float w = 0.0f;      // its width
    float top = 0.0f;    // top of the TRACK the thumb slides in
    float len = 0.0f;    // the track's length
    float thumb = 0.0f;  // the thumb's height
    float maxOff = 0.0f; // the element's own scroll range, canvas units
};

bool scrollTrackOf(const UIElement& e, const UIWidgetRect& px, ScrollTrack& t)
{
    UIScrollBarStyle sb;
    if (!e.scrollBar(sb) || sb.barWidth <= 0.0f || sb.extent <= 0.0f) return false;
    t.maxOff = e.maxScrollAmount();
    if (t.maxOff <= 0.0f) return false;          // it all fits: no thumb

    const float scaleX = px.w / std::max(1.0f, e.sizeX);
    const float scaleY = px.h / std::max(1.0f, e.sizeY);
    // The track's top is its own number, because a table's header takes a band
    // off the top that the bottom has no counterpart for. Negative means the
    // two ends are the same inset, which is every other scrolling element.
    const float top    = sb.topInset >= 0.0f ? sb.topInset : sb.inset;
    const float inner  = std::max(1.0f, e.sizeY - top - sb.inset);
    t.len   = inner * scaleY;
    // How much of the content the view holds IS how long the thumb is, with a
    // floor: a thumb of two pixels in a list of ten thousand is not a handle.
    t.thumb = std::max(12.0f, t.len * std::min(1.0f, inner / sb.extent));
    t.x     = px.x + px.w - (sb.barWidth + sb.inset) * scaleX;
    t.w     = sb.barWidth * scaleX;
    t.top   = px.y + top * scaleY;
    return true;
}

} // namespace

bool uiScrollThumbRect(const UIElement& e, const UIWidgetRect& px, UIWidgetRect& out)
{
    ScrollTrack t;
    if (!scrollTrackOf(e, px, t)) return false;
    // const_cast because scrollOffsetPtr is the setter and the getter at once;
    // nothing is written through it here.
    const float* off = const_cast<UIElement&>(e).scrollOffsetPtr();
    if (!off) return false;
    const float f = std::clamp(*off / t.maxOff, 0.0f, 1.0f);
    out.x = t.x;
    out.y = t.top + f * (t.len - t.thumb);
    out.w = t.w;
    out.h = t.thumb;
    return true;
}

float uiScrollOffsetForThumbTop(const UIElement& e, const UIWidgetRect& px, float thumbTopPx)
{
    ScrollTrack t;
    if (!scrollTrackOf(e, px, t)) return 0.0f;
    const float travel = t.len - t.thumb;
    // A thumb that fills its track cannot say anything about where it is, so a
    // drag on one means "stay" rather than "jump to the top".
    if (travel <= 0.0f) return 0.0f;
    const float f = std::clamp((thumbTopPx - t.top) / travel, 0.0f, 1.0f);
    return f * t.maxOff;
}

// ── Factory / registry ───────────────────────────────────────────────────────

std::unique_ptr<UIElement> makeUIElement(UIWidgetType t)
{
    switch (t)
    {
        case UIWidgetType::Panel:       return std::make_unique<UIPanel>();
        case UIWidgetType::Image:       return std::make_unique<UIImage>();
        case UIWidgetType::Text:        return std::make_unique<UIText>();
        case UIWidgetType::Button:      return std::make_unique<UIButton>();
        case UIWidgetType::CheckBox:    return std::make_unique<UICheckBox>();
        case UIWidgetType::Slider:      return std::make_unique<UISlider>();
        case UIWidgetType::ProgressBar: return std::make_unique<UIProgressBar>();
        case UIWidgetType::TextInput:   return std::make_unique<UITextInput>();
        case UIWidgetType::ComboBox:    return std::make_unique<UIComboBox>();
        case UIWidgetType::VerticalBox:   return std::make_unique<UIVerticalBox>();
        case UIWidgetType::HorizontalBox: return std::make_unique<UIHorizontalBox>();
        case UIWidgetType::ScrollBox:     return std::make_unique<UIScrollBox>();
        case UIWidgetType::WidgetRef:     return std::make_unique<UIWidgetRef>();
        case UIWidgetType::Spacer:        return std::make_unique<UISpacer>();
        case UIWidgetType::ListView:      return std::make_unique<UIListView>();
        case UIWidgetType::WrapBox:       return std::make_unique<UIWrapBox>();
        case UIWidgetType::Grid:          return std::make_unique<UIGrid>();
        case UIWidgetType::TabBox:        return std::make_unique<UITabBox>();
        case UIWidgetType::Splitter:      return std::make_unique<UISplitter>();
        case UIWidgetType::DatePicker:    return std::make_unique<UIDatePicker>();
        case UIWidgetType::ColorPicker:   return std::make_unique<UIColorPicker>();
        case UIWidgetType::Accordion:     return std::make_unique<UIAccordion>();
        case UIWidgetType::RadioButton:   return std::make_unique<UIRadioButton>();
        case UIWidgetType::TreeView:      return std::make_unique<UITreeView>();
        case UIWidgetType::NamedSlot:     return std::make_unique<UINamedSlot>();
        case UIWidgetType::Separator:     return std::make_unique<UISeparator>();
        case UIWidgetType::ContextMenu:   return std::make_unique<UIContextMenu>();
        case UIWidgetType::InputGlyph:    return std::make_unique<UIInputGlyph>();
        case UIWidgetType::SafeArea:      return std::make_unique<UISafeArea>();
        case UIWidgetType::Toast:         return std::make_unique<UIToast>();
        case UIWidgetType::Carousel:      return std::make_unique<UICarousel>();
        default:                        return std::make_unique<UIPanel>();
    }
}

const std::vector<UIWidgetType>& uiWidgetTypeRegistry()
{
    static const std::vector<UIWidgetType> kAll = {
        UIWidgetType::Panel, UIWidgetType::Image, UIWidgetType::Text,
        UIWidgetType::Button, UIWidgetType::CheckBox, UIWidgetType::Slider,
        UIWidgetType::ProgressBar, UIWidgetType::TextInput, UIWidgetType::ComboBox,
        UIWidgetType::VerticalBox, UIWidgetType::HorizontalBox,
        UIWidgetType::ScrollBox, UIWidgetType::WidgetRef, UIWidgetType::Spacer,
        UIWidgetType::ListView, UIWidgetType::WrapBox, UIWidgetType::Grid,
        UIWidgetType::TabBox, UIWidgetType::Splitter,
        UIWidgetType::DatePicker, UIWidgetType::ColorPicker,
        UIWidgetType::Accordion, UIWidgetType::RadioButton, UIWidgetType::TreeView,
        UIWidgetType::NamedSlot, UIWidgetType::Separator,
        UIWidgetType::ContextMenu, UIWidgetType::InputGlyph, UIWidgetType::SafeArea,
        UIWidgetType::Toast, UIWidgetType::Carousel };
    return kAll;
}

// ╔══════════════════════════════════════════════════════════════════════════╗
// ║  THESE STRINGS ARE AN ON-DISK FORMAT — uiWidgetTypeFromName reads them   ║
// ║  back, so a saved widget names its element types with them. They must    ║
// ║  stay in step with each subclass's typeName(); the "makeUIElement        ║
// ║  produces the right subclass for every type" test pins the two together. ║
// ╚══════════════════════════════════════════════════════════════════════════╝
const char* uiWidgetTypeName(UIWidgetType t)
{
    static constexpr const char* kNames[] = {
        "Panel", "Image", "Text", "Button", "CheckBox",
        "Slider", "ProgressBar", "TextInput", "ComboBox",
        "VerticalBox", "HorizontalBox", "ScrollBox", "WidgetRef", "Spacer",
        "ListView", "WrapBox", "Grid", "TabBox", "Splitter",
        "DatePicker", "ColorPicker", "Accordion", "RadioButton", "TreeView",
        "NamedSlot", "Separator", "ContextMenu", "InputGlyph", "SafeArea",
        "Toast", "Carousel" };
    static_assert(sizeof(kNames) / sizeof(*kNames) == (size_t)UIWidgetType::COUNT,
                  "uiWidgetTypeName table out of step with UIWidgetType");
    const size_t i = (size_t)t;
    // Out-of-range falls back to Panel, matching makeUIElement's default.
    return i < sizeof(kNames) / sizeof(*kNames) ? kNames[i] : "Panel";
}

UIWidgetType uiWidgetTypeFromName(const std::string& s)
{
    for (UIWidgetType t : uiWidgetTypeRegistry())
        if (s == uiWidgetTypeName(t)) return t;
    return UIWidgetType::Panel;
}

std::string uiClassKey(UIWidgetType t)
{
    return std::string("ui:") + uiWidgetTypeName(t);
}

bool uiClassFromKey(const std::string& key, UIWidgetType& out)
{
    if (key.rfind("ui:", 0) != 0) return false;
    const std::string name = key.substr(3);
    for (UIWidgetType t : uiWidgetTypeRegistry())
        if (name == uiWidgetTypeName(t)) { out = t; return true; }
    return false;
}

std::vector<UIPropDesc> uiClassProperties(UIWidgetType t)
{
    const std::unique_ptr<UIElement> e = makeUIElement(t);
    return e ? e->allProperties() : std::vector<UIPropDesc>{};
}

// ── Slot alignment names ─────────────────────────────────────────────────────
// The on-disk spelling of UISlotHAlign/UISlotVAlign, and what the designer's
// combos show. An unknown name reads as Fill: that is what an element that
// never had the key did, and a misspelling must not move anything.
const char* uiSlotHAlignName(UISlotHAlign a)
{
    static constexpr const char* kNames[] = { "Fill", "Left", "Center", "Right" };
    static_assert(sizeof(kNames) / sizeof(*kNames) == (size_t)UISlotHAlign::COUNT,
                  "uiSlotHAlignName table out of step with UISlotHAlign");
    const size_t i = (size_t)a;
    return i < (size_t)UISlotHAlign::COUNT ? kNames[i] : "Fill";
}

const char* uiSlotVAlignName(UISlotVAlign a)
{
    static constexpr const char* kNames[] = { "Fill", "Top", "Center", "Bottom" };
    static_assert(sizeof(kNames) / sizeof(*kNames) == (size_t)UISlotVAlign::COUNT,
                  "uiSlotVAlignName table out of step with UISlotVAlign");
    const size_t i = (size_t)a;
    return i < (size_t)UISlotVAlign::COUNT ? kNames[i] : "Fill";
}

UISlotHAlign uiSlotHAlignFromName(const std::string& s)
{
    for (int i = 0; i < (int)UISlotHAlign::COUNT; ++i)
        if (s == uiSlotHAlignName((UISlotHAlign)i)) return (UISlotHAlign)i;
    return UISlotHAlign::Fill;
}

UISlotVAlign uiSlotVAlignFromName(const std::string& s)
{
    for (int i = 0; i < (int)UISlotVAlign::COUNT; ++i)
        if (s == uiSlotVAlignName((UISlotVAlign)i)) return (UISlotVAlign)i;
    return UISlotVAlign::Fill;
}

// The UTF-8 walk moved to Renderer/UIFont.cpp, where the glyph loops use the
// same one: the caret and the glyphs have to agree about where a character
// begins, and two copies of that rule would eventually disagree.

const char* uiCursorName(UICursor c)
{
    switch (c)
    {
        case UICursor::Default:   return "Default";
        case UICursor::Arrow:     return "Arrow";
        case UICursor::Hand:      return "Hand";
        case UICursor::Text:      return "Text";
        case UICursor::Crosshair: return "Crosshair";
        case UICursor::ResizeWE:  return "Resize ⇔";
        case UICursor::ResizeNS:  return "Resize ⇕";
        case UICursor::Move:      return "Move";
        case UICursor::No:        return "No";
        case UICursor::Wait:      return "Wait";
        // Spelled out rather than drawn: the diagonal double arrows (U+2921/2922)
        // are not in the editor's font, and a property row that reads as a box
        // is worse than one that reads as two letters.
        case UICursor::ResizeNWSE:return "Resize NW-SE";
        case UICursor::ResizeNESW:return "Resize NE-SW";
        default:                  return "Default";
    }
}

// ── A property value on disk ─────────────────────────────────────────────────
// Written into whatever object the caller hands over, under keys of its own, so
// a value can share an object with the name it belongs to (see
// UIWidgetRef::writeJson) instead of needing a wrapper.
//
// The type travels as its NAME. A number would be one byte shorter and would
// change meaning the day somebody inserts a type into UIPropType instead of
// appending one — the failure being not a parse error but a colour read as a
// string, which is the kind that surfaces months later in someone's project.

namespace
{
    const char* propTypeName(UIPropType t)
    {
        switch (t)
        {
            case UIPropType::Float:      return "float";
            case UIPropType::Int:        return "int";
            case UIPropType::Bool:       return "bool";
            case UIPropType::String:     return "string";
            case UIPropType::Color:      return "color";
            case UIPropType::Vec2:       return "vec2";
            case UIPropType::StringList: return "stringList";
        }
        return "float";
    }
}

void uiPropValueToJson(nlohmann::json& out, const UIPropValue& v)
{
    out["type"] = propTypeName(v.type);
    switch (v.type)
    {
        case UIPropType::Float:  out["value"] = v.f;   break;
        case UIPropType::Int:    out["value"] = v.i;   break;
        case UIPropType::Bool:   out["value"] = v.b;   break;
        case UIPropType::String: out["value"] = v.s;   break;
        case UIPropType::Color:  out["value"] = { v.col.r, v.col.g, v.col.b, v.col.a }; break;
        case UIPropType::Vec2:   out["value"] = { v.v2.x, v.v2.y }; break;
        case UIPropType::StringList: out["value"] = v.list; break;
    }
}

UIPropValue uiPropValueFromJson(const nlohmann::json& o)
{
    const std::string t = o.value("type", std::string("float"));
    const auto it = o.find("value");
    const bool has = it != o.end();
    // An unreadable value falls back to the TYPE's zero rather than to nothing:
    // the parameter still exists and still writes, it just writes a default,
    // which is visible and fixable. Dropping it would leave the component
    // showing whatever it was authored with and no sign that anything was lost.
    if (t == "int")    return UIPropValue::ofInt(has && it->is_number() ? it->get<int>() : 0);
    if (t == "bool")   return UIPropValue::ofBool(has && it->is_boolean() && it->get<bool>());
    if (t == "string") return UIPropValue::ofString(has && it->is_string() ? it->get<std::string>()
                                                                          : std::string());
    if (t == "color")
    {
        glm::vec4 c{ 1.0f };
        if (has && it->is_array() && it->size() == 4)
            c = { (*it)[0].get<float>(), (*it)[1].get<float>(),
                  (*it)[2].get<float>(), (*it)[3].get<float>() };
        return UIPropValue::ofColor(c);
    }
    if (t == "vec2")
    {
        glm::vec2 v{ 0.0f };
        if (has && it->is_array() && it->size() == 2)
            v = { (*it)[0].get<float>(), (*it)[1].get<float>() };
        return UIPropValue::ofVec2(v);
    }
    if (t == "stringList")
    {
        UIPropValue r;
        r.type = UIPropType::StringList;
        if (has && it->is_array())
            for (const auto& s : *it) if (s.is_string()) r.list.push_back(s.get<std::string>());
        return r;
    }
    return UIPropValue::ofFloat(has && it->is_number() ? it->get<float>() : 0.0f);
}

UIPropValue uiPropValueCoerce(const UIPropValue& v, UIPropType want)
{
    if (v.type == want) return v;
    // What the value is worth as a number, whichever slot it came in through.
    // A Bool counts as 0/1 and a String as what std::stof can read off its
    // front — the two conversions a person would expect — and anything else is
    // 0, which is this type's zero and not a reinterpretation.
    const auto asNumber = [&]() -> float
    {
        switch (v.type)
        {
            case UIPropType::Float: return v.f;
            case UIPropType::Int:   return static_cast<float>(v.i);
            case UIPropType::Bool:  return v.b ? 1.0f : 0.0f;
            case UIPropType::String:
                try { return std::stof(v.s); } catch (...) { return 0.0f; }
            default: return 0.0f;
        }
    };
    switch (want)
    {
        case UIPropType::Float:  return UIPropValue::ofFloat(asNumber());
        case UIPropType::Int:    return UIPropValue::ofInt(static_cast<int>(asNumber()));
        case UIPropType::Bool:   return UIPropValue::ofBool(asNumber() != 0.0f);
        case UIPropType::String:
        {
            switch (v.type)
            {
                case UIPropType::Float: return UIPropValue::ofString(std::to_string(v.f));
                case UIPropType::Int:   return UIPropValue::ofString(std::to_string(v.i));
                case UIPropType::Bool:  return UIPropValue::ofString(v.b ? "true" : "false");
                default:                return UIPropValue::ofString(std::string());
            }
        }
        case UIPropType::Color:  return UIPropValue::ofColor(glm::vec4(1.0f));
        case UIPropType::Vec2:   return UIPropValue::ofVec2(glm::vec2(0.0f));
        case UIPropType::StringList:
        {
            UIPropValue r;
            r.type = UIPropType::StringList;
            if (v.type == UIPropType::String && !v.s.empty()) r.list.push_back(v.s);
            return r;
        }
    }
    return v;
}

// ── Property tables (one per widget type) ────────────────────────────────────
// ╔══════════════════════════════════════════════════════════════════════════╗
// ║  THESE NAMES ARE AN ON-DISK FORMAT.                                      ║
// ║                                                                          ║
// ║  A UI Widget asset is serialized with them and HorizonCode graphs         ║
// ║  reference properties by name (Get/Set Property nodes store the string).  ║
// ║  Renaming a row therefore breaks every saved widget and every graph that  ║
// ║  touches that property — silently, since a lookup miss just reads as the  ║
// ║  default value. test_ui_widgets.cpp pins the full name+type list per      ║
// ║  type; if that test fails you changed the format.                         ║
// ╚══════════════════════════════════════════════════════════════════════════╝
// Declaration order is the order the editor's detail panel shows them in.

const UIPropTable& UIPanel::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIPanel::color>({ "Color", UIPropType::Color }),
    };
    return t;
}

const UIPropTable& UIWidgetRef::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIWidgetRef::widgetPath>({ "Widget", UIPropType::String }),
    };
    return t;
}

void UIWidgetRef::writeJson(nlohmann::json& j) const
{
    j["widget"] = widgetPath;
    // Only when this copy was actually told something, like every other optional
    // field: a ref authored before components existed saves byte-identical.
    //
    // An ARRAY rather than an object keyed by name, because the order an author
    // set them in is the order they are shown in, and a JSON object is free to
    // reorder its keys — the same reason the Map container needed its own key
    // list (see the container work).
    if (!paramValues.empty())
    {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& [name, v] : paramValues)
        {
            nlohmann::json e;
            e["name"] = name;
            uiPropValueToJson(e, v);
            arr.push_back(std::move(e));
        }
        j["params"] = std::move(arr);
    }
}
void UIWidgetRef::readJson(const nlohmann::json& j)
{
    widgetPath = j.value("widget", widgetPath);
    paramValues.clear();
    if (const auto it = j.find("params"); it != j.end() && it->is_array())
        for (const auto& e : *it)
        {
            if (!e.is_object()) continue;
            std::string name = e.value("name", std::string());
            if (name.empty()) continue;
            paramValues.emplace_back(std::move(name), uiPropValueFromJson(e));
        }
}

const UIPropTable& UISafeArea::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UISafeArea::overscan>({ "Overscan", UIPropType::Float, 0.0f, 15.0f }),
    };
    return t;
}

const UIPropTable& UIInputGlyph::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIInputGlyph::inputAction>({ "Input Action", UIPropType::String }),
        uiprop::slot<&UIInputGlyph::fontSize>   ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIInputGlyph::color>      ({ "Color", UIPropType::Color }),
        uiprop::slot<&UIInputGlyph::textColor>  ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIInputGlyph::autoSize>   ({ "AutoSize", UIPropType::Bool }),
    };
    return t;
}

const UIPropTable& UIToast::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIToast::fontSize> ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIToast::color>    ({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIToast::textColor>({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIToast::duration> ({ "Duration", UIPropType::Float, 0.1f, 60.0f }),
        uiprop::slot<&UIToast::fade>     ({ "Fade", UIPropType::Float, 0.0f, 5.0f }),
        uiprop::slot<&UIToast::spacing>  ({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIToast::maxCount> ({ "Max Count", UIPropType::Int, 1.0f, 16.0f }),
        uiprop::slot<&UIToast::stackUp>  ({ "Stack Up", UIPropType::Bool }),
    };
    return t;
}

// Nothing of its own — a Spacer is its rect and nothing else.
const UIPropTable& UISeparator::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UISeparator::color>    ({ "Color", UIPropType::Color }),
        uiprop::slot<&UISeparator::thickness>({ "Thickness", UIPropType::Float, 0.0f, 200.0f }),
        // Turning it turns its rect with it: a 200 × 8 line set Vertical is
        // 8 × 200, not a 200 pixel wide slab with a line down the middle.
        uiprop::custom({ "Vertical", UIPropType::Bool },
            [](const UIElement& e) -> UIPropValue
            { return UIPropValue::ofBool(static_cast<const UISeparator&>(e).vertical); },
            [](UIElement& e, const UIPropValue& v)
            {
                UISeparator& s = static_cast<UISeparator&>(e);
                if (s.vertical != v.b) std::swap(s.sizeX, s.sizeY);
                s.vertical = v.b;
            }),
    };
    return t;
}

const UIPropTable& UISpacer::propTable() const
{
    static const UIPropTable t = {};
    return t;
}

const UIPropTable& UIListView::propTable() const
{
    // "Padding" and "Spacing" keep the names every other container uses: a list
    // is inset and gapped the same way a box is, and a second vocabulary for the
    // same two numbers would be one an author has to learn twice.
    static const UIPropTable t = {
        uiprop::slot<&UIListView::rowWidget>({ "Row Widget", UIPropType::String }),
        uiprop::slot<&UIListView::rowHeight>({ "Row Height", UIPropType::Float, 1.0f, 2000.0f }),
        uiprop::slot<&UIListView::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIListView::spacing>({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIListView::backColor>({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIListView::rowHoverColor>({ "Row Hover Color", UIPropType::Color }),
        uiprop::slot<&UIListView::rowSelectedColor>({ "Row Selected Color", UIPropType::Color }),
        uiprop::slot<&UIListView::selectionMode>({ "Selection", UIPropType::Int, 0.0f, 2.0f }),
        uiprop::slot<&UIListView::barWidth>({ "Bar Width", UIPropType::Float, 0.0f, 40.0f }),
        uiprop::slot<&UIListView::barColor>({ "Bar Color", UIPropType::Color }),
        // ── The header (plan 13.1) ───────────────────────────────────────────
        uiprop::slot<&UIListView::showHeader>({ "Show Header", UIPropType::Bool }),
        uiprop::slot<&UIListView::headerHeight>
            ({ "Header Height", UIPropType::Float, 8.0f, 200.0f }),
        uiprop::slot<&UIListView::headerColor>({ "Header Color", UIPropType::Color }),
        uiprop::slot<&UIListView::headerTextColor>
            ({ "Header Text Color", UIPropType::Color }),
        uiprop::slot<&UIListView::headerFontSize>
            ({ "Header Font Size", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIListView::resizableColumns>
            ({ "Resizable Columns", UIPropType::Bool }),
        uiprop::slot<&UIListView::columnWidths>({ "Column Widths", UIPropType::String }),
        // Both of these are the OWNER's to set: the list holds no items and
        // cannot sort any, so this pair is the little triangle and nothing more.
        uiprop::slot<&UIListView::sortColumn>
            ({ "Sort Column", UIPropType::Int, -1.0f, 128.0f }),
        uiprop::slot<&UIListView::sortAscending>({ "Sort Ascending", UIPropType::Bool }),
        // The item count is RUNTIME state and still belongs here: it is what a
        // graph sets to fill the list, and a Set Property node reaches it by
        // name like every other property. It is simply never serialized.
        //
        // Not a plain field slot: writing the number alone would leave a
        // selection pointing past the end and an offset beyond the new bottom,
        // so Set Property and Set List Count would do different amounts of work
        // for the same sentence. Both land on setItemCount instead.
        uiprop::custom({ "Item Count", UIPropType::Int, 0.0f, 1.0e9f },
            [](const UIElement& e) -> UIPropValue
            { return UIPropValue::ofInt(static_cast<const UIListView&>(e).itemCount); },
            [](UIElement& e, const UIPropValue& v)
            { static_cast<UIListView&>(e).setItemCount(v.i); }),
    };
    return t;
}

void UIListView::setItemCount(int n)
{
    itemCount = n > 0 ? n : 0;
    selection.erase(std::remove_if(selection.begin(), selection.end(),
        [this](int i){ return i >= itemCount; }), selection.end());
    if (hoveredRow >= itemCount) hoveredRow = -1;
    scrollOffset = std::clamp(scrollOffset, 0.0f, maxScroll());
}

bool UIListView::setSelected(int item, bool on)
{
    if (selectionMode == 0) return false;
    if (item < 0 || item >= itemCount) return false;
    const bool had = isSelected(item);
    if (had == on) return false;
    if (!on)
    {
        selection.erase(std::remove(selection.begin(), selection.end(), item),
                        selection.end());
        return true;
    }
    // Single mode is not "multiple, but please only pick one": picking replaces
    // what was there, which is the whole difference between the two modes.
    if (selectionMode == 1) selection.clear();
    selection.push_back(item);
    std::sort(selection.begin(), selection.end());
    return true;
}

bool UIListView::clearSelection()
{
    if (selection.empty()) return false;
    selection.clear();
    return true;
}

bool UIListView::scrollToItem(int item)
{
    if (item < 0 || item >= itemCount) return false;
    const float top    = item * rowStep();
    const float bottom = top + rowHeight;
    const float before = scrollOffset;
    // Above the view: put its top at the top. Below it: put its bottom at the
    // bottom. Already inside: leave it exactly where it is, because a list that
    // re-centres on every keystroke is a list nobody can read while stepping.
    if (top < scrollOffset)                        scrollOffset = top;
    else if (bottom > scrollOffset + innerHeight()) scrollOffset = bottom - innerHeight();
    scrollOffset = std::clamp(scrollOffset, 0.0f, maxScroll());
    return scrollOffset != before;
}

const UIPropTable& UIBoxBase::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIBoxBase::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::spacing>({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::sizeToContent>({ "Size To Content", UIPropType::Bool }),
        // Appended: the rows above are the order every saved graph and test
        // knows them in.
        uiprop::slot<&UIBoxBase::padLeft>({ "Padding Left", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padTop>({ "Padding Top", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padRight>({ "Padding Right", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padBottom>({ "Padding Bottom", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::justify>({ "Justify", UIPropType::Int, 0.0f,
                                            static_cast<float>(static_cast<int>(UIBoxJustify::COUNT) - 1) }),
        uiprop::slot<&UIBoxBase::reverse>({ "Reverse Order", UIPropType::Bool }),
    };
    return t;
}

// ── Track tokens ─────────────────────────────────────────────────────────────
UIGridTrack uiParseGridTrack(const std::string& token)
{
    // Trimmed and lowercased first: "  Auto " is what a human types.
    std::string t;
    for (char c : token) if (c != ' ' && c != '\t') t.push_back(static_cast<char>(std::tolower(
        static_cast<unsigned char>(c))));
    if (t == "auto") return { UIGridTrack::Kind::Auto, 0.0f };
    if (!t.empty() && t.back() == '*')
    {
        const std::string head = t.substr(0, t.size() - 1);
        if (head.empty()) return { UIGridTrack::Kind::Weight, 1.0f };
        try
        {
            const float w = std::stof(head);
            return { UIGridTrack::Kind::Weight, w > 0.0f ? w : 1.0f };
        }
        catch (...) { return { UIGridTrack::Kind::Weight, 1.0f }; }
    }
    try
    {
        std::size_t used = 0;
        const float v = std::stof(t, &used);
        // "12px" or "12 nonsense" is not a number anybody meant — fall through
        // to the visible default rather than silently reading the 12.
        if (used == t.size() && v >= 0.0f) return { UIGridTrack::Kind::Fixed, v };
    }
    catch (...) {}
    // Unreadable: one share. A track you can SEE and fix beats one that
    // collapsed to nothing and hid the typo.
    return { UIGridTrack::Kind::Weight, 1.0f };
}

const UIPropTable& UIGrid::propTable() const
{
    // The two lists are custom slots and not plain fields: writing them has to
    // re-parse, or a Set Property from a graph would change the words and leave
    // the layout running on the old ones.
    static const UIPropTable t = {
        uiprop::custom({ "Column Sizes", UIPropType::StringList },
            [](const UIElement& e) -> UIPropValue
            { UIPropValue v; v.type = UIPropType::StringList;
              v.list = static_cast<const UIGrid&>(e).columns; return v; },
            [](UIElement& e, const UIPropValue& v)
            { auto& g = static_cast<UIGrid&>(e); g.columns = v.list; g.reparse(); }),
        uiprop::custom({ "Row Sizes", UIPropType::StringList },
            [](const UIElement& e) -> UIPropValue
            { UIPropValue v; v.type = UIPropType::StringList;
              v.list = static_cast<const UIGrid&>(e).rows; return v; },
            [](UIElement& e, const UIPropValue& v)
            { auto& g = static_cast<UIGrid&>(e); g.rows = v.list; g.reparse(); }),
        uiprop::slot<&UIGrid::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIGrid::spacing>({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIGrid::rowSpacing>({ "Row Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIGrid::sizeToContent>({ "Size To Content", UIPropType::Bool }),
        uiprop::slot<&UIBoxBase::padLeft>({ "Padding Left", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padTop>({ "Padding Top", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padRight>({ "Padding Right", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padBottom>({ "Padding Bottom", UIPropType::Float, 0.0f, 200.0f }),
    };
    return t;
}

const UIPropTable& UIWrapBox::propTable() const
{
    // Padding and Spacing keep the container names; Line Spacing is the one
    // number a wrapping row has that a straight one does not.
    static const UIPropTable t = {
        uiprop::slot<&UIWrapBox::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIWrapBox::spacing>({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIWrapBox::lineSpacing>({ "Line Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIWrapBox::sizeToContent>({ "Size To Content", UIPropType::Bool }),
        uiprop::slot<&UIBoxBase::padLeft>({ "Padding Left", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padTop>({ "Padding Top", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padRight>({ "Padding Right", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padBottom>({ "Padding Bottom", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::justify>({ "Justify", UIPropType::Int, 0.0f,
                                            static_cast<float>(static_cast<int>(UIBoxJustify::COUNT) - 1) }),
    };
    return t;
}

const UIPropTable& UIScrollBox::propTable() const
{
    // Padding and Spacing keep the names the slot algorithm reads by; the two
    // extra rows are this type's own.
    static const UIPropTable t = {
        uiprop::slot<&UIScrollBox::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIScrollBox::spacing>({ "Spacing", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIScrollBox::sizeToContent>({ "Size To Content", UIPropType::Bool }),
        uiprop::slot<&UIScrollBox::barWidth>({ "Bar Width", UIPropType::Float, 0.0f, 40.0f }),
        uiprop::slot<&UIScrollBox::barColor>({ "Bar Color", UIPropType::Color }),
        uiprop::slot<&UIBoxBase::padLeft>({ "Padding Left", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padTop>({ "Padding Top", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padRight>({ "Padding Right", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::padBottom>({ "Padding Bottom", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UIBoxBase::justify>({ "Justify", UIPropType::Int, 0.0f,
                                            static_cast<float>(static_cast<int>(UIBoxJustify::COUNT) - 1) }),
        uiprop::slot<&UIBoxBase::reverse>({ "Reverse Order", UIPropType::Bool }),
    };
    return t;
}

const UIPropTable& UIImage::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIImage::tint>({ "Tint", UIPropType::Color }),
        uiprop::slot<&UIImage::sliceLeft>  ({ "Slice Left",   UIPropType::Float }),
        uiprop::slot<&UIImage::sliceTop>   ({ "Slice Top",    UIPropType::Float }),
        uiprop::slot<&UIImage::sliceRight> ({ "Slice Right",  UIPropType::Float }),
        uiprop::slot<&UIImage::sliceBottom>({ "Slice Bottom", UIPropType::Float }),
        uiprop::slot<&UIImage::sliceFillCentre>({ "Slice Fill Centre", UIPropType::Bool }),
        uiprop::slot<&UIImage::flipH>({ "Flip Horizontal", UIPropType::Bool }),
        uiprop::slot<&UIImage::flipV>({ "Flip Vertical",   UIPropType::Bool }),
        uiprop::slot<&UIImage::pixelated>({ "Pixelated", UIPropType::Bool }),
        uiprop::slot<&UIImage::sheetColumns>({ "Sheet Columns", UIPropType::Int, 1.0f, 64.0f }),
        uiprop::slot<&UIImage::sheetRows>   ({ "Sheet Rows",    UIPropType::Int, 1.0f, 64.0f }),
        uiprop::slot<&UIImage::sheetFrames> ({ "Sheet Frames",  UIPropType::Int, 0.0f, 4096.0f }),
        uiprop::slot<&UIImage::sheetFps>    ({ "Sheet FPS",     UIPropType::Float, 0.0f, 120.0f }),
    };
    return t;
}

const UIPropTable& UIText::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIText::text>    ({ "Text", UIPropType::String, 0.0f, 0.0f, /*multiline=*/true }),
        uiprop::slot<&UIText::fontSize>({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIText::color>   ({ "Color", UIPropType::Color }),
        uiprop::slot<&UIText::wordWrap>({ "WordWrap", UIPropType::Bool }),
        uiprop::slot<&UIText::autoSize>({ "AutoSize", UIPropType::Bool }),
        uiprop::slot<&UIText::richText>({ "RichText", UIPropType::Bool }),
        // Named the way the field names them, so a theme binding written for one
        // resolves the same way on the other.
        uiprop::slot<&UIText::selectable>    ({ "Selectable", UIPropType::Bool }),
        uiprop::slot<&UIText::selectionColor>({ "Selection Color", UIPropType::Color }),
        // 0/1/2 each. The details panel draws these two as ONE 3×3 grid (see
        // UIEditorPanel) rather than as two number fields — the first attribute
        // that needed a hand-built editor, because "which of nine positions" is
        // not a number anybody wants to type.
        uiprop::slot<&UIText::alignH>({ "Align H", UIPropType::Int, 0.0f, 2.0f }),
        uiprop::slot<&UIText::alignV>({ "Align V", UIPropType::Int, 0.0f, 2.0f }),
        uiprop::slot<&UIText::textShadow>      ({ "Text Shadow", UIPropType::Bool }),
        uiprop::slot<&UIText::textShadowOffset>({ "Text Shadow Offset", UIPropType::Vec2 }),
        uiprop::slot<&UIText::textShadowColor> ({ "Text Shadow Color", UIPropType::Color }),
        uiprop::slot<&UIText::outlineWidth>    ({ "Outline Width", UIPropType::Float, 0.0f, 10.0f }),
        uiprop::slot<&UIText::outlineColor>    ({ "Outline Color", UIPropType::Color }),
    };
    return t;
}

const UIPropTable& UIButton::propTable() const
{
    // Three state colours and nothing else of its own: the caption is a child
    // now (see UIButton), and the rest of a button's look — corner radius,
    // border, gradient — are the shared surface properties every surface has.
    static const UIPropTable t = {
        uiprop::slot<&UIButton::color>       ({ "Normal Color", UIPropType::Color }),
        uiprop::slot<&UIButton::hoveredColor>({ "Hovered Color", UIPropType::Color }),
        uiprop::slot<&UIButton::pressedColor>({ "Pressed Color", UIPropType::Color }),
    };
    return t;
}

const UIPropTable& UICheckBox::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UICheckBox::checked>   ({ "Checked", UIPropType::Bool }),
        uiprop::slot<&UICheckBox::label>     ({ "Label", UIPropType::String }),
        uiprop::slot<&UICheckBox::fontSize>  ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UICheckBox::boxColor>  ({ "Box Color", UIPropType::Color }),
        uiprop::slot<&UICheckBox::checkColor>({ "Check Color", UIPropType::Color }),
        uiprop::slot<&UICheckBox::textColor> ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UICheckBox::switchStyle>({ "Switch", UIPropType::Bool }),
        // Same name the label already uses for the same idea (see UIText).
        uiprop::slot<&UICheckBox::autoSize>({ "AutoSize", UIPropType::Bool }),
    };
    return t;
}

const UIPropTable& UISlider::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UISlider::value>      ({ "Value", UIPropType::Float }),
        uiprop::slot<&UISlider::minValue>   ({ "Min", UIPropType::Float }),
        uiprop::slot<&UISlider::maxValue>   ({ "Max", UIPropType::Float }),
        uiprop::slot<&UISlider::step>       ({ "Step", UIPropType::Float }),
        uiprop::slot<&UISlider::vertical>   ({ "Vertical", UIPropType::Bool }),
        uiprop::slot<&UISlider::range>      ({ "Range", UIPropType::Bool }),
        uiprop::slot<&UISlider::valueLow>   ({ "Value Low", UIPropType::Float }),
        uiprop::slot<&UISlider::trackColor> ({ "Track Color", UIPropType::Color }),
        uiprop::slot<&UISlider::fillColor>  ({ "Fill Color", UIPropType::Color }),
        uiprop::slot<&UISlider::handleColor>({ "Handle Color", UIPropType::Color }),
    };
    return t;
}

const UIPropTable& UIProgressBar::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIProgressBar::value>    ({ "Value", UIPropType::Float, 0.0f, 1.0f }),
        uiprop::slot<&UIProgressBar::indeterminate>({ "Indeterminate", UIPropType::Bool }),
        uiprop::slot<&UIProgressBar::radial>   ({ "Radial", UIPropType::Bool }),
        uiprop::slot<&UIProgressBar::startAngle>({ "Start Angle", UIPropType::Float, 0.0f, 360.0f }),
        uiprop::slot<&UIProgressBar::backColor>({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIProgressBar::fillColor>({ "Fill Color", UIPropType::Color }),
    };
    return t;
}

const UIPropTable& UITextInput::propTable() const
{
    // Caret and selection are runtime state, not properties: they are where the
    // player is, not what the field is.
    static const UIPropTable t = {
        uiprop::slot<&UITextInput::text>       ({ "Text", UIPropType::String }),
        uiprop::slot<&UITextInput::placeholder>({ "Placeholder", UIPropType::String }),
        uiprop::slot<&UITextInput::fontSize>   ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UITextInput::backColor>  ({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UITextInput::textColor>  ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UITextInput::selectionColor>({ "Selection Color", UIPropType::Color }),
        uiprop::slot<&UITextInput::maxLength>  ({ "Max Length", UIPropType::Int }),
        uiprop::slot<&UITextInput::password>   ({ "Password", UIPropType::Bool }),
        uiprop::slot<&UITextInput::editable>   ({ "Editable", UIPropType::Bool }),
        uiprop::slot<&UITextInput::selectable> ({ "Selectable", UIPropType::Bool }),
        uiprop::slot<&UITextInput::multiline>  ({ "Multiline", UIPropType::Bool }),
        uiprop::slot<&UITextInput::wrapText>   ({ "Wrap Text", UIPropType::Bool }),
        // 0 anything, 1 whole numbers, 2 decimals, 3 the characters in Allowed
        // Characters. See UITextInput::Filter.
        uiprop::slot<&UITextInput::inputFilter>({ "Input Filter", UIPropType::Int, 0.0f, 3.0f }),
        uiprop::slot<&UITextInput::allowedChars>({ "Allowed Characters", UIPropType::String }),
        uiprop::slot<&UITextInput::clearButton>({ "Clear Button", UIPropType::Bool }),
        uiprop::slot<&UITextInput::steppers>   ({ "Steppers", UIPropType::Bool }),
        uiprop::slot<&UITextInput::step>       ({ "Step", UIPropType::Float }),
        uiprop::slot<&UITextInput::minValue>   ({ "Min Value", UIPropType::Float }),
        uiprop::slot<&UITextInput::maxValue>   ({ "Max Value", UIPropType::Float }),
    };
    return t;
}

// One character at a time, judged against what the field already holds: "-" is
// only a minus sign in front, and a second "." is not a decimal point.
bool UITextInput::acceptsCharacter(const std::string& ch, size_t atByte) const
{
    if (ch.empty()) return false;
    switch (inputFilter)
    {
    case FilterCustom:
        // No list = no rule (see allowedChars).
        if (allowedChars.empty()) return true;
        return allowedChars.find(ch) != std::string::npos;

    case FilterInteger:
    case FilterDecimal:
    {
        // Multi-byte characters are never digits or signs.
        if (ch.size() != 1) return false;
        const char c = ch[0];
        if (c >= '0' && c <= '9') return true;
        if (c == '-')
        {
            // Only as the very first character, and only once. `atByte` is where
            // it would land, so this also refuses a minus typed into the middle.
            return atByte == 0 && text.find('-') == std::string::npos;
        }
        if (c == '.' && inputFilter == FilterDecimal)
        {
            // One point, and never before the sign.
            if (text.find('.') != std::string::npos) return false;
            return !(atByte == 0 && !text.empty() && text[0] == '-');
        }
        return false;
    }

    case FilterAny:
    default:
        return true;
    }
}

void UITextInput::recordEdit(const EditState& before, EditKind kind, bool coalesce)
{
    // An edit that did not change anything is not a step to come back to. This
    // is what lets the callers snapshot unconditionally and hand the snapshot
    // over on every exit path, instead of each of them working out whether the
    // keystroke survived the filter, the length limit and the read-only flag.
    if (before.text == text) return;
    redoStack.clear();
    // Continuing the open group means NOT pushing: the state to come back to is
    // the one from the start of the run, which is already on the stack.
    if (coalesce && openRun == kind && !undoStack.empty()) return;
    undoStack.push_back(before);
    if (undoStack.size() > kMaxUndoSteps)
        undoStack.erase(undoStack.begin(),
                        undoStack.begin() + static_cast<long>(undoStack.size() - kMaxUndoSteps));
    // An edit that refused to be merged INTO a group does not open one either:
    // a paste is a step by itself, and the character typed straight after it
    // must not be swallowed by it. Only a mergeable edit leaves a run open.
    openRun = coalesce ? kind : EditKind::None;
}

namespace
{
// The half of undo and redo that is the same in both directions: hand the state
// you are in to the other stack, take the top of this one, become it.
bool uiTextStep(UITextInput& ti, std::vector<UITextInput::EditState>& from,
                std::vector<UITextInput::EditState>& to)
{
    if (from.empty()) return false;
    to.push_back({ ti.text, ti.caret, ti.selAnchor });
    const UITextInput::EditState s = from.back();
    from.pop_back();
    ti.text      = s.text;
    ti.caret     = s.caret;
    ti.selAnchor = s.selAnchor;
    ti.clampCaret();
    ti.preferredCaretX = -1.0f;
    // Whatever run was open belongs to the text that just went away.
    ti.sealUndoRun();
    return true;
}
} // namespace

bool UITextInput::undoEdit() { return uiTextStep(*this, undoStack, redoStack); }
bool UITextInput::redoEdit() { return uiTextStep(*this, redoStack, undoStack); }

const UIPropTable& UIComboBox::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIComboBox::options>       ({ "Options", UIPropType::StringList }),
        uiprop::slot<&UIComboBox::selectedIndex> ({ "Selected Index", UIPropType::Int }),
        uiprop::slot<&UIComboBox::fontSize>      ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIComboBox::backColor>     ({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIComboBox::textColor>     ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIComboBox::highlightColor>({ "Highlight Color", UIPropType::Color }),
        uiprop::slot<&UIComboBox::autoSize>      ({ "AutoSize", UIPropType::Bool }),
        // UIText's names: the details panel draws the pair as one 3×3 grid.
        uiprop::slot<&UIComboBox::alignH>({ "Align H", UIPropType::Int, 0.0f, 2.0f }),
        uiprop::slot<&UIComboBox::alignV>({ "Align V", UIPropType::Int, 0.0f, 2.0f }),
    };
    return t;
}

const UIPropTable& UIContextMenu::propTable() const
{
    // The ComboBox's rows that a menu has, under the same names, so a theme or a
    // graph that styles one styles the other. No Selected Index and no AutoSize.
    static const UIPropTable t = {
        uiprop::slot<&UIComboBox::options>       ({ "Options", UIPropType::StringList }),
        uiprop::slot<&UIContextMenu::rowHeight>  ({ "Row Height", UIPropType::Float, 8.0f, 200.0f }),
        uiprop::slot<&UIComboBox::fontSize>      ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIComboBox::backColor>     ({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIComboBox::textColor>     ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIComboBox::highlightColor>({ "Highlight Color", UIPropType::Color }),
        uiprop::slot<&UIContextMenu::openOnRightClick>({ "Open On Right Click", UIPropType::Bool }),
    };
    return t;
}

// The three entry points every table serves. A name that is not in the table
// reads as a default-constructed value and writes nowhere — the same silent
// behaviour the per-class if-chains had.

std::vector<UIPropDesc> UIElement::properties() const
{
    const UIPropTable& t = propTable();
    std::vector<UIPropDesc> out;
    out.reserve(t.size());
    for (const UIPropSlot& s : t) out.push_back(s.desc);
    return out;
}

UIPropValue UIElement::getProp(const std::string& name) const
{
    for (const UIPropSlot& s : propTable())
        if (s.desc.name == name) return s.get(*this);
    return {};
}

void UIElement::setProp(const std::string& name, const UIPropValue& v)
{
    for (const UIPropSlot& s : propTable())
        if (s.desc.name == name) { s.set(*this, v); return; }
}

// ── Shared base properties (CORE-603) ─────────────────────────────────────────
// Every property all elements share, ONE row each: its descriptor, how to read
// it, how to write it, and on which elements allProperties() offers it. These
// used to be four lists (a getter if-chain, a setter if-chain, uiBaseProperties
// and allProperties' own push_backs), and they had drifted: allProperties did
// not offer Accepts Drop / Draggable / Drag Payload, so WidgetManager's "is
// this a property at all?" test said no to them, and it gave Gradient Angle /
// Gradient Shape ranges the shared list did not have.
// The row order is uiBaseProperties' order and, apart from the asset slots,
// allProperties' order too; test_ui_widgets pins that every row reads back with
// the type its descriptor promises.
namespace
{
enum class BaseOffer : std::uint8_t
{
    Always,         // every element
    Surface,        // hasSurfaceStyle(): a Text label does not grow a border that outlines nothing
    MaterialSlot,   // hasMaterialSlot()
    TextureSlot,    // hasTextureSlot()
    FontSlot,       // types whose own table has "FontSize" (the heuristic the details panel uses)
    Interactive,    // interactive(): the three sounds, which only something you can use makes
};

struct BaseProp
{
    UIPropDesc  desc;
    BaseOffer   offer;
    UIPropValue (*get)(const UIElement&);
    void        (*set)(UIElement&, const UIPropValue&);
};

const std::vector<BaseProp>& baseProps()
{
    using V = UIPropValue;
    using T = UIPropType;
    static const std::vector<BaseProp> rows = {
        { { "Visible", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.visible); },
          [](UIElement& e, const V& v) { e.visible = v.b; } },
        { { "Hit Testable", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.hitTestable); },
          [](UIElement& e, const V& v) { e.hitTestable = v.b; } },
        { { "Takes Pointer", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.takesPointer); },
          [](UIElement& e, const V& v) { e.takesPointer = v.b; } },
        { { "Window Drag", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.windowDrag); },
          [](UIElement& e, const V& v) { e.windowDrag = v.b; } },
        { { "Clip Children", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.clipChildren); },
          [](UIElement& e, const V& v) { e.clipChildren = v.b; } },
        { { "Focus Frame", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.focusFrame); },
          [](UIElement& e, const V& v) { e.focusFrame = v.b; } },
        { { "Accepts Drop", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.acceptsDrop); },
          [](UIElement& e, const V& v) { e.acceptsDrop = v.b; } },
        { { "Draggable", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.draggable); },
          [](UIElement& e, const V& v) { e.draggable = v.b; } },
        // Beside Draggable rather than down with the other strings: the two
        // are one feature.
        { { "Drag Payload", T::String }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofString(e.dragPayload); },
          [](UIElement& e, const V& v) { e.dragPayload = v.s; } },
        { { "Enabled", T::Bool }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofBool(e.enabled); },
          [](UIElement& e, const V& v) { e.enabled = v.b; } },
        { { "Render Opacity", T::Float, 0.0f, 1.0f }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.renderOpacity); },
          [](UIElement& e, const V& v) { e.renderOpacity = v.f < 0.0f ? 0.0f : (v.f > 1.0f ? 1.0f : v.f); } },
        // Offered on every type, not only the ones that blend today: it is a
        // property of the ELEMENT, a theme sets it once for a whole application,
        // and a row that appears and disappears depending on the widget type is a
        // row nobody trusts. What each type does with it is the renderer's business.
        // A negative transition is a state change running backwards, which is
        // nothing; it lands on 0, the value that means "at once".
        { { "Transition", T::Float, 0.0f, 2.0f }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.transition); },
          [](UIElement& e, const V& v) { e.transition = v.f < 0.0f ? 0.0f : v.f; } },
        // What each state does without a material (UIElement::stateEffects):
        // three rows per state, on every type for the reason "Transition" is.
#define HE_UI_STATE_EFFECT_ROWS(Name, State)                                                       \
        { { Name " Scale", T::Float, 0.5f, 1.5f }, BaseOffer::Always,                                 \
          [](const UIElement& e) { return V::ofFloat(e.stateEffects[(int)UIEffectState::State].scale); }, \
          [](UIElement& e, const V& v) { e.stateEffects[(int)UIEffectState::State].scale = std::max(0.0f, v.f); } }, \
        { { Name " Tint", T::Color }, BaseOffer::Always,                                              \
          [](const UIElement& e) { return V::ofColor(e.stateEffects[(int)UIEffectState::State].tint); },  \
          [](UIElement& e, const V& v) { e.stateEffects[(int)UIEffectState::State].tint = v.col; } },    \
        { { Name " Offset", T::Vec2 }, BaseOffer::Always,                                             \
          [](const UIElement& e) { const UIStateEffect& fx = e.stateEffects[(int)UIEffectState::State]; \
                                   return V::ofVec2({ fx.offsetX, fx.offsetY }); },                   \
          [](UIElement& e, const V& v) { UIStateEffect& fx = e.stateEffects[(int)UIEffectState::State]; \
                                         fx.offsetX = v.v2.x; fx.offsetY = v.v2.y; } }
        HE_UI_STATE_EFFECT_ROWS("Hovered",  Hovered),
        HE_UI_STATE_EFFECT_ROWS("Pressed",  Pressed),
        HE_UI_STATE_EFFECT_ROWS("Focused",  Focused),
        HE_UI_STATE_EFFECT_ROWS("Disabled", Disabled),
#undef HE_UI_STATE_EFFECT_ROWS
        // No clamp: all three ranges mean something (see UIElement::tabIndex).
        { { "Tab Index", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.tabIndex); },
          [](UIElement& e, const V& v) { e.tabIndex = v.i; } },
        { { "Slot Fill", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotFill); },
          [](UIElement& e, const V& v) { e.slotFill = v.f < 0.0f ? 0.0f : v.f; } },
        // A number outside the enum lands on Fill, the value that means "as before".
        { { "Slot Align H", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt((int)e.slotHAlign); },
          [](UIElement& e, const V& v) {
              e.slotHAlign = (v.i >= 0 && v.i < (int)UISlotHAlign::COUNT) ? (UISlotHAlign)v.i : UISlotHAlign::Fill; } },
        { { "Slot Align V", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt((int)e.slotVAlign); },
          [](UIElement& e, const V& v) {
              e.slotVAlign = (v.i >= 0 && v.i < (int)UISlotVAlign::COUNT) ? (UISlotVAlign)v.i : UISlotVAlign::Fill; } },
        // "Slot Padding" is all four sides as ONE number, the way "Corner Radius"
        // is all four corners: reading it back gives the left side, so a graph
        // that set it reads its own value. The four named rows are the per-side
        // form the audit asked for. Floored at 0: a negative margin would be a
        // slot that overlaps its neighbour, and the box walk assumes it never
        // has to subtract.
        { { "Slot Padding", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotPadLeft); },
          [](UIElement& e, const V& v) {
              e.slotPadLeft = e.slotPadTop = e.slotPadRight = e.slotPadBottom = std::max(0.0f, v.f); } },
        { { "Slot Padding Left", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotPadLeft); },
          [](UIElement& e, const V& v) { e.slotPadLeft = std::max(0.0f, v.f); } },
        { { "Slot Padding Top", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotPadTop); },
          [](UIElement& e, const V& v) { e.slotPadTop = std::max(0.0f, v.f); } },
        { { "Slot Padding Right", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotPadRight); },
          [](UIElement& e, const V& v) { e.slotPadRight = std::max(0.0f, v.f); } },
        { { "Slot Padding Bottom", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.slotPadBottom); },
          [](UIElement& e, const V& v) { e.slotPadBottom = std::max(0.0f, v.f); } },
        // -1 stays -1: it is not an out-of-range cell, it is "the next free one".
        { { "Grid Column", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.gridColumn); },
          [](UIElement& e, const V& v) { e.gridColumn = v.i < -1 ? -1 : v.i; } },
        { { "Grid Row", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.gridRow); },
          [](UIElement& e, const V& v) { e.gridRow = v.i < -1 ? -1 : v.i; } },
        { { "Column Span", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.gridColumnSpan); },
          [](UIElement& e, const V& v) { e.gridColumnSpan = v.i < 1 ? 1 : v.i; } },
        { { "Row Span", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.gridRowSpan); },
          [](UIElement& e, const V& v) { e.gridRowSpan = v.i < 1 ? 1 : v.i; } },
        { { "Rotation", T::Float }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofFloat(e.rotation); },
          [](UIElement& e, const V& v) { e.rotation = v.f; } },
        { { "Position", T::Vec2 }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofVec2({ e.posX, e.posY }); },
          [](UIElement& e, const V& v) { e.posX = v.v2.x; e.posY = v.v2.y; } },
        { { "Size", T::Vec2 }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofVec2({ e.sizeX, e.sizeY }); },
          [](UIElement& e, const V& v) { e.sizeX = v.v2.x; e.sizeY = v.v2.y; } },
        // Beside Size, and shaped like it: what an author sets here is one pair,
        // and two scalar rows for one idea is how somebody ends up with a floor on
        // the width and none on the height without meaning to. 0 on an axis = no
        // bound on that axis. Floored at 0, which is the value that means "no
        // bound": a negative one would be a third meaning nobody could name, and
        // clamping it here keeps uiElementRect from having to ask.
        { { "Min Size", T::Vec2 }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofVec2({ e.minSizeX, e.minSizeY }); },
          [](UIElement& e, const V& v) { e.minSizeX = std::max(0.0f, v.v2.x); e.minSizeY = std::max(0.0f, v.v2.y); } },
        { { "Max Size", T::Vec2 }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofVec2({ e.maxSizeX, e.maxSizeY }); },
          [](UIElement& e, const V& v) { e.maxSizeX = std::max(0.0f, v.v2.x); e.maxSizeY = std::max(0.0f, v.v2.y); } },
        { { "Layer", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt(e.layer); },
          [](UIElement& e, const V& v) { e.layer = v.i; } },
        { { "Hover Cursor", T::Int }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofInt((int)e.hoverCursor); },
          [](UIElement& e, const V& v) {
              e.hoverCursor = (v.i >= 0 && v.i < (int)UICursor::COUNT) ? (UICursor)v.i : UICursor::Default; } },
        // Asset slots only where the editor exposes them; allProperties lists
        // these three after everything else.
        { { "Material", T::String }, BaseOffer::MaterialSlot,
          [](const UIElement& e) { return V::ofString(e.material); },
          [](UIElement& e, const V& v) { e.material = v.s; } },
        // The state effects that need a shader. Beside Material and offered
        // where it is: the engine puts the material it builds for them into that
        // slot, so a type without one could do nothing with them.
#define HE_UI_STATE_SHADER_ROWS(Name, State)                                                         \
        { { Name " Glow", T::Color }, BaseOffer::MaterialSlot,                                          \
          [](const UIElement& e) { return V::ofColor(e.stateEffects[(int)UIEffectState::State].glow); }, \
          [](UIElement& e, const V& v) { e.stateEffects[(int)UIEffectState::State].glow = v.col; } },   \
        { { Name " Sheen", T::Float, 0.0f, 1.0f }, BaseOffer::MaterialSlot,                             \
          [](const UIElement& e) { return V::ofFloat(e.stateEffects[(int)UIEffectState::State].sheen); }, \
          [](UIElement& e, const V& v) { e.stateEffects[(int)UIEffectState::State].sheen = std::clamp(v.f, 0.0f, 1.0f); } }, \
        { { Name " Desaturate", T::Float, 0.0f, 1.0f }, BaseOffer::Always, /* on the quad colours */      \
          [](const UIElement& e) { return V::ofFloat(e.stateEffects[(int)UIEffectState::State].desaturate); }, \
          [](UIElement& e, const V& v) { e.stateEffects[(int)UIEffectState::State].desaturate = std::clamp(v.f, 0.0f, 1.0f); } }
        HE_UI_STATE_SHADER_ROWS("Hovered",  Hovered),
        HE_UI_STATE_SHADER_ROWS("Pressed",  Pressed),
        HE_UI_STATE_SHADER_ROWS("Focused",  Focused),
        HE_UI_STATE_SHADER_ROWS("Disabled", Disabled),
#undef HE_UI_STATE_SHADER_ROWS
        // The path is the authored value; the resolved id is transient and the
        // runtime re-resolves it when this changes (WidgetManager watches both).
        { { "Texture", T::String }, BaseOffer::TextureSlot,
          [](const UIElement& e) { return V::ofString(e.texture); },
          [](UIElement& e, const V& v) { e.texture = v.s; } },
        { { "Font", T::String }, BaseOffer::FontSlot,
          [](const UIElement& e) { return V::ofString(e.font); },
          [](UIElement& e, const V& v) { e.font = v.s; } },
        // -1 = the type's own default (see UIElement::textAlign).
        { { "Text Align", T::Int, -1.0f, 2.0f }, BaseOffer::FontSlot,
          [](const UIElement& e) { return V::ofInt(e.textAlign); },
          [](UIElement& e, const V& v) { e.textAlign = std::clamp(v.i, -1, 2); } },
        { { "Hover Sound", T::String }, BaseOffer::Interactive,
          [](const UIElement& e) { return V::ofString(e.hoverSound); },
          [](UIElement& e, const V& v) { e.hoverSound = v.s; } },
        { { "Click Sound", T::String }, BaseOffer::Interactive,
          [](const UIElement& e) { return V::ofString(e.clickSound); },
          [](UIElement& e, const V& v) { e.clickSound = v.s; } },
        { { "Focus Sound", T::String }, BaseOffer::Interactive,
          [](const UIElement& e) { return V::ofString(e.focusSound); },
          [](UIElement& e, const V& v) { e.focusSound = v.s; } },
        { { "Tooltip", T::String }, BaseOffer::Always,
          [](const UIElement& e) { return V::ofString(e.tooltip); },
          [](UIElement& e, const V& v) { e.tooltip = v.s; } },
        // Border ("Schicht 0"): a style on the element's own surface.
        // "Corner Radius" is the whole rounding as ONE number, which is what it has
        // always been and what nearly every element wants. Reading it back gives the
        // top-left corner, so a graph that set it reads its own value; writing it
        // rounds ALL FOUR corners — the property a script or a theme sets when it
        // means "round this thing". The four named rows address a single corner;
        // both are real properties a graph can set.
        { { "Corner Radius", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.cornerRadius.x); },
          [](UIElement& e, const V& v) { e.cornerRadius = glm::vec4(std::max(0.0f, v.f)); } },
        { { "Corner TL", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.cornerRadius.x); },
          [](UIElement& e, const V& v) { e.cornerRadius.x = std::max(0.0f, v.f); } },
        { { "Corner TR", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.cornerRadius.y); },
          [](UIElement& e, const V& v) { e.cornerRadius.y = std::max(0.0f, v.f); } },
        { { "Corner BR", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.cornerRadius.z); },
          [](UIElement& e, const V& v) { e.cornerRadius.z = std::max(0.0f, v.f); } },
        { { "Corner BL", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.cornerRadius.w); },
          [](UIElement& e, const V& v) { e.cornerRadius.w = std::max(0.0f, v.f); } },
        { { "Border Width", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.borderWidth); },
          [](UIElement& e, const V& v) { e.borderWidth = v.f < 0.0f ? 0.0f : v.f; } },
        { { "Border Color", T::Color }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofColor(e.borderColor); },
          [](UIElement& e, const V& v) { e.borderColor = v.col; } },
        // Split into three plain properties rather than one gradient object:
        // the designer's property editor is generic over UIPropType, so anything
        // expressed in the existing kinds gets its editor for free.
        { { "Gradient", T::Bool }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofBool(e.gradient); },
          [](UIElement& e, const V& v) { e.gradient = v.b; } },
        { { "Gradient Color", T::Color }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofColor(e.gradientColor); },
          [](UIElement& e, const V& v) { e.gradientColor = v.col; } },
        { { "Gradient Angle", T::Float, 0.0f, 360.0f }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.gradientAngle); },
          [](UIElement& e, const V& v) { e.gradientAngle = v.f; } },
        { { "Gradient Shape", T::Int, 0.0f, 1.0f }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofInt(e.gradientShape); },
          [](UIElement& e, const V& v) { e.gradientShape = (v.i == 1) ? 1 : 0; } },
        { { "Shadow", T::Bool }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofBool(e.shadow); },
          [](UIElement& e, const V& v) { e.shadow = v.b; } },
        { { "Shadow Color", T::Color }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofColor(e.shadowColor); },
          [](UIElement& e, const V& v) { e.shadowColor = v.col; } },
        { { "Shadow Blur", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.shadowBlur); },
          [](UIElement& e, const V& v) { e.shadowBlur = std::max(0.0f, v.f); } },
        { { "Shadow Offset", T::Vec2 }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofVec2({ e.shadowOffsetX, e.shadowOffsetY }); },
          [](UIElement& e, const V& v) { e.shadowOffsetX = v.v2.x; e.shadowOffsetY = v.v2.y; } },
        { { "Inner Shadow", T::Bool }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofBool(e.innerShadow); },
          [](UIElement& e, const V& v) { e.innerShadow = v.b; } },
        { { "Inner Shadow Color", T::Color }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofColor(e.innerShadowColor); },
          [](UIElement& e, const V& v) { e.innerShadowColor = v.col; } },
        { { "Inner Shadow Blur", T::Float }, BaseOffer::Surface,
          [](const UIElement& e) { return V::ofFloat(e.innerShadowBlur); },
          [](UIElement& e, const V& v) { e.innerShadowBlur = std::max(0.0f, v.f); } },
    };
    return rows;
}

// getPropAny/setPropAny run per sample of every running UI animation clip
// (WidgetManager::applyClipAt), so the name is hashed once instead of compared
// against up to fifty rows. nullptr: not a base name, the type's table decides.
const BaseProp* findBaseProp(const std::string& name)
{
    static const std::unordered_map<std::string_view, const BaseProp*> index = [] {
        std::unordered_map<std::string_view, const BaseProp*> m;
        for (const BaseProp& row : baseProps()) m.emplace(row.desc.name, &row);
        return m;
    }();
    const auto it = index.find(std::string_view(name));
    return it == index.end() ? nullptr : it->second;
}

} // namespace

bool uiPropChangesAssets(const std::string& name)
{
    if (name == "Material" || name == "Texture" || name == "Font" || name == "Radial") return true;
    for (const char* suffix : { " Glow", " Sheen" })
    {
        const std::string_view s(suffix);
        if (name.size() > s.size() && std::string_view(name).substr(name.size() - s.size()) == s)
            return findBaseProp(name) != nullptr;
    }
    return false;
}

const std::vector<UIPropDesc>& uiBaseProperties()
{
    static const std::vector<UIPropDesc> t = [] {
        std::vector<UIPropDesc> out;
        for (const BaseProp& row : baseProps()) out.push_back(row.desc);
        return out;
    }();
    return t;
}

// The type's own properties first, then the shared rows this element offers,
// in table order, and the asset slots last.
std::vector<UIPropDesc> UIElement::allProperties() const
{
    std::vector<UIPropDesc> out = properties();
    const bool surface = hasSurfaceStyle();
    for (const BaseProp& row : baseProps())
        if (row.offer == BaseOffer::Always || (row.offer == BaseOffer::Surface && surface))
            out.push_back(row.desc);
    bool hasFontSize = false, hasAlignH = false;
    for (const UIPropSlot& s : propTable())
    {
        hasFontSize |= s.desc.name == "FontSize";
        hasAlignH   |= s.desc.name == "Align H";
    }
    for (const BaseProp& row : baseProps())
    {
        // A type with its own Align H (Text, Combo Box) aligns by that one.
        if (hasAlignH && row.desc.name == "Text Align") continue;
        if ((row.offer == BaseOffer::MaterialSlot && hasMaterialSlot()) ||
            (row.offer == BaseOffer::TextureSlot  && hasTextureSlot())  ||
            (row.offer == BaseOffer::FontSlot     && hasFontSize)       ||
            (row.offer == BaseOffer::Interactive  && interactive()))
            out.push_back(row.desc);
    }
    return out;
}

UIPropValue UIElement::getPropAny(const std::string& name) const
{
    if (const BaseProp* row = findBaseProp(name)) return row->get(*this);
    return getProp(name);
}

void UIElement::setPropAny(const std::string& name, const UIPropValue& v)
{
    if (const BaseProp* row = findBaseProp(name)) { row->set(*this, v); return; }
    setProp(name, v);
}

// ── Render helpers ───────────────────────────────────────────────────────────

namespace
{
    void quad(std::vector<UIRenderObject>& out, float x, float y, float w, float h,
              const glm::vec4& color, const HE::UUID& mat = {}, float cornerRadius = 0.0f,
              const HE::UUID& tex = {}, const glm::vec2& uv0 = { 0.0f, 0.0f },
              const glm::vec2& uv1 = { 1.0f, 1.0f })
    {
        UIRenderObject ro;
        ro.position = { x, y };
        ro.size     = { w, h };
        ro.color    = color;
        ro.materialAssetId = mat;
        ro.textureAssetId  = tex;
        ro.type     = 0;
        // The helper's callers (a slider handle, a checkbox box) want ONE
        // rounding on all four corners; the four-corner story belongs to the
        // authored surface, which the manager stamps on afterwards.
        ro.cornerRadius = glm::vec4(cornerRadius);
        ro.uvMin    = uv0;
        ro.uvMax    = uv1;
        // Callers give uv in the PICTURE's terms: (0,0) is its top-left, so
        // "Slice Top" means the top of the picture. A texture asset stores its
        // rows bottom-up though (TextureImporter flips on load and the mesh
        // importers turn their V to match — load-bearing, not to be touched
        // there), so texel row 0, v = 0, is the picture's BOTTOM row on every
        // backend. Turned around here, the one place every textured UI quad
        // passes through, it reaches Metal, GL and the software rasteriser
        // alike (Thema 92: imported pictures were drawn upside down). A
        // material quad reads its own fixed 0..1 and never these UVs.
        if (tex != HE::UUID{})
        {
            ro.uvMin.y = 1.0f - uv0.y;
            ro.uvMax.y = 1.0f - uv1.y;
        }
        out.push_back(std::move(ro));
    }
    // Corner radius that matches the editor preview: a small rounding clamped to
    // never exceed half the smaller side.
    float roundedR(float w, float h, float r) { return std::min(r, 0.5f * std::min(w, h)); }

    // ── A solid triangle, out of the only shape this system has ──────────────
    // Rows of decreasing width, each one an ordinary quad. Built this way rather
    // than as two turned bars (the modern chevron) for a reason that is not
    // taste: WidgetManager::extract folds the whole rotation chain onto EVERY
    // quad an element emits, overwriting whatever the element set — so inside a
    // rotated panel a chevron's two bars would both take the panel's angle and
    // come out parallel. A triangle made of upright rows has no angle to lose.
    //
    // The rows overlap by a hair so no seam shows between them, and there are
    // as many as there are pixels of height, so the staircase is one pixel per
    // step at any size.
    void triangle(std::vector<UIRenderObject>& out, const HE::UIComboBox::Arrow& a,
                  const glm::vec4& color, bool pointUp)
    {
        if (a.halfW <= 0.0f || a.height <= 0.0f) return;
        const int rows = std::clamp(static_cast<int>(std::ceil(a.height)), 3, 32);
        const float step = a.height / static_cast<float>(rows);
        const float top  = a.cy - a.height * 0.5f;
        for (int i = 0; i < rows; ++i)
        {
            // How far along the triangle this row is, measured from its BASE:
            // full width at the base, a sliver at the point.
            const float t = pointUp ? (static_cast<float>(i) + 1.0f) / rows
                                    : 1.0f - static_cast<float>(i) / rows;
            const float w = 2.0f * a.halfW * t;
            if (w <= 0.0f) continue;
            // Each row is a CAPSULE, not a rectangle. The rounding costs nothing
            // (it is the same SDF every quad already goes through) and it is
            // antialiased, so the two diagonal edges come out soft instead of as
            // a hard staircase — which is the whole difference between "a
            // triangle" and "a triangle somebody drew out of blocks".
            const float rh = step + 0.5f;
            quad(out, a.cx - w * 0.5f, top + step * static_cast<float>(i),
                 w, rh, color, HE::UUID{}, roundedR(w, rh, rh * 0.5f));
        }
    }
}

// Text emit that honors the element's Font asset (fontAtlasKey) when set, else
// the shared default font.
static void emitTextL(const UIElement& e, const std::string& text, const glm::vec2& pos,
                      const glm::vec2& size, float sizePx, const glm::vec4& color,
                      const HE::UITextLayout& opts, std::vector<UIRenderObject>& out)
{
    if (e.fontAtlasKey != 0)
        if (const HE::BakedUIFont* f = HE::UIFontCache::find(e.fontAtlasKey))
        {
            HE::emitUITextGlyphs(*f, e.fontAtlasKey, text, pos, size, sizePx, color, 0, opts, out);
            return;
        }
    HE::emitUITextGlyphs(HE::sharedUIFont(), 0, text, pos, size, sizePx, color, 0, opts, out);
}

// `centerH` is what the type does when the author chose nothing; the element's
// Text Align (UIElement::textAlign), once set, decides instead.
static void emitText(const UIElement& e, const std::string& text, const glm::vec2& pos,
                     const glm::vec2& size, float sizePx, const glm::vec4& color,
                     bool centerH, std::vector<UIRenderObject>& out)
{
    HE::UITextLayout opts;
    opts.alignH = e.textAlign >= 0 ? std::min(e.textAlign, 2) : (centerH ? 1 : 0);
    emitTextL(e, text, pos, size, sizePx, color, opts, out);
}

// ── Panel / Image ────────────────────────────────────────────────────────────

void UIPanel::render(const UIWidgetRect& px, const UIElementRenderState&,
                     const HE::UUID& mat, float, std::vector<UIRenderObject>& out) const
{
    quad(out, px.x, px.y, px.w, px.h, color, mat, 0.0f, textureAssetId);
}

void UIImage::render(const UIWidgetRect& px, const UIElementRenderState& rs,
                     const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    const std::size_t first = out.size();
    renderUnflipped(px, rs, mat, pxScaleY, out);
    if (pixelated)
        for (std::size_t i = first; i < out.size(); ++i) out[i].pixelated = true;
    if (!flipH && !flipV) return;
    // Flip is a mirror of what was just emitted, piece by piece, inside the
    // element's own box: each quad moves to its mirrored place and reads its
    // source rect the other way round. Done here, after the fact, so the plain
    // and the sliced picture get the same mirror — and so whatever convention
    // the unflipped UVs follow, flipping is always relative to it. Rotation is
    // folded on by WidgetManager afterwards, around the same box.
    for (std::size_t i = first; i < out.size(); ++i)
    {
        UIRenderObject& ro = out[i];
        if (flipH)
        {
            ro.position.x = px.x + (px.x + px.w) - (ro.position.x + ro.size.x);
            std::swap(ro.uvMin.x, ro.uvMax.x);
        }
        if (flipV)
        {
            ro.position.y = px.y + (px.y + px.h) - (ro.position.y + ro.size.y);
            std::swap(ro.uvMin.y, ro.uvMax.y);
        }
    }
}

void UIImage::renderUnflipped(const UIWidgetRect& px, const UIElementRenderState& rs,
                              const HE::UUID& mat, float, std::vector<UIRenderObject>& out) const
{
    // A sprite sheet: one cell of the grid, chosen by the manager's clock, in
    // the picture's own terms (top-left cell first). A caller without a clock
    // (the designer, a thumbnail) sees the first frame.
    if (playsSheet() && textureAssetId != HE::UUID{})
    {
        const int cols = std::max(1, sheetColumns), rows = std::max(1, sheetRows);
        const int cells = cols * rows;
        const int frames = sheetFrames > 0 ? std::min(sheetFrames, cells) : cells;
        const int f = sheetFps > 0.0f
            ? static_cast<int>(std::floor(rs.time * sheetFps)) % frames : 0;
        const int c = f % cols, r = f / cols;
        const glm::vec2 uv0(static_cast<float>(c) / cols, static_cast<float>(r) / rows);
        const glm::vec2 uv1(static_cast<float>(c + 1) / cols, static_cast<float>(r + 1) / rows);
        quad(out, px.x, px.y, px.w, px.h, tint, mat, 0.0f, textureAssetId, uv0, uv1);
        return;
    }

    // Plain stretch when nothing is sliced, when there is no texture to slice,
    // or when the source size is not known yet (the runtime fills it in when it
    // resolves the path — until then a stretched picture beats nothing).
    const bool sliced = textureAssetId != HE::UUID{} && textureW > 0 && textureH > 0 &&
        (sliceLeft > 0.0f || sliceTop > 0.0f || sliceRight > 0.0f || sliceBottom > 0.0f);
    if (!sliced)
    {
        quad(out, px.x, px.y, px.w, px.h, tint, mat, 0.0f, textureAssetId);
        return;
    }

    const float tw = static_cast<float>(textureW), th = static_cast<float>(textureH);
    // Margins can be authored larger than the element is: shrink them together
    // so the two opposite ones never overlap, which would flip a corner.
    auto fitPair = [](float a, float b, float extent, float& outA, float& outB)
    {
        outA = std::max(0.0f, a); outB = std::max(0.0f, b);
        const float sum = outA + outB;
        if (sum > extent && sum > 0.0f)
        {
            const float k = extent / sum;
            outA *= k; outB *= k;
        }
    };
    float l, r, t, b;
    fitPair(sliceLeft, sliceRight,  px.w, l, r);
    fitPair(sliceTop,  sliceBottom, px.h, t, b);

    // Column and row edges, in destination pixels and in source UVs. The
    // corners keep their pixel size; what is between them takes the rest.
    const float xs[4]  = { px.x, px.x + l, px.x + px.w - r, px.x + px.w };
    const float ys[4]  = { px.y, px.y + t, px.y + px.h - b, px.y + px.h };
    const float us[4]  = { 0.0f, sliceLeft / tw, 1.0f - sliceRight / tw, 1.0f };
    const float vs[4]  = { 0.0f, sliceTop / th,  1.0f - sliceBottom / th, 1.0f };

    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
        {
            if (row == 1 && col == 1 && !sliceFillCentre) continue;
            const float w = xs[col + 1] - xs[col];
            const float h = ys[row + 1] - ys[row];
            if (w <= 0.0f || h <= 0.0f) continue;   // a margin ate this piece
            quad(out, xs[col], ys[row], w, h, tint, mat, 0.0f, textureAssetId,
                 { us[col], vs[row] }, { us[col + 1], vs[row + 1] });
        }
}

// ── Text ─────────────────────────────────────────────────────────────────────

// Parsed again only when the text changed since the last call.
const HE::UIRichText& UIText::parsed() const
{
    const std::uint32_t language = HE::loc::revision();
    if (!m_parsedOnce || m_parsedFrom != text || m_parsedLanguage != language)
    {
        m_parsed = HE::uiParseRichText(text);
        m_parsedFrom = text;
        m_parsedOnce = true;
        m_parsedLanguage = language;
    }
    return m_parsed;
}

namespace
{
    // The one place that says how a Text's rect and font turn into a rich
    // layout. Three callers — measure, draw, hit test — and they must agree
    // down to the pixel or a link is clickable somewhere it is not drawn.
    HE::UIRichLayout richLayoutOf(const UIText& t, const HE::UIWidgetRect& px,
                                  float pxScaleY, float fontScale)
    {
        HE::UITextLayout opts;
        opts.alignH = t.alignH;
        opts.alignV = t.alignV;
        opts.wrap   = t.wordWrap;
        const HE::BakedUIFont* f = HE::UIFontCache::find(t.fontAtlasKey);
        const HE::BakedUIFont& font = f ? *f : HE::sharedUIFont();
        return HE::uiLayoutRichText(font, t.parsed(), { px.x, px.y }, { px.w, px.h },
                                    t.fontSize * pxScaleY * fontScale, opts, t.fontAtlasKey);
    }
}

std::string UIText::linkAt(const UIWidgetRect& px, float pxScaleY, float x, float y,
                           float fontScale) const
{
    if (!richText || !parsed().hasLinks) return {};
    return HE::uiRichLinkAt(parsed(), richLayoutOf(*this, px, pxScaleY, fontScale), x, y);
}

// Resize the element to its own content. Height always tracks the line count ×
// font size; the width tracks the widest line unless WordWrap owns it (then the
// authored width IS the wrap column). A small padding keeps descenders and the
// last glyph's side bearing off the edge.
void UIText::applyAutoSize(float resolvedWidth, float fontScale)
{
    if (!autoSize) return;
    HE::UITextLayout opts;
    opts.alignH = alignH;
    opts.alignV = alignV;
    opts.wrap    = wordWrap;
    // The wrap column is the width the element ACTUALLY has: on a stretched
    // axis sizeX is the difference to the anchored span (often negative), so it
    // would wrap the text at one unit.
    const float wrapW = wordWrap ? std::max(1.0f, resolvedWidth) : 0.0f;
    // The size the reader actually sees, in canvas units — sizeX/sizeY are
    // authored units, and the measurement has to be in the same space as what
    // it is going to be written into. A box that fits at 100 % clips at 150 %,
    // which is the whole reason this argument exists.
    const float fs = fontSize * fontScale;
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    // The same inputs as last frame measure the same size (see MeasuredFor).
    // Only the MEASUREMENT is skipped: the writes below still happen every
    // time, because a script or an anchor change may have touched sizeX/sizeY
    // in between, and auto-size owning those fields is the whole contract.
    const MeasuredFor& was = m_measuredFor;
    const bool same = was.valid && was.fs == fs && was.wrapW == wrapW &&
                      was.alignH == alignH && was.alignV == alignV &&
                      was.wordWrap == wordWrap && was.richText == richText &&
                      was.fontKey == fontAtlasKey && was.language == HE::loc::revision() && was.font == f &&
                      was.text == text;
    // Rich text measures through the rich layout, or a label would be sized for
    // the markup it is written in rather than the words it shows — the tags
    // would count as characters and a <size=2> word would not count enough.
    glm::vec2 m;
    if (same)
        m = m_measured;
    else if (richText)
    {
        const HE::BakedUIFont& font = f ? *f : HE::sharedUIFont();
        m = HE::uiLayoutRichText(font, parsed(), { 0.0f, 0.0f },
                                 { wrapW > 0.0f ? wrapW : 1.0e6f, 0.0f },
                                 fs, opts, fontAtlasKey).size;
    }
    else
        m = f ? HE::measureUIText(*f, text, fs, wrapW, opts)
              : HE::measureUIText(text, fs, wrapW, opts);
    if (!same)
    {
        m_measuredFor = MeasuredFor{ true, text, fs, wrapW, alignH, alignV,
                                     wordWrap, richText, fontAtlasKey, HE::loc::revision(), f };
        m_measured = m;
    }
    // An axis the anchor stretches belongs to the parent — content does not get
    // to resize it, or a label anchored across a side would come out one text
    // width WIDER than the side it is anchored to.
    const bool stretchX = anchorMaxX > anchorMinX + 1e-4f;
    const bool stretchY = anchorMaxY > anchorMinY + 1e-4f;
    if (!wordWrap && !stretchX) sizeX = m.x + fs * 0.25f;
    if (!stretchY)              sizeY = m.y + fs * 0.35f;
}

void UIText::render(const UIWidgetRect& px, const UIElementRenderState& st,
                    const HE::UUID&, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    HE::UITextLayout opts;
    const float unit = st.fontPx(1.0f, pxScaleY);
    opts.shadow       = textShadow;
    opts.shadowOffset = textShadowOffset * unit;
    opts.shadowColor  = textShadowColor;
    opts.outlineWidth = outlineWidth * unit;
    opts.outlineColor = outlineColor;
    if (richText)
    {
        const size_t first = out.size();
        const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
        const HE::BakedUIFont& font = f ? *f : HE::sharedUIFont();
        // `color` is what a run without one of its own draws in, so a rich label
        // with no colour tags is exactly the label it was before the flag.
        HE::uiEmitRichText(font, fontAtlasKey, parsed(),
                           richLayoutOf(*this, px, pxScaleY, st.fontScale), color, layer, out);
        HE::uiAddTextEffects(out, first, opts);
        return;
    }
    // ── A label somebody can select in ───────────────────────────────────────
    // Its own path, and that is the whole point of it. The path below hands the
    // WHOLE string to the text layer, which splits it with layoutUITextLines;
    // the hit test has to address bytes and therefore asks uiTextWrapRanges.
    // Those are two greedy word-wraps, and where they disagree the highlight
    // sits a word away from the glyphs it is supposed to be under. So a
    // selectable label draws row by row out of the SAME list its caret is
    // computed from. A label without the flag keeps the old path untouched, so
    // every label authored so far emits byte for byte what it always did.
    if (selectionEnabled())
    {
        const float sizePx = st.fontPx(fontSize, pxScaleY);
        const std::vector<UITextSelectRow> rows = selectRows(px, pxScaleY, st.fontScale);
        if (!rows.empty())
        {
            const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
            HE::UITextLayout mopts;
            auto widthOf = [&](size_t from, size_t to, size_t rowEnd)
            {
                if (HE::uiHasRtl(text)) return HE::uiCaretX(f ? *f : HE::sharedUIFont(), text.substr(from, rowEnd - from), to - from, sizePx);
                if (to <= from) return 0.0f;
                const std::string run = text.substr(from, to - from);
                return (f ? HE::measureUIText(*f, run, sizePx, 0.0f, mopts)
                          : HE::measureUIText(run, sizePx, 0.0f, mopts)).x;
            };

            // The selection first, behind the glyphs, so the words stay readable
            // on top of it. Same three shapes as the multiline field: the first
            // row from the anchor to its end, whole rows between, the last from
            // its start to the caret.
            //
            // Only while FOCUSED, which is the label's version of the rule the
            // field's caret follows. Without it, a paragraph somebody selected
            // in and then clicked away from stays highlighted for the rest of
            // the run — and two of them can be highlighted at once, which says
            // the reader has two selections when they have one. The offsets are
            // kept either way, so coming back finds what was left.
            if (st.focused && hasSelection())
            {
                const size_t a = std::min(selMin(), text.size());
                const size_t b = std::min(selMax(), text.size());
                for (const UITextSelectRow& r : rows)
                {
                    if (r.end < a || r.begin > b) continue;
                    const size_t ra = std::min(std::max(a, r.begin), r.end);
                    const size_t rb = std::min(std::max(b, r.begin), r.end);
                    float xa = widthOf(r.begin, ra, r.end), xb = widthOf(r.begin, rb, r.end);
                    if (xb < xa) std::swap(xa, xb);   // right to left
                    // A row whose break is inside the selection gets a small stub
                    // past its last character; without it a selected blank line is
                    // invisible and one run reads as several unrelated ones.
                    const float stub = (r.end < b) ? sizePx * 0.35f : 0.0f;
                    quad(out, r.x + xa, r.top, std::max(1.0f, xb - xa + stub), sizePx,
                         selectionColor);
                }
            }

            // The glyphs, a row at a time. Each row goes into its OWN one-row
            // rect at the position selectRows worked out, so the text layer has
            // nothing left to align or re-split.
            HE::UITextLayout ropts;   // alignH left, alignV middle: the row IS the box
            const size_t first = out.size();
            for (const UITextSelectRow& r : rows)
            {
                if (r.end <= r.begin) continue;
                emitTextL(*this, text.substr(r.begin, r.end - r.begin), { r.x, r.top },
                          { r.width, sizePx }, sizePx, color, ropts, out);
            }
            HE::uiAddTextEffects(out, first, opts);
            return;
        }
        // No usable font or no size: fall through and draw the way a label
        // always did rather than draw nothing.
    }

    opts.alignH = alignH;
    opts.alignV = alignV;
    opts.wrap   = wordWrap;
    emitTextL(*this, text, { px.x, px.y }, { px.w, px.h }, st.fontPx(fontSize, pxScaleY),
              color, opts, out);
}

// ── Selecting and copying a label ────────────────────────────────────────────

std::string UIText::selectedText() const
{
    if (!hasSelection()) return {};
    const size_t a = std::min(selMin(), text.size());
    const size_t b = std::min(selMax(), text.size());
    return text.substr(a, b - a);
}

void UIText::clampCaret()
{
    if (caret > text.size())     caret = text.size();
    if (selAnchor > text.size()) selAnchor = text.size();
    // Off a character boundary is what a rewritten text leaves behind, and half
    // a letter in the clipboard is worse than a caret that moved.
    while (caret > 0 && caret < text.size() &&
           (static_cast<unsigned char>(text[caret]) & 0xC0) == 0x80) --caret;
    while (selAnchor > 0 && selAnchor < text.size() &&
           (static_cast<unsigned char>(text[selAnchor]) & 0xC0) == 0x80) --selAnchor;
}

std::vector<HE::UITextVisualLine> UIText::rowRanges() const
{
    const HE::BakedUIFont* fp = HE::UIFontCache::find(fontAtlasKey);
    const HE::BakedUIFont& font = fp ? *fp : HE::sharedUIFont();
    std::vector<HE::UITextVisualLine> lines =
        (wordWrap && font.ok && rowWidthPx > 0.0f && rowSizePx > 0.0f)
            ? HE::uiTextWrapRanges(font, text, rowSizePx, rowWidthPx)
            : HE::uiTextVisualLines(text);
    // A trailing break does not start a row. The same rule layoutUITextLines
    // follows, and for the same reason: an empty last row is half the block's
    // height, so a centred label whose author pressed Enter to mean "done"
    // would sit half a line too high the moment it became selectable. Exactly
    // one is dropped, so a deliberate blank line still leaves one.
    if (lines.size() > 1 && lines.back().end <= lines.back().begin) lines.pop_back();
    return lines;
}

float UIText::caretXInRow(const HE::UITextVisualLine& row, size_t byte) const
{
    if (rowSizePx <= 0.0f) return 0.0f;
    const size_t to = std::min(std::max(byte, row.begin), row.end);
    const HE::BakedUIFont* fp = HE::UIFontCache::find(fontAtlasKey);
    if (HE::uiHasRtl(text))
        return HE::uiCaretX(fp ? *fp : HE::sharedUIFont(), text.substr(row.begin, row.end - row.begin), to - row.begin, rowSizePx);
    if (to <= row.begin) return 0.0f;
    HE::UITextLayout opts;
    const std::string run = text.substr(row.begin, to - row.begin);
    return (fp ? HE::measureUIText(*fp, run, rowSizePx, 0.0f, opts)
               : HE::measureUIText(run, rowSizePx, 0.0f, opts)).x;
}

size_t UIText::byteAtRowX(const HE::UITextVisualLine& row, float x) const
{
    if (HE::uiHasRtl(text) && rowSizePx > 0.0f)
    {
        const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
        return row.begin + HE::uiByteAtX(f ? *f : HE::sharedUIFont(), text.substr(row.begin, row.end - row.begin), x, rowSizePx);
    }
    if (rowSizePx <= 0.0f || x <= 0.0f) return row.begin;
    // The same midpoint rule the pointer follows, so an arrow key and a click
    // land on the same character when they are aimed at the same column.
    size_t best = row.begin;
    float left = 0.0f;   // caretXInRow at row.begin
    for (size_t i = row.begin; i < row.end; )
    {
        const size_t nx = HE::uiUtf8Next(text, i);
        const float right = caretXInRow(row, nx);
        if (x < (left + right) * 0.5f) return i;
        best = nx;
        i = nx;
        left = right;   // this boundary is the next step's left one
    }
    return best;
}

std::vector<UITextSelectRow> UIText::selectRows(const UIWidgetRect& px, float pxScaleY,
                                                float fontScale) const
{
    std::vector<UITextSelectRow> rows;
    if (!selectionEnabled()) return rows;
    const float sizePx = fontSize * pxScaleY * fontScale;
    if (sizePx <= 0.0f) return rows;
    const HE::BakedUIFont* fp = HE::UIFontCache::find(fontAtlasKey);
    const HE::BakedUIFont& font = fp ? *fp : HE::sharedUIFont();
    if (!font.ok) return rows;

    // Remembered BEFORE the rows are asked for, because the rows come out of
    // them: this is the one place that knows how wide the words may run, and an
    // arrow key arrives later with no viewport to work it out from.
    rowWidthPx = px.w;
    rowSizePx  = sizePx;
    std::vector<HE::UITextVisualLine> lines = rowRanges();
    if (lines.empty()) return rows;

    HE::UITextLayout opts;   // for the line spacing, which nothing here changes
    const float step = sizePx * opts.lineSpacing;
    const float n    = static_cast<float>(lines.size());
    const float blockHeight = (n - 1.0f) * step + sizePx;
    // The same three lines emitUITextGlyphs uses to place a block, because the
    // rows have to land where that function would have put them.
    float blockCentre = px.y + px.h * 0.5f;                       // 1 = middle
    if (alignV == 0)      blockCentre = px.y + blockHeight * 0.5f;
    else if (alignV == 2) blockCentre = px.y + px.h - blockHeight * 0.5f;
    const float firstCentre = blockCentre - (n - 1.0f) * step * 0.5f;

    HE::UITextLayout mopts;
    rows.reserve(lines.size());
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const HE::UITextVisualLine& ln = lines[i];
        const std::string run = text.substr(ln.begin, ln.end - ln.begin);
        const float w = run.empty() ? 0.0f
                                    : HE::measureUIText(font, run, sizePx, 0.0f, mopts).x;
        // Per ROW, not per block — centring a paragraph centres each of its
        // lines, which is what centring text means (emitUITextGlyphs again).
        const float slack = std::max(0.0f, px.w - w);
        const float x = px.x + (alignH == 1 ? slack * 0.5f
                              : alignH == 2 || HE::uiReadsRtl(text) ? slack
                                            : 0.0f);
        rows.push_back({ ln.begin, ln.end, ln.next, x,
                         firstCentre + static_cast<float>(i) * step - sizePx * 0.5f, w });
    }
    return rows;
}

size_t UIText::caretAtPoint(const UIWidgetRect& px, float pxScaleY, float x, float y,
                            float fontScale) const
{
    const std::vector<UITextSelectRow> rows = selectRows(px, pxScaleY, fontScale);
    if (rows.empty()) return 0;
    const float sizePx = fontSize * pxScaleY * fontScale;
    HE::UITextLayout opts;
    const float step = sizePx * opts.lineSpacing;

    // Which row the point is on. Above the first lands on it, below the last on
    // that one: dragging off the edge of a paragraph extends the selection to
    // the end rather than dropping it.
    long idx = 0;
    if (step > 0.0f)
        idx = static_cast<long>(std::floor((y - rows.front().top) / step));
    if (idx < 0) idx = 0;
    if (idx >= static_cast<long>(rows.size())) idx = static_cast<long>(rows.size()) - 1;
    const UITextSelectRow& r = rows[static_cast<size_t>(idx)];

    const HE::BakedUIFont* fp = HE::UIFontCache::find(fontAtlasKey);
    HE::UITextLayout mopts;
    auto widthTo = [&](size_t to)
    {
        if (to <= r.begin) return 0.0f;
        const std::string run = text.substr(r.begin, to - r.begin);
        return (fp ? HE::measureUIText(*fp, run, sizePx, 0.0f, mopts)
                   : HE::measureUIText(run, sizePx, 0.0f, mopts)).x;
    };
    const float local = x - r.x;
    if (HE::uiHasRtl(text))
        return r.begin + HE::uiByteAtX(fp ? *fp : HE::sharedUIFont(), text.substr(r.begin, r.end - r.begin), local, sizePx);
    if (local <= 0.0f) return r.begin;
    // Walk the boundaries and take the one whose midpoint the point passed —
    // aiming at the left half of a character puts the caret in front of it.
    size_t best = r.begin;
    float left = 0.0f;   // widthTo(r.begin)
    for (size_t i = r.begin; i < r.end; )
    {
        const size_t nx = HE::uiUtf8Next(text, i);
        const float right = widthTo(nx);
        if (local < (left + right) * 0.5f) return i;
        best = nx;
        i = nx;
        left = right;   // this boundary is the next step's left one
    }
    return best;
}

// ── Button ───────────────────────────────────────────────────────────────────

void UIButton::render(const UIWidgetRect& px, const UIElementRenderState& st,
                      const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // Rest → hover → press, as two mixes rather than two assignments. At 0 and
    // at 1 they give back exactly what the two `if`s gave before (a press wins
    // over a hover either way), and in between they are the transition.
    glm::vec4 c = glm::mix(color, hoveredColor, st.hoverAmount());
    c = glm::mix(c, pressedColor, st.pressAmount());
    // The surface, and only the surface. No radius here either: it is an
    // authored property now, stamped onto this quad by the manager. Whatever is
    // ON the button is made of children, drawn by the same loop that draws every
    // other element.
    quad(out, px.x, px.y, px.w, px.h, c, mat, 0.0f, textureAssetId);
}

// ── CheckBox ─────────────────────────────────────────────────────────────────

namespace
{
    // The size of a row made of a control and its label, shared by the checkbox
    // and the radio button (the radio's row IS the checkbox's with a circle in
    // it). Both axes are always computed; the caller writes the ones auto-size
    // owns.
    glm::vec2 labelledRowSize(const UICheckBox::BoxMetrics& m, const std::string& label,
                              uint32_t fontAtlasKey, float fs)
    {
        HE::UITextLayout opts;
        const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
        const glm::vec2 lm = label.empty()
            ? glm::vec2(0.0f)
            : (f ? HE::measureUIText(*f, label, fs, 0.0f, opts)
                 : HE::measureUIText(label, fs, 0.0f, opts));
        // The same slack a label gets, and for the same reason: a run measured to
        // the last pixel of its last glyph has no room for the one that overhangs.
        const float width = m.ctrl + (label.empty() ? 0.0f : m.gap + lm.x + fs * 0.25f);
        // The row is as tall as the taller of the two things in it. The box is
        // 1.15 of the font and the line is a touch over one, so in practice the box
        // wins — but a font whose line box is taller than that must not be clipped
        // by a row sized for a square nobody looks at.
        return { width, std::max(m.box, lm.y + fs * 0.35f) };
    }
}

void UICheckBox::applyAutoSize(float resolvedWidth, float fontScale)
{
    (void)resolvedWidth;   // nothing here wraps, so the laid-out width says nothing
    const int axes = autoSizedAxes();
    if (axes == 0) return;
    // The size the reader actually SEES, in canvas units: a row that fits the
    // label at 100 % cuts it in half at 150 %, which is why the scale reaches
    // this far down at all (see UIText::applyAutoSize).
    const float fs = fontSize * fontScale;
    // No height cap while measuring: the height is what is being computed here,
    // and capping the box against the size the element happens to carry would
    // measure the row against yesterday's answer.
    const glm::vec2 size = labelledRowSize(metricsFor(fs, 0.0f, switchStyle), label,
                                           fontAtlasKey, fs);
    if (axes & kAxisX) sizeX = size.x;
    if (axes & kAxisY) sizeY = size.y;
}

void UICheckBox::render(const UIWidgetRect& px, const UIElementRenderState& st,
                        const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // The tick box is sized by the LABEL, not by the element: it used to be a
    // square as tall as the element, so a checkbox stretched over a whole side
    // (to place its label, say) grew a box the size of half the screen. Capped
    // at the element's height so a deliberately tiny one still fits, and
    // centred in it so the box sits with the text rather than above it.
    //
    // The three numbers come from metricsFor, which applyAutoSize asks too — a
    // row measured against a control of a different width is a label that ends
    // somewhere other than where the row does.
    const BoxMetrics m = metricsFor(st.fontPx(fontSize, pxScaleY), px.h, switchStyle);
    const float box = m.box;
    const float by  = px.y + (px.h - box) * 0.5f;
    const glm::vec4 bcHover = glm::vec4(glm::vec3(boxColor) * 1.3f, boxColor.a);
    glm::vec4 bc = glm::mix(boxColor, bcHover, st.hoverAmount());
    // How wide the control is, which is the only thing the label needs to know
    // about which of the two pictures was drawn.
    const float ctrl = m.ctrl;
    if (switchStyle)
    {
        // The track carries the state, not a mark inside it: a switch that is
        // on is a coloured track with the knob at the far end, and that reads
        // from across the room where a tick does not. Fully rounded, always —
        // this radius is a SHAPE, and a square switch is a checkbox that has
        // been stretched.
        const glm::vec4 track = checked ? checkColor : bc;
        quad(out, px.x, by, ctrl, box, track, mat, box * 0.5f);
        const float inset = box * 0.14f;
        const float knob  = box - 2.0f * inset;
        const float kx = px.x + inset + (checked ? ctrl - box : 0.0f);
        // The knob is the one part that is the same colour in both states: it
        // is the handle, and a handle that changes colour reads as a second
        // piece of information there is nothing to say with.
        quad(out, kx, by + inset, knob, knob, glm::vec4(1.0f, 1.0f, 1.0f, 0.95f),
             partMaterial("Mark"), knob * 0.5f);
    }
    else
    {
        quad(out, px.x, by, box, box, bc, mat, roundedR(box, box, 4.0f));
        if (checked)
        {
            const float inset = box * 0.22f;
            const float cb = box - 2 * inset;
            quad(out, px.x + inset, by + inset, cb, cb, checkColor, partMaterial("Mark"), roundedR(cb, cb, 2.0f));
        }
    }
    const float gap = m.gap;
    const float lx = px.x + ctrl + gap;
    emitText(*this, label, { lx, px.y }, { px.w - ctrl - gap, px.h },
             st.fontPx(fontSize, pxScaleY), textColor, /*centerH=*/false, out);
}

// ── Slider ───────────────────────────────────────────────────────────────────

void UISlider::render(const UIWidgetRect& px, const UIElementRenderState& st,
                      const HE::UUID& mat, float, std::vector<UIRenderObject>& out) const
{
    const float t = normalized();
    // A range fills from its lower handle instead of from the start.
    const float span = maxValue - minValue;
    const float t0 = range && span > 0.0f ? (low() - minValue) / span : 0.0f;
    // The handle a press or a hover speaks of is the one that would move.
    const auto handleTint = [&](bool isLow)
    {
        if (range && isLow != lowActive) return handleColor;
        if (st.pressed) return glm::vec4(glm::vec3(handleColor) * 0.85f, handleColor.a);
        if (st.hovered) return glm::vec4(glm::min(glm::vec3(handleColor) * 1.1f, glm::vec3(1.0f)), handleColor.a);
        return handleColor;
    };
    if (vertical)
    {
        // The same three parts turned a quarter: the fill grows from the bottom.
        const float trackW = std::max(4.0f, px.w * 0.35f);
        const float trackX = px.x + (px.w - trackW) * 0.5f;
        const float fillH  = px.h * (t - t0);
        const float top    = px.y + px.h - px.h * t;
        quad(out, trackX, px.y, trackW, px.h, trackColor, partMaterial("Track"), trackW * 0.5f);
        quad(out, trackX, top, trackW, fillH, fillColor, mat,
             roundedR(trackW, fillH, trackW * 0.5f));
        const float hh = px.w * 0.9f;
        if (range)
            quad(out, px.x + (px.w - hh) * 0.5f, px.y + px.h - px.h * t0 - hh * 0.5f, hh, hh,
                 handleTint(true), partMaterial("Handle"), hh * 0.5f);
        quad(out, px.x + (px.w - hh) * 0.5f, top - hh * 0.5f, hh, hh, handleTint(false), partMaterial("Handle"), hh * 0.5f);
        return;
    }
    const float trackH = std::max(4.0f, px.h * 0.35f);
    const float trackY = px.y + (px.h - trackH) * 0.5f;
    const float fillW  = px.w * (t - t0);
    quad(out, px.x, trackY, px.w,     trackH, trackColor, partMaterial("Track"), trackH * 0.5f); // pill track
    quad(out, px.x + px.w * t0, trackY, fillW, trackH, fillColor,  mat, roundedR(fillW, trackH, trackH * 0.5f));
    // Handle: a circle centered on the fill position (radius = half its size).
    const float hw = px.h * 0.9f;
    if (range)
        quad(out, px.x + px.w * t0 - hw * 0.5f, px.y + (px.h - hw) * 0.5f, hw, hw, handleTint(true), partMaterial("Handle"), hw * 0.5f);
    quad(out, px.x + px.w * t - hw * 0.5f, px.y + (px.h - hw) * 0.5f, hw, hw, handleTint(false), partMaterial("Handle"), hw * 0.5f);
}

// ── ProgressBar ──────────────────────────────────────────────────────────────

void UIProgressBar::render(const UIWidgetRect& px, const UIElementRenderState& st,
                           const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // The track's radius is stamped (authored property); the FILL keeps its own,
    // because it is a part drawn on the surface rather than the surface itself.
    quad(out, px.x, px.y, px.w, px.h, backColor, partMaterial("Track"), 0.0f);
    if (radial && radialMaterialId != HE::UUID{})
    {
        // Unknown length: a quarter going round, one turn per pass of the bar.
        const float t     = indeterminate ? 0.25f : std::clamp(value, 0.0f, 1.0f);
        const float turns = startAngle / 360.0f + (indeterminate ? st.time / 1.4f : 0.0f);
        if (t <= 0.0f) return;
        // The whole bar is a plain quad: at a full turn the start and the end
        // line are one, and the mask would leave a seam along it.
        const bool full = t >= 1.0f;
        quad(out, px.x, px.y, px.w, px.h, fillColor, full ? HE::UUID{} : radialMaterialId, 0.0f);
        UIRenderObject& fill = out.back();
        fill.cornerRadius = cornerRadius * pxScaleY;   // the track's outline, which the pie is cut to
        // What the material reads as Element State. Nothing else writes it: the
        // emitter stamps the state onto the element's OWN material's quads.
        // (z, the alpha, is filled in by the emitter once the fades are in.)
        if (!full) fill.uiState = { t, turns - std::floor(turns), fillColor.a, 0.0f };
        return;
    }
    if (!indeterminate)
    {
        const float t = std::clamp(value, 0.0f, 1.0f);
        quad(out, px.x, px.y, px.w * t, px.h, fillColor, mat, roundedR(px.w * t, px.h, 4.0f));
        return;
    }
    // A segment of a third of the track, sliding across it and starting again.
    // It runs from fully off the left to fully off the right, so the cycle has
    // no moment where the bar is empty and no moment where it snaps back — the
    // segment leaves as the next one arrives.
    constexpr float kPeriod = 1.4f;    // seconds for one pass
    constexpr float kSegFrac = 0.33f;
    const float seg = px.w * kSegFrac;
    const float f = kPeriod > 0.0f
        ? (st.time - std::floor(st.time / kPeriod) * kPeriod) / kPeriod : 0.0f;
    const float x = px.x - seg + f * (px.w + 2.0f * seg);
    // Clipped to the track BY HAND: an element's own quads are not covered by
    // clipChildren, so the part hanging over the edge would paint outside the
    // bar (the list view's row highlights do the same, for the same reason).
    const float x0 = std::max(x, px.x);
    const float x1 = std::min(x + seg, px.x + px.w);
    if (x1 > x0)
        quad(out, x0, px.y, x1 - x0, px.h, fillColor, mat, roundedR(x1 - x0, px.h, 4.0f));
}

// ── TextInput: the number field's two arrows ─────────────────────────────────

bool UITextInput::stepperRects(const UIWidgetRect& px, UIWidgetRect& up,
                               UIWidgetRect& down) const
{
    if (!steppers || multiline) return false;
    constexpr float kInset = 2.0f;
    // As wide as it is tall, roughly, and never more than a third of the field:
    // a narrow field must still have somewhere to type.
    const float w = std::min(px.w * 0.33f, std::max(10.0f, px.h * 0.62f));
    const float h = (px.h - 2.0f * kInset) * 0.5f;
    if (w <= 0.0f || h <= 0.0f) return false;
    const float x = px.x + px.w - kInset - w;
    up   = { x, px.y + kInset,     w, h };
    down = { x, px.y + kInset + h, w, h };
    return true;
}

bool UITextInput::clearButtonRect(const UIWidgetRect& px, UIWidgetRect& out) const
{
    // Four reasons there is none, and each of them is a state, not a setting:
    // an empty field has nothing to clear (a cross that clears nothing is a
    // button that does nothing), a read-only field cannot be emptied by anybody
    // — by the cross any more than by the keyboard — and a multiline field is a
    // little document, where "throw all of it away" is not a thing to offer
    // beside the first line.
    if (!clearButton || multiline || !editable || text.empty()) return false;
    constexpr float kInset = 2.0f;
    const float side = std::min(px.w * 0.33f, std::max(10.0f, px.h * 0.62f));
    if (side <= 0.0f) return false;
    // To the LEFT of the arrows when there are arrows, rather than on top of
    // them. A number field with a cross is a strange thing to author, but a
    // strange thing to author must still be drawn where it is clicked.
    UIWidgetRect upR{}, downR{};
    const float rightEdge = stepperRects(px, upR, downR) ? upR.x : px.x + px.w - kInset;
    out = { rightEdge - side, px.y + (px.h - side) * 0.5f, side, side };
    return out.x >= px.x;
}

bool UITextInput::applyClear()
{
    if (text.empty()) return false;
    const EditState before{ text, caret, selAnchor };
    text.clear();
    caret = selAnchor = 0;
    // The same three pieces of runtime state a click resets: where the arrows
    // were aiming and how far the text was pushed sideways. Neither means
    // anything about an empty field, and a scroll left over from the sentence
    // that was there would draw the caret off the left edge.
    preferredCaretX = -1.0f;
    scrollPx = 0.0f;
    // A group of its own, never merged into the typing before it: taking back a
    // clear has to give the whole sentence back, not its last letter.
    recordEdit(before, EditKind::Replace, /*coalesce=*/false);
    return true;
}

namespace {

// A number the way a person writes it: no decimal tail on a whole number, and
// no trailing zeros on one that has a tail. Printed rather than streamed so the
// result does not depend on the locale — a field that says "1,5" in Germany and
// "1.5" everywhere else is a field whose text no parser agrees about.
std::string formatStepValue(double v)
{
    char buf[64];
    if (v == std::floor(v) && std::fabs(v) < 1e15)
    {
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
        return buf;
    }
    std::snprintf(buf, sizeof(buf), "%.6f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

} // namespace

bool UITextInput::applyStep(int dir)
{
    if (!steppers || multiline || dir == 0) return false;
    // What is in the field, read as a number. Empty or unreadable counts as 0:
    // a field nobody has filled in yet has to step from somewhere, and refusing
    // to move at all teaches nothing about why.
    const char* begin = text.c_str();
    char* end = nullptr;
    const double parsed = std::strtod(begin, &end);
    const double cur = (end && end != begin) ? parsed : 0.0;

    double nv = cur + static_cast<double>(dir) * static_cast<double>(step);
    if (minValue < maxValue)
        nv = std::clamp(nv, static_cast<double>(minValue), static_cast<double>(maxValue));
    const std::string s = formatStepValue(nv);
    if (s == text) return false;   // already at the limit
    text = s;
    // The caret goes to the end and the selection with it. A number that has
    // just been replaced whole has no interesting place to stand in the middle
    // of, and a caret left at byte 4 of a two-character number is out of bounds.
    caret = selAnchor = text.size();
    return true;
}

// ── TextInput ────────────────────────────────────────────────────────────────

void UITextInput::render(const UIWidgetRect& px, const UIElementRenderState& st,
                         const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    glm::vec4 bg = backColor;
    if (st.focused) bg = glm::vec4(glm::min(glm::vec3(backColor) + 0.06f, glm::vec3(1.0f)), backColor.a);
    quad(out, px.x, px.y, px.w, px.h, bg, mat, 0.0f);   // radius is stamped (authored)
    // No border of its own any more. This type used to draw four blue edge
    // quads, from before the manager drew a focus ring for EVERY element type —
    // and two rings around one field is not twice as clear, it is a field with
    // something wrong with it. The lightened background above stays: that is
    // this type's own answer to "the caret is in here", and it survives being
    // clipped, which a ring drawn outside the box does not.
    const float pad = 6.0f;
    // The arrows take their column out of the text's width, not off the top of
    // it: a number running underneath its own stepper is the first thing a
    // field with one gets wrong.
    UIWidgetRect upR{}, downR{};
    const bool hasSteppers = stepperRects(px, upR, downR);
    // …and so does the cross, for the same reason. It is asked for BEFORE the
    // width is worked out, so the text ends where the cross begins rather than
    // running under it.
    UIWidgetRect clearR{};
    const bool hasClear = clearButtonRect(px, clearR);
    const float takenFrom = hasClear ? clearR.x : (hasSteppers ? upR.x : px.x + px.w);
    const float rightPad = (hasClear || hasSteppers) ? pad + (px.x + px.w - takenFrom) : pad;
    const glm::vec2 tp{ px.x + pad, px.y };
    const glm::vec2 ts{ px.w - pad - rightPad, px.h };
    const float sizePx = st.fontPx(fontSize, pxScaleY);
    if (hasSteppers)
    {
        // A chevron out of three rows rather than a glyph: the field draws with
        // quads, and an arrow that needed the icon font would tie a number
        // field to a font being loaded.
        const glm::vec4 ink(glm::vec3(textColor) * 0.75f, textColor.a);
        auto chevron = [&](const UIWidgetRect& r, bool up)
        {
            const float unit = std::max(1.0f, std::min(r.w, r.h) * 0.16f);
            const float cx = r.x + r.w * 0.5f;
            const float cy = r.y + r.h * 0.5f;
            for (int i = 0; i < 3; ++i)
            {
                const float rowW = unit * (5.0f - 2.0f * static_cast<float>(i));
                const float dy   = (up ? -1.0f : 1.0f) * (static_cast<float>(i) - 1.0f) * unit;
                quad(out, cx - rowW * 0.5f, cy + dy - unit * 0.5f, rowW, unit, ink, {}, 0.0f);
            }
        };
        chevron(upR, true);
        chevron(downR, false);
    }
    if (hasClear)
    {
        // Two diagonals out of small squares, like the chevron above and for
        // its reason: the field draws with quads, and a cross that needed a
        // glyph would tie every search box to a font having been loaded — the
        // same rule the title bar's ASCII buttons follow. Rotating two bars
        // would have been shorter and would not survive the element itself
        // being rotated: the manager stamps ITS rotation over every quad a type
        // emits (see the fold in WidgetManager::extract).
        const glm::vec4 ink(glm::vec3(textColor) * 0.75f, textColor.a);
        const float unit = std::max(1.0f, clearR.h * 0.11f);
        const float cx = clearR.x + clearR.w * 0.5f;
        const float cy = clearR.y + clearR.h * 0.5f;
        quad(out, cx - unit * 0.5f, cy - unit * 0.5f, unit, unit, ink, {}, 0.0f);
        for (int i = 1; i <= 2; ++i)
        {
            const float d = static_cast<float>(i) * unit;
            // The four arms, two squares each. The middle belongs to both
            // diagonals and is drawn once, above — twice would be a second quad
            // in exactly the same place, which costs a draw and shows in the
            // alpha where the two overlap.
            quad(out, cx - d - unit * 0.5f, cy - d - unit * 0.5f, unit, unit, ink, {}, 0.0f);
            quad(out, cx + d - unit * 0.5f, cy + d - unit * 0.5f, unit, unit, ink, {}, 0.0f);
            quad(out, cx - d - unit * 0.5f, cy + d - unit * 0.5f, unit, unit, ink, {}, 0.0f);
            quad(out, cx + d - unit * 0.5f, cy - d - unit * 0.5f, unit, unit, ink, {}, 0.0f);
        }
    }

    // The placeholder goes away when somebody starts EDITING, not when the tab
    // order walks past: a hint that vanishes because the focus went by leaves an
    // empty box that says nothing about itself.
    if (text.empty() && !st.editing)
    {
        // Where the typed text will sit.
        HE::UITextLayout hint;
        if (textAlign >= 0) hint.alignH = std::min(textAlign, 2);
        hint.followDirection = false;   // where the typed text will stand
        emitTextL(*this, placeholder, tp, ts, sizePx,
                  glm::vec4(glm::vec3(textColor) * 0.5f, textColor.a * 0.7f), hint, out);
        return;
    }

    // A password field is drawn as dots, one per character — the text itself is
    // stored as typed, only this changes.
    auto shownFor = [&](const std::string& s)
    {
        if (!password) return s;
        std::string dots;
        for (size_t i = 0; i < s.size(); i = uiUtf8Next(s, i)) dots += "\xE2\x80\xA2"; // •
        return dots;
    };
    // Width of the run up to a byte offset, in the same terms the glyphs are
    // emitted with — this is what puts the caret and the selection where the
    // characters actually are.
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    auto runWidth = [&](const std::string& shown)
    {
        if (shown.empty()) return 0.0f;
        HE::UITextLayout opts;
        return (f ? HE::measureUIText(*f, shown, sizePx, 0.0f, opts)
                  : HE::measureUIText(shown, sizePx, 0.0f, opts)).x;
    };
    // Hebrew or Arabic in it: where a byte stands is no longer the width of what is before it.
    const bool rtl = !password && HE::uiHasRtl(text);
    auto widthTo = [&](size_t byteEnd)
    {
        if (rtl) return HE::uiCaretX(f ? *f : HE::sharedUIFont(), text, byteEnd, sizePx);
        return runWidth(shownFor(text.substr(0, std::min(byteEnd, text.size()))));
    };
    // Where the IME's own caret sits inside its unfinished text, as an offset
    // from the field's caret.
    auto compositionCaretOffset = [&]()
    {
        // -1 = the IME did not say; the end of its own text is the sane place.
        const size_t upTo = compositionCursor < 0
            ? composition.size()
            : std::min(static_cast<size_t>(compositionCursor), composition.size());
        return runWidth(composition.substr(0, upTo));
    };

    // ── More than one line ───────────────────────────────────────────────────
    // Its own path rather than a handful of conditionals in the one below: a
    // multiline field scrolls the other way, aligns to the top, and draws its
    // selection as several rectangles. Sharing the body would mean a `multiline`
    // test on nearly every line of it, and every single-line field — which is
    // every field authored so far — has to keep drawing exactly as it did.
    if (multiline)
    {
        // Measured BEFORE the lines are asked for, because the lines depend on
        // them: this is the one place that knows how wide the text may be.
        wrapWidthPx = ts.x;
        wrapSizePx  = sizePx;
        const std::vector<HE::UITextVisualLine> lines = visualLines();
        HE::UITextLayout lopts;                 // alignH left, alignV TOP
        lopts.followDirection = false;
        lopts.alignV = 0;
        const float step = sizePx * lopts.lineSpacing;

        contentHeightPx = static_cast<float>(lines.size() - 1) * step + sizePx;
        viewHeightPx    = std::max(1.0f, ts.y - 2.0f * pad);

        // Keep the caret in view. Only while focused: a reader who scrolled up
        // to look at something should not be yanked back by a caret they are not
        // moving.
        const size_t caretLine = HE::uiVisualLineOfOffset(lines, caret);
        if (st.editing)
        {
            const float top = static_cast<float>(caretLine) * step;
            if (top < scrollPxY)                      scrollPxY = top;
            if (top + step > scrollPxY + viewHeightPx) scrollPxY = top + step - viewHeightPx;
        }
        // Never leave empty space below while text hangs off the top — what
        // happens when the field grows or lines are deleted.
        const float maxScroll = std::max(0.0f, contentHeightPx - viewHeightPx);
        if (scrollPxY > maxScroll) scrollPxY = maxScroll;
        if (scrollPxY < 0.0f)      scrollPxY = 0.0f;

        const float x0   = tp.x;
        const float yTop = px.y + pad - scrollPxY;
        auto lineY = [&](size_t i) { return yTop + static_cast<float>(i) * step; };
        auto shownUpTo = [&](const HE::UITextVisualLine& ln, size_t byte)
        {
            const size_t b = std::min(std::max(byte, ln.begin), ln.end);
            if (rtl) return HE::uiCaretX(f ? *f : HE::sharedUIFont(), text.substr(ln.begin, ln.end - ln.begin), b - ln.begin, sizePx);
            return runWidth(shownFor(text.substr(ln.begin, b - ln.begin)));
        };
        // Text Align, a line at a time: each line's own free room, shared out
        // as on a single line (caretAtPoint undoes it the same way).
        auto lineShift = [&](const HE::UITextVisualLine& ln)
        {
            return textAlign > 0
                ? alignShiftFor(ts.x - runWidth(shownFor(text.substr(ln.begin, ln.end - ln.begin))) - std::max(1.0f, sizePx * 0.08f)) : 0.0f;
        };

        // Selection first, behind the glyphs. Three shapes in one loop: the
        // first line from the anchor to its end, whole lines in between, the
        // last from its start to the caret.
        if (st.editing && selectable && hasSelection())
        {
            const size_t a = selMin(), b = selMax();
            for (size_t i = 0; i < lines.size(); ++i)
            {
                const HE::UITextVisualLine& ln = lines[i];
                if (ln.end < a || ln.begin > b) continue;
                float xa = shownUpTo(ln, a), xb = shownUpTo(ln, b);
                if (xb < xa) std::swap(xa, xb);   // right to left
                // A line whose newline is inside the selection gets a small stub
                // past its last character. Without it a selected blank line is
                // invisible, and a multi-line selection looks like several
                // unrelated highlights instead of one run.
                const float stub = (ln.end < b) ? sizePx * 0.35f : 0.0f;
                const float y = lineY(i);
                if (y + sizePx < px.y || y > px.y + px.h) continue;
                quad(out, x0 + lineShift(ln) + xa, y, std::max(1.0f, xb - xa + stub), sizePx, selectionColor);
            }
        }

        // The glyphs, a line at a time, skipping what is scrolled out of sight.
        // Each line is emitted into its OWN one-line rect: handing the whole
        // string to the text layer would let it re-split and re-align, and then
        // two different answers about where line seven is.
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const float y = lineY(i);
            if (y + sizePx < px.y || y > px.y + px.h) continue;
            const HE::UITextVisualLine& ln = lines[i];
            const std::string run = shownFor(text.substr(ln.begin, ln.end - ln.begin));
            if (run.empty()) continue;
            emitTextL(*this, run, { x0 + lineShift(ln), y }, { ts.x, sizePx }, sizePx, textColor, lopts, out);
        }

        // The IME's unfinished text, at the caret, on the caret's line.
        float compW = 0.0f;
        const float caretY = lineY(caretLine);
        const float caretX = lineShift(lines[caretLine]) + shownUpTo(lines[caretLine], caret);
        if (st.editing && !composition.empty())
        {
            HE::UITextLayout copts; copts.alignV = 0; copts.followDirection = false;
            compW = runWidth(composition);
            emitTextL(*this, composition, { x0 + caretX, caretY }, { ts.x, sizePx },
                      sizePx, textColor, copts, out);
            quad(out, x0 + caretX, caretY + sizePx - std::max(1.0f, sizePx * 0.06f),
                 std::max(1.0f, compW), std::max(1.0f, sizePx * 0.06f), textColor);
        }

        if (st.editing)
        {
            float cx = caretX;
            if (!composition.empty()) cx += compositionCaretOffset();
            quad(out, x0 + cx, caretY, std::max(1.0f, sizePx * 0.08f), sizePx, textColor);
        }
        return;
    }

    // ── Sideways scroll ──────────────────────────────────────────────────────
    // Keep the caret inside the visible strip. Without this a field you can type
    // more into than it is wide grows a caret that walks off the right edge and
    // takes the text you are typing with it. Unfocused fields snap back to the
    // start, because that is the half a reader wants to see.
    const float inner = std::max(1.0f, ts.x);
    if (!st.editing) scrollPx = 0.0f;
    else
    {
        const float caretX = widthTo(caret);
        if (caretX - scrollPx > inner) scrollPx = caretX - inner;
        if (caretX - scrollPx < 0.0f)  scrollPx = caretX;
        // Never leave empty space on the right while text hangs off the left —
        // what happens when the field grows or the text shrinks.
        const float total = runWidth(shownFor(text));
        if (total - scrollPx < inner) scrollPx = std::max(0.0f, total - inner);
        if (scrollPx < 0.0f) scrollPx = 0.0f;
    }
    // Text Align, for a line shorter than the field: the free room goes to the
    // left of it (all for right, half for centre), less the caret's own width
    // so a right-aligned caret is not pushed out. A line that fills the field
    // scrolls as it always has. Kept for caretAtPoint, which has to undo it.
    {
        const float total = runWidth(shownFor(text));
        const float room  = inner - total - std::max(1.0f, sizePx * 0.08f);
        alignShiftPx = alignShiftFor(room);
    }
    const glm::vec2 sp{ tp.x - scrollPx + alignShiftPx, tp.y };

    // Selection behind the text, so the glyphs stay readable on top of it.
    if (st.editing && selectable && hasSelection())
    {
        float x0 = widthTo(selMin()), x1 = widthTo(selMax());
        if (x1 < x0) std::swap(x0, x1);   // right to left
        const float h  = std::min(px.h - 4.0f, sizePx * 1.25f);
        quad(out, sp.x + x0, px.y + (px.h - h) * 0.5f, std::max(1.0f, x1 - x0), h,
             selectionColor);
    }

    // Left from `sp`, whatever Text Align says: the shift above IS the alignment,
    // and the caret, the selection and a click all measure from that point.
    HE::UITextLayout fromLeft;
    fromLeft.followDirection = false;
    emitTextL(*this, shownFor(text), sp, ts, sizePx, textColor, fromLeft, out);

    // ── The IME's unfinished text ────────────────────────────────────────────
    // Drawn AT the caret and pushed in front of whatever follows it, because
    // that is where it will land when the input method commits. Underlined
    // rather than coloured differently: an underline is what every platform's
    // preedit looks like, and it survives a theme that made the text any colour.
    float compositionWidth = 0.0f;
    if (st.editing && !composition.empty())
    {
        const float caretX = widthTo(caret);
        const glm::vec2 cp{ sp.x + caretX, sp.y };
        // Measured the same way the field measures everything else.
        HE::UITextLayout copts;
        compositionWidth = (f ? HE::measureUIText(*f, composition, sizePx, 0.0f, copts)
                              : HE::measureUIText(composition, sizePx, 0.0f, copts)).x;

        emitTextL(*this, composition, cp, ts, sizePx, textColor, fromLeft, out);
        // The underline: one thin quad under the run, at the text's own colour.
        const float h = std::min(px.h - 4.0f, sizePx * 1.25f);
        const float baseY = px.y + (px.h - h) * 0.5f + h;
        quad(out, cp.x, baseY - std::max(1.0f, sizePx * 0.06f),
             std::max(1.0f, compositionWidth), std::max(1.0f, sizePx * 0.06f), textColor);
    }

    // The caret: a thin bar at its offset, not a "|" glued to the end of the
    // string — that could only ever be at the end, which is why the field had
    // no way to edit anywhere else. While an IME is composing it sits inside the
    // composition, where that input method put it.
    if (st.editing)
    {
        const float h = std::min(px.h - 4.0f, sizePx * 1.25f);
        float caretX = widthTo(caret);
        if (!composition.empty()) caretX += compositionCaretOffset();
        quad(out, sp.x + caretX, px.y + (px.h - h) * 0.5f,
             std::max(1.0f, sizePx * 0.08f), h, textColor);
    }
}

// The rows the field shows. One function, three callers — render, caretAtPoint
// and the manager's arrow keys — because the alternative is three answers to
// "where does row two begin", and the caret ends up beside its own glyphs.
std::vector<HE::UITextVisualLine> UITextInput::visualLines() const
{
    // Wrapping needs a width, and the width is only known once the field has
    // been drawn. Not yet drawn, not wrapping, not multiline, or a password
    // (see the header): the authored breaks, exactly as before.
    if (!multiline || !wrapText || password || wrapWidthPx <= 0.0f || wrapSizePx <= 0.0f)
        return HE::uiTextVisualLines(text);
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    const HE::BakedUIFont& font = f ? *f : HE::sharedUIFont();
    return HE::uiTextWrapRanges(font, text, wrapSizePx, wrapWidthPx);
}

// Byte offset in `text` nearest to a point `localX` pixels into the field's
// text area — what a click has to answer to put the caret where it was aimed.
size_t UITextInput::caretAtPoint(float localX, float localY, float pxScaleY,
                                 float fontScale) const
{
    // The same product render() drew with. This is the first of the two places
    // that break QUIETLY when the reader's text size is not passed through: the
    // glyphs are wide and the walk below measures them narrow, so the caret
    // lands a few characters short of where it was aimed and nothing looks wrong.
    const float sizePx = fontSize * pxScaleY * fontScale;
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    HE::UITextLayout opts;
    auto runWidth = [&](std::string run)
    {
        if (password)
        {
            std::string dots;
            for (size_t i = 0; i < run.size(); i = uiUtf8Next(run, i)) dots += "\xE2\x80\xA2";
            run.swap(dots);
        }
        if (run.empty()) return 0.0f;
        return (f ? HE::measureUIText(*f, run, sizePx, 0.0f, opts)
                  : HE::measureUIText(run, sizePx, 0.0f, opts)).x;
    };

    // Which line the click landed on, and where that line starts and ends. A
    // single-line field is the same walk over one range that covers everything,
    // so there is one loop below and not two.
    size_t lo = 0, hi = text.size();
    if (multiline)
    {
        const std::vector<HE::UITextVisualLine> lines = visualLines();
        const float step = sizePx * opts.lineSpacing;
        // Undo the vertical scroll and the top padding the same way render() put
        // them in. A click above the first line lands on it, below the last on
        // that one — dragging off the top of a field should not deselect.
        const float rel = localY + scrollPxY;
        long idx = step > 0.0f ? static_cast<long>(std::floor(rel / step)) : 0;
        if (idx < 0) idx = 0;
        if (idx >= static_cast<long>(lines.size())) idx = static_cast<long>(lines.size()) - 1;
        lo = lines[static_cast<size_t>(idx)].begin;
        hi = lines[static_cast<size_t>(idx)].end;
        // …and the share of the line's free room Text Align put before it.
        if (textAlign > 0)
            localX -= alignShiftFor(wrapWidthPx - runWidth(text.substr(lo, hi - lo))
                                    - std::max(1.0f, sizePx * 0.08f));
    }
    else
    {
        // The click arrives relative to the field's text area; a single-line
        // field's text may be scrolled sideways, so undo that first or every
        // click past the scroll point lands on the wrong character.
        localX += scrollPx - alignShiftPx;
    }

    if (!password && HE::uiHasRtl(text))
        return lo + HE::uiByteAtX(f ? *f : HE::sharedUIFont(), text.substr(lo, hi - lo), localX, sizePx);
    if (localX <= 0.0f) return lo;
    // Walk the boundaries and take the one whose midpoint the click passed —
    // clicking the left half of a character puts the caret before it.
    size_t best = lo;
    float a = 0.0f;   // the width of nothing: runWidth of the empty run at lo
    for (size_t i = lo; i < hi; )
    {
        const size_t next = uiUtf8Next(text, i);
        const float b = runWidth(text.substr(lo, next - lo));
        if (localX < (a + b) * 0.5f) return i;
        best = next;
        i = next;
        a = b;   // this boundary is the next step's left one
    }
    return best;
}

// ── ComboBox ─────────────────────────────────────────────────────────────────

void UIComboBox::applyAutoSize(float resolvedWidth, float fontScale)
{
    (void)resolvedWidth;
    const int axes = autoSizedAxes();
    if (axes == 0) return;
    const float fs = fontSize * fontScale;
    HE::UITextLayout opts;
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    const auto measure = [&](const std::string& s) -> glm::vec2
    {
        if (s.empty()) return glm::vec2(0.0f);
        return f ? HE::measureUIText(*f, s, fs, 0.0f, opts)
                 : HE::measureUIText(s, fs, 0.0f, opts);
    };
    // Every option, not the selected one: see the note on autoSize. An empty
    // list still has to be a box somebody can click, so the placeholder for it
    // is one line of nothing rather than a width of zero.
    float widest = 0.0f, lineH = 0.0f;
    for (const std::string& o : options)
    {
        const glm::vec2 m = measure(o);
        widest = std::max(widest, m.x);
        lineH  = std::max(lineH, m.y);
    }
    if (options.empty()) lineH = measure(" ").y;
    // The height first, because the ARROW is a square as wide as the box is
    // tall (arrowIn), so the width cannot be known before it.
    const float h = std::max(lineH + fs * 0.35f, fs * 1.4f);
    if (axes & kAxisY) sizeY = h;
    if (axes & kAxisX)
    {
        // Left inset, the widest option, and the arrow's square on the right —
        // the three spans render() lays the closed box out of. contentInset
        // reads the authored radius here, which is the canvas-unit radius, the
        // same space this measurement is in.
        const float pad = contentInset(cornerRadius.x, h);
        // `h` and not sizeY: on an axis a stretching anchor owns, sizeY is an
        // inset and not a height, and the arrow would come out the wrong size.
        sizeX = pad + widest + fs * 0.25f + h;
    }
}

void UIComboBox::render(const UIWidgetRect& px, const UIElementRenderState& st,
                        const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    glm::vec4 bg = st.hovered ? highlightColor : backColor;
    quad(out, px.x, px.y, px.w, px.h, bg, mat, 0.0f);   // radius is stamped (authored)
    // The inset follows the ROUNDING, not a fixed number: on a pill-shaped combo
    // a fixed 6 puts the first letters out over the curve.
    const float pad = contentInset(cornerRadius.x * pxScaleY, std::min(px.w, px.h));
    HE::UITextLayout opts;
    opts.alignH = std::clamp(alignH, 0, 2);
    opts.alignV = std::clamp(alignV, 0, 2);
    emitTextL(*this, currentText(), { px.x + pad, px.y }, { px.w - px.h - pad, px.h },
              st.fontPx(fontSize, pxScaleY), textColor, opts, out);
    // The indicator. It used to be the LETTER "v" set in the UI font, which is
    // what it looked like: a letter. Now it is the same triangle the designer
    // draws, from the same numbers, and it turns over while the list is down —
    // the one piece of state a combo has that its own rectangle cannot show.
    triangle(out, arrowIn(px), glm::vec4(glm::vec3(textColor), textColor.a * 0.8f), open);
}

// ── JSON (type-specific fields; base fields handled by the tree serializer) ───

namespace
{
    nlohmann::json colJson(const glm::vec4& c) { return { c.x, c.y, c.z, c.w }; }
    // What a colour or a slice has to be before get<float>() is safe on it: a
    // thrown type_error would leave uiWidgetTreeFromJson, which reports failure
    // by its return value and not by an exception.
    bool startsWithFourNumbers(const nlohmann::json& j)
    {
        if (!j.is_array() || j.size() < 4) return false;
        for (int i = 0; i < 4; ++i)
            if (!j[i].is_number()) return false;
        return true;
    }
    glm::vec4 colFrom(const nlohmann::json& j, const glm::vec4& def)
    {
        if (!startsWithFourNumbers(j)) return def;
        return { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
    }
}

void UIPanel::writeJson(nlohmann::json& j) const { j["color"] = colJson(color); }
void UIPanel::readJson(const nlohmann::json& j)  { color = colFrom(j.value("color", nlohmann::json()), color); }

void UISeparator::render(const UIWidgetRect& px, const UIElementRenderState&,
                         const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    const float th = thickness * pxScaleY;
    if (th <= 0.0f) return;
    if (vertical) quad(out, px.x + (px.w - th) * 0.5f, px.y, th, px.h, color, mat, 0.0f);
    else          quad(out, px.x, px.y + (px.h - th) * 0.5f, px.w, th, color, mat, 0.0f);
}

void UIToast::show(std::string text)
{
    shown.push_back({ std::move(text), 0.0f, 0.0f });
    const size_t cap = static_cast<size_t>(std::max(1, maxCount));
    if (shown.size() > cap) shown.erase(shown.begin(), shown.end() - cap);
}

void UIToast::advance(float dt)
{
    const float life = duration + 2.0f * fade;
    for (Message& m : shown) m.age += dt;
    shown.erase(std::remove_if(shown.begin(), shown.end(),
                    [life](const Message& m) { return m.age >= life; }), shown.end());
    // The newest sits on the rect, each older one a row further out; the glide
    // there is what keeps a message from jumping when another arrives.
    const float k = std::min(1.0f, dt * 14.0f);
    for (size_t i = 0; i < shown.size(); ++i)
    {
        Message& m = shown[i];
        const float target = static_cast<float>(shown.size() - 1 - i);
        m.row += (target - m.row) * k;
        if (std::abs(target - m.row) < 0.002f) m.row = target;
    }
}

void UIToast::render(const UIWidgetRect& px, const UIElementRenderState& st,
                     const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    const float life = duration + 2.0f * fade;
    const float step = (px.h + spacing * pxScaleY) * (stackUp ? -1.0f : 1.0f);
    for (const Message& m : shown)
    {
        const float a = fade > 0.0f
            ? std::clamp(std::min(m.age, life - m.age) / fade, 0.0f, 1.0f) : 1.0f;
        const float y = px.y + m.row * step;
        glm::vec4 bg = color;     bg.a *= a;
        glm::vec4 fg = textColor; fg.a *= a;
        quad(out, px.x, y, px.w, px.h, bg, mat, roundedR(px.w, px.h, 8.0f * pxScaleY));
        emitText(*this, m.text, { px.x, y }, { px.w, px.h },
                 st.fontPx(fontSize, pxScaleY), fg, /*centerH=*/true, out);
    }
}

void UIToast::writeJson(nlohmann::json& j) const
{
    j["fontSize"] = fontSize; j["color"] = colJson(color); j["textColor"] = colJson(textColor);
    j["duration"] = duration; j["fade"] = fade; j["spacing"] = spacing;
    j["maxCount"] = maxCount;
    if (stackUp) j["stackUp"] = true;
}
void UIToast::readJson(const nlohmann::json& j)
{
    fontSize = j.value("fontSize", fontSize);
    color = colFrom(j.value("color", nlohmann::json()), color);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    duration = j.value("duration", duration); fade = j.value("fade", fade);
    spacing = j.value("spacing", spacing);
    maxCount = std::max(1, j.value("maxCount", maxCount));
    stackUp = j.value("stackUp", false);
}

void UISafeArea::writeJson(nlohmann::json& j) const { if (overscan != 0.0f) j["overscan"] = overscan; }
void UISafeArea::readJson(const nlohmann::json& j)  { overscan = j.value("overscan", 0.0f); }

std::string UIInputGlyph::actionName() const { return HE::inputActionNameFromPath(inputAction); }

std::string UIInputGlyph::label() const
{
    if (!shown.empty()) return shown;
    const std::string a = actionName();
    return a.empty() ? "?" : a;
}

void UIInputGlyph::applyAutoSize(float, float fontScale)
{
    const int axes = autoSizedAxes();
    if (axes == 0) return;
    const float fs = fontSize * fontScale;
    const std::string text = label();
    HE::UITextLayout opts;
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    const float tw = f ? HE::measureUIText(*f, text, fs, 0.0f, opts).x
                       : HE::measureUIText(text, fs, 0.0f, opts).x;
    // A keycap: a single letter sits in a square, a longer name ("Space",
    // "Left Shoulder") widens it and keeps the same room either side.
    const float h = fs * 1.7f;
    if (axes & kAxisX) sizeX = std::max(h, tw + fs * 0.9f);
    if (axes & kAxisY) sizeY = h;
}

void UIInputGlyph::render(const UIWidgetRect& px, const UIElementRenderState& st,
                          const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    quad(out, px.x, px.y, px.w, px.h, color, mat, roundedR(px.w, px.h, 6.0f * pxScaleY));
    emitText(*this, label(), { px.x, px.y }, { px.w, px.h },
             st.fontPx(fontSize, pxScaleY), textColor, /*centerH=*/true, out);
}

void UIInputGlyph::writeJson(nlohmann::json& j) const
{
    j["action"] = inputAction; j["fontSize"] = fontSize;
    j["color"] = colJson(color); j["textColor"] = colJson(textColor);
    if (!autoSize) j["autoSize"] = false;
}
void UIInputGlyph::readJson(const nlohmann::json& j)
{
    inputAction = j.value("action", std::string());
    fontSize = j.value("fontSize", fontSize);
    color = colFrom(j.value("color", nlohmann::json()), color);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    autoSize = j.value("autoSize", true);
}

void UISeparator::writeJson(nlohmann::json& j) const
{
    j["color"] = colJson(color); j["thickness"] = thickness;
    if (vertical) j["vertical"] = true;
}
void UISeparator::readJson(const nlohmann::json& j)
{
    color = colFrom(j.value("color", nlohmann::json()), color);
    thickness = j.value("thickness", thickness);
    vertical = j.value("vertical", false);
}

const char* uiBoxJustifyName(int justify)
{
    static const char* kNames[] = { "Start", "Center", "End",
                                    "Space Between", "Space Around", "Space Evenly" };
    return justify >= 0 && justify < static_cast<int>(UIBoxJustify::COUNT) ? kNames[justify] : "Start";
}

void uiBoxJustifyOffsets(int justify, float freeSpace, int count, float& lead, float& extraGap)
{
    lead = extraGap = 0.0f;
    if (count <= 0 || freeSpace <= 0.0f) return;   // overflowing: everything from the start
    switch (static_cast<UIBoxJustify>(justify))
    {
    case UIBoxJustify::Center:       lead = freeSpace * 0.5f; break;
    case UIBoxJustify::End:          lead = freeSpace;        break;
    case UIBoxJustify::SpaceBetween:
        // One child has no "between": it stays at the start, as in CSS.
        if (count > 1) extraGap = freeSpace / static_cast<float>(count - 1);
        break;
    case UIBoxJustify::SpaceAround:
        extraGap = freeSpace / static_cast<float>(count);
        lead = extraGap * 0.5f;
        break;
    case UIBoxJustify::SpaceEvenly:
        extraGap = freeSpace / static_cast<float>(count + 1);
        lead = extraGap;
        break;
    default: break;
    }
}

void UIBoxBase::writeJson(nlohmann::json& j) const
{
    j["padding"] = padding; j["spacing"] = spacing;
    // All four written only once used, so a box authored before they existed
    // stays byte-identical.
    if (padLeft != 0.0f || padTop != 0.0f || padRight != 0.0f || padBottom != 0.0f)
        j["paddingSides"] = { padLeft, padTop, padRight, padBottom };
    if (justify != 0) j["justify"] = justify;
    if (reverse) j["reverse"] = true;
    // Written only once used, so a box authored before this existed stays
    // byte-identical.
    if (sizeToContent) j["sizeToContent"] = true;
    // "minSize" used to be written here and is written by the tree serializer
    // now, into this very object — same key, same condition, so every box that
    // carries one still saves and loads byte-identically.
}
void UIBoxBase::readJson(const nlohmann::json& j)
{
    padding = j.value("padding", padding); spacing = j.value("spacing", spacing);
    sizeToContent = j.value("sizeToContent", false);
    if (const auto ps = j.find("paddingSides"); ps != j.end() && ps->is_array() && ps->size() == 4)
    {
        padLeft = (*ps)[0].get<float>(); padTop    = (*ps)[1].get<float>();
        padRight = (*ps)[2].get<float>(); padBottom = (*ps)[3].get<float>();
    }
    justify = std::clamp(j.value("justify", 0), 0, static_cast<int>(UIBoxJustify::COUNT) - 1);
    reverse = j.value("reverse", false);
}

void UIGrid::writeJson(nlohmann::json& j) const
{
    UIBoxBase::writeJson(j);
    j["columns"] = columns;
    j["rows"]    = rows;
    j["rowSpacing"] = rowSpacing;
}
void UIGrid::readJson(const nlohmann::json& j)
{
    UIBoxBase::readJson(j);
    if (const auto c = j.find("columns"); c != j.end() && c->is_array())
        columns = c->get<std::vector<std::string>>();
    if (const auto r = j.find("rows"); r != j.end() && r->is_array())
        rows = r->get<std::vector<std::string>>();
    rowSpacing = j.value("rowSpacing", rowSpacing);
    reparse();
}

void UIWrapBox::writeJson(nlohmann::json& j) const
{ UIBoxBase::writeJson(j); j["lineSpacing"] = lineSpacing; }
void UIWrapBox::readJson(const nlohmann::json& j)
{ UIBoxBase::readJson(j); lineSpacing = j.value("lineSpacing", lineSpacing); }

// The offset and the measured content extent are runtime state: a menu that
// reopens where it was last scrolled to is a bug, not a feature.
void UIScrollBox::writeJson(nlohmann::json& j) const
{ UIBoxBase::writeJson(j); j["barWidth"] = barWidth; j["barColor"] = colJson(barColor); }
void UIScrollBox::readJson(const nlohmann::json& j)
{
    UIBoxBase::readJson(j);
    barWidth = j.value("barWidth", barWidth);
    barColor = colFrom(j.value("barColor", nlohmann::json()), barColor);
}

// The box itself draws only its scrollbar, and only while there is something to
// scroll — a bar that is always there but sometimes does nothing is furniture.
void UIScrollBox::render(const UIWidgetRect& px, const UIElementRenderState&,
                         const HE::UUID&, float, std::vector<UIRenderObject>& out) const
{
    // Where the thumb goes is not this function's business: it is the same
    // question a press on the bar asks, and both go through uiScrollThumbRect.
    UIWidgetRect th;
    if (!uiScrollThumbRect(*this, px, th)) return;
    quad(out, th.x, th.y, th.w, th.h, barColor, HE::UUID{}, th.w * 0.5f);
}

// ── ListView: the header's arithmetic (plan 13.1) ────────────────────────────

std::vector<float> UIListView::parseColumnWidths(const std::string& s)
{
    std::vector<float> out;
    std::size_t i = 0;
    while (i < s.size())
    {
        const std::size_t comma = s.find(',', i);
        const std::string tok = s.substr(i, comma == std::string::npos ? std::string::npos
                                                                       : comma - i);
        try
        {
            const float v = std::stof(tok);
            // A column of zero or of a negative width is not a column. Dropping
            // it here rather than clamping keeps the repair rule below honest:
            // what is left is what could be read, and the rest is filled in.
            if (v > 0.0f && std::isfinite(v)) out.push_back(v);
        }
        catch (...) { /* not a number: the same as not being there */ }
        if (comma == std::string::npos) break;
        i = comma + 1;
    }
    return out;
}

std::string UIListView::formatColumnWidths(const std::vector<float>& w)
{
    std::string out;
    for (std::size_t i = 0; i < w.size(); ++i)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f", w[i]);
        // Whole numbers stay whole: "120" reads as a width, "120.0" reads as a
        // machine having been here.
        std::string tok = buf;
        if (tok.size() > 2 && tok.compare(tok.size() - 2, 2, ".0") == 0)
            tok.erase(tok.size() - 2);
        if (i) out += ',';
        out += tok;
    }
    return out;
}

std::vector<float> UIListView::columnFractions() const
{
    const int n = static_cast<int>(headerLabels.size());
    if (n <= 0) return {};
    std::vector<float> w = parseColumnWidths(columnWidths);
    // Too many entries fall away; missing ones take an equal share of what the
    // ones that ARE there average out to, so a column added to the template
    // arrives the size of its neighbours rather than hair-thin. The same shape
    // as a selection that points past the end: repaired, never refused.
    if (static_cast<int>(w.size()) > n) w.resize(static_cast<std::size_t>(n));
    if (w.empty())
    {
        w.assign(static_cast<std::size_t>(n), 1.0f);
    }
    else if (static_cast<int>(w.size()) < n)
    {
        float s = 0.0f;
        for (const float v : w) s += v;
        const float avg = s / static_cast<float>(w.size());
        w.resize(static_cast<std::size_t>(n), avg > 0.0f ? avg : 1.0f);
    }
    float sum = 0.0f;
    for (const float v : w) sum += v;
    if (sum <= 0.0f) { w.assign(static_cast<std::size_t>(n), 1.0f); sum = static_cast<float>(n); }
    for (float& v : w) v /= sum;
    return w;
}

void UIListView::columnLayout(float innerX, float innerW, float k,
                              float padTemplate, float gapTemplate,
                              const std::vector<float>& fractions,
                              std::vector<float>& outX, std::vector<float>& outW)
{
    outX.clear(); outW.clear();
    const int n = static_cast<int>(fractions.size());
    if (n <= 0) return;
    outX.reserve(fractions.size()); outW.reserve(fractions.size());
    // The row template's root box insets and gaps its cells, and a header that
    // ignored those would sit a padding to the left of every column it names.
    const float pad = std::max(0.0f, padTemplate) * k;
    const float gap = std::max(0.0f, gapTemplate) * k;
    const float avail = std::max(0.0f, innerW - 2.0f * pad - (n - 1) * gap);
    float cursor = innerX + pad;
    for (int i = 0; i < n; ++i)
    {
        const float w = avail * fractions[static_cast<std::size_t>(i)];
        outX.push_back(cursor);
        outW.push_back(w);
        cursor += w + gap;
    }
}

void UIListView::headerLayout(const UIWidgetRect& px,
                              std::vector<float>& outX, std::vector<float>& outW) const
{
    outX.clear(); outW.clear();
    if (headerLabels.empty()) return;
    const float scaleX = px.w / std::max(1.0f, sizeX);
    const float innerX = px.x + padding * scaleX;
    const float innerW = std::max(0.0f, px.w - 2.0f * padding * scaleX);
    // Template units into this rect's pixels. A row fills the list's inner
    // width, so the template's canvas width IS that width; with no template
    // read yet the two numbers it scales are zero and the factor is moot.
    const float k = columnCanvasW > 0.0f ? innerW / columnCanvasW : 1.0f;
    columnLayout(innerX, innerW, k, columnPadding, columnSpacing,
                 columnFractions(), outX, outW);
}

UIListView::HeaderHit UIListView::headerAtPoint(const UIWidgetRect& px,
                                                float x, float y) const
{
    HeaderHit hit;
    if (headerExtent() <= 0.0f) return hit;
    const float scaleX = px.w / std::max(1.0f, sizeX);
    const float scaleY = px.h / std::max(1.0f, sizeY);
    const float top = px.y + padding * scaleY;
    const float bot = top + headerExtent() * scaleY;
    if (y < top || y > bot || x < px.x || x > px.x + px.w) return hit;
    hit.inBand = true;

    std::vector<float> hx, hw;
    headerLayout(px, hx, hw);
    // The seams FIRST. A divider is a few pixels wide and sits on the edge of
    // two titles, so asking about the titles first would swallow every one.
    const float grab = std::max(3.0f, 4.0f * scaleX);
    for (std::size_t i = 0; i + 1 < hx.size(); ++i)
    {
        const float seam = hx[i] + hw[i];
        if (x >= seam - grab && x <= seam + grab)
        {
            hit.column = static_cast<int>(i);
            hit.divider = true;
            return hit;
        }
    }
    for (std::size_t i = 0; i < hx.size(); ++i)
        if (x >= hx[i] && x < hx[i] + hw[i]) { hit.column = static_cast<int>(i); return hit; }
    return hit;   // in the band, past the last column
}

bool UIListView::dragColumnDivider(const UIWidgetRect& px, int col, float x)
{
    std::vector<float> hx, hw;
    headerLayout(px, hx, hw);
    const int n = static_cast<int>(hx.size());
    if (col < 0 || col + 1 >= n) return false;
    // The pair's total is fixed: a divider takes from the next column exactly
    // what it gives the one before it. Nothing in this system scrolls
    // sideways, so there is nowhere else for the difference to go.
    const float total = hw[static_cast<std::size_t>(col)] + hw[static_cast<std::size_t>(col) + 1];
    if (total <= 0.0f) return false;
    const float scaleX = px.w / std::max(1.0f, sizeX);
    const float minW = std::min(8.0f * scaleX, total * 0.5f);
    float first = x - hx[static_cast<std::size_t>(col)];
    first = std::clamp(first, minW, total - minW);
    if (std::abs(first - hw[static_cast<std::size_t>(col)]) < 0.01f) return false;
    hw[static_cast<std::size_t>(col)] = first;
    hw[static_cast<std::size_t>(col) + 1] = total - first;
    // Written back in the element's OWN units, not in the pixels this drag
    // happened to be in: the same table on a canvas scaled by two would
    // otherwise save numbers twice as large for the same columns.
    const float inv = scaleX > 0.0f ? 1.0f / scaleX : 1.0f;
    std::vector<float> units(hw.size());
    for (std::size_t i = 0; i < hw.size(); ++i) units[i] = hw[i] * inv;
    columnWidths = formatColumnWidths(units);
    return true;
}

// ── ListView ─────────────────────────────────────────────────────────────────
// Three things, in this order: the surface (so the border, the rounding and the
// gradient have a first quad to be stamped onto), the two row states the rows
// themselves cannot know about, and the scrollbar.
//
// The row CONTENT is not drawn here at all — every row is a real widget grafted
// under this element, and the ordinary element loop draws it after this one.
void UIListView::render(const UIWidgetRect& px, const UIElementRenderState& st,
                        const HE::UUID& mat, float pxScaleY,
                        std::vector<UIRenderObject>& out) const
{
    // Always emitted, even fully transparent: it is the element's own rectangle
    // and therefore the quad the surface style is applied to. Without it a list
    // could not have a border.
    quad(out, px.x, px.y, px.w, px.h, backColor, mat, 0.0f, textureAssetId);

    const float scaleX = px.w / std::max(1.0f, sizeX);
    const float scaleY = px.h / std::max(1.0f, sizeY);
    // Below the header, like everything else that measures from the first row:
    // the highlight quads are the FIFTH place the band shifts, and the one that
    // shows up as a selection marking the row above the one that was clicked.
    const float innerY = px.y + (padding + headerExtent()) * scaleY;
    const float innerH = innerHeight() * scaleY;
    const float rowX   = px.x + padding * scaleX;
    const float rowW   = std::max(0.0f, px.w - 2.0f * padding * scaleX);

    // ── The header band ──────────────────────────────────────────────────────
    // Drawn here and not after the rows: a row scrolled half out of view is cut
    // off below the band by childClipTopInset, so nothing can reach up into it.
    if (headerExtent() > 0.0f && rowW > 0.0f)
    {
        const float hy = px.y + padding * scaleY;
        const float hh = headerExtent() * scaleY;
        if (headerColor.a > 0.0f) quad(out, rowX, hy, rowW, hh, headerColor);

        std::vector<float> hx, hw;
        headerLayout(px, hx, hw);
        const float sizePx = st.fontPx(headerFontSize, pxScaleY);
        for (std::size_t i = 0; i < hx.size(); ++i)
        {
            if (hx[i] >= rowX + rowW) break;                    // clipped away
            const float w = std::min(hw[i], rowX + rowW - hx[i]);
            if (w <= 0.0f) continue;
            emitText(*this, headerLabels[i], { hx[i], hy }, { w, hh },
                     sizePx, headerTextColor, false, out);
            // The seam, drawn only where there is a next column to divide from.
            if (i + 1 < hx.size())
            {
                const float sw = std::max(1.0f, scaleX);
                quad(out, hx[i] + hw[i] - sw * 0.5f, hy, sw, hh,
                     glm::vec4(headerTextColor.r, headerTextColor.g, headerTextColor.b,
                               headerTextColor.a * 0.25f));
            }
            // The sort marker: a stepped wedge of three quads rather than a
            // glyph, because the UI font has no arrows in it.
            if (static_cast<int>(i) == sortColumn)
            {
                const float t  = std::max(2.0f, 3.0f * scaleY);
                const float cy = hy + hh * 0.5f - t * 1.5f;
                const float cx = hx[i] + w - std::max(4.0f, 6.0f * scaleX);
                for (int s = 0; s < 3; ++s)
                {
                    // Ascending points UP: the narrow step is at the top.
                    const int step = sortAscending ? s : 2 - s;
                    const float bw = t * (step + 1);
                    quad(out, cx - bw * 0.5f, cy + s * t, bw, t, headerTextColor);
                }
            }
        }
    }

    // One row's highlight, clipped to the inner rect BY HAND. The element's own
    // quads are not covered by its clipChildren (that governs its children), so
    // a half-scrolled row would otherwise paint over the border.
    auto rowQuad = [&](int item, const glm::vec4& c)
    {
        if (c.a <= 0.001f || item < 0 || item >= itemCount) return;
        const float top = innerY + (item * rowStep() - scrollOffset) * scaleY;
        const float y0  = std::max(top, innerY);
        const float y1  = std::min(top + rowHeight * scaleY, innerY + innerH);
        if (y1 <= y0 || rowW <= 0.0f) return;
        quad(out, rowX, y0, rowW, y1 - y0, c, HE::UUID{},
             roundedR(rowW, y1 - y0, 3.0f));
    };
    for (const int s : selection) rowQuad(s, rowSelectedColor);
    // Hover under selection would be invisible on the picked row, so it goes on
    // top — and is skipped there, because a lighter version of the same row is
    // noise rather than feedback.
    if (hoveredRow >= 0 && !isSelected(hoveredRow)) rowQuad(hoveredRow, rowHoverColor);

    // Same sum as the scroll box's, because it is now literally the same sum.
    UIWidgetRect th;
    if (uiScrollThumbRect(*this, px, th))
        quad(out, th.x, th.y, th.w, th.h, barColor, HE::UUID{}, th.w * 0.5f);
}

// The item count, the offset and the selection are all runtime state: a list
// that reopened pre-scrolled to row 400 of data nobody has loaded yet would be
// showing a picture of the last run.
void UIListView::writeJson(nlohmann::json& j) const
{
    j["rowWidget"] = rowWidget;
    j["rowHeight"] = rowHeight;
    j["padding"] = padding;
    j["spacing"] = spacing;
    j["backColor"] = colJson(backColor);
    j["rowHoverColor"] = colJson(rowHoverColor);
    j["rowSelectedColor"] = colJson(rowSelectedColor);
    j["selectionMode"] = selectionMode;
    j["barWidth"] = barWidth;
    j["barColor"] = colJson(barColor);
    // Not one header key while the header is off, so every list authored before
    // tables existed saves byte-identical. Sort Column and Sort Ascending are
    // NOT among them: they are the owner's, set per run like the item count,
    // and a table that reopened sorted by a column nobody sorted would be
    // showing a picture of the last run.
    if (showHeader)
    {
        j["showHeader"] = true;
        j["headerHeight"] = headerHeight;
        j["headerColor"] = colJson(headerColor);
        j["headerTextColor"] = colJson(headerTextColor);
        j["headerFontSize"] = headerFontSize;
        j["resizableColumns"] = resizableColumns;
        // The widths a person dragged ARE authored the moment they let go, so
        // this one is written — that is the whole reason it is a string.
        j["columnWidths"] = columnWidths;
    }
}
void UIListView::readJson(const nlohmann::json& j)
{
    rowWidget = j.value("rowWidget", rowWidget);
    rowHeight = j.value("rowHeight", rowHeight);
    padding   = j.value("padding", padding);
    spacing   = j.value("spacing", spacing);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    rowHoverColor = colFrom(j.value("rowHoverColor", nlohmann::json()), rowHoverColor);
    rowSelectedColor = colFrom(j.value("rowSelectedColor", nlohmann::json()), rowSelectedColor);
    selectionMode = j.value("selectionMode", selectionMode);
    barWidth = j.value("barWidth", barWidth);
    barColor = colFrom(j.value("barColor", nlohmann::json()), barColor);
    showHeader = j.value("showHeader", false);
    headerHeight = j.value("headerHeight", headerHeight);
    headerColor = colFrom(j.value("headerColor", nlohmann::json()), headerColor);
    headerTextColor = colFrom(j.value("headerTextColor", nlohmann::json()), headerTextColor);
    headerFontSize = j.value("headerFontSize", headerFontSize);
    resizableColumns = j.value("resizableColumns", resizableColumns);
    columnWidths = j.value("columnWidths", std::string());
}

void UIImage::writeJson(nlohmann::json& j) const
{
    j["tint"] = colJson(tint);
    // Only written once sliced, so an image authored before 9-slice existed
    // saves byte-identical.
    if (sliceLeft > 0.0f || sliceTop > 0.0f || sliceRight > 0.0f || sliceBottom > 0.0f)
    {
        j["slice"] = { sliceLeft, sliceTop, sliceRight, sliceBottom };
        j["sliceFillCentre"] = sliceFillCentre;
    }
    // The same bargain: an unflipped image writes neither key.
    if (flipH) j["flipH"] = true;
    if (flipV) j["flipV"] = true;
    if (pixelated) j["pixelated"] = true;
    // Only a sheet writes its numbers, so a plain picture saves as before.
    if (playsSheet())
        j["sheet"] = { sheetColumns, sheetRows, sheetFrames, sheetFps };
}
void UIImage::readJson(const nlohmann::json& j)
{
    tint = colFrom(j.value("tint", nlohmann::json()), tint);
    if (const auto& s = j.value("slice", nlohmann::json::array()); startsWithFourNumbers(s))
    {
        sliceLeft   = s[0].get<float>(); sliceTop    = s[1].get<float>();
        sliceRight  = s[2].get<float>(); sliceBottom = s[3].get<float>();
    }
    sliceFillCentre = j.value("sliceFillCentre", sliceFillCentre);
    flipH = j.value("flipH", false);
    flipV = j.value("flipV", false);
    pixelated = j.value("pixelated", false);
    sheetColumns = 1; sheetRows = 1; sheetFrames = 0; sheetFps = 12.0f;
    if (const auto& s = j.value("sheet", nlohmann::json::array()); startsWithFourNumbers(s))
    {
        sheetColumns = std::clamp(s[0].get<int>(), 1, 64);
        sheetRows    = std::clamp(s[1].get<int>(), 1, 64);
        sheetFrames  = std::max(0, s[2].get<int>());
        sheetFps     = std::max(0.0f, s[3].get<float>());
    }
}

void UIText::writeJson(nlohmann::json& j) const
{ j["text"] = text; j["fontSize"] = fontSize; j["color"] = colJson(color);
  j["wordWrap"] = wordWrap; j["autoSize"] = autoSize;
  // "align" keeps its name and meaning (the horizontal one), so a widget saved
  // before there was a vertical alignment still loads with its text where it was.
  j["align"] = alignH; j["alignV"] = alignV;
  // Only when it is on: a label that never heard of markup saves byte-identically.
  if (richText) j["richText"] = true;
  // …and the same bargain for selecting: an existing label writes neither key,
  // so every .hasset in the tree stays byte for byte what it was.
  if (selectable) { j["selectable"] = true; j["selectionColor"] = colJson(selectionColor); }
  // Each on its own, so a colour picked before the effect is switched on is kept.
  static const UIText d;
  if (textShadow) j["textShadow"] = true;
  if (textShadowOffset != d.textShadowOffset)
      j["textShadowOffset"] = { textShadowOffset.x, textShadowOffset.y };
  if (textShadowColor != d.textShadowColor) j["textShadowColor"] = colJson(textShadowColor);
  if (outlineWidth != d.outlineWidth)       j["outlineWidth"]    = outlineWidth;
  if (outlineColor != d.outlineColor)       j["outlineColor"]    = colJson(outlineColor); }
void UIText::readJson(const nlohmann::json& j)
{ text = j.value("text", text); fontSize = j.value("fontSize", fontSize);
  color = colFrom(j.value("color", nlohmann::json()), color);
  wordWrap = j.value("wordWrap", wordWrap);
  // Widgets authored before auto-size keep their hand-set box: defaulting them
  // to true would resize every existing label on load.
  autoSize = j.value("autoSize", false);
  alignH   = j.value("align", alignH);
  // Absent = middle, which is where text always sat before this existed.
  alignV   = j.value("alignV", alignV);
  // Absent = off, which is the only safe default: a label authored before this
  // may hold a literal '<' that markup would eat.
  richText = j.value("richText", false);
  // Absent = off, like markup: a label nobody marked selectable must not start
  // taking the focus and the presses of whatever it sits on.
  selectable = j.value("selectable", false);
  selectionColor = colFrom(j.value("selectionColor", nlohmann::json()), selectionColor);
  textShadow = j.value("textShadow", false);
  if (const auto o = j.find("textShadowOffset"); o != j.end() && o->is_array() && o->size() == 2 &&
      (*o)[0].is_number() && (*o)[1].is_number())
      textShadowOffset = { (*o)[0].get<float>(), (*o)[1].get<float>() };
  textShadowColor = colFrom(j.value("textShadowColor", nlohmann::json()), textShadowColor);
  outlineWidth = j.value("outlineWidth", 0.0f);
  outlineColor = colFrom(j.value("outlineColor", nlohmann::json()), outlineColor); }

void UIButton::writeJson(nlohmann::json& j) const
{
    // "text"/"fontSize"/"textColor" are deliberately NOT written any more: they
    // are the legacy caption, and their absence is what tells the loader that
    // this button has already been migrated to a Text child.
    j["color"] = colJson(color); j["hoveredColor"] = colJson(hoveredColor);
    j["pressedColor"] = colJson(pressedColor);
}
void UIButton::readJson(const nlohmann::json& j)
{
    color = colFrom(j.value("color", nlohmann::json()), color);
    hoveredColor = colFrom(j.value("hoveredColor", nlohmann::json()), hoveredColor);
    pressedColor = colFrom(j.value("pressedColor", nlohmann::json()), pressedColor);
    // The legacy caption is NOT read into this element — it has nowhere to live
    // here any more. uiWidgetTreeFromJson turns it into a Text child, which it
    // can do and this cannot: an element only ever sees its own object.
}

void UICheckBox::writeJson(nlohmann::json& j) const
{
    j["checked"] = checked; j["label"] = label; j["fontSize"] = fontSize;
    j["boxColor"] = colJson(boxColor); j["checkColor"] = colJson(checkColor);
    j["textColor"] = colJson(textColor);
    if (switchStyle) j["switch"] = true;   // byte-identical for every older file
    if (autoSize)    j["autoSize"] = true; // same rule: only once somebody set it
}
void UICheckBox::readJson(const nlohmann::json& j)
{
    checked = j.value("checked", checked); label = j.value("label", label);
    switchStyle = j.value("switch", switchStyle);
    // Default off, so a checkbox authored before this keeps the size it was
    // given instead of shrinking to its label the first time it is loaded.
    autoSize = j.value("autoSize", false);
    fontSize = j.value("fontSize", fontSize);
    boxColor = colFrom(j.value("boxColor", nlohmann::json()), boxColor);
    checkColor = colFrom(j.value("checkColor", nlohmann::json()), checkColor);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
}

void UISlider::writeJson(nlohmann::json& j) const
{
    j["value"] = value; j["min"] = minValue; j["max"] = maxValue;
    j["trackColor"] = colJson(trackColor); j["fillColor"] = colJson(fillColor);
    j["handleColor"] = colJson(handleColor);
    // Only when set, so a slider authored before these saves what it saved.
    if (step > 0.0f) j["step"] = step;
    if (vertical)    j["vertical"] = true;
    if (range)     { j["range"] = true; j["valueLow"] = low(); }
}
void UISlider::readJson(const nlohmann::json& j)
{
    value = j.value("value", value); minValue = j.value("min", minValue);
    maxValue = j.value("max", maxValue);
    step = std::max(0.0f, j.value("step", 0.0f));
    vertical = j.value("vertical", false);
    range    = j.value("range", false);
    valueLow = j.value("valueLow", 0.0f);
    valueLow = low();
    trackColor = colFrom(j.value("trackColor", nlohmann::json()), trackColor);
    fillColor = colFrom(j.value("fillColor", nlohmann::json()), fillColor);
    handleColor = colFrom(j.value("handleColor", nlohmann::json()), handleColor);
}

void UIProgressBar::writeJson(nlohmann::json& j) const
{
    j["value"] = value; j["backColor"] = colJson(backColor); j["fillColor"] = colJson(fillColor);
    // Only when it is on, so every bar authored before this saves byte for byte
    // what it saved yesterday — the same rule B8's "Transition" follows.
    if (indeterminate) j["indeterminate"] = true;
    if (radial) j["radial"] = true;
    if (startAngle != 0.0f) j["startAngle"] = startAngle;
}
void UIProgressBar::readJson(const nlohmann::json& j)
{
    value = j.value("value", value);
    indeterminate = j.value("indeterminate", indeterminate);
    radial = j.value("radial", false);
    startAngle = j.value("startAngle", 0.0f);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    fillColor = colFrom(j.value("fillColor", nlohmann::json()), fillColor);
}

void UITextInput::writeJson(nlohmann::json& j) const
{
    j["text"] = text; j["placeholder"] = placeholder; j["fontSize"] = fontSize;
    j["backColor"] = colJson(backColor); j["textColor"] = colJson(textColor);
    // Only once used, so a field authored before these existed saves unchanged.
    if (maxLength > 0) j["maxLength"] = maxLength;
    if (password)      j["password"] = true;
    if (!editable)     j["editable"] = false;
    if (!selectable)   j["selectable"] = false;
    if (multiline)     j["multiline"] = true;
    if (wrapText)      j["wrapText"] = true;
    if (selectionColor != glm::vec4(0.25f, 0.45f, 0.80f, 0.75f))
        j["selectionColor"] = colJson(selectionColor);
    // Same rule: written only when set, so every field authored before the
    // filter existed still saves byte-identically.
    if (inputFilter != FilterAny)  j["inputFilter"] = inputFilter;
    if (!allowedChars.empty())     j["allowedChars"] = allowedChars;
    if (clearButton)               j["clearButton"] = true;
    // …and the number field. The step is written along with the switch rather
    // than on its own, because a stepper of 1 and a stepper of 0.25 are two
    // different controls and the file has to say which.
    if (steppers)
    {
        j["steppers"] = true;
        j["step"] = step;
        if (minValue < maxValue) { j["minValue"] = minValue; j["maxValue"] = maxValue; }
    }
}
void UITextInput::readJson(const nlohmann::json& j)
{
    text = j.value("text", text); placeholder = j.value("placeholder", placeholder);
    fontSize = j.value("fontSize", fontSize);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    selectionColor = colFrom(j.value("selectionColor", nlohmann::json()), selectionColor);
    maxLength  = j.value("maxLength", 0);
    password   = j.value("password", false);
    editable   = j.value("editable", true);
    selectable = j.value("selectable", true);
    multiline  = j.value("multiline", false);
    wrapText   = j.value("wrapText", false);
    inputFilter  = j.value("inputFilter", static_cast<int>(FilterAny));
    allowedChars = j.value("allowedChars", std::string());
    clearButton  = j.value("clearButton", false);
    steppers = j.value("steppers", false);
    step     = j.value("step", 1.0f);
    minValue = j.value("minValue", 0.0f);
    maxValue = j.value("maxValue", 0.0f);
    // The authored text decides where the caret starts, not a stale offset.
    caret = selAnchor = text.size();
}

void UIComboBox::writeJson(nlohmann::json& j) const
{
    j["options"] = options; j["selectedIndex"] = selectedIndex; j["fontSize"] = fontSize;
    j["backColor"] = colJson(backColor); j["textColor"] = colJson(textColor);
    j["highlightColor"] = colJson(highlightColor);
    if (autoSize) j["autoSize"] = true;    // only once set, like every other switch here
    if (alignH != 0) j["alignH"] = alignH;
    if (alignV != 1) j["alignV"] = alignV;
}
void UIComboBox::readJson(const nlohmann::json& j)
{
    if (j.contains("options") && j["options"].is_array())
        options = j["options"].get<std::vector<std::string>>();
    selectedIndex = j.value("selectedIndex", selectedIndex);
    autoSize = j.value("autoSize", false);
    alignH = std::clamp(j.value("alignH", 0), 0, 2);
    alignV = std::clamp(j.value("alignV", 1), 0, 2);
    fontSize = j.value("fontSize", fontSize);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    highlightColor = colFrom(j.value("highlightColor", nlohmann::json()), highlightColor);
}

void UIContextMenu::writeJson(nlohmann::json& j) const
{
    j["options"] = options; j["rowHeight"] = rowHeight; j["fontSize"] = fontSize;
    j["backColor"] = colJson(backColor); j["textColor"] = colJson(textColor);
    j["highlightColor"] = colJson(highlightColor);
    if (!openOnRightClick) j["openOnRightClick"] = false;
}
void UIContextMenu::readJson(const nlohmann::json& j)
{
    UIComboBox::readJson(j);
    selectedIndex = -1; autoSize = false;
    rowHeight = j.value("rowHeight", rowHeight);
    openOnRightClick = j.value("openOnRightClick", true);
}

// ── TabBox ───────────────────────────────────────────────────────────────────

bool UITabBox::hidesChild(const UIWidgetTree& tree, const UIElement& child) const
{
    const int idx = uiChildIndexOf(tree, id, child.id);
    if (idx < 0) return false;                 // not one of my children
    // A Tab Box whose activeTab is out of range shows the FIRST page rather
    // than none: an empty-looking container is a mistake that hides itself,
    // and a stray Set Property should not be able to blank the window.
    const int active = activeTab >= 0 && activeTab < uiChildCountOf(tree, id) ? activeTab : 0;
    return idx != active;
}

void UITabBox::tabLayout(const UIWidgetRect& px, float sizePx, float padPx,
                         const std::vector<std::string>& labels, uint64_t fontAtlasKey,
                         std::vector<float>& outX, std::vector<float>& outW)
{
    outX.clear(); outW.clear();
    outX.reserve(labels.size()); outW.reserve(labels.size());
    const HE::BakedUIFont* f = HE::UIFontCache::find(fontAtlasKey);
    HE::UITextLayout opts;
    float cursor = px.x;
    for (const std::string& label : labels)
    {
        const float textW = label.empty() ? 0.0f
            : (f ? HE::measureUIText(*f, label, sizePx, 0.0f, opts)
                 : HE::measureUIText(label, sizePx, 0.0f, opts)).x;
        // A tab is as wide as what it says. All-equal widths look tidy until one
        // page is called "Settings" and another "A", and then the strip is
        // mostly empty.
        const float w = textW + 2.0f * padPx;
        outX.push_back(cursor);
        outW.push_back(w);
        cursor += w;
    }
}

int UITabBox::tabAtPoint(const UIWidgetRect& px, float sizePx, float padPx, float tabH,
                         const std::vector<std::string>& labels, uint64_t fontAtlasKey,
                         float x, float y)
{
    if (y < px.y || y > px.y + tabH) return -1;      // below the strip is the page
    std::vector<float> tx, tw;
    tabLayout(px, sizePx, padPx, labels, fontAtlasKey, tx, tw);
    for (size_t i = 0; i < tx.size(); ++i)
    {
        // Past the element's own right edge is not a tab, however wide the
        // labels added up to — the strip is clipped there, so a click there
        // lands on nothing rather than on a tab nobody can see.
        if (tx[i] >= px.x + px.w) break;
        if (x >= tx[i] && x < tx[i] + tw[i]) return static_cast<int>(i);
    }
    return -1;
}

const UIPropTable& UITabBox::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UITabBox::activeTab>  ({ "Active Tab", UIPropType::Int }),
        uiprop::slot<&UITabBox::tabHeight>  ({ "Tab Height", UIPropType::Float, 12.0f, 200.0f }),
        uiprop::slot<&UITabBox::fontSize>   ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UITabBox::tabPadding> ({ "Tab Padding", UIPropType::Float, 0.0f, 100.0f }),
        uiprop::slot<&UITabBox::stripColor> ({ "Strip Color", UIPropType::Color }),
        uiprop::slot<&UITabBox::tabColor>   ({ "Tab Color", UIPropType::Color }),
        uiprop::slot<&UITabBox::activeColor>({ "Active Tab Color", UIPropType::Color }),
        uiprop::slot<&UITabBox::textColor>  ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UITabBox::pageColor>  ({ "Page Color", UIPropType::Color }),
    };
    return t;
}

void UITabBox::render(const UIWidgetRect& px, const UIElementRenderState& st,
                      const HE::UUID&, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // Only the LABEL takes the reader's text size. The strip stays the height it
    // was authored at, like every other piece of geometry — that is the line
    // between "text is bigger" and "the whole interface is zoomed", and the
    // second one is the display scale, which lives somewhere else.
    const float tabH   = tabHeight * pxScaleY;
    const float sizePx = st.fontPx(fontSize, pxScaleY);
    const float padPx  = tabPadding * pxScaleY;

    // The page area first, behind everything the pages themselves draw.
    if (pageColor.a > 0.0f)
        quad(out, px.x, px.y + tabH, px.w, std::max(0.0f, px.h - tabH), pageColor);
    quad(out, px.x, px.y, px.w, tabH, stripColor);

    std::vector<float> tx, tw;
    tabLayout(px, sizePx, padPx, tabLabels, fontAtlasKey, tx, tw);
    for (size_t i = 0; i < tx.size(); ++i)
    {
        if (tx[i] >= px.x + px.w) break;                       // clipped away
        const float w = std::min(tw[i], px.x + px.w - tx[i]);  // and the last one trimmed
        const bool  on = static_cast<int>(i) == activeTab;
        quad(out, tx[i], px.y, w, tabH, on ? activeColor : tabColor);
        emitText(*this, tabLabels[i], { tx[i] + padPx, px.y }, { w - 2.0f * padPx, tabH },
                 sizePx, textColor, false, out);
    }
}

// ── Carousel ─────────────────────────────────────────────────────────────────

int UICarousel::stepped(int count, int dir) const
{
    if (count < 2) return -1;
    const int to = page(count) + dir;
    if (to >= 0 && to < count) return to;
    return wrap ? (to + count) % count : -1;
}

UICarousel::Parts UICarousel::parts(const UIWidgetRect& px, float scale, int count,
                                    float arrowScale) const
{
    Parts p;
    const float aw = showArrows
        ? std::min(arrowSize * (arrowScale < 0.0f ? scale : arrowScale), px.w * 0.5f) : 0.0f;
    p.dotD = dotSize * scale;
    const float dh = showDots ? std::min(p.dotD * 2.5f, px.h) : 0.0f;
    const float ph = px.h - dh;
    p.prev = { px.x, px.y, aw, ph };
    p.next = { px.x + px.w - aw, px.y, aw, ph };
    p.page = { px.x + aw, px.y, px.w - 2.0f * aw, ph };
    // A dot and the gap after it are as wide as each other, the row centred.
    p.dotStep = p.dotD * 2.0f;
    p.dotX = px.x + (px.w - (static_cast<float>(count) * p.dotStep - p.dotD)) * 0.5f;
    p.dotY = px.y + ph + (dh - p.dotD) * 0.5f;
    return p;
}

int UICarousel::pageAtPoint(const UIWidgetRect& px, float scale, int count, float x, float y) const
{
    const Parts p = parts(px, scale, count);
    auto in = [&](const UIWidgetRect& r)
    { return r.w > 0.0f && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; };
    if (in(p.prev)) return stepped(count, -1);
    if (in(p.next)) return stepped(count, +1);
    if (showDots && y >= p.page.y + p.page.h && y < px.y + px.h)
    {
        // Each dot answers for its own pitch, half a gap either side: a target
        // the size of the dot alone is one nobody hits with a thumb.
        const int i = static_cast<int>(std::floor((x - (p.dotX - p.dotD * 0.5f)) / p.dotStep));
        if (i >= 0 && i < count) return i;
    }
    return -1;
}

const UIPropTable& UICarousel::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UITabBox::activeTab>       ({ "Page", UIPropType::Int }),
        uiprop::slot<&UICarousel::wrap>          ({ "Wrap", UIPropType::Bool }),
        uiprop::slot<&UICarousel::showArrows>    ({ "Show Arrows", UIPropType::Bool }),
        uiprop::slot<&UICarousel::showDots>      ({ "Show Dots", UIPropType::Bool }),
        uiprop::slot<&UICarousel::arrowSize>     ({ "Arrow Size", UIPropType::Float, 8.0f, 200.0f }),
        uiprop::slot<&UICarousel::dotSize>       ({ "Dot Size", UIPropType::Float, 2.0f, 64.0f }),
        uiprop::slot<&UICarousel::arrowColor>    ({ "Arrow Color", UIPropType::Color }),
        uiprop::slot<&UICarousel::dotColor>      ({ "Dot Color", UIPropType::Color }),
        uiprop::slot<&UICarousel::activeDotColor>({ "Active Dot Color", UIPropType::Color }),
        uiprop::slot<&UITabBox::pageColor>       ({ "Page Color", UIPropType::Color }),
    };
    return t;
}

void UICarousel::render(const UIWidgetRect& px, const UIElementRenderState&,
                        const HE::UUID&, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // The page count is the Tab Box's label cache: one entry per page, filled
    // by the layout pass, because render() has no tree to ask.
    const int count = static_cast<int>(tabLabels.size());
    const Parts p = parts(px, pxScaleY, count);
    if (pageColor.a > 0.0f) quad(out, p.page.x, p.page.y, p.page.w, p.page.h, pageColor);

    // A quad cannot be turned, so the arrow is a wedge built of thin upright
    // bars: one at the point, growing to the full height at the open side.
    auto arrow = [&](const UIWidgetRect& r, bool left, bool live)
    {
        if (r.w <= 0.0f) return;
        glm::vec4 c = arrowColor; if (!live) c.a *= 0.25f;
        const float h = std::min(r.w, r.h) * 0.45f, w = h * 0.5f;
        const int   n = std::max(2, static_cast<int>(w));
        const float bw = w / static_cast<float>(n);
        const float cx = r.x + (r.w - w) * 0.5f, cy = r.y + r.h * 0.5f;
        for (int i = 0; i < n; ++i)
        {
            // Bar i of n, counted from the point.
            const float bh = h * static_cast<float>(i + 1) / static_cast<float>(n);
            const float bx = left ? cx + static_cast<float>(i) * bw
                                  : cx + w - static_cast<float>(i + 1) * bw;
            quad(out, bx, cy - bh * 0.5f, bw, bh, c);
        }
    };
    arrow(p.prev, true,  stepped(count, -1) >= 0);
    arrow(p.next, false, stepped(count, +1) >= 0);

    if (showDots)
        for (int i = 0; i < count; ++i)
            quad(out, p.dotX + static_cast<float>(i) * p.dotStep, p.dotY, p.dotD, p.dotD,
                 i == page(count) ? activeDotColor : dotColor, {}, p.dotD * 0.5f);
}

void UICarousel::writeJson(nlohmann::json& j) const
{
    j["page"] = activeTab;
    if (wrap) j["wrap"] = true;
    if (!showArrows) j["arrows"] = false;
    if (!showDots) j["dots"] = false;
    j["arrowSize"] = arrowSize; j["dotSize"] = dotSize;
    j["arrowColor"] = colJson(arrowColor); j["dotColor"] = colJson(dotColor);
    j["activeDotColor"] = colJson(activeDotColor); j["pageColor"] = colJson(pageColor);
}
void UICarousel::readJson(const nlohmann::json& j)
{
    activeTab = j.value("page", 0);
    wrap = j.value("wrap", false);
    showArrows = j.value("arrows", true); showDots = j.value("dots", true);
    arrowSize = j.value("arrowSize", arrowSize); dotSize = j.value("dotSize", dotSize);
    arrowColor = colFrom(j.value("arrowColor", nlohmann::json()), arrowColor);
    dotColor = colFrom(j.value("dotColor", nlohmann::json()), dotColor);
    activeDotColor = colFrom(j.value("activeDotColor", nlohmann::json()), activeDotColor);
    pageColor = colFrom(j.value("pageColor", nlohmann::json()), pageColor);
}

void UITabBox::writeJson(nlohmann::json& j) const
{
    j["activeTab"] = activeTab;
    j["tabHeight"] = tabHeight;
    j["fontSize"]  = fontSize;
    j["tabPadding"] = tabPadding;
    j["stripColor"]  = colJson(stripColor);
    j["tabColor"]    = colJson(tabColor);
    j["activeColor"] = colJson(activeColor);
    j["textColor"]   = colJson(textColor);
    j["pageColor"]   = colJson(pageColor);
}

void UITabBox::readJson(const nlohmann::json& j)
{
    activeTab  = j.value("activeTab", 0);
    tabHeight  = j.value("tabHeight", tabHeight);
    fontSize   = j.value("fontSize", fontSize);
    tabPadding = j.value("tabPadding", tabPadding);
    stripColor  = colFrom(j.value("stripColor", nlohmann::json()), stripColor);
    tabColor    = colFrom(j.value("tabColor", nlohmann::json()), tabColor);
    activeColor = colFrom(j.value("activeColor", nlohmann::json()), activeColor);
    textColor   = colFrom(j.value("textColor", nlohmann::json()), textColor);
    pageColor   = colFrom(j.value("pageColor", nlohmann::json()), pageColor);
}

// ── Splitter ─────────────────────────────────────────────────────────────────

bool UISplitter::hidesChild(const UIWidgetTree& tree, const UIElement& child) const
{
    // Exactly two panes. A third child is not an error worth refusing — the
    // designer would have to stop a drop mid-gesture — but it is not drawn and
    // takes no click, which is what makes it obvious rather than confusing.
    return uiChildIndexOf(tree, id, child.id) >= 2;
}

float UISplitter::clampedRatio(float lengthPx, float dividerScale) const
{
    if (lengthPx <= 0.0f) return 0.5f;
    const float div = std::min(dividerSize * dividerScale, lengthPx);
    const float usable = std::max(0.0f, lengthPx - div);
    if (usable <= 0.0f) return 0.5f;
    float first = ratio * usable;
    // The minimums, in the order that keeps them honest when they cannot both
    // be met: the FIRST pane's minimum is applied first, then the second's, so
    // a splitter too short for both ends up with the second pane at its floor
    // and the first squeezed — one of them has to give, and picking silently
    // would be the worse answer.
    if (first < minFirst) first = minFirst;
    if (usable - first < minSecond) first = usable - minSecond;
    if (first < 0.0f) first = 0.0f;
    if (first > usable) first = usable;
    return first / usable;
}

const UIPropTable& UISplitter::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UISplitter::vertical>   ({ "Vertical", UIPropType::Bool }),
        uiprop::slot<&UISplitter::ratio>      ({ "Ratio", UIPropType::Float, 0.0f, 1.0f }),
        uiprop::slot<&UISplitter::dividerSize>({ "Divider Size", UIPropType::Float, 1.0f, 40.0f }),
        uiprop::slot<&UISplitter::minFirst>   ({ "Min First", UIPropType::Float, 0.0f, 2000.0f }),
        uiprop::slot<&UISplitter::minSecond>  ({ "Min Second", UIPropType::Float, 0.0f, 2000.0f }),
        uiprop::slot<&UISplitter::dividerColor>({ "Divider Color", UIPropType::Color }),
    };
    return t;
}

void UISplitter::render(const UIWidgetRect& px, const UIElementRenderState& st,
                        const HE::UUID&, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    const float len = vertical ? px.h : px.w;
    const float div = std::min(dividerSize * pxScaleY, len);
    const float first = clampedRatio(len, pxScaleY) * std::max(0.0f, len - div);
    // A little brighter while the pointer is on it, so a divider you can grab
    // says so before you try.
    const glm::vec4 c = st.hovered
        ? glm::vec4(glm::min(glm::vec3(dividerColor) + 0.12f, glm::vec3(1.0f)), dividerColor.a)
        : dividerColor;
    if (vertical) quad(out, px.x, px.y + first, px.w, div, c);
    else          quad(out, px.x + first, px.y, div, px.h, c);
}

void UISplitter::writeJson(nlohmann::json& j) const
{
    j["vertical"] = vertical;
    j["ratio"] = ratio;
    j["dividerSize"] = dividerSize;
    j["minFirst"] = minFirst;
    j["minSecond"] = minSecond;
    j["dividerColor"] = colJson(dividerColor);
}

void UISplitter::readJson(const nlohmann::json& j)
{
    vertical = j.value("vertical", false);
    ratio = j.value("ratio", 0.5f);
    dividerSize = j.value("dividerSize", dividerSize);
    minFirst = j.value("minFirst", minFirst);
    minSecond = j.value("minSecond", minSecond);
    dividerColor = colFrom(j.value("dividerColor", nlohmann::json()), dividerColor);
}

// ── Accordion ────────────────────────────────────────────────────────────────

namespace
{
    // Past the last mask bit there is nothing to read, so the section is closed.
    bool isSectionOpen(uint32_t mask, std::size_t section)
    {
        return section < static_cast<std::size_t>(UIAccordion::kMaxSections) &&
               (mask & (1u << static_cast<unsigned>(section))) != 0u;
    }
}

uint32_t UIAccordion::normalizedMask(uint32_t mask, int sections, bool allowMultiple)
{
    const int n = std::clamp(sections, 0, kMaxSections);
    // A shift of 32 on a 32-bit value is undefined, so the full mask is spelled
    // out rather than computed. This is the bug the "33rd section" test exists
    // to catch, and it does not announce itself — it just works on one compiler.
    const uint32_t keep = n >= kMaxSections ? 0xFFFFFFFFu
                                            : ((1u << static_cast<unsigned>(n)) - 1u);
    uint32_t m = mask & keep;
    if (!allowMultiple && m != 0u)
        m &= ~(m - 1u);        // the lowest set bit, and nothing else
    return m;
}

uint32_t UIAccordion::toggledMask(uint32_t mask, int section, int sections,
                                  bool allowMultiple)
{
    if (section < 0 || section >= std::clamp(sections, 0, kMaxSections)) return mask;
    const uint32_t bit = 1u << static_cast<unsigned>(section);
    uint32_t m = normalizedMask(mask, sections, allowMultiple);
    if (m & bit) m &= ~bit;                        // closing is always allowed
    else         m = allowMultiple ? (m | bit) : bit;
    return m;
}

void UIAccordion::sectionLayout(float top, float headerH, float gap,
                                const std::vector<float>& bodyHeights, uint32_t mask,
                                std::vector<Slot>& out)
{
    out.clear();
    out.reserve(bodyHeights.size());
    const float h = std::max(0.0f, headerH);
    float y = top;
    for (std::size_t i = 0; i < bodyHeights.size(); ++i)
    {
        Slot s;
        s.headerY = y;
        y += h;
        s.bodyY = y;
        // Closed past the 32nd, which is also what hidesChild answers for the
        // same child.
        s.bodyH = isSectionOpen(mask, i) ? std::max(0.0f, bodyHeights[i]) : 0.0f;
        y += s.bodyH;
        if (i + 1 < bodyHeights.size()) y += std::max(0.0f, gap);
        out.push_back(s);
    }
}

float UIAccordion::contentHeight(float headerH, float gap,
                                 const std::vector<float>& bodyHeights, uint32_t mask)
{
    std::vector<Slot> slots;
    sectionLayout(0.0f, headerH, gap, bodyHeights, mask, slots);
    if (slots.empty()) return 0.0f;
    return slots.back().bodyY + slots.back().bodyH;
}

int UIAccordion::headerAt(float top, float headerH, float gap,
                          const std::vector<float>& bodyHeights, uint32_t mask, float y)
{
    if (headerH <= 0.0f) return -1;
    std::vector<Slot> slots;
    sectionLayout(top, headerH, gap, bodyHeights, mask, slots);
    for (std::size_t i = 0; i < slots.size(); ++i)
        if (y >= slots[i].headerY && y < slots[i].headerY + headerH)
            return static_cast<int>(i);
    return -1;
}

bool UIAccordion::hidesChild(const UIWidgetTree& tree, const UIElement& child) const
{
    const int idx = uiChildIndexOf(tree, id, child.id);
    if (idx < 0) return false;                 // not one of my children
    return !isSectionOpen(effectiveMask(uiChildCountOf(tree, id)),
                          static_cast<std::size_t>(idx));
}

const UIPropTable& UIAccordion::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIAccordion::expanded>       ({ "Expanded", UIPropType::Int }),
        uiprop::slot<&UIAccordion::allowMultiple>  ({ "Allow Multiple", UIPropType::Bool }),
        uiprop::slot<&UIAccordion::headerHeight>   ({ "Header Height", UIPropType::Float, 8.0f, 200.0f }),
        uiprop::slot<&UIAccordion::fontSize>       ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIAccordion::spacing>        ({ "Spacing", UIPropType::Float, 0.0f, 100.0f }),
        uiprop::slot<&UIAccordion::textIndent>     ({ "Text Indent", UIPropType::Float, 0.0f, 100.0f }),
        uiprop::slot<&UIAccordion::headerColor>    ({ "Header Color", UIPropType::Color }),
        uiprop::slot<&UIAccordion::openHeaderColor>({ "Open Header Color", UIPropType::Color }),
        uiprop::slot<&UIAccordion::textColor>      ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIAccordion::bodyColor>      ({ "Body Color", UIPropType::Color }),
        uiprop::slot<&UIAccordion::barWidth>       ({ "Bar Width", UIPropType::Float, 0.0f, 40.0f }),
        uiprop::slot<&UIAccordion::barColor>       ({ "Bar Color", UIPropType::Color }),
    };
    return t;
}

void UIAccordion::render(const UIWidgetRect& px, const UIElementRenderState& st,
                         const HE::UUID& mat, float pxScaleY,
                         std::vector<UIRenderObject>& out) const
{
    // The element's own rectangle, always emitted so the surface style has a
    // quad to be applied to — the same reason the list view emits its own.
    quad(out, px.x, px.y, px.w, px.h, glm::vec4(0.0f), mat, 0.0f, textureAssetId);

    // ONE factor for everything vertical, and it is the one handed in: canvas
    // units → pixels, an embedded widget's scale already folded into it. The
    // press converts the other way with the same number, which is what keeps a
    // heading clickable where it is drawn on a canvas that scales.
    const float k       = pxScaleY;
    const float headPx  = std::max(0.0f, headerHeight) * k;
    const float gapPx   = std::max(0.0f, spacing) * k;
    const float sizePx  = st.fontPx(fontSize, pxScaleY);
    const float indent  = std::max(0.0f, textIndent) * k;

    std::vector<float> bodies;
    bodies.reserve(sectionBodies.size());
    for (const float h : sectionBodies) bodies.push_back(std::max(0.0f, h) * k);

    std::vector<Slot> slots;
    sectionLayout(px.y - scrollOffset * k, headPx, gapPx, bodies,
                  effectiveMask(static_cast<int>(bodies.size())), slots);

    // Cut by hand at the element's own edges: clipChildren governs the CHILDREN,
    // and these quads are the element's own, so a heading scrolled halfway out
    // would otherwise paint over the border.
    const float top = px.y, bottom = px.y + px.h;
    auto band = [&](float y, float h, const glm::vec4& c, bool rounded)
    {
        if (c.a <= 0.001f || h <= 0.0f || px.w <= 0.0f) return;
        const float y0 = std::max(y, top), y1 = std::min(y + h, bottom);
        if (y1 <= y0) return;
        quad(out, px.x, y0, px.w, y1 - y0, c, HE::UUID{},
             rounded ? roundedR(px.w, y1 - y0, 3.0f) : 0.0f);
    };

    const uint32_t m = effectiveMask(static_cast<int>(bodies.size()));
    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        const bool open = isSectionOpen(m, i);
        band(slots[i].bodyY, slots[i].bodyH, bodyColor, false);
        band(slots[i].headerY, headPx, open ? openHeaderColor : headerColor, true);
        // The label only where the band is actually on screen: a glyph run is
        // not clipped by the band's own trimming above.
        if (i < sectionLabels.size() && headPx > 0.0f &&
            slots[i].headerY + headPx > top && slots[i].headerY < bottom)
            emitText(*this, sectionLabels[i], { px.x + indent, slots[i].headerY },
                     { std::max(0.0f, px.w - 2.0f * indent), headPx },
                     sizePx, textColor, false, out);
    }

    UIWidgetRect th;
    if (uiScrollThumbRect(*this, px, th))
        quad(out, th.x, th.y, th.w, th.h, barColor, HE::UUID{}, th.w * 0.5f);
}

// The offset is runtime state (like the scroll box's), the mask is not: which
// sections an author left open is part of what the widget IS.
void UIAccordion::writeJson(nlohmann::json& j) const
{
    j["expanded"]      = expanded;
    j["allowMultiple"] = allowMultiple;
    j["headerHeight"]  = headerHeight;
    j["fontSize"]      = fontSize;
    j["spacing"]       = spacing;
    j["textIndent"]    = textIndent;
    j["headerColor"]     = colJson(headerColor);
    j["openHeaderColor"] = colJson(openHeaderColor);
    j["textColor"]       = colJson(textColor);
    j["bodyColor"]       = colJson(bodyColor);
    j["barWidth"]        = barWidth;
    j["barColor"]        = colJson(barColor);
}

void UIAccordion::readJson(const nlohmann::json& j)
{
    expanded      = j.value("expanded", expanded);
    allowMultiple = j.value("allowMultiple", allowMultiple);
    headerHeight  = j.value("headerHeight", headerHeight);
    fontSize      = j.value("fontSize", fontSize);
    spacing       = j.value("spacing", spacing);
    textIndent    = j.value("textIndent", textIndent);
    headerColor     = colFrom(j.value("headerColor", nlohmann::json()), headerColor);
    openHeaderColor = colFrom(j.value("openHeaderColor", nlohmann::json()), openHeaderColor);
    textColor       = colFrom(j.value("textColor", nlohmann::json()), textColor);
    bodyColor       = colFrom(j.value("bodyColor", nlohmann::json()), bodyColor);
    barWidth        = j.value("barWidth", barWidth);
    barColor        = colFrom(j.value("barColor", nlohmann::json()), barColor);
}

// ── The Gregorian calendar, and nothing else ─────────────────────────────────

bool uiIsLeapYear(int year)
{
    // The full rule, not the divisible-by-four half of it: 1900 was not a leap
    // year and 2000 was, and a picker that gets February 2100 wrong is a picker
    // that is wrong about a date somebody will type.
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int uiDaysInMonth(int year, int month)
{
    static const int kDays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12) return 30;
    if (month == 2 && uiIsLeapYear(year)) return 29;
    return kDays[month - 1];
}

int uiDayOfWeek(int year, int month, int day)
{
    // Sakamoto's. The table shifts each month's start so that a year counted
    // from March (where the leap day is at the END and stops mattering) can be
    // read off with one division apiece.
    static const int kShift[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 1 || month > 12) return 0;
    int y = year;
    if (month < 3) y -= 1;
    // + 7 * 400 so a negative proleptic year still lands in range; the modulo of
    // a negative number is negative in C++ and that would index off the front.
    y += 2800;
    return (y + y / 4 - y / 100 + y / 400 + kShift[month - 1] + day) % 7;
}

// ── DatePicker ───────────────────────────────────────────────────────────────

std::string UIDatePicker::isoDate() const
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  clampedYear(), clampedMonth(), clampedDay());
    return buf;
}

void UIDatePicker::dateAtCell(int index, int& outYear, int& outMonth, int& outDay) const
{
    const int y = clampedYear(), m = clampedMonth();
    outYear = y; outMonth = m; outDay = 1;
    if (index < 0 || index >= kCells) return;
    // How far this cell is from the 1st. Negative reaches back into the month
    // before, past the length of this one into the month after — which is what
    // makes the grid a continuous calendar rather than a month in a box.
    const int offset = index - firstCell();
    const int n = uiDaysInMonth(y, m);
    if (offset < 0)
    {
        const int pm = m == 1 ? 12 : m - 1;
        const int py = m == 1 ? y - 1 : y;
        outYear = py; outMonth = pm;
        outDay = uiDaysInMonth(py, pm) + offset + 1;
    }
    else if (offset >= n)
    {
        outYear = m == 12 ? y + 1 : y;
        outMonth = m == 12 ? 1 : m + 1;
        outDay = offset - n + 1;
    }
    else outDay = offset + 1;
}

bool UIDatePicker::cellInMonth(int index) const
{
    if (index < 0 || index >= kCells) return false;
    const int offset = index - firstCell();
    return offset >= 0 && offset < uiDaysInMonth(clampedYear(), clampedMonth());
}

int UIDatePicker::selectedCell() const
{
    const int c = firstCell() + clampedDay() - 1;
    return c >= 0 && c < kCells ? c : -1;
}

UIDatePicker::Layout UIDatePicker::layoutIn(const UIWidgetRect& r)
{
    Layout L;
    // Eight rows' worth of height, split 1.25 / 0.75 / 6. Fractions of the rect
    // rather than authored heights: it is one sum for the draw and the hit test
    // and it needs no unit conversion, which is the whole reason a click cannot
    // land on a different day than the one it is over.
    const float unit = r.h / 8.0f;
    L.header   = { r.x, r.y, r.w, unit * 1.25f };
    L.weekdays = { r.x, L.header.y + L.header.h, r.w, unit * 0.75f };
    L.grid     = { r.x, L.weekdays.y + L.weekdays.h, r.w,
                   std::max(0.0f, r.h - L.header.h - L.weekdays.h) };
    L.cellW = r.w / static_cast<float>(kCols);
    L.cellH = L.grid.h / static_cast<float>(kRows);
    // The arrows are square, at the caption's two ends.
    const float a = L.header.h;
    L.prevArrow = { r.x, r.y, a, a };
    L.nextArrow = { r.x + r.w - a, r.y, a, a };
    return L;
}

int UIDatePicker::cellAt(const UIWidgetRect& r, float x, float y)
{
    const Layout L = layoutIn(r);
    if (L.cellW <= 0.0f || L.cellH <= 0.0f) return -1;
    if (x < L.grid.x || x >= L.grid.x + L.grid.w) return -1;
    if (y < L.grid.y || y >= L.grid.y + L.grid.h) return -1;
    const int col = std::clamp(static_cast<int>((x - L.grid.x) / L.cellW), 0, kCols - 1);
    const int row = std::clamp(static_cast<int>((y - L.grid.y) / L.cellH), 0, kRows - 1);
    return row * kCols + col;
}

int UIDatePicker::arrowAt(const UIWidgetRect& r, float x, float y)
{
    const Layout L = layoutIn(r);
    auto in = [&](const UIWidgetRect& q)
    { return x >= q.x && x < q.x + q.w && y >= q.y && y < q.y + q.h; };
    if (in(L.prevArrow)) return -1;
    if (in(L.nextArrow)) return 1;
    return 0;
}

std::string UIDatePicker::caption() const
{
    static const char* kMonths[12] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December" };
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s %d", kMonths[clampedMonth() - 1], clampedYear());
    return buf;
}

const char* UIDatePicker::weekdayInitial(int column, bool mondayFirst)
{
    static const char* kSun[7] = { "S", "M", "T", "W", "T", "F", "S" };
    static const char* kMon[7] = { "M", "T", "W", "T", "F", "S", "S" };
    if (column < 0 || column > 6) return "";
    return mondayFirst ? kMon[column] : kSun[column];
}

void UIDatePicker::addMonths(int delta)
{
    int y = clampedYear(), m = clampedMonth(), d = clampedDay();
    // Months since year 0, so paging across a December needs no special case.
    long long total = static_cast<long long>(y) * 12 + (m - 1) + delta;
    if (total < 0) total = 0;
    y = static_cast<int>(total / 12);
    m = static_cast<int>(total % 12) + 1;
    year = y < 1 ? 1 : (y > 9999 ? 9999 : y);
    month = m;
    // The 31st of a month with 30 days is the 30th, not the 1st of the next —
    // paging forward and back again must not walk the date away from where it
    // started any further than the short month forces.
    const int n = uiDaysInMonth(clampedYear(), clampedMonth());
    day = d > n ? n : d;
}

const UIPropTable& UIDatePicker::propTable() const
{
    static const UIPropTable t = {
        uiprop::slot<&UIDatePicker::year>         ({ "Year", UIPropType::Int }),
        uiprop::slot<&UIDatePicker::month>        ({ "Month", UIPropType::Int }),
        uiprop::slot<&UIDatePicker::day>          ({ "Day", UIPropType::Int }),
        uiprop::slot<&UIDatePicker::mondayFirst>  ({ "Monday First", UIPropType::Bool }),
        uiprop::slot<&UIDatePicker::fontSize>     ({ "FontSize", UIPropType::Float, 6.0f, 72.0f }),
        uiprop::slot<&UIDatePicker::backColor>    ({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UIDatePicker::headerColor>  ({ "Header Color", UIPropType::Color }),
        uiprop::slot<&UIDatePicker::textColor>    ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIDatePicker::mutedColor>   ({ "Muted Color", UIPropType::Color }),
        uiprop::slot<&UIDatePicker::selectedColor>({ "Selected Color", UIPropType::Color }),
        uiprop::slot<&UIDatePicker::hoverColor>   ({ "Hover Color", UIPropType::Color }),
    };
    return t;
}

void UIDatePicker::render(const UIWidgetRect& px, const UIElementRenderState& st,
                          const HE::UUID& mat, float pxScaleY,
                          std::vector<UIRenderObject>& out) const
{
    // The full-rect background FIRST: that is the quad the border, the rounding
    // and the gradient are stamped onto (WidgetManager::extract).
    quad(out, px.x, px.y, px.w, px.h, backColor, mat);

    const Layout L = layoutIn(px);
    const float sizePx = st.fontPx(fontSize, pxScaleY);
    if (headerColor.a > 0.0f)
        quad(out, L.header.x, L.header.y, L.header.w, L.header.h, headerColor);

    emitText(*this, caption(), { L.header.x + L.prevArrow.w, L.header.y },
             { std::max(0.0f, L.header.w - 2.0f * L.prevArrow.w), L.header.h },
             sizePx, textColor, /*centerH=*/true, out);

    // The two arrows, out of the same rows-of-quads triangle the ComboBox uses —
    // a chevron of two turned bars would lose its angle inside a rotated panel
    // (see triangle() above), and a calendar in a tilted card is not a special
    // case anyone should have to think about.
    auto sideArrow = [&](const UIWidgetRect& box, bool pointLeft)
    {
        const float halfH = std::max(2.0f, box.h * 0.17f);
        const int rows = std::clamp(static_cast<int>(std::ceil(halfH * 2.0f)), 3, 32);
        const float step = (halfH * 2.0f) / static_cast<float>(rows);
        const float top  = box.y + box.h * 0.5f - halfH;
        const float depth = halfH * 1.15f;
        const float cx = box.x + box.w * 0.5f;
        for (int i = 0; i < rows; ++i)
        {
            // Distance from the middle row: full depth at the point, nothing at
            // the base, which is a triangle lying on its side.
            const float f = std::abs((static_cast<float>(i) + 0.5f) / rows - 0.5f) * 2.0f;
            const float w = depth * (1.0f - f);
            if (w <= 0.0f) continue;
            const float x = pointLeft ? cx - depth * 0.5f : cx + depth * 0.5f - w;
            const float rh = step + 0.5f;
            quad(out, x, top + step * static_cast<float>(i), w, rh, textColor,
                 HE::UUID{}, roundedR(w, rh, rh * 0.5f));
        }
    };
    sideArrow(L.prevArrow, true);
    sideArrow(L.nextArrow, false);

    // The grid's cells stay centred whatever Text Align says: that one is for
    // the caption, a day number pushed to its cell's edge is only a worse grid.
    HE::UITextLayout cellText;
    cellText.alignH = 1;

    // The weekday strip.
    const float wdSize = sizePx * 0.85f;
    for (int c = 0; c < kCols; ++c)
        emitTextL(*this, weekdayInitial(c, mondayFirst),
                  { L.weekdays.x + L.cellW * static_cast<float>(c), L.weekdays.y },
                  { L.cellW, L.weekdays.h }, wdSize, mutedColor, cellText, out);

    // The days. The highlight goes down first so the number reads on top of it.
    const int sel = selectedCell();
    for (int i = 0; i < kCells; ++i)
    {
        const float cx = L.grid.x + L.cellW * static_cast<float>(i % kCols);
        const float cy = L.grid.y + L.cellH * static_cast<float>(i / kCols);
        if (i == sel && selectedColor.a > 0.0f)
            quad(out, cx, cy, L.cellW, L.cellH, selectedColor, HE::UUID{},
                 roundedR(L.cellW, L.cellH, std::min(L.cellW, L.cellH) * 0.5f));
        else if (i == hoverCell && hoverColor.a > 0.0f)
            quad(out, cx, cy, L.cellW, L.cellH, hoverColor, HE::UUID{},
                 roundedR(L.cellW, L.cellH, std::min(L.cellW, L.cellH) * 0.5f));

        int dy = 0, dm = 0, dd = 0;
        dateAtCell(i, dy, dm, dd);
        char num[4];
        std::snprintf(num, sizeof(num), "%d", dd);
        emitTextL(*this, num, { cx, cy }, { L.cellW, L.cellH }, sizePx,
                  cellInMonth(i) ? textColor : mutedColor, cellText, out);
    }
}

void UIDatePicker::writeJson(nlohmann::json& j) const
{
    j["year"] = year; j["month"] = month; j["day"] = day;
    j["mondayFirst"] = mondayFirst;
    j["fontSize"] = fontSize;
    j["backColor"] = colJson(backColor);
    j["headerColor"] = colJson(headerColor);
    j["textColor"] = colJson(textColor);
    j["mutedColor"] = colJson(mutedColor);
    j["selectedColor"] = colJson(selectedColor);
    j["hoverColor"] = colJson(hoverColor);
}

void UIDatePicker::readJson(const nlohmann::json& j)
{
    year = j.value("year", year); month = j.value("month", month);
    day = j.value("day", day);
    mondayFirst = j.value("mondayFirst", mondayFirst);
    fontSize = j.value("fontSize", fontSize);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    headerColor = colFrom(j.value("headerColor", nlohmann::json()), headerColor);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    mutedColor = colFrom(j.value("mutedColor", nlohmann::json()), mutedColor);
    selectedColor = colFrom(j.value("selectedColor", nlohmann::json()), selectedColor);
    hoverColor = colFrom(j.value("hoverColor", nlohmann::json()), hoverColor);
}

// ── HSV ⇄ RGB ────────────────────────────────────────────────────────────────

glm::vec3 uiHsvToRgb(float hueDeg, float sat, float val)
{
    float h = std::fmod(hueDeg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    const float s = std::clamp(sat, 0.0f, 1.0f);
    const float v = std::clamp(val, 0.0f, 1.0f);
    const float c = v * s;
    const float seg = h / 60.0f;
    const float x = c * (1.0f - std::abs(std::fmod(seg, 2.0f) - 1.0f));
    const float m = v - c;
    float r = 0.0f, g = 0.0f, b = 0.0f;
    switch (static_cast<int>(seg) % 6)
    {
        case 0: r = c; g = x; break;
        case 1: r = x; g = c; break;
        case 2: g = c; b = x; break;
        case 3: g = x; b = c; break;
        case 4: r = x; b = c; break;
        default: r = c; b = x; break;
    }
    return { r + m, g + m, b + m };
}

void uiRgbToHsv(const glm::vec3& rgb, float& hueDeg, float& sat, float& val)
{
    const float r = std::clamp(rgb.r, 0.0f, 1.0f);
    const float g = std::clamp(rgb.g, 0.0f, 1.0f);
    const float b = std::clamp(rgb.b, 0.0f, 1.0f);
    const float mx = std::max(r, std::max(g, b));
    const float mn = std::min(r, std::min(g, b));
    const float d = mx - mn;
    val = mx;
    sat = mx > 0.0f ? d / mx : 0.0f;
    // A grey has no hue to report, and answering 0 (red) would be a lie the
    // caller cannot tell from an answer. UIColorPicker::hueOf is the one place
    // that knows what to do about it.
    if (d <= 0.0f) { hueDeg = 0.0f; return; }
    float h;
    if (mx == r)      h = 60.0f * std::fmod((g - b) / d, 6.0f);
    else if (mx == g) h = 60.0f * ((b - r) / d + 2.0f);
    else              h = 60.0f * ((r - g) / d + 4.0f);
    if (h < 0.0f) h += 360.0f;
    hueDeg = h;
}

// ── ColorPicker ──────────────────────────────────────────────────────────────

float UIColorPicker::saturationOf() const
{
    float h = 0.0f, s = 0.0f, v = 0.0f;
    uiRgbToHsv(glm::vec3(color), h, s, v);
    return s;
}

float UIColorPicker::valueOf() const
{
    float h = 0.0f, s = 0.0f, v = 0.0f;
    uiRgbToHsv(glm::vec3(color), h, s, v);
    return v;
}

float UIColorPicker::hueOf() const
{
    float h = 0.0f, s = 0.0f, v = 0.0f;
    uiRgbToHsv(glm::vec3(color), h, s, v);
    // Below that, the colour genuinely has no hue and `hue` is the memory of
    // the one the drag came from. The threshold is not zero because a colour
    // that came back out of eight bits per channel is never exactly grey.
    return s > 0.001f ? h : hue;
}

void UIColorPicker::setHsv(float hueDeg, float sat, float val)
{
    float h = std::fmod(hueDeg, 360.0f);
    if (h < 0.0f) h += 360.0f;
    hue = h;
    const glm::vec3 rgb = uiHsvToRgb(h, sat, val);
    color = glm::vec4(rgb, color.a);
}

void UIColorPicker::setColor(const glm::vec4& c)
{
    color = c;
    float h = 0.0f, s = 0.0f, v = 0.0f;
    uiRgbToHsv(glm::vec3(c), h, s, v);
    // Only when the colour HAS a hue: writing grey must not throw away the hue
    // the strip is standing on, or the next drag of the value would come back
    // as red instead of as the colour it was.
    if (s > 0.001f) hue = h;
}

UIColorPicker::Parts UIColorPicker::partsIn(const UIWidgetRect& r, float barPx,
                                            float gapPx, bool withAlpha)
{
    Parts p;
    p.hasAlpha = withAlpha;
    const float bar = std::max(1.0f, barPx);
    const float gap = std::max(0.0f, gapPx);
    const int   bars = withAlpha ? 2 : 1;
    // The strips take what they need from the right and the field takes the
    // rest, floored at a pixel: a picker squeezed narrower than its own strips
    // is a picker with no field, not one with a negative one.
    const float used = static_cast<float>(bars) * (bar + gap);
    const float svW  = std::max(1.0f, r.w - used);
    p.sv = { r.x, r.y, svW, r.h };
    p.hue = { r.x + svW + gap, r.y, bar, r.h };
    if (withAlpha) p.alpha = { p.hue.x + bar + gap, r.y, bar, r.h };
    return p;
}

namespace
{
    // A quad that fades from one colour to another along `angleDeg` (clockwise
    // from "down", the same convention the authored gradient uses). The alpha
    // travels with it, which is what makes the value overlay one quad.
    void gradQuad(std::vector<UIRenderObject>& out, const UIWidgetRect& r,
                  const glm::vec4& from, const glm::vec4& to, float angleDeg)
    {
        UIRenderObject ro;
        ro.position = { r.x, r.y };
        ro.size     = { r.w, r.h };
        ro.color    = from;
        ro.gradient = true;
        ro.gradientColor = to;
        ro.gradientAngleDeg = angleDeg;
        out.push_back(std::move(ro));
    }

    // The marker every picker draws: a ring, which is an empty quad with a
    // border on it. Two of them, light over dark, so it stays visible on both
    // ends of the field it is standing on.
    void ring(std::vector<UIRenderObject>& out, float cx, float cy, float radius)
    {
        for (int i = 0; i < 2; ++i)
        {
            const float rr = radius + static_cast<float>(i);
            UIRenderObject ro;
            ro.position = { cx - rr, cy - rr };
            ro.size     = { rr * 2.0f, rr * 2.0f };
            ro.color    = glm::vec4(0.0f);           // the fill shows what is under it
            ro.cornerRadius = glm::vec4(rr);
            ro.borderWidth  = 1.0f;
            ro.borderColor  = i == 0 ? glm::vec4(0.0f, 0.0f, 0.0f, 0.65f)
                                     : glm::vec4(1.0f, 1.0f, 1.0f, 0.9f);
            out.push_back(std::move(ro));
        }
    }
}

const UIPropTable& UIColorPicker::propTable() const
{
    static const UIPropTable t = {
        // Custom rather than a plain slot on `color`, for one reason: writing a
        // colour has to keep `hue` in step, or a script that sets grey costs
        // the strip its position. The GETTER hands the stored colour back
        // verbatim, so the round trip is exact.
        uiprop::custom({ "Color", UIPropType::Color },
            [](const UIElement& e) {
                return UIPropValue::ofColor(static_cast<const UIColorPicker&>(e).color); },
            [](UIElement& e, const UIPropValue& v) {
                static_cast<UIColorPicker&>(e).setColor(v.col); }),
        uiprop::slot<&UIColorPicker::showAlpha>({ "Show Alpha", UIPropType::Bool }),
        uiprop::slot<&UIColorPicker::barWidth> ({ "Bar Width", UIPropType::Float, 4.0f, 80.0f }),
        uiprop::slot<&UIColorPicker::gap>      ({ "Gap", UIPropType::Float, 0.0f, 40.0f }),
        uiprop::slot<&UIColorPicker::backColor>({ "Back Color", UIPropType::Color }),
    };
    return t;
}

void UIColorPicker::render(const UIWidgetRect& px, const UIElementRenderState&,
                           const HE::UUID& mat, float pxScaleY,
                           std::vector<UIRenderObject>& out) const
{
    quad(out, px.x, px.y, px.w, px.h, backColor, mat);

    // The strips are lengths across the element, so they take the same factor
    // the font does — one number, because a strip that is wide on one axis and
    // narrow on the other is not a strip anybody authored.
    const Parts p = partsIn(px, barWidth * pxScaleY, gap * pxScaleY, showAlpha);
    const float h = hueOf();
    const glm::vec3 pure = uiHsvToRgb(h, 1.0f, 1.0f);

    // ── The saturation/value field, in two quads and exactly ────────────────
    // White → the pure hue, left to right, IS HSV at V = 1; black laid over it
    // at alpha 1 - V is the multiply by V. See the class comment.
    gradQuad(out, p.sv, glm::vec4(1.0f), glm::vec4(pure, 1.0f), 90.0f);
    gradQuad(out, p.sv, glm::vec4(0.0f, 0.0f, 0.0f, 0.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f), 0.0f);

    // ── The hue strip, in six ───────────────────────────────────────────────
    // One quad per 60° segment, because that is exactly how far the wheel runs
    // straight in RGB. Seven stops, six gaps.
    const float segH = p.hue.h / 6.0f;
    for (int i = 0; i < 6; ++i)
    {
        const glm::vec3 a = uiHsvToRgb(static_cast<float>(i) * 60.0f, 1.0f, 1.0f);
        const glm::vec3 b = uiHsvToRgb(static_cast<float>(i + 1) * 60.0f, 1.0f, 1.0f);
        // Half a pixel of overlap so no seam shows between the segments.
        const UIWidgetRect seg{ p.hue.x, p.hue.y + segH * static_cast<float>(i),
                                p.hue.w, segH + 0.5f };
        gradQuad(out, seg, glm::vec4(a, 1.0f), glm::vec4(b, 1.0f), 0.0f);
    }

    if (p.hasAlpha)
    {
        // A light backing so the transparent end is something rather than the
        // panel behind it, then the colour fading out over it, top to bottom.
        quad(out, p.alpha.x, p.alpha.y, p.alpha.w, p.alpha.h,
             glm::vec4(0.72f, 0.72f, 0.72f, 1.0f));
        gradQuad(out, p.alpha, glm::vec4(glm::vec3(color), 1.0f),
                 glm::vec4(glm::vec3(color), 0.0f), 0.0f);
    }

    // ── The three markers ───────────────────────────────────────────────────
    const float s = saturationOf(), v = valueOf();
    const float mr = std::max(3.0f, std::min(p.hue.w, p.sv.h) * 0.22f);
    ring(out, p.sv.x + p.sv.w * s, p.sv.y + p.sv.h * (1.0f - v), mr);
    ring(out, p.hue.x + p.hue.w * 0.5f, p.hue.y + p.hue.h * (h / 360.0f), p.hue.w * 0.42f);
    if (p.hasAlpha)
        ring(out, p.alpha.x + p.alpha.w * 0.5f,
             p.alpha.y + p.alpha.h * (1.0f - std::clamp(color.a, 0.0f, 1.0f)),
             p.alpha.w * 0.42f);
}

void UIColorPicker::writeJson(nlohmann::json& j) const
{
    j["color"] = colJson(color);
    // The remembered hue travels with the file, or reopening a widget whose
    // colour is grey would put the strip back on red.
    j["hue"] = hue;
    j["showAlpha"] = showAlpha;
    j["barWidth"] = barWidth;
    j["gap"] = gap;
    j["backColor"] = colJson(backColor);
}

void UIColorPicker::readJson(const nlohmann::json& j)
{
    color = colFrom(j.value("color", nlohmann::json()), color);
    hue = j.value("hue", hue);
    showAlpha = j.value("showAlpha", showAlpha);
    barWidth = j.value("barWidth", barWidth);
    gap = j.value("gap", gap);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
}

// ── RadioButton ──────────────────────────────────────────────────────────────

const UIPropTable& UIRadioButton::propTable() const
{
    // The CheckBox's names for the CheckBox's things, so a style, a theme role
    // or a graph written against one carries over to the other; "Group" is the
    // one row a checkbox does not have.
    static const UIPropTable t = {
        uiprop::slot<&UIRadioButton::checked>   ({ "Checked", UIPropType::Bool }),
        uiprop::slot<&UIRadioButton::label>     ({ "Label", UIPropType::String }),
        uiprop::slot<&UIRadioButton::group>     ({ "Group", UIPropType::String }),
        uiprop::slot<&UIRadioButton::fontSize>  ({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UIRadioButton::boxColor>  ({ "Box Color", UIPropType::Color }),
        uiprop::slot<&UIRadioButton::checkColor>({ "Check Color", UIPropType::Color }),
        uiprop::slot<&UIRadioButton::textColor> ({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UIRadioButton::autoSize>  ({ "AutoSize", UIPropType::Bool }),
    };
    return t;
}

void UIRadioButton::applyAutoSize(float resolvedWidth, float fontScale)
{
    (void)resolvedWidth;
    const int axes = autoSizedAxes();
    if (axes == 0) return;
    // The checkbox's sum, because the row IS the checkbox's row with a circle
    // in it (labelledRowSize).
    const float fs = fontSize * fontScale;
    const glm::vec2 size = labelledRowSize(metricsFor(fs, 0.0f), label, fontAtlasKey, fs);
    if (axes & kAxisX) sizeX = size.x;
    if (axes & kAxisY) sizeY = size.y;
}

void UIRadioButton::render(const UIWidgetRect& px, const UIElementRenderState& st,
                           const HE::UUID& mat, float pxScaleY, std::vector<UIRenderObject>& out) const
{
    // A ring with a dot in it: the box drawn fully round, and the mark drawn
    // fully round inside it. Round is the whole picture — a square radio button
    // is a checkbox, and a person reading a form tells the two apart by shape
    // before they read a single label.
    const UICheckBox::BoxMetrics m = metricsFor(st.fontPx(fontSize, pxScaleY), px.h);
    const float box = m.box;
    const float by  = px.y + (px.h - box) * 0.5f;
    const glm::vec4 bcHover = glm::vec4(glm::vec3(boxColor) * 1.3f, boxColor.a);
    const glm::vec4 bc = glm::mix(boxColor, bcHover, st.hoverAmount());
    quad(out, px.x, by, box, box, bc, mat, box * 0.5f);
    if (checked)
    {
        // A dot rather than a filled circle: the ring stays visible around it,
        // which is what says "one of a set" rather than "a coloured circle".
        const float inset = box * 0.28f;
        const float dot   = box - 2.0f * inset;
        quad(out, px.x + inset, by + inset, dot, dot, checkColor, partMaterial("Mark"), dot * 0.5f);
    }
    const float lx = px.x + m.ctrl + m.gap;
    emitText(*this, label, { lx, px.y }, { px.w - m.ctrl - m.gap, px.h },
             st.fontPx(fontSize, pxScaleY), textColor, /*centerH=*/false, out);
}

void UIRadioButton::writeJson(nlohmann::json& j) const
{
    j["checked"] = checked; j["label"] = label; j["fontSize"] = fontSize;
    j["boxColor"] = colJson(boxColor); j["checkColor"] = colJson(checkColor);
    j["textColor"] = colJson(textColor);
    if (!group.empty()) j["group"] = group;
    if (autoSize)       j["autoSize"] = true;
}
void UIRadioButton::readJson(const nlohmann::json& j)
{
    checked  = j.value("checked", checked); label = j.value("label", label);
    group    = j.value("group", std::string());
    autoSize = j.value("autoSize", false);
    fontSize = j.value("fontSize", fontSize);
    boxColor   = colFrom(j.value("boxColor", nlohmann::json()), boxColor);
    checkColor = colFrom(j.value("checkColor", nlohmann::json()), checkColor);
    textColor  = colFrom(j.value("textColor", nlohmann::json()), textColor);
}

// ── TreeView ─────────────────────────────────────────────────────────────────

namespace
{
    // "2,5" ⇄ {2, 5}. The same shape Column Widths uses, for the same reason.
    std::vector<int> parseIntList(const std::string& s)
    {
        std::vector<int> out;
        std::size_t i = 0;
        while (i < s.size())
        {
            while (i < s.size() && (s[i] == ',' || s[i] == ' ')) ++i;
            if (i >= s.size()) break;
            char* end = nullptr;
            const long v = std::strtol(s.c_str() + i, &end, 10);
            const std::size_t used = static_cast<std::size_t>(end - (s.c_str() + i));
            if (used == 0) { ++i; continue; }   // not a number: skip the character
            out.push_back(static_cast<int>(v));
            i += used;
        }
        return out;
    }
    std::string formatIntList(const std::vector<int>& v)
    {
        std::string s;
        for (std::size_t i = 0; i < v.size(); ++i)
        {
            if (i) s += ',';
            s += std::to_string(v[i]);
        }
        return s;
    }
}

const std::vector<UITreeView::Node>& UITreeView::nodes() const
{
    if (m_parsedValid && m_parsedFor == items) return m_nodes;
    m_parsedFor   = items;
    m_parsedValid = true;
    m_nodes.clear();

    // One node per line. A tab is one level, two spaces are one level, and a
    // single stray space is swallowed rather than counted — "  x" and " x" are
    // both what somebody meant by "indented once", and a reader that split
    // hairs there would turn a typo into a missing row.
    std::vector<int> lastAtDepth;   // node index of the most recent node at each depth
    std::size_t pos = 0;
    while (pos <= items.size())
    {
        const std::size_t nl = items.find('\n', pos);
        std::string line = items.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? items.size() + 1 : nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        int depth = 0;
        std::size_t k = 0;
        while (k < line.size())
        {
            if (line[k] == '\t') { ++depth; ++k; }
            else if (line[k] == ' ' && k + 1 < line.size() && line[k + 1] == ' ') { ++depth; k += 2; }
            else if (line[k] == ' ') { ++k; }
            else break;
        }
        const std::string label = line.substr(k);
        if (label.empty()) continue;   // a blank line is nothing, not a nameless node

        // A child needs a parent: the depth can grow by one at most, from the
        // line above. The first line is a root whatever it says.
        const int maxDepth = m_nodes.empty() ? 0 : m_nodes.back().depth + 1;
        if (depth > maxDepth) depth = maxDepth;

        Node n;
        n.label  = label;
        n.depth  = depth;
        n.parent = depth > 0 ? lastAtDepth[static_cast<std::size_t>(depth - 1)] : -1;
        if (n.parent >= 0) m_nodes[static_cast<std::size_t>(n.parent)].hasChildren = true;
        lastAtDepth.resize(static_cast<std::size_t>(depth) + 1);
        lastAtDepth[static_cast<std::size_t>(depth)] = static_cast<int>(m_nodes.size());
        m_nodes.push_back(std::move(n));
    }
    return m_nodes;
}

bool UITreeView::isCollapsed(int node) const
{
    if (node < 0) return false;
    for (const int c : parseIntList(collapsed)) if (c == node) return true;
    return false;
}

bool UITreeView::setCollapsed(int node, bool on)
{
    const std::vector<Node>& ns = nodes();
    if (node < 0 || node >= static_cast<int>(ns.size())) return false;
    if (on && !ns[static_cast<std::size_t>(node)].hasChildren) return false;
    std::vector<int> list = parseIntList(collapsed);
    const auto it = std::find(list.begin(), list.end(), node);
    if (on == (it != list.end())) return false;
    if (on) { list.push_back(node); std::sort(list.begin(), list.end()); }
    else     list.erase(it);
    collapsed = formatIntList(list);
    return true;
}

std::vector<int> UITreeView::visibleRows() const
{
    const std::vector<Node>& ns = nodes();
    const std::vector<int> folded = parseIntList(collapsed);
    std::vector<int> rows;
    rows.reserve(ns.size());
    // A node shows when every ancestor is open. Walking in order, "is my parent
    // hidden or folded" is one lookup per node, because the parent was decided
    // before its children were reached.
    std::vector<char> hidden(ns.size(), 0);
    for (std::size_t i = 0; i < ns.size(); ++i)
    {
        const Node& n = ns[i];
        if (n.parent >= 0)
        {
            const std::size_t p = static_cast<std::size_t>(n.parent);
            hidden[i] = hidden[p] ||
                std::find(folded.begin(), folded.end(), n.parent) != folded.end();
        }
        if (!hidden[i]) rows.push_back(static_cast<int>(i));
    }
    return rows;
}

bool UITreeView::scrollToRow(int row)
{
    if (row < 0 || row >= static_cast<int>(visibleRows().size())) return false;
    const float top    = row * rowHeight;
    const float bottom = top + rowHeight;
    const float before = scrollOffset;
    if (top < scrollOffset)                         scrollOffset = top;
    else if (bottom > scrollOffset + innerHeight()) scrollOffset = bottom - innerHeight();
    scrollOffset = std::clamp(scrollOffset, 0.0f, maxScroll());
    return scrollOffset != before;
}

UITreeView::Arrow UITreeView::arrowIn(float rowX, float rowY, float rowH, float indentPx, int depth)
{
    Arrow a;
    a.size = std::max(4.0f, std::min(indentPx, rowH) * 0.45f);
    a.cx   = rowX + indentPx * depth + indentPx * 0.5f;
    a.cy   = rowY + rowH * 0.5f;
    return a;
}

const UIPropTable& UITreeView::propTable() const
{
    static const UIPropTable t = {
        // Authored over several lines, which is the whole reading of the text.
        uiprop::slot<&UITreeView::items>({ "Items", UIPropType::String, 0.0f, 0.0f, /*multiline=*/true }),
        uiprop::slot<&UITreeView::rowHeight>({ "Row Height", UIPropType::Float, 1.0f, 2000.0f }),
        uiprop::slot<&UITreeView::indent>({ "Indent", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UITreeView::padding>({ "Padding", UIPropType::Float, 0.0f, 200.0f }),
        uiprop::slot<&UITreeView::fontSize>({ "FontSize", UIPropType::Float, 4.0f, 200.0f }),
        uiprop::slot<&UITreeView::backColor>({ "Back Color", UIPropType::Color }),
        uiprop::slot<&UITreeView::textColor>({ "Text Color", UIPropType::Color }),
        uiprop::slot<&UITreeView::rowHoverColor>({ "Row Hover Color", UIPropType::Color }),
        uiprop::slot<&UITreeView::rowSelectedColor>({ "Row Selected Color", UIPropType::Color }),
        uiprop::slot<&UITreeView::arrowColor>({ "Arrow Color", UIPropType::Color }),
        uiprop::slot<&UITreeView::barWidth>({ "Bar Width", UIPropType::Float, 0.0f, 40.0f }),
        uiprop::slot<&UITreeView::barColor>({ "Bar Color", UIPropType::Color }),
        // The two pieces of state a graph reads and writes by name. "Selected"
        // is a NODE index, never a row: rows move when something folds, nodes
        // do not. Both plain field slots, and deliberately: a selection past
        // the end simply highlights nothing, and a folded leaf is ignored by
        // visibleRows, so there is no housekeeping a setter would have to do.
        uiprop::slot<&UITreeView::selected>({ "Selected", UIPropType::Int, -1.0f, 1.0e9f }),
        uiprop::slot<&UITreeView::collapsed>({ "Collapsed", UIPropType::String }),
    };
    return t;
}

void UITreeView::render(const UIWidgetRect& px, const UIElementRenderState& st,
                        const HE::UUID& mat, float pxScaleY,
                        std::vector<UIRenderObject>& out) const
{
    // The surface first, always: it is the quad the border and rounding go on.
    quad(out, px.x, px.y, px.w, px.h, backColor, mat, 0.0f, textureAssetId);

    // ONE factor for both axes — the one the manager hands over, which turns
    // this element's units into pixels with any embedded widget's scale folded
    // in. Not px.w / sizeX: on a stretched anchor sizeX is a negative inset and
    // says nothing about how wide the element is. The manager's hit test
    // divides by the same factor (see treeLocalPoint), so the arrow is grabbed
    // where it is drawn even under a non-uniform Stretch canvas.
    const float scaleX = pxScaleY;
    const float scaleY = pxScaleY;
    const float innerY = px.y + padding * scaleY;
    const float innerH = std::max(0.0f, px.h - 2.0f * padding * scaleY);
    const float rowX   = px.x + padding * scaleX;
    const float rowW   = std::max(0.0f, px.w - 2.0f * padding * scaleX - barWidth * scaleX);
    const float rowH   = rowHeight * scaleY;
    const float indPx  = indent * scaleX;
    if (rowW <= 0.0f || rowH <= 0.0f || innerH <= 0.0f) return;

    const std::vector<Node>& ns = nodes();
    const std::vector<int> rows = visibleRows();
    const std::vector<int> folded = parseIntList(collapsed);
    const float sizePx = st.fontPx(fontSize, pxScaleY);

    // Only the rows that touch the view, clipped BY HAND at the top and the
    // bottom — the element's own quads are not covered by its clipChildren,
    // exactly as the list's highlights are not.
    const int first = std::max(0, static_cast<int>(scrollOffset / rowHeight));
    for (int r = first; r < static_cast<int>(rows.size()); ++r)
    {
        const float top = innerY + (r * rowHeight - scrollOffset) * scaleY;
        if (top >= innerY + innerH) break;
        const float y0 = std::max(top, innerY);
        const float y1 = std::min(top + rowH, innerY + innerH);
        if (y1 <= y0) continue;
        const int   ni = rows[static_cast<std::size_t>(r)];
        const Node& n  = ns[static_cast<std::size_t>(ni)];

        if (ni == selected && rowSelectedColor.a > 0.001f)
            quad(out, rowX, y0, rowW, y1 - y0, rowSelectedColor, HE::UUID{}, roundedR(rowW, y1 - y0, 3.0f));
        else if (r == hoveredRow && rowHoverColor.a > 0.001f)
            quad(out, rowX, y0, rowW, y1 - y0, rowHoverColor, HE::UUID{}, roundedR(rowW, y1 - y0, 3.0f));

        // A row cut off at the top or the bottom draws no text and no arrow:
        // glyphs are not clipped by hand, and half a line hanging over the
        // border is worse than a row that appears whole one scroll step later.
        if (y0 != top || y1 != top + rowH) continue;

        if (n.hasChildren)
        {
            const Arrow a = arrowIn(rowX, top, rowH, indPx, n.depth);
            const bool open = std::find(folded.begin(), folded.end(), ni) == folded.end();
            if (open)
            {
                // Open points DOWN: the combo's triangle, which already knows
                // how to be a triangle out of quads.
                HE::UIComboBox::Arrow ca;
                ca.cx = a.cx; ca.cy = a.cy; ca.halfW = a.size * 0.5f; ca.height = a.size * 0.6f;
                triangle(out, ca, arrowColor, /*pointUp=*/false);
            }
            else
            {
                // Closed points RIGHT. The same staircase, turned: columns of
                // decreasing height from the left edge to the point.
                const int cols = std::clamp(static_cast<int>(std::ceil(a.size * 0.6f)), 3, 32);
                const float step = a.size * 0.6f / static_cast<float>(cols);
                const float left = a.cx - a.size * 0.3f;
                for (int i = 0; i < cols; ++i)
                {
                    const float t = 1.0f - static_cast<float>(i) / cols;
                    const float h = a.size * t;
                    const float cw = step + 0.5f;
                    quad(out, left + step * static_cast<float>(i), a.cy - h * 0.5f,
                         cw, h, arrowColor, HE::UUID{}, roundedR(cw, h, cw * 0.5f));
                }
            }
        }
        const float tx = rowX + indPx * (n.depth + 1);
        emitText(*this, n.label, { tx, top }, { std::max(0.0f, rowX + rowW - tx), rowH },
                 sizePx, textColor, /*centerH=*/false, out);
    }

    UIWidgetRect th;
    if (uiScrollThumbRect(*this, px, th))
        quad(out, th.x, th.y, th.w, th.h, barColor, HE::UUID{}, th.w * 0.5f);
}

// The selection, the folds and the offset are runtime state, like the list's:
// what somebody had open is theirs, not the widget's.
void UITreeView::writeJson(nlohmann::json& j) const
{
    j["items"] = items;
    j["rowHeight"] = rowHeight;
    j["indent"] = indent;
    j["padding"] = padding;
    j["fontSize"] = fontSize;
    j["backColor"] = colJson(backColor);
    j["textColor"] = colJson(textColor);
    j["rowHoverColor"] = colJson(rowHoverColor);
    j["rowSelectedColor"] = colJson(rowSelectedColor);
    j["arrowColor"] = colJson(arrowColor);
    j["barWidth"] = barWidth;
    j["barColor"] = colJson(barColor);
}
void UITreeView::readJson(const nlohmann::json& j)
{
    items = j.value("items", items);
    rowHeight = j.value("rowHeight", rowHeight);
    indent = j.value("indent", indent);
    padding = j.value("padding", padding);
    fontSize = j.value("fontSize", fontSize);
    backColor = colFrom(j.value("backColor", nlohmann::json()), backColor);
    textColor = colFrom(j.value("textColor", nlohmann::json()), textColor);
    rowHoverColor = colFrom(j.value("rowHoverColor", nlohmann::json()), rowHoverColor);
    rowSelectedColor = colFrom(j.value("rowSelectedColor", nlohmann::json()), rowSelectedColor);
    arrowColor = colFrom(j.value("arrowColor", nlohmann::json()), arrowColor);
    barWidth = j.value("barWidth", barWidth);
    barColor = colFrom(j.value("barColor", nlohmann::json()), barColor);
}

// ── NamedSlot ────────────────────────────────────────────────────────────────

const UIPropTable& UINamedSlot::propTable() const
{
    // Nothing of its own: its NAME is its one property, and that is the base
    // "Name" row every element already has.
    static const UIPropTable t = {};
    return t;
}

bool UINamedSlot::hidesChild(const UIWidgetTree&, const UIElement& child) const
{
    // Once the page has put something in, the component's own default content
    // steps aside. The graft renumbers the component's elements ABOVE the
    // host's, so "one of mine" is "an id at or past the floor"; the page's
    // children keep their host ids, below it.
    return filled && child.id >= ownIdFloor;
}

} // namespace HE
