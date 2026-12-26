#include "app/ServiceManager.h"
#include "common/Version.h"

#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <vector>

namespace nsm {

namespace {

DWORD FindExplorerPid() {
    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(tray, &pid);
        if (pid != 0) return pid;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

bool IsDllLoadedInPid(DWORD pid, const wchar_t* dllName) {
    if (pid == 0) return false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return false;

    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, dllName) == 0) {
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

bool FileExists(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

std::wstring GetStartMenuShortcutPath() {
    PWSTR programsDir = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programsDir)) && programsDir) {
        result = std::wstring(programsDir) + L"\\ModernStart.lnk";
        CoTaskMemFree(programsDir);
    }
    return result;
}

bool CreateShortcut(const std::wstring& lnkPath, const std::wstring& targetExe, const std::wstring& workingDir) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    {
        Microsoft::WRL::ComPtr<IShellLinkW> link;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && link) {
            link->SetPath(targetExe.c_str());
            link->SetWorkingDirectory(workingDir.c_str());
            link->SetDescription(L"ModernStart - Custom Start Menu & Taskbar");
            link->SetIconLocation(targetExe.c_str(), 0);
            Microsoft::WRL::ComPtr<IPersistFile> pf;
            if (SUCCEEDED(link.As(&pf)) && pf) {
                ok = SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
            }
        }
    }
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    return ok;
}

bool RunHiddenProcessWait(const std::wstring& cmdLine, DWORD timeoutMs = 10000, DWORD* outExitCode = nullptr) {
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    const DWORD waitRes = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD exitCode = 1;
    if (waitRes == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (outExitCode) *outExitCode = exitCode;
    return (waitRes == WAIT_OBJECT_0 && exitCode == 0);
}

std::wstring XmlEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

std::wstring GetCurrentUserSidString() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) return L"";
    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &needed);
    std::wstring sidStr;
    if (needed > 0) {
        std::vector<BYTE> buf(needed);
        if (GetTokenInformation(hToken, TokenUser, buf.data(), needed, &needed)) {
            auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
            LPWSTR rawSid = nullptr;
            if (ConvertSidToStringSidW(tu->User.Sid, &rawSid) && rawSid) {
                sidStr = rawSid;
                LocalFree(rawSid);
            }
        }
    }
    CloseHandle(hToken);
    return sidStr;
}

bool RegisterScheduledServiceTask(const std::wstring& exePath, const std::wstring& workDir) {
    wchar_t tempDir[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempDir) == 0) return false;
    const std::wstring xmlPath = std::wstring(tempDir) + L"ModernStartServiceTask.xml";
    const std::wstring userSid = GetCurrentUserSidString();
    const std::wstring userIdXml = userSid.empty()
                                       ? L""
                                       : (L"      <UserId>" + XmlEscape(userSid) + L"</UserId>\r\n");

    const std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo>\r\n"
        L"    <Description>ModernStart automatic prioritized background service</Description>\r\n"
        L"  </RegistrationInfo>\r\n"
        L"  <Triggers>\r\n"
        L"    <LogonTrigger>\r\n"
        L"      <Enabled>true</Enabled>\r\n" +
        userIdXml +
        L"    </LogonTrigger>\r\n"
        L"  </Triggers>\r\n"
        L"  <Principals>\r\n"
        L"    <Principal id=\"Author\">\r\n" +
        userIdXml +
        L"      <LogonType>InteractiveToken</LogonType>\r\n"
        L"      <RunLevel>LeastPrivilege</RunLevel>\r\n"
        L"    </Principal>\r\n"
        L"  </Principals>\r\n"
        L"  <Settings>\r\n"
        L"    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\r\n"
        L"    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\r\n"
        L"    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\r\n"
        L"    <AllowHardTerminate>true</AllowHardTerminate>\r\n"
        L"    <StartWhenAvailable>true</StartWhenAvailable>\r\n"
        L"    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>\r\n"
        L"    <AllowStartOnDemand>true</AllowStartOnDemand>\r\n"
        L"    <Enabled>true</Enabled>\r\n"
        L"    <Hidden>true</Hidden>\r\n"
        L"    <RunOnlyIfIdle>false</RunOnlyIfIdle>\r\n"
        L"    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\r\n"
        L"    <Priority>4</Priority>\r\n"
        L"    <RestartOnFailure>\r\n"
        L"      <Interval>PT1M</Interval>\r\n"
        L"      <Count>999</Count>\r\n"
        L"    </RestartOnFailure>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\">\r\n"
        L"    <Exec>\r\n"
        L"      <Command>" + XmlEscape(exePath) + L"</Command>\r\n"
        L"      <Arguments>--service</Arguments>\r\n"
        L"      <WorkingDirectory>" + XmlEscape(workDir) + L"</WorkingDirectory>\r\n"
        L"    </Exec>\r\n"
        L"  </Actions>\r\n"
        L"</Task>\r\n";

    HANDLE hFile = CreateFileW(xmlPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    const WORD bom = 0xFEFF;
    DWORD written = 0;
    WriteFile(hFile, &bom, sizeof(bom), &written, nullptr);
    WriteFile(hFile, xml.data(), static_cast<DWORD>(xml.size() * sizeof(wchar_t)), &written, nullptr);
    CloseHandle(hFile);

    const std::wstring cmd =
        L"schtasks.exe /Create /TN \"" + std::wstring(kServiceTaskName) + L"\" /XML \"" + xmlPath + L"\" /F";
    const bool ok = RunHiddenProcessWait(cmd, 10000);
    DeleteFileW(xmlPath.c_str());
    return ok;
}

void WriteRegString(HKEY hKey, const wchar_t* name, const std::wstring& val) {
    RegSetValueExW(hKey, name, 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(val.c_str()),
                   static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
}

struct ServiceLoopState {
    std::wstring dllPath;
    UINT msgTaskbarCreated = 0;
    DWORD lastExplorerPid = 0;
    std::deque<ULONGLONG> recentInjectTicks;
    ULONGLONG pausedUntilTick = 0;
    HANDLE stopEvent = nullptr;
};

void EnsureShellInjectedForService(ServiceLoopState& st, bool isExplorerRestart) {
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) return;

    // Wait until Shell_TrayWnd actually exists and is visible before injecting (critical at Windows logon)
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray || !IsWindowVisible(tray)) return;

    const DWORD curPid = FindExplorerPid();
    if (curPid == 0) return;

    const bool pidChanged = (st.lastExplorerPid != 0 && curPid != st.lastExplorerPid);
    st.lastExplorerPid = curPid;

    if (ServiceManager::IsShellActive()) {
        st.recentInjectTicks.clear();
        st.pausedUntilTick = 0;
        return;
    }

    if (pidChanged || isExplorerRestart) {
        for (int i = 0; i < 20; ++i) {
            if (st.stopEvent && WaitForSingleObject(st.stopEvent, 0) == WAIT_OBJECT_0) return;
            HWND t = FindWindowW(L"Shell_TrayWnd", nullptr);
            if (t != nullptr && IsWindowVisible(t)) break;
            Sleep(150);
        }
        Sleep(500);
    }

    if (ServiceManager::IsShellActive()) {
        st.recentInjectTicks.clear();
        st.pausedUntilTick = 0;
        return;
    }

    // Protect against rapid crash-loops with a 15-second cooldown instead of permanently pausing the watchdog.
    const ULONGLONG now = GetTickCount64();
    if (st.pausedUntilTick != 0 && now < st.pausedUntilTick) {
        return;
    }
    st.pausedUntilTick = 0;

    while (!st.recentInjectTicks.empty() && (now - st.recentInjectTicks.front()) > 30000ULL) {
        st.recentInjectTicks.pop_front();
    }
    if (st.recentInjectTicks.size() >= 4) {
        st.pausedUntilTick = now + 15000ULL;
        st.recentInjectTicks.clear();
        return;
    }

    // Clear stale CrashGuardPending on clean boot / Explorer restart so ModernStart attaches automatically.
    CrashGuardState::MarkInitStable();

    if (FileExists(st.dllPath)) {
        st.recentInjectTicks.push_back(now);
        ServiceManager::InjectShellDll(st.dllPath);
    }
}

LRESULT CALLBACK ServiceHiddenWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<ServiceLoopState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (st && st->msgTaskbarCreated != 0 && msg == st->msgTaskbarCreated) {
        st->pausedUntilTick = 0;
        st->recentInjectTicks.clear();
        EnsureShellInjectedForService(*st, true);
        return 0;
    }
    if (st && msg == WM_TIMER && wParam == 1) {
        EnsureShellInjectedForService(*st, false);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

std::wstring ServiceManager::GetExePath() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return buf;
}

std::wstring ServiceManager::GetExeDir() {
    const std::wstring path = GetExePath();
    const size_t slash = path.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? path.substr(0, slash) : L".";
}

std::wstring ServiceManager::GetInstallDir() {
    PWSTR localAppData = nullptr;
    std::wstring result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        result = std::wstring(localAppData) + L"\\Programs\\ModernStart";
        CoTaskMemFree(localAppData);
    }
    return result;
}

bool ServiceManager::IsShellActive() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kRunningMutexName);
    if (h) {
        CloseHandle(h);
        return true;
    }
    return false;
}

bool ServiceManager::IsServiceRunning() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kServiceMutexName);
    if (h) {
        CloseHandle(h);
        return true;
    }
    return false;
}

bool ServiceManager::IsInstalled() {
    const std::wstring dir = GetInstallDir();
    if (dir.empty()) return false;
    return FileExists(dir + L"\\" + kModernStartExeName) && FileExists(dir + L"\\" + kDllName);
}

bool ServiceManager::IsServiceTaskInstalled() {
    const std::wstring cmd = L"schtasks.exe /Query /TN \"" + std::wstring(kServiceTaskName) + L"\"";
    return RunHiddenProcessWait(cmd, 5000);
}

bool ServiceManager::ReadDiagSnapshot(TaskbarDiagSnapshot& outDiag) {
    HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, kDiagMappingName);
    if (!hMap) return false;
    bool ok = false;
    if (const auto* diag = static_cast<const TaskbarDiagSnapshot*>(
            MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(TaskbarDiagSnapshot)))) {
        outDiag = *diag;
        UnmapViewOfFile(diag);
        ok = true;
    }
    CloseHandle(hMap);
    return ok;
}

bool ServiceManager::InjectShellDll(const std::wstring& dllPath) {
    if (IsShellActive()) return true;
    if (!FileExists(dllPath)) return false;

    const DWORD pid = FindExplorerPid();
    if (pid == 0) return false;

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
            PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, pid);
    if (!hProc) return false;

    const size_t bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        CloseHandle(hProc);
        return false;
    }

    if (!WriteProcessMemory(hProc, remoteBuf, dllPath.c_str(), bytes, nullptr)) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return false;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pLoadLibraryW = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "LoadLibraryW"));

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, pLoadLibraryW, remoteBuf, 0, nullptr);
    if (!hThread) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return false;
    }

    const DWORD waitRes = WaitForSingleObject(hThread, 8000);
    CloseHandle(hThread);

    if (waitRes == WAIT_OBJECT_0) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    }
    CloseHandle(hProc);

    for (int i = 0; i < 40; ++i) {
        if (IsShellActive()) return true;
        Sleep(50);
    }
    return IsShellActive();
}

bool ServiceManager::UnloadShellDll() {
    const DWORD pid = FindExplorerPid();

    // Also unload any legacy NewStartMenuShell.dll if still resident in explorer.exe
    if (HANDLE hLegacyEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kLegacyUnloadEventName)) {
        SetEvent(hLegacyEvt);
        CloseHandle(hLegacyEvt);
        for (int m = 0; m < 40; ++m) {
            if (!IsDllLoadedInPid(pid, L"NewStartMenuShell.dll")) break;
            Sleep(50);
        }
    }

    if (!IsShellActive()) return true;

    HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, kUnloadEventName);
    if (!hEvent) return false;
    SetEvent(hEvent);
    CloseHandle(hEvent);

    for (int i = 0; i < 60; ++i) {
        if (!IsShellActive()) {
            for (int m = 0; m < 40; ++m) {
                if (!IsDllLoadedInPid(pid, kDllName)) break;
                Sleep(50);
            }
            return true;
        }
        Sleep(50);
    }
    return false;
}

bool ServiceManager::ReloadShellDll() {
    UnloadShellDll();
    Sleep(150);

    std::wstring dir = GetExeDir();
    std::wstring dllPath = dir + L"\\" + kDllName;
    if (!FileExists(dllPath)) {
        dir = GetInstallDir();
        dllPath = dir + L"\\" + kDllName;
    }
    const std::wstring stagedPath = dir + L"\\ModernStartShell.new.dll";
    if (FileExists(stagedPath)) {
        MoveFileExW(stagedPath.c_str(), dllPath.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    CrashGuardState::MarkInitStable();
    return InjectShellDll(dllPath);
}

void ServiceManager::SignalLiveConfigReload(bool applyOsSettings) {
    const wchar_t* evtName = applyOsSettings ? kReloadOsSettingsEventName : kReloadConfigEventName;
    if (HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, evtName)) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
    }
}

bool ServiceManager::StopBackgroundService() {
    if (!IsServiceRunning()) return true;
    if (HANDLE hStop = OpenEventW(EVENT_MODIFY_STATE, FALSE, kServiceStopEventName)) {
        SetEvent(hStop);
        CloseHandle(hStop);
    }
    for (int i = 0; i < 40; ++i) {
        if (!IsServiceRunning()) return true;
        Sleep(50);
    }
    return !IsServiceRunning();
}

bool ServiceManager::StartBackgroundService(const std::wstring& exePath) {
    if (IsServiceRunning()) return true;

    // Prefer launching via Task Scheduler so the service runs detached in the user's interactive session.
    if (exePath.empty() || IsServiceTaskInstalled()) {
        const std::wstring runCmd = L"schtasks.exe /Run /TN \"" + std::wstring(kServiceTaskName) + L"\"";
        if (RunHiddenProcessWait(runCmd, 5000)) {
            for (int i = 0; i < 30; ++i) {
                if (IsServiceRunning()) return true;
                Sleep(50);
            }
        }
    }

    std::wstring target = exePath;
    if (target.empty()) {
        const std::wstring installed = GetInstallDir() + L"\\" + kModernStartExeName;
        target = FileExists(installed) ? installed : GetExePath();
    }
    if (!FileExists(target)) return false;

    const std::wstring cmdLine = L"\"" + target + L"\" --service";
    std::vector<wchar_t> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                        ABOVE_NORMAL_PRIORITY_CLASS | DETACHED_PROCESS,
                        nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    for (int i = 0; i < 30; ++i) {
        if (IsServiceRunning()) return true;
        Sleep(50);
    }
    return IsServiceRunning();
}

bool ServiceManager::InstallApp(std::wstring* outStatus) {
    const std::wstring installDir = GetInstallDir();
    if (installDir.empty()) {
        if (outStatus) *outStatus = L"Could not resolve LocalAppData path.";
        return false;
    }

    StopBackgroundService();
    UnloadShellDll();
    Sleep(150);

    SHCreateDirectoryExW(nullptr, installDir.c_str(), nullptr);

    const std::wstring srcDir = GetExeDir();
    const bool sameDir = (_wcsicmp(srcDir.c_str(), installDir.c_str()) == 0);

    const wchar_t* files[] = {
        kModernStartExeName,
        kDllName,
        kTapDllName,
        kDwmDllName,
        kLoaderExeName,
    };

    // Clean up legacy NewStartMenu* binaries if upgrading in place
    const wchar_t* legacyFiles[] = {
        L"NewStartMenuShell.dll",
        L"NewStartMenuTap.dll",
        L"NewStartMenuLoader.exe",
    };
    for (const wchar_t* legacyName : legacyFiles) {
        DeleteFileW((installDir + L"\\" + legacyName).c_str());
    }

    if (!sameDir) {
        for (const wchar_t* name : files) {
            const std::wstring src = srcDir + L"\\" + name;
            const std::wstring dst = installDir + L"\\" + name;
            if (FileExists(src)) {
                if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
                    // Retry once after brief settle if file handle was closing
                    Sleep(150);
                    CopyFileW(src.c_str(), dst.c_str(), FALSE);
                }
            }
        }
    }

    const std::wstring installedExe = installDir + L"\\" + kModernStartExeName;
    if (!FileExists(installedExe)) {
        if (outStatus) *outStatus = L"Failed to copy ModernStart.exe to install folder.";
        return false;
    }

    // 1. Start Menu shortcut
    const std::wstring lnkPath = GetStartMenuShortcutPath();
    if (!lnkPath.empty()) {
        CreateShortcut(lnkPath, installedExe, installDir);
    }

    // 2. Add/Remove Programs (Settings -> Installed Apps)
    const std::wstring uninstallerExe = installDir + L"\\Uninstall.exe";
    const std::wstring uninstallCmd = FileExists(uninstallerExe)
                                          ? (L"\"" + uninstallerExe + L"\" --uninstall")
                                          : (L"\"" + installedExe + L"\" --uninstall");
    HKEY hUninst = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kUninstallSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hUninst, nullptr) == ERROR_SUCCESS) {
        WriteRegString(hUninst, L"DisplayName", L"ModernStart");
        WriteRegString(hUninst, L"Publisher", L"ModernStart");
        WriteRegString(hUninst, L"DisplayVersion", kVersionWstr);
        WriteRegString(hUninst, L"InstallLocation", installDir);
        WriteRegString(hUninst, L"DisplayIcon", installedExe);
        WriteRegString(hUninst, L"UninstallString", uninstallCmd);
        DWORD estSizeKb = 3200;
        RegSetValueExW(hUninst, L"EstimatedSize", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&estSizeKb), sizeof(estSizeKb));
        DWORD noModify = 1;
        RegSetValueExW(hUninst, L"NoModify", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&noModify), sizeof(noModify));
        RegSetValueExW(hUninst, L"NoRepair", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&noModify), sizeof(noModify));
        RegCloseKey(hUninst);
    }

    // 2b. App Paths registration (enables Win+R -> "modernstart")
    HKEY hAppPath = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\ModernStart.exe",
                        0, nullptr, 0, KEY_WRITE, nullptr, &hAppPath, nullptr) == ERROR_SUCCESS) {
        WriteRegString(hAppPath, nullptr, installedExe);
        WriteRegString(hAppPath, L"Path", installDir);
        RegCloseKey(hAppPath);
    }

    // 3. Prioritized automatic logon service (Scheduled Task Priority 4 + RestartOnFailure)
    const bool taskOk = RegisterScheduledServiceTask(installedExe, installDir);

    // 4. HKCU Run fallback (and clean up legacy NewStartMenu Run value)
    HKEY hRun = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kAutorunSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hRun, nullptr) == ERROR_SUCCESS) {
        RegDeleteValueW(hRun, kLegacyAutorunValueName);
        WriteRegString(hRun, kAutorunValueName, L"\"" + installedExe + L"\" --service");
        RegCloseKey(hRun);
    }

    CrashGuardState::MarkInitStable();

    // 5. Launch the installed background service immediately
    const bool svcStarted = StartBackgroundService(installedExe);

    if (outStatus) {
        *outStatus = taskOk
                         ? (svcStarted ? L"Installed ModernStart & started prioritized service."
                                       : L"Installed ModernStart (service registered).")
                         : L"Installed ModernStart (startup Run key enabled).";
    }
    return true;
}

bool ServiceManager::UninstallApp(std::wstring* outStatus) {
    StopBackgroundService();
    UnloadShellDll();
    Sleep(150);

    // Remove scheduled tasks
    const std::wstring delCmd = L"schtasks.exe /Delete /TN \"" + std::wstring(kServiceTaskName) + L"\" /F";
    RunHiddenProcessWait(delCmd, 5000);
    RunHiddenProcessWait(L"schtasks.exe /Delete /TN \"ModernStartDwmAutoAttach\" /F", 5000);

    // Remove Run values
    HKEY hRun = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutorunSubkey, 0, KEY_WRITE, &hRun) == ERROR_SUCCESS) {
        RegDeleteValueW(hRun, kAutorunValueName);
        RegDeleteValueW(hRun, kLegacyAutorunValueName);
        RegCloseKey(hRun);
    }

    // Remove Uninstall entry & App Paths
    RegDeleteTreeW(HKEY_CURRENT_USER, kUninstallSubkey);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\ModernStart.exe");

    // Remove Start Menu shortcut
    const std::wstring lnkPath = GetStartMenuShortcutPath();
    if (!lnkPath.empty()) {
        DeleteFileW(lnkPath.c_str());
    }

    // Remove installed files
    const std::wstring installDir = GetInstallDir();
    if (!installDir.empty()) {
        const std::wstring curDir = GetExeDir();
        if (_wcsicmp(curDir.c_str(), installDir.c_str()) == 0) {
            // Running from inside installDir: schedule cleanup right after process exits
            const std::wstring cleanup =
                L"cmd.exe /c ping -n 2 127.0.0.1 >nul & rmdir /s /q \"" + installDir + L"\"";
            std::vector<wchar_t> buf(cleanup.begin(), cleanup.end());
            buf.push_back(L'\0');
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        } else {
            const wchar_t* files[] = {
                kModernStartExeName, kDllName, kTapDllName, kDwmDllName, kLoaderExeName, L"Uninstall.exe",
                L"ModernStart.exe.old", L"ModernStartShell.dll.old", L"ModernStartTap.dll.old", L"ModernStartDwm.dll.old", L"ModernStartLoader.exe.old"
            };
            for (const wchar_t* f : files) {
                DeleteFileW((installDir + L"\\" + f).c_str());
            }
            RemoveDirectoryW(installDir.c_str());
        }
    }

    if (outStatus) *outStatus = L"Uninstalled ModernStart and stopped background service.";
    return true;
}

bool ServiceManager::RestartExplorer(std::wstring* outStatus) {
    // Gracefully unhook and unload ModernStartShell.dll before restarting explorer.exe
    UnloadShellDll();
    Sleep(150);

    RunHiddenProcessWait(L"taskkill.exe /F /IM explorer.exe", 5000);
    Sleep(350);

    // Ensure explorer.exe is running (Windows normally auto-restarts it, but launch explicitly if not)
    if (FindExplorerPid() == 0) {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::wstring cmd = L"explorer.exe";
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(L'\0');
        if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                           DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }

    // Wait briefly for Explorer + automatic service re-injection
    for (int i = 0; i < 25; ++i) {
        if (FindExplorerPid() != 0 && IsShellActive()) break;
        Sleep(150);
    }

    if (outStatus) {
        *outStatus = IsShellActive()
                         ? L"Explorer restarted and ModernStart reattached cleanly."
                         : L"Explorer restarted (service will reattach automatically).";
    }
    return true;
}

bool ServiceManager::RestartWholeApp(int reopenTab) {
    StopBackgroundService();
    UnloadShellDll();
    Sleep(150);
    StartBackgroundService();

    const std::wstring installedExe = GetInstallDir() + L"\\" + kModernStartExeName;
    const std::wstring targetExe = FileExists(installedExe) ? installedExe : GetExePath();
    if (!FileExists(targetExe)) return false;

    const wchar_t* tabArg = L"welcome";
    if (reopenTab == 1) tabArg = L"startmenu";
    else if (reopenTab == 2) tabArg = L"taskbar";
    else if (reopenTab == 3) tabArg = L"context";
    else if (reopenTab == 4) tabArg = L"advanced";

    // Spawn a tiny delayed relaunch so the current ModernStart window closes before the new instance checks single-instance
    const std::wstring relaunch =
        L"cmd.exe /c ping -n 2 127.0.0.1 >nul & start \"\" \"" + targetExe + L"\" --tab " + tabArg;
    std::vector<wchar_t> buf(relaunch.begin(), relaunch.end());
    buf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int ServiceManager::RunServiceLoop() {
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kServiceMutexName);
    if (!hMutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    HANDLE hStopEvent = CreateEventW(nullptr, TRUE, FALSE, kServiceStopEventName);
    if (hStopEvent) {
        ResetEvent(hStopEvent);
    }

    ServiceLoopState state;
    state.dllPath = GetExeDir() + L"\\" + kDllName;
    if (!FileExists(state.dllPath)) {
        state.dllPath = GetInstallDir() + L"\\" + kDllName;
    }
    state.msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    state.stopEvent = hStopEvent;

    // Wait up to 45s at Windows logon for Shell_TrayWnd to be created and visible before first inject.
    bool trayReady = false;
    for (int i = 0; i < 225; ++i) {
        if (hStopEvent && WaitForSingleObject(hStopEvent, 0) == WAIT_OBJECT_0) break;
        HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
        if (tray != nullptr && IsWindowVisible(tray)) {
            trayReady = true;
            break;
        }
        Sleep(200);
    }
    if (trayReady && (!hStopEvent || WaitForSingleObject(hStopEvent, 0) != WAIT_OBJECT_0)) {
        // Give Windows 11 XAML taskbar a brief settle window after first paint at logon.
        Sleep(1200);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ServiceHiddenWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ModernStart_ServiceWatchdogWnd";
    RegisterClassExW(&wc);

    // Top-level hidden window (NOT HWND_MESSAGE) so it receives broadcast TaskbarCreated!
    HWND watchHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        wc.lpszClassName, L"ModernStartService",
        WS_POPUP, 0, 0, 0, 0,
        nullptr, nullptr, wc.hInstance, &state);

    EnsureShellInjectedForService(state, false);

    if (watchHwnd) {
        SetTimer(watchHwnd, 1, 1500, nullptr);
    }

    bool running = true;
    while (running) {
        const DWORD waitRes = hStopEvent
                                  ? MsgWaitForMultipleObjects(1, &hStopEvent, FALSE, 2000, QS_ALLINPUT)
                                  : MsgWaitForMultipleObjects(0, nullptr, FALSE, 2000, QS_ALLINPUT);
        if (hStopEvent && waitRes == WAIT_OBJECT_0) {
            running = false;
            break;
        }
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (watchHwnd) {
        KillTimer(watchHwnd, 1);
        DestroyWindow(watchHwnd);
    }
    if (hStopEvent) {
        CloseHandle(hStopEvent);
    }
    ReleaseMutex(hMutex);
    CloseHandle(hMutex);
    return 0;
}

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string ExtractJsonStringField(const std::string& json, size_t startPos, const char* key) {
    const std::string pat = std::string("\"") + key + "\"";
    size_t pos = json.find(pat, startPos);
    if (pos == std::string::npos) return {};
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return {};
    pos = json.find('"', pos + 1);
    if (pos == std::string::npos) return {};
    ++pos;
    std::string out;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\\' && pos < json.size()) {
            char esc = json[pos++];
            if (esc == '"' || esc == '\\' || esc == '/') out.push_back(esc);
            else out.push_back(esc);
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool ParseSemVer(const std::string& tag, int& outMaj, int& outMin, int& outPatch) {
    size_t i = 0;
    if (i < tag.size() && (tag[i] == 'v' || tag[i] == 'V')) ++i;
    if (i >= tag.size() || tag[i] < '0' || tag[i] > '9') return false;
    char* end1 = nullptr;
    long maj = std::strtol(tag.c_str() + i, &end1, 10);
    if (!end1 || *end1 != '.') return false;
    char* end2 = nullptr;
    long min = std::strtol(end1 + 1, &end2, 10);
    if (!end2) return false;
    long pat = 0;
    if (*end2 == '.') {
        pat = std::strtol(end2 + 1, nullptr, 10);
    }
    outMaj = static_cast<int>(maj);
    outMin = static_cast<int>(min);
    outPatch = static_cast<int>(pat);
    return true;
}

bool IsNewerVersion(int maj, int min, int pat) {
    if (maj != NSM_VERSION_MAJOR) return maj > NSM_VERSION_MAJOR;
    if (min != NSM_VERSION_MINOR) return min > NSM_VERSION_MINOR;
    return pat > NSM_VERSION_PATCH;
}

} // namespace

ServiceManager::UpdateCheckResult ServiceManager::CheckForGitHubUpdate() {
    UpdateCheckResult res;
    HINTERNET hSession = WinHttpOpen(
        L"ModernStart-Updater/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        res.errorMessage = L"Unable to initialize WinHTTP.";
        return res;
    }

    WinHttpSetTimeouts(hSession, 5000, 8000, 8000, 10000);
    HINTERNET hConnect = WinHttpConnect(hSession, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        res.errorMessage = L"Unable to connect to GitHub.";
        return res;
    }

    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, L"GET", L"/repos/fafaidot/ModernStart/releases/latest",
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = L"Failed to create update request.";
        return res;
    }

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    BOOL sent = WinHttpSendRequest(hRequest, headers, static_cast<DWORD>(-1), WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!sent || !WinHttpReceiveResponse(hRequest, nullptr)) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = L"Could not reach GitHub releases.";
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 200) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        res.errorMessage = L"No published release found (HTTP " + std::to_wstring(statusCode) + L").";
        return res;
    }

    std::string body;
    DWORD avail = 0;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        std::string chunk(avail, '\0');
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &readBytes) || readBytes == 0) break;
        chunk.resize(readBytes);
        body += chunk;
        if (body.size() > 512 * 1024) break;
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    const std::string tag = ExtractJsonStringField(body, 0, "tag_name");
    int maj = 0, min = 0, pat = 0;
    if (tag.empty() || !ParseSemVer(tag, maj, min, pat)) {
        res.errorMessage = L"Invalid release version metadata.";
        return res;
    }

    res.success = true;
    res.latestVersion = (tag[0] == 'v' || tag[0] == 'V') ? Utf8ToWide(tag) : (L"v" + Utf8ToWide(tag));
    res.updateAvailable = IsNewerVersion(maj, min, pat);

    size_t searchPos = 0;
    while (true) {
        const size_t namePos = body.find("\"ModernStartSetup.exe\"", searchPos);
        if (namePos == std::string::npos) break;
        const std::string url = ExtractJsonStringField(body, namePos, "browser_download_url");
        if (!url.empty()) {
            res.downloadUrl = Utf8ToWide(url);
            break;
        }
        searchPos = namePos + 22;
    }

    if (res.updateAvailable && res.downloadUrl.empty()) {
        res.downloadUrl = L"https://github.com/fafaidot/ModernStart/releases/latest/download/ModernStartSetup.exe";
    }
    return res;
}

bool ServiceManager::DownloadAndLaunchUpdate(const std::wstring& downloadUrl, std::wstring* outError) {
    if (downloadUrl.empty()) {
        if (outError) *outError = L"Missing download URL.";
        return false;
    }

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[2048]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = ARRAYSIZE(path);
    if (!WinHttpCrackUrl(downloadUrl.c_str(), 0, 0, &uc)) {
        if (outError) *outError = L"Invalid download URL.";
        return false;
    }

    HINTERNET hSession = WinHttpOpen(
        L"ModernStart-Updater/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        if (outError) *outError = L"Unable to initialize WinHTTP.";
        return false;
    }

    DWORD redirPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));
    WinHttpSetTimeouts(hSession, 5000, 10000, 15000, 30000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"Unable to connect to download host.";
        return false;
    }

    const DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest || !WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(hRequest, nullptr)) {
        if (hRequest) WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"Failed to download installer.";
        return false;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (statusCode != 200) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"Download failed (HTTP " + std::to_wstring(statusCode) + L").";
        return false;
    }

    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempDir);
    const std::wstring setupPath = std::wstring(tempDir) + L"ModernStartSetup.exe";

    HANDLE hFile = CreateFileW(setupPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"Could not write installer to Temp folder.";
        return false;
    }

    DWORD totalWritten = 0;
    DWORD avail = 0;
    std::vector<char> buf;
    while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
        buf.resize(avail);
        DWORD readBytes = 0;
        if (!WinHttpReadData(hRequest, buf.data(), avail, &readBytes) || readBytes == 0) break;
        DWORD written = 0;
        if (!WriteFile(hFile, buf.data(), readBytes, &written, nullptr) || written != readBytes) {
            CloseHandle(hFile);
            DeleteFileW(setupPath.c_str());
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            if (outError) *outError = L"Disk write error while saving installer.";
            return false;
        }
        totalWritten += written;
    }

    CloseHandle(hFile);
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);

    if (totalWritten < 65536) {
        DeleteFileW(setupPath.c_str());
        if (outError) *outError = L"Downloaded installer was incomplete.";
        return false;
    }

    const HINSTANCE launched = ShellExecuteW(nullptr, L"open", setupPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(launched) <= 32) {
        if (outError) *outError = L"Failed to launch ModernStartSetup.exe.";
        return false;
    }
    return true;
}

} // namespace nsm
