#pragma once
#include "HE_RENDERING_API.h"

class HorizonWorld;
class ContentManager;
class IRenderer;

// The picture half of a WorldWidgetComponent. A widget hanging at an entity is
// an object of the scene (a wall in front covers it), so it cannot go through
// the UI pass, which draws on top of the finished picture. Instead each
// widget's quads are drawn on the CPU (the software backend's rasterizer, the
// same one an application without a GPU ships on) into a texture of its own,
// and RenderExtractor puts a quad with that texture into RenderWorld::objects:
// unlit, translucent, depth-tested like any other mesh. No backend knows about it.
namespace HE
{
	// Once a frame, after WidgetManager::tick. Draws every plate whose widget
	// changed since its last picture (an idle name plate costs a comparison),
	// and writes the plate's material and size into its component. `renderer`
	// is the one that draws the scene; it is told which texture changed.
	HE_RENDERING_API void updateWorldWidgetPlates(HorizonWorld& world, ContentManager& content,
	                                              IRenderer* renderer);
}
