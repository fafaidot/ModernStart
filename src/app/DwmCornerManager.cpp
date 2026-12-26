#include "app/DwmCornerManager.h"

#include "app/ServiceManager.h"
#include "common/Protocol.h"

#include <aclapi.h>
#include <dbghelp.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

namespace nsm {

namespace {

bool FileExistsW(const std::wstring& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

void ApplyPermissiveFileAcl(const std::wstring& path, bool allowUserWrite) {
    // Grant Admins + SYSTEM full control, Everyone + ALL APPLICATION PACKAGES Read+Execute,
    // and optionally Authenticated Users Modify so non-elevated ModernStart.exe can update settings.
    const wchar_t* sddl = allowUserWrite
        ? L"D:(A;OICI;GA;;;BA)(A;OICI;GA;;;SY)(A;OICI;GRGWGX;;;AU)(A;OICI;GRGX;;;WD)(A;OICI;GRGX;;;AC)"
        : L"D:(A;OICI;GA;;;BA)(A;OICI;GA;;;SY)(A;OICI;GRGX;;;WD)(A;OICI;GRGX;;;AC)";

    PSECURITY_DESCRIPTOR pSd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &pSd, nullptr) || !pSd) {
        return;
    }

    BOOL daclPresent = FALSE;
    BOOL daclDefaulted = FALSE;
    PACL pDacl = nullptr;
    if (GetSecurityDescriptorDacl(pSd, &daclPresent, &pDacl, &daclDefaulted) && daclPresent && pDacl) {
        SetNamedSecurityInfoW(
            const_cast<LPWSTR>(path.c_str()),
            SE_FILE_OBJECT,
            DACL_SECURITY_INFORMATION,
            nullptr, nullptr, pDacl, nullptr);
    }
    LocalFree(pSd);
}

bool EnsureDirectoryRecursive(const std::wstring& dirPath) {
    if (dirPath.empty()) return false;
    const DWORD attr = GetFileAttributesW(dirPath.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return true;
    }
    const size_t slash = dirPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos && slash > 2) {
        EnsureDirectoryRecursive(dirPath.substr(0, slash));
    }
    return CreateDirectoryW(dirPath.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

struct PePdbInfo {
    uint32_t timeDateStamp = 0;
    uint32_t sizeOfImage = 0;
    std::wstring pdbName;
    std::wstring guidAge;
};

bool ExtractPePdbInfo(const std::wstring& dllPath, PePdbInfo& outInfo, std::wstring* outError) {
    HANDLE hFile = CreateFileW(dllPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        if (outError) *outError = L"Could not open uDWM.dll";
        return false;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 4096 || fileSize.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(hFile);
        if (outError) *outError = L"Unexpected uDWM.dll file size";
        return false;
    }

    std::vector<uint8_t> data(static_cast<size_t>(fileSize.QuadPart));
    DWORD readBytes = 0;
    const BOOL readOk = ReadFile(hFile, data.data(), static_cast<DWORD>(data.size()), &readBytes, nullptr);
    CloseHandle(hFile);
    if (!readOk || readBytes != data.size()) {
        if (outError) *outError = L"Failed to read uDWM.dll";
        return false;
    }

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(data.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 ||
        static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > data.size()) {
        if (outError) *outError = L"Invalid uDWM.dll PE header";
        return false;
    }

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(data.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        if (outError) *outError = L"uDWM.dll is not a 64-bit PE image";
        return false;
    }

    outInfo.timeDateStamp = nt->FileHeader.TimeDateStamp;
    outInfo.sizeOfImage = nt->OptionalHeader.SizeOfImage;

    const auto* sections = IMAGE_FIRST_SECTION(nt);
    const WORD numSections = nt->FileHeader.NumberOfSections;

    auto rvaToOffset = [&](uint32_t rva) -> size_t {
        for (WORD i = 0; i < numSections; ++i) {
            const uint32_t va = sections[i].VirtualAddress;
            const uint32_t vs = std::max(sections[i].Misc.VirtualSize, sections[i].SizeOfRawData);
            if (rva >= va && rva < va + vs) {
                return static_cast<size_t>(sections[i].PointerToRawData) + (rva - va);
            }
        }
        return SIZE_MAX;
    };

    const auto& dbgDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    if (dbgDir.VirtualAddress == 0 || dbgDir.Size < sizeof(IMAGE_DEBUG_DIRECTORY)) {
        if (outError) *outError = L"uDWM.dll has no debug directory";
        return false;
    }

    const size_t dbgOff = rvaToOffset(dbgDir.VirtualAddress);
    if (dbgOff == SIZE_MAX || dbgOff + dbgDir.Size > data.size()) {
        if (outError) *outError = L"Invalid uDWM.dll debug directory offset";
        return false;
    }

    const size_t entryCount = dbgDir.Size / sizeof(IMAGE_DEBUG_DIRECTORY);
    for (size_t i = 0; i < entryCount; ++i) {
        const auto* entry = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(data.data() + dbgOff + i * sizeof(IMAGE_DEBUG_DIRECTORY));
        if (entry->Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry->PointerToRawData == 0 || entry->SizeOfData < 25) {
            continue;
        }
        if (static_cast<size_t>(entry->PointerToRawData) + entry->SizeOfData > data.size()) {
            continue;
        }
        const uint8_t* cv = data.data() + entry->PointerToRawData;
        if (std::memcmp(cv, "RSDS", 4) != 0) continue;

        GUID guid{};
        std::memcpy(&guid, cv + 4, sizeof(GUID));
        uint32_t age = 0;
        std::memcpy(&age, cv + 20, sizeof(uint32_t));

        const char* rawName = reinterpret_cast<const char*>(cv + 24);
        const size_t maxLen = entry->SizeOfData - 24;
        size_t nameLen = 0;
        while (nameLen < maxLen && rawName[nameLen] != '\0') ++nameLen;
        std::string nameUtf8(rawName, nameLen);
        const size_t slash = nameUtf8.find_last_of("\\/");
        if (slash != std::string::npos) nameUtf8 = nameUtf8.substr(slash + 1);

        outInfo.pdbName.assign(nameUtf8.begin(), nameUtf8.end());

        wchar_t keyBuf[64]{};
        swprintf_s(keyBuf, L"%08X%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%X",
                   guid.Data1, guid.Data2, guid.Data3,
                   guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
                   guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7],
                   age);
        outInfo.guidAge = keyBuf;
        return true;
    }

    if (outError) *outError = L"No CodeView PDB entry found in uDWM.dll";
    return false;
}

bool DownloadPdbFromMicrosoft(const std::wstring& pdbName, const std::wstring& guidAge,
                              const std::wstring& destPath, std::wstring* outError) {
    HINTERNET hSession = WinHttpOpen(L"Microsoft-Symbol-Server/10.0.0.0",
                                     WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        if (outError) *outError = L"WinHttpOpen failed while downloading uDWM symbols";
        return false;
    }

    WinHttpSetTimeouts(hSession, 10000, 15000, 15000, 30000);

    HINTERNET hConnect = WinHttpConnect(hSession, L"msdl.microsoft.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"Could not connect to Microsoft Symbol Server";
        return false;
    }

    const std::wstring path = L"/download/symbols/" + pdbName + L"/" + guidAge + L"/" + pdbName;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path.c_str(), nullptr,
                                            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                            WINHTTP_FLAG_SECURE);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        if (outError) *outError = L"WinHttpOpenRequest failed for uDWM symbols";
        return false;
    }

    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    bool ok = false;
    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX);
        if (statusCode == 200) {
            const std::wstring tmpPath = destPath + L".tmp";
            HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile != INVALID_HANDLE_VALUE) {
                std::vector<uint8_t> buf(65536);
                DWORD avail = 0;
                bool writeOk = true;
                while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                    const DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(buf.size()));
                    DWORD read = 0;
                    if (!WinHttpReadData(hRequest, buf.data(), toRead, &read) || read == 0) break;
                    DWORD written = 0;
                    if (!WriteFile(hFile, buf.data(), read, &written, nullptr) || written != read) {
                        writeOk = false;
                        break;
                    }
                }
                CloseHandle(hFile);
                if (writeOk) {
                    MoveFileExW(tmpPath.c_str(), destPath.c_str(), MOVEFILE_REPLACE_EXISTING);
                    ok = FileExistsW(destPath);
                } else {
                    DeleteFileW(tmpPath.c_str());
                }
            }
        } else if (outError) {
            wchar_t msg[96]{};
            swprintf_s(msg, L"Microsoft Symbol Server returned HTTP %lu", statusCode);
            *outError = msg;
        }
    } else if (outError) {
        *outError = L"Failed to download uDWM.pdb (check internet connection)";
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

bool ReadStateFile(DwmCornerStateFile& outState) {
    const std::wstring path = DwmCornerManager::GetStateFilePath();
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    DwmCornerStateFile tmp{};
    DWORD read = 0;
    const BOOL ok = ReadFile(hFile, &tmp, sizeof(tmp), &read, nullptr);
    CloseHandle(hFile);
    if (!ok || read != sizeof(tmp)) return false;
    if (tmp.magic != kDwmCornerStateMagic || tmp.version != kDwmCornerStateVersion) return false;
    outState = tmp;
    return true;
}

bool WriteStateFile(const DwmCornerStateFile& state) {
    const std::wstring dir = DwmCornerManager::GetProgramDataDir();
    EnsureDirectoryRecursive(dir);
    ApplyPermissiveFileAcl(dir, true);

    const std::wstring path = DwmCornerManager::GetStateFilePath();
    const std::wstring tmpPath = path + L".tmp";
    HANDLE hFile = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(hFile, &state, sizeof(state), &written, nullptr);
    CloseHandle(hFile);
    if (!ok || written != sizeof(state)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    if (!MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmpPath.c_str());
        return false;
    }
    ApplyPermissiveFileAcl(path, true);
    return true;
}

struct EnumSymCtx {
    uint64_t modBase = 0;
    DwmCornerStateFile* state = nullptr;
    using UnDecorateSymbolNameW_t = DWORD(WINAPI*)(PCWSTR, PWSTR, DWORD, DWORD);
    UnDecorateSymbolNameW_t pUnDecorate = nullptr;
};

BOOL CALLBACK EnumUdwmSymbolsCb(PSYMBOL_INFOW pSymInfo, ULONG, PVOID userContext) {
    auto* ctx = static_cast<EnumSymCtx*>(userContext);
    if (!ctx || !ctx->state || !pSymInfo || pSymInfo->Address <= ctx->modBase) return TRUE;

    const uint32_t rva = static_cast<uint32_t>(pSymInfo->Address - ctx->modBase);
    wchar_t undecorated[512]{};
    const wchar_t* name = pSymInfo->Name;
    if (ctx->pUnDecorate && pSymInfo->Name[0] == L'?') {
        // UNDNAME_NO_PTR64 (0x20000) strips "__ptr64" so signatures match cleanly across Windows SDK/PDB versions.
        if (ctx->pUnDecorate(pSymInfo->Name, undecorated, ARRAYSIZE(undecorated), 0x20000) > 0) {
            name = undecorated;
        }
    }

    auto& s = *ctx->state;
    if (wcsstr(name, L"CTopLevelWindow::GetRadiusFromCornerStyle(void)")) {
        s.rvaGetRadiusFromCornerStyle = rva;
    } else if (wcsstr(name, L"CTopLevelWindow::GetFloatCornerRadiusForCurrentStyle(void)")) {
        s.rvaGetFloatCornerRadiusForCurrentStyle = rva;
    } else if (wcsstr(name, L"CWindowBorder::SetBorderParameters(") &&
               wcsstr(name, L"BorderStyle") && wcsstr(name, L"ShadowStyle")) {
        s.rvaSetBorderParameters = rva;
    } else if (wcsstr(name, L"CTopLevelWindow::GetEffectiveCornerStyle(void)")) {
        s.rvaGetEffectiveCornerStyle = rva;
    } else if (wcsstr(name, L"CTopLevelWindow::IsMaximizedOrSnapped(void)")) {
        s.rvaIsMaximizedOrSnapped = rva;
    } else if (wcsstr(name, L"CTopLevelWindow::GetWindowData(void)")) {
        s.rvaGetWindowData = rva;
    } else if (wcsstr(name, L"CWindowData::IsGhostWindow(") && wcsstr(name, L"HWND__")) {
        s.rvaIsGhostWindow = rva;
    } else if (wcsstr(name, L"CTopLevelWindow::UpdateWindowVisuals(void)")) {
        s.rvaUpdateWindowVisuals = rva;
    } else if (wcsstr(name, L"CVisual::Hide(void)")) {
        s.rvaVisualHide = rva;
    }

    return TRUE;
}

bool EnableSeDebugPrivilege() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return false;
    }
    LUID luid{};
    bool ok = false;
    if (LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid)) {
        TOKEN_PRIVILEGES tp{};
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr);
        ok = (GetLastError() == ERROR_SUCCESS);
    }
    CloseHandle(hToken);
    return ok;
}

DWORD FindSessionDwmPid() {
    DWORD mySessionId = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &mySessionId);

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD bestPid = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"dwm.exe") == 0) {
                DWORD sid = 0;
                if (ProcessIdToSessionId(pe.th32ProcessID, &sid) && sid == mySessionId) {
                    bestPid = pe.th32ProcessID;
                    break;
                }
                if (bestPid == 0) bestPid = pe.th32ProcessID;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return bestPid;
}

constexpr wchar_t kDwmAutoAttachTaskName[] = L"ModernStartDwmAutoAttach";

bool RunHiddenSchtasks(const std::wstring& args, DWORD timeoutMs = 8000) {
    std::wstring cmd = L"schtasks.exe " + args;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }
    const DWORD w = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD code = 1;
    if (w == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (w == WAIT_OBJECT_0 && code == 0);
}

bool IsDwmAutoAttachTaskRegistered() {
    return RunHiddenSchtasks(L"/Query /TN \"" + std::wstring(kDwmAutoAttachTaskName) + L"\"", 4000);
}

std::wstring XmlEscapeDwm(const std::wstring& in) {
    std::wstring out;
    out.reserve(in.size() + 16);
    for (wchar_t c : in) {
        switch (c) {
        case L'&':  out += L"&amp;"; break;
        case L'<':  out += L"&lt;"; break;
        case L'>':  out += L"&gt;"; break;
        case L'"':  out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default:    out.push_back(c); break;
        }
    }
    return out;
}

bool RegisterDwmAutoAttachTask() {
    std::wstring exePath = ServiceManager::GetInstallDir() + L"\\" + kModernStartExeName;
    if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        exePath = ServiceManager::GetExePath();
    }
    std::wstring workDir = exePath;
    const size_t slash = workDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) workDir.resize(slash);

    wchar_t tmpDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmpDir);
    const std::wstring xmlPath = std::wstring(tmpDir) + L"ModernStartDwmTask.xml";

    const std::wstring xml =
        L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\r\n"
        L"  <RegistrationInfo>\r\n"
        L"    <Description>ModernStart elevated DWM window corners auto-attach</Description>\r\n"
        L"  </RegistrationInfo>\r\n"
        L"  <Triggers>\r\n"
        L"    <LogonTrigger>\r\n"
        L"      <Enabled>true</Enabled>\r\n"
        L"    </LogonTrigger>\r\n"
        L"  </Triggers>\r\n"
        L"  <Principals>\r\n"
        L"    <Principal id=\"Author\">\r\n"
        L"      <LogonType>InteractiveToken</LogonType>\r\n"
        L"      <RunLevel>HighestAvailable</RunLevel>\r\n"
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
        L"    <ExecutionTimeLimit>PT2M</ExecutionTimeLimit>\r\n"
        L"    <Priority>5</Priority>\r\n"
        L"  </Settings>\r\n"
        L"  <Actions Context=\"Author\">\r\n"
        L"    <Exec>\r\n"
        L"      <Command>" + XmlEscapeDwm(exePath) + L"</Command>\r\n"
        L"      <Arguments>--dwm-inject</Arguments>\r\n"
        L"      <WorkingDirectory>" + XmlEscapeDwm(workDir) + L"</WorkingDirectory>\r\n"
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

    const bool ok = RunHiddenSchtasks(
        L"/Create /TN \"" + std::wstring(kDwmAutoAttachTaskName) + L"\" /XML \"" + xmlPath + L"\" /F", 10000);
    DeleteFileW(xmlPath.c_str());
    return ok;
}

void DeleteDwmAutoAttachTask() {
    RunHiddenSchtasks(L"/Delete /TN \"" + std::wstring(kDwmAutoAttachTaskName) + L"\" /F", 5000);
}

bool LaunchElevatedSelfAndWait(const wchar_t* args, DWORD* outExitCode) {
    const std::wstring exePath = ServiceManager::GetExePath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    sei.lpVerb = L"runas";
    sei.lpFile = exePath.c_str();
    sei.lpParameters = args;
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        return false;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 45000);
        DWORD code = 1;
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        if (outExitCode) *outExitCode = code;
        return (code == 0);
    }
    return false;
}

} // namespace

std::wstring DwmCornerManager::GetProgramDataDir() {
    PWSTR pd = nullptr;
    std::wstring res = L"C:\\ProgramData";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &pd)) && pd) {
        res = pd;
        CoTaskMemFree(pd);
    }
    return res + L"\\" + kDwmProgramDataSubdir;
}

std::wstring DwmCornerManager::GetStateFilePath() {
    return GetProgramDataDir() + L"\\" + kDwmStateFileName;
}

std::wstring DwmCornerManager::GetStagedDllPath() {
    return GetProgramDataDir() + L"\\" + kDwmDllName;
}

bool DwmCornerManager::IsProcessElevated() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) return false;
    TOKEN_ELEVATION elev{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(hToken, TokenElevation, &elev, sizeof(elev), &size);
    CloseHandle(hToken);
    return ok && elev.TokenIsElevated != 0;
}

bool DwmCornerManager::IsDwmHookActive() {
    HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, kDwmActiveMutexName);
    if (h) {
        CloseHandle(h);
        return true;
    }
    return false;
}

bool DwmCornerManager::AreSymbolsCached() {
    DwmCornerStateFile st{};
    if (!ReadStateFile(st)) return false;
    PePdbInfo pe{};
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring udwmPath = std::wstring(sysDir) + L"\\uDWM.dll";
    if (!ExtractPePdbInfo(udwmPath, pe, nullptr)) return false;
    return st.udwmTimeDateStamp == pe.timeDateStamp &&
           st.udwmSizeOfImage == pe.sizeOfImage &&
           st.rvaGetRadiusFromCornerStyle != 0 &&
           st.rvaSetBorderParameters != 0;
}

bool DwmCornerManager::ResolveUdwmSymbols(DwmCornerStateFile& outState, std::wstring* outError) {
    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    const std::wstring udwmPath = std::wstring(sysDir) + L"\\uDWM.dll";

    PePdbInfo pe{};
    if (!ExtractPePdbInfo(udwmPath, pe, outError)) {
        return false;
    }

    // Reuse cached RVAs if uDWM.dll identity matches.
    DwmCornerStateFile cached{};
    if (ReadStateFile(cached) &&
        cached.udwmTimeDateStamp == pe.timeDateStamp &&
        cached.udwmSizeOfImage == pe.sizeOfImage &&
        cached.rvaGetRadiusFromCornerStyle != 0 &&
        cached.rvaSetBorderParameters != 0) {
        outState.udwmTimeDateStamp = cached.udwmTimeDateStamp;
        outState.udwmSizeOfImage = cached.udwmSizeOfImage;
        outState.rvaGetRadiusFromCornerStyle = cached.rvaGetRadiusFromCornerStyle;
        outState.rvaSetBorderParameters = cached.rvaSetBorderParameters;
        outState.rvaGetFloatCornerRadiusForCurrentStyle = cached.rvaGetFloatCornerRadiusForCurrentStyle;
        outState.rvaGetEffectiveCornerStyle = cached.rvaGetEffectiveCornerStyle;
        outState.rvaIsMaximizedOrSnapped = cached.rvaIsMaximizedOrSnapped;
        outState.rvaGetWindowData = cached.rvaGetWindowData;
        outState.rvaIsGhostWindow = cached.rvaIsGhostWindow;
        outState.rvaUpdateWindowVisuals = cached.rvaUpdateWindowVisuals;
        outState.rvaVisualHide = cached.rvaVisualHide;
        return true;
    }

    const std::wstring symDir = GetProgramDataDir() + L"\\symbols\\" + pe.guidAge;
    EnsureDirectoryRecursive(symDir);
    const std::wstring pdbPath = symDir + L"\\" + pe.pdbName;

    if (!FileExistsW(pdbPath)) {
        if (!DownloadPdbFromMicrosoft(pe.pdbName, pe.guidAge, pdbPath, outError)) {
            return false;
        }
    }

    HMODULE hDbg = LoadLibraryW(L"dbghelp.dll");
    if (!hDbg) {
        if (outError) *outError = L"Could not load dbghelp.dll";
        return false;
    }

    using SymSetOptions_t = DWORD(WINAPI*)(DWORD);
    using SymInitializeW_t = BOOL(WINAPI*)(HANDLE, PCWSTR, BOOL);
    using SymLoadModuleExW_t = DWORD64(WINAPI*)(HANDLE, HANDLE, PCWSTR, PCWSTR, DWORD64, DWORD, PMODLOAD_DATA, DWORD);
    using SymEnumSymbolsW_t = BOOL(WINAPI*)(HANDLE, ULONG64, PCWSTR, PSYM_ENUMERATESYMBOLS_CALLBACKW, PVOID);
    using SymCleanup_t = BOOL(WINAPI*)(HANDLE);
    using UnDecorateSymbolNameW_t = DWORD(WINAPI*)(PCWSTR, PWSTR, DWORD, DWORD);

    auto pSymSetOptions = reinterpret_cast<SymSetOptions_t>(GetProcAddress(hDbg, "SymSetOptions"));
    auto pSymInitializeW = reinterpret_cast<SymInitializeW_t>(GetProcAddress(hDbg, "SymInitializeW"));
    auto pSymLoadModuleExW = reinterpret_cast<SymLoadModuleExW_t>(GetProcAddress(hDbg, "SymLoadModuleExW"));
    auto pSymEnumSymbolsW = reinterpret_cast<SymEnumSymbolsW_t>(GetProcAddress(hDbg, "SymEnumSymbolsW"));
    auto pSymCleanup = reinterpret_cast<SymCleanup_t>(GetProcAddress(hDbg, "SymCleanup"));
    auto pUnDecorate = reinterpret_cast<UnDecorateSymbolNameW_t>(GetProcAddress(hDbg, "UnDecorateSymbolNameW"));

    if (!pSymSetOptions || !pSymInitializeW || !pSymLoadModuleExW || !pSymEnumSymbolsW || !pSymCleanup) {
        FreeLibrary(hDbg);
        if (outError) *outError = L"dbghelp.dll missing required symbol exports";
        return false;
    }

    // Use a unique fake process handle so we don't collide with any other dbghelp session.
    HANDLE hSym = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0x4D534457ULL));
    // Note: Do NOT set SYMOPT_UNDNAME so SymEnumSymbolsW gives decorated names and we undecorate with UNDNAME_COMPLETE.
    pSymSetOptions(SYMOPT_EXACT_SYMBOLS | SYMOPT_NO_PROMPTS);

    if (!pSymInitializeW(hSym, symDir.c_str(), FALSE)) {
        FreeLibrary(hDbg);
        if (outError) *outError = L"SymInitializeW failed";
        return false;
    }

    constexpr DWORD64 kFakeBase = 0x10000000ULL;
    const DWORD64 loadedBase = pSymLoadModuleExW(hSym, nullptr, udwmPath.c_str(), nullptr,
                                                 kFakeBase, pe.sizeOfImage, nullptr, 0);
    if (loadedBase == 0) {
        pSymCleanup(hSym);
        FreeLibrary(hDbg);
        if (outError) *outError = L"SymLoadModuleExW failed for uDWM.dll";
        return false;
    }

    outState.udwmTimeDateStamp = pe.timeDateStamp;
    outState.udwmSizeOfImage = pe.sizeOfImage;
    outState.rvaGetRadiusFromCornerStyle = 0;
    outState.rvaSetBorderParameters = 0;
    outState.rvaGetFloatCornerRadiusForCurrentStyle = 0;
    outState.rvaGetEffectiveCornerStyle = 0;
    outState.rvaIsMaximizedOrSnapped = 0;
    outState.rvaGetWindowData = 0;
    outState.rvaIsGhostWindow = 0;
    outState.rvaUpdateWindowVisuals = 0;
    outState.rvaVisualHide = 0;

    EnumSymCtx ctx{};
    ctx.modBase = loadedBase;
    ctx.state = &outState;
    ctx.pUnDecorate = pUnDecorate;

    pSymEnumSymbolsW(hSym, loadedBase, L"*", EnumUdwmSymbolsCb, &ctx);

    pSymCleanup(hSym);
    FreeLibrary(hDbg);

    if (outState.rvaGetRadiusFromCornerStyle == 0 || outState.rvaSetBorderParameters == 0) {
        if (outError) *outError = L"Required uDWM.dll corner radius symbols were not found in PDB";
        return false;
    }

    return true;
}

bool DwmCornerManager::SyncConfigAndNotify(const WindowCornersConfig& cfg, std::wstring* outError) {
    WindowCornersConfig copy = cfg;
    copy.Clamp();

    DwmCornerStateFile st{};
    ReadStateFile(st);
    st.magic = kDwmCornerStateMagic;
    st.version = kDwmCornerStateVersion;
    st.enabled = copy.enabled ? 1U : 0U;
    st.radiusPx = copy.radiusPx;
    st.smallRadiusPx = copy.smallRadiusPx;
    st.tooltipRadiusPx = copy.tooltipRadiusPx;
    st.roundMaximized = static_cast<uint32_t>(copy.roundMaximized);
    st.generation = (st.generation == 0) ? 1U : (st.generation + 1U);

    if (!WriteStateFile(st)) {
        if (outError) *outError = L"Could not write ProgramData\\ModernStart\\dwm_corners.bin";
        return false;
    }

    if (HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kDwmReloadEventName)) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
    }
    return true;
}

bool DwmCornerManager::InjectDwmDll(const WindowCornersConfig& cfg, bool allowElevation, std::wstring* outError) {
    // Resolve symbols and write state file first (can run non-elevated if ProgramData\ModernStart is writable).
    DwmCornerStateFile st{};
    ReadStateFile(st);
    if (!ResolveUdwmSymbols(st, outError)) {
        return false;
    }

    WindowCornersConfig copy = cfg;
    copy.Clamp();
    st.enabled = copy.enabled ? 1U : 0U;
    st.radiusPx = copy.radiusPx;
    st.smallRadiusPx = copy.smallRadiusPx;
    st.tooltipRadiusPx = copy.tooltipRadiusPx;
    st.roundMaximized = static_cast<uint32_t>(copy.roundMaximized);
    st.generation = (st.generation == 0) ? 1U : (st.generation + 1U);
    WriteStateFile(st);

    if (IsDwmHookActive()) {
        if (HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kDwmReloadEventName)) {
            SetEvent(hEvt);
            CloseHandle(hEvt);
        }
        return true;
    }

    if (!IsProcessElevated()) {
        // Prefer running the already-approved elevated Scheduled Task (zero UAC prompt).
        if (IsDwmAutoAttachTaskRegistered() &&
            RunHiddenSchtasks(L"/Run /TN \"" + std::wstring(kDwmAutoAttachTaskName) + L"\"", 5000)) {
            for (int i = 0; i < 80; ++i) {
                if (IsDwmHookActive()) return true;
                Sleep(75);
            }
        }
        if (!allowElevation) {
            if (outError) *outError = L"Administrator privileges are required to attach to dwm.exe";
            return false;
        }
        DWORD code = 1;
        if (!LaunchElevatedSelfAndWait(L"--dwm-inject", &code)) {
            if (outError) *outError = L"Elevation cancelled or DWM injection failed";
            return false;
        }
        if (!IsDwmHookActive()) {
            if (outError) *outError = L"DWM hook did not activate (check ProgramData\\ModernStart\\dwm_corners.log)";
            return false;
        }
        return true;
    }

    // Elevated path: stage ModernStartDwm.dll into ProgramData with permissive ACL so DWM-1 can LoadLibraryW it.
    const std::wstring srcDll = ServiceManager::GetExeDir() + L"\\" + kDwmDllName;
    if (!FileExistsW(srcDll)) {
        if (outError) *outError = L"ModernStartDwm.dll not found next to ModernStart.exe";
        return false;
    }

    const std::wstring dir = GetProgramDataDir();
    EnsureDirectoryRecursive(dir);
    ApplyPermissiveFileAcl(dir, true);

    const std::wstring stagedDll = GetStagedDllPath();
    if (!CopyFileW(srcDll.c_str(), stagedDll.c_str(), FALSE)) {
        // If already loaded/locked in dwm.exe, it may already be present.
        if (!FileExistsW(stagedDll)) {
            if (outError) *outError = L"Failed to stage ModernStartDwm.dll into ProgramData";
            return false;
        }
    }
    ApplyPermissiveFileAcl(stagedDll, false);

    // Ensure state file is written with elevated rights & permissive ACLs.
    WriteStateFile(st);

    EnableSeDebugPrivilege();

    const DWORD dwmPid = FindSessionDwmPid();
    if (dwmPid == 0) {
        if (outError) *outError = L"Could not find dwm.exe in the current session";
        return false;
    }

    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
            PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE, dwmPid);
    if (!hProc) {
        if (outError) {
            wchar_t msg[96]{};
            swprintf_s(msg, L"OpenProcess(dwm.exe) failed (error %lu)", GetLastError());
            *outError = msg;
        }
        return false;
    }

    const size_t bytes = (stagedDll.size() + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        CloseHandle(hProc);
        if (outError) *outError = L"VirtualAllocEx in dwm.exe failed";
        return false;
    }

    if (!WriteProcessMemory(hProc, remoteBuf, stagedDll.c_str(), bytes, nullptr)) {
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        if (outError) *outError = L"WriteProcessMemory in dwm.exe failed";
        return false;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto pLoadLibraryW = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "LoadLibraryW"));
    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, pLoadLibraryW, remoteBuf, 0, nullptr);
    if (!hThread) {
        const DWORD err = GetLastError();
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        if (outError) {
            wchar_t msg[96]{};
            swprintf_s(msg, L"CreateRemoteThread in dwm.exe failed (error %lu)", err);
            *outError = msg;
        }
        return false;
    }

    WaitForSingleObject(hThread, 8000);
    DWORD exitCode = 0;
    GetExitCodeThread(hThread, &exitCode);
    CloseHandle(hThread);
    VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    CloseHandle(hProc);

    if (exitCode == 0) {
        if (outError) *outError = L"LoadLibraryW(ModernStartDwm.dll) failed inside dwm.exe";
        return false;
    }

    for (int i = 0; i < 40; ++i) {
        if (IsDwmHookActive()) return true;
        Sleep(50);
    }

    if (!IsDwmHookActive() && outError) {
        *outError = L"ModernStartDwm.dll loaded but did not signal active state";
    }
    return IsDwmHookActive();
}

bool DwmCornerManager::UnloadDwmDll(bool allowElevation, std::wstring* outError) {
    if (!IsDwmHookActive()) return true;

    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kDwmUnloadEventName);
    if (!hEvt) {
        if (!IsProcessElevated() && allowElevation) {
            DWORD code = 1;
            if (LaunchElevatedSelfAndWait(L"--dwm-unload", &code)) {
                return !IsDwmHookActive();
            }
        }
        if (outError) *outError = L"Could not signal DWM unload event";
        return false;
    }

    SetEvent(hEvt);
    CloseHandle(hEvt);

    for (int i = 0; i < 40; ++i) {
        if (!IsDwmHookActive()) return true;
        Sleep(50);
    }
    if (outError) *outError = L"Timed out waiting for ModernStartDwm.dll to unload";
    return !IsDwmHookActive();
}

int DwmCornerManager::RunElevatedInject() {
    // Wait briefly at Windows logon for dwm.exe and Shell_TrayWnd to be ready
    for (int i = 0; i < 120; ++i) {
        if (FindSessionDwmPid() != 0 && FindWindowW(L"Shell_TrayWnd", nullptr) != nullptr) break;
        Sleep(200);
    }

    WindowCornersConfig cfg{};
    cfg.LoadFromRegistry();
    cfg.enabled = true;
    std::wstring err;
    const bool ok = InjectDwmDll(cfg, false, &err);
    if (ok) {
        RegisterDwmAutoAttachTask();
    }
    return ok ? 0 : 1;
}

int DwmCornerManager::RunElevatedUnload() {
    DeleteDwmAutoAttachTask();
    std::wstring err;
    return UnloadDwmDll(false, &err) ? 0 : 1;
}

} // namespace nsm
