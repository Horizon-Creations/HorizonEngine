#pragma once
// A fake application for the Platform rows (window, second window, tray, menu,
// notification, autostart, redraw): every callback a host binds into a Ctx,
// recording what reached it. Shared by the Lua and the Python test so the two
// languages are held to ONE expected list, and both are bound the way the
// applications bind their scripts — through ScriptContext::HostServices::bindCtx.
#include <HorizonScene/EngineApi.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

struct PlatformHostRecorder
{
    std::vector<std::string>    log;
    bool                        maximized = false, autostart = false;
    std::map<std::string, bool> enabled, checked;

    std::function<void(HE::impl::Ctx&)> binder()
    {
        return [this](HE::impl::Ctx& c) {
            auto wh = [](uint32_t w, uint32_t h) { return std::to_string(w) + "x" + std::to_string(h); };
            c.setWindowTitle     = [this](const std::string& t) { log.push_back("title " + t); };
            c.setWindowSize      = [this, wh](uint32_t w, uint32_t h) { log.push_back("size " + wh(w, h)); };
            c.windowSize         = [] { return glm::vec2(1280.0f, 720.0f); };
            c.requestRedraw      = [this] { log.push_back("redraw"); };
            c.holdLoadingScreen  = [this](bool on) { log.push_back(on ? "loading hold" : "loading release"); };
            c.setLoadingProgress = [this](float p) { log.push_back("loading " + std::to_string(static_cast<int>(p * 100.0f + 0.5f)) + "%"); };
            c.minimizeWindow     = [this] { log.push_back("minimize"); };
            c.setWindowMaximized = [this](bool on) { maximized = on; log.push_back(on ? "maximize" : "restore"); };
            c.windowMaximized    = [this] { return maximized; };
            c.openWindow         = [this](const std::string& t, uint32_t, uint32_t) -> uint32_t
            { log.push_back("open " + t); return 7; };
            c.closeWindow        = [this](uint32_t id) { log.push_back("close " + std::to_string(id)); };
            c.setWindowTitleOf   = [this](uint32_t id, const std::string& t)
            { log.push_back("titleOf " + std::to_string(id) + " " + t); };
            c.setWindowSizeOf    = [this, wh](uint32_t id, uint32_t w, uint32_t h)
            { log.push_back("sizeOf " + std::to_string(id) + " " + wh(w, h)); };
            c.windowSizeOf       = [](uint32_t id) { return id == 7 ? glm::vec2(400.0f, 300.0f) : glm::vec2(0.0f); };
            c.showTray           = [this](const std::string& tip) { log.push_back("tray " + tip); };
            c.hideTray           = [this] { log.push_back("trayHide"); };
            c.addTrayItem        = [this](const std::string& id, const std::string& l) { log.push_back("trayItem " + id + " " + l); };
            c.clearTrayMenu      = [this] { log.push_back("trayClear"); };
            c.setAutostart       = [this](bool on) { autostart = on; log.push_back(on ? "autostart on" : "autostart off"); return true; };
            c.autostart          = [this] { return autostart; };
            c.addMenu            = [this](const std::string& id, const std::string& l) { log.push_back("menu " + id + " " + l); };
            c.addMenuItem        = [this](const std::string& m, const std::string& id, const std::string& l, const std::string& sc)
            { log.push_back("item " + m + " " + id + " " + l + " " + sc); };
            c.addMenuSeparator   = [this](const std::string& m) { log.push_back("separator " + m); };
            c.clearMenuBar       = [this] { log.push_back("menuClear"); };
            c.setMenuItemEnabled = [this](const std::string& id, bool on) { enabled[id] = on; };
            c.setMenuItemChecked = [this](const std::string& id, bool on) { checked[id] = on; };
            c.menuItemEnabled    = [this](const std::string& id) { return enabled.count(id) ? enabled[id] : false; };
            c.menuItemChecked    = [this](const std::string& id) { return checked.count(id) ? checked[id] : false; };
            c.notify             = [this](const std::string& t, const std::string& b) { log.push_back("notify " + t + " " + b); return true; };
            c.notifyAvailable    = [] { return true; };
        };
    }

    // What the script below makes the host do, in order.
    static std::vector<std::string> expected()
    {
        return { "title Notes", "size 800x600", "open Tools", "titleOf 7 Palette", "sizeOf 7 640x480",
                 "close 7", "minimize", "maximize", "redraw", "loading hold", "loading 50%", "loading release",
                 "autostart on", "tray Tip",
                 "trayItem show Show", "trayClear", "trayHide", "menu file File",
                 "item file save Save Ctrl+S", "separator file", "menuClear", "notify Hi Body" };
    }
};
