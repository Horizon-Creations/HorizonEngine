// Dumps the public engine API as JSON: every row of HE::impl::registry() with its
// pins, the C++ callee, the handle member a script reaches it through, and the
// editor's description text (HcNodeDocs, compiled in — it only needs EngineApi.h);
// then every engine event a class or script can handle, with its arguments.
//
// Built and run by dump_engine_api.sh against an existing build tree; the
// registry is only knowable by running it, because many rows are added through
// helpers (X-lists, unary rows) that a grep over EngineApi.cpp does not see.

#include "HcNodeDocs.h"

#include <HorizonScene/EngineApi.h>

#include <cstdio>
#include <string>
#include <vector>

namespace
{
const char* pinName(HorizonCode::PinType t)
{
    static const char* kNames[] = { "Exec", "Float", "Bool",  "Int",    "String", "Vec2", "Color",
                                    "Ref",  "Transform", "Enum", "Struct", "Vec3",   "Vec4", "Double" };
    const auto i = static_cast<size_t>(t);
    return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

std::string esc(const std::string& s)
{
    std::string o;
    for (char c : s)
    {
        switch (c)
        {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n";  break;
        case '\t': o += "\\t";  break;
        default:   o += c;
        }
    }
    return o;
}

std::string esc(const char* s) { return s ? esc(std::string(s)) : std::string(); }

// typeName: an enum's or struct's registry key, "handle:<Name>", "asset:<Kind>"
// or "audiobus" — what the page shows instead of the bare pin type.
void pins(const std::vector<HE::impl::ApiParam>& v)
{
    std::printf("[");
    for (size_t i = 0; i < v.size(); ++i)
    {
        const std::string tn = HE::impl::toFuncParam(v[i]).typeName;
        std::printf("%s{\"name\":\"%s\",\"type\":\"%s\",\"typeName\":\"%s\",\"array\":%s,\"self\":%s}",
                    i ? "," : "", esc(v[i].name).c_str(), pinName(v[i].type), esc(tn).c_str(),
                    v[i].isArray ? "true" : "false", v[i].selfDefault ? "true" : "false");
    }
    std::printf("]");
}

void funcParams(const std::vector<HorizonCode::FuncParam>& v)
{
    std::printf("[");
    for (size_t i = 0; i < v.size(); ++i)
        std::printf("%s{\"name\":\"%s\",\"type\":\"%s\",\"typeName\":\"%s\",\"array\":%s,\"self\":false}",
                    i ? "," : "", esc(v[i].name).c_str(), pinName(v[i].type), esc(v[i].typeName).c_str(),
                    v[i].isArray ? "true" : "false");
    std::printf("]");
}
} // namespace

int main()
{
    const auto& reg = HE::impl::registry();
    std::printf("{\"rows\":[\n");
    bool first = true;
    for (const HE::impl::ApiFn& f : reg)
    {
        const std::string id = f.id;
        if (!HE::impl::isEngineApiId(id)) continue; // internal plumbing rows have no public path
        const std::string group = id.substr(0, id.rfind('.'));
        const HE::impl::HandleRole role = HE::impl::handleRoleOf(f);
        const char* form = role.form == HE::impl::HandleForm::Method ? "method"
                         : role.form == HE::impl::HandleForm::View   ? "view" : "";
        std::printf("%s{\"id\":\"%s\",\"group\":\"%s\",\"category\":\"%s\",\"display\":\"%s\","
                    "\"exec\":%s,\"cpp\":\"%s\",\"handle\":\"%s\",\"form\":\"%s\",\"member\":\"%s\","
                    "\"doc\":\"%s\",\"params\":",
                    first ? "" : ",\n", esc(f.id).c_str(), esc(group).c_str(), esc(f.category).c_str(),
                    esc(f.displayName).c_str(), f.isExec ? "true" : "false", esc(f.cppCall).c_str(),
                    role.handle ? esc(role.handle->name).c_str() : "", form, esc(role.name).c_str(),
                    esc(HE::Ed::NodeDocs::engineCall(id)).c_str());
        pins(f.params);
        std::printf(",\"results\":");
        pins(f.results);
        std::printf("}");
        first = false;
    }
    std::printf("\n],\"events\":[\n");
    const auto& events = HorizonCode::engineEvents();
    for (size_t i = 0; i < events.size(); ++i)
    {
        const HorizonCode::EngineEventDesc& e = events[i];
        std::printf("%s{\"name\":\"%s\",\"hook\":\"%s\",\"elem\":%s,\"args\":", i ? ",\n" : "",
                    esc(e.name).c_str(), esc(e.hook).c_str(), e.elem ? "true" : "false");
        if (!e.args.empty())
            funcParams(e.args);
        else if (e.arg != HorizonCode::PinType::Exec)
            funcParams({ HorizonCode::FuncParam{ "Value", e.arg } });
        else
            std::printf("[]");
        std::printf("}");
    }
    std::printf("\n]}\n");
    return 0;
}
