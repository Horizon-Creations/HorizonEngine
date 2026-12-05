#pragma once
#include "HE_RENDERING_API.h"

class HorizonWorld;
class ContentManager;
class IRenderer;
class PhysicsWorld;
struct EditorCameraOverride;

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

	// The main window's pointer for a host that draws the world, instead of
	// WidgetManager::processPointer(0, …): the plates take the mouse too
	// (HE::processPointerWithWorldWidgets, which this hands the camera the
	// picture is drawn with: the editor's while it is active, else the scene's).
	// `physics` (optional) is what can stand between the mouse and a plate.
	HE_RENDERING_API bool processWorldWidgetPointer(HorizonWorld& world, const PhysicsWorld* physics,
	                                                const EditorCameraOverride* editorCam,
	                                                float vpWidth, float vpHeight, float mouseX, float mouseY,
	                                                bool primaryDown, bool valid, bool secondaryDown = false,
	                                                bool worldOnly = false);
}
