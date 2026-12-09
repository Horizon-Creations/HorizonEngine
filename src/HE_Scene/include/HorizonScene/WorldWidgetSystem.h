#pragma once
#include <glm/glm.hpp>
#include <entt/entt.hpp>

class HorizonWorld;
class ContentManager;
class PhysicsWorld;
struct WorldWidgetComponent;

// Widgets hanging at entities (WorldWidgetComponent). Making and destroying an
// instance runs its script, which is game logic and happens with the widget
// tick; drawing it on its plate is the renderer's half (WorldWidgetPlates.h).
namespace HE
{
	// Before WidgetManager::tick: an instance for every component that names an
	// asset, none for a component or entity that is gone.
	void syncWorldWidgets(HorizonWorld& world, ContentManager& content);

	// Where a plate stands: a unit quad in XY (the default quad mesh) scaled to
	// the plate's size, bottom centre on the entity's position + offset, turned
	// to the camera's plane or standing as its entity does. `camWorld` is the
	// inverse of the view matrix. The ONE answer for the draw and for the
	// pointer, so a button is clickable where it is seen.
	glm::mat4 worldWidgetPlateTransform(HorizonWorld& world, entt::entity e,
	                                    const WorldWidgetComponent& c, const glm::mat4& camWorld);
	// Whether the plate is drawn at all this frame: it has a picture, is
	// switched on, its entity is active and it is within maxDistance of the camera.
	bool worldWidgetPlateShown(HorizonWorld& world, entt::entity e, const WorldWidgetComponent& c,
	                           const glm::vec3& cameraPos);

	// The main window's pointer, for a host that draws the world: instead of
	// WidgetManager::processPointer(0, …). The mouse is in ONE place: on the
	// screen's own widgets when one is under it (they are drawn over the
	// world), else on the nearest plate its ray meets, else on the screen.
	// A press stays with whatever it began on until it is let go. `physics`
	// (optional) is what can stand in the way: a collider nearer than the plate
	// along the ray keeps the pointer off it, as the wall it belongs to hides
	// it. `proj` in the GL convention, as RenderWorld::camera carries it.
	// Returns what processPointer returns: the pointer is on the UI.
	// `worldOnly` is the pointer of a game that holds the mouse captive: the
	// point (the middle of the picture, its crosshair) aims at plates and at
	// nothing else. The screen's widgets get no pointer, and an open dialog,
	// menu or dropdown keeps it off the plates as well.
	bool processPointerWithWorldWidgets(HorizonWorld& world, const PhysicsWorld* physics,
	                                    const glm::mat4& view, const glm::mat4& proj,
	                                    float vpWidth, float vpHeight, float mouseX, float mouseY,
	                                    bool primaryDown, bool valid, bool secondaryDown = false,
	                                    bool worldOnly = false);
}
