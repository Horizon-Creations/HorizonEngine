#pragma once
// Engine::UI::Widget: the logic class of a widget asset (UI.md "Classes"). Its
// events name the element that sent them (WidgetElement).
#include <Engine/Scripting/Object.h>
#include <string>

namespace Engine::UI {

// One element of the widget (a button, a slider, a list…), as an event hands it over.
class WidgetElement
{
public:
    constexpr WidgetElement() = default;
    constexpr explicit WidgetElement(int index) : m_index(index) {}
    // Its index in the widget's tree (0 = the widget itself).
    constexpr int index() const { return m_index; }
    constexpr bool operator==(const WidgetElement& o) const { return m_index == o.m_index; }

private:
    int m_index = 0;
};

class Widget : public Scripting::Object
{
public:
    static constexpr const char* kEngineBase = "Widget";

    // Before ANY Construct of the widget family (host and embeds).
    virtual void onPreConstruct() {}
    virtual void onClicked(WidgetElement element)   { (void)element; }
    virtual void onPressed(WidgetElement element)   { (void)element; }
    virtual void onReleased(WidgetElement element)  { (void)element; }
    virtual void onHoverEnter(WidgetElement element) { (void)element; }
    virtual void onHoverExit(WidgetElement element)  { (void)element; }
    virtual void onFocused(WidgetElement element)   { (void)element; }
    virtual void onUnfocused(WidgetElement element) { (void)element; }
    virtual void onTextChanged(WidgetElement element, const std::string& text)   { (void)element; (void)text; }
    virtual void onTextCommitted(WidgetElement element, const std::string& text) { (void)element; (void)text; }
    virtual void onValueChanged(WidgetElement element, float value)    { (void)element; (void)value; }
    virtual void onCheckChanged(WidgetElement element, bool checked)   { (void)element; (void)checked; }
    virtual void onSelectionChanged(WidgetElement element, int index)  { (void)element; (void)index; }
    // An animation of `property` on `element` reached its target.
    virtual void onAnimationFinished(WidgetElement element, const std::string& property)
    { (void)element; (void)property; }
    // This widget was closed as a layer (Escape, a click outside, a script).
    virtual void onDismissed() {}
};

} // namespace Engine::UI
