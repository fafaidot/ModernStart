#include "common/DwmCornerProtocol.h"
#include "dwm/InlineHook.h"

#include <dwmapi.h>
#include <sddl.h>
#include <shlobj.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace {

HMODULE g_hModule = nullptr;
HANDLE g_workerThread = nullptr;
HANDLE g_activeMutex = nullptr;
HANDLE g_reloadEvent = nullptr;
HANDLE g_unloadEvent = nullptr;

struct LiveSettings {
    bool enabled = false;
    float radius = -1.0f;
    float smallRadius = -1.0f;
    float tooltipRadius = -1.0f;
    uint32_t roundMaximized = 0; // 0=none, 1=snapped, 2=snappedAndMaximized
    int generation = 1;
};

LiveSettings g_settings{};
std::atomic<bool> g_hooksActive{false};
size_t g_windowDataHwndOffset = SIZE_MAX;

// Original function pointers
using GetRadiusFromCornerStyle_t = float(WINAPI*)(void* pThis);
GetRadiusFromCornerStyle_t GetRadiusFromCornerStyle_Orig = nullptr;

using GetFloatCornerRadiusForCurrentStyle_t = float(WINAPI*)(void* pThis);
GetFloatCornerRadiusForCurrentStyle_t GetFloatCornerRadiusForCurrentStyle_Orig = nullptr;

using SetBorderParameters_t = long(WINAPI*)(void* pThis,
                                            const RECT& borderRect,
                                            float cornerRadius,
                                            int dpi,
                                            const void* color,
                                            int borderStyle,
                                            int shadowStyle);
SetBorderParameters_t SetBorderParameters_Orig = nullptr;

using GetEffectiveCornerStyle_t = int(WINAPI*)(void* pThis);
GetEffectiveCornerStyle_t GetEffectiveCornerStyle_Orig = nullptr;

using IsMaximizedOrSnapped_t = bool(WINAPI*)(void* pThis);
IsMaximizedOrSnapped_t IsMaximizedOrSnapped_Orig = nullptr;

using GetWindowData_t = void*(WINAPI*)(void* pThis);
GetWindowData_t GetWindowData_Orig = nullptr;

using UpdateWindowVisuals_t = long(WINAPI*)(void* pThis);
UpdateWindowVisuals_t UpdateWindowVisuals_Orig = nullptr;

using CVisual_Hide_t = void(WINAPI*)(void* pThis);
CVisual_Hide_t CVisual_Hide_Orig = nullptr;

nsm::dwm::InlineHook g_hookGetRadius;
nsm::dwm::InlineHook g_hookGetFloatRadius;
nsm::dwm::InlineHook g_hookSetBorderParams;
nsm::dwm::InlineHook g_hookGetEffectiveStyle;
nsm::dwm::InlineHook g_hookUpdateWindowVisuals;

std::wstring GetProgramDataDir() {
    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH) > 0) {
        return std::wstring(buf) + L"\\" + nsm::kDwmProgramDataSubdir;
    }
    return std::wstring(L"C:\\ProgramData\\") + nsm::kDwmProgramDataSubdir;
}

void LogLine(const char* fmt, ...) {
    const std::wstring path = GetProgramDataDir() + L"\\" + nsm::kDwmLogFileName;
    HANDLE hFile = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return;

    char msg[512]{};
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf_s(msg, sizeof(msg), _TRUNCATE, fmt, ap);
    va_end(ap);

    if (n > 0) {
        DWORD written = 0;
        WriteFile(hFile, msg, static_cast<DWORD>(n), &written, nullptr);
        const char crlf[2] = {'\r', '\n'};
        WriteFile(hFile, crlf, 2, &written, nullptr);
    }
    CloseHandle(hFile);
}

bool ReadStateFile(nsm::DwmCornerStateFile& out) {
    const std::wstring path = GetProgramDataDir() + L"\\" + nsm::kDwmStateFileName;
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    nsm::DwmCornerStateFile tmp{};
    DWORD read = 0;
    const BOOL ok = ReadFile(hFile, &tmp, sizeof(tmp), &read, nullptr);
    CloseHandle(hFile);
    if (!ok || read != sizeof(tmp)) return false;
    if (tmp.magic != nsm::kDwmCornerStateMagic || tmp.version != nsm::kDwmCornerStateVersion) return false;
    out = tmp;
    return true;
}

float FloatAbove(int value, int ulps) {
    if (value < 0) return -1.0f;
    float result = static_cast<float>(value);
    for (int i = 0; i < ulps; ++i) {
        result = std::nextafter(result, std::numeric_limits<float>::max());
    }
    return result;
}

void ApplyStateToLiveSettings(const nsm::DwmCornerStateFile& st) {
    g_settings.enabled = (st.enabled != 0);
    g_settings.generation = static_cast<int>(st.generation > 0 ? st.generation : 1);
    const int genBump = (g_settings.generation % 64) + 1;
    g_settings.radius = FloatAbove(std::clamp<int>(st.radiusPx, 0, 32), genBump);
    g_settings.smallRadius = (st.smallRadiusPx < 0)
        ? -1.0f
        : FloatAbove(std::clamp<int>(st.smallRadiusPx, 0, 20), 1);
    g_settings.tooltipRadius = (st.tooltipRadiusPx < 0)
        ? -1.0f
        : FloatAbove(std::clamp<int>(st.tooltipRadiusPx, 0, 16), 1);
    g_settings.roundMaximized = st.roundMaximized;
}

void RequestDwmRefresh() {
    if (HWND hDwm = FindWindowW(L"Dwm", nullptr)) {
        PostMessageW(hDwm, WM_SYSCOLORCHANGE, 0, 0);
    }
}

// Recover CWindowData::hwnd offset from CWindowData::IsGhostWindow prologue
// (looks for `mov reg, [rcx+disp8/disp32]`, e.g. 48 8B 49 xx or 48 8B 89 xx xx xx xx).
size_t RecoverHwndOffsetFromIsGhostWindow(const uint8_t* fn) {
    if (!fn) return SIZE_MAX;
    const uint8_t* p = fn;
    for (int i = 0; i < 12; ++i) {
        auto insn = nsm::dwm::InlineHook::DecodeX64Insn(p);
        if (insn.unsupported || insn.length == 0) break;

        // Check for REX.W (0x48 or 0x4C) + 0x8B (MOV r64, r/m64) with rm == 1 (rcx)
        if (insn.length >= 4 && (p[0] == 0x48 || p[0] == 0x4C) && p[1] == 0x8B) {
            const uint8_t modrm = p[2];
            const uint8_t mod = (modrm >> 6) & 3;
            const uint8_t rm = modrm & 7;
            if (rm == 1) {
                if (mod == 1 && insn.length == 4) {
                    return static_cast<size_t>(p[3]);
                }
                if (mod == 2 && insn.length == 7) {
                    uint32_t disp = 0;
                    std::memcpy(&disp, p + 3, 4);
                    return static_cast<size_t>(disp);
                }
            }
        }
        p += insn.length;
    }
    return SIZE_MAX;
}

HWND HwndFromTopLevelWindow(void* pThis) {
    if (g_windowDataHwndOffset == SIZE_MAX || !GetWindowData_Orig || !pThis) {
        return nullptr;
    }
    void* pData = GetWindowData_Orig(pThis);
    if (!pData) return nullptr;
    HWND hwnd = *reinterpret_cast<HWND*>(static_cast<uint8_t*>(pData) + g_windowDataHwndOffset);
    return IsWindow(hwnd) ? hwnd : nullptr;
}

bool HwndHasClass(HWND hwnd, const wchar_t* cls) {
    if (!hwnd) return false;
    wchar_t buf[32]{};
    return GetClassNameW(hwnd, buf, ARRAYSIZE(buf)) > 0 && _wcsicmp(buf, cls) == 0;
}

bool IsTopLevelWindowTooltip(void* pThis) {
    return HwndHasClass(HwndFromTopLevelWindow(pThis), L"tooltips_class32");
}

float RadiusForOriginal(float orig, bool isTooltip) {
    if (!g_settings.enabled) return orig;

    // Idempotent check when downstream hooks see a value already replaced upstream.
    if (orig == g_settings.radius ||
        (g_settings.smallRadius >= 0.0f && orig == g_settings.smallRadius) ||
        (g_settings.tooltipRadius >= 0.0f && orig == g_settings.tooltipRadius)) {
        return orig;
    }

    if (isTooltip && g_settings.tooltipRadius >= 0.0f) {
        return g_settings.tooltipRadius;
    }

    // Win11 defaults: 4.0f for small radius, 8.0f for standard windows.
    const float newVal = (orig < 6.0f) ? g_settings.smallRadius : g_settings.radius;
    if (newVal < 0.0f) return orig;
    return newVal;
}

bool ShouldRoundMaximizedOrSnapped(void* pThis) {
    if (!g_settings.enabled || g_settings.roundMaximized == 0 || g_settings.radius < 0.0f) {
        return false;
    }
    if (IsMaximizedOrSnapped_Orig) {
        if (!IsMaximizedOrSnapped_Orig(pThis)) return false;
    } else if (!GetEffectiveCornerStyle_Orig) {
        return false;
    }
    if (GetEffectiveCornerStyle_Orig && GetEffectiveCornerStyle_Orig(pThis) == DWMWCP_DONOTROUND) {
        return false;
    }
    if (g_settings.roundMaximized == 2) {
        return true; // Snapped and Maximized
    }
    // Snapped only: exclude zoomed (maximized) windows.
    HWND hwnd = HwndFromTopLevelWindow(pThis);
    return hwnd && !IsZoomed(hwnd);
}

float AdjustCornerRadius(void* pThis, float orig, bool canRoundMaxOrSnap) {
    if (!g_settings.enabled) return orig;

    if (orig > 0.0f) {
        const bool isTooltip = (g_settings.tooltipRadius >= 0.0f) && IsTopLevelWindowTooltip(pThis);
        return RadiusForOriginal(orig, isTooltip);
    }

    if (canRoundMaxOrSnap && ShouldRoundMaximizedOrSnapped(pThis)) {
        return g_settings.radius;
    }

    return orig;
}

// --- Hook functions ---

float WINAPI GetRadiusFromCornerStyle_Hook(void* pThis) {
    const float orig = GetRadiusFromCornerStyle_Orig(pThis);
    return AdjustCornerRadius(pThis, orig, false);
}

float WINAPI GetFloatCornerRadiusForCurrentStyle_Hook(void* pThis) {
    const float orig = GetFloatCornerRadiusForCurrentStyle_Orig(pThis);
    return AdjustCornerRadius(pThis, orig, true);
}

long WINAPI SetBorderParameters_Hook(void* pThis,
                                     const RECT& borderRect,
                                     float cornerRadius,
                                     int dpi,
                                     const void* color,
                                     int borderStyle,
                                     int shadowStyle) {
    if (g_settings.enabled && cornerRadius > 0.0f) {
        cornerRadius = RadiusForOriginal(cornerRadius, false);
    }
    return SetBorderParameters_Orig(pThis, borderRect, cornerRadius, dpi, color, borderStyle, shadowStyle);
}

int WINAPI GetEffectiveCornerStyle_Hook(void* pThis) {
    const int orig = GetEffectiveCornerStyle_Orig(pThis);
    if (g_settings.enabled && orig == DWMWCP_DONOTROUND &&
        g_settings.tooltipRadius >= 0.0f && IsTopLevelWindowTooltip(pThis)) {
        return DWMWCP_ROUNDSMALL;
    }
    return orig;
}

constexpr wchar_t kSysShadowProp[] = L"ModernStart_SysShadowHidden";

long WINAPI UpdateWindowVisuals_Hook(void* pThis) {
    if (g_settings.enabled && CVisual_Hide_Orig && g_settings.tooltipRadius >= 0.0f) {
        HWND hwnd = HwndFromTopLevelWindow(pThis);
        if (HwndHasClass(hwnd, L"SysShadow")) {
            if (GetPropW(hwnd, kSysShadowProp) != pThis) {
                CVisual_Hide_Orig(pThis);
                SetPropW(hwnd, kSysShadowProp, pThis);
            }
            return 0;
        }
    }
    return UpdateWindowVisuals_Orig(pThis);
}

SECURITY_ATTRIBUTES MakePermissiveKernelSA(PSECURITY_DESCRIPTOR* outSd) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    *outSd = nullptr;
    // Allow Everyone + Authenticated Users + Admins + SYSTEM full access to our sync objects.
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:(A;;GA;;;WD)(A;;GA;;;AU)(A;;GA;;;BA)(A;;GA;;;SY)",
            SDDL_REVISION_1, outSd, nullptr)) {
        sa.lpSecurityDescriptor = *outSd;
    }
    return sa;
}

bool VerifyUdwmIdentity(HMODULE hUdwm, const nsm::DwmCornerStateFile& st) {
    const auto* base = reinterpret_cast<const uint8_t*>(hUdwm);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    return nt->FileHeader.TimeDateStamp == st.udwmTimeDateStamp &&
           nt->OptionalHeader.SizeOfImage == st.udwmSizeOfImage;
}

DWORD WINAPI WorkerThreadProc(LPVOID) {
    LogLine("ModernStartDwm: Worker starting in PID %lu", GetCurrentProcessId());

    PSECURITY_DESCRIPTOR pSd = nullptr;
    SECURITY_ATTRIBUTES sa = MakePermissiveKernelSA(&pSd);

    g_reloadEvent = CreateEventW(pSd ? &sa : nullptr, FALSE, FALSE, nsm::kDwmReloadEventName);
    g_unloadEvent = CreateEventW(pSd ? &sa : nullptr, FALSE, FALSE, nsm::kDwmUnloadEventName);

    do {
        nsm::DwmCornerStateFile st{};
        if (!ReadStateFile(st)) {
            LogLine("ModernStartDwm: Failed to read state file");
            break;
        }

        HMODULE hUdwm = GetModuleHandleW(L"uDWM.dll");
        if (!hUdwm) {
            LogLine("ModernStartDwm: uDWM.dll not loaded");
            break;
        }

        if (!VerifyUdwmIdentity(hUdwm, st)) {
            LogLine("ModernStartDwm: uDWM.dll PE identity mismatch (expected ts=%08X sz=%08X)",
                    st.udwmTimeDateStamp, st.udwmSizeOfImage);
            break;
        }

        if (st.rvaGetRadiusFromCornerStyle == 0 || st.rvaSetBorderParameters == 0) {
            LogLine("ModernStartDwm: Required RVAs missing");
            break;
        }

        ApplyStateToLiveSettings(st);

        uint8_t* udwmBase = reinterpret_cast<uint8_t*>(hUdwm);

        // Capture non-hooked helper pointers first
        if (st.rvaIsMaximizedOrSnapped != 0) {
            IsMaximizedOrSnapped_Orig = reinterpret_cast<IsMaximizedOrSnapped_t>(udwmBase + st.rvaIsMaximizedOrSnapped);
        }
        if (st.rvaGetWindowData != 0) {
            GetWindowData_Orig = reinterpret_cast<GetWindowData_t>(udwmBase + st.rvaGetWindowData);
        }
        if (st.rvaVisualHide != 0) {
            CVisual_Hide_Orig = reinterpret_cast<CVisual_Hide_t>(udwmBase + st.rvaVisualHide);
        }
        if (st.rvaIsGhostWindow != 0) {
            g_windowDataHwndOffset = RecoverHwndOffsetFromIsGhostWindow(udwmBase + st.rvaIsGhostWindow);
            LogLine("ModernStartDwm: Recovered CWindowData::hwnd offset = 0x%zX", g_windowDataHwndOffset);
        }

        // Install required hooks
        if (!g_hookGetRadius.Install(udwmBase + st.rvaGetRadiusFromCornerStyle,
                                     reinterpret_cast<void*>(&GetRadiusFromCornerStyle_Hook),
                                     reinterpret_cast<void**>(&GetRadiusFromCornerStyle_Orig))) {
            LogLine("ModernStartDwm: Failed to hook GetRadiusFromCornerStyle at RVA 0x%X", st.rvaGetRadiusFromCornerStyle);
            break;
        }

        if (!g_hookSetBorderParams.Install(udwmBase + st.rvaSetBorderParameters,
                                           reinterpret_cast<void*>(&SetBorderParameters_Hook),
                                           reinterpret_cast<void**>(&SetBorderParameters_Orig))) {
            LogLine("ModernStartDwm: Failed to hook SetBorderParameters at RVA 0x%X", st.rvaSetBorderParameters);
            g_hookGetRadius.Uninstall();
            break;
        }

        // Install optional hooks
        if (st.rvaGetFloatCornerRadiusForCurrentStyle != 0) {
            if (!g_hookGetFloatRadius.Install(udwmBase + st.rvaGetFloatCornerRadiusForCurrentStyle,
                                              reinterpret_cast<void*>(&GetFloatCornerRadiusForCurrentStyle_Hook),
                                              reinterpret_cast<void**>(&GetFloatCornerRadiusForCurrentStyle_Orig))) {
                LogLine("ModernStartDwm: Optional hook GetFloatCornerRadiusForCurrentStyle skipped");
            }
        }

        if (st.rvaGetEffectiveCornerStyle != 0) {
            if (!g_hookGetEffectiveStyle.Install(udwmBase + st.rvaGetEffectiveCornerStyle,
                                                 reinterpret_cast<void*>(&GetEffectiveCornerStyle_Hook),
                                                 reinterpret_cast<void**>(&GetEffectiveCornerStyle_Orig))) {
                LogLine("ModernStartDwm: Optional hook GetEffectiveCornerStyle skipped");
            }
        }

        if (st.rvaUpdateWindowVisuals != 0 && CVisual_Hide_Orig != nullptr) {
            if (!g_hookUpdateWindowVisuals.Install(udwmBase + st.rvaUpdateWindowVisuals,
                                                   reinterpret_cast<void*>(&UpdateWindowVisuals_Hook),
                                                   reinterpret_cast<void**>(&UpdateWindowVisuals_Orig))) {
                LogLine("ModernStartDwm: Optional hook UpdateWindowVisuals skipped");
            }
        }

        g_activeMutex = CreateMutexW(pSd ? &sa : nullptr, TRUE, nsm::kDwmActiveMutexName);
        if (pSd) { LocalFree(pSd); pSd = nullptr; }

        g_hooksActive.store(true);
        LogLine("ModernStartDwm: Hooks installed! enabled=%u radius=%d small=%d tooltip=%d maxMode=%u",
                st.enabled, st.radiusPx, st.smallRadiusPx, st.tooltipRadiusPx, st.roundMaximized);
        RequestDwmRefresh();

        // Event loop: wait for reload or unload signals
        HANDLE waitHandles[2] = {g_reloadEvent, g_unloadEvent};
        while (true) {
            const DWORD wr = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
            if (wr == WAIT_OBJECT_0) {
                nsm::DwmCornerStateFile updated{};
                if (ReadStateFile(updated)) {
                    ApplyStateToLiveSettings(updated);
                    LogLine("ModernStartDwm: Reloaded enabled=%u radius=%d small=%d tooltip=%d maxMode=%u",
                            updated.enabled, updated.radiusPx, updated.smallRadiusPx,
                            updated.tooltipRadiusPx, updated.roundMaximized);
                    RequestDwmRefresh();
                }
            } else {
                break; // Unload event or error
            }
        }
    } while (false);

    if (pSd) { LocalFree(pSd); pSd = nullptr; }
    LogLine("ModernStartDwm: Unloading hooks...");
    g_settings.enabled = false;
    g_hooksActive.store(false);

    g_hookUpdateWindowVisuals.Uninstall();
    g_hookGetEffectiveStyle.Uninstall();
    g_hookGetFloatRadius.Uninstall();
    g_hookSetBorderParams.Uninstall();
    g_hookGetRadius.Uninstall();

    // Refresh DWM so all windows immediately restore default Windows 11 corners
    RequestDwmRefresh();
    Sleep(120);

    g_hookUpdateWindowVisuals.FreeTrampoline();
    g_hookGetEffectiveStyle.FreeTrampoline();
    g_hookGetFloatRadius.FreeTrampoline();
    g_hookSetBorderParams.FreeTrampoline();
    g_hookGetRadius.FreeTrampoline();

    if (g_reloadEvent) { CloseHandle(g_reloadEvent); g_reloadEvent = nullptr; }
    if (g_unloadEvent) { CloseHandle(g_unloadEvent); g_unloadEvent = nullptr; }
    if (g_activeMutex) { ReleaseMutex(g_activeMutex); CloseHandle(g_activeMutex); g_activeMutex = nullptr; }

    LogLine("ModernStartDwm: Cleanly unloaded.");
    FreeLibraryAndExitThread(g_hModule, 0);
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        g_workerThread = CreateThread(nullptr, 0, WorkerThreadProc, nullptr, 0, nullptr);
        if (g_workerThread) {
            CloseHandle(g_workerThread);
            g_workerThread = nullptr;
        }
    }
    return TRUE;
}
