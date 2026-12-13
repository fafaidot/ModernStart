#pragma once

#include <windows.h>

#include <cstdint>

namespace nsm {

inline constexpr uint32_t kDwmCornerStateMagic = 0x4357444DU; // "MDWC"
inline constexpr uint32_t kDwmCornerStateVersion = 1;

// Named Global\ objects shared between ModernStart.exe (user) and ModernStartDwm.dll (dwm.exe).
// All are created with a permissive DACL so both Window Manager\DWM-1 and interactive users can access them.
inline constexpr wchar_t kDwmActiveMutexName[] = L"Global\\ModernStart_DwmCorner_Active_v1";
inline constexpr wchar_t kDwmReloadEventName[] = L"Global\\ModernStart_DwmCorner_Reload_v1";
inline constexpr wchar_t kDwmUnloadEventName[] = L"Global\\ModernStart_DwmCorner_Unload_v1";

// Subfolder under ProgramData (accessible by both interactive users and Window Manager\DWM-1).
inline constexpr wchar_t kDwmProgramDataSubdir[] = L"ModernStart";
inline constexpr wchar_t kDwmStateFileName[] = L"dwm_corners.bin";
inline constexpr wchar_t kDwmLogFileName[] = L"dwm_corners.log";

// Resolved RVAs inside uDWM.dll plus live corner radius configuration.
// Stored in C:\ProgramData\ModernStart\dwm_corners.bin so dwm.exe can read it without accessing user HKCU.
struct DwmCornerStateFile {
    uint32_t magic = kDwmCornerStateMagic;
    uint32_t version = kDwmCornerStateVersion;

    // uDWM.dll PE identity — ModernStartDwm.dll refuses to hook if these don't match the loaded uDWM.dll.
    uint32_t udwmTimeDateStamp = 0;
    uint32_t udwmSizeOfImage = 0;

    // Resolved function RVAs in uDWM.dll (0 = not found / optional).
    uint32_t rvaGetRadiusFromCornerStyle = 0;         // required
    uint32_t rvaSetBorderParameters = 0;              // required
    uint32_t rvaGetFloatCornerRadiusForCurrentStyle = 0; // optional (Win11 23H2/24H2/25H2)
    uint32_t rvaGetEffectiveCornerStyle = 0;          // optional
    uint32_t rvaIsMaximizedOrSnapped = 0;             // optional
    uint32_t rvaGetWindowData = 0;                    // optional
    uint32_t rvaIsGhostWindow = 0;                    // optional (used to recover CWindowData::hwnd offset)
    uint32_t rvaUpdateWindowVisuals = 0;              // optional (used to hide legacy SysShadow for tooltips)
    uint32_t rvaVisualHide = 0;                       // optional

    // Live user settings.
    uint32_t enabled = 0;            // 1 = active override, 0 = pass through original DWM radius
    int32_t radiusPx = 12;           // 0 .. 32
    int32_t smallRadiusPx = 6;       // -1 = keep OS default, or 0 .. 20
    int32_t tooltipRadiusPx = -1;    // -1 = keep OS default, or 0 .. 16
    uint32_t roundMaximized = 0;     // 0 = None, 1 = Snapped, 2 = SnappedAndMaximized
    uint32_t generation = 1;         // Incremented on every settings update to bust DWM border cache
};

} // namespace nsm
