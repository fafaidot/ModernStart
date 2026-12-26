#include "shell/AppIndexer.h"

#include "common/Protocol.h"

#include <commoncontrols.h>
#include <d2d1_3.h>
#include <d2d1svg.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_set>

namespace nsm {

namespace {

std::wstring ToLower(const std::wstring& s) {
    std::wstring out = s;
    for (wchar_t& ch : out) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return out;
}

std::wstring Trim(const std::wstring& s) {
    size_t start = 0;
    while (start < s.size() && std::iswspace(s[start])) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::iswspace(s[end - 1])) {
        --end;
    }
    return s.substr(start, end - start);
}

bool IsWordBoundary(const std::wstring& text, size_t idx) {
    if (idx == 0) return true;
    const wchar_t prev = text[idx - 1];
    return prev == L' ' || prev == L'-' || prev == L'_' || prev == L'/' || prev == L'(' || prev == L'.';
}

bool IsUninstallOrClutter(const std::wstring& titleLower) {
    return titleLower.rfind(L"uninstall ", 0) == 0 ||
           titleLower.find(L" uninstall") != std::wstring::npos ||
           titleLower.rfind(L"readme", 0) == 0 ||
           titleLower.rfind(L"release notes", 0) == 0 ||
           titleLower.rfind(L"license", 0) == 0;
}

void CoalesceSpans(std::vector<MatchSpan>& spans) {
    if (spans.size() <= 1) return;
    std::sort(spans.begin(), spans.end(), [](const MatchSpan& a, const MatchSpan& b) {
        return a.start < b.start;
    });
    std::vector<MatchSpan> merged;
    merged.reserve(spans.size());
    merged.push_back(spans[0]);
    for (size_t i = 1; i < spans.size(); ++i) {
        MatchSpan& back = merged.back();
        if (spans[i].start <= back.start + back.length) {
            const uint32_t newEnd = std::max(back.start + back.length, spans[i].start + spans[i].length);
            back.length = newEnd - back.start;
        } else {
            merged.push_back(spans[i]);
        }
    }
    spans = std::move(merged);
}

struct SettingsDef {
    const wchar_t* title;
    const wchar_t* uri;
    const wchar_t* keywords;
    const wchar_t* args = nullptr;
    const wchar_t* category = L"Settings";
};

const SettingsDef kSettingsPages[] = {
    {L"Installed apps", L"ms-settings:appsfeatures", L"apps programs uninstall modify remove features"},
    {L"Default apps", L"ms-settings:defaultapps", L"browser mail file association open with"},
    {L"Startup apps", L"ms-settings:startupapps", L"boot login autostart launch"},
    {L"Optional features", L"ms-settings:optionalfeatures", L"features windows components"},
    {L"Apps for websites", L"ms-settings:appsforwebsites", L"links browser url"},
    {L"Offline maps", L"ms-settings:maps", L"location download"},
    {L"Video playback", L"ms-settings:videoplayback", L"hdr streaming"},

    {L"Windows Update", L"ms-settings:windowsupdate", L"patch upgrade check updates restart"},
    {L"Display", L"ms-settings:display", L"monitor resolution scale scaling brightness night light hdr refresh rate"},
    {L"Sound", L"ms-settings:sound", L"audio volume speaker headphones microphone output input"},
    {L"Notifications", L"ms-settings:notifications", L"alerts banners focus do not disturb"},
    {L"Focus", L"ms-settings:quiethours", L"do not disturb timer"},
    {L"Power & battery", L"ms-settings:powersleep", L"sleep screen timeout energy mode battery"},
    {L"Storage", L"ms-settings:storagesense", L"disk space cleanup drive"},
    {L"Multitasking", L"ms-settings:multitasking", L"snap windows virtual desktops alt tab"},
    {L"Activation", L"ms-settings:activation", L"license product key windows"},
    {L"Troubleshoot", L"ms-settings:troubleshoot", L"fix diagnostics repair"},
    {L"Recovery", L"ms-settings:recovery", L"reset pc advanced startup"},
    {L"Clipboard", L"ms-settings:clipboard", L"copy paste history sync"},
    {L"Remote Desktop", L"ms-settings:remotedesktop", L"rdp connect"},
    {L"About", L"ms-settings:about", L"system specs cpu ram device name windows version"},

    {L"Bluetooth & devices", L"ms-settings:bluetooth", L"wireless pair headset mouse keyboard"},
    {L"Printers & scanners", L"ms-settings:printers", L"print fax devices"},
    {L"Mouse", L"ms-settings:mousetouchpad", L"cursor pointer speed scroll wheel"},
    {L"Touchpad", L"ms-settings:devices-touchpad", L"trackpad gestures tap"},
    {L"Keyboard", L"ms-settings:typing", L"typing layout repeat"},
    {L"USB", L"ms-settings:usb", L"ports devices"},
    {L"AutoPlay", L"ms-settings:autoplay", L"usb dvd media"},

    {L"Network & internet", L"ms-settings:network-status", L"wifi ethernet connection status"},
    {L"Wi-Fi", L"ms-settings:network-wifi", L"wireless internet ssid"},
    {L"Ethernet", L"ms-settings:network-ethernet", L"lan wired cable"},
    {L"VPN", L"ms-settings:network-vpn", L"virtual private network"},
    {L"Proxy", L"ms-settings:network-proxy", L"http socks"},
    {L"Airplane mode", L"ms-settings:network-airplanemode", L"offline flight"},
    {L"Mobile hotspot", L"ms-settings:network-mobilehotspot", L"tether share wifi"},
    {L"Data usage", L"ms-settings:datausage", L"bandwidth traffic"},

    {L"Personalization", L"ms-settings:personalization", L"appearance theme dark mode look"},
    {L"Background", L"ms-settings:personalization-background", L"wallpaper desktop image"},
    {L"Colors", L"ms-settings:colors", L"dark mode light mode accent transparency"},
    {L"Themes", L"ms-settings:themes", L"icons cursor sound scheme"},
    {L"Lock screen", L"ms-settings:lockscreen", L"wallpaper widgets"},
    {L"Start", L"ms-settings:personalization-start", L"pins recommendations folders"},
    {L"Taskbar", L"ms-settings:taskbar", L"icons search alignment tray"},
    {L"Fonts", L"ms-settings:fonts", L"typeface install"},

    {L"Your info", L"ms-settings:yourinfo", L"account profile picture user"},
    {L"Email & accounts", L"ms-settings:emailandaccounts", L"microsoft account"},
    {L"Sign-in options", L"ms-settings:signinoptions", L"pin hello fingerprint password face"},
    {L"Windows backup", L"ms-settings:backup", L"sync restore onedrive"},

    {L"Date & time", L"ms-settings:dateandtime", L"clock timezone ntp"},
    {L"Language & region", L"ms-settings:regionlanguage", L"locale keyboard input"},
    {L"Speech", L"ms-settings:speech", L"voice recognition"},

    {L"Game Bar", L"ms-settings:gaming-gamebar", L"xbox controller overlay"},
    {L"Captures", L"ms-settings:gaming-gamedvr", L"screen recording screenshot"},
    {L"Game Mode", L"ms-settings:gaming-gamemode", L"fps performance"},

    {L"Text size", L"ms-settings:easeofaccess-display", L"accessibility font zoom"},
    {L"Visual effects", L"ms-settings:easeofaccess-visualeffects", L"transparency animations scrollbars"},
    {L"Magnifier", L"ms-settings:easeofaccess-magnifier", L"zoom accessibility"},
    {L"Color filters", L"ms-settings:easeofaccess-colorfilter", L"grayscale colorblind"},
    {L"Narrator", L"ms-settings:easeofaccess-narrator", L"screen reader"},
    {L"Captions", L"ms-settings:easeofaccess-closedcaptions", L"subtitles live captions"},

    {L"Windows Security", L"ms-settings:windowsdefender", L"antivirus defender firewall threat protection"},
    {L"Virus & threat protection", L"windowsdefender://threat", L"scan malware antivirus"},
    {L"Firewall & network protection", L"windowsdefender://network", L"firewall ports"},
    {L"Privacy & security", L"ms-settings:privacy", L"permissions camera mic location"},
    {L"For developers", L"ms-settings:developers", L"developer mode sudo terminal powershell"},
    {L"Location", L"ms-settings:privacy-location", L"gps maps"},
    {L"Camera", L"ms-settings:privacy-webcam", L"webcam permissions"},
    {L"Microphone", L"ms-settings:privacy-microphone", L"mic permissions voice"},
    {L"Find my device", L"ms-settings:findmydevice", L"track"},
    {L"Graphics settings", L"ms-settings:display-advancedgraphics", L"gpu hardware acceleration performance preference"},
    {L"App volume and device preferences", L"ms-settings:apps-volume", L"sound mixer audio output input per app"},
    {L"Storage Sense", L"ms-settings:storagesense", L"cleanup temporary files disk space"},
    {L"Apps & features", L"ms-settings:appsfeatures", L"installed apps programs uninstall"},

    // Classic Windows System Properties, Control Panel & Admin Tools
    {L"View advanced system settings", L"SystemPropertiesAdvanced.exe", L"advanced system settings environment variables performance virtual memory startup recovery", nullptr, L"System"},
    {L"Edit the system environment variables", L"rundll32.exe", L"environment variables path system user", L"sysdm.cpl,EditEnvironmentVariables", L"System"},
    {L"Edit environment variables for your account", L"rundll32.exe", L"environment variables user account path", L"sysdm.cpl,EditEnvironmentVariables", L"System"},
    {L"Adjust the appearance and performance of Windows", L"SystemPropertiesPerformance.exe", L"visual effects performance processor scheduling virtual memory animations", nullptr, L"System"},
    {L"Create a restore point", L"SystemPropertiesProtection.exe", L"system protection restore point backup", nullptr, L"System"},
    {L"System Properties", L"sysdm.cpl", L"computer name domain workgroup hardware remote desktop", nullptr, L"System"},
    {L"View network connections", L"ncpa.cpl", L"network connections adapters ethernet wifi adapter settings", nullptr, L"System"},
    {L"View network status and tasks", L"control.exe", L"network sharing center ethernet wifi", L"/name Microsoft.NetworkAndSharingCenter", L"System"},
    {L"Device Manager", L"devmgmt.msc", L"hardware drivers devices usb pci audio gpu", nullptr, L"System"},
    {L"Disk Management", L"diskmgmt.msc", L"partitions volumes drives format disk", nullptr, L"System"},
    {L"Create and format hard disk partitions", L"diskmgmt.msc", L"disk management partition format volume drive", nullptr, L"System"},
    {L"Computer Management", L"compmgmt.msc", L"admin tools disk services event viewer local users", nullptr, L"System"},
    {L"Services", L"services.msc", L"background services daemon start stop restart", nullptr, L"System"},
    {L"Event Viewer", L"eventvwr.msc", L"logs errors crash system application security", nullptr, L"System"},
    {L"Task Scheduler", L"taskschd.msc", L"scheduled tasks automation cron triggers", nullptr, L"System"},
    {L"Edit group policy", L"gpedit.msc", L"group policy local policy admin", nullptr, L"System"},
    {L"Local Security Policy", L"secpol.msc", L"security policy audit permissions", nullptr, L"System"},
    {L"Windows Defender Firewall with Advanced Security", L"wf.msc", L"firewall inbound outbound rules ports", nullptr, L"System"},
    {L"Resource Monitor", L"resmon.exe", L"cpu memory disk network monitor processes", nullptr, L"System"},
    {L"Performance Monitor", L"perfmon.exe", L"perfmon counters graphs telemetry", nullptr, L"System"},
    {L"System Information", L"msinfo32.exe", L"hardware bios motherboard specs os version", nullptr, L"System"},
    {L"System Configuration", L"msconfig.exe", L"boot safe mode startup services", nullptr, L"System"},
    {L"Registry Editor", L"regedit.exe", L"regedit registry keys hklm hkcu", nullptr, L"System"},
    {L"DirectX Diagnostic Tool", L"dxdiag.exe", L"gpu graphics sound directx diagnostics", nullptr, L"System"},
    {L"Turn Windows features on or off", L"OptionalFeatures.exe", L"windows features wsl hyper-v telnet .net sandbox", nullptr, L"System"},
    {L"Programs and Features", L"appwiz.cpl", L"uninstall programs remove apps add remove", nullptr, L"System"},
    {L"Power Options", L"powercfg.cpl", L"power plan sleep lid battery performance", nullptr, L"System"},
    {L"Edit power plan", L"powercfg.cpl", L"power options sleep display timeout", nullptr, L"System"},
    {L"Mouse Properties", L"main.cpl", L"cursor pointer speed double click", nullptr, L"System"},
    {L"Sound (Classic)", L"mmsys.cpl", L"playback recording devices audio volume", nullptr, L"System"},
    {L"Internet Options", L"inetcpl.cpl", L"proxy certificates security internet", nullptr, L"System"},
    {L"Region", L"intl.cpl", L"date format currency locale", nullptr, L"System"},
    {L"Date and Time (Classic)", L"timedate.cpl", L"clock timezone ntp", nullptr, L"System"},
    {L"User Accounts", L"netplwiz.exe", L"users passwords auto login", nullptr, L"System"},
    {L"Credential Manager", L"control.exe", L"passwords windows credentials vault", L"/name Microsoft.CredentialManager", L"System"},
    {L"Indexing Options", L"control.exe", L"windows search index locations", L"srchadmin.dll", L"System"},
    {L"Disk Cleanup", L"cleanmgr.exe", L"free space temp files cleanup", nullptr, L"System"},
    {L"Windows Memory Diagnostic", L"mdsched.exe", L"ram memory test", nullptr, L"System"},
    {L"ClearType Text Tuner", L"cttune.exe", L"adjust cleartype text fonts", nullptr, L"System"},
    {L"Color Management", L"colorcpl.exe", L"icc color profile monitor", nullptr, L"System"},
    {L"Defragment and Optimize Drives", L"dfrgui.exe", L"trim ssd defrag optimize", nullptr, L"System"},
    {L"Control Panel", L"control.exe", L"classic settings system admin", nullptr, L"System"},
};

} // namespace

AppIndexer::AppIndexer() {
    wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

AppIndexer::~AppIndexer() {
    Stop();
    if (wakeEvent_) {
        CloseHandle(wakeEvent_);
        wakeEvent_ = nullptr;
    }
}

void AppIndexer::Start(HWND notifyHwnd) {
    Stop();
    stopping_ = false;
    notifyHwnd_ = notifyHwnd;
    if (wakeEvent_) {
        ResetEvent(wakeEvent_);
    }
    indexThread_ = std::thread(&AppIndexer::IndexThreadProc, this);
    iconThread_ = std::thread(&AppIndexer::IconThreadProc, this);
}

void AppIndexer::Stop() {
    stopping_ = true;
    if (wakeEvent_) {
        SetEvent(wakeEvent_);
    }
    iconQueueCv_.notify_all();
    if (indexThread_.joinable()) {
        indexThread_.join();
    }
    if (iconThread_.joinable()) {
        iconThread_.join();
    }
}

void AppIndexer::RefreshIndexAsync() {
    refreshRequested_ = true;
    if (wakeEvent_) {
        SetEvent(wakeEvent_);
    }
}

void AppIndexer::BuildIndexSync() {
    std::vector<std::shared_ptr<AppEntry>> fresh;
    uint32_t nextId = 1;
    LoadAppsFolder(fresh, nextId);
    LoadSettingsCatalog(fresh, nextId);
    LoadUserFiles(fresh, nextId);
    LoadUsageCounts(fresh);
    LoadPinnedApps(fresh);
    LoadCustomIcons(fresh);

    // Carry over already-extracted icons for unchanged entries so live re-indexing never flickers.
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        if (!entries_.empty()) {
            struct PrevIcons {
                const IconBitmapData* stdIcon = nullptr;
                const IconBitmapData* hiResIcon = nullptr;
            };
            std::unordered_map<std::wstring, PrevIcons> prevIcons;
            prevIcons.reserve(entries_.size());
            for (const auto& oldE : entries_) {
                if (!oldE || oldE->parsingName.empty()) continue;
                const bool hasStd = oldE->icon.attempted && oldE->icon.valid;
                const bool hasHi = oldE->hiResIcon.attempted && oldE->hiResIcon.valid;
                if (hasStd || hasHi) {
                    const std::wstring key = oldE->parsingName + L"|" + oldE->customIconPath;
                    prevIcons[key] = PrevIcons{
                        hasStd ? &oldE->icon : nullptr,
                        hasHi ? &oldE->hiResIcon : nullptr,
                    };
                }
            }
            for (auto& newE : fresh) {
                if (newE && !newE->parsingName.empty()) {
                    const std::wstring key = newE->parsingName + L"|" + newE->customIconPath;
                    auto it = prevIcons.find(key);
                    if (it != prevIcons.end()) {
                        if (it->second.stdIcon) {
                            newE->icon = *it->second.stdIcon;
                            // Re-extract quietly in background so if an app's icon changed on disk
                            // it updates seamlessly without flashing blank during re-index.
                            newE->iconRefreshPending = true;
                        }
                        if (it->second.hiResIcon) {
                            newE->hiResIcon = *it->second.hiResIcon;
                            newE->hiResIconRefreshPending = true;
                        }
                    }
                }
            }
        }
    }

    std::unordered_map<uint32_t, size_t> idMap;
    idMap.reserve(fresh.size());
    for (size_t i = 0; i < fresh.size(); ++i) {
        idMap[fresh[i]->id] = i;
    }

    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        entries_ = std::move(fresh);
        idToIndex_ = std::move(idMap);
    }
    lastIndexTick_.store(GetTickCount64());
    iconQueueDirty_ = true;
    iconQueueCv_.notify_all();
}

void AppIndexer::IndexThreadProc() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    BuildIndexSync();
    if (notifyHwnd_ && IsWindow(notifyHwnd_)) {
        PostMessageW(notifyHwnd_, WM_APP_INDEX_READY, 0, 0);
    }

    // Watch Start Menu Programs + Desktop + Downloads so newly installed or downloaded apps
    // appear automatically without reloading the hook.
    struct WatchSpec {
        KNOWNFOLDERID folderId;
        BOOL subtree;
    };
    const WatchSpec kWatchSpecs[] = {
        {FOLDERID_CommonPrograms, TRUE},
        {FOLDERID_Programs, TRUE},
        {FOLDERID_Desktop, FALSE},
        {FOLDERID_Downloads, FALSE},
    };
    std::vector<HANDLE> dirWatches;
    for (const auto& spec : kWatchSpecs) {
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(spec.folderId, KF_FLAG_DEFAULT, nullptr, &path)) && path) {
            HANDLE h = FindFirstChangeNotificationW(
                path, spec.subtree,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (h != INVALID_HANDLE_VALUE && h != nullptr) {
                dirWatches.push_back(h);
            }
            CoTaskMemFree(path);
        }
    }

    std::vector<HANDLE> waitHandles;
    if (wakeEvent_) waitHandles.push_back(wakeEvent_);
    for (HANDLE h : dirWatches) waitHandles.push_back(h);

    while (!stopping_) {
        if (waitHandles.empty()) {
            Sleep(250);
            continue;
        }
        const DWORD waitRes = WaitForMultipleObjects(
            static_cast<DWORD>(waitHandles.size()),
            waitHandles.data(),
            FALSE,
            60000);
        if (stopping_) break;

        bool shouldRebuild = refreshRequested_.exchange(false);
        const DWORD dirStartIdx = wakeEvent_ ? 1U : 0U;
        if (waitRes >= WAIT_OBJECT_0 + dirStartIdx &&
            waitRes < WAIT_OBJECT_0 + static_cast<DWORD>(waitHandles.size())) {
            const size_t idx = static_cast<size_t>(waitRes - WAIT_OBJECT_0);
            FindNextChangeNotification(waitHandles[idx]);
            // Coalesce installer bursts (~750ms debounce) while still waking immediately on Stop().
            if (wakeEvent_) {
                WaitForSingleObject(wakeEvent_, 750);
            } else {
                Sleep(750);
            }
            if (stopping_) break;
            for (HANDLE h : dirWatches) {
                while (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) {
                    FindNextChangeNotification(h);
                }
            }
            refreshRequested_.store(false);
            shouldRebuild = true;
        }

        if (shouldRebuild && !stopping_) {
            BuildIndexSync();
            if (notifyHwnd_ && IsWindow(notifyHwnd_)) {
                PostMessageW(notifyHwnd_, WM_APP_INDEX_READY, 0, 0);
            }
        }
    }

    for (HANDLE h : dirWatches) {
        FindCloseChangeNotification(h);
    }

    if (SUCCEEDED(hr)) {
        CoUninitialize();
    }
}

void AppIndexer::IconThreadProc() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    size_t warmupCursor = 0;
    while (!stopping_) {
        uint32_t targetId = 0;
        bool isPriority = false;
        bool isHiRes = false;

        {
            std::unique_lock<std::mutex> lock(iconQueueMutex_);
            if (iconQueueDirty_.exchange(false)) {
                warmupCursor = 0;
            }
            if (!priorityHiResIconQueue_.empty()) {
                targetId = priorityHiResIconQueue_.front();
                priorityHiResIconQueue_.pop_front();
                isPriority = true;
                isHiRes = true;
            } else if (!priorityIconQueue_.empty()) {
                targetId = priorityIconQueue_.front();
                priorityIconQueue_.pop_front();
                isPriority = true;
            }
        }

        std::shared_ptr<AppEntry> entry;
        if (isPriority) {
            std::lock_guard<std::mutex> lock(dataMutex_);
            auto it = idToIndex_.find(targetId);
            if (it != idToIndex_.end()) {
                entry = entries_[it->second];
            }
        } else {
            std::lock_guard<std::mutex> lock(dataMutex_);
            while (warmupCursor < entries_.size()) {
                auto candidate = entries_[warmupCursor++];
                if (candidate->kind == EntryKind::App &&
                    (!candidate->icon.attempted || candidate->iconRefreshPending)) {
                    entry = candidate;
                    break;
                }
            }
        }

        if (!entry) {
            std::unique_lock<std::mutex> lock(iconQueueMutex_);
            iconQueueCv_.wait_for(lock, std::chrono::milliseconds(400), [this]() {
                return stopping_.load() ||
                       !priorityHiResIconQueue_.empty() ||
                       !priorityIconQueue_.empty() ||
                       iconQueueDirty_.load();
            });
            continue;
        }

        bool needsExtract = false;
        bool wasRefresh = false;
        {
            std::lock_guard<std::mutex> lock(dataMutex_);
            if (isHiRes) {
                needsExtract = (entry->kind != EntryKind::Settings) &&
                               (!entry->hiResIcon.attempted || entry->hiResIconRefreshPending);
                wasRefresh = entry->hiResIconRefreshPending;
            } else {
                needsExtract = (entry->kind != EntryKind::Settings) &&
                               (!entry->icon.attempted || entry->iconRefreshPending);
                wasRefresh = entry->iconRefreshPending;
            }
        }

        if (needsExtract) {
            IconBitmapData loaded;
            loaded.attempted = true;
            loaded.valid = ExtractIconForEntry(*entry, loaded, isHiRes ? 256 : 72);

            bool pixelsChanged = false;
            {
                std::lock_guard<std::mutex> lock(dataMutex_);
                IconBitmapData& dst = isHiRes ? entry->hiResIcon : entry->icon;
                if (!wasRefresh || !dst.valid) {
                    dst = std::move(loaded);
                    pixelsChanged = dst.valid;
                } else if (loaded.valid &&
                           (loaded.width != dst.width ||
                            loaded.height != dst.height ||
                            loaded.bgraPremul != dst.bgraPremul)) {
                    dst = std::move(loaded);
                    pixelsChanged = true;
                }
                if (isHiRes) {
                    entry->hiResIconRefreshPending = false;
                } else {
                    entry->iconRefreshPending = false;
                }
            }

            if ((isPriority || pixelsChanged) && notifyHwnd_ && IsWindow(notifyHwnd_)) {
                PostMessageW(notifyHwnd_, WM_APP_ICON_READY, static_cast<WPARAM>(entry->id), 0);
            }
        }
    }

    if (SUCCEEDED(hr)) {
        CoUninitialize();
    }
}

void AppIndexer::LoadSettingsCatalog(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId) {
    for (const auto& def : kSettingsPages) {
        auto e = std::make_shared<AppEntry>();
        e->id = nextId++;
        e->kind = EntryKind::Settings;
        e->title = def.title;
        e->titleLower = ToLower(e->title);
        e->categoryLabel = (def.category && def.category[0] != L'\0') ? def.category : L"Settings";
        e->keywordsLower = ToLower(def.keywords);
        e->targetUri = def.uri;
        if (def.args) {
            e->targetArgs = def.args;
        }
        e->parsingName = def.args ? (std::wstring(def.uri) + L" " + def.args) : def.uri;
        out.push_back(std::move(e));
    }
}

void AppIndexer::LoadAppsFolder(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId) {
    IShellItem* appsFolderRaw = nullptr;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&appsFolderRaw))) || !appsFolderRaw) {
        return;
    }

    IEnumShellItems* enumItems = nullptr;
    if (FAILED(appsFolderRaw->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&enumItems))) || !enumItems) {
        appsFolderRaw->Release();
        return;
    }

    std::unordered_set<std::wstring> seenKeys;
    IShellItem* item = nullptr;
    ULONG fetched = 0;
    while (enumItems->Next(1, &item, &fetched) == S_OK && fetched == 1) {
        PWSTR nameStr = nullptr;
        PWSTR parseStr = nullptr;
        const HRESULT hrName = item->GetDisplayName(SIGDN_NORMALDISPLAY, &nameStr);
        const HRESULT hrParse = item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parseStr);

        if (SUCCEEDED(hrName) && nameStr && nameStr[0] != L'\0') {
            std::wstring title = Trim(nameStr);
            std::wstring titleLower = ToLower(title);
            std::wstring parse = (SUCCEEDED(hrParse) && parseStr) ? parseStr : L"";
            std::wstring dedupKey = titleLower + L"|" + ToLower(parse);

            if (!title.empty() && seenKeys.insert(dedupKey).second) {
                PIDLIST_ABSOLUTE rawPidl = nullptr;
                if (SUCCEEDED(SHGetIDListFromObject(item, reinterpret_cast<PIDLIST_ABSOLUTE*>(&rawPidl))) && rawPidl) {
                    auto e = std::make_shared<AppEntry>();
                    e->id = nextId++;
                    e->kind = EntryKind::App;
                    e->title = std::move(title);
                    e->titleLower = std::move(titleLower);
                    e->categoryLabel = L"App";
                    e->parsingName = std::move(parse);
                    e->keywordsLower = ToLower(e->parsingName);
                    e->pidl = std::make_shared<PidlHolder>(rawPidl);
                    e->demoted = IsUninstallOrClutter(e->titleLower);
                    out.push_back(std::move(e));
                }
            }
        }

        if (nameStr) CoTaskMemFree(nameStr);
        if (parseStr) CoTaskMemFree(parseStr);
        item->Release();
        item = nullptr;
    }

    enumItems->Release();
    appsFolderRaw->Release();
}

void AppIndexer::LoadUsageCounts(std::vector<std::shared_ptr<AppEntry>>& entries) {
    HKEY hKey = nullptr;
    std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Usage";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }

    for (auto& e : entries) {
        const std::wstring& keyName = !e->parsingName.empty() ? e->parsingName : e->titleLower;
        DWORD count = 0;
        DWORD size = sizeof(count);
        if (RegQueryValueExW(hKey, keyName.c_str(), nullptr, nullptr, reinterpret_cast<LPBYTE>(&count), &size) == ERROR_SUCCESS) {
            e->usageCount = count;
        }
    }
    RegCloseKey(hKey);
}

void AppIndexer::LoadUserFiles(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId) {
    struct FolderSpec {
        KNOWNFOLDERID id;
        const wchar_t* label;
    };
    const FolderSpec roots[] = {
        {FOLDERID_Desktop, L"Desktop"},
        {FOLDERID_Downloads, L"Downloads"},
        {FOLDERID_Documents, L"Documents"},
        {FOLDERID_Pictures, L"Pictures"},
        {FOLDERID_Music, L"Music"},
    };

    constexpr size_t kMaxIndexedFiles = 400;
    size_t added = 0;
    std::unordered_set<std::wstring> seenPaths;

    auto scanDir = [&](auto&& self, const std::wstring& dir, const wchar_t* rootLabel, int depth) -> void {
        if (added >= kMaxIndexedFiles || depth > 1) return;

        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = dir + L"\\*";
        HANDLE hFind = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (hFind == INVALID_HANDLE_VALUE) return;

        do {
            if (added >= kMaxIndexedFiles) break;
            if (fd.cFileName[0] == L'.') continue;
            if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_TEMPORARY)) != 0) continue;

            const std::wstring name = fd.cFileName;
            const std::wstring nameLower = ToLower(name);
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

            if (isDir) {
                if (nameLower == L"node_modules" || nameLower == L".git" || nameLower == L"__pycache__" || nameLower == L"build") {
                    continue;
                }
            } else {
                // Skip desktop.ini, temp files, and .lnk (already in AppsFolder)
                if (nameLower == L"desktop.ini" || nameLower == L"thumbs.db") continue;
                if (nameLower.size() > 4) {
                    const std::wstring ext = nameLower.substr(nameLower.size() - 4);
                    if (ext == L".tmp" || ext == L".lnk" || ext == L".ini") continue;
                }
            }

            const std::wstring fullPath = dir + L"\\" + name;
            const std::wstring fullLower = ToLower(fullPath);
            if (!seenPaths.insert(fullLower).second) continue;

            auto e = std::make_shared<AppEntry>();
            e->id = nextId++;
            e->kind = isDir ? EntryKind::Folder : EntryKind::File;
            e->title = name;
            e->titleLower = nameLower;
            e->categoryLabel = isDir ? (std::wstring(L"Folder · ") + rootLabel) : rootLabel;
            e->keywordsLower = ToLower(rootLabel) + L" " + (isDir ? L"folder directory" : L"file");
            e->parsingName = fullPath;
            if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(fullPath.c_str())) {
                e->pidl = std::make_shared<PidlHolder>(pidl);
            }
            out.push_back(std::move(e));
            ++added;

            if (isDir && depth < 1) {
                self(self, fullPath, rootLabel, depth + 1);
            }
        } while (FindNextFileW(hFind, &fd));

        FindClose(hFind);
    };

    for (const auto& root : roots) {
        if (added >= kMaxIndexedFiles) break;
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(root.id, KF_FLAG_DEFAULT, nullptr, &path)) && path) {
            scanDir(scanDir, path, root.label, 0);
            CoTaskMemFree(path);
        }
    }
}

void AppIndexer::LoadPinnedApps(std::vector<std::shared_ptr<AppEntry>>& entries) {
    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Pinned";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }

    for (auto& e : entries) {
        if (e->kind != EntryKind::App) continue;
        const std::wstring& keyName = !e->parsingName.empty() ? e->parsingName : e->titleLower;
        DWORD val = 0;
        DWORD size = sizeof(val);
        if (RegQueryValueExW(hKey, keyName.c_str(), nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &size) == ERROR_SUCCESS && val != 0) {
            e->pinned = true;
            e->pinOrder = val;
        }
    }
    RegCloseKey(hKey);
}

void AppIndexer::LoadCustomIcons(std::vector<std::shared_ptr<AppEntry>>& entries) {
    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\CustomIcons";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }

    for (auto& e : entries) {
        if (e->kind != EntryKind::App) continue;
        const std::wstring& keyName = !e->parsingName.empty() ? e->parsingName : e->titleLower;
        wchar_t pathBuf[MAX_PATH * 2]{};
        DWORD bytes = sizeof(pathBuf);
        DWORD type = 0;
        if (RegQueryValueExW(hKey, keyName.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(pathBuf), &bytes) == ERROR_SUCCESS &&
            type == REG_SZ && pathBuf[0] != L'\0') {
            e->customIconPath = pathBuf;
        }
    }
    RegCloseKey(hKey);
}

std::vector<SearchHit> AppIndexer::GetAppsByRegistrySubkey(const wchar_t* subkeyName, size_t maxCount) const {
    std::vector<SearchHit> result;
    if (!subkeyName || subkeyName[0] == L'\0' || maxCount == 0) return result;

    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\" + subkeyName;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return result;
    }

    struct OrderedHit {
        uint32_t order;
        SearchHit hit;
    };
    std::vector<OrderedHit> matched;

    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        for (const auto& e : entries_) {
            if (e->kind != EntryKind::App) continue;
            const std::wstring& keyName = !e->parsingName.empty() ? e->parsingName : e->titleLower;
            DWORD val = 0;
            DWORD size = sizeof(val);
            if (RegQueryValueExW(hKey, keyName.c_str(), nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &size) == ERROR_SUCCESS &&
                val != 0) {
                SearchHit h{};
                h.entryId = e->id;
                h.kind = e->kind;
                h.title = e->title;
                h.categoryLabel = e->categoryLabel;
                matched.push_back({val, std::move(h)});
            }
        }
    }
    RegCloseKey(hKey);

    std::sort(matched.begin(), matched.end(), [](const OrderedHit& a, const OrderedHit& b) {
        if (a.order != b.order) return a.order < b.order;
        return a.hit.title < b.hit.title;
    });

    const size_t n = std::min(matched.size(), maxCount);
    result.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        result.push_back(std::move(matched[i].hit));
    }
    return result;
}

bool AppIndexer::ReloadPinnedFromRegistry() {
    std::lock_guard<std::mutex> lock(dataMutex_);
    std::vector<std::wstring> prevIcons;
    prevIcons.reserve(entries_.size());
    for (auto& e : entries_) {
        prevIcons.push_back(e->customIconPath);
        e->pinned = false;
        e->pinOrder = 0;
        e->customIconPath.clear();
    }
    LoadPinnedApps(entries_);
    LoadCustomIcons(entries_);

    bool anyIconChanged = false;
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i]->customIconPath != prevIcons[i]) {
            entries_[i]->icon = IconBitmapData{};
            entries_[i]->iconRefreshPending = false;
            entries_[i]->hiResIcon = IconBitmapData{};
            entries_[i]->hiResIconRefreshPending = false;
            anyIconChanged = true;
        }
    }
    return anyIconChanged;
}

bool AppIndexer::IsPinned(uint32_t entryId) const {
    std::lock_guard<std::mutex> lock(dataMutex_);
    auto it = idToIndex_.find(entryId);
    if (it == idToIndex_.end()) return false;
    return entries_[it->second]->pinned;
}

bool AppIndexer::TogglePin(uint32_t entryId) {
    std::wstring keyName;
    bool newPinned = false;
    DWORD newOrder = 1;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        auto& e = entries_[it->second];
        if (e->kind != EntryKind::App) return false;
        e->pinned = !e->pinned;
        newPinned = e->pinned;
        if (newPinned) {
            uint32_t maxOrder = 0;
            for (const auto& item : entries_) {
                if (item->pinned && item.get() != e.get() && item->pinOrder > maxOrder) {
                    maxOrder = item->pinOrder;
                }
            }
            e->pinOrder = maxOrder + 1;
            newOrder = e->pinOrder;
        } else {
            e->pinOrder = 0;
        }
        keyName = !e->parsingName.empty() ? e->parsingName : e->titleLower;
    }

    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Pinned";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        if (newPinned) {
            RegSetValueExW(hKey, keyName.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&newOrder), sizeof(newOrder));
        } else {
            RegDeleteValueW(hKey, keyName.c_str());
        }
        RegCloseKey(hKey);
    }
    return newPinned;
}

std::vector<SearchHit> AppIndexer::GetPinnedOrFrequentApps(size_t maxCount) const {
    std::vector<std::shared_ptr<AppEntry>> apps;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        apps.reserve(entries_.size());
        for (const auto& e : entries_) {
            if (e->kind == EntryKind::App && !e->demoted) {
                apps.push_back(e);
            }
        }
    }

    auto fallbackPriority = [](const std::wstring& lower) -> int {
        if (lower == L"file explorer") return 60;
        if (lower == L"settings") return 55;
        if (lower == L"terminal" || lower == L"windows terminal") return 50;
        if (lower == L"notepad") return 45;
        if (lower.find(L"brave") != std::wstring::npos || lower.find(L"chrome") != std::wstring::npos ||
            lower.find(L"firefox") != std::wstring::npos || lower.find(L"edge") != std::wstring::npos) return 58;
        if (lower == L"task manager" || lower == L"calculator" || lower == L"paint" || lower == L"snipping tool") return 40;
        return 0;
    };

    std::stable_sort(apps.begin(), apps.end(), [&](const auto& a, const auto& b) {
        if (a->pinned != b->pinned) return a->pinned > b->pinned;
        if (a->pinned && b->pinned && a->pinOrder != b->pinOrder) return a->pinOrder < b->pinOrder;
        if (a->usageCount != b->usageCount) return a->usageCount > b->usageCount;
        const int pa = fallbackPriority(a->titleLower);
        const int pb = fallbackPriority(b->titleLower);
        if (pa != pb) return pa > pb;
        return a->title < b->title;
    });

    std::vector<SearchHit> out;
    const size_t n = std::min(maxCount, apps.size());
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        SearchHit h;
        h.entryId = apps[i]->id;
        h.kind = apps[i]->kind;
        h.title = apps[i]->title;
        h.categoryLabel = apps[i]->pinned ? L"Pinned" : L"App";
        out.push_back(std::move(h));
    }
    return out;
}

void AppIndexer::IncrementUsageCount(const std::wstring& key) {
    if (key.empty()) return;
    HKEY hKey = nullptr;
    std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Usage";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD count = 0;
        DWORD size = sizeof(count);
        RegQueryValueExW(hKey, key.c_str(), nullptr, nullptr, reinterpret_cast<LPBYTE>(&count), &size);
        count += 1;
        RegSetValueExW(hKey, key.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&count), sizeof(count));
        RegCloseKey(hKey);
    }
}

namespace {

bool HasSvgExtension(const std::wstring& filePath) {
    if (filePath.size() < 4) return false;
    const std::wstring ext = ToLower(filePath.substr(filePath.size() - 4));
    return ext == L".svg";
}

bool TryDecodeCustomSvgD2d(const std::wstring& filePath, UINT targetSize, IconBitmapData& outIcon) {
    if (targetSize == 0) return false;

    Microsoft::WRL::ComPtr<IStream> stream;
    if (FAILED(SHCreateStreamOnFileEx(filePath.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE,
                                      0, FALSE, nullptr, &stream)) || !stream) {
        return false;
    }

    D2D1_FACTORY_OPTIONS factoryOpts{};
    Microsoft::WRL::ComPtr<ID2D1Factory6> d2dFactory;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory6),
                                 &factoryOpts, reinterpret_cast<void**>(d2dFactory.GetAddressOf()))) || !d2dFactory) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                                 D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 &d3dDevice, nullptr, nullptr)) || !d3dDevice) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice.As(&dxgiDevice)) || !dxgiDevice) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID2D1Device5> d2dDevice;
    if (FAILED(d2dFactory->CreateDevice(dxgiDevice.Get(), &d2dDevice)) || !d2dDevice) {
        return false;
    }

    Microsoft::WRL::ComPtr<ID2D1DeviceContext5> d2dCtx;
    if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2dCtx)) || !d2dCtx) {
        return false;
    }

    const float dim = static_cast<float>(targetSize);
    Microsoft::WRL::ComPtr<ID2D1SvgDocument> svgDoc;
    if (FAILED(d2dCtx->CreateSvgDocument(stream.Get(), D2D1::SizeF(dim, dim), &svgDoc)) || !svgDoc) {
        return false;
    }

    // Normalize root <svg> sizing so icons of any intrinsic size (16px, 24px, 512px, or viewBox-only)
    // scale cleanly, centered, and aspect-ratio-preserved into the target canvas.
    Microsoft::WRL::ComPtr<ID2D1SvgElement> root;
    svgDoc->GetRoot(&root);
    if (root) {
        D2D1_SVG_VIEWBOX vb{};
        const bool hasViewBox = root->IsAttributeSpecified(L"viewBox") &&
            SUCCEEDED(root->GetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &vb, sizeof(vb))) &&
            vb.width > 0.0f && vb.height > 0.0f;

        if (!hasViewBox) {
            D2D1_SVG_LENGTH wLen{};
            D2D1_SVG_LENGTH hLen{};
            const bool hasW = root->IsAttributeSpecified(L"width") &&
                SUCCEEDED(root->GetAttributeValue(L"width", &wLen)) &&
                wLen.units != D2D1_SVG_LENGTH_UNITS_PERCENTAGE && wLen.value > 0.0f;
            const bool hasH = root->IsAttributeSpecified(L"height") &&
                SUCCEEDED(root->GetAttributeValue(L"height", &hLen)) &&
                hLen.units != D2D1_SVG_LENGTH_UNITS_PERCENTAGE && hLen.value > 0.0f;
            if (hasW && hasH) {
                D2D1_SVG_VIEWBOX synth{0.0f, 0.0f, wLen.value, hLen.value};
                root->SetAttributeValue(L"viewBox", D2D1_SVG_ATTRIBUTE_POD_TYPE_VIEWBOX, &synth, sizeof(synth));
            }
        }

        if (root->IsAttributeSpecified(L"width")) {
            root->RemoveAttribute(L"width");
        }
        if (root->IsAttributeSpecified(L"height")) {
            root->RemoveAttribute(L"height");
        }
        D2D1_SVG_PRESERVE_ASPECT_RATIO par{};
        par.defer = FALSE;
        par.align = D2D1_SVG_ASPECT_ALIGN_X_MID_Y_MID;
        par.meetOrSlice = D2D1_SVG_ASPECT_SCALING_MEET;
        root->SetAttributeValue(L"preserveAspectRatio", D2D1_SVG_ATTRIBUTE_POD_TYPE_PRESERVE_ASPECT_RATIO, &par, sizeof(par));
    }
    svgDoc->SetViewportSize(D2D1::SizeF(dim, dim));

    const D2D1_BITMAP_PROPERTIES1 targetProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBmp;
    if (FAILED(d2dCtx->CreateBitmap(D2D1::SizeU(targetSize, targetSize), nullptr, 0, &targetProps, &targetBmp)) || !targetBmp) {
        return false;
    }

    d2dCtx->SetTarget(targetBmp.Get());
    d2dCtx->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    d2dCtx->BeginDraw();
    d2dCtx->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    d2dCtx->DrawSvgDocument(svgDoc.Get());
    const HRESULT drawHr = d2dCtx->EndDraw();
    d2dCtx->SetTarget(nullptr);
    if (FAILED(drawHr)) {
        return false;
    }

    const D2D1_BITMAP_PROPERTIES1 stagingProps = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> stagingBmp;
    if (FAILED(d2dCtx->CreateBitmap(D2D1::SizeU(targetSize, targetSize), nullptr, 0, &stagingProps, &stagingBmp)) || !stagingBmp) {
        return false;
    }
    if (FAILED(stagingBmp->CopyFromBitmap(nullptr, targetBmp.Get(), nullptr))) {
        return false;
    }

    D2D1_MAPPED_RECT mapped{};
    if (FAILED(stagingBmp->Map(D2D1_MAP_OPTIONS_READ, &mapped)) || !mapped.bits) {
        return false;
    }

    std::vector<uint8_t> pixels(static_cast<size_t>(targetSize) * static_cast<size_t>(targetSize) * 4);
    const size_t rowBytes = static_cast<size_t>(targetSize) * 4;
    for (UINT y = 0; y < targetSize; ++y) {
        memcpy(&pixels[static_cast<size_t>(y) * rowBytes],
               mapped.bits + static_cast<size_t>(y) * mapped.pitch,
               rowBytes);
    }
    stagingBmp->Unmap();

    outIcon.width = static_cast<int>(targetSize);
    outIcon.height = static_cast<int>(targetSize);
    outIcon.bgraPremul = std::move(pixels);
    return true;
}

bool TryDecodeCustomImageWic(const std::wstring& filePath, UINT targetSize, IconBitmapData& outIcon) {
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(filePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
        return false;
    }

    // For multi-frame icon files (.ico), pick the highest-resolution frame.
    UINT frameCount = 1;
    decoder->GetFrameCount(&frameCount);
    if (frameCount == 0) return false;

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> bestFrame;
    UINT bestW = 0;
    UINT bestH = 0;
    uint64_t bestArea = 0;
    for (UINT i = 0; i < frameCount; ++i) {
        Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> cand;
        if (FAILED(decoder->GetFrame(i, &cand)) || !cand) continue;
        UINT w = 0;
        UINT h = 0;
        if (FAILED(cand->GetSize(&w, &h)) || w == 0 || h == 0) continue;
        const uint64_t area = static_cast<uint64_t>(w) * static_cast<uint64_t>(h);
        if (!bestFrame || area > bestArea) {
            bestFrame = cand;
            bestW = w;
            bestH = h;
            bestArea = area;
        }
    }
    if (!bestFrame || bestW == 0 || bestH == 0) return false;

    const UINT maxDim = std::max(bestW, bestH);
    const bool needsScale = (maxDim > targetSize);
    const UINT canvasSize = needsScale ? targetSize : maxDim;
    UINT dstW = bestW;
    UINT dstH = bestH;
    Microsoft::WRL::ComPtr<IWICBitmapSource> source = bestFrame;

    if (needsScale) {
        const double scale = std::min(static_cast<double>(targetSize) / bestW, static_cast<double>(targetSize) / bestH);
        dstW = std::max(1U, static_cast<UINT>(std::lround(bestW * scale)));
        dstH = std::max(1U, static_cast<UINT>(std::lround(bestH * scale)));

        Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(wic->CreateBitmapScaler(&scaler)) || !scaler) return false;
        if (FAILED(scaler->Initialize(bestFrame.Get(), dstW, dstH, WICBitmapInterpolationModeHighQualityCubic))) {
            return false;
        }
        source = scaler;
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) || !converter) return false;
    if (FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    std::vector<uint8_t> scaled(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4);
    if (FAILED(converter->CopyPixels(nullptr, dstW * 4, static_cast<UINT>(scaled.size()), scaled.data()))) {
        return false;
    }

    // Clamp premultiplied channels <= alpha to eliminate any bicubic ringing on transparent edges.
    if (needsScale) {
        for (size_t i = 0; i < scaled.size(); i += 4) {
            const uint8_t a = scaled[i + 3];
            if (scaled[i + 0] > a) scaled[i + 0] = a;
            if (scaled[i + 1] > a) scaled[i + 1] = a;
            if (scaled[i + 2] > a) scaled[i + 2] = a;
        }
    }

    if (dstW == canvasSize && dstH == canvasSize) {
        outIcon.width = static_cast<int>(canvasSize);
        outIcon.height = static_cast<int>(canvasSize);
        outIcon.bgraPremul = std::move(scaled);
        return true;
    }

    // Center inside a clean square premultiplied BGRA canvas
    std::vector<uint8_t> canvas(static_cast<size_t>(canvasSize) * static_cast<size_t>(canvasSize) * 4, 0);
    const UINT offX = (canvasSize - dstW) / 2;
    const UINT offY = (canvasSize - dstH) / 2;
    for (UINT row = 0; row < dstH; ++row) {
        memcpy(&canvas[(static_cast<size_t>(offY + row) * canvasSize + offX) * 4],
               &scaled[static_cast<size_t>(row) * dstW * 4],
               static_cast<size_t>(dstW) * 4);
    }

    outIcon.width = static_cast<int>(canvasSize);
    outIcon.height = static_cast<int>(canvasSize);
    outIcon.bgraPremul = std::move(canvas);
    return true;
}

} // namespace

bool AppIndexer::ExtractIconForEntry(const AppEntry& entry, IconBitmapData& outIcon, int targetSizePx) const {
    const int clampedSize = std::clamp(targetSizePx, 16, 512);
    IShellItem* item = nullptr;
    if (!entry.customIconPath.empty()) {
        if (HasSvgExtension(entry.customIconPath) &&
            TryDecodeCustomSvgD2d(entry.customIconPath, static_cast<UINT>(clampedSize), outIcon)) {
            return true;
        }
        if (TryDecodeCustomImageWic(entry.customIconPath, static_cast<UINT>(clampedSize), outIcon)) {
            return true;
        }
        // Fallback for .exe / .dll / .lnk custom icon sources
        SHCreateItemFromParsingName(entry.customIconPath.c_str(), nullptr, IID_PPV_ARGS(&item));
    }

    if (!item) {
        if (!entry.pidl || !entry.pidl->ptr) return false;
        if (FAILED(SHCreateItemFromIDList(entry.pidl->ptr, IID_PPV_ARGS(&item))) || !item) {
            return false;
        }
    }

    IShellItemImageFactory* factory = nullptr;
    HRESULT hr = item->QueryInterface(IID_PPV_ARGS(&factory));
    item->Release();
    if (FAILED(hr) || !factory) {
        return false;
    }

    HBITMAP hBmp = nullptr;
    const SIZE desiredSize{clampedSize, clampedSize};
    hr = factory->GetImage(desiredSize, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp);
    if (FAILED(hr) || !hBmp) {
        hr = factory->GetImage(desiredSize, SIIGBF_BIGGERSIZEOK, &hBmp);
    }
    if (FAILED(hr) || !hBmp) {
        hr = factory->GetImage(desiredSize, SIIGBF_RESIZETOFIT, &hBmp);
    }
    factory->Release();

    if (FAILED(hr) || !hBmp) {
        return false;
    }

    BITMAP bm{};
    if (GetObjectW(hBmp, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        DeleteObject(hBmp);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = bm.bmWidth;
    bmi.bmiHeader.biHeight = -bm.bmHeight; // Top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> buf(static_cast<size_t>(bm.bmWidth) * static_cast<size_t>(bm.bmHeight) * 4);
    HDC screenDc = GetDC(nullptr);
    const int scanlines = GetDIBits(screenDc, hBmp, 0, static_cast<UINT>(bm.bmHeight), buf.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screenDc);
    DeleteObject(hBmp);

    if (scanlines == 0) {
        return false;
    }

    // Check alpha characteristics: legacy icons may have 0 alpha everywhere, or straight alpha.
    bool anyAlpha = false;
    bool anyStraightOverAlpha = false;
    for (size_t i = 0; i < buf.size(); i += 4) {
        const uint8_t b = buf[i + 0];
        const uint8_t g = buf[i + 1];
        const uint8_t r = buf[i + 2];
        const uint8_t a = buf[i + 3];
        if (a != 0) anyAlpha = true;
        if (b > a || g > a || r > a) anyStraightOverAlpha = true;
    }

    if (!anyAlpha) {
        for (size_t i = 0; i < buf.size(); i += 4) {
            if (buf[i + 0] != 0 || buf[i + 1] != 0 || buf[i + 2] != 0) {
                buf[i + 3] = 255;
            }
        }
    } else if (anyStraightOverAlpha) {
        // Convert straight alpha to premultiplied alpha for Direct2D.
        for (size_t i = 0; i < buf.size(); i += 4) {
            const uint32_t a = buf[i + 3];
            buf[i + 0] = static_cast<uint8_t>((buf[i + 0] * a + 127) / 255);
            buf[i + 1] = static_cast<uint8_t>((buf[i + 1] * a + 127) / 255);
            buf[i + 2] = static_cast<uint8_t>((buf[i + 2] * a + 127) / 255);
        }
    }

    outIcon.width = bm.bmWidth;
    outIcon.height = bm.bmHeight;
    outIcon.bgraPremul = std::move(buf);
    return true;
}

bool AppIndexer::GetOrRequestIcon(uint32_t entryId, IconBitmapData& outIcon) const {
    bool needsQueue = false;
    bool hasIcon = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        const AppEntry& e = *entries_[it->second];
        if (e.kind == EntryKind::Settings) return false;
        if (e.icon.valid) {
            outIcon = e.icon;
            hasIcon = true;
            needsQueue = e.iconRefreshPending;
        } else {
            needsQueue = !e.icon.attempted || e.iconRefreshPending;
        }
    }

    if (needsQueue) {
        std::lock_guard<std::mutex> qlock(iconQueueMutex_);
        if (std::find(priorityIconQueue_.begin(), priorityIconQueue_.end(), entryId) == priorityIconQueue_.end()) {
            priorityIconQueue_.push_back(entryId);
            iconQueueCv_.notify_one();
        }
    }
    return hasIcon;
}

bool AppIndexer::GetOrRequestHiResIcon(uint32_t entryId, IconBitmapData& outIcon) const {
    bool needsQueue = false;
    bool hasIcon = false;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        const AppEntry& e = *entries_[it->second];
        if (e.kind == EntryKind::Settings) return false;
        if (e.hiResIcon.valid) {
            outIcon = e.hiResIcon;
            hasIcon = true;
            needsQueue = e.hiResIconRefreshPending;
        } else {
            needsQueue = !e.hiResIcon.attempted || e.hiResIconRefreshPending;
        }
    }

    if (needsQueue) {
        std::lock_guard<std::mutex> qlock(iconQueueMutex_);
        if (std::find(priorityHiResIconQueue_.begin(), priorityHiResIconQueue_.end(), entryId) == priorityHiResIconQueue_.end()) {
            priorityHiResIconQueue_.push_back(entryId);
            iconQueueCv_.notify_one();
        }
    }
    return hasIcon;
}

bool AppIndexer::LaunchEntry(uint32_t entryId, bool runAsAdmin) {
    std::shared_ptr<AppEntry> target;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        target = entries_[it->second];
        target->usageCount += 1;
    }

    const std::wstring usageKey = !target->parsingName.empty() ? target->parsingName : target->titleLower;
    IncrementUsageCount(usageKey);

    if (target->kind == EntryKind::Settings) {
        const bool isUri = (target->targetUri.find(L':') != std::wstring::npos);
        const wchar_t* verb = (runAsAdmin && !isUri) ? L"runas" : L"open";
        const wchar_t* params = target->targetArgs.empty() ? nullptr : target->targetArgs.c_str();
        const HINSTANCE res = ShellExecuteW(nullptr, verb, target->targetUri.c_str(), params, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(res) > 32;
    }

    if (target->kind == EntryKind::File || target->kind == EntryKind::Folder) {
        const HINSTANCE res = ShellExecuteW(nullptr, L"open", target->parsingName.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(res) > 32;
    }

    if (target->pidl && target->pidl->ptr) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
        sei.lpIDList = target->pidl->ptr;
        sei.lpVerb = runAsAdmin ? L"runas" : nullptr;
        sei.nShow = SW_SHOWNORMAL;
        if (ShellExecuteExW(&sei)) {
            return true;
        }
        if (runAsAdmin) {
            // UWP / Store apps reject "runas"; fall back to standard activation.
            sei.lpVerb = nullptr;
            if (ShellExecuteExW(&sei)) {
                return true;
            }
        }
    }

    if (!target->parsingName.empty()) {
        std::wstring shellArg = L"shell:AppsFolder\\" + target->parsingName;
        const HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", shellArg.c_str(), nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(res) > 32;
    }
    return false;
}

namespace {

bool ResolveEntryFilesystemPath(const AppEntry& entry, std::wstring& outPath) {
    outPath.clear();
    if (entry.kind == EntryKind::File || entry.kind == EntryKind::Folder) {
        if (!entry.parsingName.empty() && GetFileAttributesW(entry.parsingName.c_str()) != INVALID_FILE_ATTRIBUTES) {
            outPath = entry.parsingName;
            return true;
        }
        return false;
    }
    if (entry.kind != EntryKind::App || !entry.pidl || !entry.pidl->ptr) {
        return false;
    }

    IShellItem* item = nullptr;
    if (FAILED(SHCreateItemFromIDList(entry.pidl->ptr, IID_PPV_ARGS(&item))) || !item) {
        return false;
    }

    // 1. Direct file system path (e.g. .lnk or .exe)
    PWSTR fsPath = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &fsPath)) && fsPath) {
        if (GetFileAttributesW(fsPath) != INVALID_FILE_ATTRIBUTES) {
            outPath = fsPath;
        }
        CoTaskMemFree(fsPath);
    }

    // 2. Link target path property (PKEY_Link_TargetParsingPath) for AppsFolder shortcuts
    if (outPath.empty()) {
        IPropertyStore* props = nullptr;
        if (SUCCEEDED(item->BindToHandler(nullptr, BHID_PropertyStore, IID_PPV_ARGS(&props))) && props) {
            PROPERTYKEY pkeyTarget{};
            // PKEY_Link_TargetParsingPath = {B9B4B3FC-2B51-4A42-B5D8-324146AFCF25}, 2
            pkeyTarget.fmtid = {0xB9B4B3FC, 0x2B51, 0x4A42, {0xB5, 0xD8, 0x32, 0x41, 0x46, 0xAF, 0xCF, 0x25}};
            pkeyTarget.pid = 2;
            PROPVARIANT pv{};
            PropVariantInit(&pv);
            if (SUCCEEDED(props->GetValue(pkeyTarget, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                if (GetFileAttributesW(pv.pwszVal) != INVALID_FILE_ATTRIBUTES) {
                    outPath = pv.pwszVal;
                }
            }
            PropVariantClear(&pv);

            // 3. Packaged Store/UWP app install directory (PKEY_AppUserModel_PackageInstallPath)
            if (outPath.empty()) {
                PROPERTYKEY pkeyPkgPath{};
                pkeyPkgPath.fmtid = {0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}};
                pkeyPkgPath.pid = 15;
                PropVariantInit(&pv);
                if (SUCCEEDED(props->GetValue(pkeyPkgPath, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                    if (GetFileAttributesW(pv.pwszVal) != INVALID_FILE_ATTRIBUTES) {
                        outPath = pv.pwszVal;
                    }
                }
                PropVariantClear(&pv);
            }
            props->Release();
        }
    }

    item->Release();
    return !outPath.empty();
}

} // namespace

bool AppIndexer::CanOpenEntryLocation(uint32_t entryId) const {
    std::shared_ptr<AppEntry> target;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        target = entries_[it->second];
    }
    std::wstring path;
    return ResolveEntryFilesystemPath(*target, path);
}

bool AppIndexer::OpenEntryLocation(uint32_t entryId) const {
    std::shared_ptr<AppEntry> target;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        target = entries_[it->second];
    }

    std::wstring path;
    if (!ResolveEntryFilesystemPath(*target, path)) {
        return false;
    }

    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        const HINSTANCE res = ShellExecuteW(nullptr, L"explore", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return reinterpret_cast<INT_PTR>(res) > 32;
    }

    PIDLIST_ABSOLUTE folderOrFile = ILCreateFromPathW(path.c_str());
    if (folderOrFile) {
        const HRESULT hr = SHOpenFolderAndSelectItems(folderOrFile, 0, nullptr, 0);
        ILFree(folderOrFile);
        if (SUCCEEDED(hr)) {
            return true;
        }
    }

    const std::wstring arg = L"/select,\"" + path + L"\"";
    const HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

bool AppIndexer::GetEntryCopyInfo(uint32_t entryId, std::wstring& outTitle, std::wstring& outTarget, EntryKind& outKind) const {
    std::shared_ptr<AppEntry> target;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        auto it = idToIndex_.find(entryId);
        if (it == idToIndex_.end()) return false;
        target = entries_[it->second];
    }
    outTitle = target->title;
    outKind = target->kind;
    if (target->kind == EntryKind::Settings) {
        outTarget = target->targetUri;
    } else {
        std::wstring fsPath;
        outTarget = ResolveEntryFilesystemPath(*target, fsPath) ? fsPath : target->parsingName;
    }
    return true;
}

size_t AppIndexer::GetEntryCount() const {
    std::lock_guard<std::mutex> lock(dataMutex_);
    return entries_.size();
}

SearchResponse AppIndexer::Search(const std::wstring& query, size_t maxResults, bool includeFiles) const {
    std::vector<std::shared_ptr<AppEntry>> snapshot;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        snapshot = entries_;
    }
    return ScoreEntries(snapshot, query, maxResults, includeFiles);
}

SearchResponse AppIndexer::ScoreEntries(
    const std::vector<std::shared_ptr<AppEntry>>& entries,
    const std::wstring& query,
    size_t maxResults,
    bool includeFiles) {

    SearchResponse response;
    const std::wstring q = Trim(ToLower(query));
    if (q.empty()) {
        return response;
    }

    std::vector<SearchHit> candidates;
    candidates.reserve(32);

    for (const auto& e : entries) {
        if (!includeFiles && (e->kind == EntryKind::File || e->kind == EntryKind::Folder)) {
            continue;
        }
        const std::wstring& t = e->titleLower;
        if (t.empty()) continue;

        int score = 0;
        bool isPrefix = false;
        std::vector<MatchSpan> spans;

        // 1. Exact title match
        if (t == q) {
            score = 1000;
            isPrefix = true;
            spans.push_back({0, static_cast<uint32_t>(q.size())});
        }
        // 2. Title starts with query (supports inline autocomplete)
        else if (t.size() > q.size() && t.compare(0, q.size(), q) == 0) {
            score = 920 - static_cast<int>(std::min<size_t>(t.size() - q.size(), 40));
            isPrefix = true;
            spans.push_back({0, static_cast<uint32_t>(q.size())});
        }
        // 3. Word-start prefix match inside title (e.g. "app" in "Default apps")
        else {
            size_t foundWordPos = std::wstring::npos;
            for (size_t i = 0; i < t.size(); ++i) {
                if (IsWordBoundary(t, i) && t.compare(i, q.size(), q) == 0) {
                    foundWordPos = i;
                    break;
                }
            }
            if (foundWordPos != std::wstring::npos) {
                score = 780 - static_cast<int>(std::min<size_t>(foundWordPos, 30)) - static_cast<int>(std::min<size_t>(t.size(), 40)) / 4;
                spans.push_back({static_cast<uint32_t>(foundWordPos), static_cast<uint32_t>(q.size())});
            } else {
                // 4. Contiguous substring match inside title (e.g. "ps" in "Installed apps")
                const size_t subPos = t.find(q);
                if (subPos != std::wstring::npos) {
                    score = 640 - static_cast<int>(std::min<size_t>(subPos, 40));
                    spans.push_back({static_cast<uint32_t>(subPos), static_cast<uint32_t>(q.size())});
                } else if (q.size() >= 2) {
                    // 5. Word-initials acronym match (e.g. "ps" -> "Prism Soundboard")
                    std::vector<size_t> initialIndices;
                    for (size_t i = 0; i < t.size(); ++i) {
                        if (IsWordBoundary(t, i) && !std::iswspace(t[i])) {
                            initialIndices.push_back(i);
                        }
                    }
                    if (initialIndices.size() >= q.size()) {
                        std::vector<MatchSpan> acronymSpans;
                        size_t qi = 0;
                        for (size_t idx : initialIndices) {
                            if (t[idx] == q[qi]) {
                                acronymSpans.push_back({static_cast<uint32_t>(idx), 1});
                                ++qi;
                                if (qi == q.size()) break;
                            }
                        }
                        if (qi == q.size()) {
                            score = 670 - static_cast<int>(acronymSpans.front().start);
                            spans = std::move(acronymSpans);
                        }
                    }
                }
            }
        }

        // 6. Keyword / alias match for Settings or parsing names
        if (score == 0 && !e->keywordsLower.empty()) {
            const size_t kwPos = e->keywordsLower.find(q);
            if (kwPos != std::wstring::npos) {
                score = IsWordBoundary(e->keywordsLower, kwPos) ? 510 : 440;
            }
        }

        // 7. Tight fuzzy subsequence fallback for queries >= 3 chars
        if (score == 0 && q.size() >= 3) {
            size_t ti = 0;
            size_t qi = 0;
            int gaps = 0;
            std::vector<MatchSpan> fuzzySpans;
            while (ti < t.size() && qi < q.size()) {
                if (t[ti] == q[qi]) {
                    fuzzySpans.push_back({static_cast<uint32_t>(ti), 1});
                    ++qi;
                } else if (qi > 0) {
                    ++gaps;
                }
                ++ti;
            }
            if (qi == q.size() && gaps <= static_cast<int>(q.size() * 2 + 4)) {
                score = 320 - gaps * 12;
                spans = std::move(fuzzySpans);
            }
        }

        if (score <= 0) {
            continue;
        }

        // Apply kind, usage frequency, and clutter adjustments
        if (e->kind == EntryKind::App) {
            score += 25;
        } else if (e->kind == EntryKind::File || e->kind == EntryKind::Folder) {
            score -= 20;
        }
        if (e->pinned) {
            score += 30;
        }
        if (e->demoted) {
            score -= 220;
        }
        score += static_cast<int>(std::min<uint32_t>(e->usageCount * 15, 120));

        CoalesceSpans(spans);

        SearchHit hit;
        hit.entryId = e->id;
        hit.kind = e->kind;
        hit.title = e->title;
        hit.categoryLabel = e->categoryLabel;
        hit.boldSpans = std::move(spans);
        hit.score = score;
        hit.isTitlePrefix = isPrefix;
        candidates.push_back(std::move(hit));
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](const SearchHit& a, const SearchHit& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.title < b.title;
    });

    if (candidates.size() > maxResults) {
        candidates.resize(maxResults);
    }

    // Inline autocomplete suggestion only when raw query has no trailing junk that breaks prefix
    if (!candidates.empty() && candidates[0].isTitlePrefix) {
        const std::wstring rawLower = ToLower(query);
        const std::wstring topLower = ToLower(candidates[0].title);
        if (!rawLower.empty() && topLower.size() > rawLower.size() && topLower.compare(0, rawLower.size(), rawLower) == 0) {
            response.autocompleteSuffix = candidates[0].title.substr(query.size());
        }
    }

    response.hits = std::move(candidates);
    return response;
}

} // namespace nsm
