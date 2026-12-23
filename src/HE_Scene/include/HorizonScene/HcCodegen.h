#pragma once
#include <HorizonCode/HorizonCode.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <filesystem>
#include <string>
#include <vector>

// ── HE::hccg — HorizonCode → C++ code generation ─────────────────────────────
// Turns HorizonCode graphs into CompiledInstance subclasses (see
// docs/horizoncode-cpp-codegen-implementation-plan.md). Lives in HE_Scene
// because it needs both the graph model (HE_Core) and the HE::impl registry
// (EngineCall validation). Consumers: the editor's export worker (in-process),
// the hc_codegen CLI, and the parity tests.
//
// Contract: generated code must be observably identical to the interpreter —
// the semantic contract is plan §3; every lowering cites it. A graph the
// generator can't compile is never an error: it becomes a Fallback entry and
// ships interpreted (per-asset hybrid).

namespace HE::hccg {

struct ClassSource
{
    std::string        key;     // canonical registry key (asset path / "level:…" / "__game_instance__")
    std::string        label;   // for diagnostics ("MainMenu.hasset")
    HorizonCode::Graph graph;   // post-fromJson (signatures synced, subgraphs assigned)
    // Engine base class (HorizonCode.h engineClasses()); "" = Object. Emitted as
    // baseClassKey(), which is what lets a Cast to a BASE class answer the same
    // way for a compiled instance as for an interpreted one. Widgets, level
    // scripts and the GameInstance leave it empty.
    std::string        baseClass;
    // The HorizonCode classes this one derives from, nearest first. Emitted as
    // classChain(), which is what lets a Cast to a PARENT class be answered
    // without the Runtime's map — classTag is one exact address per class and
    // knows nothing about an ancestry.
    //
    // It is also the INHERITANCE the generator emits: chain.front() must appear
    // in the same run as its own source, and the class comes out as
    // `Goblin : public Enemy`. `graph` is therefore this class's OWN level
    // (ResolvedClass::levels.back()) — NOT the flattened chain. Handing in a
    // flattened graph together with a chain would compile every inherited member
    // twice: once in the base's class and once more here.
    std::vector<std::string> chain;
};

// What a graph the generator cannot compile means for the build.
enum class OnFailure
{
    // Ship it interpreted (the per-asset hybrid): the packaged game carries both
    // backends and they interoperate. Compiling is an optimization, never a gate.
    Interpret,
    // Fail the build instead. The point is a build in which EVERY class is
    // native, so nothing silently falls back to the interpreter — which is also
    // what makes the direct cross-class call paths always hit.
    Stop,
};

struct Options
{
    OnFailure   onFailure = OnFailure::Interpret;
    bool        traceHooks = false;        // reserved (parity tracing; v1 records at the Context seam)
    std::string namespaceName = "hcgen";   // namespace of the generated classes + registry
    std::string engineVersion;             // baked into the manifest, checked at load
    // Progress: invoked before each class is translated (build-output UI).
    std::function<void(const std::string& label, size_t index, size_t count)> onClass;
};

struct GeneratedFile { std::string name; std::string contents; };

struct Result
{
    // "The result is usable." False on an internal error (emitter slip / out of
    // memory) and — with OnFailure::Stop — on any graph that could not be
    // compiled, since the whole point of that mode is that none may fall back.
    // With OnFailure::Interpret a fallback leaves ok true: shipping it
    // interpreted IS the answer. generate() never lets an exception escape; the
    // reason lands in `warnings`.
    bool ok = false;
    // Per compiled class: declarations in hcgen_<Class>.h (so other C++ can
    // include it and call the graph's events and functions directly),
    // definitions in hcgen_<Class>.cpp. Plus hc_registry.h/.cpp, hcgen.h (the
    // whole library in one include, for YOUR code), and — per Struct/Enum
    // definition the classes touch — one hcgen_type_<Name>.h, with
    // hcgen_types.h as their umbrella. Generated files include each other
    // narrowly: a changed graph or type rebuilds only what depends on it.
    std::vector<GeneratedFile> files;
    // node = the graph node the reason anchors to (0 = whole graph) — lets the
    // editor highlight the offending node ("compile error in the graph").
    struct Fallback { std::string key, reason; int node = 0; };
    std::vector<Fallback> fallbacks;        // validated-out graphs (ship interpreted)
    std::vector<std::string> warnings;
};

Result generate(const std::vector<ClassSource>& sources, const Options& opt);

// Whether an Engine Call node on this registry row comes out as a direct C++
// call (HE::impl::animator::setParam(api, …), through HorizonEngine/
// HorizonEngineApi.h) instead of the hc::callApi dispatch. False for a Thunk row
// (its invoke does more than forward), a row with a Struct pin, and an unknown id.
// The direct call never passes Services::callApi, so a host that records that
// seam (the parity tests) sees only the dispatched rows.
bool callsDirectly(const std::string& apiId);

// The CMake project that builds the generated files into HorizonCodeGen.<dylib>
// (export packaging, plan §8.2). cppFiles = the .cpp names from Result::files.
std::string generateCMakeLists(const Options& opt, const std::vector<std::string>& cppFiles);

// ── toolchain integration (plan §8.3/§8.4) ───────────────────────────────────
// What the generated project needs from the export host: engine headers to
// compile against and the engine libraries to link. Three sources, first hit
// wins: the HE_HCGEN_SDK env override (CI/unusual layouts), a staged
// <editorBase>/SDK/ (deployed editor), or the he_sdk_config.json CMake writes
// beside the editor binary in a development build. An SDK root is
// <root>/include + <root>/lib, plus <root>/src/HE_Core/include when present —
// the layout src/HE_Editor/CMakeLists.txt stages (engine headers in the
// checkout's own place, third-party headers in include/).
//
// Generated code calls the engine directly (HorizonEngine/HorizonEngineApi.h),
// so it links HorizonScene as well as HorizonCore: a staged SDK carries
// <root>/src/HE_Scene/include and both libraries, a development build lists the
// second library directory under "libDirs". An engine SDK as the HorizonSDK
// target installs it (<root>/lib/cmake/HorizonEngine) is used through its CMake
// package instead — `packageDir`, handed to the project as HorizonEngine_DIR.
// `profile` (dev/release) picks the package's lib set, the one the game is built
// against (Thema 211 step 13): the library then links the one HorizonEngine
// library, carries that profile and builds in its own build-<profile> folder.
struct SdkInfo
{
    std::vector<std::filesystem::path> includeDirs;
    std::filesystem::path              libDir;
    std::vector<std::filesystem::path> extraLibDirs;   // more library dirs (dev builds: HorizonScene's)
    std::filesystem::path              packageDir;     // <root>/lib/cmake/HorizonEngine, when present
    std::string                        profile;        // HE_BUILD_PROFILE for the package; empty = its default
    bool valid() const { return !packageDir.empty() || (!includeDirs.empty() && !libDir.empty()); }
};
SdkInfo resolveSdk(const std::filesystem::path& editorBaseDir);

// Point the codegen at a cmake bundled next to the editor (<dir>/bin/cmake[.exe]).
// Call once at startup (before probeToolchain/buildDylib): cmake resolution then
// prefers the bundle over a system cmake on PATH, so a user only needs a C++ compiler.
// Empty/unset ⇒ system cmake only. Resolution is cached on first use (buildDylib,
// toolchainAvailable); calling this with a DIFFERENT directory drops the cache, and
// probeToolchain() always resolves anew, so a cmake installed after a "not found" is
// picked up by the next probe without restarting the process.
void setBundledCmakeDir(const std::filesystem::path& dir);

// True when a cmake executable (bundled or on PATH) answers --version.
bool toolchainAvailable();

// ── startup toolchain diagnostics ────────────────────────────────────────────
// Richer probe for the editor's startup check (EditorApplication): unlike
// toolchainAvailable() this also verifies a WORKING C++ compiler by running a
// real (buildless) CMake configure of a throwaway project — the only reliable
// cross-platform way to know a compiler will actually be found (Windows in
// particular: cmake locates MSVC itself, independent of what's on PATH).
// Slow-ish (compiler detection, up to ~1-2s) — call off the UI thread.
struct ToolchainProbe
{
    bool        cmakeFound    = false;
    std::string cmakeVersion;    // e.g. "3.28.3", empty if not found
    bool        compilerFound = false;
    std::string compilerId;      // e.g. "AppleClang 15.0.0", empty if not detected
    std::string detail;          // tail of the probe log when compilerFound == false
};
ToolchainProbe probeToolchain();

// ── Visual Studio selection (Windows) ────────────────────────────────────────
// On Windows every configure (probe and buildDylib) names its generator itself
// instead of inheriting cmake's default — a CMAKE_GENERATOR set globally by VS Code
// CMake Tools, vcpkg or CLion (Ninja, NMake) otherwise sends cmake looking for a
// cl.exe on PATH that a normal shell does not have, and the editor reports "no C++
// compiler" with Visual Studio installed (Thema 96, H2). The instance comes from
// vswhere.exe; these two functions are the pure half of that, compiled everywhere
// so the choice can be tested on any machine with vswhere's output as data.
struct VsSelection
{
    std::string           generator;     // "Visual Studio 18 2026"; empty ⇒ nothing usable
    std::filesystem::path instancePath;  // installationPath → CMAKE_GENERATOR_INSTANCE
    std::string           version;       // installationVersion, e.g. "18.10.12217.157"
    std::string           displayName;   // "Visual Studio Community 2026"
    bool valid() const { return !generator.empty(); }
};
// Pick from `vswhereJson` (the output of `vswhere -products * -requires
// Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json -utf8`) the
// instance to build with: the NEWEST installationVersion, compared per numeric
// component (18.10 beats 18.9), a release beating any prerelease. Only instances
// whose generator `cmakeGenerators` lists are considered (the names from `cmake -E
// capabilities`) — an older cmake that does not know VS 2026 then gets VS 2022
// rather than a generator it rejects. Empty `cmakeGenerators` ⇒ a built-in major →
// year table decides. Anything that is not a JSON array (vswhere missing, an error
// message) yields an invalid selection.
VsSelection selectVsInstance(const std::string& vswhereJson,
                             const std::vector<std::string>& cmakeGenerators);
// The generator names in `cmake -E capabilities` output; empty when unparseable.
std::vector<std::string> cmakeGeneratorNames(const std::string& capabilitiesJson);

// ── automatic toolchain install ──────────────────────────────────────────────
// Best-effort, platform-specific install of the missing toolchain pieces so the
// user doesn't have to copy a command into a terminal. Installer output is
// streamed line-by-line to `onLine` as it runs (for a live progress view).
// BLOCKING — run on a background thread. Only installs what's missing
// (needCmake/needCompiler come from a prior probeToolchain()). Package managers:
// macOS → Homebrew (cmake) + `xcode-select --install` (clang; hands off to the
// system GUI installer, so its progress is limited). When Homebrew itself is
// absent, a single Terminal.app session installs Homebrew (which also pulls in the
// Command Line Tools compiler) AND then cmake, all in one automated chain — it
// needs interactive admin rights a windowless pipe can't service, so the user just
// enters their password once in Terminal and clicks Recheck when it's done.
// Windows → winget;
// Linux → pkexec + the distro's apt/dnf/pacman/zypper. When no route is available
// it returns attempted=false with an explanatory message instead of failing hard.
// macOS note: a Finder-launched app inherits a minimal PATH without the Homebrew
// prefixes, so this (and probeToolchain) first augment PATH to make an installed
// brew/cmake visible in the first place.
struct ToolchainInstall
{
    bool        attempted = false; // did we actually launch any installer?
    int         exitCode  = 0;     // last installer's exit code (0 = success)
    std::string message;           // human summary / why nothing could run
};

// The UI's handle on a running installToolchain: it sets `cancel`, and reads what the
// installer's process tree is doing. A package manager prints nothing for minutes while
// an installer it started downloads, so the output cannot say whether it still runs.
// Windows only watches and kills the tree (winget -> installer); elsewhere `cancel`
// is honoured between output lines and the activity fields stay empty.
struct ToolchainInstallControl
{
    std::atomic<bool>          cancel{false};
    std::atomic<int>           processCount{0};  // processes below the shell, 0 = none right now
    std::atomic<std::int64_t>  lastActivityMs{0}; // steady clock ms of the last change in the tree or its output; 0 = none yet
    std::atomic<int>           percent{-1};      // last "NN %" / "x MB / y MB" the installer printed, -1 = none
    mutable std::mutex         mx;               // guards processNames
    std::string                processNames;

    void reset()
    {
        cancel = false; processCount = 0; lastActivityMs = 0; percent = -1;
        std::lock_guard<std::mutex> lk(mx);
        processNames.clear();
    }
};
// `control` may be null. Cancelling returns with exitCode -2 and message "Cancelled.".
ToolchainInstall installToolchain(bool needCmake, bool needCompiler,
                                  const std::function<void(const std::string&)>& onLine,
                                  ToolchainInstallControl* control = nullptr);

struct BuildOutcome
{
    bool                  ok = false;
    std::string           message;    // one-line failure summary for the export report
    std::filesystem::path artifact;   // the built shared library (set on success)
    std::filesystem::path logFile;    // full cmake/compiler output (genDir/build.log)
};
// Configure + build the generated project (genDir holds the files from
// generate() + generateCMakeLists()). Blocking — run it on the export worker.
// `onLine` (optional) streams every toolchain output line as it appears (the
// build-output UI); the full output is written to genDir/build.log either way.
BuildOutcome buildDylib(const std::filesystem::path& genDir, const SdkInfo& sdk,
                        const std::function<void(const std::string& line)>& onLine = {});

// The same cmake run, told what it is building. The overload above is the
// HorizonCode-codegen case expressed through this one; the editor's
// "Build and Reload" uses it for a project's own Source/ folder, which produces
// a DIFFERENTLY NAMED library (GameLogic.dylib — the scaffold sets PREFIX "", so
// there is no `lib` in front) in a build directory that must not sit inside the
// folder the project's CMakeLists globs its sources from.
struct DylibBuildSpec
{
    std::filesystem::path    sourceDir;        // -S: the folder holding CMakeLists.txt
    std::filesystem::path    buildDir;         // -B; empty ⇒ sourceDir/"build"
    std::filesystem::path    logFile;          // empty ⇒ buildDir/"build.log"
    // Looked for under buildDir and buildDir/Release, in this order. Empty ⇒ the
    // three HorizonCodeGen names.
    std::vector<std::string> artifactNames;
    // Extra cmake cache entries as "NAME=value" (no -D). Everything the project
    // being built needs to find its headers goes here — the caller decides,
    // because a generated codegen project and a user's game project are told
    // about the engine in different ways.
    std::vector<std::string> defines;
    // The configuration cmake builds (--config) and the artifact is looked for
    // under. A game compiled against a Debug engine (the dev lib set of a Debug
    // editor tree, which links the debug CRT) has to be Debug too: a Release exe
    // beside it crashes on start inside VCRUNTIME140D.
    std::string              configuration = "Release";
    // What the "nothing was produced" message calls the missing library.
    std::string              what = "HorizonCodeGen library";
    // Set from another thread to stop the run: checked per output line, the
    // pipe is closed (the toolchain dies on its next write) and the outcome is
    // "cancelled". Null = not cancelable.
    const std::atomic<bool>* cancel = nullptr;
};
BuildOutcome buildDylib(const DylibBuildSpec& spec,
                        const std::function<void(const std::string& line)>& onLine = {});

// Where buildDylib would find an already-built artifact, without building one:
// the same two directories (flat, then <configuration>/) and the same name list.
// Empty path when none of them is there. The editor needs this to load a module
// that was built earlier in the session — or in a previous one.
std::filesystem::path findBuiltArtifact(const std::filesystem::path& buildDir,
                                        const std::vector<std::string>& artifactNames,
                                        const std::string& configuration = "Release");

// ── A C++ project's native GameLogic module ─────────────────────────────────
// Where it is, what it is called and how it is built. It lives HERE rather than
// in the editor panel that has the button, because "how this project's module is
// built" is one answer that the build path, the play-mode loader and the test
// that compiles a real scaffold all have to give identically. Every function
// takes the .heproj FILE (ProjectManager::Project::path), not its folder.

// GameLogic.{dylib,so,dll} — no `lib` prefix: the scaffold sets PREFIX "" so the
// engine finds a library by the one name it looks for.
const std::vector<std::string>& gameLogicArtifactNames();
// <project>/Source — the folder the scaffold wrote, holding the CMakeLists that
// globs it.
std::filesystem::path gameLogicSourceDir(const std::filesystem::path& projectFile);
// <project>/Source/build — the SAME directory the scaffold's README tells a user
// to configure by hand, deliberately: one cmake cache, and a module built in a
// terminal is the one the editor then loads.
std::filesystem::path gameLogicBuildDir(const std::filesystem::path& projectFile);
// The built module, or empty when nothing has been built yet.
std::filesystem::path builtGameLogic(const std::filesystem::path& projectFile);

// The engine ROOT a scaffold CMakeLists needs as HORIZON_ENGINE_DIR (it looks
// for ${HORIZON_ENGINE_DIR}/src/HE_Core/include). Recovered from the SDK's own
// include list: the entry that IS that directory names the root three parents
// up — for the staged <editor>/SDK that is the SDK folder itself. Empty when
// there is no such entry (a flat HE_HCGEN_SDK root), and a caller that gets an
// empty path must refuse the build rather than configure a project that cannot
// find its one header.
std::filesystem::path engineRootFromSdk(const SdkInfo& sdk);

// The build a "Build and Reload" runs, as data. `engineRoot` comes from
// engineRootFromSdk (or is a checkout root, in a test).
// `sdk` (optional): where the engine's headers and libraries are, for a project
// whose native classes link the engine (Thema 360).
// `workDir` (optional): build in <workDir>/build instead of Source/build, with the
// log and the generated registration beside that tree, so clearing it takes neither
// (an export: another SDK and profile than the editor's own build).
DylibBuildSpec gameLogicSpec(const std::filesystem::path& projectFile,
                             const std::filesystem::path& engineRoot, const SdkInfo* sdk = nullptr,
                             const std::filesystem::path& workDir = {});

// ── Native classes (Thema 360) ───────────────────────────────────────────────
// A project's C++ classes are known by their class assets (CHUNK_HCNC: the C++
// class and its header). Before Source/ compiles, the engine writes the
// registration from them, so no game code has to spell it out.
struct NativeClassRef
{
    std::string assetKey;   // content-relative class asset path: what hosts create it by
    std::string className;  // the C++ class
    std::string header;     // relative to Source/
    std::string baseClass;  // CHUNK_HCBC: "GameInstance" also registers it as the game instance
    std::string target;     // Widget: the widget asset it runs; LevelScript: its level (content-relative)
};
// Every class asset under <projectRoot>/Content that names a native class, by key.
std::vector<NativeClassRef> findNativeClasses(const std::filesystem::path& projectRoot);
// The generated source: the headers, one registration per class, and the
// library's HE_NativeClasses export (Engine/Class.h).
std::string nativeClassesSource(const std::vector<NativeClassRef>& classes);
// findNativeClasses + nativeClassesSource, written to `outFile` only when its
// content changed (so an unchanged project does not rebuild). False on a write error.
bool writeNativeClassesSource(const std::filesystem::path& projectRoot,
                              const std::filesystem::path& outFile);

} // namespace HE::hccg
