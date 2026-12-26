#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace nsm {

struct AudioDeviceItem {
    std::wstring id;
    std::wstring name;
    bool isDefault = false;
};

struct AudioSessionItem {
    DWORD pid = 0;
    bool isSystemSounds = false;
    std::wstring name;
    std::wstring exePath;
    float volume = 1.0f;
    float displayVolume = 1.0f;
    bool muted = false;
};

class AudioController {
public:
    static bool AdjustMasterVolume(int stepDelta, bool toggleMute, float directScalar, float& outLevel, bool& outMuted);
    static std::vector<AudioDeviceItem> EnumerateOutputDevices();
    static bool SetDefaultOutputDevice(const std::wstring& deviceId);
    static std::vector<AudioSessionItem> EnumerateAppSessions();
    static bool SetAppSessionVolume(DWORD pid, bool isSystemSounds, float directScalar, int stepDelta, bool toggleMute,
                                    float& outLevel, bool& outMuted);
};

} // namespace nsm
