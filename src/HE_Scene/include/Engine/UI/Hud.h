#pragma once
// Engine::UI::Hud (UI.md): the entity UI, an entity's UIElementComponent (a Text,
// an Image, a Button placed in the level). Not the widgets (UI::Widget). An
// entity without one answers the neutral value and ignores the setters.
#include <Engine/EngineTypes.h>
#include <cstdint>
#include <string>

namespace Engine { class Entity; }

namespace Engine::UI::Hud {

// A Text's text; "" for other elements.
std::string text(const ::Engine::Entity& entity);
void setText(const ::Engine::Entity& entity, const std::string& text);
// An Image's tint, else a Text's colour, else a Button's normal colour; white when none.
Color color(const ::Engine::Entity& entity);
void  setColor(const ::Engine::Entity& entity, Color color);
// Hiding a container hides its children.
bool isVisible(const ::Engine::Entity& entity);
void setVisible(const ::Engine::Entity& entity, bool visible);
// In canvas units, from the element's anchor.
Vec2 position(const ::Engine::Entity& entity);
void setPosition(const ::Engine::Entity& entity, Vec2 position);
// A stretched anchor overrides the size on its stretched axes.
Vec2 size(const ::Engine::Entity& entity);
void setSize(const ::Engine::Entity& entity, Vec2 size);
// Writes `name` on the Image's MATERIAL ASSET (shared by everything that uses it);
// false without a material or for a parameter it does not declare.
bool setMaterialParam(const ::Engine::Entity& entity, const std::string& name, Color value);

} // namespace Engine::UI::Hud

namespace Engine::UI {

// The member form on the entity: entity.hud().setText("Score: 3").
class EntityHud
{
public:
    explicit EntityHud(const ::Engine::Entity& e);
    std::string text() const;
    void setText(const std::string& text) const;
    Color color() const;
    void  setColor(Color color) const;
    bool isVisible() const;
    void setVisible(bool visible) const;
    Vec2 position() const;
    void setPosition(Vec2 position) const;
    Vec2 size() const;
    void setSize(Vec2 size) const;
    bool setMaterialParam(const std::string& name, Color value) const;

private:
    uint32_t m_entity;
};

} // namespace Engine::UI
