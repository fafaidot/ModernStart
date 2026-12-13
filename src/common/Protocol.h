#pragma once

#include <windows.h>

namespace nsm {

inline constexpr wchar_t kDllName[] = L"ModernStartShell.dll";
inline constexpr wchar_t kTapDllName[] = L"ModernStartTap.dll";
inline constexpr wchar_t kDwmDllName[] = L"ModernStartDwm.dll";
inline constexpr wchar_t kLoaderExeName[] = L"ModernStartLoader.exe";

inline constexpr wchar_t kMenuWindowClass[] = L"ModernStart_AcrylicHostWnd";
inline constexpr wchar_t kPowerWindowClass[] = L"ModernStart_PowerPopupWnd";
inline constexpr wchar_t kContextWindowClass[] = L"ModernStart_ContextPopupWnd";
inline constexpr wchar_t kPropertiesWindowClass[] = L"ModernStart_PropertiesWnd";
inline constexpr wchar_t kVolumeWindowClass[] = L"ModernStart_VolumeOsdWnd";
inline constexpr wchar_t kTaskbarBackdropWindowClass[] = L"ModernStart_TaskbarBackdropWnd";

inline constexpr wchar_t kUnloadEventName[] = L"Local\\ModernStart_UnloadEvent_v1";
inline constexpr wchar_t kLegacyUnloadEventName[] = L"Local\\NewStartMenu_UnloadEvent_v1";
inline constexpr wchar_t kToggleEventName[] = L"Local\\ModernStart_ToggleEvent_v1";
inline constexpr wchar_t kPropertiesEventName[] = L"Local\\ModernStart_PropertiesEvent_v1";
inline constexpr wchar_t kTaskbarEventName[] = L"Local\\ModernStart_TaskbarEvent_v1";
inline constexpr wchar_t kReloadConfigEventName[] = L"Local\\ModernStart_ReloadConfigEvent_v1";
inline constexpr wchar_t kReloadOsSettingsEventName[] = L"Local\\ModernStart_ReloadOsSettingsEvent_v1";
inline constexpr wchar_t kServiceMutexName[] = L"Local\\ModernStart_Service_v1";
inline constexpr wchar_t kServiceStopEventName[] = L"Local\\ModernStart_ServiceStop_v1";
inline constexpr wchar_t kRunningMutexName[] = L"Local\\ModernStart_ActiveInExplorer_v1";
inline constexpr wchar_t kLegacyRunningMutexName[] = L"Local\\NewStartMenu_ActiveInExplorer_v1";
inline constexpr wchar_t kDiagMappingName[] = L"Local\\ModernStart_Diag_v1";
inline constexpr wchar_t kModernStartExeName[] = L"ModernStart.exe";
inline constexpr wchar_t kModernStartAppClass[] = L"ModernStart_SettingsAppWnd";
inline constexpr UINT WM_APP_SWITCH_TAB = WM_APP + 120;

struct TaskbarDiagSnapshot {
    float configHeightDip = 0.0f;
    int dpi = 96;
    int trayW = 0;
    int trayH = 0;
    int trayTop = 0;
    int trayBottom = 0;
    int backdropW = 0;
    int backdropH = 0;
    int bridgeW = 0;
    int bridgeH = 0;
    float xamlFrameH = -1.0f;
    float xamlFrameActualH = -1.0f;
    int tapAttached = 0;
    int xamlNodeCount = 0;
    int sysTrayCount = 0;
    int widgetsCount = 0;
    int repeaterCount = 0;
    int runIndCount = 0;
    int fullWidthMode = 0;
    int sysTrayHasClip = 0;
    int sysTrayClipDepth = -1;
    float sysTrayClipW = 0.0f;
    int sysTrayHasOrigXf = 0;
    int sysTrayInsideRepeater = 0;
    int sysTrayXfMode = 0;
    float sysTrayOffsetX = 0.0f;
    float sysTrayActualW = 0.0f;
    float sysTrayVisX = -1.0f;
};

inline constexpr wchar_t kRegistrySubkey[] = L"Software\\ModernStart";
inline constexpr wchar_t kLegacyRegistrySubkey[] = L"Software\\NewStartMenu";
inline constexpr wchar_t kAutorunSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr wchar_t kAutorunValueName[] = L"ModernStart";
inline constexpr wchar_t kLegacyAutorunValueName[] = L"NewStartMenu";
inline constexpr wchar_t kUninstallSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\ModernStart";
inline constexpr wchar_t kServiceTaskName[] = L"ModernStartService";

inline constexpr UINT WM_APP_TOGGLE_START = WM_APP + 101;
inline constexpr UINT WM_APP_SHOW_START = WM_APP + 102;
inline constexpr UINT WM_APP_HIDE_START = WM_APP + 103;
inline constexpr UINT WM_APP_ICON_READY = WM_APP + 104;
inline constexpr UINT WM_APP_INDEX_READY = WM_APP + 105;
inline constexpr UINT WM_APP_UNLOAD_HOST = WM_APP + 106;
inline constexpr UINT WM_APP_POWER_ACTION = WM_APP + 107;
inline constexpr UINT WM_APP_CLOSE_POWER = WM_APP + 108;
inline constexpr UINT WM_APP_OPEN_PROPERTIES = WM_APP + 109;
inline constexpr UINT WM_APP_OPEN_TASKBAR = WM_APP + 110;
inline constexpr UINT WM_APP_TASKBAR_CONTEXT = WM_APP + 111;
inline constexpr UINT WM_APP_DISMISS_POPUPS = WM_APP + 112;
inline constexpr UINT WM_APP_REFRESH_START_CACHE = WM_APP + 113;
inline constexpr UINT WM_APP_VOLUME_STEP = WM_APP + 114;
inline constexpr UINT WM_APP_TRAY_SYNC = WM_APP + 115;

inline constexpr ULONG_PTR kInjectedInputTag = 0x4E534D31ULL; // "NSM1"

enum class PowerAction : UINT {
    Lock = 1,
    Sleep = 2,
    SignOut = 3,
    Restart = 4,
    ShutDown = 5,
};

struct CrashGuardState {
    static bool ShouldAbortForCrashGuard() {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegistrySubkey, 0, KEY_READ | KEY_WRITE, &hKey) != ERROR_SUCCESS) {
            return false;
        }
        DWORD disabled = 0;
        DWORD size = sizeof(disabled);
        if (RegQueryValueExW(hKey, L"Disabled", nullptr, nullptr, reinterpret_cast<LPBYTE>(&disabled), &size) == ERROR_SUCCESS && disabled != 0) {
            RegCloseKey(hKey);
            return true;
        }

        DWORD pending = 0;
        size = sizeof(pending);
        ULONGLONG lastTick = 0;
        DWORD tickSize = sizeof(lastTick);
        const bool hasPending = (RegQueryValueExW(hKey, L"CrashGuardPending", nullptr, nullptr, reinterpret_cast<LPBYTE>(&pending), &size) == ERROR_SUCCESS);
        const bool hasTick = (RegQueryValueExW(hKey, L"LastInitTick64", nullptr, nullptr, reinterpret_cast<LPBYTE>(&lastTick), &tickSize) == ERROR_SUCCESS);

        const ULONGLONG now = GetTickCount64();
        bool abortLoad = false;
        if (hasPending && pending >= 2 && hasTick && (now >= lastTick) && (now - lastTick) < 15000ULL) {
            abortLoad = true;
            const DWORD one = 1;
            RegSetValueExW(hKey, L"LastAbortedByGuard", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof(one));
        }
        RegCloseKey(hKey);
        return abortLoad;
    }

    static void MarkInitStarted() {
        HKEY hKey = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegistrySubkey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
            DWORD pending = 0;
            DWORD size = sizeof(pending);
            ULONGLONG lastTick = 0;
            DWORD tickSize = sizeof(lastTick);
            const ULONGLONG now = GetTickCount64();
            if (RegQueryValueExW(hKey, L"CrashGuardPending", nullptr, nullptr, reinterpret_cast<LPBYTE>(&pending), &size) == ERROR_SUCCESS &&
                RegQueryValueExW(hKey, L"LastInitTick64", nullptr, nullptr, reinterpret_cast<LPBYTE>(&lastTick), &tickSize) == ERROR_SUCCESS &&
                (now >= lastTick) && (now - lastTick) < 15000ULL) {
                pending += 1;
            } else {
                pending = 1;
            }
            RegSetValueExW(hKey, L"CrashGuardPending", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&pending), sizeof(pending));
            RegSetValueExW(hKey, L"LastInitTick64", 0, REG_QWORD, reinterpret_cast<const BYTE*>(&now), sizeof(now));
            RegCloseKey(hKey);
        }
    }

    static void MarkInitStable() {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegistrySubkey, 0, KEY_WRITE, &hKey) == ERROR_SUCCESS) {
            const DWORD zero = 0;
            RegSetValueExW(hKey, L"CrashGuardPending", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
            RegCloseKey(hKey);
        }
    }
};

} // namespace nsm
