#include "HorizonScene/WorldWidgetSystem.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/EntityActive.h"
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/Components/WorldWidgetComponent.h"
#include <ContentManager/ContentManager.h>
#include <UIWidget/UIWidgetTree.h>
#include <UIWidget/WidgetManager.h>
#include <algorithm>
#include <cmath>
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

	glm::mat4 worldWidgetPlateTransform(HorizonWorld& world, entt::entity e,
	                                    const WorldWidgetComponent& c, const glm::mat4& camWorld)
	{
		const glm::mat4 entity = worldMatrixOf(world, e);
		// Turned to the camera's plane (not to its eye: a plate at the picture's
		// edge stays upright and unsheared), or standing as its entity does.
		const glm::mat4& basis = c.faceCamera ? camWorld : entity;
		const glm::vec3 right = glm::normalize(glm::vec3(basis[0]));
		const glm::vec3 up    = glm::normalize(glm::vec3(basis[1]));
		const glm::vec3 back  = glm::normalize(glm::vec3(basis[2]));
		glm::mat4 m(1.0f);
		m[0] = glm::vec4(right * c.plateSize.x, 0.0f);
		m[1] = glm::vec4(up    * c.plateSize.y, 0.0f);
		m[2] = glm::vec4(back, 0.0f);
		m[3] = glm::vec4(glm::vec3(entity[3]) + c.offset + up * (c.plateSize.y * 0.5f), 1.0f);
		return m;
	}

	bool worldWidgetPlateShown(HorizonWorld& world, entt::entity e, const WorldWidgetComponent& c,
	                           const glm::vec3& cameraPos)
	{
		if (!c.visible || c.plateMaterial == HE::UUID{} || c.plateSize.x <= 0.0f || c.plateSize.y <= 0.0f) return false;
		if (!isEntityActive(world.registry(), e)) return false;
		return c.maxDistance <= 0.0f
		    || glm::length(worldPositionOf(world, e) + c.offset - cameraPos) <= c.maxDistance;
	}

	bool processPointerWithWorldWidgets(HorizonWorld& world, const PhysicsWorld* physics,
	                                    const glm::mat4& view, const glm::mat4& proj,
	                                    float vpWidth, float vpHeight, float mouseX, float mouseY,
	                                    bool primaryDown, bool valid, bool secondaryDown, bool worldOnly)
	{
		WidgetManager& wm = world.widgets();
		// World only: the point is a crosshair, not a cursor, and the screen's
		// own widgets have no pointer at all (which also clears their hover).
		const auto onScreen = [&] {
			return wm.processPointer(0u, vpWidth, vpHeight, mouseX, mouseY, primaryDown, valid && !worldOnly,
			                         secondaryDown);
		};
		// …and with a dialog, menu or dropdown up there is nothing to aim at:
		// the layer owns the input, as it does for a cursor (pointerWouldHit).
		// The SCREEN's layers only: a dropdown opened on a sign is the sign's own.
		if (worldOnly && wm.hasLayerIn(0u)) return onScreen();
		const std::vector<int> plates = wm.worldWidgets();
		if (plates.empty() || vpWidth <= 0.0f || vpHeight <= 0.0f) return onScreen();
		const glm::mat4 camWorld = glm::inverse(view);
		const glm::vec3 camPos   = glm::vec3(camWorld[3]);
		// Focus can be on a plate (a clicked text field on a sign, a script's
		// Set Focus). A plate that is no longer shown gives it up, or Enter
		// would press a button nobody sees.
		if (const int focused = wm.focusedWidget())
			for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
				if (c.widgetId == focused && !worldWidgetPlateShown(world, e, c, camPos))
					wm.setFocus(focused, 0);
		if (!valid) return onScreen();

		// A press that began on a plate stays on it (a slider dragged past its
		// plate's edge keeps following); one that began on the screen stays there.
		const bool held = wm.pointerHeld();
		int heldPlate = 0;
		if (held)
		{
			for (int id : plates) if (WidgetManager::worldWindowOf(id) == wm.pointerWindow()) heldPlate = id;
			if (heldPlate == 0) return onScreen();
		}
		else if (!worldOnly && wm.pointerWouldHit(0u, vpWidth, vpHeight, mouseX, mouseY)) return onScreen();

		// The pixel's ray, from the near plane.
		const glm::mat4 unproject = glm::inverse(proj * view);
		const glm::vec2 ndc(2.0f * mouseX / vpWidth - 1.0f, 1.0f - 2.0f * mouseY / vpHeight);
		glm::vec4 a = unproject * glm::vec4(ndc, -1.0f, 1.0f), b = unproject * glm::vec4(ndc, 1.0f, 1.0f);
		if (a.w == 0.0f || b.w == 0.0f) return onScreen();
		const glm::vec3 origin = glm::vec3(a) / a.w;
		const glm::vec3 dir    = glm::normalize(glm::vec3(b) / b.w - origin);

		int   hitId = 0;
		float hitT = 0.0f, hitW = 0.0f, hitH = 0.0f;
		glm::vec2 hitPx{};
		for (auto [e, c] : world.registry().view<WorldWidgetComponent>().each())
		{
			if (heldPlate ? c.widgetId != heldPlate
			              : std::find(plates.begin(), plates.end(), c.widgetId) == plates.end()) continue;
			if (!worldWidgetPlateShown(world, e, c, camPos)) continue;
			const HE::UIWidgetTree* tree = wm.tree(c.widgetId);
			if (!tree) continue;
			const glm::mat4 m = worldWidgetPlateTransform(world, e, c, camWorld);
			const glm::vec3 centre(m[3]), normal(m[2]);
			const float facing = glm::dot(dir, normal);
			if (std::abs(facing) < 1.0e-6f) continue;             // edge-on: nothing to point at
			const float t = glm::dot(centre - origin, normal) / facing;
			if (t <= 0.0f) continue;                               // behind the camera
			const glm::vec3 local = origin + dir * t - centre;
			// m[0] and m[1] carry the plate's size, so dividing by their squared length gives -0.5 … 0.5.
			const float u = glm::dot(local, glm::vec3(m[0])) / (c.plateSize.x * c.plateSize.x) + 0.5f;
			const float v = 0.5f - glm::dot(local, glm::vec3(m[1])) / (c.plateSize.y * c.plateSize.y);
			if (!heldPlate)
			{
				if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) continue;
				if (hitId != 0 && t >= hitT) continue;             // a nearer plate is in front
				// Something solid nearer than the plate (its own entity aside, and
				// a sign may lie flat on its wall): the wall that hides it also shields it.
				// A thin sweep rather than a ray, because the sweep is the query that
				// skips triggers: a "Press E" zone around a sign must not block its button.
				if (physics)
					if (const auto block = physics->sphereCast(origin, dir, 0.01f, t, static_cast<uint32_t>(e));
					    block.hit && block.distance < t - 0.05f) continue;
			}
			hitId = c.widgetId; hitT = t;
			hitW = std::max(1.0f, tree->canvasWidth); hitH = std::max(1.0f, tree->canvasHeight);
			hitPx = { u * hitW, v * hitH };
		}
		if (hitId == 0) return onScreen();
		// The plate's window is its canvas, one unit to the pixel.
		const bool onPlate = wm.processPointer(WidgetManager::worldWindowOf(hitId), hitW, hitH, hitPx.x, hitPx.y,
		                                       primaryDown, true, secondaryDown);
		// A crosshair rests on a name plate or a health bar whenever the player
		// aims at who carries it. That must not take the fire button from the
		// game: only an element that reacts counts as "the UI has the pointer".
		return worldOnly ? wm.pointerOnInteractive(hitId) : onPlate;
	}
}
