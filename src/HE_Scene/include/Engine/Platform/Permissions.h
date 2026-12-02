#pragma once
// Engine::Platform::Permissions (docs/engine-api-inventory/Platform.md
// "Permissions", owner answer 81): what the project has been granted, read-only.
// The gating itself stays the engine's.

namespace Engine::Platform::Permissions {

// "Files outside the project".
bool isFilesGranted();
// "Run other programs".
bool isProcessesGranted();
// The network.
bool isNetworkGranted();

} // namespace Engine::Platform::Permissions
