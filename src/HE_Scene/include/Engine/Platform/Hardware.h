#pragma once
// Engine::Platform::Hardware (docs/engine-api-inventory/Platform.md "Hardware"):
// what the machine is, read-only and ungated. A value the machine could not tell
// reads empty, 0 or Unknown, never a guess. The display functions describe the
// display the window is on.
#include <Engine/EngineTypes.h>
#include <string>
#include <vector>

namespace Engine::Platform::Hardware {

// Unknown: a build for another architecture.
HE_ENGINE_ENUM(CpuArchitecture, "Platform.Hardware", X64, Arm64, X86, Unknown)
HE_ENGINE_ENUM(GpuVendor, "Platform.Hardware", Nvidia, Amd, Intel, Apple, Unknown)
// The API the renderer runs on. Unknown before a renderer exists.
HE_ENGINE_ENUM(GraphicsApi, "Platform.Hardware", D3D11, D3D12, OpenGL, Vulkan, Metal, Software, Unknown)
// Every fact as one entry, for a screen that lists them all (info()).
HE_ENGINE_ENUM(HardwareProperty, "Platform.Hardware",
               CpuName, CpuCores, CpuThreads, CpuArchitecture,
               RamTotalMB, RamFreeMB,
               GpuName, GpuVendor, GpuDriver, GpuVramMB, GraphicsApi,
               OsName, OsVersion,
               DisplayWidth, DisplayHeight, DisplayRefreshHz, DisplayScale, DisplayName,
               HasBattery, OnBattery)

std::string     cpuName();
// Physical cores; 0 = unknown.
int             cpuCores();
// Logical processors.
int             cpuThreads();
CpuArchitecture cpuArchitecture();
int             ramTotalMB();
// Available right now.
int             ramFreeMB();
// The GPU the renderer runs on.
std::string     gpuName();
GpuVendor       gpuVendor();
std::string     gpuDriver();
// Dedicated video memory; 0 = unknown.
int             gpuVramMB();
GraphicsApi     graphicsApi();
// Free text with its version ("Windows 11"), no enum.
std::string     osName();
// osName with the build number.
std::string     osVersion();
// Pixels of the current display.
Vec2            displaySize();
// Hertz, fractional; 0 = unknown.
float           displayRefreshRate();
// 1.0 = 100 %; 0 when there is no display.
float           displayScale();
std::string     displayName();
bool            hasBattery();
// A battery exists and the machine runs on it (read live).
bool            isOnBattery();
// The main facts, one line per group (an about box).
std::string     summary();
// The text of one fact; booleans "true"/"false", empty when unknown.
std::string     info(HardwareProperty property);

// The connected displays. displayCount() equals displayNames()'s length.
int                      displayCount();
std::vector<std::string> displayNames();
// One display as a line ("DELL U2723QE (3840x2160 @ 60 Hz, scale 1.50, primary,
// current)"); empty past the end.
std::string              displayDescription(int index);
// The display the window is on; -1 = unknown.
int                      currentDisplayIndex();

// Every graphics adapter. gpuIds() are stable ids ("10de:2786:0"), gpuNames() in
// the same order; gpuDescription(i) one adapter as a line, empty past the end.
int                      gpuCount();
std::vector<std::string> gpuNames();
std::vector<std::string> gpuIds();
std::string              gpuDescription(int index);
// The id of the adapter the renderer runs on ("" before there is a renderer).
std::string              activeGpuId();
// The adapter the game starts on NEXT time ("" = the system's default).
std::string              preferredGpu();
// False for an id not in gpuIds(), or when the choice could not be saved.
bool                     setPreferredGpu(const std::string& id);
// What came of the choice at this start, as a sentence.
std::string              gpuChoiceNote();

} // namespace Engine::Platform::Hardware
