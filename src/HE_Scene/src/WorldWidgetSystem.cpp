#include "HorizonScene/WorldWidgetSystem.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/EntityActive.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/WorldWidgetComponent.h"
#include <ContentManager/ContentManager.h>
#include <UIWidget/WidgetManager.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace HE
{
	namespace
	{
		// Under everything a script can reasonably give a screen widget.
		constexpr int kWorldWidgetZ = -1000000;

		bool contains(const std::vector<int>& ids, int id)
		{ return std::find(ids.begin(), ids.end(), id) != ids.end(); }
	}

	bool projectToViewport(const glm::mat4& view, const glm::mat4& proj, const glm::vec3& world,
	                       float vpWidth, float vpHeight, glm::vec2& outPixel)
	{
		const glm::vec4 clip = proj * view * glm::vec4(world, 1.0f);
		if (clip.w <= 1e-4f) return false;
		outPixel.x = (clip.x / clip.w * 0.5f + 0.5f) * vpWidth;
		outPixel.y = (0.5f - clip.y / clip.w * 0.5f) * vpHeight;
		return true;
	}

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
			}
			if (c.widgetId == 0 && c.widgetAsset != c.madeFrom)
			{
				// Remembered also when it fails: a missing asset is not retried every frame.
				c.madeFrom = c.widgetAsset;
				c.shown    = false;
				c.widgetId = wm.createWidget(content, c.widgetAsset);
				// Marked as placed at once (off screen, and created hidden), so
				// it never covers the window for a frame.
				if (c.widgetId != 0) wm.setWorldPlacement(c.widgetId, -1.0e6f, -1.0e6f);
			}
			if (c.widgetId != 0) live.push_back(c.widgetId);
		}
		// The component or its entity is gone and took the id with it.
		for (int id : wm.worldPlacedWidgets())
			if (!contains(live, id)) wm.destroyWidget(id);
	}

	void placeWorldWidgets(HorizonWorld& world, const glm::mat4& view, const glm::mat4& proj,
	                       float vpWidth, float vpHeight)
	{
		WidgetManager& wm = world.widgets();
		// Only what syncWorldWidgets made: a stale id in a component (the
		// manager was emptied when play stopped) must not move somebody else's widget.
		const std::vector<int> placed = wm.worldPlacedWidgets();
		if (placed.empty()) return;

		struct Seen { int id; float depth; };
		std::vector<Seen> seen;
		const ActiveFilter active(world.registry());
		for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
		{
			if (!contains(placed, c.widgetId)) continue;
			const glm::vec3 p     = worldPositionOf(world, e) + c.offset;
			const glm::vec3 inCam = glm::vec3(view * glm::vec4(p, 1.0f));
			glm::vec2 px{};
			const bool show = c.visible && !active.off(e)
			               && (c.maxDistance <= 0.0f || glm::length(inCam) <= c.maxDistance)
			               && projectToViewport(view, proj, p, vpWidth, vpHeight, px);
			// Only when the verdict CHANGES: a script that hid the plate itself
			// (World Widget Of → Hide Widget) is not overruled every frame.
			if (show != c.shown)
			{
				c.shown = show;
				if (show) wm.showWidget(c.widgetId);
				else      wm.hideWidget(c.widgetId);
			}
			if (!show) continue;
			// Whole pixels: text that sits between two shimmers as the camera breathes.
			wm.setWorldPlacement(c.widgetId, std::round(px.x), std::round(px.y));
			seen.push_back({ c.widgetId, -inCam.z });
		}
		std::sort(seen.begin(), seen.end(), [](const Seen& a, const Seen& b) { return a.depth > b.depth; });
		for (std::size_t i = 0; i < seen.size(); ++i)
			if (const int z = kWorldWidgetZ + static_cast<int>(i); wm.zOrder(seen[i].id) != z)
				wm.setZOrder(seen[i].id, z);
	}
}
