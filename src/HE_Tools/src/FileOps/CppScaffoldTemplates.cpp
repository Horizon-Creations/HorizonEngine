#include "CppScaffoldTemplates.h"
#include <vector>

namespace CppScaffold
{
// ── Templates ─────────────────────────────────────────────────────────────────
// Every generated event is an empty stub, so a fresh class compiles against the
// engine before the user writes any gameplay code.

std::string cmakeLists(const std::string& projectName)
{
	return
"cmake_minimum_required(VERSION 3.16)\n"
"project(" + projectName + "GameLogic LANGUAGES CXX)\n"
"\n"
"set(CMAKE_CXX_STANDARD 20)\n"
"set(CMAKE_CXX_STANDARD_REQUIRED ON)\n"
"\n"
"# Point this at your HorizonEngine checkout / SDK — the folder that contains\n"
"# src/HE_Core/include (and src/HE_Scene/include). Override on the command line with\n"
"#   -DHORIZON_ENGINE_DIR=/path/to/HorizonEngine\n"
"if(NOT DEFINED HORIZON_ENGINE_DIR)\n"
"\tset(HORIZON_ENGINE_DIR \"$ENV{HORIZON_ENGINE_DIR}\" CACHE PATH \"HorizonEngine root\")\n"
"endif()\n"
"\n"
"# Every .cpp in this folder compiles into the library — drop in a new file (e.g.\n"
"# from the editor's 'C++ Class' action or a new scene's level script) and re-run\n"
"# CMake; it is picked up automatically.\n"
"file(GLOB GAMELOGIC_SOURCES CONFIGURE_DEPENDS \"${CMAKE_CURRENT_SOURCE_DIR}/*.cpp\")\n"
"\n"
"add_library(GameLogic SHARED ${GAMELOGIC_SOURCES})\n"
"\n"
"# The engine loads a library literally named GameLogic.{dll,dylib,so} next to the\n"
"# game executable, so strip any platform 'lib' prefix.\n"
"set_target_properties(GameLogic PROPERTIES PREFIX \"\")\n"
"\n"
"# Native classes: C++ classes deriving from the engine's classes (Engine::Gameplay::\n"
"# PlayerCharacter, ...). Each has a class asset under Content/ naming it; the editor\n"
"# writes their registration from those assets before every build and hands it in\n"
"# as HORIZON_NATIVE_CLASSES_SOURCE, together with where the engine's headers and\n"
"# libraries are (an installed SDK package, or include/lib dirs). Nothing to edit here.\n"
"if(DEFINED HORIZON_NATIVE_CLASSES_SOURCE AND (DEFINED HorizonEngine_DIR OR DEFINED HE_SDK_INCLUDE_DIRS))\n"
"\ttarget_sources(GameLogic PRIVATE \"${HORIZON_NATIVE_CLASSES_SOURCE}\")\n"
"\ttarget_include_directories(GameLogic PRIVATE \"${CMAKE_CURRENT_SOURCE_DIR}\")\n"
"\tset_target_properties(GameLogic PROPERTIES CXX_STANDARD 20)\n"
"\tif(DEFINED HorizonEngine_DIR)\n"
"\t\tfind_package(HorizonEngine REQUIRED CONFIG)\n"
"\t\ttarget_link_libraries(GameLogic PRIVATE HorizonEngine::HorizonEngine)\n"
"\telse()\n"
"\t\ttarget_include_directories(GameLogic PRIVATE ${HE_SDK_INCLUDE_DIRS})\n"
"\t\ttarget_link_directories(GameLogic PRIVATE ${HE_SDK_LIB_DIR})\n"
"\t\ttarget_link_libraries(GameLogic PRIVATE HorizonScene HorizonCore)\n"
"\tendif()\n"
"else()\n"
"\t# A game library links the engine; without its headers and libraries it cannot build.\n"
"\tmessage(FATAL_ERROR\n"
"\t\t\"Build this library from the editor (Build \xe2\x96\xb8 Build and Reload Game Logic), which \"\n"
"\t\t\"hands in the engine SDK; by hand, pass -DHorizonEngine_DIR=<SDK>/lib/cmake/HorizonEngine \"\n"
"\t\t\"and -DHORIZON_NATIVE_CLASSES_SOURCE=<file from hc_codegen --native-classes>.\")\n"
"endif()\n";
}

std::string nativeClassBase(const std::string& baseClass)
{
	if (baseClass == "PlayerCharacter") return "Engine::Gameplay::PlayerCharacter";
	if (baseClass == "GameInstance")    return "Engine::Scripting::GameInstance";
	if (baseClass == "Entity")          return "Engine::World::EntityObject";
	if (baseClass == "PlayerController" || baseClass == "Player") return "Engine::Gameplay::Player";
	if (baseClass == "Widget")          return "Engine::UI::Widget";
	if (baseClass == "LevelScript")     return "Engine::World::LevelScript";
	return "Engine::Scripting::Object";
}

namespace {
// The events a fresh class of `baseClass` starts with: declaration and definition.
struct StarterEvent { const char* decl; const char* def; };
std::vector<StarterEvent> starterEvents(const std::string& baseClass)
{
	if (baseClass == "GameInstance")
		return { { "void onInit() override;", "onInit()" }, { "void onShutdown() override;", "onShutdown()" } };
	if (baseClass == "LevelScript")
		return { { "void onLevelLoaded() override;", "onLevelLoaded()" },
		         { "void onTick(float deltaTime) override;", "onTick(float deltaTime)" } };
	if (baseClass == "Widget")
		return { { "void onConstruct() override;", "onConstruct()" },
		         { "void onClicked(Engine::WidgetElement element) override;", "onClicked(Engine::WidgetElement element)" } };
	if (baseClass == "PlayerController" || baseClass == "Player")
		return { { "void onBeginPlay() override;", "onBeginPlay()" },
		         { "void onInputPressed(const Engine::Player& player, const std::string& action) override;", "onInputPressed(const Engine::Player& player, const std::string& action)" } };
	std::vector<StarterEvent> e = { { "void onBeginPlay() override;", "onBeginPlay()" },
	                                { "void onTick(float deltaTime) override;", "onTick(float deltaTime)" } };
	if (baseClass == "Entity" || baseClass == "PlayerCharacter")
		e.push_back({ "void onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& contact) override;",
		              "onCollisionEnter(Engine::Entity other, const Engine::Physics::Contact& contact)" });
	return e;
}
} // namespace

std::string nativeClassHeader(const std::string& className, const std::string& baseClass)
{
	std::string s =
"#pragma once\n"
"#include <Engine/Engine.h>\n"
"\n"
"// A native class: the engine creates it wherever its class asset is used\n"
"// (Content/" + className + ".hasset). Override the events it handles; inside them\n"
"// every Engine:: function acts for this object.\n"
"class " + className + " : public " + nativeClassBase(baseClass) + "\n"
"{\n"
"public:\n";
	for (const StarterEvent& e : starterEvents(baseClass)) s += std::string("\t") + e.decl + "\n";
	return s + "};\n";
}

std::string nativeClassSource(const std::string& className, const std::string& baseClass)
{
	std::string s = "#include \"" + className + ".h\"\n";
	for (const StarterEvent& e : starterEvents(baseClass))
	{
		const std::string def = e.def;
		s += "\nvoid " + className + "::" + def + "\n{\n";
		// The parameters a fresh body does not use yet, so it compiles without warnings.
		const auto open = def.find('('), close = def.rfind(')');
		std::string params = def.substr(open + 1, close - open - 1);
		size_t pos = 0;
		std::string unused;
		while (pos < params.size())
		{
			const size_t comma = params.find(',', pos);
			std::string p = params.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
			const size_t sp = p.find_last_of(" &");
			if (sp != std::string::npos) unused += "(void)" + p.substr(sp + 1) + "; ";
			if (comma == std::string::npos) break;
			pos = comma + 1;
		}
		if (!unused.empty()) s += "\t" + unused.substr(0, unused.size() - 1) + "\n";
		s += "}\n";
	}
	return s;
}

std::string readme(const std::string& projectName)
{
	return
"# " + projectName + " — C++ game code\n"
"\n"
"This project is authored in native C++. Its classes derive from the engine's own\n"
"classes and compile into a `GameLogic` library the engine loads.\n"
"\n"
"## Classes\n"
"\n"
"Every class here derives from an engine class and has a class asset in\n"
"`Content/` that names it. The engine creates the class wherever that asset is\n"
"used, and calls its events. Inside an event, every `Engine::` function acts for\n"
"that object (`transform()`, `self()`, ...).\n"
"\n"
"| Base class | For | Typical events |\n"
"|---|---|---|\n"
"| `Engine::Scripting::GameInstance` | the app-wide object, across levels | `onInit`, `onShutdown`, `onFixedTick` |\n"
"| `Engine::World::LevelScript` | one level | `onLevelLoaded`, `onTick` |\n"
"| `Engine::World::EntityObject` | an entity | `onBeginPlay`, `onTick`, `onCollisionEnter` |\n"
"| `Engine::Gameplay::PlayerCharacter` | the body a player drives | the same, plus input |\n"
"| `Engine::Gameplay::Player` | a local player | `onInputPressed`, `possess` |\n"
"| `Engine::UI::Widget` | a widget's logic | `onClicked`, `onValueChanged` |\n"
"\n"
"New classes: **Content Browser > Create > C++ Class** writes the header, the\n"
"source and the class asset. A new scene gets its level script the same way.\n"
"There is no registration to write or maintain: before every build the engine\n"
"generates it from the class assets (`HorizonNativeClasses.gen.cpp` in the build\n"
"folder). Renaming or deleting a class means renaming or deleting its asset too.\n"
"\n"
"## Build\n"
"\n"
"In the editor: **Build > Build and Reload Game Logic**. It compiles this folder\n"
"against the engine and, if a preview is running, swaps the new library into it.\n"
"The engine's headers are `<Engine/Engine.h>` (the whole API) or one header per\n"
"module (`<Engine/Physics/...>`).\n"
"\n"
"An export compiles this folder again, against the engine SDK the game is built\n"
"from, and ships the library in the game's `HorizonEngine/` folder. A compile error\n"
"stops the export. Only `GameLogic` itself ships: link other libraries statically.\n"
"\n"
"By hand, outside the editor: generate the registration, then configure with it\n"
"and with an engine SDK:\n"
"\n"
"```sh\n"
"hc_codegen --native-classes .. build/HorizonNativeClasses.gen.cpp\n"
"cmake -S . -B build -DHORIZON_NATIVE_CLASSES_SOURCE=build/HorizonNativeClasses.gen.cpp \\\n"
"      -DHorizonEngine_DIR=<SDK>/lib/cmake/HorizonEngine\n"
"cmake --build build\n"
"```\n";
}
} // namespace CppScaffold
