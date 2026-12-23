#pragma once
// Engine::UI::Hud (UI.md): the entity UI, an entity's UIElementComponent (a Text,
// an Image, a Button placed in the level). Not the widgets (UI::Widget). An
// entity without one answers the neutral value and ignores the setters.
#include <Engine/EngineTypes.h>
#include <Engine/Content/Asset.h>
#include <cstdint>
#include <string>

namespace Engine { class Entity; }
namespace Engine::Content { using TextureAsset = Asset<AssetKind::Texture>; }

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
// The picture an Image shows, tinted by its colour; an empty texture takes it
// away. A material on the Image covers it. False, and nothing changes, without
// an Image or when the texture does not load.
bool setImage(const ::Engine::Entity& entity, const Content::TextureAsset& texture);
// Degrees clockwise about the element's pivot. What hangs under it turns along.
float rotation(const ::Engine::Entity& entity);
void  setRotation(const ::Engine::Entity& entity, float degrees);
// How much room a Text's letters take in canvas units, whatever the element's
// own size; zero without a Text. The shadow and the outline are not counted.
Vec2 textSize(const ::Engine::Entity& entity);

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
    bool setImage(const Content::TextureAsset& texture) const;
    float rotation() const;
    void  setRotation(float degrees) const;
    Vec2 textSize() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::UI
