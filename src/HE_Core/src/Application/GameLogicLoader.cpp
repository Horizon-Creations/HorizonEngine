#include <HorizonCode/HcCompiledLoader.h>   // native classes join the compiled-class table
#include <HorizonCode/HorizonCodeRuntime.h>  // reload: live instances swap their objects
#include "Application/GameLogicLoader.h"
#include "Diagnostics/Logger.h"
#include <cstdio>
#include <system_error>

namespace HE {

GameLogicLoader::GameLogicLoader()  = default;
GameLogicLoader::~GameLogicLoader() = default;

bool GameLogicLoader::load(const std::filesystem::path& dllPath, bool hotCopy)
{
	if (m_lib.isLoaded())
	{
		HE_LOG_WARN(GameLogic, "%s",
			"GameLogicLoader: load() called while a library is loaded — ignoring");
		return false;
	}

	std::error_code ec;
	const bool linked = dllPath.empty();   // the code is in the executable (iOS), see DynLib::load
	const std::string name = linked ? std::string("the app (linked in)") : dllPath.filename().string();
	if (!linked && (!std::filesystem::exists(dllPath, ec) || ec)) return false;
	m_source     = dllPath;
	m_sourceTime = linked ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(dllPath, ec);

	// With hotCopy, never dlopen the watched path directly: on macOS dyld caches by path/inode
	// (and can hand back a previously loaded image on reload), on Windows the
	// loader locks the file so the next build would fail. Copy to a uniquely
	// numbered sibling (GameLogic.hot-0001.dylib, …) and load THAT; unload is
	// best-effort (TLS/Obj-C can pin the old image), so a name is never reused.
	static unsigned s_loadCounter = 0;
	std::filesystem::path loadPath = dllPath;
	if (!linked && hotCopy)
	{
		++s_loadCounter;
		char suffix[32];
		std::snprintf(suffix, sizeof(suffix), ".hot-%04u", s_loadCounter);
		std::filesystem::path copy = dllPath;
		copy.replace_extension();                        // strip .dylib/.dll/.so
		copy += suffix;
		copy += dllPath.extension();
		std::filesystem::copy_file(dllPath, copy,
			std::filesystem::copy_options::overwrite_existing, ec);
		if (!ec) loadPath = copy;                        // copy failure → load the original directly
	}
	m_loadedCopyPath = (loadPath != dllPath) ? loadPath : std::filesystem::path{};

	if (!m_lib.load(loadPath))
	{
		HE_LOG_ERROR(GameLogic, "GameLogicLoader: failed to load %s", loadPath.string().c_str());
		unload();
		return false;
	}

	// The library's C++ classes deriving from the engine's classes (Engine/Class.h)
	// join the compiled-class table every host creates from.
	using FnNativeClasses = const HorizonCode::CompiledClassEntry* (*)(int*, int*);
	auto nativeFn = reinterpret_cast<FnNativeClasses>(m_lib.getSymbol("HE_NativeClasses"));
	if (!nativeFn)
	{
		HE_LOG_ERROR(GameLogic, "GameLogicLoader: %s exports no HE_NativeClasses - a game library "
		             "registers its classes with HE_IMPLEMENT_NATIVE_CLASSES() (Engine/Class.h)",
		             name.c_str());
		unload();
		return false;
	}
	int count = 0, abi = 0;
	const HorizonCode::CompiledClassEntry* entries = nativeFn(&count, &abi);
	if (abi != HorizonCode::kNativeClassAbi)
	{
		HE_LOG_ERROR(GameLogic, "GameLogicLoader: %s was built for native-class ABI %d, this engine is %d "
		             "- rebuild the game library", loadPath.string().c_str(), abi, HorizonCode::kNativeClassAbi);
		unload();
		return false;
	}
	HorizonCode::compiledClasses().addNative(entries, count, this);
	HE_LOG_INFO(GameLogic, "GameLogicLoader: loaded %s, %d native classes",
	            name.c_str(), count);
	return true;
}

// The live instances of `owner`'s classes in `runtime` give up their objects.
static std::vector<HorizonCode::Runtime::ReleasedCompiled> releaseFrom(HorizonCode::Runtime& runtime,
                                                                       const GameLogicLoader* owner)
{
	return runtime.releaseCompiled([owner](const std::string& key) {
		return HorizonCode::compiledClasses().nativeOwnerOf(key) == owner;
	});
}

void GameLogicLoader::unload(HorizonCode::Runtime* runtime)
{
	if (runtime) releaseFrom(*runtime, this);
	// Before the library goes: its native class rows point into it.
	HorizonCode::compiledClasses().removeNative(this);
	if (m_lib.isLoaded())
		m_lib.unload();   // best-effort on macOS; unique-name copies make staleness harmless

	// Remove the hot-copy we loaded from (best-effort; may fail while the OS
	// still has the image pinned — the numbered names avoid any collision).
	if (!m_loadedCopyPath.empty())
	{
		std::error_code ec;
		std::filesystem::remove(m_loadedCopyPath, ec);
		m_loadedCopyPath.clear();
	}
}

bool GameLogicLoader::reload(const std::filesystem::path& dllPath, HorizonCode::Runtime* runtime)
{
	std::vector<HorizonCode::Runtime::ReleasedCompiled> released;
	if (runtime) released = releaseFrom(*runtime, this);
	unload();
	const bool ok = load(dllPath);
	if (runtime) runtime->restoreCompiled(released);
	return ok;
}

bool GameLogicLoader::isLoaded() const { return m_lib.isLoaded(); }

bool GameLogicLoader::isCurrent(const std::filesystem::path& dllPath) const
{
	std::error_code ec;
	return m_lib.isLoaded() && m_source == dllPath &&
	       std::filesystem::last_write_time(dllPath, ec) == m_sourceTime && !ec;
}

} // namespace HE
