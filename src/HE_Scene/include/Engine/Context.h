#pragma once
// ── Who is calling: the ambient caller context of the public API (Thema 360) ──
// Engine:: functions take no context parameter (owner decision: game code never
// carries one). They still need to know which world, physics and caller they act
// for, so every entry into user code opens a CallerScope with the context the
// host built for it, and the functions read the innermost one:
//
//   * the registry dispatch (HorizonCode interpreter, Lua, Python) — EngineApi.cpp
//     wraps every Engine row's invoke;
//   * generated HorizonCode C++ — Engine::Scripting::HorizonCode::Scope (HorizonEngineApi.h) opens one;
//   * native game classes — the host, around each callback it makes.
//
// A stack, per thread: calls nest (a script's call runs a graph that calls the
// engine) and the editor and Play may both be live. Outside any scope a function
// sees an empty context and gives its neutral answer, like every null-Ctx call.
//
// Reached through functions, never a data symbol: HorizonScene exports through
// WINDOWS_EXPORT_ALL_SYMBOLS, which does not export variables, and MSVC refuses
// a dll-exported thread_local anyway.
namespace HE::impl { struct Ctx; }

namespace Engine::detail {

// The innermost open scope's context; nullptr outside any.
HE::impl::Ctx* currentCtx();

class CallerScope
{
public:
    explicit CallerScope(HE::impl::Ctx& ctx);
    ~CallerScope();
    CallerScope(const CallerScope&) = delete;
    CallerScope& operator=(const CallerScope&) = delete;
};

} // namespace Engine::detail
