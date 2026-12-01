#include <Engine/Context.h>
#include "EngineImpl.h"
#include <vector>

namespace Engine::detail {

namespace {
std::vector<HE::api::Ctx*>& stack()
{
    thread_local std::vector<HE::api::Ctx*> s;
    return s;
}
} // namespace

HE::api::Ctx* currentCtx()
{
    auto& s = stack();
    return s.empty() ? nullptr : s.back();
}

CallerScope::CallerScope(HE::api::Ctx& ctx) { stack().push_back(&ctx); }
CallerScope::~CallerScope() { stack().pop_back(); }

HE::api::Ctx& ctx()
{
    // Outside any scope: an empty context, fresh per call, so nothing a function
    // writes into it outlives the call.
    thread_local HE::api::Ctx empty;
    if (HE::api::Ctx* c = currentCtx()) return *c;
    empty = HE::api::Ctx{};
    return empty;
}

} // namespace Engine::detail
