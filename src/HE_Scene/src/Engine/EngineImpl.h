#pragma once
// Private to the Engine:: implementations (src/Engine/*.cpp): the caller's
// context, for forwarding to the HE::impl functions that do the work.
#include <Engine/Context.h>
#include "HorizonScene/EngineApi.h"

namespace Engine::detail {

// The innermost CallerScope's context, or an empty one (every handle null).
HE::impl::Ctx& ctx();

} // namespace Engine::detail
