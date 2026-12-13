#pragma once

#include "common/Protocol.h"

#include <windows.h>

#include <string>

namespace nsm {

class ServiceManager {
public:
    static std::wstring GetExePath();
    static std::wstring GetExeDir();
    static std::wstring GetInstallDir();

    static bool IsShellActive();
    static bool IsServiceRunning();
    static bool IsInstalled();
    static bool IsServiceTaskInstalled();
    static bool ReadDiagSnapshot(TaskbarDiagSnapshot& outDiag);

    static bool InjectShellDll(const std::wstring& dllPath);
    static bool UnloadShellDll();
    static bool ReloadShellDll();

    static void SignalLiveConfigReload(bool applyOsSettings);
    static bool StopBackgroundService();
    static bool StartBackgroundService(const std::wstring& exePath = L"");

    static bool InstallApp(std::wstring* outStatus = nullptr);
    static bool UninstallApp(std::wstring* outStatus = nullptr);
    static bool RestartExplorer(std::wstring* outStatus = nullptr);
    static bool RestartWholeApp(int reopenTab = 3);

    // Runs the prioritized automatic background service that keeps ModernStart
    // loaded in explorer.exe and automatically reopens it after Explorer restarts.
    static int RunServiceLoop();

    struct UpdateCheckResult {
        bool success = false;
        bool updateAvailable = false;
        std::wstring latestVersion;
        std::wstring downloadUrl;
        std::wstring errorMessage;
    };

    static UpdateCheckResult CheckForGitHubUpdate();
    static bool DownloadAndLaunchUpdate(const std::wstring& downloadUrl, std::wstring* outError = nullptr);
};

} // namespace nsm
