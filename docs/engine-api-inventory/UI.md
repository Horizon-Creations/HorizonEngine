# Engine::UI — API inventory (Thema 360)

All UI-facing rows: entity UI (old `ui.*`), in-game widgets (`widget.*`), themes, the mouse cursor and native OS dialogs. C++ `Engine::UI::<Submodule>::fn`, Lua/Python `horizon.ui.<submodule>.fn`, lowerCamelCase functions.

Conventions used in this file:
- **Hud** = old entity-based UI (`UIElementComponent`, params are `Entity`). **Widget** = the in-game UIWidget system. The `Widget` handle type lives in submodule `Widget`; a method row is written `Engine::UI::Widget::name(widget: Widget, ...)` and is called as `widget.name(...)` in C++/Lua/Python (receiver = first parameter). Rows without a `widget` parameter are static.
- Flat `lua:*` / `python:*` / `cpp:ScriptApi::*` / `cpp:HE::api::widget::*` rows are the same functions as the registry rows. They disappear (no aliases); the `merge` rows point at the survivor. `ScriptApi::*` stays only as HE-internal implementation.
- Widget handles are always `Widget` (children and list rows included, they are live widgets); no separate `WidgetChild` type. An invalid handle (`isValid() == false`, old id 0) means failure.
- Widget asset parameters are `Asset<WidgetAsset>`, theme assets `Asset<ThemeAsset>`.
- "Duplicate id" note: some old ids occur in several sources (Lua file halves, Python file halves, EngineApi.cpp vs EngineApi.h); each occurrence is its own row, the source is given in Notes.

## Hud

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| ui.getText | getText(entity: Int) -> text: String; pure | Engine::UI::Hud::text | text(entity: Entity) -> String | Get UI Text | rename (done, step 8) | Empty string when the element is not a Text. |
| ui.setText | setText(entity: Int, text: String) -> void; exec | Engine::UI::Hud::setText | setText(entity: Entity, text: String) -> void | Set UI Text | keep (done, step 8) | Not a duplicate of Widget text; different system. |
| ui.getColor | getColor(entity: Int) -> color: Color; pure | Engine::UI::Hud::color | color(entity: Entity) -> Color | Get UI Color | rename (done, step 8) | Image tint, else Text color, else Button normalColor; white when none. |
| ui.setColor | setColor(entity: Int, color: Color) -> void; exec | Engine::UI::Hud::setColor | setColor(entity: Entity, color: Color) -> void | Set UI Color | keep (done, step 8) | Same precedence as `color`; ignored on other elements. |
| ui.getVisible | getVisible(entity: Int) -> visible: Bool; pure | Engine::UI::Hud::isVisible | isVisible(entity: Entity) -> bool | Get UI Visible | rename (done, step 8) | is-prefix for bool getter; false without UIElementComponent. |
| ui.setVisible | setVisible(entity: Int, visible: Bool) -> void; exec | Engine::UI::Hud::setVisible | setVisible(entity: Entity, visible: bool) -> void | Set UI Visible | keep (done, step 8) | Writes `active`; hiding a container hides children. |
| ui.getPosition | getPosition(entity: Int) -> position: Vec2; pure | Engine::UI::Hud::position | position(entity: Entity) -> Vec2 | Get UI Position | rename (done, step 8) | Canvas units from the element anchor. |
| ui.setPosition | setPosition(entity: Int, position: Vec2) -> void; exec | Engine::UI::Hud::setPosition | setPosition(entity: Entity, position: Vec2) -> void | Set UI Position | keep (done, step 8) | |
| ui.getSize | getSize(entity: Int) -> size: Vec2; pure | Engine::UI::Hud::size | size(entity: Entity) -> Vec2 | Get UI Size | rename (done, step 8) | |
| ui.setSize | setSize(entity: Int, size: Vec2) -> void; exec | Engine::UI::Hud::setSize | setSize(entity: Entity, size: Vec2) -> void | Set UI Size | keep (done, step 8) | Stretched anchor overrides size on stretched axes. |
| ui.setMaterialParam | setMaterialParam(entity: Int, name: String, value: Color) -> ok: Bool; exec | Engine::UI::Hud::setMaterialParam | setMaterialParam(entity: Entity, name: String, value: Color) -> bool | Set UI Material Param | keep (done, step 8) | Writes the shared MATERIAL ASSET of the UIImage, not the element; false when no material or undeclared param. Overlaps Rendering::Material param setters, see open questions. |
| (new) | | Engine::UI::Hud::setImage | setImage(entity: Entity, texture: Asset<TextureAsset>) -> bool | Set UI Image | add (HUD gaps) | Empty takes the picture away; false, and nothing changes, without a UIImage or when the texture does not load. A material wins over it. |
| (new) | | Engine::UI::Hud::rotation | rotation(entity: Entity) -> Float | Get UI Rotation | add (HUD gaps) | Own rotation in degrees clockwise, without what the elements above add. |
| (new) | | Engine::UI::Hud::setRotation | setRotation(entity: Entity, degrees: Float) -> void | Set UI Rotation | add (HUD gaps) | About the pivot; children turn along, hit testing follows. |
| (new) | | Engine::UI::Hud::textSize | textSize(entity: Entity) -> Vec2 | Get UI Text Size | add (HUD gaps) | Canvas units, own font and size, without shadow and outline; zero without a UIText. "Get Text Size" is UI.Theme.fontScale. |
| lua:setUIText | horizon.setUIText(id: int, text: string) (ScriptContext 1-640) | Engine::UI::Hud::setText | — | — | merge into Engine::UI::Hud::setText (done, step 8) | Flat Lua shim removed. |
| lua:getUIText | horizon.getUIText(id: int) -> string (ScriptContext 1-640) | Engine::UI::Hud::text | — | — | merge into Engine::UI::Hud::text (done, step 8) | |
| lua:setUIColor | horizon.setUIColor(id, r,g,b, a=1) (ScriptContext 1-640) | Engine::UI::Hud::setColor | — | — | merge into Engine::UI::Hud::setColor (done, step 8) | Alpha default 1 gone; Color always carries alpha (Color constructor defaults alpha to 1). |
| lua:getUIColor | horizon.getUIColor(id) -> r,g,b,a (ScriptContext 1-640) | Engine::UI::Hud::color | — | — | merge into Engine::UI::Hud::color (done, step 8) | |
| lua:setUIVisible | horizon.setUIVisible(id, visible) (ScriptContext 1-640) | Engine::UI::Hud::setVisible | — | — | merge into Engine::UI::Hud::setVisible (done, step 8) | |
| lua:isUIVisible | horizon.isUIVisible(id) -> bool (ScriptContext 1-640) | Engine::UI::Hud::isVisible | — | — | merge into Engine::UI::Hud::isVisible (done, step 8) | |
| lua:setUIPosition | horizon.setUIPosition(id, x, y) (ScriptContext 1-640) | Engine::UI::Hud::setPosition | — | — | merge into Engine::UI::Hud::setPosition (done, step 8) | x,y become Vec2. |
| lua:getUIPosition | horizon.getUIPosition(id) -> x,y (ScriptContext 1-640) | Engine::UI::Hud::position | — | — | merge into Engine::UI::Hud::position (done, step 8) | |
| lua:setUISize | horizon.setUISize(id, w, h) (ScriptContext 1-640) | Engine::UI::Hud::setSize | — | — | merge into Engine::UI::Hud::setSize (done, step 8) | |
| lua:getUISize | horizon.getUISize(id) -> w,h (ScriptContext 1-640) | Engine::UI::Hud::size | — | — | merge into Engine::UI::Hud::size (done, step 8) | |
| lua:setUIMaterialParam | horizon.setUIMaterialParam(id, name, x, y=0, z=0, w=0) -> bool (ScriptContext 1-640) | Engine::UI::Hud::setMaterialParam | — | — | merge into Engine::UI::Hud::setMaterialParam (done, step 8) | Optional components replaced by Color. |
| lua:setUIText | horizon.setUIText(entityId, text) (ScriptContext 641-1280) | Engine::UI::Hud::setText | — | — | merge into Engine::UI::Hud::setText (done, step 8) | Duplicate id, second Lua listing. |
| lua:getUIText | horizon.getUIText(entityId) -> string (ScriptContext 641-1280) | Engine::UI::Hud::text | — | — | merge into Engine::UI::Hud::text (done, step 8) | Duplicate id, second listing. |
| lua:setUIColor | horizon.setUIColor(entityId, r,g,b, a=1) (ScriptContext 641-1280) | Engine::UI::Hud::setColor | — | — | merge into Engine::UI::Hud::setColor (done, step 8) | Duplicate id, second listing. Decision: Color value only, no loose r,g,b. |
| lua:getUIColor | horizon.getUIColor(entityId) -> r,g,b,a (ScriptContext 641-1280) | Engine::UI::Hud::color | — | — | merge into Engine::UI::Hud::color (done, step 8) | Duplicate id, second listing. |
| lua:setUIVisible | horizon.setUIVisible(entityId, visible) (ScriptContext 641-1280) | Engine::UI::Hud::setVisible | — | — | merge into Engine::UI::Hud::setVisible (done, step 8) | Duplicate id, second listing. |
| lua:isUIVisible | horizon.isUIVisible(entityId) -> bool (ScriptContext 641-1280) | Engine::UI::Hud::isVisible | — | — | merge into Engine::UI::Hud::isVisible (done, step 8) | Duplicate id, second listing. |
| lua:setUIPosition | horizon.setUIPosition(entityId, x, y) (ScriptContext 641-1280) | Engine::UI::Hud::setPosition | — | — | merge into Engine::UI::Hud::setPosition (done, step 8) | Duplicate id, second listing. |
| lua:getUIPosition | horizon.getUIPosition(entityId) -> x,y (ScriptContext 641-1280) | Engine::UI::Hud::position | — | — | merge into Engine::UI::Hud::position (done, step 8) | Duplicate id, second listing. |
| lua:setUISize | horizon.setUISize(entityId, w, h) (ScriptContext 641-1280) | Engine::UI::Hud::setSize | — | — | merge into Engine::UI::Hud::setSize (done, step 8) | Duplicate id, second listing. |
| lua:getUISize | horizon.getUISize(entityId) -> w,h (ScriptContext 641-1280) | Engine::UI::Hud::size | — | — | merge into Engine::UI::Hud::size (done, step 8) | Duplicate id, second listing. |
| lua:setUIMaterialParam | horizon.setUIMaterialParam(entityId, name, x, y=0, z=0, w=0) -> bool (ScriptContext 641-1280) | Engine::UI::Hud::setMaterialParam | — | — | merge into Engine::UI::Hud::setMaterialParam (done, step 8) | Duplicate id, second listing. |
| python:setUIText | setUIText(entity: long, text: str) (PyScriptBackend 1-580) | Engine::UI::Hud::setText | — | — | merge into Engine::UI::Hud::setText (done, step 8) | |
| python:getUIText | getUIText(entity: long) -> str (PyScriptBackend 1-580) | Engine::UI::Hud::text | — | — | merge into Engine::UI::Hud::text (done, step 8) | |
| python:setUIColor | setUIColor(entity, r,g,b, a=1.0) (PyScriptBackend 1-580) | Engine::UI::Hud::setColor | — | — | merge into Engine::UI::Hud::setColor (done, step 8) | |
| python:getUIColor | getUIColor(entity) -> (r,g,b,a) (PyScriptBackend 1-580) | Engine::UI::Hud::color | — | — | merge into Engine::UI::Hud::color (done, step 8) | |
| python:setUIVisible | setUIVisible(entity, visible) (PyScriptBackend 1-580) | Engine::UI::Hud::setVisible | — | — | merge into Engine::UI::Hud::setVisible (done, step 8) | |
| python:isUIVisible | isUIVisible(entity) -> bool (PyScriptBackend 1-580) | Engine::UI::Hud::isVisible | — | — | merge into Engine::UI::Hud::isVisible (done, step 8) | |
| python:setUIPosition | setUIPosition(entity, x, y) (PyScriptBackend 1-580) | Engine::UI::Hud::setPosition | — | — | merge into Engine::UI::Hud::setPosition (done, step 8) | |
| python:getUIPosition | getUIPosition(entity) -> (x,y) (PyScriptBackend 1-580) | Engine::UI::Hud::position | — | — | merge into Engine::UI::Hud::position (done, step 8) | |
| python:setUISize | setUISize(entity, w, h) (PyScriptBackend 1-580) | Engine::UI::Hud::setSize | — | — | merge into Engine::UI::Hud::setSize (done, step 8) | |
| python:getUISize | getUISize(entity) -> (w,h) (PyScriptBackend 1-580) | Engine::UI::Hud::size | — | — | merge into Engine::UI::Hud::size (done, step 8) | |
| python:setUIMaterialParam | setUIMaterialParam(entity, name, x, y=0, z=0, w=0) -> bool (PyScriptBackend 1-580) | Engine::UI::Hud::setMaterialParam | — | — | merge into Engine::UI::Hud::setMaterialParam (done, step 8) | |
| python:setUIText | setUIText(entity: int, text: str) (PyScriptBackend 581-1160) | Engine::UI::Hud::setText | — | — | merge into Engine::UI::Hud::setText (done, step 8) | Duplicate id, second listing. |
| python:getUIText | getUIText(entity: int) -> str (PyScriptBackend 581-1160) | Engine::UI::Hud::text | — | — | merge into Engine::UI::Hud::text (done, step 8) | Duplicate id, second listing. |
| python:setUIColor | setUIColor(entity, r,g,b, a=1.0) (PyScriptBackend 581-1160) | Engine::UI::Hud::setColor | — | — | merge into Engine::UI::Hud::setColor (done, step 8) | Duplicate id, second listing. |
| python:getUIColor | getUIColor(entity) -> (r,g,b,a) (PyScriptBackend 581-1160) | Engine::UI::Hud::color | — | — | merge into Engine::UI::Hud::color (done, step 8) | Duplicate id, second listing. |
| python:setUIVisible | setUIVisible(entity, visible) (PyScriptBackend 581-1160) | Engine::UI::Hud::setVisible | — | — | merge into Engine::UI::Hud::setVisible (done, step 8) | Duplicate id, second listing. |
| python:isUIVisible | isUIVisible(entity) -> bool (PyScriptBackend 581-1160) | Engine::UI::Hud::isVisible | — | — | merge into Engine::UI::Hud::isVisible (done, step 8) | Duplicate id, second listing. |
| python:setUIPosition | setUIPosition(entity, x, y) (PyScriptBackend 581-1160) | Engine::UI::Hud::setPosition | — | — | merge into Engine::UI::Hud::setPosition (done, step 8) | Duplicate id, second listing. |
| python:getUIPosition | getUIPosition(entity) -> (x,y) (PyScriptBackend 581-1160) | Engine::UI::Hud::position | — | — | merge into Engine::UI::Hud::position (done, step 8) | Duplicate id, second listing. |
| python:setUISize | setUISize(entity, w, h) (PyScriptBackend 581-1160) | Engine::UI::Hud::setSize | — | — | merge into Engine::UI::Hud::setSize (done, step 8) | Duplicate id, second listing. |
| python:getUISize | getUISize(entity) -> (w,h) (PyScriptBackend 581-1160) | Engine::UI::Hud::size | — | — | merge into Engine::UI::Hud::size (done, step 8) | Duplicate id, second listing. |
| python:setUIMaterialParam | setUIMaterialParam(entity, name, x, ...) -> bool (PyScriptBackend 581-1160) | Engine::UI::Hud::setMaterialParam | — | — | merge into Engine::UI::Hud::setMaterialParam (done, step 8) | Duplicate id, second listing. |
| cpp:ScriptApi::setUIText | setUIText(world, entityId: uint32_t, text) | Engine::UI::Hud::setText | — | — | merge into Engine::UI::Hud::setText (done, step 8) | Becomes HE-internal implementation; world param vanishes. |
| cpp:ScriptApi::getUIText | getUIText(world, entityId) -> std::string | Engine::UI::Hud::text | — | — | merge into Engine::UI::Hud::text (done, step 8) | |
| cpp:ScriptApi::setUIColor | setUIColor(world, entityId, c: vec4) | Engine::UI::Hud::setColor | — | — | merge into Engine::UI::Hud::setColor (done, step 8) | Document precedence UIImage tint, UIText color, UIButton normalColor. |
| cpp:ScriptApi::getUIColor | getUIColor(world, entityId) -> vec4 | Engine::UI::Hud::color | — | — | merge into Engine::UI::Hud::color (done, step 8) | White when none. |
| cpp:ScriptApi::setUIVisible | setUIVisible(world, entityId, visible) | Engine::UI::Hud::setVisible | — | — | merge into Engine::UI::Hud::setVisible (done, step 8) | |
| cpp:ScriptApi::isUIVisible | isUIVisible(world, entityId) -> bool | Engine::UI::Hud::isVisible | — | — | merge into Engine::UI::Hud::isVisible (done, step 8) | |
| cpp:ScriptApi::setUIPosition | setUIPosition(world, entityId, p: vec2) | Engine::UI::Hud::setPosition | — | — | merge into Engine::UI::Hud::setPosition (done, step 8) | |
| cpp:ScriptApi::getUIPosition | getUIPosition(world, entityId) -> vec2 | Engine::UI::Hud::position | — | — | merge into Engine::UI::Hud::position (done, step 8) | |
| cpp:ScriptApi::setUISize | setUISize(world, entityId, sz: vec2) | Engine::UI::Hud::setSize | — | — | merge into Engine::UI::Hud::setSize (done, step 8) | |
| cpp:ScriptApi::getUISize | getUISize(world, entityId) -> vec2 | Engine::UI::Hud::size | — | — | merge into Engine::UI::Hud::size (done, step 8) | |
| cpp:ScriptApi::setUIMaterialParam | setUIMaterialParam(world, content, entityId, name, value: vec4) -> bool | Engine::UI::Hud::setMaterialParam | — | — | merge into Engine::UI::Hud::setMaterialParam (done, step 8) | Value type is Color (not Vec4) for consistency with setColor. |

## Widget

Lifecycle and layers. The layer stack (modal, popup, dropdown) is Widget-owned; native OS dialogs stay in `Dialog`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cpp:HE::api::widget::create | create(Ctx&, path: string) -> int (EngineApi.cpp 1681-2100) | Engine::UI::Widget::create | create(asset: Asset<WidgetAsset>) -> Widget | Create Widget | keep (done, step 8) | No registry row today (only the HC built-in node); becomes a real row. Invalid handle on failure or without a world. Survivor of all `create` rows. |
| cpp:HE::api::widget::destroy | destroy(Ctx&, id: int) (EngineApi.cpp 1681-2100) | Engine::UI::Widget::destroy | destroy(widget: Widget) -> void | Destroy Widget | keep (done, step 8) | Survivor of all `destroy` rows. |
| cpp:HE::api::widget::show | show(Ctx&, id: int) (EngineApi.cpp 1681-2100) | Engine::UI::Widget::show | show(widget: Widget) -> void | Show Widget | keep (done, step 8) | show/hide pair kept (mirrors HC nodes) next to isVisible; no setVisible(Widget,bool). Survivor of all `show` rows. |
| cpp:HE::api::widget::hide | hide(Ctx&, id: int) (EngineApi.cpp 1681-2100) | Engine::UI::Widget::hide | hide(widget: Widget) -> void | Hide Widget | keep (done, step 8) | Also closes a dialog/popup (same as closeTopLayer for the top layer). Survivor of all `hide` rows. |
| cpp:HE::api::widget::create | int create(Ctx&, path) (EngineApi.h 871-1305) | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | Duplicate id: header declaration of the row above. |
| cpp:HE::api::widget::destroy | void destroy(Ctx&, id) (EngineApi.h 871-1305) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | Duplicate id: header declaration. |
| cpp:HE::api::widget::show | void show(Ctx&, id) (EngineApi.h 871-1305) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | Duplicate id: header declaration. |
| cpp:HE::api::widget::hide | void hide(Ctx&, id) (EngineApi.h 871-1305) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | Duplicate id: header declaration. |
| lua:createWidget | horizon.createWidget(assetPath) -> int (ScriptContext 1-640) | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | |
| lua:destroyWidget | horizon.destroyWidget(widgetId) (ScriptContext 1-640) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | |
| lua:showWidget | horizon.showWidget(widgetId) (ScriptContext 1-640) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | |
| lua:hideWidget | horizon.hideWidget(widgetId) (ScriptContext 1-640) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | |
| lua:setWidgetZOrder | horizon.setWidgetZOrder(widgetId, z) (ScriptContext 1-640) | Engine::UI::Widget::setZOrder | — | — | merge into Engine::UI::Widget::setZOrder (done, step 8) | |
| lua:isWidgetVisible | horizon.isWidgetVisible(widgetId) -> bool (ScriptContext 1-640) | Engine::UI::Widget::isVisible | — | — | merge into Engine::UI::Widget::isVisible (done, step 8) | |
| lua:callWidgetFunction | horizon.callWidgetFunction(widgetId, name) -> bool (ScriptContext 1-640) | Engine::UI::Widget::callFunction | — | — | merge into Engine::UI::Widget::callFunction (done, step 8) | |
| lua:createWidget | horizon.createWidget(assetPath) -> int (ScriptContext 641-1280) | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | Duplicate id, second listing. |
| lua:destroyWidget | horizon.destroyWidget(widgetId) (ScriptContext 641-1280) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | Duplicate id, second listing. |
| lua:showWidget | horizon.showWidget(widgetId) (ScriptContext 641-1280) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | Duplicate id, second listing. |
| lua:hideWidget | horizon.hideWidget(widgetId) (ScriptContext 641-1280) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | Duplicate id, second listing. |
| lua:setWidgetZOrder | horizon.setWidgetZOrder(widgetId, z) (ScriptContext 641-1280) | Engine::UI::Widget::setZOrder | — | — | merge into Engine::UI::Widget::setZOrder (done, step 8) | Duplicate id, second listing. |
| lua:isWidgetVisible | horizon.isWidgetVisible(widgetId) -> bool (ScriptContext 641-1280) | Engine::UI::Widget::isVisible | — | — | merge into Engine::UI::Widget::isVisible (done, step 8) | Duplicate id, second listing. |
| lua:callWidgetFunction | horizon.callWidgetFunction(widgetId, name) -> bool (ScriptContext 641-1280) | Engine::UI::Widget::callFunction | — | — | merge into Engine::UI::Widget::callFunction (done, step 8) | Duplicate id, second listing. |
| python:createWidget | createWidget(path: str) -> int (PyScriptBackend 1-580) | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | |
| python:destroyWidget | destroyWidget(widgetId) (PyScriptBackend 1-580) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | |
| python:showWidget | showWidget(widgetId) (PyScriptBackend 1-580) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | |
| python:hideWidget | hideWidget(widgetId) (PyScriptBackend 1-580) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | |
| python:setWidgetZOrder | setWidgetZOrder(widgetId, z) (PyScriptBackend 1-580) | Engine::UI::Widget::setZOrder | — | — | merge into Engine::UI::Widget::setZOrder (done, step 8) | |
| python:isWidgetVisible | isWidgetVisible(widgetId) -> bool (PyScriptBackend 1-580) | Engine::UI::Widget::isVisible | — | — | merge into Engine::UI::Widget::isVisible (done, step 8) | |
| python:callWidgetFunction | callWidgetFunction(widgetId, name) -> bool (PyScriptBackend 1-580) | Engine::UI::Widget::callFunction | — | — | merge into Engine::UI::Widget::callFunction (done, step 8) | |
| python:createWidget | createWidget(assetPath) -> int (PyScriptBackend 581-1160) | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | Duplicate id, second listing. |
| python:destroyWidget | destroyWidget(widgetId) (PyScriptBackend 581-1160) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | Duplicate id, second listing. |
| python:showWidget | showWidget(widgetId) (PyScriptBackend 581-1160) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | Duplicate id, second listing. |
| python:hideWidget | hideWidget(widgetId) (PyScriptBackend 581-1160) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | Duplicate id, second listing. |
| python:setWidgetZOrder | setWidgetZOrder(widgetId, z) (PyScriptBackend 581-1160) | Engine::UI::Widget::setZOrder | — | — | merge into Engine::UI::Widget::setZOrder (done, step 8) | Duplicate id, second listing. |
| python:isWidgetVisible | isWidgetVisible(widgetId) -> bool (PyScriptBackend 581-1160) | Engine::UI::Widget::isVisible | — | — | merge into Engine::UI::Widget::isVisible (done, step 8) | Duplicate id, second listing. |
| python:callWidgetFunction | callWidgetFunction(widgetId, name) -> bool (PyScriptBackend 581-1160) | Engine::UI::Widget::callFunction | — | — | merge into Engine::UI::Widget::callFunction (done, step 8) | Duplicate id, second listing. |
| cpp:ScriptApi::createWidget | createWidget(world, content, path) -> int | Engine::UI::Widget::create | — | — | merge into Engine::UI::Widget::create (done, step 8) | HE-internal implementation. |
| cpp:ScriptApi::destroyWidget | destroyWidget(world, widgetId) | Engine::UI::Widget::destroy | — | — | merge into Engine::UI::Widget::destroy (done, step 8) | |
| cpp:ScriptApi::showWidget | showWidget(world, widgetId) | Engine::UI::Widget::show | — | — | merge into Engine::UI::Widget::show (done, step 8) | |
| cpp:ScriptApi::hideWidget | hideWidget(world, widgetId) | Engine::UI::Widget::hide | — | — | merge into Engine::UI::Widget::hide (done, step 8) | |
| cpp:ScriptApi::setWidgetZOrder | setWidgetZOrder(world, widgetId, z) | Engine::UI::Widget::setZOrder | — | — | merge into Engine::UI::Widget::setZOrder (done, step 8) | |
| cpp:ScriptApi::isWidgetVisible | isWidgetVisible(world, widgetId) -> bool | Engine::UI::Widget::isVisible | — | — | merge into Engine::UI::Widget::isVisible (done, step 8) | |
| cpp:ScriptApi::callWidgetFunction | callWidgetFunction(world, widgetId, fn) -> bool | Engine::UI::Widget::callFunction | — | — | merge into Engine::UI::Widget::callFunction (done, step 8) | |
| widget.setZOrder | setZOrder(widget: Ref, z: Int); exec | Engine::UI::Widget::setZOrder | setZOrder(widget: Widget, z: int) -> void | Set Widget Z-Order | rename (done, step 8) | Higher = nearer front. Ref becomes Widget handle. |
| widget.isVisible | isVisible(widget: Ref) -> visible: Bool; pure | Engine::UI::Widget::isVisible | isVisible(widget: Widget) -> bool | Is Widget Visible | keep (done, step 8) | False until show/showModal/openPopup; false after hide or destroy. |
| widget.callFunction | callFunction(widget: Ref, function: String) -> ok: Bool; exec | Engine::UI::Widget::callFunction | callFunction(widget: Widget, name: String) -> bool | Call Widget Function | rename (done, step 8) | Param `function` renamed `name` (keyword risk in Lua/Python); public functions only. |
| widget.isDesignTime | isDesignTime() -> designTime: Bool; pure | Engine::UI::Widget::isDesignTime | isDesignTime() -> bool | Is Design Time | keep (done, step 8) | Static; true only while the widget designer runs Pre Construct. |
| widget.showModal | showModal(widget: Ref); exec | Engine::UI::Widget::showModal | showModal(widget: Widget) -> void | Show Modal Widget | keep (done, step 8) | Dims background, blocks input beneath; closes via closeTopLayer, Escape or Back. Kept in Widget (shares layer stack with popups); not Dialog. |
| widget.openPopup | openPopup(widget: Ref, x: Float, y: Float); exec | Engine::UI::Widget::openPopup | openPopup(widget: Widget, position: Vec2) -> void | Open Popup | rename (done, step 8) | x,y collapse to Vec2 (render-target pixels). |
| widget.openPopupAtPointer | openPopupAtPointer(widget: Ref); exec | Engine::UI::Widget::openPopupAtPointer | openPopupAtPointer(widget: Widget) -> void | Open Popup At Pointer | keep (done, step 8) | Context-menu pattern. Kept separate from openPopup (no optional-position overload, Lua/Python have none). |
| widget.closeTopLayer | closeTopLayer() -> closed: Bool; exec | Engine::UI::Widget::closeTopLayer | closeTopLayer() -> bool | Close Top Layer | keep (done, step 8) | Static; false if no layer was open. Closed widget receives onDismissed. |
| cpp:ScriptApi::showModalWidget | showModalWidget(world, widgetId) | Engine::UI::Widget::showModal | — | — | merge into Engine::UI::Widget::showModal (done, step 8) | Dialog home dropped, Widget owns layers. |
| cpp:ScriptApi::openWidgetPopup | openWidgetPopup(world, widgetId, x, y) | Engine::UI::Widget::openPopup | — | — | merge into Engine::UI::Widget::openPopup (done, step 8) | |
| cpp:ScriptApi::openWidgetPopupAtPointer | openWidgetPopupAtPointer(world, widgetId) | Engine::UI::Widget::openPopupAtPointer | — | — | merge into Engine::UI::Widget::openPopupAtPointer (done, step 8) | |
| cpp:ScriptApi::closeTopLayer | closeTopLayer(world) -> bool | Engine::UI::Widget::closeTopLayer | — | — | merge into Engine::UI::Widget::closeTopLayer (done, step 8) | |
| cpp:ScriptApi::widgetOfScript | widgetOfScript(world, scriptId: uint32_t) -> int | Engine::UI::Widget::ofScript | ofScript(scriptEntity: Entity) -> Widget | Get Widget Of Script | rename (done, backlog A) | Static; widget bound to a script instance, invalid handle if none. The argument is a HorizonCode object reference (Ref), not an Entity: widgetIdForScript takes an instance id (verified); C++ `ofScript(uint32_t)` until the Object handle (queue item 12). |

Children and lists.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| widget.addChild | addChild(widget: Ref, parent: String, widgetAsset: String) -> child: Ref; exec | Engine::UI::WidgetElement::addChild | addChild(template: Asset<Widget>) -> Widget | Add Widget Child | merge into Engine::UI::WidgetElement::addChild (done, step 8) | Owner (nicer forms): lives on the element it grafts under, so the `parent: String` element name disappears (`widget.element("Row").addChild(template)`); child is a live Widget (invalid handle on failure). The Widget-level row is gone. NEEDS ENGINE WORK together with the other element rows. |
| widget.removeChild | removeChild(widget: Ref, child: Ref) -> ok: Bool; exec | Engine::UI::Widget::removeChild | removeChild(widget: Widget, child: Widget) -> bool | Remove Widget Child | keep (done, step 8) | False when not a child. |
| widget.clearChildren | clearChildren(widget: Ref, parent: String) -> removed: Int; exec | Engine::UI::Widget::clearChildren | clearChildren(widget: Widget, parent: String) -> int | Clear Widget Children | keep (done, step 8) | |
| widget.childRef | childRef(widget: Ref, element: String) -> child: Ref; pure | Engine::UI::Widget::child | child(widget: Widget, element: String) -> Widget | Get Child Widget | rename (done, step 8) | Component widget in a named slot; invalid handle when empty. |
| new:Engine::UI::Widget::element | (none) | Engine::UI::Widget::element | element(widget: Widget, name: String) -> WidgetElement | Get Widget Element | new (owner) (done, step 8) | Owner answer 55: the way to obtain the `WidgetElement` handle delivered by widget events, by designer element name. Invalid handle when no such element. |
| (new) | | Engine::UI::Widget::focusedElement | focusedElement(widget: Widget) -> WidgetElement | Get Focused Element | add (widget gaps) | Where the keyboard and gamepad are; invalid when in another widget, nowhere, or this widget is hidden. |
| cpp:ScriptApi::addWidgetChild | addWidgetChild(world, content, widgetId, parentName, assetPath) -> int | Engine::UI::WidgetElement::addChild | — | — | merge into Engine::UI::WidgetElement::addChild (done, step 8) | 64-bit InstanceId no longer narrowed: handle holds it. |
| cpp:ScriptApi::removeWidgetChild | removeWidgetChild(world, widgetId, childId) -> bool | Engine::UI::Widget::removeChild | — | — | merge into Engine::UI::Widget::removeChild (done, step 8) | |
| cpp:ScriptApi::clearWidgetChildren | clearWidgetChildren(world, widgetId, parentName) -> int | Engine::UI::Widget::clearChildren | — | — | merge into Engine::UI::Widget::clearChildren (done, step 8) | |
| cpp:ScriptApi::childWidget | childWidget(world, widgetId, element) -> uint32_t | Engine::UI::Widget::child | — | — | merge into Engine::UI::Widget::child (done, step 8) | Returned an instance id typed uint32_t; now a Widget handle. |
| widget.setListCount | setListCount(widget: Ref, list: String, count: Int) -> ok: Bool; exec | Engine::UI::Widget::setListCount | setListCount(widget: Widget, list: String, count: int) -> bool | Set List Count | keep (done, step 8) | ListView virtualization; rows filled via onRowBind; safe inside onRowBind (next frame). |
| widget.listCount | listCount(widget: Ref, list: String) -> count: Int; pure | Engine::UI::Widget::listCount | listCount(widget: Widget, list: String) -> int | Get List Count | keep (done, step 8) | Last count passed to setListCount. |
| widget.listRow | listRow(widget: Ref, list: String, index: Int) -> row: Ref; pure | Engine::UI::Widget::listRow | listRow(widget: Widget, list: String, index: int) -> Widget | Get List Row | keep (done, step 8) | Invalid handle when scrolled out; do not cache (rows are reused). |
| widget.refreshList | refreshList(widget: Ref, list: String) -> ok: Bool; exec | Engine::UI::Widget::refreshList | refreshList(widget: Widget, list: String) -> bool | Refresh List | keep (done, step 8) | Selection is by index and does not follow data after sort/filter. |
| widget.setListSelected | setListSelected(widget: Ref, list: String, index: Int, selected: Bool) -> ok: Bool; exec | Engine::UI::Widget::setListSelected | setListSelected(widget: Widget, list: String, index: int, selected: bool) -> bool | Set List Selected | keep (done, step 8) | Index -1 clears; no-op when the list mode is `ListSelectionMode::None` (see `selectionMode`). |
| widget.listSelected | listSelected(widget: Ref, list: String) -> index: Int; pure | Engine::UI::Widget::selectedIndex | selectedIndex(widget: Widget, list: String) -> int | Get List Selected | rename (done, step 8) | -1 when none (verified in EngineApi.h); lowest index with Multiple selection. |
| widget.scrollListToItem | scrollListToItem(widget: Ref, list: String, index: Int) -> ok: Bool; exec | Engine::UI::Widget::scrollListToItem | scrollListToItem(widget: Widget, list: String, index: int) -> bool | Scroll List To Item | keep (done, step 8) | |
| new:Engine::UI::Widget::selectionMode | (none, designer-only property today) | Engine::UI::Widget::selectionMode | selectionMode(widget: Widget, list: String) -> ListSelectionMode | Get List Selection Mode | new (owner) (done, step 8) | Owner answer 55: list mode is the typed enum `ListSelectionMode` (None, Single, Multiple) instead of the designer's string. |
| new:Engine::UI::Widget::setSelectionMode | (none) | Engine::UI::Widget::setSelectionMode | setSelectionMode(widget: Widget, list: String, mode: ListSelectionMode) -> bool | Set List Selection Mode | new (owner) (done, step 8) | Gives the enum a script-side use; switching to None clears the selection. False when the list is unknown. |
| cpp:ScriptApi::setListCount | setListCount(world, widgetId, listName, count) -> bool | Engine::UI::Widget::setListCount | — | — | merge into Engine::UI::Widget::setListCount (done, step 8) | |
| cpp:ScriptApi::listCount | listCount(world, widgetId, listName) -> int | Engine::UI::Widget::listCount | — | — | merge into Engine::UI::Widget::listCount (done, step 8) | |
| cpp:ScriptApi::listRow | listRow(world, widgetId, listName, index) -> int | Engine::UI::Widget::listRow | — | — | merge into Engine::UI::Widget::listRow (done, step 8) | |
| cpp:ScriptApi::refreshList | refreshList(world, widgetId, listName) -> bool | Engine::UI::Widget::refreshList | — | — | merge into Engine::UI::Widget::refreshList (done, step 8) | |
| cpp:ScriptApi::setListSelected | setListSelected(world, widgetId, listName, index, selected) -> bool | Engine::UI::Widget::setListSelected | — | — | merge into Engine::UI::Widget::setListSelected (done, step 8) | |
| cpp:ScriptApi::listSelected | listSelected(world, widgetId, listName) -> int | Engine::UI::Widget::selectedIndex | — | — | merge into Engine::UI::Widget::selectedIndex (done, step 8) | Proposals suggested selectedRow; `selectedIndex` chosen (matches the setter's `index`). |
| cpp:ScriptApi::scrollListToItem | scrollListToItem(world, widgetId, listName, index) -> bool | Engine::UI::Widget::scrollListToItem | — | — | merge into Engine::UI::Widget::scrollListToItem (done, step 8) | |

Animation. Two families with distinct names: property tweens (`animate*`, `stopAnimation`, all on `WidgetElement`) and authored timeline clips (`playClip*`, `stopClip`, `isClipPlaying`). `stopAllAnimations` stops both, `restoreOriginalState` reverts.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| widget.animate | animate(widget: Ref, element: String, property: WidgetProperty, to: Float, seconds: Float, easing: String) -> ok: Bool; exec | Engine::UI::WidgetElement::animate | animate(property: WidgetProperty, to: float, seconds: float, ease: UIEase) -> bool | Animate Number | rename (done, step 8) | Easing string becomes `UIEase`. `property` is a `WidgetProperty` (owner answer 55); the element is the receiver (owner, nicer forms: the Widget-level row with an element-name parameter merged into `WidgetElement::animate`; `widget.element(name).animate(...)`). Seconds 0 writes immediately; new tween replaces the old from the current value. |
| widget.animateColor | animateColor(widget: Ref, element, property, to: Color, seconds, easing: String) -> ok: Bool | Engine::UI::WidgetElement::animateColor | animateColor(property: WidgetProperty, to: Color, seconds: float, ease: UIEase) -> bool | Animate Color | rename (done, step 8) | Kept as separate name (Lua/Python have no overloads); C++ may also offer `animate` overloads. |
| widget.animateVec2 | animateVec2(widget: Ref, element, property, to: Vec2, seconds, easing: String) -> ok: Bool | Engine::UI::WidgetElement::animateVec2 | animateVec2(property: WidgetProperty, to: Vec2, seconds: float, ease: UIEase) -> bool | Animate Vec2 | rename (done, step 8) | HC display name was "Animate Position", misleading (also Size); renamed to "Animate Vec2". |
| widget.stopAnimation | stopAnimation(widget: Ref, element: String, property: WidgetProperty) -> stopped: Int; exec | Engine::UI::WidgetElement::stopAnimation | stopAnimation(property: WidgetProperty) -> int | Stop Animating Property | rename (done, step 8) | Renamed to avoid clashing with the clip stop; no property = whole element (backlog A: C++ `stopAnimation(element)`, Lua/Python leave it off, HorizonCode `UI.WidgetElement.stopAllAnimations` "Stop All Element Animations"); no finished event; value stays. |
| widget.playAnimation | playAnimation(widget: Ref, animation: String, restoreAfterCompleted: Bool, direction: String) -> ok: Bool; exec | Engine::UI::Widget::playClip | playClip(widget: Widget, clip: String, restoreAfterCompleted: bool, direction: WidgetAnimDirection) -> bool | Play Animation | rename (done, step 8) | Clip's own Loop flag decides. Direction string today "Forward"/"Backward"/"Ping Pong", unknown fell back to Forward. |
| widget.playAnimationLooped | playAnimationLooped(widget: Ref, animation: String, loop: Bool, direction: String) -> ok: Bool; exec | Engine::UI::Widget::playClipLooped | playClipLooped(widget: Widget, clip: String, loop: bool, direction: WidgetAnimDirection) -> bool | Play Animation Looped | rename (done, step 8) | Explicit loop override; kept separate from playClip to preserve the no-override semantics. |
| widget.stopAnimationClip | stopAnimationClip(widget: Ref, animation: String) -> stopped: Int; exec | Engine::UI::Widget::stopClip | stopClip(widget: Widget, clip: String) -> int | Stop Animation | rename (done, step 8) | Empty name stops all clips of the widget; no finished event. |
| widget.isPlayingAnimation | isPlayingAnimation(widget: Ref, animation: String) -> playing: Bool; pure | Engine::UI::Widget::isClipPlaying | isClipPlaying(widget: Widget, clip: String) -> bool | Is Animation Playing | rename (done, step 8) | |
| widget.stopAllAnimations | stopAllAnimations(widget: Ref) -> stopped: Int; exec | Engine::UI::Widget::stopAllAnimations | stopAllAnimations(widget: Widget) -> int | Stop All Animations | keep (done, step 8) | Equals stopClip("") + stopPropertyAnimation per element; values stay. |
| widget.restoreOriginalState | restoreOriginalState(widget: Ref) -> restored: Int; exec | Engine::UI::Widget::restoreOriginalState | restoreOriginalState(widget: Widget) -> int | Restore Original State | keep (done, step 8) | Stops everything and restores pre-animation values. |
| cpp:ScriptApi::animateNumber | animateNumber(world, widgetId, elemName, prop, to: float, seconds, easing: string) -> bool | Engine::UI::WidgetElement::animate | — | — | merge into Engine::UI::WidgetElement::animate (done, step 8) | `animateFloat` rename dropped, registry name `animate` kept. |
| cpp:ScriptApi::animateColor | animateColor(world, widgetId, elemName, prop, to: vec4, seconds, easing) -> bool | Engine::UI::WidgetElement::animateColor | — | — | merge into Engine::UI::WidgetElement::animateColor (done, step 8) | |
| cpp:ScriptApi::animateVec2 | animateVec2(world, widgetId, elemName, prop, to: vec2, seconds, easing) -> bool | Engine::UI::WidgetElement::animateVec2 | — | — | merge into Engine::UI::WidgetElement::animateVec2 (done, step 8) | |
| cpp:ScriptApi::stopAnimation | stopAnimation(world, widgetId, elemName, prop) -> int | Engine::UI::WidgetElement::stopAnimation | — | — | merge into Engine::UI::WidgetElement::stopAnimation (done, step 8) | |
| cpp:ScriptApi::stopAllAnimations | stopAllAnimations(world, widgetId) -> int | Engine::UI::Widget::stopAllAnimations | — | — | merge into Engine::UI::Widget::stopAllAnimations (done, step 8) | |
| cpp:ScriptApi::restoreOriginalState | restoreOriginalState(world, widgetId) -> int | Engine::UI::Widget::restoreOriginalState | — | — | merge into Engine::UI::Widget::restoreOriginalState (done, step 8) | |
| cpp:ScriptApi::playClip | playClip(world, widgetId, clip, loop: bool, direction: string) -> bool | Engine::UI::Widget::playClipLooped | — | — | merge into Engine::UI::Widget::playClipLooped (done, step 8) | This one passes the loop override, so it is the `Looped` survivor (not `playClip`). |
| cpp:ScriptApi::playClipAsAuthored | playClipAsAuthored(world, widgetId, clip, restore, direction) -> bool | Engine::UI::Widget::playClip | — | — | merge into Engine::UI::Widget::playClip (done, step 8) | |
| cpp:ScriptApi::stopClip | stopClip(world, widgetId, clip) -> int | Engine::UI::Widget::stopClip | — | — | merge into Engine::UI::Widget::stopClip (done, step 8) | |
| cpp:ScriptApi::isClipPlaying | isClipPlaying(world, widgetId, clip) -> bool | Engine::UI::Widget::isClipPlaying | — | — | merge into Engine::UI::Widget::isClipPlaying (done, step 8) | |

Widget events (HorizonCode engine events, hook `onX`, delivered to the widget graph). `element` is a `WidgetElement` handle (`elem=true` rows, owner answer 55), replacing the old element index; compare it with `widget.element(name)`. Exec events carry no payload; `elem=false` events go to the whole graph.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| event:PreConstruct | onPreConstruct() exec, elem=false | Engine::UI::Widget::onPreConstruct | onPreConstruct() -> void | PreConstruct | keep (done, step 8) | Runs before any Construct of host and embeds. |
| event:OnClicked | onClicked() exec, elem=true | Engine::UI::Widget::onClicked | onClicked(element: WidgetElement) -> void | OnClicked | keep (done, step 8) | |
| event:OnPressed | onPressed() exec, elem=true | Engine::UI::Widget::onPressed | onPressed(element: WidgetElement) -> void | OnPressed | keep (done, step 8) | |
| event:OnReleased | onReleased() exec, elem=true | Engine::UI::Widget::onReleased | onReleased(element: WidgetElement) -> void | OnReleased | keep (done, step 8) | |
| event:OnHovered | onHovered() exec, elem=true | Engine::UI::Widget::onHoverEnter | onHoverEnter(element: WidgetElement) -> void | OnHoverEnter | rename (done, step 8) | Owner answer 104: merged with OnMouseEnter (both fire at the same moment, verified before the merge). The old HC names OnHovered/OnMouseEnter load as OnHoverEnter. Lua/Python: a widget's events go only to the script instance that created it (UI.Widget.create inside one of its callbacks), so an entity script's entity-UI `onHoverEnter(self)` and a widget's `onHoverEnter(self, element)` share the name without crossing (leader, backlog B). |
| event:OnUnhovered | onUnhovered() exec, elem=true | Engine::UI::Widget::onHoverExit | onHoverExit(element: WidgetElement) -> void | OnHoverExit | rename (done, step 8) | Owner answer 104: merged with OnMouseLeave. The old HC names OnUnhovered/OnMouseLeave load as OnHoverExit. |
| event:OnMouseEnter | onMouseEnter() exec, elem=true | Engine::UI::Widget::onHoverEnter | — | — | merge into Engine::UI::Widget::onHoverEnter (done, step 8) | Owner answer 104: duplicate of OnHovered. |
| event:OnMouseLeave | onMouseLeave() exec, elem=true | Engine::UI::Widget::onHoverExit | — | — | merge into Engine::UI::Widget::onHoverExit (done, step 8) | Owner answer 104: duplicate of OnUnhovered. |
| event:OnFocused | onFocused() exec, elem=true | Engine::UI::Widget::onFocused | onFocused(element: WidgetElement) -> void | OnFocused | keep (done, step 8) | |
| event:OnUnfocused | onUnfocused() exec, elem=true | Engine::UI::Widget::onUnfocused | onUnfocused(element: WidgetElement) -> void | OnUnfocused | keep (done, step 8) | |
| event:OnTextChanged | onTextChanged(String) elem=true | Engine::UI::Widget::onTextChanged | onTextChanged(element: WidgetElement, text: String) -> void | OnTextChanged | keep (done, step 8) | |
| event:OnTextCommitted | onTextCommitted(String) elem=true | Engine::UI::Widget::onTextCommitted | onTextCommitted(element: WidgetElement, text: String) -> void | OnTextCommitted | keep (done, step 8) | Enter or blur. |
| event:OnValueChanged | onValueChanged(Float) elem=true | Engine::UI::Widget::onValueChanged | onValueChanged(element: WidgetElement, value: float) -> void | OnValueChanged | keep (done, step 8) | |
| event:OnCheckChanged | onCheckChanged(Bool) elem=true | Engine::UI::Widget::onCheckChanged | onCheckChanged(element: WidgetElement, checked: bool) -> void | OnCheckChanged | keep (done, step 8) | |
| event:OnSelectionChanged | onSelectionChanged(Int) elem=true | Engine::UI::Widget::onSelectionChanged | onSelectionChanged(element: WidgetElement, index: int) -> void | OnSelectionChanged | keep (done, step 8) | |
| event:OnDateChanged | onDateChanged(String) elem=true | Engine::UI::Widget::onDateChanged | onDateChanged(element: WidgetElement, date: String) -> void | OnDateChanged | keep (done, step 8) | ISO "YYYY-MM-DD"; switch to a Core::DateTime date type if one appears. |
| event:OnColorChanged | onColorChanged(Color) elem=true | Engine::UI::Widget::onColorChanged | onColorChanged(element: WidgetElement, color: Color) -> void | OnColorChanged | keep (done, step 8) | |
| event:OnAnimationFinished | onAnimationFinished(String) elem=true | Engine::UI::Widget::onAnimationFinished | onAnimationFinished(element: WidgetElement, property: WidgetProperty) -> void | OnAnimationFinished | keep (done, step 8) | Property tween finished (not Animation::Animator). `property` is a WidgetProperty (owner answer 55); HorizonCode's Event node carries it as Property (backlog A). |
| event:OnClipFinished | onClipFinished(String) elem=false | Engine::UI::Widget::onClipFinished | onClipFinished(clip: String) -> void | OnClipFinished | keep (done, step 8) | No element by design. Lua/Python: `onClipFinished(self, widget, clip)`, the Engine.Widget first so a script with several widgets tells them apart (leader, backlog B). |
| event:OnRowBind | onRowBind(Int) elem=true | Engine::UI::Widget::onRowBind | onRowBind(element: WidgetElement, item: int) -> void | OnRowBind | keep (done, step 8) | ListView asks to fill one row (item index). |
| event:OnRowActivated | onRowActivated(Int) elem=true | Engine::UI::Widget::onRowActivated | onRowActivated(element: WidgetElement, item: int) -> void | OnRowActivated | keep (done, step 8) | |
| event:OnHeaderClicked | onHeaderClicked(Int) elem=true | Engine::UI::Widget::onHeaderClicked | onHeaderClicked(element: WidgetElement, column: int) -> void | OnHeaderClicked | keep (done, step 8) | |
| event:OnNodeToggled | onNodeToggled(Int) elem=true | Engine::UI::Widget::onNodeToggled | onNodeToggled(element: WidgetElement, node: int) -> void | OnNodeToggled | keep (done, step 8) | |
| event:OnRightClicked | onRightClicked() exec, elem=true | Engine::UI::Widget::onRightClicked | onRightClicked(element: WidgetElement) -> void | OnRightClicked | keep (done, step 8) | |
| event:OnFileDropped | onFileDropped(String) elem=true | Engine::UI::Widget::onFileDropped | onFileDropped(element: WidgetElement, path: String) -> void | OnFileDropped | keep (done, step 8) | One event per file; bubbles. |
| event:OnLinkClicked | onLinkClicked(String) elem=true | Engine::UI::Widget::onLinkClicked | onLinkClicked(element: WidgetElement, linkId: String) -> void | OnLinkClicked | keep (done, step 8) | |
| event:OnDragStarted | onDragStarted() exec, elem=true | Engine::UI::Widget::onDragStarted | onDragStarted(element: WidgetElement) -> void | OnDragStarted | keep (done, step 8) | |
| event:OnDragMoved | onDragMoved(Vec2) elem=true | Engine::UI::Widget::onDragMoved | onDragMoved(element: WidgetElement, position: Vec2) -> void | OnDragMoved | keep (done, step 8) | Pointer in source canvas units. |
| event:OnDragEnded | onDragEnded(Bool) elem=true | Engine::UI::Widget::onDragEnded | onDragEnded(element: WidgetElement, accepted: bool) -> void | OnDragEnded | keep (done, step 8) | |
| event:OnDragEnter | onDragEnter(String) elem=true | Engine::UI::Widget::onDragEnter | onDragEnter(element: WidgetElement, payload: String) -> void | OnDragEnter | keep (done, step 8) | |
| event:OnDragLeave | onDragLeave() exec, elem=true | Engine::UI::Widget::onDragLeave | onDragLeave(element: WidgetElement) -> void | OnDragLeave | keep (done, step 8) | |
| event:OnDrop | onDrop(String) elem=true | Engine::UI::Widget::onDrop | onDrop(element: WidgetElement, payload: String) -> void | OnDrop | keep (done, step 8) | |
| event:OnDismissed | onDismissed() exec, elem=false | Engine::UI::Widget::onDismissed | onDismissed() -> void | OnDismissed | keep (done, step 8) | Moved from the proposed Dialog home: fires on the widget's own graph when a modal/popup/menu layer closes. Lua/Python: `onDismissed(self, widget)` (Engine.Widget, leader, backlog B). |

### WidgetElement methods (owner: add them)

`WidgetElement` is the handle for one designer element inside a widget (owner answer 55). Obtained with `widget.element(name)` or as the first argument of every widget event. Wraps the designer element `HE::UIElement` (`name` at UIElement.h:393, `parentId` :392, ComboBox options in the property `list` :150). NEEDS ENGINE WORK for every row that writes: `WidgetManager` has no script-facing element setters today (the registry only has `widget.*` rows for children, lists and animation), so each row below needs a registry row plus read/write by property on the live element.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::UI::WidgetElement::name | - | Engine::UI::WidgetElement::name | WidgetElement.name() -> String | Get Element Name | new (owner) (done, step 8) | The designer name; reads `UIElement::name`. No engine work. |
| new:Engine::UI::WidgetElement::parent | - | Engine::UI::WidgetElement::parent | WidgetElement.parent() -> WidgetElement | Get Element Parent | new (owner) (done, step 8) | Wraps `UIElement::parentId` (0 = direct child of the canvas, returns an invalid handle then). |
| new:Engine::UI::WidgetElement::text | - | Engine::UI::WidgetElement::text | WidgetElement.text() -> String | Get Element Text | new (owner) (done, step 8) | Text of a Text/Button/TextInput/Label element; empty for others. |
| new:Engine::UI::WidgetElement::setText | - | Engine::UI::WidgetElement::setText | WidgetElement.setText(text: String) -> void | Set Element Text | new (owner) (done, step 8) | Same elements as `text()`. Not the Hud `setText` (that one is an entity). |
| new:Engine::UI::WidgetElement::setVisible | - | Engine::UI::WidgetElement::setVisible | WidgetElement.setVisible(visible: bool) -> void | Set Element Visible | new (owner) (done, step 8) | Writes the element's visibility; hiding a container hides its children. |
| (new) | | Engine::UI::WidgetElement::isEnabled | WidgetElement.isEnabled() -> bool | Is Element Enabled | add (widget gaps) | The element's own Enabled; a disabled parent does not show here. |
| (new) | | Engine::UI::WidgetElement::setEnabled | WidgetElement.setEnabled(enabled: bool) -> void | Set Element Enabled | add (widget gaps) | Off: it and its children are dimmed and take no clicks, keys or focus. |
| (new) | | Engine::UI::WidgetElement::opacity | WidgetElement.opacity() -> float | Get Element Opacity | add (widget gaps) | Render Opacity, 0..1. |
| (new) | | Engine::UI::WidgetElement::setOpacity | WidgetElement.setOpacity(opacity: float) -> void | Set Element Opacity | add (widget gaps) | Clamped; stops a tween running on it. An element drawn with a material ignores it (shader). |
| (new) | | Engine::UI::WidgetElement::setImage | WidgetElement.setImage(texture: Asset<Texture>) -> bool | Set Element Image | add (widget gaps) | Image, Panel, Button. Empty clears; false, and nothing changes, without a picture slot or when the texture does not load. A material covers it. |
| (new) | | Engine::UI::WidgetElement::setMaterial | WidgetElement.setMaterial(material: Asset<Material>) -> bool | Set Element Material | add (widget gaps) | Empty clears; false as for `setImage`. |
| (new) | | Engine::UI::WidgetElement::setFont | WidgetElement.setFont(font: Asset<Font>) -> bool | Set Element Font | add (widget gaps) | Elements with text; a Button's caption is a Text element of its own. Empty = default font; false as for `setImage`. |
| (new) | | Engine::UI::WidgetElement::focus | WidgetElement.focus() -> bool | Focus Element | add (widget gaps) | Call it after show/showModal/openPopup. False when the arrow keys could not reach it either, or another layer holds the input. |
| new:Engine::UI::WidgetElement::setItems | - | Engine::UI::WidgetElement::setItems | WidgetElement.setItems(items: List<String>) -> void | Set Element Items | new (owner) (done, step 8) | ComboBox options (property `list`); keeps the selection index if it still fits, else clears it. A ListView holds a count, not items: use `Widget::setListCount` there. |
| new:Engine::UI::WidgetElement::selectedIndex | - | Engine::UI::WidgetElement::selectedIndex | WidgetElement.selectedIndex() -> int | Get Selected Index | new (owner) (done, step 8) | ComboBox / ListView selection; -1 when nothing is selected. |
| new:Engine::UI::WidgetElement::selectedText | - | Engine::UI::WidgetElement::selectedText | WidgetElement.selectedText() -> String | Get Selected Text | new (owner) (done, step 8) | The ComboBox option at `selectedIndex()`; empty when none. |
| new:Engine::UI::WidgetElement::value | - | Engine::UI::WidgetElement::value | WidgetElement.value() -> float | Get Element Value | new (owner) (done, step 8) | Slider / ProgressBar / SpinBox value. |
| new:Engine::UI::WidgetElement::setValue | - | Engine::UI::WidgetElement::setValue | WidgetElement.setValue(value: float) -> void | Set Element Value | new (owner) (done, step 8) | Fires `onValueChanged` only for user input, not for this call (loop guard). Open question for the owner if it should fire. |
Rows merged in from Widget (owner, nicer forms): `addChild`, `animate`, `animateColor`, `animateVec2` and `stopAnimation` are WidgetElement methods; their Old-id rows are in the Widget and Animation tables above (marked merge into `Engine::UI::WidgetElement::...`).

## Theme

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| theme.set | set(themeAsset: String) -> ok: Bool; exec | Engine::UI::Theme::set | set(theme: Asset<ThemeAsset>) -> bool | Set Theme | rename (done, step 8) | Colour-role bindings update immediately; false if asset missing/unreadable. Log prefix "theme.set:" must follow the new path. |
| theme.setMode | setMode(mode: String) -> void; exec | Engine::UI::Theme::setPreference | setPreference(preference: ThemePreference) -> void | Set Theme Mode | rename (done, step 8) | Sets the PREFERENCE (rule), pairs with `preference()`. Invalid-string case disappears. Persisted by NAME, keep the name mapping for save files. |
| theme.getMode | mode() -> mode: String; pure (default "Dark") | Engine::UI::Theme::mode | mode() -> ThemeMode | Get Theme Mode | keep (done, step 8) | Resolved mode, never System. |
| theme.getPreference | preference() -> preference: String; pure (default "System") | Engine::UI::Theme::preference | preference() -> ThemePreference | Get Theme Preference | keep (done, step 8) | |
| theme.setFontScale | setFontScale(scale: Float) -> void; exec | Engine::UI::Theme::setFontScale | setFontScale(scale: float) -> void | Set Text Size | keep (done, step 8) | 1 = authored, clamped 0.5..3; scales text only. |
| theme.getFontScale | fontScale() -> scale: Float; pure (default 1.0) | Engine::UI::Theme::fontScale | fontScale() -> float | Get Text Size | keep (done, step 8) | Returns the clamped value in effect. |
| cpp:ScriptApi::setTheme | setTheme(world, content, path) -> bool | Engine::UI::Theme::set | — | — | merge into Engine::UI::Theme::set (done, step 8) | |
| cpp:ScriptApi::setThemeMode | setThemeMode(world, mode: string) | Engine::UI::Theme::setPreference | — | — | merge into Engine::UI::Theme::setPreference (done, step 8) | Also used by the editor dropdown (HcEditorUtil.cpp:1938). |
| cpp:ScriptApi::themeMode | themeMode(world) -> string | Engine::UI::Theme::mode | — | — | merge into Engine::UI::Theme::mode (done, step 8) | |
| cpp:ScriptApi::themePreference | themePreference(world) -> string | Engine::UI::Theme::preference | — | — | merge into Engine::UI::Theme::preference (done, step 8) | |
| cpp:ScriptApi::setFontScale | setFontScale(world, scale) | Engine::UI::Theme::setFontScale | — | — | merge into Engine::UI::Theme::setFontScale (done, step 8) | |
| cpp:ScriptApi::fontScale | fontScale(world) -> float | Engine::UI::Theme::fontScale | — | — | merge into Engine::UI::Theme::fontScale (done, step 8) | |

## Cursor

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cursor.setVisible | setVisible(show: Bool) -> void; exec | Engine::UI::Cursor::setVisible | setVisible(visible: bool) -> void | Set Cursor Visible | rename (done, step 8) | Process-wide (not per window). Param `show` becomes `visible`. Survivor of all show/hide cursor rows. Check overlap with Input::Mouse capture/lock. |
| new:Engine::UI::Cursor::isVisible | (none) | Engine::UI::Cursor::isVisible | isVisible() -> bool | Is Cursor Visible | new (owner) (done, step 8) | Getter paired with `setVisible`. The `cursor` group must also be registered in `isScriptGroup` so Lua/Python reach it (it was only reachable through the flat `showCursor`/`hideCursor`). |
| lua:showCursor | horizon.showCursor() (ScriptContext 1-640) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | showCursor/hideCursor collapse into setVisible(bool). |
| lua:hideCursor | horizon.hideCursor() (ScriptContext 1-640) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | |
| lua:showCursor | horizon.showCursor() (ScriptContext 641-1280) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | Duplicate id, second listing. |
| lua:hideCursor | horizon.hideCursor() (ScriptContext 641-1280) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | Duplicate id, second listing. |
| python:showCursor | showCursor() (PyScriptBackend 1-580) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | |
| python:hideCursor | hideCursor() (PyScriptBackend 1-580) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | |
| python:showCursor | showCursor() (PyScriptBackend 581-1160) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | Duplicate id, second listing. |
| python:hideCursor | hideCursor() (PyScriptBackend 581-1160) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | Duplicate id, second listing. |
| cpp:ScriptApi::setCursorVisible | setCursorVisible(show: bool) | Engine::UI::Cursor::setVisible | — | — | merge into Engine::UI::Cursor::setVisible (done, step 8) | No-op without a host hook. |
| cpp:ScriptApi::setCursorHook | setCursorHook(hook: std::function<void(bool)>) | (HE-internal) | — | — | remove (done, step 8) | Host wiring (GameApplication, EditorApplication); stays HE-internal, not in Engine::. |
| ui.pointerOverUI | pointerOverUI() -> over: Bool; pure | Engine::UI::Cursor::isPointerOverUI | isPointerOverUI() -> bool | Is Pointer Over UI | rename (done, step 8) | Placed in Cursor: it covers entity UI and widgets, so neither Hud nor Widget fits. Per-frame snapshot; false without world or while the mouse is captured. Survivor of both pointerOverUI rows. |
| cpp:ScriptApi::pointerOverUI | pointerOverUI(world) -> bool | Engine::UI::Cursor::isPointerOverUI | — | — | merge into Engine::UI::Cursor::isPointerOverUI (done, step 8) | Proposed as Widget::isPointerOver; unified here. |

## Dialog

Native blocking OS dialogs (script thread blocks, SDL events pumped). Widget layers are in `Widget`.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| dialog.message | message(title: String, text: String, kind: Int) -> void; exec, blocking | Engine::UI::Dialog::showMessage | showMessage(title: String, text: String, kind: MessageKind) -> void | Show Message Dialog | rename (done, step 8) | `kind` int 0/1/2 becomes `MessageKind`; any other int used to mean info. Hidden mode (HE_HIDDEN_WINDOW): only logs. |
| dialog.confirm | confirm(title, text, affirmative, negative) -> confirmed: Bool; exec, blocking | Engine::UI::Dialog::confirm | confirm(title: String, text: String, affirmative: String, negative: String) -> bool | Show Confirm Dialog | keep (done, step 8) | Empty labels default "OK"/"Cancel"; true = first button (Return); hidden mode and SDL failure answer false. |
| dialog.openFile | openFile(filter: String) -> path: String; exec, blocking | Engine::UI::Dialog::openFile | openFile(filter: String) -> String | Open File Dialog | keep (done, step 8) | Filter "Name:ext1;ext2" or empty (free-form, not an enum). Empty string on cancel/error/5 min timeout. SIDE EFFECT: result is granted to FileSystem rows for the session (fs::grantPath); keep grantPath tied to the pickers only. Hidden mode is not handled (waits up to 5 min). |
| dialog.saveFile | saveFile(filter: String) -> path: String; exec, blocking | Engine::UI::Dialog::saveFile | saveFile(filter: String) -> String | Save File Dialog | keep (done, step 8) | Same grant side effect and filter format as openFile. |
| dialog.pickFolder | pickFolder() -> path: String; exec, blocking | Engine::UI::Dialog::pickFolder | pickFolder() -> String | Pick Folder Dialog | keep (done, step 8) | Everything inside the folder becomes reachable to FileSystem rows. |

## New enums

- `UIEase`: Linear, InQuad, OutQuad, InOutQuad, InCubic, OutCubic, InOutCubic, OutBack (matches engine `UIEase` order; old strings "Linear", "In Quad", ... "Out Back"; unknown name used to fall back to Linear). Used by `WidgetElement::animate/animateColor/animateVec2`.
- `WidgetAnimDirection`: Forward, Backward, PingPong (old strings "Forward", "Backward", "Ping Pong"). Used by `Widget::playClip/playClipLooped`.
- `ThemePreference`: Light, Dark, System. Used by `Theme::setPreference/preference`.
- `ThemeMode`: Light, Dark (resolved mode, never System). Used by `Theme::mode`.
- `WidgetProperty`: the animatable designer properties of a widget element (owner answer 55), generated from the designer's property table (examples: FontSize, Padding, Spacing, Corner Radius, Checked, plus opacity, colour and position/size properties). Replaces the `property: String` of `animate*`, `stopPropertyAnimation` and `onAnimationFinished`; the exact value list still has to be extracted from the element types.
- `ListSelectionMode`: None, Single, Multiple. Used by `Widget::selectionMode/setSelectionMode`.
- `MessageKind`: Info (0, also any other int before), Warning (1), Error (2). Used by `Dialog::showMessage`.

New handle types: `Engine::UI::Widget` (replaces P::Ref/int widget ids; has `isValid()`) and `Engine::UI::WidgetElement` (an element inside a widget, replaces the element index in widget events; has `isValid()`, obtained from `widget.element(name)`).

## Moved to other modules

None. `Hud::setMaterialParam` stays in UI (it targets the UIImage's material) but is a merge candidate with Rendering::Material, see below.

## Classes

- `Engine::UI::Widget`: base class of every widget script (also the handle type). Overridable: lifecycle `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick(dt)`, and every `Widget::on*` event (`onClicked(element)`, `onValueChanged(element, value)`, `onSelectionChanged(element, index)`, `onAnimationFinished(property)`, ...). Native C++ widgets derive from it directly (`class Hud : public UI::Widget`). NEEDS ENGINE WORK for the native base: a widget script today is a HorizonCode/Python/Lua instance only; `element(name)` is already a method form of a Widget row; `addChild` and the property tweens live on `WidgetElement`.

## Handles (member functions)

The free functions above stay. Methods are the second door in: same function, receiver = first parameter. Static rows (`create`, `isDesignTime`, `closeTopLayer`, `ofScript`, all Theme/Cursor/Dialog rows) have no receiver and stay free-only. No polling functions exist in this module (nothing for R4); the Widget events above are already events.

- **Entity** (Hud rows, accessor `entity.ui()`):
  - `entity.ui().text()` / `entity.ui().setText(text)` <= `Hud::text(entity)` / `Hud::setText(entity, text)`
  - `entity.ui().color()` / `setColor(color)`, `isVisible()` / `setVisible(visible)`, `position()` / `setPosition(position)`, `size()` / `setSize(size)`, `setMaterialParam(name, value)`: same pattern for every other Hud row.
- **Widget** (every `Widget::` row whose first parameter is `widget`):
  - Lifecycle and layers: `widget.destroy()`, `widget.show()`, `widget.hide()`, `widget.isVisible()`, `widget.setZOrder(z)`, `widget.callFunction(name)`, `widget.showModal()`, `widget.openPopup(position)`, `widget.openPopupAtPointer()`.
  - Children: `widget.removeChild(child)`, `widget.clearChildren(parent)`, `widget.child(element)`, `widget.element(name)` (returns a `WidgetElement`, see "WidgetElement methods"; `element.addChild(template)`, `element.animate(property, to, seconds, ease)`, `animateColor`, `animateVec2` and `stopAnimation(property)` live there; the element methods are the second door for `name()`, `text()`, `setText(t)`, `setVisible(v)`, `setItems(list)`, `selectedIndex()`, `selectedText()`, `value()`, `setValue(v)`, `parent()`, `isEnabled()`, `setEnabled(v)`, `opacity()`, `setOpacity(v)`, `setImage(texture)`, `setMaterial(material)`, `setFont(font)`, `focus()`), `widget.focusedElement()`.
  - Lists: `widget.setListCount(list, count)`, `widget.listCount(list)`, `widget.listRow(list, index)`, `widget.refreshList(list)`, `widget.setListSelected(list, index, selected)`, `widget.selectedIndex(list)`, `widget.scrollListToItem(list, index)`, `widget.selectionMode(list)` / `widget.setSelectionMode(list, mode)`. A returned row is itself a Widget, so `widget.listRow("Items", 3).child("Title")` chains.
  - Animation (clips only; the property tweens live on `WidgetElement`): `playClip(clip, restoreAfterCompleted, direction)`, `playClipLooped(clip, loop, direction)`, `stopClip(clip)`, `isClipPlaying(clip)`, `stopAllAnimations()`, `restoreOriginalState()`.
  - `widget.isValid()` is the handle's own method (invalid handle = failure, old id 0).

## Lua/Python handler arguments (step 8, backlogs A and B; tested)

Widget events go through `callRpc` to the script instance that created the widget only (backlog B), camelCase in both languages:

- Element events carry the sender first as an `Engine.WidgetElement`: `onClicked(self, element)`, `onHoverEnter(self, element)`, `onTextChanged(self, element, text)`, `onValueChanged(self, element, value)` …
- `onClipFinished(self, widget, clip)` and `onDismissed(self, widget)`: the `Engine.Widget` first (backlog B; before that the widget was not passed).
- Entity UI keeps `onHoverEnter(self)` without an element; the two never cross (see the OnHoverEnter row).
- Vec2 payloads (`onDragMoved`) are one `Engine.Vec2`.

Tests: `test_python_scripting.cpp` (widget events, backlog A), `test_scripting_binding.cpp` "handler argument shapes".

## Open questions for the owner

Closed: questions 1-4, 8-11 of the first pass follow the module recommendations (Cursor keeps `isPointerOverUI`, `Hud::setMaterialParam` stays in Hud, layers stay in Widget, file pickers stay in Dialog, `Cursor::isVisible` added, HC name "Animate Vec2", `Theme::set`, alpha defaults to 1). Questions 5 and 6 are answered by owner answers 104 and 55.

1. (done, backlog A: the argument is an object reference, not an Entity) `Widget::ofScript(Entity)` had no registry row (only `ScriptApi::widgetOfScript`); its argument is a script-instance id, verify it is an Entity. **Recommendation:** expose it as a real row once the argument is verified to be an Entity.
