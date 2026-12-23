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
// The loading picture of a starting game (Project Settings, Splash): hold(true)
// from onBeginPlay on keeps it up although the game already runs and draws under
// it, hold(false) lets it go. It goes by itself 60 s after the engine is ready.
// Input is not heard while it is up. Silent where there is none: in the editor,
// and once it is gone.
void holdLoadingScreen(bool hold);
// Its bar, 0..1, for what the game loads by itself. From the first call on only
// the game moves it, and it never goes back.
void setLoadingProgress(float progress);
// Start with the machine (at login). Needs the project's "Run other programs"
// permission, checked first; silent when it is not granted.
void setAutostart(bool enabled);
// What the system has registered. No permission needed.
bool isAutostartEnabled();

} // namespace Engine::Platform::App
