#pragma once
#include <HorizonScene/ScriptContext.h>
#include <HorizonCode/HorizonCode.h>
#include <cstring>
#include <vector>

// A widget's events for Lua and Python (UI.md "Widget events"). A widget's own
// logic is a HorizonCode instance; the script instance that CREATED the widget
// (UI.Widget.create inside one of its callbacks, WidgetManager::scriptOwner)
// hears its events through callRpc, spelled like C++ (onClicked(self, element),
// onTextChanged(self, element, text), …), the element an Engine.WidgetElement it
// can compare with widget:element("Play"). Nobody else does: an entity script
// that made no widget keeps its entity-UI onHoverEnter(self) to itself. The
// widget's own onClipFinished(widget, clip) and onDismissed(widget) carry the
// Engine.Widget, so a script with several widgets tells them apart;
// onPreConstruct carries nothing.
//
// The app hands this to its WidgetManager (setScriptEventSink), which calls it
// for every engine event fired at a widget's script instance.
struct WidgetScriptEvents
{
    static void deliver(ScriptContext* scripts, const ScriptContext::InstanceMap& instances,
                        uint64_t owner, int widget, uint32_t element, const char* event,
                        const HorizonCode::Value& arg)
    {
        if (!scripts || instances.empty() || !event || !owner) return;
        const bool elementEvent = HorizonCode::engineEventHasElement(event);
        // Only the widget table: OnTimer, OnHttpResponse and the app's tray/menu
        // events reach scripts their own way.
        static const char* const kWidgetOwn[] = { "PreConstruct", "OnClipFinished", "OnDismissed" };
        bool own = false;
        for (const char* e : kWidgetOwn) own = own || std::strcmp(event, e) == 0;
        if (!elementEvent && !own) return;
        const HorizonCode::EngineEventDesc* d = HorizonCode::findEngineEvent(event);
        if (!d) return;
        // The owner, if it is still one of this session's instances.
        bool present = false;
        for (const auto& [entityId, inst] : instances) { (void)entityId; present = present || inst == owner; }
        if (!present) return;

        std::vector<HorizonCode::Value> args;
        if (elementEvent)
        {
            HorizonCode::Value e = HorizonCode::Value::ofInt(static_cast<int>(element));
            e.typeName = "handle:WidgetElement";
            args.push_back(std::move(e));
        }
        else if (std::strcmp(event, "PreConstruct") != 0)
        {
            HorizonCode::Value w = HorizonCode::Value::ofRef(static_cast<uint32_t>(widget));
            w.typeName = "handle:Widget";
            args.push_back(std::move(w));
        }
        if (!d->args.empty()) args.insert(args.end(), arg.items.begin(), arg.items.end());
        else if (d->arg != HorizonCode::PinType::Exec) args.push_back(arg);
        scripts->callRpc(owner, d->hook, args);
    }
};
