#pragma once
#include <Math/Math.h>
#include <string>

// A UI widget hanging at this entity: a name plate over a head, "Press E" at a
// door. The widget is an ordinary Widget asset; its authored canvas is the
// plate's size in device-independent pixels, and it stands with its bottom
// centre on the entity's position + offset, projected into the picture.
//
// It is drawn ON the picture, not in it: the same size at every distance, and
// a wall in front does not cover it (docs/widget-system-bestandsaufnahme-
// 2026-12-04.md, step 23). maxDistance is what keeps a crowd from filling the
// screen with plates.
struct WorldWidgetComponent
{
	// Content-relative path of the Widget asset (empty = nothing shown). A path
	// like every other widget reference: it is what createWidget takes, what
	// the export's reach filter finds, and what a packed game can resolve.
	std::string widgetAsset;
	glm::vec3   offset      = { 0.0f, 2.0f, 0.0f };  // from the entity's position, world axes, metres
	float       maxDistance = 30.0f;                 // from the camera; 0 = no limit
	bool        visible     = true;

	// Runtime, NOT serialised: the live instance (WidgetManager id; 0 = none
	// yet), the asset it was made from (a changed one remakes it), and what the
	// placement last decided — the widget is shown or hidden only when that
	// changes, so a script's own Hide Widget holds until then.
	int         widgetId = 0;
	std::string madeFrom;
	bool        shown = false;
};
