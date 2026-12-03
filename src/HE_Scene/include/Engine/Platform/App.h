#pragma once
// Engine::Platform::App (docs/engine-api-inventory/Platform.md "App"): the
// application's own lifecycle. onInit/onShutdown are the Game Instance's events
// (Scripting::GameInstance).

namespace Engine::Platform::App {

// End the application. In the editor it stops play mode; an unbound host warns once.
void quit();
// Draw one more frame (an event-driven application). Silent where nothing is
// bound: a game draws every frame anyway.
void requestRedraw();
// Start with the machine (at login). Needs the project's "Run other programs"
// permission, checked first; silent when it is not granted.
void setAutostart(bool enabled);
// What the system has registered. No permission needed.
bool isAutostartEnabled();

} // namespace Engine::Platform::App
