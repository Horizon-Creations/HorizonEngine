#include <Engine/Context.h>
#include "EngineImpl.h"
#include <vector>

namespace Engine::detail {

namespace {
std::vector<HE::impl::Ctx*>& stack()
{
    thread_local std::vector<HE::impl::Ctx*> s;
    return s;
}
} // namespace

HE::impl::Ctx* currentCtx()
{
    auto& s = stack();
    return s.empty() ? nullptr : s.back();
}

CallerScope::CallerScope(HE::impl::Ctx& ctx) { stack().push_back(&ctx); }
CallerScope::~CallerScope() { stack().pop_back(); }

HE::impl::Ctx& ctx()
{
    // Outside any scope: an empty context, fresh per call, so nothing a function
    // writes into it outlives the call.
    thread_local HE::impl::Ctx empty;
    if (HE::impl::Ctx* c = currentCtx()) return *c;
    empty = HE::impl::Ctx{};
    return empty;
}

} // namespace Engine::detail
