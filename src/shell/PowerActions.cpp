#include "shell/PowerActions.h"

#include <powrprof.h>

namespace nsm {

namespace {

bool EnableShutdownPrivilege() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return false;
    }

    TOKEN_PRIVILEGES tkp{};
    if (!LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tkp.Privileges[0].Luid)) {
        CloseHandle(hToken);
        return false;
    }

    tkp.PrivilegeCount = 1;
    tkp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    const BOOL adjusted = AdjustTokenPrivileges(hToken, FALSE, &tkp, 0, nullptr, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(hToken);
    return adjusted && err == ERROR_SUCCESS;
}

} // namespace

bool ExecutePowerAction(PowerAction action) {
    switch (action) {
    case PowerAction::Lock:
        return LockWorkStation() != FALSE;

    case PowerAction::Sleep:
        return SetSuspendState(FALSE, FALSE, FALSE) != FALSE;

    case PowerAction::SignOut:
        return ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER) != FALSE;

    case PowerAction::Restart:
        EnableShutdownPrivilege();
        return ExitWindowsEx(EWX_REBOOT | EWX_FORCEIFHUNG, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER) != FALSE;

    case PowerAction::ShutDown:
        EnableShutdownPrivilege();
        return ExitWindowsEx(EWX_SHUTDOWN | EWX_POWEROFF | EWX_FORCEIFHUNG, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_MINOR_OTHER) != FALSE;
    }
    return false;
}

} // namespace nsm
