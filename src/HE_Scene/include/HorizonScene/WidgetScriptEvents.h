#pragma once
#include <HorizonScene/ScriptContext.h>
#include <HorizonCode/HorizonCode.h>
#include <cstring>
#include <vector>

// A widget's events for Lua and Python (UI.md "Widget events"). A widget's own
// logic is a HorizonCode instance; a script instance hears every widget's events
// the way it hears every water event: through callRpc, spelled like C++
// (onClicked(self, element), onTextChanged(self, element, text), …), the element
// an Engine.WidgetElement it can compare with widget:element("Play"). The
// widget's own three (onPreConstruct, onClipFinished(clip), onDismissed) carry
// no element, as in C++.
//
// The app hands this to its WidgetManager (setScriptEventSink), which calls it
// for every engine event fired at a widget's script instance.
struct WidgetScriptEvents
{
    static void deliver(ScriptContext* scripts, const ScriptContext::InstanceMap& instances,
                        uint32_t element, const char* event, const HorizonCode::Value& arg)
    {
        if (!scripts || instances.empty() || !event) return;
        const bool elementEvent = HorizonCode::engineEventHasElement(event);
        // Only the widget table: OnTimer, OnHttpResponse and the app's tray/menu
        // events reach scripts their own way.
        static const char* const kWidgetOwn[] = { "PreConstruct", "OnClipFinished", "OnDismissed" };
        bool own = false;
        for (const char* e : kWidgetOwn) own = own || std::strcmp(event, e) == 0;
        if (!elementEvent && !own) return;
        const HorizonCode::EngineEventDesc* d = HorizonCode::findEngineEvent(event);
        if (!d) return;

        std::vector<HorizonCode::Value> args;
        if (elementEvent)
        {
            HorizonCode::Value e = HorizonCode::Value::ofInt(static_cast<int>(element));
            e.typeName = "handle:WidgetElement";
            args.push_back(std::move(e));
        }
        if (!d->args.empty()) args.insert(args.end(), arg.items.begin(), arg.items.end());
        else if (d->arg != HorizonCode::PinType::Exec) args.push_back(arg);
        // A copy: a handler may spawn or destroy a scripted entity, which
        // changes the app's map while it is being walked.
        std::vector<ScriptEngine::InstanceId> targets;
        targets.reserve(instances.size());
        for (const auto& [entityId, inst] : instances) { (void)entityId; targets.push_back(inst); }
        for (const ScriptEngine::InstanceId inst : targets) scripts->callRpc(inst, d->hook, args);
    }
};
