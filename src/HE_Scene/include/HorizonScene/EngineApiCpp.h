#pragma once
#include "HorizonScene/EngineApi.h"
#include <string>
#include <vector>

// ── Spelling HE::impl calls as C++ source ─────────────────────────────────────
// The generator side of HorizonEngine/HorizonEngineApi.h: given a registry row,
// how generated code writes the direct call. Everything is read off the row
// (cppCall, cppForm, params, selfDefault), so a row added to the registry is
// callable from generated C++ without touching this file.
//
// Used by `hc_codegen --api-direct`, which writes the parity source
// test_engine_api_direct.cpp compiles (every non-Thunk row called directly and
// compared with ApiFn::invoke), and meant for the HorizonCode emitter.
namespace HE::impl::cpp {

// "Float", "Vec3", … — the PinType enumerator, for `HorizonCode::PinType::<name>`.
const char* pinTypeName(PinType t);

// The C++ type a value of this pin lives in (Engine::detail::pin::type, spelled out):
// "float", "glm::vec3", "std::vector<int>".
std::string valueType(PinType t, bool isArray);

// The C++ type of a public-API enum pin ("engine:Rendering.DLSS.DLSSUpscalingMode" →
// "::Engine::Rendering::DLSS::DLSSUpscalingMode"); "" for every other key.
std::string engineEnumCppType(const char* typeName);

// The direct call of `fn`: `cppCall(ctx, args…)` for CppForm::Ctx, `cppCall(args…)`
// for Free. `args` holds one C++ expression per param, already of the pin's
// C++ type. A selfDefault param goes through entityOrSelf / widgetOrSelf, which
// is the substitution the interpreter's thunk makes. Empty for a Thunk row
// (generated code keeps hc::callApi there) and for a wrong argument count.
// `wired` (one per param; null = none wired) tells an unwired Widget pin, the
// only one that means the calling widget, from a wired one: that goes through
// widgetOrNone (0 warns and stays 0).
std::string callExpr(const ApiFn& fn, const std::string& ctx,
                     const std::vector<std::string>& args,
                     const std::vector<bool>* wired = nullptr);
// The same call through the handle's C++ member form (handleRoleOf): a Method is
// `::Engine::Entity(e).isValid()`, a View `::Engine::Entity(e).transform().forward()`.
// Empty for a row that is no handle's member and for a Thunk row.
std::string memberCallExpr(const ApiFn& fn, const std::string& ctx, const std::vector<std::string>& args);

// The Engine::detail::pin helper ("asInt", "asRef", "asColor", "asVec4", "asFloat")
// that turns result k of `fn` into its pin's C++ type, or nullptr where the
// answer is used as returned. directCallsSource() static_asserts the nullptr
// cases row by row: a function returning anything else there stops the build.
const char* asPinHelper(const ApiFn& fn, size_t k);

// For a row with several results: the member of the returned struct that holds
// result k. It is the result pin's name; directCallsSource() reads every
// multi-result row through these members, so the he_tests build proves it.
std::string resultMember(const ApiFn& fn, size_t k);

// The C++ type of an engine event hook's argument, as CompiledInstance declares
// it: the glm types and strings by const reference, the rest by value.
const char* hookArgType(PinType arg);
// A CompiledInstance hook's parameter list for an engine event, exactly as the
// hook declares it ("int elem, const std::string& arg"). `argUsed` = false
// leaves the argument unnamed.
// `withElem` false leaves an element event's leading `int elem` to the caller
// (HcCodegen names it only where a handler filters on it).
std::string hookParams(const HorizonCode::EngineEventDesc& e, bool argUsed, bool withElem = true);
// The name hookParams gives argument `i` of a several-argument event.
std::string hookArgName(const HorizonCode::EngineEventDesc& e, size_t i);

// The whole parity source: one direct-call thunk per non-Thunk row (args unboxed
// by pin type, the call, the answer boxed back by pin type), the table of them
// (he_api_direct::rows()), and a class overriding every engine event's hook.
// Included by nothing but the test; regenerated on every he_tests build.
std::string directCallsSource();

} // namespace HE::impl::cpp
