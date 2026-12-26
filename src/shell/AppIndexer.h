#pragma once

#include <windows.h>
#include <shlobj.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace nsm {

enum class EntryKind : uint8_t {
    App = 0,
    Settings = 1,
    File = 2,
    Folder = 3,
};

struct IconBitmapData {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgraPremul; // Top-down 32bpp premultiplied BGRA
    bool attempted = false;
    bool valid = false;
};

struct PidlHolder {
    PIDLIST_ABSOLUTE ptr = nullptr;
    explicit PidlHolder(PIDLIST_ABSOLUTE p) : ptr(p) {}
    ~PidlHolder() {
        if (ptr) {
            CoTaskMemFree(ptr);
        }
    }
    PidlHolder(const PidlHolder&) = delete;
    PidlHolder& operator=(const PidlHolder&) = delete;
};
using UniquePidl = std::shared_ptr<PidlHolder>;

struct AppEntry {
    uint32_t id = 0;
    EntryKind kind = EntryKind::App;
    std::wstring title;
    std::wstring titleLower;
    std::wstring categoryLabel; // e.g. L"App" or L"Settings"
    std::wstring keywordsLower;
    std::wstring parsingName;   // AUMID or file path
    std::wstring targetUri;     // Used for Settings (ms-settings:... or system tool/cpl/msc)
    std::wstring targetArgs;    // Optional command-line arguments for system tools/cpl
    std::wstring customIconPath;// Optional user-selected icon file (.svg/.png/.ico/.jpg/.exe)
    UniquePidl pidl;
    uint32_t usageCount = 0;
    bool pinned = false;
    uint32_t pinOrder = 0;
    bool demoted = false;
    bool iconRefreshPending = false;
    IconBitmapData icon;
    bool hiResIconRefreshPending = false;
    IconBitmapData hiResIcon;
};

struct MatchSpan {
    uint32_t start = 0;
    uint32_t length = 0;
};

struct SearchHit {
    uint32_t entryId = 0;
    EntryKind kind = EntryKind::App;
    std::wstring title;
    std::wstring categoryLabel;
    std::vector<MatchSpan> boldSpans;
    int score = 0;
    bool isTitlePrefix = false;
};

struct SearchResponse {
    std::vector<SearchHit> hits;
    std::wstring autocompleteSuffix;
};

class AppIndexer {
public:
    AppIndexer();
    ~AppIndexer();

    AppIndexer(const AppIndexer&) = delete;
    AppIndexer& operator=(const AppIndexer&) = delete;

    // Starts background indexing and icon loading threads.
    void Start(HWND notifyHwnd);
    void Stop();

    // Synchronously populates the index on the current thread (useful for tests).
    void BuildIndexSync();

    SearchResponse Search(const std::wstring& query, size_t maxResults = 7, bool includeFiles = true) const;
    std::vector<SearchHit> GetPinnedOrFrequentApps(size_t maxCount = 6) const;
    std::vector<SearchHit> GetAppsByRegistrySubkey(const wchar_t* subkeyName, size_t maxCount = 12) const;
    bool ReloadPinnedFromRegistry();
    bool TogglePin(uint32_t entryId);
    bool IsPinned(uint32_t entryId) const;

    // Copies icon pixel buffer if loaded; queues high-priority extraction if not yet loaded.
    bool GetOrRequestIcon(uint32_t entryId, IconBitmapData& outIcon) const;

    // Copies high-resolution (up to 256x256) icon pixel buffer if loaded;
    // queues high-priority hi-res extraction if not yet loaded.
    bool GetOrRequestHiResIcon(uint32_t entryId, IconBitmapData& outIcon) const;

    bool LaunchEntry(uint32_t entryId, bool runAsAdmin = false);
    bool OpenEntryLocation(uint32_t entryId) const;
    bool CanOpenEntryLocation(uint32_t entryId) const;
    bool GetEntryCopyInfo(uint32_t entryId, std::wstring& outTitle, std::wstring& outTarget, EntryKind& outKind) const;
    void RefreshIndexAsync();
    ULONGLONG LastIndexTick64() const noexcept { return lastIndexTick_.load(); }

    size_t GetEntryCount() const;

    // Exposed for deterministic unit testing of search scoring without Shell COM dependencies.
    static SearchResponse ScoreEntries(
        const std::vector<std::shared_ptr<AppEntry>>& entries,
        const std::wstring& query,
        size_t maxResults,
        bool includeFiles = true);

private:
    void IndexThreadProc();
    void IconThreadProc();
    void LoadSettingsCatalog(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId);
    void LoadAppsFolder(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId);
    void LoadUserFiles(std::vector<std::shared_ptr<AppEntry>>& out, uint32_t& nextId);
    void LoadUsageCounts(std::vector<std::shared_ptr<AppEntry>>& entries);
    void LoadPinnedApps(std::vector<std::shared_ptr<AppEntry>>& entries);
    void LoadCustomIcons(std::vector<std::shared_ptr<AppEntry>>& entries);
    void IncrementUsageCount(const std::wstring& key);
    bool ExtractIconForEntry(const AppEntry& entry, IconBitmapData& outIcon, int targetSizePx = 72) const;

    HWND notifyHwnd_ = nullptr;
    HANDLE wakeEvent_ = nullptr;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> refreshRequested_{false};
    std::atomic<ULONGLONG> lastIndexTick_{0};

    mutable std::mutex dataMutex_;
    std::vector<std::shared_ptr<AppEntry>> entries_;
    std::unordered_map<uint32_t, size_t> idToIndex_;

    mutable std::mutex iconQueueMutex_;
    mutable std::condition_variable iconQueueCv_;
    mutable std::deque<uint32_t> priorityIconQueue_;
    mutable std::deque<uint32_t> priorityHiResIconQueue_;
    std::atomic<bool> iconQueueDirty_{false};

    std::thread indexThread_;
    std::thread iconThread_;
};

} // namespace nsm
