#include "common/Protocol.h"
#include "shell/ContextMenuStyler.h"
#include "shell/DesktopWidgets.h"
#include "shell/ExplorerHook.h"
#include "shell/MenuWindow.h"
#include "shell/TaskbarManager.h"
#include "shell/WidgetWindow.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <string>

namespace {

HMODULE g_selfModule = nullptr;
HANDLE g_workerThread = nullptr;
HANDLE g_runningMutex = nullptr;
std::atomic<bool> g_shuttingDown{false};
std::atomic<DWORD> g_hostThreadId{0};

bool IsInsideExplorerProcess() {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) {
        return false;
    }
    const wchar_t* fileName = wcsrchr(exePath, L'\\');
    fileName = fileName ? (fileName + 1) : exePath;
    return _wcsicmp(fileName, L"explorer.exe") == 0;
}

DWORD WINAPI ShellHostThreadProc(LPVOID param) {
    const bool standalone = (param != nullptr);
    const bool inExplorer = !standalone && IsInsideExplorerProcess();

    if (inExplorer) {
        // StartAllBack-style Esc safety bypass: hold Escape while loading to abort cleanly.
        if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
            if (g_workerThread) {
                CloseHandle(g_workerThread);
                g_workerThread = nullptr;
            }
            FreeLibraryAndExitThread(g_selfModule, 0);
            return 0;
        }

        if (nsm::CrashGuardState::ShouldAbortForCrashGuard()) {
            if (g_workerThread) {
                CloseHandle(g_workerThread);
                g_workerThread = nullptr;
            }
            FreeLibraryAndExitThread(g_selfModule, 0);
            return 0;
        }

        g_runningMutex = CreateMutexW(nullptr, TRUE, nsm::kRunningMutexName);
        if (g_runningMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(g_runningMutex);
            g_runningMutex = nullptr;
            if (g_workerThread) {
                CloseHandle(g_workerThread);
                g_workerThread = nullptr;
            }
            FreeLibraryAndExitThread(g_selfModule, 0);
            return 0;
        }

        nsm::CrashGuardState::MarkInitStarted();
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    g_hostThreadId.store(GetCurrentThreadId());

    HANDLE hUnloadEvent = CreateEventW(nullptr, TRUE, FALSE, nsm::kUnloadEventName);
    if (hUnloadEvent) {
        ResetEvent(hUnloadEvent);
    }
    HANDLE hToggleEvent = CreateEventW(nullptr, FALSE, FALSE, nsm::kToggleEventName);
    HANDLE hPropsEvent = CreateEventW(nullptr, FALSE, FALSE, nsm::kPropertiesEventName);
    HANDLE hTaskbarEvent = CreateEventW(nullptr, FALSE, FALSE, nsm::kTaskbarEventName);
    HANDLE hReloadCfgEvent = CreateEventW(nullptr, FALSE, FALSE, nsm::kReloadConfigEventName);
    HANDLE hReloadOsEvent = CreateEventW(nullptr, FALSE, FALSE, nsm::kReloadOsSettingsEventName);

    nsm::MenuWindow menu;
    if (!menu.Create(g_selfModule, standalone)) {
        if (hUnloadEvent) CloseHandle(hUnloadEvent);
        if (hToggleEvent) CloseHandle(hToggleEvent);
        if (hPropsEvent) CloseHandle(hPropsEvent);
        if (hTaskbarEvent) CloseHandle(hTaskbarEvent);
        if (hReloadCfgEvent) CloseHandle(hReloadCfgEvent);
        if (hReloadOsEvent) CloseHandle(hReloadOsEvent);
        if (g_runningMutex) {
            ReleaseMutex(g_runningMutex);
            CloseHandle(g_runningMutex);
            g_runningMutex = nullptr;
        }
        if (SUCCEEDED(comHr)) CoUninitialize();
        if (inExplorer) {
            nsm::CrashGuardState::MarkInitStable();
            if (g_workerThread) {
                CloseHandle(g_workerThread);
                g_workerThread = nullptr;
            }
            FreeLibraryAndExitThread(g_selfModule, 1);
        }
        return 1;
    }

    nsm::TaskbarManager taskbar;
    menu.SetTaskbarManager(&taskbar);
    taskbar.Initialize(
        g_selfModule, inExplorer,
        menu.D3DDevice(), menu.D2DContext(), menu.DXGIFactory(),
        menu.DCompDevice(), menu.GetCompositionHost(), menu.Config());

    nsm::ContextMenuConfig ctxCfg;
    ctxCfg.LoadFromRegistry();
    nsm::ContextMenuStyler ctxStyler;
    ctxStyler.Initialize(g_selfModule, inExplorer, menu.Config(), ctxCfg);

    nsm::WidgetConfig wdgCfg;
    wdgCfg.LoadFromRegistry();
    std::vector<std::unique_ptr<nsm::WidgetWindow>> appBars;
    auto syncAppBars = [&](int targetCount, bool reloadExisting) {
        targetCount = std::clamp(targetCount, 1, 8);
        while (static_cast<int>(appBars.size()) > targetCount) {
            appBars.back()->Destroy();
            appBars.pop_back();
        }
        if (reloadExisting) {
            for (auto& bar : appBars) {
                bar->ReloadConfig();
            }
        }
        while (static_cast<int>(appBars.size()) < targetCount) {
            const int idx = static_cast<int>(appBars.size());
            auto bar = std::make_unique<nsm::WidgetWindow>();
            if (bar->Create(g_selfModule, menu.Indexer(), idx)) {
                appBars.push_back(std::move(bar));
            } else {
                break;
            }
        }
    };
    syncAppBars(wdgCfg.appBarCount, false);
    menu.SetWidgetNotifyCallback([&appBars](UINT msg, WPARAM wp, LPARAM lp) {
        for (auto& bar : appBars) {
            if (bar && bar->Hwnd() && IsWindow(bar->Hwnd())) {
                PostMessageW(bar->Hwnd(), msg, wp, lp);
            }
        }
    });

    nsm::DesktopWidgets desktopWidgets;
    desktopWidgets.Create(g_selfModule);

    nsm::ExplorerHook hooks;
    hooks.SetStartMenuEnabled(menu.Config().enabled);
    hooks.SetScrollVolumeEnabled(taskbar.Config().scrollVolume);
    hooks.SetVisibleBarHitCheck([&taskbar](HWND tray, POINT pt) {
        return taskbar.IsPointInsideVisibleBar(tray, pt);
    });
    hooks.Install(menu.Hwnd(), menu.ContextHwnd(), inExplorer);
    taskbar.SetCacheNotifyHwnd(menu.Hwnd());
    menu.SetRefreshStartCacheCallback([&hooks]() { hooks.RefreshStartButtonCache(); });

    if (standalone) {
        POINT pt{};
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            RECT r{};
            GetWindowRect(primary, &r);
            pt = POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        } else {
            GetCursorPos(&pt);
        }
        menu.ShowAtPoint(pt);
    }

    HANDLE waitHandles[6]{};
    DWORD handleCount = 0;
    DWORD idxUnload = INFINITE;
    DWORD idxToggle = INFINITE;
    DWORD idxProps = INFINITE;
    DWORD idxTaskbar = INFINITE;
    DWORD idxReloadCfg = INFINITE;
    DWORD idxReloadOs = INFINITE;
    if (hUnloadEvent) { idxUnload = handleCount; waitHandles[handleCount++] = hUnloadEvent; }
    if (hToggleEvent) { idxToggle = handleCount; waitHandles[handleCount++] = hToggleEvent; }
    if (hPropsEvent) { idxProps = handleCount; waitHandles[handleCount++] = hPropsEvent; }
    if (hTaskbarEvent) { idxTaskbar = handleCount; waitHandles[handleCount++] = hTaskbarEvent; }
    if (hReloadCfgEvent) { idxReloadCfg = handleCount; waitHandles[handleCount++] = hReloadCfgEvent; }
    if (hReloadOsEvent) { idxReloadOs = handleCount; waitHandles[handleCount++] = hReloadOsEvent; }

    bool running = true;
    while (running && !g_shuttingDown.load()) {
        const DWORD waitRes = MsgWaitForMultipleObjects(
            handleCount, handleCount > 0 ? waitHandles : nullptr,
            FALSE, 1500, QS_ALLINPUT);

        if (idxUnload != INFINITE && waitRes == WAIT_OBJECT_0 + idxUnload) {
            running = false;
            break;
        }
        if (idxToggle != INFINITE && waitRes == WAIT_OBJECT_0 + idxToggle) {
            POINT pt{};
            GetCursorPos(&pt);
            PostMessageW(menu.Hwnd(), nsm::WM_APP_TOGGLE_START, 0, MAKELPARAM(pt.x, pt.y));
        }
        if (idxProps != INFINITE && waitRes == WAIT_OBJECT_0 + idxProps) {
            PostMessageW(menu.Hwnd(), nsm::WM_APP_OPEN_PROPERTIES, 0, 0);
        }
        if (idxTaskbar != INFINITE && waitRes == WAIT_OBJECT_0 + idxTaskbar) {
            PostMessageW(menu.Hwnd(), nsm::WM_APP_OPEN_TASKBAR, 0, 0);
        }
        if ((idxReloadCfg != INFINITE && waitRes == WAIT_OBJECT_0 + idxReloadCfg) ||
            (idxReloadOs != INFINITE && waitRes == WAIT_OBJECT_0 + idxReloadOs)) {
            const bool applyOs = (idxReloadOs != INFINITE && waitRes == WAIT_OBJECT_0 + idxReloadOs);
            nsm::MenuConfig freshMenu;
            freshMenu.LoadFromRegistry();
            menu.ApplyConfig(freshMenu, false);
            hooks.SetStartMenuEnabled(freshMenu.enabled);
            if (!freshMenu.enabled && menu.IsVisible()) {
                menu.Hide();
            }

            nsm::ContextMenuConfig freshCtx;
            freshCtx.LoadFromRegistry();
            ctxStyler.ApplyConfig(freshMenu, freshCtx);

            nsm::TaskbarConfig freshTb;
            freshTb.LoadFromRegistry();
            taskbar.ApplyConfig(freshTb, false, applyOs);
            hooks.SetScrollVolumeEnabled(freshTb.scrollVolume);

            nsm::WidgetConfig freshWdg;
            freshWdg.LoadFromRegistry();
            syncAppBars(freshWdg.appBarCount, true);
            desktopWidgets.ReloadConfig();
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT || msg.message == nsm::WM_APP_UNLOAD_HOST) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    hooks.Uninstall();
    desktopWidgets.Destroy();
    menu.SetWidgetNotifyCallback({});
    for (auto& bar : appBars) {
        if (bar) bar->Destroy();
    }
    appBars.clear();
    ctxStyler.Shutdown();
    taskbar.Shutdown();
    menu.SetTaskbarManager(nullptr);
    menu.Destroy();

    if (inExplorer) {
        nsm::CrashGuardState::MarkInitStable();
    }

    if (hUnloadEvent) CloseHandle(hUnloadEvent);
    if (hToggleEvent) CloseHandle(hToggleEvent);
    if (hPropsEvent) CloseHandle(hPropsEvent);
    if (hTaskbarEvent) CloseHandle(hTaskbarEvent);
    if (hReloadCfgEvent) CloseHandle(hReloadCfgEvent);
    if (hReloadOsEvent) CloseHandle(hReloadOsEvent);
    if (g_runningMutex) {
        ReleaseMutex(g_runningMutex);
        CloseHandle(g_runningMutex);
        g_runningMutex = nullptr;
    }

    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }

    g_hostThreadId.store(0);

    if (inExplorer) {
        if (g_workerThread) {
            CloseHandle(g_workerThread);
            g_workerThread = nullptr;
        }
        FreeLibraryAndExitThread(g_selfModule, 0);
    }
    return 0;
}

} // namespace

extern "C" {

BOOL WINAPI StartMenu_Initialize() {
    if (g_workerThread) {
        return TRUE;
    }
    g_shuttingDown = false;
    g_workerThread = CreateThread(nullptr, 0, &ShellHostThreadProc, nullptr, 0, nullptr);
    return g_workerThread != nullptr;
}

void WINAPI StartMenu_Shutdown() {
    g_shuttingDown = true;
    if (HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kUnloadEventName)) {
        SetEvent(hEvent);
        CloseHandle(hEvent);
    }
    const DWORD tid = g_hostThreadId.load();
    if (tid != 0 && tid != GetCurrentThreadId()) {
        PostThreadMessageW(tid, nsm::WM_APP_UNLOAD_HOST, 0, 0);
        if (g_workerThread) {
            WaitForSingleObject(g_workerThread, 3000);
        }
    }
    if (g_workerThread) {
        CloseHandle(g_workerThread);
        g_workerThread = nullptr;
    }
}

int WINAPI StartMenu_RunStandalone() {
    g_shuttingDown = false;
    return static_cast<int>(ShellHostThreadProc(reinterpret_cast<LPVOID>(1)));
}

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID lpReserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_selfModule = hModule;
        DisableThreadLibraryCalls(hModule);

        // Auto-start only when loaded into explorer.exe (via injection or shell load).
        // Never block loader lock: spawn worker thread immediately unless Escape is held.
        if (IsInsideExplorerProcess() && (GetAsyncKeyState(VK_ESCAPE) & 0x8000) == 0) {
            StartMenu_Initialize();
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        // Never block on thread join inside DllMain (loader lock).
        g_shuttingDown = true;
        if (lpReserved == nullptr) {
            if (HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kUnloadEventName)) {
                SetEvent(hEvent);
                CloseHandle(hEvent);
            }
            if (g_workerThread) {
                CloseHandle(g_workerThread);
                g_workerThread = nullptr;
            }
        }
    }
    return TRUE;
}
