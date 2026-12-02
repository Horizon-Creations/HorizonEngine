// Engine::Platform::{App, Window, Tray, Menu, Notification, Clipboard, Process,
// Permissions, Printing, Hardware} (Thema 360, Platform.md). Each forwards to the
// HE::api function that does the work, in the caller's context.
#include <Engine/Platform/App.h>
#include <Engine/Platform/Window.h>
#include <Engine/Platform/Tray.h>
#include <Engine/Platform/Menu.h>
#include <Engine/Platform/Notification.h>
#include <Engine/Platform/Clipboard.h>
#include <Engine/Platform/Process.h>
#include <Engine/Platform/Permissions.h>
#include <Engine/Platform/Printing.h>
#include <Engine/Platform/Hardware.h>
#include <Engine/UI/Widget.h>
#include "EngineImpl.h"
#include <Diagnostics/HardwareInfo.h>
#include <Diagnostics/Log.h>
#include <cctype>

namespace Engine {

namespace {
HE::api::Ctx& c() { return detail::ctx(); }
// The HE::api window id: 0 is the main window there.
int apiId(::Engine::Window w) { return w.isMain() ? 0 : static_cast<int>(w.id()); }
} // namespace

// ── App ──────────────────────────────────────────────────────────────────────
namespace Platform::App {
void quit()                       { HE::api::app::quit(c()); }
void requestRedraw()              { HE::api::app::requestRedraw(c()); }
void setAutostart(bool enabled)   { HE::api::app::setAutostart(c(), enabled); }
bool isAutostartEnabled()         { return HE::api::app::autostart(c()); }
} // namespace Platform::App

// ── Window ───────────────────────────────────────────────────────────────────
namespace Platform::Window {
::Engine::Window open(const std::string& title, Vec2 size)
{
    const int id = HE::api::window::open(c(), title, static_cast<int>(size.x), static_cast<int>(size.y));
    return ::Engine::Window(id > 0 ? static_cast<uint32_t>(id) : 0u);
}
::Engine::Window main()            { return ::Engine::Window(::Engine::Window::kMain); }
void minimize()                    { HE::api::app::minimize(c()); }
void setMaximized(bool maximized)  { HE::api::app::maximize(c(), maximized); }
bool isMaximized()                 { return HE::api::app::isMaximized(c()); }

namespace Window {
bool isValid(::Engine::Window w) { return w.isValid(); }
void close(::Engine::Window w)
{
    if (!w.isValid()) return;
    if (w.isMain())
    {
        HE_LOG_WARN(Script, "%s", "Window.close: the main window is not closed — end the application with "
                                  "Platform.App.quit");
        return;
    }
    HE::api::window::close(c(), apiId(w));
}
void setTitle(::Engine::Window w, const std::string& title)
{ if (w.isValid()) HE::api::window::setTitle(c(), apiId(w), title); }
void setSize(::Engine::Window w, Vec2 size)
{
    if (w.isValid())
        HE::api::window::setSize(c(), apiId(w), static_cast<int>(size.x), static_cast<int>(size.y));
}
Vec2 size(::Engine::Window w)
{ return w.isValid() ? HE::api::window::size(c(), apiId(w)) : Vec2(0.0f); }
void show(::Engine::Window w, const ::Engine::Widget& widget)
{ if (w.isValid()) HE::api::window::show(c(), apiId(w), static_cast<int>(widget.id())); }
} // namespace Window
} // namespace Platform::Window

namespace Pw = Platform::Window::Window;
void Window::close() const                          { Pw::close(*this); }
void Window::setTitle(const std::string& t) const   { Pw::setTitle(*this, t); }
void Window::setSize(Vec2 s) const                  { Pw::setSize(*this, s); }
Vec2 Window::size() const                           { return Pw::size(*this); }
void Window::show(const ::Engine::Widget& w) const  { Pw::show(*this, w); }

// ── Tray, Menu, Notification ─────────────────────────────────────────────────
namespace Platform::Tray {
void show(const std::string& tooltip)                      { HE::api::app::showTray(c(), tooltip); }
void hide()                                                { HE::api::app::hideTray(c()); }
void addItem(const std::string& id, const std::string& label) { HE::api::app::addTrayItem(c(), id, label); }
void clearMenu()                                           { HE::api::app::clearTrayMenu(c()); }
} // namespace Platform::Tray

namespace Platform::Menu {
void add(const std::string& id, const std::string& label) { HE::api::app::addMenu(c(), id, label); }
void addItem(const std::string& menu, const std::string& id, const std::string& label,
             const std::string& shortcut)
{ HE::api::app::addMenuItem(c(), menu, id, label, shortcut); }
void addSeparator(const std::string& menu)               { HE::api::app::addMenuSeparator(c(), menu); }
void clear()                                             { HE::api::app::clearMenuBar(c()); }
void setItemEnabled(const std::string& id, bool enabled) { HE::api::app::setMenuItemEnabled(c(), id, enabled); }
void setItemChecked(const std::string& id, bool checked) { HE::api::app::setMenuItemChecked(c(), id, checked); }
bool isItemEnabled(const std::string& id)                { return HE::api::app::menuItemEnabled(c(), id); }
bool isItemChecked(const std::string& id)                { return HE::api::app::menuItemChecked(c(), id); }
} // namespace Platform::Menu

namespace Platform::Notification {
bool show(const std::string& title, const std::string& text) { return HE::api::app::notify(c(), title, text); }
bool isAvailable()                                           { return HE::api::app::notifyAvailable(c()); }
} // namespace Platform::Notification

// ── Clipboard, Process, Permissions, Printing ───────────────────────────────
namespace Platform::Clipboard {
std::string text()                   { return HE::api::clipboard::getText(c()); }
void setText(const std::string& t)   { HE::api::clipboard::setText(c(), t); }
bool hasText()                       { return HE::api::clipboard::hasText(c()); }
} // namespace Platform::Clipboard

namespace Platform::Process {
ProcessResult run(const std::string& exe, const std::vector<std::string>& args, float timeoutSeconds)
{
    const HE::api::process::RunResult r = HE::api::process::run(c(), exe, args, timeoutSeconds);
    return { r.ok, r.exitCode, r.out, r.err };
}
bool openUrl(const std::string& url)      { return HE::api::process::openUrl(c(), url); }
std::string which(const std::string& exe) { return HE::api::process::which(c(), exe); }
} // namespace Platform::Process

namespace Platform::Permissions {
bool isFilesGranted()     { return HE::api::perm::get().files; }
bool isProcessesGranted() { return HE::api::perm::get().processes; }
bool isNetworkGranted()   { return HE::api::perm::get().network; }
} // namespace Platform::Permissions

namespace Platform::Printing {
bool toPdf(const std::string& path, const std::string& text, const std::string& title)
{ return HE::api::print::toPdf(c(), path, text, title); }
bool printFile(const std::string& path) { return HE::api::print::file(c(), path); }
bool isAvailable()                      { return HE::api::print::available(c()); }
} // namespace Platform::Printing

// ── Hardware ─────────────────────────────────────────────────────────────────
namespace Platform::Hardware {
namespace hw = HE::api::hardware;
static_assert(static_cast<int>(HE::HardwareProperty::Count) == 20,
              "Platform::Hardware::HardwareProperty mirrors HE::HardwareProperty one to one");

std::string     cpuName()     { return hw::cpuName(); }
int             cpuCores()    { return hw::cpuCores(); }
int             cpuThreads()  { return hw::cpuThreads(); }
CpuArchitecture cpuArchitecture()
{
    const std::string a = hw::cpuArch();   // "x64", "arm64", "x86" or empty
    return a == "x64" ? CpuArchitecture::X64 : a == "arm64" ? CpuArchitecture::Arm64
         : a == "x86" ? CpuArchitecture::X86 : CpuArchitecture::Unknown;
}
int             ramTotalMB()  { return hw::ramTotalMB(); }
int             ramFreeMB()   { return hw::ramFreeMB(); }
std::string     gpuName()     { return hw::gpuName(); }
GpuVendor       gpuVendor()
{
    // HardwareInfo spells them "NVIDIA", "AMD", "Intel", "Apple".
    std::string v = hw::gpuVendor();
    for (char& ch : v) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return v == "nvidia" ? GpuVendor::Nvidia : v == "amd" ? GpuVendor::Amd
         : v == "intel" ? GpuVendor::Intel : v == "apple" ? GpuVendor::Apple : GpuVendor::Unknown;
}
std::string     gpuDriver()   { return hw::gpuDriver(); }
int             gpuVramMB()   { return hw::gpuVramMB(); }
GraphicsApi     graphicsApi()
{
    GraphicsApi a = GraphicsApi::Unknown;
    return enumFromName(hw::graphicsApi(), a) ? a : GraphicsApi::Unknown;
}
std::string     osName()      { return hw::osName(); }
std::string     osVersion()   { return hw::osVersion(); }
Vec2            displaySize()
{ return Vec2(static_cast<float>(hw::displayWidth()), static_cast<float>(hw::displayHeight())); }
float           displayRefreshRate() { return hw::displayRefreshHz(); }
float           displayScale()       { return hw::displayScale(); }
std::string     displayName()        { return hw::displayName(); }
bool            hasBattery()         { return hw::hasBattery(); }
bool            isOnBattery()        { return hw::onBattery(); }
std::string     summary()            { return hw::summary(); }
std::string     info(HardwareProperty p) { return hw::info(static_cast<int>(p)); }

int                      displayCount()                { return hw::displayCount(); }
std::vector<std::string> displayNames()                { return hw::displayNames(); }
std::string              displayDescription(int index) { return hw::displayAt(index); }
int                      currentDisplayIndex()         { return hw::currentDisplayIndex(); }
int                      gpuCount()                    { return hw::gpuCount(); }
std::vector<std::string> gpuNames()                    { return hw::gpuNames(); }
std::vector<std::string> gpuIds()                      { return hw::gpuIds(); }
std::string              gpuDescription(int index)     { return hw::gpuAt(index); }
std::string              activeGpuId()                 { return hw::activeGpuId(); }
std::string              preferredGpu()                { return hw::preferredGpu(); }
bool                     setPreferredGpu(const std::string& id) { return hw::setPreferredGpu(id); }
std::string              gpuChoiceNote()               { return hw::gpuChoiceNote(); }
} // namespace Platform::Hardware

} // namespace Engine
