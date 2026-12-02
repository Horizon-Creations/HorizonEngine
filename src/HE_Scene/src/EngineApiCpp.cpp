#include "HorizonScene/EngineApiCpp.h"
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace HE::impl::cpp {

using P = PinType;

const char* pinTypeName(PinType t)
{
    switch (t)
    {
        case P::Exec:      return "Exec";
        case P::Float:     return "Float";
        case P::Bool:      return "Bool";
        case P::Int:       return "Int";
        case P::String:    return "String";
        case P::Vec2:      return "Vec2";
        case P::Color:     return "Color";
        case P::Ref:       return "Ref";
        case P::Transform: return "Transform";
        case P::Enum:      return "Enum";
        case P::Struct:    return "Struct";
        case P::Vec3:      return "Vec3";
        case P::Vec4:      return "Vec4";
        case P::Double:    return "Double";
    }
    return "Exec";
}

std::string valueType(PinType t, bool isArray)
{
    const char* scalar = "int";
    switch (t)
    {
        case P::Float:     scalar = "float"; break;
        case P::Double:    scalar = "double"; break;
        case P::Bool:      scalar = "bool"; break;
        case P::Int:
        case P::Enum:      scalar = "int"; break;
        case P::String:    scalar = "std::string"; break;
        case P::Vec2:      scalar = "glm::vec2"; break;
        case P::Vec3:      scalar = "glm::vec3"; break;
        case P::Vec4:      scalar = "::hc::Vec4"; break;
        case P::Color:     scalar = "glm::vec4"; break;
        case P::Ref:       scalar = "uint32_t"; break;
        case P::Transform: scalar = "::hc::Transform"; break;
        case P::Struct:    scalar = "HorizonCode::Value"; break;
        case P::Exec:      scalar = "void"; break;
    }
    return isArray ? "std::vector<" + std::string(scalar) + ">" : std::string(scalar);
}

std::string engineEnumCppType(const char* typeName)
{
    // "engine:Rendering.DLSS.DLSSUpscalingMode" → "::Engine::Rendering::DLSS::DLSSUpscalingMode".
    // Only the public API's enums have a path; the older engine: keys and project
    // enums stay ints in C++.
    const std::string key = typeName ? typeName : "";
    const std::string prefix = "engine:";
    if (key.rfind(prefix, 0) != 0 || key.find('.') == std::string::npos) return {};
    std::string s = "::Engine::";
    for (size_t i = prefix.size(); i < key.size(); ++i)
        s += key[i] == '.' ? std::string("::") : std::string(1, key[i]);
    return s;
}

namespace {

// Argument i of a direct call, as the callee takes it.
std::string argExpr(const ApiFn& fn, size_t i, const std::string& ctx,
                    const std::vector<std::string>& args, const std::vector<bool>* wired)
{
    const ApiParam& p = fn.params[i];
    // The registry's thunk substitutes the caller for a 0 here (EngineApi.cpp,
    // the selfDefault post-passes); a direct call asks the same function.
    if (p.selfDefault && p.type == P::Ref)
        return std::string(wired && i < wired->size() && (*wired)[i] ? "Engine::detail::widgetOrNone("
                                                                     : "Engine::detail::widgetOrSelf(") +
               ctx + ", " + args[i] + ", \"" + fn.id + "\")";
    if (p.selfDefault)
        return "Engine::detail::entityOrSelf(" + ctx + ", " + args[i] + ", \"" + fn.id + "\")";
    if (const std::string e = p.type == P::Enum && !p.isArray ? engineEnumCppType(p.typeName)
                                                                : std::string();
        !e.empty())
        // An Engine:: enum is an enum class; the pin carries its number.
        return "static_cast<" + e + ">(" + args[i] + ")";
    return args[i];
}

} // namespace

std::string callExpr(const ApiFn& fn, const std::string& ctx,
                     const std::vector<std::string>& args, const std::vector<bool>* wired)
{
    if (fn.cppForm == CppForm::Thunk || args.size() != fn.params.size()) return {};
    std::string s = std::string(fn.cppCall) + "(";
    bool first = true;
    if (fn.cppForm == CppForm::Ctx) { s += ctx; first = false; }
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (!first) s += ", ";
        first = false;
        s += argExpr(fn, i, ctx, args, wired);
    }
    return s + ")";
}

std::string memberCallExpr(const ApiFn& fn, const std::string& ctx, const std::vector<std::string>& args)
{
    const HandleRole role = handleRoleOf(fn);
    if (role.form == HandleForm::None || fn.cppForm == CppForm::Thunk || args.size() != fn.params.size() ||
        args.empty())
        return {};
    // The handle object the first argument names: e.transform().forward(), player.name().
    const ApiParam& h = fn.params[0];
    const std::string self = argExpr(fn, 0, ctx, args, nullptr);
    std::string s = std::string("::Engine::") + h.handle + "(" +
                    (h.type == P::String ? self : "static_cast<uint32_t>(" + self + ")") + ")";
    if (role.form == HandleForm::Method) s += "." + role.name + "(";
    else
    {
        const std::string id = fn.id;
        s += "." + role.name + "()." + id.substr(id.rfind('.') + 1) + "(";
    }
    for (size_t i = 1; i < args.size(); ++i)
        s += (i > 1 ? ", " : "") + argExpr(fn, i, ctx, args, nullptr);
    return s + ")";
}

const char* asPinHelper(const ApiFn& fn, size_t k)
{
    if (k >= fn.results.size()) return nullptr;
    switch (fn.results[k].type)
    {
        case P::Int:
        case P::Enum:  return "asInt";
        case P::Ref:   return "asRef";
        case P::Color: return "asColor";
        case P::Vec4:  return "asVec4";
        // A row whose C++ answers a double on a Float pin would need "asFloat"
        // here; the static_assert in directCallsSource() names it at its row.
        // None does since Storage.Prefs.number answers a float (Thema 360).
        default:       return nullptr;
    }
}

std::string resultMember(const ApiFn& fn, size_t k)
{
    return k < fn.results.size() && fn.results[k].name ? std::string(fn.results[k].name)
                                                       : std::string();
}

const char* hookArgType(PinType arg)
{
    return arg == P::String ? "const std::string&"
         : arg == P::Struct ? "const HorizonCode::Value&"
         : arg == P::Float  ? "float"
         : arg == P::Bool   ? "bool"
         : arg == P::Vec2   ? "const glm::vec2&"
         : arg == P::Vec3   ? "const glm::vec3&"
         : arg == P::Color  ? "const glm::vec4&" : "int";
}

namespace {

std::string identOf(const char* id)
{
    std::string s = id;
    for (char& ch : s)
        if (ch == '.') ch = '_';
    return s;
}

} // namespace

std::string hookArgName(const HorizonCode::EngineEventDesc& e, size_t i)
{
    // The argument's own name, lower camel ("Other" → other), as a reader of the
    // generated hook would write it.
    std::string n = i < e.args.size() ? e.args[i].name : std::string();
    if (n.empty()) return "arg" + std::to_string(i);
    n[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(n[0])));
    return n;
}

std::string hookParams(const HorizonCode::EngineEventDesc& e, bool argUsed, bool withElem)
{
    // A several-argument event (EngineEventDesc::args): one typed parameter each,
    // named after it where used (hookArgName), after the element of an element event
    // (OnAnimationFinished).
    if (!e.args.empty())
    {
        std::string p = withElem && e.elem ? "int elem, " : "";
        for (size_t i = 0; i < e.args.size(); ++i)
            p += (i ? ", " : "") + std::string(hookArgType(e.args[i].type)) +
                 (argUsed ? " " + hookArgName(e, i) : std::string());
        return p;
    }
    std::string p;
    if (e.elem) p = "int elem";
    if (e.arg != P::Exec)
    {
        if (!p.empty()) p += ", ";
        p += std::string(hookArgType(e.arg)) + (argUsed ? " arg" : "");
    }
    return p;
}

std::string directCallsSource()
{
    std::string s;
    s += "// Generated by `hc_codegen --api-direct` from HE::impl::registry(). Do not edit:\n"
         "// he_tests regenerates it on every build, so a registry row whose cppCall,\n"
         "// cppForm or params do not match its C++ function stops the build here, at\n"
         "// the line that names it. See tests/test_engine_api_direct.cpp.\n"
         "#include <HorizonEngine/HorizonEngineApi.h>\n"
         "#include \"engine_api_direct.h\"\n"
         "\n"
         "namespace he_api_direct {\n"
         "namespace {\n"
         "\n"
         "using P = HorizonCode::PinType;\n"
         "\n"
         "// The argument as generated code holds it: a variable of the pin's C++ type.\n"
         "template <P T> Engine::detail::pin::type<T> arg(const VV& a, size_t k)\n"
         "{\n"
         "    if constexpr (T == P::Struct) return k < a.size() ? a[k] : Value{};\n"
         "    else return ::hc::fromValue<Engine::detail::pin::type<T>>(a, k);\n"
         "}\n"
         "template <P T> std::vector<Engine::detail::pin::type<T>> args(const VV& a, size_t k)\n"
         "{ return ::hc::fromValueArray<Engine::detail::pin::type<T>>(a, k); }\n"
         "\n"
         "// The answer in the pin's shape, boxed the way generated code boxes a value.\n"
         "template <P T, typename X> Value box(const X& x)\n"
         "{\n"
         "    if constexpr (T == P::Struct) return x;\n"
         "    else return ::hc::toValue(Engine::detail::pin::toPin<T>(x));\n"
         "}\n"
         "template <P T, typename X> Value boxArray(const std::vector<X>& x)\n"
         "{ return ::hc::toValue(Engine::detail::pin::toPinArray<T>(x)); }\n"
         "// An enum pin keeps its enum: the Value says which (as ofEnum does).\n"
         "template <typename X> Value boxEnum(const X& x, const char* tn)\n"
         "{\n"
         "    Value v = ::hc::toValue(Engine::detail::pin::toPin<P::Enum>(x));\n"
         "    v.type = P::Enum; v.typeName = tn; return v;\n"
         "}\n"
         "template <typename X> Value boxEnumArray(const std::vector<X>& x, const char* tn)\n"
         "{\n"
         "    Value arr = Value::ofArray(P::Enum, tn);\n"
         "    for (const X& e : x) arr.items.push_back(boxEnum(e, tn));\n"
         "    return arr;\n"
         "}\n"
         "\n";

    auto boxed = [](const ApiParam& r, const std::string& expr)
    {
        if (r.type == P::Enum && r.typeName && *r.typeName)
            return std::string(r.isArray ? "boxEnumArray(" : "boxEnum(") + expr + ", \"" +
                   r.typeName + "\")";
        return std::string(r.isArray ? "boxArray<P::" : "box<P::") + pinTypeName(r.type) +
               ">(" + expr + ")";
    };

    std::vector<std::string> names;
    std::vector<bool> hasMember;
    for (const ApiFn& fn : registry())
    {
        if (fn.cppForm == CppForm::Thunk) continue;
        const std::string name = identOf(fn.id);
        names.push_back(name);

        std::vector<std::string> a;
        for (size_t i = 0; i < fn.params.size(); ++i)
        {
            const ApiParam& p = fn.params[i];
            a.push_back(std::string(p.isArray ? "args<P::" : "arg<P::") + pinTypeName(p.type) +
                        ">(a, " + std::to_string(i) + ")");
        }
        const std::string freeCall = callExpr(fn, "ctx", a);
        // The handles' members are written by hand (Engine/<Module>/*.h); the call
        // through the member is emitted here too, so a missing or differently typed
        // one stops this build and a wrongly forwarding one fails the parity test.
        const std::string memberCall = memberCallExpr(fn, "ctx", a);
        hasMember.push_back(!memberCall.empty());

        for (const bool viaMember : { false, true })
        {
            if (viaMember && memberCall.empty()) break;
            const std::string& call = viaMember ? memberCall : freeCall;
            s += "// " + std::string(fn.id) + " (" + (fn.displayName ? fn.displayName : fn.id) + ")" +
                 (viaMember ? ", the handle's member form" : "") + "\n";
            s += "VV " + std::string(viaMember ? "m_" : "") + name + "(HE::impl::Ctx& ctx, const VV& a)\n{\n";
            if (viaMember)
                s += "    static_assert(std::is_same_v<std::decay_t<decltype(" + freeCall + ")>, std::decay_t<decltype(" +
                     memberCall + ")>>, \"" + fn.id + ": the member form answers another type\");\n";
            if (fn.params.empty()) s += "    (void)a;\n";
            // Generated code opens Engine::Scripting::HorizonCode::Scope, which is what the public API reads
            // its caller from; the parity call does the same.
            if (isEngineApiId(fn.id)) s += "    ::Engine::detail::CallerScope caller(ctx);\n";
            // The HorizonCode emitter uses these answers as returned (no pin::as*
            // around them), so they have to BE the pin's C++ type already.
            for (size_t i = 0; i < fn.results.size(); ++i)
            {
                const ApiParam& r = fn.results[i];
                if (asPinHelper(fn, i) || r.type == P::Struct) continue;
                const std::string of = fn.results.size() == 1 ? call
                                                              : "(" + call + ")." + resultMember(fn, i);
                s += "    static_assert(std::is_same_v<std::decay_t<decltype(" + of + ")>, " +
                     valueType(r.type, r.isArray) + ">, \"" + fn.id + ": result '" +
                     (r.name ? r.name : "") + "' is used as returned\");\n";
            }
            if (fn.results.empty())
            {
                s += "    " + call + ";\n    return {};\n";
            }
            else if (fn.results.size() == 1)
            {
                s += "    return { " + boxed(fn.results[0], call) + " };\n";
            }
            else
            {
                // A struct whose members ARE the result pins, by name: generated
                // code reads `raycast(…).point`, so a member named differently
                // from its pin stops this build at the row's line.
                std::string ret;
                for (size_t i = 0; i < fn.results.size(); ++i)
                    ret += (i ? ", " : "") + boxed(fn.results[i], "r." + resultMember(fn, i));
                s += "    const auto r = " + call + ";\n";
                s += "    return { " + ret + " };\n";
            }
            s += "}\n\n";
        }
    }

    // Every engine event, overridden with the parameter list the HorizonCode
    // emitter writes for it: `override` refuses to compile when the hook in
    // CompiledInstance does not have exactly that signature.
    s += "// The engine's own events (HorizonCode::engineEvents()), as hooks.\n"
         "struct EngineEventHooks : HorizonCode::CompiledInstance\n{\n";
    for (const HorizonCode::EngineEventDesc& e : HorizonCode::engineEvents())
        s += "    void " + std::string(e.hook) + "(" + hookParams(e, false) + ") override {}\n";
    s += "};\n\n";

    // The public API's handles have the same methods in C++ as in Lua and Python
    // (HE::impl::handleRoleOf): a method is a member of the handle
    // (World.Entity.isValid -> Engine::Entity::isValid), a view row a member of
    // that submodule's view (World.Transform.forward ->
    // Engine::World::EntityTransform::forward). The scripts get theirs
    // automatically; the C++ ones are written by hand, so a missing one stops
    // this build here.
    s += "// The handles' C++ member forms (HE::impl::engineHandles()).\n";
    for (const ApiFn& fn : registry())
    {
        const HandleRole role = handleRoleOf(fn);
        // The remote calls' members are variadic (templates), with no address to take;
        // Object::as is overloaded with C++'s as<T>() (its call form is still checked above).
        if (role.form == HandleForm::None || std::string_view(fn.id).rfind("Net.Rpc.call", 0) == 0 ||
            std::string_view(fn.id) == "Scripting.Object.as")
            continue;
        const std::string id = fn.id;
        const std::string path = id.substr(0, id.rfind('.'));
        const std::string name = id.substr(id.rfind('.') + 1);
        std::string member;
        if (role.form == HandleForm::Method)
            member = std::string("::Engine::") + fn.params[0].handle + "::" + role.name;
        else
        {
            std::string view = role.name;
            view[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(view[0])));
            member = "::Engine::" + path.substr(0, path.find('.')) + "::" + fn.params[0].handle +
                     view + "::" + name;
        }
        s += "static_assert(std::is_member_function_pointer_v<decltype(&" + member + ")>, \"" +
             id + ": C++ has no member " + member + "\");\n";
    }
    // The second doors (EngineHandle::aliases): entity.submergedShare(),
    // spline.lake().setLevel(l) -> Engine::World::EntityLake::setLevel.
    for (const EngineHandle& h : engineHandles())
        for (const EngineHandleAlias& a : h.aliases)
        {
            const std::string id = a.rowId;
            std::string member;
            if (!*a.view) member = std::string("::Engine::") + h.name + "::" + a.name;
            else
            {
                std::string view = a.view;
                view[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(view[0])));
                member = "::Engine::" + id.substr(0, id.find('.')) + "::" + h.name + view + "::" + a.name;
            }
            s += "static_assert(std::is_member_function_pointer_v<decltype(&" + member + ")>, \"" +
                 id + ": C++ has no member " + member + "\");\n";
        }
    s += "\n";

    s += "} // namespace\n\n"
         "const std::vector<Row>& rows()\n{\n"
         "    static const std::vector<Row> t = {\n";
    size_t k = 0;
    for (const ApiFn& fn : registry())
    {
        if (fn.cppForm == CppForm::Thunk) continue;
        s += "        { \"" + std::string(fn.id) + "\", &" + names[k] + ", " +
             (hasMember[k] ? "&m_" + names[k] : std::string("nullptr")) + " },\n";
        ++k;
    }
    s += "    };\n    return t;\n}\n\n"
         "size_t engineEventHookCount() { return " +
         std::to_string(HorizonCode::engineEvents().size()) + "; }\n\n"
         "} // namespace he_api_direct\n";
    return s;
}

} // namespace HE::impl::cpp
