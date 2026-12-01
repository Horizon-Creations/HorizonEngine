#pragma once
#include "HE_TOOLS_API.h"
#include <string>

// ─── C++ scaffold templates ──────────────────────────────────────────────────
// The literal SOURCE a generated C++ project compiles from: ProjectManager's
// scaffolding writers (scaffoldCppProject / writeNativeClass /
// writeNativeLevelScript) only pick a file name and drop these strings on disk.
// A stray character in one of them produces a project that does not build, so
// they live in their own translation unit.
namespace CppScaffold
{
	// Source/CMakeLists.txt (globs every *.cpp into the GameLogic library, adds the
	// engine-generated native-class registration and links the engine) and
	// Source/README.md.
	HE_TOOLS_API std::string cmakeLists(const std::string& projectName);
	// A NATIVE class (Thema 360): derives from the engine class `baseClass` names
	// ("Object", "Entity", "PlayerCharacter", "PlayerController", "GameInstance",
	// "Widget", "LevelScript") and starts with that class's typical events.
	HE_TOOLS_API std::string nativeClassBase(const std::string& baseClass);
	HE_TOOLS_API std::string nativeClassHeader(const std::string& className, const std::string& baseClass);
	HE_TOOLS_API std::string nativeClassSource(const std::string& className, const std::string& baseClass);
	HE_TOOLS_API std::string readme(const std::string& projectName);
}
