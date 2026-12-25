// Engine::Localization: the public face of HE::loc (tables, patterns, plurals) and
// of the player's language in HE::impl::settings. Everything here forwards.
#include <Engine/Localization/Localization.h>
#include "HorizonScene/EngineApi.h"
#include <Diagnostics/Logger.h>
#include <Localization/Localization.h>

namespace Engine::Localization {

namespace {
HE::loc::Args argsOf(const std::vector<std::string>& in)
{
    HE::loc::Args out;
    for (const std::string& a : in)
    {
        const std::size_t eq = a.find('=');
        if (eq == std::string::npos) HE_LOG_WARN(Script, "Localization: the argument \"%s\" is not \"name=value\" — left out", a.c_str());
        else out.emplace_back(a.substr(0, eq), a.substr(eq + 1));
    }
    return out;
}
} // namespace

std::string language() { return HE::loc::language(); }
bool setLanguage(const std::string& language) { return HE::impl::settings::setLanguage(language); }
std::vector<std::string> languages()       { return HE::loc::languages(); }
std::vector<std::string> systemLanguages() { return HE::loc::systemLanguages(); }
std::string nativeName(const std::string& language) { return HE::loc::nativeName(language); }
bool hasKey(const std::string& key) { return HE::loc::hasKey(key); }
std::string text(const std::string& key, const std::vector<std::string>& args) { return HE::loc::text(key, argsOf(args)); }
std::string live(const std::string& key, const std::vector<std::string>& args) { return HE::loc::live(key, argsOf(args)); }
std::string formatNumber(double value, int decimals) { return HE::loc::number(value, decimals, HE::loc::language()); }

} // namespace Engine::Localization
