#pragma once
#include <Math/Math.h>
#include <Types/UUID.h>
#include <cstdint>
#include <string>

// A UI widget hanging at this entity: a name plate over a head, "Press E" at a
// door. The widget is an ordinary Widget asset, drawn on a flat plate that
// stands with its bottom centre on the entity's position + offset.
//
// The plate is an object IN the scene: a wall in front covers it, and it gets
// smaller with distance like everything else. Its picture is the widget's
// authored canvas, pixelsPerMetre of it to a metre (WorldWidgetPlates.h).
// The mouse reaches it through the camera (processPointerWithWorldWidgets);
// the pad's navigation does not start on a plate.
struct WorldWidgetComponent
{
	// Content-relative path of the Widget asset (empty = nothing shown). A path
	// like every other widget reference: it is what createWidget takes, what
	// the export's reach filter finds, and what a packed game can resolve.
	std::string widgetAsset;
	glm::vec3   offset         = { 0.0f, 2.0f, 0.0f };  // from the entity's position, world axes, metres
	float       pixelsPerMetre = 256.0f;                // canvas pixels to one metre of plate
	// On: the plate turns to the camera (a name plate). Off: it keeps the
	// entity's rotation (a sign on a wall), readable from both sides.
	bool        faceCamera     = true;
	float       maxDistance    = 30.0f;                 // from the camera; 0 = no limit
	bool        visible        = true;
	// Off: the plate shows its own colours whatever the light, with soft
	// edges (a name plate reads at night). On: it is a painted board of the
	// scene: lit and shadowed by its lights, casting a shadow, and in the
	// G-buffer, so reflections see it. Its edges are then cut out, not blended.
	bool        lit            = false;

	// Runtime, NOT serialised: the live instance (WidgetManager id; 0 = none
	// yet) and the asset it was made from (a changed one remakes it)…
	int         widgetId = 0;
	std::string madeFrom;
	// …and its plate, written by updateWorldWidgetPlates: the material that
	// shows the widget's picture (empty = nothing to draw) and the plate's size in metres.
	HE::UUID    plateMaterial;
	glm::vec2   plateSize = { 0.0f, 0.0f };
};
