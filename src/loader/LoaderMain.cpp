#include "common/Protocol.h"
#include "common/Version.h"

#include <shellapi.h>
#include <tlhelp32.h>
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

bool g_hasConsole = false;

void InitConsoleIfAttached() {
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    const DWORD fileType = (hOut && hOut != INVALID_HANDLE_VALUE) ? GetFileType(hOut) : FILE_TYPE_UNKNOWN;
    if (fileType == FILE_TYPE_DISK || fileType == FILE_TYPE_PIPE) {
        g_hasConsole = true;
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
        g_hasConsole = true;
    }
}

void PrintLine(const wchar_t* msg) {
    if (g_hasConsole) {
        wprintf(L"%s\n", msg);
    }
}

std::wstring GetExeDir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s(path);
    const size_t slash = s.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? s.substr(0, slash) : L".";
}

std::wstring GetExePath() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return path;
}

bool IsActiveInExplorer() {
    HANDLE hMutex = OpenMutexW(SYNCHRONIZE, FALSE, nsm::kRunningMutexName);
    if (hMutex) {
        CloseHandle(hMutex);
        return true;
    }
    return false;
}

DWORD FindShellExplorerPid() {
    if (HWND hTray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hTray, &pid);
        if (pid != 0) {
            return pid;
        }
    }

    DWORD mySession = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mySession);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD foundPid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"explorer.exe") == 0) {
                DWORD procSession = 0;
                if (ProcessIdToSessionId(pe.th32ProcessID, &procSession) && procSession == mySession) {
                    foundPid = pe.th32ProcessID;
                    break;
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return foundPid;
}

bool InjectIntoExplorer(const std::wstring& dllPath) {
    if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
        PrintLine(L"[ModernStart] Escape key held; aborting injection (safety bypass).");
        return false;
    }

    const DWORD pid = FindShellExplorerPid();
    if (pid == 0) {
        PrintLine(L"[ModernStart] Could not find shell explorer.exe process.");
        return false;
    }

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
        PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, pid);
    if (!hProc) {
        if (g_hasConsole) {
            wprintf(L"[ModernStart] OpenProcess(explorer.exe pid=%lu) failed (err=%lu).\n", pid, GetLastError());
        }
        return false;
    }

    const size_t bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        CloseHandle(hProc);
        PrintLine(L"[ModernStart] VirtualAllocEx failed.");
        return false;
    }

    if (!WriteProcessMemory(hProc, remoteBuf, dllPath.c_str(), bytes, nullptr)) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        PrintLine(L"[ModernStart] WriteProcessMemory failed.");
        return false;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pLoadLibraryW = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "LoadLibraryW"));

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, pLoadLibraryW, remoteBuf, 0, nullptr);
    if (!hThread) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        if (g_hasConsole) {
            wprintf(L"[ModernStart] CreateRemoteThread failed (err=%lu).\n", GetLastError());
        }
        return false;
    }

    WaitForSingleObject(hThread, 5000);
    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    CloseHandle(hThread);

    VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    CloseHandle(hProc);

    if (exitCode == 0) {
        PrintLine(L"[ModernStart] LoadLibraryW returned NULL inside explorer.exe.");
        return false;
    }

    // Wait briefly for the DLL host thread to register its active mutex
    for (int i = 0; i < 20; ++i) {
        if (IsActiveInExplorer()) {
            return true;
        }
        Sleep(50);
    }

    PrintLine(L"[ModernStart] DLL loaded into explorer.exe (check Esc bypass or CrashGuard if inactive).");
    return true;
}

bool IsDllLoadedInExplorer(const wchar_t* dllName) {
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(tray, &pid);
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

bool UnloadFromExplorer() {
    if (!IsActiveInExplorer()) {
        PrintLine(L"[ModernStart] Not currently loaded in explorer.exe.");
        return true;
    }

    HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kUnloadEventName);
    if (!hEvent) {
        PrintLine(L"[ModernStart] Could not open unload event.");
        return false;
    }
    SetEvent(hEvent);
    CloseHandle(hEvent);

    for (int i = 0; i < 60; ++i) {
        if (!IsActiveInExplorer()) {
            // Wait for FreeLibraryAndExitThread to fully unmap ModernStartShell.dll.
            for (int m = 0; m < 40; ++m) {
                if (!IsDllLoadedInExplorer(nsm::kDllName)) {
                    break;
                }
                Sleep(50);
            }
            PrintLine(L"[ModernStart] Cleanly unloaded from explorer.exe.");
            return true;
        }
        Sleep(50);
    }

    PrintLine(L"[ModernStart] Timed out waiting for unload.");
    return false;
}

bool InstallAutorun() {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, nsm::kAutorunSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring cmd = L"\"" + GetExePath() + L"\" --startup";
    const LONG res = RegSetValueExW(
        hKey, nsm::kAutorunValueName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(cmd.c_str()),
        static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hKey);
    nsm::CrashGuardState::MarkInitStable();
    return res == ERROR_SUCCESS;
}

bool UninstallAutorun() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, nsm::kAutorunSubkey, 0, KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        return true;
    }
    const LONG res = RegDeleteValueW(hKey, nsm::kAutorunValueName);
    RegCloseKey(hKey);
    return res == ERROR_SUCCESS || res == ERROR_FILE_NOT_FOUND;
}

void PrintUsage() {
    PrintLine(L"ModernStartLoader - StartAllBack-style minimal frosted Start Menu");
    PrintLine(L"Usage:");
    PrintLine(L"  ModernStartLoader.exe             Inject into explorer.exe (or toggle if active)");
    PrintLine(L"  ModernStartLoader.exe --inject    Inject into explorer.exe");
    PrintLine(L"  ModernStartLoader.exe --unload    Cleanly unhook and unload DLL from explorer.exe");
    PrintLine(L"  ModernStartLoader.exe --reload    Unload and re-inject into explorer.exe");
    PrintLine(L"  ModernStartLoader.exe --standalone Run standalone without injecting into explorer.exe");
    PrintLine(L"  ModernStartLoader.exe --properties Open the Properties customization window");
    PrintLine(L"  ModernStartLoader.exe --taskbar    Open the Taskbar Editor tab in Properties");
    PrintLine(L"  ModernStartLoader.exe --install   Enable auto-start at Windows logon (HKCU Run)");
    PrintLine(L"  ModernStartLoader.exe --uninstall Remove auto-start from Windows logon");
    PrintLine(L"  ModernStartLoader.exe --clear-guard Reset CrashGuard / Disabled flags");
    PrintLine(L"  ModernStartLoader.exe --status    Show whether DLL is active in explorer.exe");
    PrintLine(L"  ModernStartLoader.exe --version   Show ModernStart version");
    PrintLine(L"Safety: Hold ESC while explorer/loader starts to bypass loading.");
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    InitConsoleIfAttached();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::wstring cmd = (argc >= 2) ? argv[1] : L"";
    const std::wstring dllPath = GetExeDir() + L"\\" + nsm::kDllName;

    int exitCode = 0;

    if (cmd == L"--help" || cmd == L"-h" || cmd == L"/?") {
        PrintUsage();
    } else if (cmd == L"--version" || cmd == L"-v") {
        if (g_hasConsole) {
            wprintf(L"ModernStart %s\n", nsm::kVersionLabelWstr);
        }
    } else if (cmd == L"--status") {
        const bool active = IsActiveInExplorer();
        if (g_hasConsole) {
            wprintf(L"[ModernStart %s] Status: %s\n",
                    nsm::kVersionLabelWstr,
                    active ? L"ACTIVE inside explorer.exe" : L"INACTIVE");
        }
        if (active) {
            if (HANDLE hMap = OpenFileMappingW(FILE_MAP_READ, FALSE, nsm::kDiagMappingName)) {
                if (const auto* diag = static_cast<const nsm::TaskbarDiagSnapshot*>(
                        MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, sizeof(nsm::TaskbarDiagSnapshot)))) {
                    if (g_hasConsole) {
                        wprintf(
                            L"[ModernStart] Diag: cfgH=%.0fdip dpi=%d tray=%dx%d(%d..%d) backdrop=%dx%d bridge=%dx%d xamlFrameH=%.1f actual=%.1f tap=%d nodes=%d fw=%d sysTray=%d(w=%.1f visX=%.1f dx=%.1f xfMode=%d clip=%d(d=%d w=%.1f) origXf=%d inRep=%d) wid=%d rep=%d ind=%d\n",
                            diag->configHeightDip, diag->dpi,
                            diag->trayW, diag->trayH, diag->trayTop, diag->trayBottom,
                            diag->backdropW, diag->backdropH,
                            diag->bridgeW, diag->bridgeH,
                            diag->xamlFrameH, diag->xamlFrameActualH,
                            diag->tapAttached, diag->xamlNodeCount,
                            diag->fullWidthMode, diag->sysTrayCount,
                            diag->sysTrayActualW, diag->sysTrayVisX, diag->sysTrayOffsetX,
                            diag->sysTrayXfMode, diag->sysTrayHasClip,
                            diag->sysTrayClipDepth, diag->sysTrayClipW,
                            diag->sysTrayHasOrigXf,
                            diag->sysTrayInsideRepeater,
                            diag->widgetsCount, diag->repeaterCount, diag->runIndCount);
                    }
                    UnmapViewOfFile(diag);
                }
                CloseHandle(hMap);
            }
        }
    } else if (cmd == L"--unload") {
        exitCode = UnloadFromExplorer() ? 0 : 1;
    } else if (cmd == L"--install") {
        if (InstallAutorun()) {
            PrintLine(L"[ModernStart] Installed auto-start in HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run.");
        } else {
            PrintLine(L"[ModernStart] Failed to install auto-start.");
            exitCode = 1;
        }
    } else if (cmd == L"--uninstall") {
        UnloadFromExplorer();
        if (UninstallAutorun()) {
            PrintLine(L"[ModernStart] Removed auto-start.");
        } else {
            PrintLine(L"[ModernStart] Failed to remove auto-start.");
            exitCode = 1;
        }
    } else if (cmd == L"--clear-guard") {
        HKEY hKey = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, nsm::kRegistrySubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
            const DWORD zero = 0;
            RegSetValueExW(hKey, L"Disabled", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
            RegSetValueExW(hKey, L"CrashGuardPending", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&zero), sizeof(zero));
            RegCloseKey(hKey);
        }
        PrintLine(L"[ModernStart] Cleared CrashGuard flags.");
    } else if (cmd == L"--standalone") {
        HMODULE hDll = LoadLibraryW(dllPath.c_str());
        if (!hDll) {
            PrintLine(L"[ModernStart] Could not load ModernStartShell.dll.");
            exitCode = 1;
        } else {
            using FnRunStandalone = int(WINAPI*)();
            auto runFn = reinterpret_cast<FnRunStandalone>(GetProcAddress(hDll, "StartMenu_RunStandalone"));
            if (!runFn) {
                PrintLine(L"[ModernStart] StartMenu_RunStandalone export not found.");
                exitCode = 1;
            } else {
                exitCode = runFn();
            }
            FreeLibrary(hDll);
        }
    } else if (cmd == L"--properties") {
        if (IsActiveInExplorer()) {
            if (HANDLE hProps = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kPropertiesEventName)) {
                SetEvent(hProps);
                CloseHandle(hProps);
                PrintLine(L"[ModernStart] Opened Properties window.");
            } else {
                PrintLine(L"[ModernStart] Could not signal Properties event.");
                exitCode = 1;
            }
        } else {
            PrintLine(L"[ModernStart] Start menu is not active in explorer.exe; inject first or run --standalone.");
            exitCode = 1;
        }
    } else if (cmd == L"--taskbar") {
        if (IsActiveInExplorer()) {
            if (HANDLE hTb = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kTaskbarEventName)) {
                SetEvent(hTb);
                CloseHandle(hTb);
                PrintLine(L"[ModernStart] Opened Taskbar Editor.");
            } else {
                PrintLine(L"[ModernStart] Could not signal Taskbar Editor event.");
                exitCode = 1;
            }
        } else {
            PrintLine(L"[ModernStart] Start menu is not active in explorer.exe; inject first or run --standalone.");
            exitCode = 1;
        }
    } else if (cmd == L"--reload") {
        UnloadFromExplorer();
        Sleep(150);
        const std::wstring stagedDllPath = GetExeDir() + L"\\ModernStartShell.new.dll";
        if (GetFileAttributesW(stagedDllPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
            bool moved = false;
            for (int i = 0; i < 20; ++i) {
                if (MoveFileExW(stagedDllPath.c_str(), dllPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    moved = true;
                    break;
                }
                Sleep(50);
            }
            if (!moved) {
                PrintLine(L"[ModernStart] Could not replace locked ModernStartShell.dll.");
                exitCode = 1;
            }
        }
        if (exitCode == 0) {
            if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
                PrintLine(L"[ModernStart] ModernStartShell.dll not found next to loader.");
                exitCode = 1;
            } else if (InjectIntoExplorer(dllPath)) {
                PrintLine(L"[ModernStart] Reloaded into explorer.exe.");
            } else {
                exitCode = 1;
            }
        }
    } else if (cmd == L"--startup") {
        // Wait for Shell_TrayWnd at user logon
        for (int i = 0; i < 120; ++i) {
            if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
                PrintLine(L"[ModernStart] Escape held; bypassing startup injection.");
                if (argv) LocalFree(argv);
                return 0;
            }
            if (FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr) {
                Sleep(400);
                break;
            }
            Sleep(250);
        }
        if (!IsActiveInExplorer()) {
            exitCode = InjectIntoExplorer(dllPath) ? 0 : 1;
        }
    } else if (cmd == L"--inject" || cmd.empty()) {
        if (IsActiveInExplorer()) {
            if (cmd.empty()) {
                if (HANDLE hToggle = OpenEventW(EVENT_MODIFY_STATE, FALSE, nsm::kToggleEventName)) {
                    SetEvent(hToggle);
                    CloseHandle(hToggle);
                }
                PrintLine(L"[ModernStart] Already active in explorer.exe; toggled menu.");
            } else {
                PrintLine(L"[ModernStart] Already active in explorer.exe.");
            }
        } else if (GetFileAttributesW(dllPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            PrintLine(L"[ModernStart] ModernStartShell.dll not found next to loader.");
            exitCode = 1;
        } else {
            if (InjectIntoExplorer(dllPath)) {
                PrintLine(L"[ModernStart] Successfully injected into explorer.exe.");
            } else {
                exitCode = 1;
            }
        }
    } else {
        PrintUsage();
        exitCode = 1;
    }

    if (argv) {
        LocalFree(argv);
    }
    return exitCode;
}
