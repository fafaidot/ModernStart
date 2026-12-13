#pragma once

#include "common/Config.h"
#include "common/DwmCornerProtocol.h"

#include <windows.h>

#include <string>

namespace nsm {

class DwmCornerManager {
public:
    static std::wstring GetProgramDataDir();
    static std::wstring GetStateFilePath();
    static std::wstring GetStagedDllPath();

    static bool IsProcessElevated();
    static bool IsDwmHookActive();
    static bool AreSymbolsCached();

    // Resolves uDWM.dll PDB symbols (downloading from Microsoft Symbol Server if needed)
    // and populates RVAs in outState. Uses cached RVAs if uDWM.dll PE identity matches.
    static bool ResolveUdwmSymbols(DwmCornerStateFile& outState, std::wstring* outError = nullptr);

    // Writes updated settings into C:\ProgramData\ModernStart\dwm_corners.bin (preserving RVAs)
    // and signals ModernStartDwm.dll inside dwm.exe to reload & refresh DWM.
    static bool SyncConfigAndNotify(const WindowCornersConfig& cfg, std::wstring* outError = nullptr);

    // Ensures symbols are resolved, stages ModernStartDwm.dll, and injects into dwm.exe.
    // Automatically elevates via UAC (--dwm-inject) if the current process is not elevated.
    static bool InjectDwmDll(const WindowCornersConfig& cfg, bool allowElevation = true, std::wstring* outError = nullptr);

    // Unloads ModernStartDwm.dll from dwm.exe cleanly and restores default Windows 11 corners.
    static bool UnloadDwmDll(bool allowElevation = true, std::wstring* outError = nullptr);

    // Direct elevated entrypoints called by ModernStart.exe --dwm-inject / --dwm-unload.
    static int RunElevatedInject();
    static int RunElevatedUnload();
};

} // namespace nsm
