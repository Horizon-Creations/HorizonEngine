#include <HorizonScene/UIInputSystem.h>
#include <cstdint>
#include <HorizonScene/UISystem.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UIButtonComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>
#include <HorizonScene/Components/ScriptComponent.h>

namespace UIInputSystem {

namespace {
// The verdict, in the registry's context (see pointerOverUI). The ELEMENT rather
// than a bool: the context outlives HorizonWorld::clear, and an element that is
// gone (a stopped preview, a new level) must not leave the answer stuck at true.
struct PointerOver { entt::entity top = entt::null; };
} // namespace

bool pointerOverUI(HorizonWorld& world)
{
    const auto& reg = world.registry();
    const PointerOver* p = reg.ctx().find<PointerOver>();
    return p && p->top != entt::null && reg.valid(p->top);
}

void update(HorizonWorld& world, InputState& state,
            float vpWidth, float vpHeight,
            float mouseX, float mouseY,
            bool primaryDown, bool pointerValid,
            std::vector<PointerEvent>& outEvents)
{
    auto& reg = world.registry();

    // Topmost interactive element under the pointer — highest (layer, depth)
    // wins, matching the paint order.
    uint32_t top = 0;
    int topKey = 0;
    if (pointerValid)
    {
        for (auto [e, elem] : reg.view<UIElementComponent>().each())
        {
            const bool interactive = reg.any_of<UIButtonComponent>(e) ||
                                     reg.any_of<ScriptComponent>(e);
            if (!interactive) continue;
            if (!UISystem::hitTest(world, e, vpWidth, vpHeight, mouseX, mouseY)) continue;

            const int key = HE::uiSortKey(elem.layer, UISystem::nestingDepth(reg, e));
            if (top == 0 || key >= topKey)
            {
                top = static_cast<uint32_t>(e);
                topKey = key;
            }
        }
    }

    reg.ctx().insert_or_assign(PointerOver{ top != 0 ? static_cast<entt::entity>(top) : entt::null });

    // Hover transitions (at most one element is hovered — the topmost).
    uint32_t nowHovered = 0;
    if (top != 0) nowHovered = top;
    for (uint32_t e : state.hovered)
        if (e != nowHovered)
            outEvents.push_back({ e, PointerEvent::Type::HoverExit });
    if (nowHovered != 0 && !state.hovered.count(nowHovered))
        outEvents.push_back({ nowHovered, PointerEvent::Type::HoverEnter });

    // Press / release / click.
    const bool pressEdge   = primaryDown && !state.wasDown;
    const bool releaseEdge = !primaryDown && state.wasDown;
    if (pressEdge)   state.pressed = top;
    if (releaseEdge)
    {
        if (state.pressed != 0 && state.pressed == top)
            outEvents.push_back({ top, PointerEvent::Type::Click });
        state.pressed = 0;
    }

    // Button visual states.
    for (auto [e, btn] : reg.view<UIButtonComponent>().each())
    {
        const uint32_t id = static_cast<uint32_t>(e);
        if (id == state.pressed && primaryDown)      btn.state = UIButtonState::Pressed;
        else if (id == nowHovered)                   btn.state = UIButtonState::Hovered;
        else                                         btn.state = UIButtonState::Normal;
    }

    state.hovered.clear();
    if (nowHovered != 0) state.hovered.insert(nowHovered);
    state.wasDown = primaryDown;
}

} // namespace UIInputSystem
