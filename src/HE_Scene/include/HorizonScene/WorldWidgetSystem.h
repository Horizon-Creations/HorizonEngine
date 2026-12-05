#pragma once
#include <glm/glm.hpp>

class HorizonWorld;
class ContentManager;

// Widgets hanging at entities (WorldWidgetComponent). Two halves, because they
// belong to two moments of a frame: making and destroying an instance runs its
// script, which is game logic and happens with the widget tick; WHERE it sits
// depends on the camera the picture is drawn with, which is only final at the
// extract.
namespace HE
{
	// A point of the world as a pixel of the viewport (origin top left). False
	// when the point is not in front of the camera. `proj` in the GL convention,
	// which is what RenderWorld::camera carries on every backend.
	bool projectToViewport(const glm::mat4& view, const glm::mat4& proj, const glm::vec3& world,
	                       float vpWidth, float vpHeight, glm::vec2& outPixel);

	// Before WidgetManager::tick: an instance for every component that names an
	// asset, none for a component or entity that is gone.
	void syncWorldWidgets(HorizonWorld& world, ContentManager& content);

	// At the UI extract of the main window, with the frame's camera: each
	// instance onto its entity, hidden when behind the camera, too far, or
	// switched off; under every screen widget, far ones under near ones.
	void placeWorldWidgets(HorizonWorld& world, const glm::mat4& view, const glm::mat4& proj,
	                       float vpWidth, float vpHeight);
}
