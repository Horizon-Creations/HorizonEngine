#include "HorizonScene/WorldWidgetSystem.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/Components/WorldWidgetComponent.h"
#include <ContentManager/ContentManager.h>
#include <UIWidget/WidgetManager.h>
#include <algorithm>
#include <vector>

namespace HE
{
	void syncWorldWidgets(HorizonWorld& world, ContentManager& content)
	{
		WidgetManager& wm = world.widgets();
		std::vector<int> live;
		for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
		{
			// Another asset, or somebody destroyed the instance: start over.
			if (c.widgetId != 0 && (c.madeFrom != c.widgetAsset || !wm.isAlive(c.widgetId)))
			{
				wm.destroyWidget(c.widgetId);
				c.widgetId = 0;
				c.madeFrom.clear();
				c.plateMaterial = {};
			}
			if (c.widgetId == 0 && c.widgetAsset != c.madeFrom)
			{
				// Remembered also when it fails: a missing asset is not retried every frame.
				c.madeFrom = c.widgetAsset;
				c.widgetId = wm.createWidget(content, c.widgetAsset);
				if (c.widgetId != 0)
				{
					// Off the screen before it is ever shown, so it never covers the
					// window for a frame. Shown once: from here on Hide Widget and
					// Show Widget are the script's (World Widget Of).
					wm.setInWorld(c.widgetId);
					wm.showWidget(c.widgetId);
				}
			}
			if (c.widgetId != 0) live.push_back(c.widgetId);
		}
		// The component or its entity is gone and took the id with it.
		for (int id : wm.worldWidgets())
			if (std::find(live.begin(), live.end(), id) == live.end()) wm.destroyWidget(id);
	}
}
