#pragma once
// Engine::Input::Touch: the fingers on a touch screen this frame (phones, tablets,
// touch monitors). A trackpad is not a touch screen and never shows up here. A tap
// also arrives as a left mouse click, so UI and click-driven games work unchanged;
// this is for what a mouse cannot say: several fingers, and which one is which.
#include <Engine/EngineTypes.h>

namespace Engine::Input::Touch {

// How many fingers are down right now.
int count();
// Where finger `index` (0 .. count()-1) is, from 0,0 at the window's top-left to
// 1,1 at its bottom-right. 0,0 for an index that is not down.
Vec2 position(int index);
// A number that stays with one finger from the frame it lands until it lifts, so
// a joystick can follow its own finger while others come and go. The index does
// not: it shifts when an earlier finger lifts. 0 for an index that is not down.
int id(int index);

} // namespace Engine::Input::Touch
