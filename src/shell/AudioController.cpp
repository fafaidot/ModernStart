#include "shell/AudioController.h"

#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <unordered_map>

namespace nsm {

namespace {

// Undocumented-but-standard Windows PolicyConfig COM interface for switching default audio output device.
struct __declspec(uuid("F8679F50-850A-41CF-9C72-430F290290C8")) IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, struct DeviceShareMode*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR wszDeviceId, ERole eRole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

static const CLSID kClsidPolicyConfigClient = {
    0x870AF99C, 0x171D, 0x4F9E, {0xAF, 0x0D, 0xE6, 0x3D, 0xF4, 0x0C, 0x2B, 0xC9}};

static const PROPERTYKEY kPkeyDeviceFriendlyName = {
    {0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

struct ScopedComInit {
    bool didInit = false;
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        didInit = (hr == S_OK || hr == S_FALSE);
    }
    ~ScopedComInit() {
        if (didInit) CoUninitialize();
    }
};

std::wstring ExePathFromPid(DWORD pid) {
    if (pid == 0) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};
    wchar_t path[MAX_PATH]{};
    DWORD len = MAX_PATH;
    std::wstring full;
    if (QueryFullProcessImageNameW(hProc, 0, path, &len) && len > 0) {
        full.assign(path, len);
    }
    CloseHandle(hProc);
    return full;
}

std::wstring FriendlyNameFromPid(DWORD pid, const std::wstring& exePath) {
    if (pid == 0) return L"System Sounds";
    if (!exePath.empty()) {
        const size_t slash = exePath.find_last_of(L"\\/");
        std::wstring base = (slash != std::wstring::npos) ? exePath.substr(slash + 1) : exePath;
        const size_t dot = base.find_last_of(L'.');
        if (dot != std::wstring::npos) base = base.substr(0, dot);
        if (!base.empty()) {
            base[0] = static_cast<wchar_t>(std::towupper(base[0]));
            return base;
        }
    }
    return L"App #" + std::to_wstring(pid);
}

std::wstring CleanSessionDisplayName(const wchar_t* rawName, DWORD pid, bool isSystemSounds, const std::wstring& exePath) {
    if (isSystemSounds) return L"System Sounds";
    if (rawName && rawName[0] != L'\0') {
        std::wstring s(rawName);
        if (s[0] != L'@') {
            return s;
        }
    }
    return FriendlyNameFromPid(pid, exePath);
}

} // namespace

bool AudioController::AdjustMasterVolume(int stepDelta, bool toggleMute, float directScalar, float& outLevel, bool& outMuted) {
    outLevel = 0.5f;
    outMuted = false;

    ScopedComInit com;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf()))) || !enumerator) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf())) || !device) {
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioEndpointVolume> epVol;
    if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(epVol.GetAddressOf()))) || !epVol) {
        return false;
    }

    BOOL muted = FALSE;
    epVol->GetMute(&muted);
    float cur = 0.5f;
    epVol->GetMasterVolumeLevelScalar(&cur);

    if (toggleMute) {
        muted = !muted;
        epVol->SetMute(muted, nullptr);
    } else if (directScalar >= 0.0f) {
        cur = std::clamp(directScalar, 0.0f, 1.0f);
        epVol->SetMasterVolumeLevelScalar(cur, nullptr);
        if (muted && cur > 0.0f) {
            muted = FALSE;
            epVol->SetMute(FALSE, nullptr);
        }
    } else if (stepDelta != 0) {
        cur = std::clamp(cur + static_cast<float>(stepDelta) * 0.02f, 0.0f, 1.0f);
        epVol->SetMasterVolumeLevelScalar(cur, nullptr);
        if (muted && stepDelta > 0 && cur > 0.0f) {
            muted = FALSE;
            epVol->SetMute(FALSE, nullptr);
        }
    }

    epVol->GetMasterVolumeLevelScalar(&cur);
    epVol->GetMute(&muted);
    outLevel = std::clamp(cur, 0.0f, 1.0f);
    outMuted = (muted != FALSE);
    return true;
}

std::vector<AudioDeviceItem> AudioController::EnumerateOutputDevices() {
    std::vector<AudioDeviceItem> out;
    ScopedComInit com;

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf()))) || !enumerator) {
        return out;
    }

    std::wstring defaultId;
    {
        Microsoft::WRL::ComPtr<IMMDevice> defDev;
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, defDev.GetAddressOf())) && defDev) {
            LPWSTR idStr = nullptr;
            if (SUCCEEDED(defDev->GetId(&idStr)) && idStr) {
                defaultId = idStr;
                CoTaskMemFree(idStr);
            }
        }
    }

    Microsoft::WRL::ComPtr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.GetAddressOf())) || !collection) {
        return out;
    }

    UINT count = 0;
    collection->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.GetAddressOf())) || !dev) continue;

        LPWSTR idStr = nullptr;
        if (FAILED(dev->GetId(&idStr)) || !idStr) continue;
        std::wstring devId(idStr);
        CoTaskMemFree(idStr);

        std::wstring friendly;
        Microsoft::WRL::ComPtr<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, props.GetAddressOf())) && props) {
            PROPVARIANT var{};
            PropVariantInit(&var);
            if (SUCCEEDED(props->GetValue(kPkeyDeviceFriendlyName, &var))) {
                if (var.vt == VT_LPWSTR && var.pwszVal) {
                    friendly = var.pwszVal;
                }
                PropVariantClear(&var);
            }
        }
        if (friendly.empty()) friendly = L"Audio Output";

        AudioDeviceItem item;
        item.id = std::move(devId);
        item.name = std::move(friendly);
        item.isDefault = (!defaultId.empty() && item.id == defaultId);
        out.push_back(std::move(item));
    }

    // Keep a stable order by device name so selecting an output never jumps it to the top
    std::stable_sort(out.begin(), out.end(), [](const AudioDeviceItem& a, const AudioDeviceItem& b) {
        return a.name < b.name;
    });
    return out;
}

bool AudioController::SetDefaultOutputDevice(const std::wstring& deviceId) {
    if (deviceId.empty()) return false;
    ScopedComInit com;

    Microsoft::WRL::ComPtr<IPolicyConfig> policy;
    HRESULT hr = CoCreateInstance(kClsidPolicyConfigClient, nullptr, CLSCTX_ALL,
                                  __uuidof(IPolicyConfig), reinterpret_cast<void**>(policy.GetAddressOf()));
    if (FAILED(hr) || !policy) {
        return false;
    }

    const HRESULT r1 = policy->SetDefaultEndpoint(deviceId.c_str(), eConsole);
    const HRESULT r2 = policy->SetDefaultEndpoint(deviceId.c_str(), eMultimedia);
    const HRESULT r3 = policy->SetDefaultEndpoint(deviceId.c_str(), eCommunications);
    return SUCCEEDED(r1) || SUCCEEDED(r2) || SUCCEEDED(r3);
}

std::vector<AudioSessionItem> AudioController::EnumerateAppSessions() {
    std::vector<AudioSessionItem> out;
    ScopedComInit com;

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf()))) || !enumerator) {
        return out;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf())) || !device) {
        return out;
    }

    Microsoft::WRL::ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) {
        return out;
    }

    Microsoft::WRL::ComPtr<IAudioSessionEnumerator> sessionEnum;
    if (FAILED(mgr->GetSessionEnumerator(sessionEnum.GetAddressOf())) || !sessionEnum) {
        return out;
    }

    int count = 0;
    sessionEnum->GetCount(&count);
    std::unordered_map<DWORD, size_t> seenPids;
    bool hasSysSounds = false;

    for (int i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(sessionEnum->GetSession(i, ctrl.GetAddressOf())) || !ctrl) continue;

        AudioSessionState state = AudioSessionStateExpired;
        if (FAILED(ctrl->GetState(&state)) || state == AudioSessionStateExpired) continue;

        Microsoft::WRL::ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

        const bool isSys = (ctrl2->IsSystemSoundsSession() == S_OK);
        DWORD pid = 0;
        ctrl2->GetProcessId(&pid);
        if (!isSys && pid == 0) continue;

        Microsoft::WRL::ComPtr<ISimpleAudioVolume> vol;
        if (FAILED(ctrl.As(&vol)) || !vol) continue;

        float level = 1.0f;
        BOOL muted = FALSE;
        vol->GetMasterVolume(&level);
        vol->GetMute(&muted);

        if (isSys) {
            if (hasSysSounds) continue;
            hasSysSounds = true;
        } else {
            auto it = seenPids.find(pid);
            if (it != seenPids.end()) {
                // Keep active session's values if a duplicate stream for the same PID exists
                if (state == AudioSessionStateActive) {
                    out[it->second].volume = std::clamp(level, 0.0f, 1.0f);
                    out[it->second].displayVolume = out[it->second].volume;
                    out[it->second].muted = (muted != FALSE);
                }
                continue;
            }
            seenPids[pid] = out.size();
        }

        const std::wstring exePath = isSys ? std::wstring() : ExePathFromPid(pid);
        LPWSTR dispName = nullptr;
        ctrl->GetDisplayName(&dispName);
        std::wstring friendly = CleanSessionDisplayName(dispName, pid, isSys, exePath);
        if (dispName) CoTaskMemFree(dispName);

        AudioSessionItem item;
        item.pid = pid;
        item.isSystemSounds = isSys;
        item.name = std::move(friendly);
        item.exePath = exePath;
        item.volume = std::clamp(level, 0.0f, 1.0f);
        item.displayVolume = item.volume;
        item.muted = (muted != FALSE);
        out.push_back(std::move(item));
    }

    // Put real apps first, System Sounds last
    std::stable_sort(out.begin(), out.end(), [](const AudioSessionItem& a, const AudioSessionItem& b) {
        if (a.isSystemSounds != b.isSystemSounds) return !a.isSystemSounds;
        return a.name < b.name;
    });
    return out;
}

bool AudioController::SetAppSessionVolume(DWORD pid, bool isSystemSounds, float directScalar, int stepDelta, bool toggleMute,
                                          float& outLevel, bool& outMuted) {
    ScopedComInit com;

    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                IID_PPV_ARGS(enumerator.GetAddressOf()))) || !enumerator) {
        return false;
    }

    Microsoft::WRL::ComPtr<IMMDevice> device;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, device.GetAddressOf())) || !device) {
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioSessionManager2> mgr;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(mgr.GetAddressOf()))) || !mgr) {
        return false;
    }

    Microsoft::WRL::ComPtr<IAudioSessionEnumerator> sessionEnum;
    if (FAILED(mgr->GetSessionEnumerator(sessionEnum.GetAddressOf())) || !sessionEnum) {
        return false;
    }

    int count = 0;
    sessionEnum->GetCount(&count);
    bool updated = false;
    bool targetMuteComputed = false;
    BOOL newMuteVal = FALSE;
    float newVolVal = 0.5f;

    for (int i = 0; i < count; ++i) {
        Microsoft::WRL::ComPtr<IAudioSessionControl> ctrl;
        if (FAILED(sessionEnum->GetSession(i, ctrl.GetAddressOf())) || !ctrl) continue;

        Microsoft::WRL::ComPtr<IAudioSessionControl2> ctrl2;
        if (FAILED(ctrl.As(&ctrl2)) || !ctrl2) continue;

        const bool isSys = (ctrl2->IsSystemSoundsSession() == S_OK);
        DWORD sPid = 0;
        ctrl2->GetProcessId(&sPid);
        if (isSystemSounds != isSys) continue;
        if (!isSystemSounds && sPid != pid) continue;

        Microsoft::WRL::ComPtr<ISimpleAudioVolume> vol;
        if (FAILED(ctrl.As(&vol)) || !vol) continue;

        if (!targetMuteComputed) {
            float cur = 1.0f;
            BOOL curMute = FALSE;
            vol->GetMasterVolume(&cur);
            vol->GetMute(&curMute);
            if (toggleMute) {
                newMuteVal = !curMute;
                newVolVal = cur;
            } else if (directScalar >= 0.0f) {
                newVolVal = std::clamp(directScalar, 0.0f, 1.0f);
                newMuteVal = (curMute && newVolVal > 0.0f) ? FALSE : curMute;
            } else if (stepDelta != 0) {
                newVolVal = std::clamp(cur + static_cast<float>(stepDelta) * 0.04f, 0.0f, 1.0f);
                newMuteVal = (curMute && stepDelta > 0 && newVolVal > 0.0f) ? FALSE : curMute;
            } else {
                newVolVal = cur;
                newMuteVal = curMute;
            }
            targetMuteComputed = true;
        }

        if (toggleMute) {
            vol->SetMute(newMuteVal, nullptr);
        } else {
            vol->SetMasterVolume(newVolVal, nullptr);
            vol->SetMute(newMuteVal, nullptr);
        }
        updated = true;
    }

    if (updated) {
        outLevel = newVolVal;
        outMuted = (newMuteVal != FALSE);
    }
    return updated;
}

} // namespace nsm
