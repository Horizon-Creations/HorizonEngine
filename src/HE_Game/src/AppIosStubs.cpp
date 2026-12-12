// iOS (Hive #364): there is no system menu bar and, for now, no notification
// centre identity of ours. The game's call sites are #ifdef __APPLE__ (true on
// iOS too), so these answer "not available" instead of AppMacMenu.mm and
// AppNotify.mm, which need AppKit.
#include "AppMacMenu.h"
#include "AppNotify.h"

namespace HE::AppMacMenu {
bool available() { return false; }
void set(const std::vector<HE::AppMenu>&) {}
bool take(std::string&) { return false; }
} // namespace HE::AppMacMenu

namespace HE::AppNotify {
bool available() { return false; }
bool show(const std::string&, const std::string&) { return false; }
} // namespace HE::AppNotify
