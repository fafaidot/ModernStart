#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace nsm {

struct CachedStartButton {
    HWND trayHwnd = nullptr;
    RECT trayRectAtCapture{};
    RECT buttonRect{};
    std::vector<RECT> interactiveRects;
};

class ExplorerHook {
public:
    ExplorerHook();
    ~ExplorerHook();

    ExplorerHook(const ExplorerHook&) = delete;
    ExplorerHook& operator=(const ExplorerHook&) = delete;

    bool Install(HWND menuHwnd, HWND contextHwnd, bool inExplorerProcess);
    void Uninstall();

    void RefreshStartButtonCache();
    void SetStartMenuEnabled(bool enabled) noexcept { startMenuEnabled_.store(enabled); }
    void SetScrollVolumeEnabled(bool enabled) noexcept { scrollVolumeEnabled_.store(enabled); }
    using VisibleBarHitFn = std::function<bool(HWND, POINT)>;
    void SetVisibleBarHitCheck(VisibleBarHitFn fn) { visibleBarHitFn_ = std::move(fn); }

private:
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK TraySubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
    static LRESULT CALLBACK TrampolineGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam);

    void InstallTraySubclassSafe();
    void RemoveTraySubclassSafe();
    POINT GetPrimaryTaskbarAnchorPoint() const;
    void CacheWorkerProc();

    static ExplorerHook* s_instance;

    HWND menuHwnd_ = nullptr;
    HWND contextHwnd_ = nullptr;
    bool inExplorerProcess_ = false;

    HHOOK kbHook_ = nullptr;
    HHOOK mouseHook_ = nullptr;

    // Keyboard state machine for solo Win-key tap
    bool winKeyDown_ = false;
    DWORD winKeyCode_ = 0;
    bool winComboUsed_ = false;
    bool suppressCtrlEscUp_ = false;

    // Mouse state
    bool suppressNextLButtonUp_ = false;
    bool suppressNextRButtonUp_ = false;
    std::atomic<bool> startMenuEnabled_{true};
    std::atomic<bool> scrollVolumeEnabled_{true};
    VisibleBarHitFn visibleBarHitFn_;

    // Cached Start button bounds across primary & secondary taskbars
    mutable std::mutex cacheMutex_;
    std::vector<CachedStartButton> startButtons_;
    std::thread cacheThread_;
    HANDLE cacheWakeEvent_ = nullptr;
    std::atomic<bool> cacheStop_{false};

    // Subclass management on Shell_TrayWnd's owning thread
    HWND subclassedTray_ = nullptr;
    DWORD trayThreadId_ = 0;
    HHOOK trampolineHook_ = nullptr;
    UINT msgInstallSubclass_ = 0;
    UINT msgRemoveSubclass_ = 0;
    std::atomic<bool> subclassInstalled_{false};
    HANDLE subclassAckEvent_ = nullptr;
};

} // namespace nsm
