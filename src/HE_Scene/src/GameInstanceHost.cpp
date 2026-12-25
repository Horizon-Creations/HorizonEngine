#include "HorizonScene/GameInstanceHost.h"
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HcCompiledLoader.h>   // a native GameInstance class
#include <Hpak/ProjectExporter.h>             // kGameInstanceEntry
#include <Diagnostics/Log.h>
#include <Localization/Localization.h>

void GameInstanceHost::setGraph(const std::string& graphJson)
{
    // A native GameInstance class (Thema 360, Engine::Scripting::GameInstance in
    // the game library) IS the project's game instance: it wins over the graph,
    // in the editor's Play and in the game alike.
    if (auto native = HorizonCode::compiledClasses().create(kGameInstanceEntry))
    {
        m_runtime.setGameInstanceCompiled(std::move(native));
        HE_LOG_INFO(HorizonCode, "%s", "GameInstance: the native class");
        return;
    }
    HorizonCode::Graph g;
    if (!graphJson.empty() && !HorizonCode::fromJson(graphJson, g))
        // An unparsable GameInstance silently becomes an empty one — and then
        // nothing the game does at OnInit happens, with no error anywhere.
        HE_LOG_ERROR(HorizonCode, "GameInstance graph could not be parsed (%zu bytes) — "
                                  "running with an empty GameInstance", graphJson.size());
    else
        HE_LOG_DEBUG(HorizonCode, "GameInstance graph set: %zu node(s)", g.nodes.size());
    m_runtime.setGameInstance(std::move(g)); // replaces any prior GameInstance
}

void GameInstanceHost::fireInit()
{
    if (m_running) return;
    m_running = true;
    m_language = HE::loc::language();   // before OnInit: a change made there is told in the first frame
    // Fresh state each play session (the GameInstance persists, so it isn't
    // re-registered like scene scripts are — reset its variables here).
    m_runtime.reseedVariables(m_runtime.gameInstance());
    HE_LOG_INFO(HorizonCode, "%s", "GameInstance OnInit");
    m_runtime.fireOnInit(m_runtime.gameInstance());
}

void GameInstanceHost::fireShutdown()
{
    if (!m_running) return;
    m_running = false;
    HE_LOG_INFO(HorizonCode, "%s", "GameInstance OnShutdown");
    m_runtime.fireOnShutdown(m_runtime.gameInstance());
    // Drop any play-session state (and its refs to created objects) so the scene
    // teardown sweep collects objects the GameInstance was holding.
    m_runtime.reseedVariables(m_runtime.gameInstance());
}

bool GameInstanceHost::setWindowFocus(bool focused)
{
    if (!m_running || focused == m_focused) return false;
    m_focused = focused;
    // The typed fire, so a native GameInstance class's onWindowFocusChanged hears it.
    m_runtime.fireOnWindowFocusChanged(m_runtime.gameInstance(), focused);
    return true;
}

bool GameInstanceHost::pollLanguage()
{
    std::string now = HE::loc::language();
    if (!m_running || now == m_language) return false;
    m_language = std::move(now);   // first, so a handler that sets the language is told of it once, next frame
    m_runtime.fireOnLanguageChanged(m_runtime.gameInstance(), std::string(m_language));
    return true;
}
