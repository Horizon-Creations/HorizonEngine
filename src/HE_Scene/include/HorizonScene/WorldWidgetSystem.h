#pragma once

class HorizonWorld;
class ContentManager;

// Widgets hanging at entities (WorldWidgetComponent). Making and destroying an
// instance runs its script, which is game logic and happens with the widget
// tick; drawing it on its plate is the renderer's half (WorldWidgetPlates.h).
namespace HE
{
	// Before WidgetManager::tick: an instance for every component that names an
	// asset, none for a component or entity that is gone.
	void syncWorldWidgets(HorizonWorld& world, ContentManager& content);
}
