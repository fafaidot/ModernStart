#include "app/AppWindow.h"
#include "app/DwmCornerManager.h"
#include "app/ServiceManager.h"
#include "common/Protocol.h"

#include <shellapi.h>
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

bool g_hasConsole = false;

void AttachConsoleIfPresent() {
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        g_hasConsole = true;
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
    }
}

void PrintOut(const std::wstring& msg) {
    if (g_hasConsole) {
        wprintf(L"[ModernStart] %ls\n", msg.c_str());
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    AttachConsoleIfPresent();
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::wstring cmd = (argc >= 2) ? argv[1] : L"";
    int initialTab = 0; // 0 = Overview, 1 = Start Menu, 2 = Taskbar, 3 = Widgets, 4 = Context Menus, 5 = Window Corners, 6 = System
    if (cmd == L"--tab" && argc >= 3) {
        std::wstring tabName = argv[2];
        if (_wcsicmp(tabName.c_str(), L"welcome") == 0 || _wcsicmp(tabName.c_str(), L"overview") == 0) initialTab = 0;
        else if (_wcsicmp(tabName.c_str(), L"startmenu") == 0 || _wcsicmp(tabName.c_str(), L"start") == 0) initialTab = 1;
        else if (_wcsicmp(tabName.c_str(), L"taskbar") == 0) initialTab = 2;
        else if (_wcsicmp(tabName.c_str(), L"widgets") == 0 || _wcsicmp(tabName.c_str(), L"widget") == 0) initialTab = 3;
        else if (_wcsicmp(tabName.c_str(), L"context") == 0 || _wcsicmp(tabName.c_str(), L"contextmenu") == 0) initialTab = 4;
        else if (_wcsicmp(tabName.c_str(), L"corners") == 0 || _wcsicmp(tabName.c_str(), L"corner") == 0 || _wcsicmp(tabName.c_str(), L"dwm") == 0) initialTab = 5;
        else if (_wcsicmp(tabName.c_str(), L"service") == 0 || _wcsicmp(tabName.c_str(), L"advanced") == 0 || _wcsicmp(tabName.c_str(), L"system") == 0) initialTab = 6;
        cmd.clear();
    } else if (cmd == L"--taskbar") {
        initialTab = 2;
        cmd.clear();
    } else if (cmd == L"--widgets" || cmd == L"--widget") {
        initialTab = 3;
        cmd.clear();
    } else if (cmd == L"--context") {
        initialTab = 4;
        cmd.clear();
    } else if (cmd == L"--corners" || cmd == L"--corner") {
        initialTab = 5;
        cmd.clear();
    } else if (cmd == L"--startmenu" || cmd == L"--settings") {
        initialTab = 1;
        cmd.clear();
    } else if (cmd == L"--advanced" || cmd == L"--system") {
        initialTab = 6;
        cmd.clear();
    }

    int exitCode = 0;

    if (cmd == L"--service") {
        exitCode = nsm::ServiceManager::RunServiceLoop();
    } else if (cmd == L"--install") {
        std::wstring status;
        const bool ok = nsm::ServiceManager::InstallApp(&status);
        PrintOut(status);
        exitCode = ok ? 0 : 1;
    } else if (cmd == L"--uninstall") {
        std::wstring status;
        const bool ok = nsm::ServiceManager::UninstallApp(&status);
        PrintOut(status);
        exitCode = ok ? 0 : 1;
    } else if (cmd == L"--reload") {
        const bool ok = nsm::ServiceManager::ReloadShellDll();
        PrintOut(ok ? L"Reloaded into explorer.exe." : L"Failed to reload into explorer.exe.");
        exitCode = ok ? 0 : 1;
    } else if (cmd == L"--unload") {
        const bool ok = nsm::ServiceManager::UnloadShellDll();
        PrintOut(ok ? L"Unloaded from explorer.exe." : L"Failed to unload.");
        exitCode = ok ? 0 : 1;
    } else if (cmd == L"--dwm-inject") {
        exitCode = nsm::DwmCornerManager::RunElevatedInject();
    } else if (cmd == L"--dwm-unload") {
        exitCode = nsm::DwmCornerManager::RunElevatedUnload();
    } else if (cmd == L"--dwm-resolve") {
        nsm::DwmCornerStateFile st{};
        std::wstring err;
        const bool ok = nsm::DwmCornerManager::ResolveUdwmSymbols(st, &err);
        if (ok) {
            wchar_t buf[256]{};
            swprintf_s(buf, L"Resolved uDWM.dll RVAs: GetRadius=0x%X GetFloat=0x%X SetBorder=0x%X GetStyle=0x%X IsMax=0x%X GetData=0x%X IsGhost=0x%X UpdateVis=0x%X Hide=0x%X",
                       st.rvaGetRadiusFromCornerStyle, st.rvaGetFloatCornerRadiusForCurrentStyle,
                       st.rvaSetBorderParameters, st.rvaGetEffectiveCornerStyle,
                       st.rvaIsMaximizedOrSnapped, st.rvaGetWindowData,
                       st.rvaIsGhostWindow, st.rvaUpdateWindowVisuals, st.rvaVisualHide);
            PrintOut(buf);
        } else {
            PrintOut(L"Symbol resolution failed: " + err);
        }
        exitCode = ok ? 0 : 1;
    } else if (cmd == L"--status") {
        PrintOut(nsm::ServiceManager::IsServiceRunning() ? L"Service: RUNNING (High Priority)" : L"Service: STOPPED");
        PrintOut(nsm::ServiceManager::IsShellActive() ? L"Shell Hook: ACTIVE inside explorer.exe" : L"Shell Hook: INACTIVE");
        PrintOut(nsm::DwmCornerManager::IsDwmHookActive() ? L"DWM Corner Hook: ACTIVE inside dwm.exe" : L"DWM Corner Hook: INACTIVE");
        PrintOut(nsm::ServiceManager::IsInstalled() ? (L"Installed: " + nsm::ServiceManager::GetInstallDir()) : L"Installed: NO (portable)");
        PrintOut(nsm::ServiceManager::IsServiceTaskInstalled() ? L"Logon Task: ModernStartService (Priority 4)" : L"Logon Task: NOT REGISTERED");
    } else {
        // Single-instance Settings App Window
        if (HWND existing = FindWindowW(nsm::kModernStartAppClass, nullptr)) {
            if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
            PostMessageW(existing, nsm::WM_APP_SWITCH_TAB, static_cast<WPARAM>(initialTab), 0);
            SetForegroundWindow(existing);
            if (argv) LocalFree(argv);
            return 0;
        }

        // Ensure background service is running if installed
        if (!nsm::ServiceManager::IsServiceRunning()) {
            nsm::ServiceManager::StartBackgroundService();
        }

        nsm::AppWindow app;
        if (app.Create(hInstance, initialTab)) {
            exitCode = app.RunMessageLoop();
            app.Destroy();
        } else {
            exitCode = 1;
        }
    }

    if (argv) LocalFree(argv);
    return exitCode;
}
