#include "shell/AppIndexer.h"

#include "common/Protocol.h"

#include <commoncontrols.h>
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
            std::unordered_map<std::wstring, const IconBitmapData*> prevIcons;
            prevIcons.reserve(entries_.size());
            for (const auto& oldE : entries_) {
                if (oldE && oldE->icon.attempted && oldE->icon.valid && !oldE->parsingName.empty()) {
                    const std::wstring key = oldE->parsingName + L"|" + oldE->customIconPath;
                    prevIcons[key] = &oldE->icon;
                }
            }
            for (auto& newE : fresh) {
                if (newE && !newE->parsingName.empty()) {
                    const std::wstring key = newE->parsingName + L"|" + newE->customIconPath;
                    auto it = prevIcons.find(key);
                    if (it != prevIcons.end() && it->second) {
                        newE->icon = *it->second;
                        // Re-extract quietly in background so if an app's icon changed on disk
                        // it updates seamlessly without flashing blank during re-index.
                        newE->iconRefreshPending = true;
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

        {
            std::unique_lock<std::mutex> lock(iconQueueMutex_);
            if (iconQueueDirty_.exchange(false)) {
                warmupCursor = 0;
            }
            if (!priorityIconQueue_.empty()) {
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
                return stopping_.load() || !priorityIconQueue_.empty() || iconQueueDirty_.load();
            });
            continue;
        }

        bool needsExtract = false;
        bool wasRefresh = false;
        {
            std::lock_guard<std::mutex> lock(dataMutex_);
            needsExtract = (entry->kind != EntryKind::Settings) &&
                           (!entry->icon.attempted || entry->iconRefreshPending);
            wasRefresh = entry->iconRefreshPending;
        }

        if (needsExtract) {
            IconBitmapData loaded;
            loaded.attempted = true;
            loaded.valid = ExtractIconForEntry(*entry, loaded);

            bool pixelsChanged = false;
            {
                std::lock_guard<std::mutex> lock(dataMutex_);
                if (!wasRefresh || !entry->icon.valid) {
                    entry->icon = std::move(loaded);
                    pixelsChanged = entry->icon.valid;
                } else if (loaded.valid &&
                           (loaded.width != entry->icon.width ||
                            loaded.height != entry->icon.height ||
                            loaded.bgraPremul != entry->icon.bgraPremul)) {
                    entry->icon = std::move(loaded);
                    pixelsChanged = true;
                }
                entry->iconRefreshPending = false;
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
        e->categoryLabel = L"Settings";
        e->keywordsLower = ToLower(def.keywords);
        e->targetUri = def.uri;
        e->parsingName = def.uri;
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

bool TryDecodeCustomImageWic(const std::wstring& filePath, IconBitmapData& outIcon) {
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) || !wic) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(filePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnLoad, &decoder)) || !decoder) {
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) return false;

    UINT srcW = 0, srcH = 0;
    if (FAILED(frame->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0) return false;

    constexpr UINT kTarget = 72;
    const double scale = std::min(static_cast<double>(kTarget) / srcW, static_cast<double>(kTarget) / srcH);
    const UINT dstW = std::max(1U, static_cast<UINT>(std::lround(srcW * scale)));
    const UINT dstH = std::max(1U, static_cast<UINT>(std::lround(srcH * scale)));

    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || !scaler) return false;
    if (FAILED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeHighQualityCubic))) return false;

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) || !converter) return false;
    if (FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    std::vector<uint8_t> scaled(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4);
    if (FAILED(converter->CopyPixels(nullptr, dstW * 4, static_cast<UINT>(scaled.size()), scaled.data()))) {
        return false;
    }

    // Center inside a clean 72x72 premultiplied BGRA canvas
    std::vector<uint8_t> canvas(static_cast<size_t>(kTarget) * static_cast<size_t>(kTarget) * 4, 0);
    const UINT offX = (kTarget - dstW) / 2;
    const UINT offY = (kTarget - dstH) / 2;
    for (UINT row = 0; row < dstH; ++row) {
        memcpy(&canvas[(static_cast<size_t>(offY + row) * kTarget + offX) * 4],
               &scaled[static_cast<size_t>(row) * dstW * 4],
               static_cast<size_t>(dstW) * 4);
    }

    outIcon.width = static_cast<int>(kTarget);
    outIcon.height = static_cast<int>(kTarget);
    outIcon.bgraPremul = std::move(canvas);
    return true;
}

} // namespace

bool AppIndexer::ExtractIconForEntry(const AppEntry& entry, IconBitmapData& outIcon) const {
    IShellItem* item = nullptr;
    if (!entry.customIconPath.empty()) {
        if (TryDecodeCustomImageWic(entry.customIconPath, outIcon)) {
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
    const SIZE desiredSize{72, 72};
    hr = factory->GetImage(desiredSize, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp);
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
        const HINSTANCE res = ShellExecuteW(nullptr, L"open", target->targetUri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
