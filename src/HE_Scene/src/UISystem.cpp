// This library's own copy of the rasterizer: HorizonCore compiles one too
// (UIFont.cpp). STATIC so the two do not collide where both libraries are
// linked into one (the HorizonEngine bundle of an exported game).
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb_truetype.h>
#include <cstdint>

#include <HorizonScene/UISystem.h>
#include <Renderer/UIFont.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/EntityActive.h>   // the "Active" switch: a switched-off canvas or element draws nowhere
#include <HorizonScene/Components/UICanvasComponent.h>
#include <HorizonScene/Components/UIElementComponent.h>
#include <HorizonScene/Components/UITextComponent.h>
#include <HorizonScene/Components/UIImageComponent.h>
#include <HorizonScene/Components/UIButtonComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>
#include <UIWidget/UIElements.h>     // the widget Image, which draws the textured ones
#include <UIWidget/UIWidgetTree.h>   // canvas scale modes, UIRotation
#include <ProggyClean_ttf.h>

#include <cmath>
#include <cstring>
#include <algorithm>
#include <unordered_map>

namespace
{
    // Map an anchor enum to a normalized (0-1) canvas point.
    glm::vec2 anchorPoint(UIAnchor a)
    {
        switch (a)
        {
            case UIAnchor::TopLeft:      return {0.0f, 0.0f};
            case UIAnchor::TopCenter:    return {0.5f, 0.0f};
            case UIAnchor::TopRight:     return {1.0f, 0.0f};
            case UIAnchor::MiddleLeft:   return {0.0f, 0.5f};
            case UIAnchor::MiddleCenter: return {0.5f, 0.5f};
            case UIAnchor::MiddleRight:  return {1.0f, 0.5f};
            case UIAnchor::BottomLeft:   return {0.0f, 1.0f};
            case UIAnchor::BottomCenter: return {0.5f, 1.0f};
            case UIAnchor::BottomRight:  return {1.0f, 1.0f};
        }
        return {0.0f, 0.0f};
    }

    // The canvas an element hangs under: the nearest HierarchyComponent ancestor
    // carrying a UICanvasComponent, or entt::null when the element lives outside
    // every canvas subtree. The depth guard mirrors the other hierarchy walks in
    // this file (reparentEntity rejects cycles, so it never actually trips).
    entt::entity owningCanvas(entt::registry& reg, entt::entity e)
    {
        for (int guard = 0; guard < 256; ++guard)
        {
            const auto* h = reg.try_get<HierarchyComponent>(e);
            if (!h || h->parent == entt::null) break;
            e = h->parent;
            if (reg.all_of<UICanvasComponent>(e)) return e;
        }
        return entt::null;
    }

    // Two switches, both honoured: the canvas' own Active flag, and the
    // entity-level one (the Details panel's box, inherited from a parent) on
    // the canvas as on every element under it.
    bool canvasOn(entt::registry& reg, entt::entity canvas, const HE::ActiveFilter& active)
    {
        return reg.get<UICanvasComponent>(canvas).active && !active.off(canvas);
    }

    // Elements that hang outside every canvas subtree (scenes authored before
    // canvases were parented, and the editor's "add a UIElementComponent to any
    // entity" flow) belong to the FIRST active canvas. entt::null without one.
    entt::entity firstCanvas(entt::registry& reg, const HE::ActiveFilter& active)
    {
        for (const entt::entity e : reg.view<UICanvasComponent>())
            if (canvasOn(reg, e, active)) return e;
        return entt::null;
    }

    // The canvas that draws the element, entt::null when nothing does. An element
    // under an INACTIVE canvas draws nowhere: it must not fall back onto an
    // active one. `fallback` = firstCanvas, which a caller with many elements asks once.
    entt::entity drawingCanvas(entt::registry& reg, entt::entity e,
                               const HE::ActiveFilter& active, entt::entity fallback)
    {
        if (active.off(e)) return entt::null;   // switched off in the Details panel
        const entt::entity owner = owningCanvas(reg, e);
        if (owner == entt::null) return fallback;
        return canvasOn(reg, owner, active) ? owner : entt::null;
    }

    // Pixels per canvas unit.
    glm::vec2 canvasScale(HorizonWorld& world, const UICanvasComponent& canvas,
                          float vpWidth, float vpHeight)
    {
        const HE::UIWidgetCanvas c = HE::uiResolveCanvasFor(canvas.width, canvas.height,
            canvas.scaleMode, vpWidth, vpHeight, world.widgets().displayScale());
        return { c.scaleX, c.scaleY };
    }

    // The element's turn on screen, in pixels: its own rotation and its UI
    // ancestors', because a panel takes what is on it along. uiUnrotatePoint
    // leads from the screen back into the unrotated layout. False when nothing
    // in the chain turns.
    bool elementRotation(entt::registry& reg, entt::entity e, float vpWidth, float vpHeight,
                         const glm::vec2& scale, HE::UIRotation& rot)
    {
        const auto& elem = reg.get<UIElementComponent>(e);
        const auto* h = reg.try_get<HierarchyComponent>(e);
        const bool parentTurns = h && h->parent != entt::null &&
            reg.all_of<UIElementComponent>(h->parent) &&
            elementRotation(reg, h->parent, vpWidth, vpHeight, scale, rot);
        if (!parentTurns && elem.rotation == 0.0f) return false;

        glm::vec2 pos{ 0.0f }, size{ 0.0f };
        UISystem::computeScreenRect(reg, e, vpWidth, vpHeight, scale.x, scale.y, pos, size);
        const glm::vec2 pivot = pos + elem.pivot * size;
        glm::vec2 turned = pivot;
        // Forwards is the undoing of the opposite turn.
        if (parentTurns)
            HE::uiUnrotatePoint({ -rot.degrees, rot.dstX, rot.dstY, rot.srcX, rot.srcY },
                                pivot.x, pivot.y, turned.x, turned.y);
        rot = { (parentTurns ? rot.degrees : 0.0f) + elem.rotation,
                pivot.x, pivot.y, turned.x, turned.y };
        return true;
    }

    // A textured image, drawn by the widget Image itself: one quad or nine, the
    // picture the right way up.
    void emitTexturedImage(const UIImageComponent& img, const glm::vec4& color,
                           const glm::vec2& pos, const glm::vec2& size,
                           const ContentManager* content, std::vector<UIRenderObject>& out)
    {
        const glm::vec2 lo = glm::min(img.uvMin, img.uvMax), hi = glm::max(img.uvMin, img.uvMax);
        const glm::vec2 part = hi - lo;
        HE::UIImage w;
        w.tint           = color;
        w.textureAssetId = img.textureAssetId;
        w.pixelated      = img.pixelated;
        w.flipH = img.uvMin.x > img.uvMax.x;   // mirrored: as a whole, its borders too
        w.flipV = img.uvMin.y > img.uvMax.y;
        w.sliceLeft  = img.slice.x; w.sliceTop    = img.slice.y;
        w.sliceRight = img.slice.z; w.sliceBottom = img.slice.w;
        // The borders are pixels of the part that is shown. A texture that is not
        // loaded has no size and draws stretched.
        if (content && img.slice != glm::vec4(0.0f))
            if (const TextureAsset* t = content->getTexture(img.textureAssetId))
            {
                w.textureW = static_cast<uint32_t>(std::lround(t->width  * part.x));
                w.textureH = static_cast<uint32_t>(std::lround(t->height * part.y));
            }
        const std::size_t first = out.size();
        w.render({ pos.x, pos.y, size.x, size.y }, {}, {}, 1.0f, out);
        // From the whole picture to the part. A quad's v runs bottom up, as the
        // texture's rows do; the component's runs top down.
        const glm::vec2 origin(lo.x, 1.0f - hi.y);
        for (std::size_t i = first; i < out.size(); ++i)
        {
            out[i].uvMin = origin + out[i].uvMin * part;
            out[i].uvMax = origin + out[i].uvMax * part;
        }
    }

    // The baked font the text is drawn in, null = the shared default.
    //
    // Font path -> baked atlas key (0 = shared default font), the same resolution
    // WidgetManager::refreshElementAssets does for widget elements. Re-resolved
    // only when `font` changed since the last resolution, not every extract: a
    // HIT is cheap (loadAsset/keyFor both hit a cache once loaded/baked), but a
    // MISS is not — a stale path re-probes the disk and an unparseable TTF
    // re-runs the full atlas bake, every call, because keyFor only caches
    // successful bakes. Without a contentManager there is nothing to resolve
    // either way, so the key always falls back to the shared default.
    // resolvedFont is cleared with the key: leaving it set would make a later
    // call WITH a contentManager think the (now zeroed) key is still valid for
    // `font` and never resolve it again.
    const HE::BakedUIFont* resolveFont(UITextComponent& txt, ContentManager* contentManager)
    {
        if (!contentManager)
        {
            txt.fontAtlasKey = 0;
            txt.resolvedFont.clear();
        }
        else if (txt.font != txt.resolvedFont)
        {
            txt.resolvedFont = txt.font;
            txt.fontAtlasKey = 0;
            if (!txt.font.empty())
            {
                const HE::UUID fid = contentManager->loadAsset(txt.font);
                if (const FontAsset* fa = fid == HE::UUID{} ? nullptr : contentManager->getFont(fid);
                    fa && !fa->fontData.empty())
                {
                    const float bakePx = fa->size > 0 ? (float)fa->size : 48.0f;
                    txt.fontAtlasKey = HE::UIFontCache::keyFor(fid.hi ^ fid.lo, fa->fontData, bakePx);
                }
            }
        }
        return txt.fontAtlasKey != 0 ? HE::UIFontCache::find(txt.fontAtlasKey) : nullptr;
    }

    // The size at which `text` fits `box`, at most `px` and at least half of it: below
    // that nobody reads it, and running over the edge is the smaller harm.
    float fittingSize(const HE::BakedUIFont& font, const std::string& text, float px, const glm::vec2& box,
                      const HE::UITextLayout& opts)
    {
        if (box.x <= 0.0f || box.y <= 0.0f) return px;
        const auto fits = [&](float size)
        {
            const glm::vec2 m = HE::measureUIText(font, text, size, opts.wrap ? box.x : 0.0f, opts);
            return m.x <= box.x + 0.5f && m.y <= box.y + 0.5f;
        };
        if (fits(px)) return px;
        // Where the lines break changes with the size, so it is searched for, not calculated.
        float small = px * 0.5f, big = px;
        for (int i = 0; i < 6; ++i)
        {
            const float mid = (small + big) * 0.5f;
            (fits(mid) ? small : big) = mid;
        }
        return small;
    }

    // The quad color a button shows for its current state.
    glm::vec4 buttonStateColor(const UIButtonComponent* btn)
    {
        glm::vec4 col = btn->normalColor;
        if (btn->state == UIButtonState::Hovered) col = btn->hoveredColor;
        if (btn->state == UIButtonState::Pressed) col = btn->pressedColor;
        return col;
    }
}

namespace UISystem {

bool buildFontAtlas(int width, int height, float fontSizePixels,
                    std::vector<uint8_t>& outPixels)
{
    // An empty atlas has no buffer to bake into: outPixels.data() would be
    // nullptr and stb memsets it unconditionally (UB even for length 0).
    if (width <= 0 || height <= 0)
    {
        outPixels.clear();
        return false;
    }

    outPixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height), 0);

    // Bake ASCII 32-127 into the atlas.
    std::vector<stbtt_bakedchar> charData(96);
    int result = stbtt_BakeFontBitmap(
        ProggyClean_data, 0,
        fontSizePixels,
        outPixels.data(), width, height,
        32, 96,
        charData.data()
    );

    // stbtt_BakeFontBitmap returns the number of first-row pixels used (>=0)
    // on success, or a negative number when glyphs overflow the atlas.
    return result > 0;
}

int nestingDepth(entt::registry& reg, entt::entity e)
{
    int depth = 0;
    for (auto cur = e; depth < 255; )
    {
        const auto* h = reg.try_get<HierarchyComponent>(cur);
        if (!h || h->parent == entt::null ||
            !reg.all_of<UIElementComponent>(h->parent)) break;
        cur = h->parent;
        ++depth;
    }
    return depth;
}

bool computeScreenRect(entt::registry& reg, entt::entity e,
                       float vpWidth, float vpHeight,
                       float scaleX, float scaleY,
                       glm::vec2& outPos, glm::vec2& outSize)
{
    const auto* elem = reg.try_get<UIElementComponent>(e);
    if (!elem || !elem->active) return false;

    // Parent rect: the nearest HierarchyComponent parent that is itself a UI
    // element; root elements anchor to the viewport. Recursion depth equals
    // UI nesting depth (reparentEntity guards against cycles).
    glm::vec2 parentPos{ 0.0f, 0.0f };
    glm::vec2 parentSize{ vpWidth, vpHeight };
    if (const auto* h = reg.try_get<HierarchyComponent>(e);
        h && h->parent != entt::null && reg.all_of<UIElementComponent>(h->parent))
    {
        if (!computeScreenRect(reg, h->parent, vpWidth, vpHeight,
                               scaleX, scaleY, parentPos, parentSize))
            return false; // inactive ancestor hides the whole subtree
    }

    const glm::vec2 ap = anchorPoint(elem->anchor);
    const glm::vec2 anchorScreen = parentPos + ap * parentSize;
    const glm::vec2 pivotOffset  = elem->pivot * elem->size * glm::vec2(scaleX, scaleY);
    outPos  = anchorScreen + elem->position * glm::vec2(scaleX, scaleY) - pivotOffset;
    outSize = elem->size * glm::vec2(scaleX, scaleY);
    return true;
}

bool hitTest(HorizonWorld& world, entt::entity e, float vpWidth, float vpHeight, float x, float y)
{
    auto& reg = world.registry();
    const HE::ActiveFilter active(reg);
    const entt::entity canvas = drawingCanvas(reg, e, active, firstCanvas(reg, active));
    if (canvas == entt::null) return false;
    const glm::vec2 scale = canvasScale(world, reg.get<UICanvasComponent>(canvas), vpWidth, vpHeight);
    glm::vec2 pos, size;
    if (!computeScreenRect(reg, e, vpWidth, vpHeight, scale.x, scale.y, pos, size)) return false;
    // Turned? Then the point goes back into the unrotated layout and the
    // question stays one about a plain rectangle.
    if (HE::UIRotation rot; elementRotation(reg, e, vpWidth, vpHeight, scale, rot))
        HE::uiUnrotatePoint(rot, x, y, x, y);
    return x >= pos.x && x <= pos.x + size.x && y >= pos.y && y <= pos.y + size.y;
}

glm::vec2 textSize(HorizonWorld& world, entt::entity e, ContentManager* contentManager)
{
    auto& reg = world.registry();
    auto* txt = reg.valid(e) ? reg.try_get<UITextComponent>(e) : nullptr;
    if (!txt) return { 0.0f, 0.0f };
    const HE::BakedUIFont* face = resolveFont(*txt, contentManager);
    glm::vec2 size = HE::measureUIText(face ? *face : HE::sharedUIFont(), txt->text,
                                       txt->fontSize, 0.0f, {});
    // Letters take the vertical scale on both axes (see extract), so where a
    // canvas is stretched per axis their width is worth other units than their
    // height. Asked of the element's canvas even while it is switched off. A script
    // has no viewport; the widgets remember its shape, and only that matters here.
    entt::entity canvas = owningCanvas(reg, e);
    if (canvas == entt::null) canvas = firstCanvas(reg, HE::ActiveFilter(reg));
    if (canvas != entt::null)
    {
        const glm::vec2 scale = canvasScale(world, reg.get<UICanvasComponent>(canvas),
                                            1000.0f * world.widgets().viewportAspect(), 1000.0f);
        size.x *= scale.y / scale.x;
    }
    return size;
}

void extract(HorizonWorld& world, float vpWidth, float vpHeight,
             std::vector<UIRenderObject>& out, ContentManager* contentManager)
{
    auto& reg = world.registry();

    // Which canvas draws which element, resolved up front so the loop below
    // claims each for exactly one canvas: iterating every element for every
    // canvas emitted each element once PER active canvas, i.e. doubled geometry
    // with the wrong canvas' scale on one copy as soon as a scene had two. Once
    // per element, because the walk up does not depend on the canvas being drawn.
    const HE::ActiveFilter active(reg);
    const entt::entity fallbackCanvas = firstCanvas(reg, active);
    std::unordered_map<entt::entity, entt::entity> drawnBy;
    for (auto [elemEnt, elem] : reg.view<UIElementComponent>().each())
        drawnBy[elemEnt] = drawingCanvas(reg, elemEnt, active, fallbackCanvas);

    for (auto [canvasEnt, canvas] : reg.view<UICanvasComponent>().each())
    {
        if (!canvasOn(reg, canvasEnt, active)) continue;   // draws nothing: no pass over the elements
        const glm::vec2 scale = canvasScale(world, canvas, vpWidth, vpHeight);

        for (auto [elemEnt, elem] : reg.view<UIElementComponent>().each())
        {
            if (drawnBy[elemEnt] != canvasEnt) continue;

            glm::vec2 screenPos, screenSize;
            if (!computeScreenRect(reg, elemEnt, vpWidth, vpHeight,
                                   scale.x, scale.y, screenPos, screenSize))
                continue;
            const std::size_t emitStart = out.size();

            // Children draw over their parents at equal layer (see HE::uiSortKey).
            const int sortLayer = HE::uiSortKey(elem.layer, nestingDepth(reg, elemEnt));

            auto* img = reg.try_get<UIImageComponent>(elemEnt);
            auto* btn = reg.try_get<UIButtonComponent>(elemEnt);

            // Image quad. When the entity is also a button, the button state
            // drives the quad color (a separate solid button quad would draw
            // over the image and hide its material).
            if (img)
            {
                glm::vec4 col = img->tint;
                if (btn)
                {
                    col = buttonStateColor(btn);
                    col *= img->tint;
                }
                if (img->textureAssetId != HE::UUID{} && img->materialAssetId == HE::UUID{})
                {
                    emitTexturedImage(*img, col, screenPos, screenSize, contentManager, out);
                    for (std::size_t i = emitStart; i < out.size(); ++i) out[i].layer = sortLayer;
                }
                else
                {
                    UIRenderObject ro;
                    ro.position        = screenPos;
                    ro.size            = screenSize;
                    ro.color           = col;
                    ro.materialAssetId = img->materialAssetId;
                    ro.type            = 0;
                    ro.layer           = sortLayer;
                    out.push_back(std::move(ro));
                }
            }

            // Plain button quad (no image on the entity).
            if (btn && !img)
            {
                glm::vec4 col = buttonStateColor(btn);

                UIRenderObject ro;
                ro.position = screenPos;
                ro.size     = screenSize;
                ro.color    = col;
                ro.type     = 0;
                ro.layer    = sortLayer;
                out.push_back(std::move(ro));
            }

            // Text run: emitted as per-glyph atlas quads (type 2). Button labels
            // (a UIText on a button entity) center in the quad unless the author
            // aligned them; free-standing text is left-aligned. Font size is
            // authored in canvas units → scaled to pixels like every other
            // vertical extent, and what sits behind the letters with it.
            if (auto* txt = reg.try_get<UITextComponent>(elemEnt))
            {
                HE::UITextLayout opts;
                opts.alignH       = txt->alignH >= 0 ? txt->alignH : (btn ? 1 : 0);
                opts.alignV       = txt->alignV;
                opts.wrap         = txt->wrap;
                opts.shadow       = txt->shadow;
                opts.shadowOffset = txt->shadowOffset * scale.y;
                opts.shadowColor  = txt->shadowColor;
                opts.outlineWidth = txt->outlineWidth * scale.y;
                opts.outlineColor = txt->outlineColor;
                const HE::BakedUIFont* face = resolveFont(*txt, contentManager);
                const HE::BakedUIFont& font = face ? *face : HE::sharedUIFont();
                const float fontPx = txt->fontSize * scale.y;
                HE::emitUITextGlyphs(font, face ? txt->fontAtlasKey : 0, txt->text, screenPos, screenSize,
                                     txt->shrinkToFit ? fittingSize(font, txt->text, fontPx, screenSize, opts) : fontPx,
                                     txt->color, sortLayer + (btn ? 1 : 0), opts, out);
            }

            // Everything the element emitted turns as one, its label included: the
            // quads move to where the ancestors carried the pivot and turn about it.
            if (HE::UIRotation rot; elementRotation(reg, elemEnt, vpWidth, vpHeight, scale, rot))
            {
                const glm::vec2 shift(rot.dstX - rot.srcX, rot.dstY - rot.srcY);
                for (std::size_t i = emitStart; i < out.size(); ++i)
                {
                    out[i].position     += shift;
                    out[i].rotation      = glm::radians(rot.degrees);
                    out[i].rotationPivot = { rot.dstX, rot.dstY };
                }
            }
        }
    }

    // Sort by layer so deeper elements draw first (painter's algorithm).
    std::stable_sort(out.begin(), out.end(), [](const UIRenderObject& a, const UIRenderObject& b){
        return a.layer < b.layer;
    });
}

} // namespace UISystem
