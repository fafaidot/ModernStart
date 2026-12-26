#include "shell/TaskbarManager.h"

#include "common/Protocol.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <roapi.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <winstring.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>

#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <windows.ui.core.h>
#include <windows.ui.xaml.controls.h>
#include <windows.ui.xaml.h>
#include <windows.ui.xaml.media.h>
#include <windows.ui.xaml.shapes.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <thread>

namespace nsm {

namespace {

constexpr UINT_PTR kTaskbarSubclassId = 0x4E534D54ULL; // "NSMT"
constexpr double kDynamicAnimSec = 0.145;
constexpr UINT kTaskbarAnimTimerMs = 8;
constexpr UINT kTaskbarHousekeepMs = 1500;

enum WINDOWCOMPOSITIONATTRIB {
    WCA_ACCENT_POLICY = 19,
};

enum ACCENT_STATE {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
};

struct ACCENT_POLICY {
    int AccentState;
    int AccentFlags;
    DWORD GradientColor;
    int AnimationId;
};

struct WINDOWCOMPOSITIONATTRIBDATA {
    int Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

using FnSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WINDOWCOMPOSITIONATTRIBDATA*);

struct ThemeColors {
    bool isLight = false;
    uint8_t bgR = 26, bgG = 26, bgB = 28;
    uint8_t accentR = 0, accentG = 103, accentB = 192;
    uint8_t hoverBase = 255;
};

ThemeColors GetThemeColors(ThemePreset theme) {
    switch (theme) {
    case ThemePreset::Charcoal:
        return {false, 26, 26, 28, 0, 103, 192, 255};
    case ThemePreset::Obsidian:
        return {false, 12, 12, 15, 59, 130, 246, 255};
    case ThemePreset::Slate:
        return {false, 32, 39, 48, 6, 182, 212, 255};
    case ThemePreset::Midnight:
        return {false, 18, 22, 38, 99, 102, 241, 255};
    case ThemePreset::Light:
        return {true, 250, 250, 252, 0, 103, 192, 0};
    }
    return {false, 26, 26, 28, 0, 103, 192, 255};
}

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::clamp(a, 0.0f, 1.0f));
}

float EaseInOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return (t < 0.5f)
               ? (4.0f * t * t * t)
               : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
}

float Lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

int ToPx(float dip, int dpi) {
    return static_cast<int>(std::lround(dip * (static_cast<float>(dpi) / 96.0f)));
}

float ToDip(int px, int dpi) {
    return static_cast<float>(px) * (96.0f / static_cast<float>(dpi));
}

bool IsLeafBackgroundName(const wchar_t* name) {
    if (!name || !*name) return false;
    return wcscmp(name, L"BackgroundFill") == 0 ||
           wcscmp(name, L"BackgroundStroke") == 0 ||
           wcscmp(name, L"BackgroundBorder") == 0 ||
           wcscmp(name, L"BackgroundRect") == 0 ||
           wcscmp(name, L"BackgroundShadow") == 0 ||
           wcscmp(name, L"BackgroundBlur") == 0 ||
           wcscmp(name, L"BackgroundElement") == 0;
}

bool IsContainerBackgroundName(const wchar_t* name) {
    if (!name || !*name) return false;
    return wcscmp(name, L"BackgroundControl") == 0 ||
           wcscmp(name, L"TaskbarBackground") == 0;
}

bool IsButtonRootElement(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"TaskListButton") == 0 ||
                 wcscmp(name, L"ExperienceToggleButton") == 0 ||
                 wcscmp(name, L"StartButton") == 0 ||
                 wcscmp(name, L"SystemTrayIcon") == 0 ||
                 wcscmp(name, L"ClockButton") == 0 ||
                 wcscmp(name, L"SearchBoxButton") == 0 ||
                 wcscmp(name, L"WidgetsButton") == 0)) {
        return true;
    }
    if (type && (wcsstr(type, L"TaskListButton") != nullptr ||
                 wcsstr(type, L"ExperienceToggleButton") != nullptr ||
                 wcsstr(type, L"SystemTrayIcon") != nullptr ||
                 wcsstr(type, L"ClockButton") != nullptr ||
                 wcsstr(type, L"SearchBox") != nullptr ||
                 wcsstr(type, L"AugmentedEntryPoint") != nullptr ||
                 wcsstr(type, L"MenuFlyoutPresenter") != nullptr ||
                 wcsstr(type, L"ToolTip") != nullptr ||
                 wcsstr(type, L"Button") != nullptr)) {
        return true;
    }
    return false;
}

bool IsTaskbarFrameName(const wchar_t* type, const wchar_t* name) {
    if (name && wcscmp(name, L"TaskbarFrame") == 0) return true;
    if (type && wcsstr(type, L"TaskbarFrame") != nullptr) return true;
    return false;
}

bool IsTaskbarIconName(const wchar_t* name) {
    if (!name || !*name) return false;
    return wcscmp(name, L"IconPanel") == 0 ||
           wcscmp(name, L"IconGrid") == 0 ||
           wcscmp(name, L"Icon") == 0 ||
           wcscmp(name, L"StartIcon") == 0 ||
           wcscmp(name, L"SearchIcon") == 0;
}

bool IsClockStackName(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"ClockStack") == 0 || wcscmp(name, L"DateTimeTextStack") == 0)) {
        return true;
    }
    if (type && wcsstr(type, L"ClockStack") != nullptr) return true;
    return false;
}

bool IsTrayRootName(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"SystemTrayFrame") == 0 ||
                 wcscmp(name, L"SystemTrayFrameGrid") == 0 ||
                 wcscmp(name, L"TaskbarFrameRepeater") == 0 ||
                 wcscmp(name, L"TaskbarCollapsibleGrid") == 0)) {
        return true;
    }
    if (type && wcsstr(type, L"SystemTrayFrame") != nullptr) return true;
    return false;
}

bool IsSystemTrayRootName(const wchar_t* type, const wchar_t* name) {
    if (name && wcscmp(name, L"SystemTrayFrame") == 0) return true;
    if (type && wcsstr(type, L"SystemTrayFrame") != nullptr) return true;
    return false;
}

bool IsWidgetsRootName(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"WidgetsButton") == 0 ||
                 wcscmp(name, L"AugmentedEntryPointButton") == 0)) {
        return true;
    }
    if (type && wcsstr(type, L"AugmentedEntryPointButton") != nullptr) return true;
    return false;
}

bool IsTaskbarRepeaterName(const wchar_t* name) {
    return name && wcscmp(name, L"TaskbarFrameRepeater") == 0;
}

bool IsRunningIndicatorName(const wchar_t* name) {
    return name && wcscmp(name, L"RunningIndicator") == 0;
}

bool IsButtonPanelName(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"TaskListButton") == 0 ||
                 wcscmp(name, L"TaskListButtonPanel") == 0 ||
                 wcscmp(name, L"TaskListLabeledButtonPanel") == 0 ||
                 wcscmp(name, L"ExperienceToggleButton") == 0 ||
                 wcscmp(name, L"ExperienceToggleButtonRootPanel") == 0)) {
        return true;
    }
    if (type && (wcsstr(type, L"TaskListButtonPanel") != nullptr ||
                 wcsstr(type, L"TaskListLabeledButtonPanel") != nullptr ||
                 wcsstr(type, L"TaskListButton") != nullptr)) {
        return true;
    }
    return false;
}

bool IsTrayItemName(const wchar_t* type, const wchar_t* name) {
    if (name && (wcscmp(name, L"SystemTrayIcon") == 0 ||
                 wcscmp(name, L"ClockButton") == 0 ||
                 wcscmp(name, L"ClockStack") == 0 ||
                 wcscmp(name, L"DateTimeTextStack") == 0 ||
                 wcscmp(name, L"StartButton") == 0 ||
                 wcscmp(name, L"SearchBoxButton") == 0 ||
                 wcscmp(name, L"WidgetsButton") == 0 ||
                 wcscmp(name, L"TaskListButton") == 0 ||
                 wcscmp(name, L"ExperienceToggleButton") == 0 ||
                 wcscmp(name, L"TaskListButtonPanel") == 0 ||
                 wcscmp(name, L"ExperienceToggleButtonRootPanel") == 0 ||
                 wcscmp(name, L"TaskListLabeledButtonPanel") == 0 ||
                 wcscmp(name, L"TaskbarItemsPanel") == 0 ||
                 wcscmp(name, L"RootGrid") == 0)) {
        return true;
    }
    if (type && (wcsstr(type, L"SystemTrayIcon") != nullptr ||
                 wcsstr(type, L"ClockButton") != nullptr ||
                 wcsstr(type, L"ClockStack") != nullptr ||
                 wcsstr(type, L"TaskListButton") != nullptr ||
                 wcsstr(type, L"ExperienceToggleButton") != nullptr ||
                 wcsstr(type, L"TaskbarFrameRepeater") != nullptr)) {
        return true;
    }
    return false;
}

class XamlDispCallback final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::WinRtClassicComMix>,
          Microsoft::WRL::FtmBase,
          ABI::Windows::UI::Core::IDispatchedHandler> {
public:
    explicit XamlDispCallback(std::function<void()> fn) : fn_(std::move(fn)) {}

    IFACEMETHODIMP Invoke() override {
        if (fn_) fn_();
        return S_OK;
    }

private:
    std::function<void()> fn_;
};

class PropChangedCallback final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::WinRtClassicComMix>,
          Microsoft::WRL::FtmBase,
          ABI::Windows::UI::Xaml::IDependencyPropertyChangedCallback> {
public:
    using HandlerFn = std::function<void(ABI::Windows::UI::Xaml::IDependencyObject*)>;
    explicit PropChangedCallback(HandlerFn fn) : fn_(std::move(fn)) {}

    IFACEMETHODIMP Invoke(
        ABI::Windows::UI::Xaml::IDependencyObject* sender,
        ABI::Windows::UI::Xaml::IDependencyProperty*) override {
        if (fn_ && sender) {
            fn_(sender);
        }
        return S_OK;
    }

private:
    HandlerFn fn_;
};

class MenuFlyoutClickCallback final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::WinRtClassicComMix>,
          Microsoft::WRL::FtmBase,
          ABI::Windows::UI::Xaml::IRoutedEventHandler> {
public:
    explicit MenuFlyoutClickCallback(std::function<void()> fn) : fn_(std::move(fn)) {}

    IFACEMETHODIMP Invoke(IInspectable*, ABI::Windows::UI::Xaml::IRoutedEventArgs*) override {
        if (fn_) fn_();
        return S_OK;
    }

private:
    std::function<void()> fn_;
};

bool ContainsCaseInsensitive(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle || !*needle) return false;
    const size_t nLen = wcslen(needle);
    for (const wchar_t* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nLen && p[i] && towlower(p[i]) == towlower(needle[i])) {
            ++i;
        }
        if (i == nLen) return true;
    }
    return false;
}

bool IsTrayTopmostNative(HWND trayHwnd) {
    if (!trayHwnd || !IsWindow(trayHwnd)) return false;
    return (GetWindowLongW(trayHwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

HWND FindDesktopDefViewHost() {
    if (HWND progman = FindWindowW(L"Progman", nullptr)) {
        if (FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            return progman;
        }
    }
    HWND worker = nullptr;
    while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
        if (FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
            return worker;
        }
    }
    return nullptr;
}

} // namespace

TaskbarManager* TaskbarManager::s_instance = nullptr;

TaskbarManager::TaskbarManager() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreqInv_ = (freq.QuadPart > 0) ? (1.0 / static_cast<double>(freq.QuadPart)) : 0.0;
    msgInstallSubclass_ = RegisterWindowMessageW(L"ModernStart_InstallTaskbarSubclass_v1");
    msgRemoveSubclass_ = RegisterWindowMessageW(L"ModernStart_RemoveTaskbarSubclass_v1");
    subclassAckEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    config_.LoadFromRegistry();
}

TaskbarManager::~TaskbarManager() {
    Shutdown();
    if (subclassAckEvent_) {
        CloseHandle(subclassAckEvent_);
        subclassAckEvent_ = nullptr;
    }
}

bool TaskbarManager::Initialize(
    HINSTANCE hInstance,
    bool inExplorerProcess,
    ID3D11Device* d3dDevice,
    ID2D1DeviceContext* d2dCtx,
    IDXGIFactory2* dxgiFactory,
    IDCompositionDevice* dcompDevice,
    CompositionHost* compHost,
    const MenuConfig& menuCfg) {

    Shutdown();

    s_instance = this;
    hInstance_ = hInstance;
    inExplorerProcess_ = inExplorerProcess;
    d3dDevice_ = d3dDevice;
    d2dCtx_ = d2dCtx;
    dxgiFactory_ = dxgiFactory;
    dcompDevice_ = dcompDevice;
    compHost_ = compHost;
    shuttingDown_ = false;
    restoringOriginals_ = false;

    TaskbarConfig initialCfg;
    initialCfg.LoadFromRegistry();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        menuConfig_ = menuCfg;
        config_ = initialCfg;
        customStyleActive_.store(config_.enabled);
    }

    if (!inExplorerProcess_) {
        initialized_ = true;
        return true;
    }

    diagMapping_ = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(TaskbarDiagSnapshot), kDiagMappingName);
    if (diagMapping_) {
        diagView_ = static_cast<TaskbarDiagSnapshot*>(
            MapViewOfFile(diagMapping_, FILE_MAP_WRITE, 0, 0, sizeof(TaskbarDiagSnapshot)));
        if (diagView_) {
            *diagView_ = TaskbarDiagSnapshot{};
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TaskbarManager::NotifyWndProc;
    wc.hInstance = hInstance_;
    wc.lpszClassName = L"ModernStart_TaskbarNotifyWnd";
    RegisterClassExW(&wc);

    WNDCLASSEXW bwc{};
    bwc.cbSize = sizeof(bwc);
    bwc.lpfnWndProc = &TaskbarManager::BackdropWndProc;
    bwc.hInstance = hInstance_;
    bwc.lpszClassName = kTaskbarBackdropWindowClass;
    RegisterClassExW(&bwc);

    notifyHwnd_ = CreateWindowExW(
        0, L"ModernStart_TaskbarNotifyWnd", L"", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, hInstance_, this);
    if (!notifyHwnd_) {
        return false;
    }

    RefreshTrayWindows();
    AttachXamlTap();

    // Hook all window lifecycle, visibility, cloak (virtual desktops), and geometry transitions.
    // Omit WINEVENT_SKIPOWNPROCESS because ModernStartShell runs inside explorer.exe and must receive
    // events for Desktop (Progman/WorkerW Show Desktop) and File Explorer windows immediately.
    winEventHook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND,
        nullptr, &TaskbarManager::WinEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);
    winEventObjHook_ = SetWinEventHook(
        EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE,
        nullptr, &TaskbarManager::WinEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);
    winEventLocHook_ = SetWinEventHook(
        EVENT_OBJECT_STATECHANGE, EVENT_OBJECT_LOCATIONCHANGE,
        nullptr, &TaskbarManager::WinEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);
    winEventCloakHook_ = SetWinEventHook(
        EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED,
        nullptr, &TaskbarManager::WinEventProc,
        0, 0, WINEVENT_OUTOFCONTEXT);

    SetTimer(notifyHwnd_, kHousekeepTimerId, kTaskbarHousekeepMs, nullptr);
    UpdateMaximizedStates();
    ForceRepositionAllTrays();

    initialized_ = true;
    return true;
}

void TaskbarManager::Shutdown() {
    if (!initialized_ && !notifyHwnd_ && slots_.empty()) {
        return;
    }

    shuttingDown_ = true;
    restoringOriginals_ = true;
    customStyleActive_.store(false);

    if (notifyHwnd_) {
        KillTimer(notifyHwnd_, kAnimTimerId);
        KillTimer(notifyHwnd_, kHousekeepTimerId);
        KillTimer(notifyHwnd_, kPostTapSyncTimerId);
        KillTimer(notifyHwnd_, kMaxSettleTimerId);
    }
    if (animTimerActive_) {
        timeEndPeriod(1);
        animTimerActive_ = false;
    }

    if (winEventHook_) {
        UnhookWinEvent(winEventHook_);
        winEventHook_ = nullptr;
    }
    if (winEventObjHook_) {
        UnhookWinEvent(winEventObjHook_);
        winEventObjHook_ = nullptr;
    }
    if (winEventLocHook_) {
        UnhookWinEvent(winEventLocHook_);
        winEventLocHook_ = nullptr;
    }
    if (winEventCloakHook_) {
        UnhookWinEvent(winEventCloakHook_);
        winEventCloakHook_ = nullptr;
    }
    knownMaximizedHwnds_.clear();
    maxCheckPosted_.store(false);

    if (inExplorerProcess_) {
        DetachXamlTap();
        UnsubclassAllTrays();

        for (auto& slot : slots_) {
            if (slot.trayHwnd && IsWindow(slot.trayHwnd)) {
                ApplyNativeTrayDwmPolicy(slot.trayHwnd, false);
                HMONITOR mon = MonitorFromWindow(slot.trayHwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(mon, &mi) && !slot.autoHidden) {
                    const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
                    const int barH = std::max(24, slot.nativeHeightPx);
                    const bool onTop = (slot.actualRectPx.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
                    const int y = onTop ? mi.rcMonitor.top : (mi.rcMonitor.bottom - barH);
                    SetWindowPos(slot.trayHwnd, nullptr, mi.rcMonitor.left, y, monW, barH,
                                 SWP_NOACTIVATE | SWP_NOZORDER);
                }
            }
            DestroyBackdropSlot(slot);
        }
    }
    slots_.clear();

    if (notifyHwnd_) {
        DestroyWindow(notifyHwnd_);
        notifyHwnd_ = nullptr;
    }
    if (trampolineHook_) {
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
    if (diagView_) {
        UnmapViewOfFile(diagView_);
        diagView_ = nullptr;
    }
    if (diagMapping_) {
        CloseHandle(diagMapping_);
        diagMapping_ = nullptr;
    }

    if (s_instance == this) {
        s_instance = nullptr;
    }
    initialized_ = false;
}

TaskbarManager::EffectiveVisualConfig TaskbarManager::ResolveEffectiveConfig() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    EffectiveVisualConfig eff;
    eff.enabled = config_.enabled;
    eff.centerAlign = config_.centerAlign;
    if (config_.syncWithMenu) {
        eff.backdrop = menuConfig_.backdrop;
        eff.theme = menuConfig_.theme;
        eff.border = menuConfig_.border;
        eff.tintOpacity = menuConfig_.tintOpacity;
        eff.cornerRadiusDip = menuConfig_.windowRadiusDip;
    } else {
        eff.backdrop = config_.backdrop;
        eff.theme = config_.theme;
        eff.border = config_.border;
        eff.tintOpacity = config_.tintOpacity;
        eff.cornerRadiusDip = config_.cornerRadiusDip;
    }
    eff.theme = MenuConfig::ResolveAutoTheme(eff.theme, menuConfig_.autoTheme);
    eff.widthPct = config_.widthPct;
    eff.heightDip = config_.heightDip;
    eff.iconScale = config_.iconScale;
    eff.sideMarginDip = config_.sideMarginDip;
    eff.bottomMarginDip = config_.bottomMarginDip;
    eff.maxMode = config_.maxMode;
    eff.maxBackdrop = config_.maxBackdrop;
    eff.maxOpacity = config_.maxOpacity;
    return eff;
}

bool TaskbarManager::UseFullWidthTransformMode(const EffectiveVisualConfig& eff) const noexcept {
    return eff.enabled &&
           eff.maxMode == TaskbarMaxMode::Flatten &&
           tapAttached_.load() &&
           systemTrayRootCount_.load() > 0;
}

bool TaskbarManager::IsPointInsideVisibleBar(HWND trayHwnd, POINT pt) const {
    if (!inExplorerProcess_ || !initialized_ || !customStyleActive_.load()) return true;

    std::lock_guard<std::mutex> lock(hitRectMutex_);
    auto it = slotBackdropRects_.find(trayHwnd);
    if (it == slotBackdropRects_.end()) return true;
    const RECT& rc = it->second;
    if (rc.right <= rc.left || rc.bottom <= rc.top) return true;
    return PtInRect(&rc, pt) != FALSE;
}

void TaskbarManager::ApplyConfig(const TaskbarConfig& cfg, bool saveToRegistry, bool applyOsSettings) {
    bool marginOrEnableChanged = false;
    bool enabledChanged = false;
    bool xamlScaleChanged = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        const TaskbarConfig prev = config_;
        config_ = cfg;
        config_.Clamp();
        customStyleActive_.store(config_.enabled);

        enabledChanged = (prev.enabled != config_.enabled);
        const bool heightChanged = std::abs(prev.heightDip - config_.heightDip) > 0.25f;
        xamlScaleChanged = heightChanged || std::abs(prev.iconScale - config_.iconScale) > 0.005f;

        marginOrEnableChanged = enabledChanged || heightChanged ||
                                (prev.maxMode != config_.maxMode) ||
                                (prev.centerAlign != config_.centerAlign) ||
                                std::abs(prev.widthPct - config_.widthPct) > 0.25f ||
                                std::abs(prev.sideMarginDip - config_.sideMarginDip) > 0.25f ||
                                std::abs(prev.bottomMarginDip - config_.bottomMarginDip) > 0.25f;
    }

    if (applyOsSettings) {
        config_.ApplySystemSettingsToOS();
    }
    if (saveToRegistry) {
        config_.SaveToRegistry();
    }

    if (!inExplorerProcess_ || !initialized_) return;

    if (enabledChanged) {
        for (auto& slot : slots_) {
            if (slot.trayHwnd && IsWindow(slot.trayHwnd)) {
                ApplyNativeTrayDwmPolicy(slot.trayHwnd, config_.enabled);
            }
        }
        ApplyXamlOverridesOnDispatcher();
    } else if (xamlScaleChanged) {
        ApplyXamlOverridesOnDispatcher();
    }

    if (marginOrEnableChanged) {
        ForceRepositionAllTrays();
    }

    for (auto& slot : slots_) {
        SyncSlotGeometryAndRender(slot, true);
    }
    PublishXamlOffsets(true);

    if (saveToRegistry && notifyHwnd_) {
        SetTimer(notifyHwnd_, kPostTapSyncTimerId, 50, nullptr);
    }
}

void TaskbarManager::SetMenuConfig(const MenuConfig& menuCfg) {
    bool syncActive = false;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        menuConfig_ = menuCfg;
        syncActive = config_.syncWithMenu && config_.enabled;
    }
    if (syncActive && inExplorerProcess_ && initialized_) {
        for (auto& slot : slots_) {
            SyncSlotGeometryAndRender(slot, true);
        }
    }
}

void TaskbarManager::OnStartMenuVisibilityChanged(bool visible, HMONITOR mon) {
    if (!inExplorerProcess_ || !initialized_) return;
    startMenuVisible_.store(visible);

    if (visible) {
        const EffectiveVisualConfig eff = ResolveEffectiveConfig();
        for (auto& slot : slots_) {
            if (!slot.trayHwnd || !IsWindow(slot.trayHwnd)) continue;
            if (mon && slot.monitor != mon && !slot.isPrimary) continue;

            // Ask Windows to raise Shell_TrayWnd into the topmost band (same as native Start Menu),
            // and un-hide temporarily if auto-hide is enabled.
            if (slot.autoHidden) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(slot.monitor, &mi)) {
                    const int dpi = (slot.dpi > 0) ? slot.dpi : 96;
                    const int barH = eff.enabled ? std::clamp(ToPx(eff.heightDip, dpi), 28, 96) : std::max(24, slot.nativeHeightPx);
                    RECT cur{};
                    GetWindowRect(slot.trayHwnd, &cur);
                    const bool onTop = (cur.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
                    const int bottomPx = eff.enabled ? ToPx(eff.bottomMarginDip, dpi) : 0;
                    const int y = onTop ? (mi.rcMonitor.top + bottomPx) : (mi.rcMonitor.bottom - barH - bottomPx);
                    applyingMargins_ = true;
                    SetWindowPos(slot.trayHwnd, HWND_TOPMOST, cur.left, y, 0, 0,
                                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    applyingMargins_ = false;
                    slot.revealedForStartMenu = true;
                }
            } else if (!IsTrayTopmostNative(slot.trayHwnd)) {
                SetWindowPos(slot.trayHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            SyncSlotGeometryAndRender(slot, true);
        }
    } else {
        for (auto& slot : slots_) {
            slot.revealedForStartMenu = false;
            SyncSlotGeometryAndRender(slot, false);
        }
    }
}

void TaskbarManager::SyncFromOS() {
    TaskbarConfig copy;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        copy = config_;
    }
    // SyncSystemSettingsFromOS() calls SHAppBarMessage (cross-thread SendMessage to Shell_TrayWnd),
    // so it MUST NEVER run while holding stateMutex_.
    copy.SyncSystemSettingsFromOS();
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        config_.centerAlign = copy.centerAlign;
        config_.compactIcons = copy.compactIcons;
        config_.searchMode = copy.searchMode;
        config_.showTaskView = copy.showTaskView;
        config_.showWidgets = copy.showWidgets;
        config_.showClockSeconds = copy.showClockSeconds;
        config_.combineMode = copy.combineMode;
        config_.autoHide = copy.autoHide;
    }
}

bool TaskbarManager::GetBottomTaskbarTopPx(HMONITOR mon, LONG& outTopPx) const {
    if (!inExplorerProcess_ || !initialized_ || !mon) return false;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;

    for (const auto& slot : slots_) {
        if (slot.monitor == mon && slot.trayHwnd && IsWindow(slot.trayHwnd)) {
            if (!slot.visible || slot.autoHidden) return false;
            RECT r{};
            if (!GetWindowRect(slot.trayHwnd, &r)) return false;
            const LONG midY = (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2;
            if (r.top > midY && r.top < mi.rcMonitor.bottom - 10) {
                outTopPx = r.top;
                return true;
            }
        }
    }
    return false;
}

void TaskbarManager::ApplyNativeTrayDwmPolicy(HWND trayHwnd, bool customActive) {
    if (!trayHwnd || !IsWindow(trayHwnd)) return;

    auto setAccent = [&](int state, int flags, DWORD gradColor) {
        if (HMODULE hUser = GetModuleHandleW(L"user32.dll")) {
            auto fnAttr = reinterpret_cast<FnSetWindowCompositionAttribute>(
                GetProcAddress(hUser, "SetWindowCompositionAttribute"));
            if (fnAttr) {
                ACCENT_POLICY pol{state, flags, gradColor, 0};
                WINDOWCOMPOSITIONATTRIBDATA data{WCA_ACCENT_POLICY, &pol, sizeof(pol)};
                fnAttr(trayHwnd, &data);
            }
        }
    };

    if (customActive) {
        setAccent(ACCENT_ENABLE_TRANSPARENTGRADIENT, 2, 0x00000000u);
        const DWM_WINDOW_CORNER_PREFERENCE noCorner = DWMWCP_DONOTROUND;
        DwmSetWindowAttribute(trayHwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &noCorner, sizeof(noCorner));
        const DWM_SYSTEMBACKDROP_TYPE noBackdrop = DWMSBT_NONE;
        DwmSetWindowAttribute(trayHwnd, DWMWA_SYSTEMBACKDROP_TYPE, &noBackdrop, sizeof(noBackdrop));
        const COLORREF noBorder = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(trayHwnd, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder));
    } else {
        setAccent(ACCENT_DISABLED, 0, 0);
        const DWM_WINDOW_CORNER_PREFERENCE defCorner = DWMWCP_DEFAULT;
        DwmSetWindowAttribute(trayHwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &defCorner, sizeof(defCorner));
        const DWM_SYSTEMBACKDROP_TYPE defBackdrop = DWMSBT_AUTO;
        DwmSetWindowAttribute(trayHwnd, DWMWA_SYSTEMBACKDROP_TYPE, &defBackdrop, sizeof(defBackdrop));
        const COLORREF defBorder = DWMWA_COLOR_DEFAULT;
        DwmSetWindowAttribute(trayHwnd, DWMWA_BORDER_COLOR, &defBorder, sizeof(defBorder));
        SendNotifyMessageW(trayHwnd, WM_THEMECHANGED, 0, 0);
    }
}

void TaskbarManager::RefreshTrayWindows() {
    std::vector<HWND> foundTrays;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        foundTrays.push_back(primary);
    }
    HWND sec = nullptr;
    while ((sec = FindWindowExW(nullptr, sec, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        foundTrays.push_back(sec);
    }

    // Remove dead tray slots
    for (size_t i = slots_.size(); i > 0; --i) {
        TraySlot& s = slots_[i - 1];
        const bool stillExists = IsWindow(s.trayHwnd) &&
                                 (std::find(foundTrays.begin(), foundTrays.end(), s.trayHwnd) != foundTrays.end());
        if (!stillExists) {
            DestroyBackdropSlot(s);
            slots_.erase(slots_.begin() + (i - 1));
        }
    }

    // Add newly discovered trays
    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    for (HWND tray : foundTrays) {
        auto it = std::find_if(slots_.begin(), slots_.end(), [&](const TraySlot& s) { return s.trayHwnd == tray; });
        if (it == slots_.end()) {
            TraySlot s;
            s.trayHwnd = tray;
            s.isPrimary = (tray == foundTrays[0]);
            s.monitor = MonitorFromWindow(tray, MONITOR_DEFAULTTONEAREST);
            const UINT winDpi = GetDpiForWindow(tray);
            s.dpi = (winDpi > 0) ? static_cast<int>(winDpi) : 96;
            GetWindowRect(tray, &s.actualRectPx);
            const int h = s.actualRectPx.bottom - s.actualRectPx.top;
            if (h >= 24 && h <= 120) {
                s.nativeHeightPx = h;
            } else {
                s.nativeHeightPx = ToPx(48.0f, s.dpi);
            }
            s.visible = (IsWindowVisible(tray) != FALSE);

            s.backdropHwnd = CreateWindowExW(
                WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW |
                    WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                kTaskbarBackdropWindowClass, L"", WS_POPUP,
                s.actualRectPx.left, s.actualRectPx.top,
                std::max(1L, s.actualRectPx.right - s.actualRectPx.left),
                std::max(1L, s.actualRectPx.bottom - s.actualRectPx.top),
                nullptr, nullptr, hInstance_, nullptr);

            if (s.backdropHwnd) {
                MARGINS margins{-1, -1, -1, -1};
                DwmExtendFrameIntoClientArea(s.backdropHwnd, &margins);

                const BOOL useHostBackdrop = TRUE;
                DwmSetWindowAttribute(s.backdropHwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &useHostBackdrop, sizeof(useHostBackdrop));

                const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
                DwmSetWindowAttribute(s.backdropHwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

                const DWM_SYSTEMBACKDROP_TYPE noBackdrop = DWMSBT_NONE;
                DwmSetWindowAttribute(s.backdropHwnd, DWMWA_SYSTEMBACKDROP_TYPE, &noBackdrop, sizeof(noBackdrop));

                const COLORREF noBorder = DWMWA_COLOR_NONE;
                DwmSetWindowAttribute(s.backdropHwnd, DWMWA_BORDER_COLOR, &noBorder, sizeof(noBorder));
            }

            SubclassTrayWindow(tray);
            ApplyNativeTrayDwmPolicy(tray, eff.enabled);
            slots_.push_back(std::move(s));
            SyncSlotGeometryAndRender(slots_.back());
        } else {
            it->monitor = MonitorFromWindow(tray, MONITOR_DEFAULTTONEAREST);
            const UINT winDpi = GetDpiForWindow(tray);
            if (winDpi > 0) it->dpi = static_cast<int>(winDpi);
        }
    }
}

bool TaskbarManager::SubclassTrayWindow(HWND trayHwnd) {
    if (!trayHwnd || !IsWindow(trayHwnd)) return false;

    for (const auto& st : subclassedTrays_) {
        if (st.trayHwnd == trayHwnd && st.installed) return true;
    }

    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(trayHwnd, &pid);
    if (tid == 0 || pid != GetCurrentProcessId()) return false;

    SubclassedTray entry{trayHwnd, tid, false};
    subclassedTrays_.push_back(entry);

    if (tid == GetCurrentThreadId()) {
        if (SetWindowSubclass(trayHwnd, &TaskbarManager::TraySubclassProc, kTaskbarSubclassId,
                              reinterpret_cast<DWORD_PTR>(this))) {
            subclassedTrays_.back().installed = true;
            return true;
        }
        return false;
    }

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&TaskbarManager::TrampolineGetMsgProc), &hMod);

    pendingTrampolineHwnd_ = trayHwnd;
    pendingTrampolineTid_ = tid;
    ResetEvent(subclassAckEvent_);
    trampolineHook_ = SetWindowsHookExW(WH_GETMESSAGE, &TaskbarManager::TrampolineGetMsgProc, hMod, tid);
    if (trampolineHook_) {
        PostMessageW(trayHwnd, msgInstallSubclass_, 0, 0);
        WaitForSingleObject(subclassAckEvent_, 1500);
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
    pendingTrampolineHwnd_ = nullptr;
    pendingTrampolineTid_ = 0;
    return subclassedTrays_.back().installed;
}

void TaskbarManager::UnsubclassAllTrays() {
    bool usedCrossThread = false;
    for (auto& st : subclassedTrays_) {
        if (!st.installed || !st.trayHwnd || !IsWindow(st.trayHwnd)) {
            st.installed = false;
            continue;
        }

        if (st.threadId == GetCurrentThreadId()) {
            RemoveWindowSubclass(st.trayHwnd, &TaskbarManager::TraySubclassProc, kTaskbarSubclassId);
            st.installed = false;
            continue;
        }

        usedCrossThread = true;
        HMODULE hMod = nullptr;
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&TaskbarManager::TrampolineGetMsgProc), &hMod);

        pendingTrampolineHwnd_ = st.trayHwnd;
        pendingTrampolineTid_ = st.threadId;
        ResetEvent(subclassAckEvent_);
        trampolineHook_ = SetWindowsHookExW(WH_GETMESSAGE, &TaskbarManager::TrampolineGetMsgProc, hMod, st.threadId);
        if (trampolineHook_) {
            PostMessageW(st.trayHwnd, msgRemoveSubclass_, 0, 0);
            WaitForSingleObject(subclassAckEvent_, 1500);
            UnhookWindowsHookEx(trampolineHook_);
            trampolineHook_ = nullptr;
        }
        st.installed = false;
    }
    if (usedCrossThread) {
        Sleep(25);
    }
    pendingTrampolineHwnd_ = nullptr;
    pendingTrampolineTid_ = 0;
    subclassedTrays_.clear();
}

LRESULT CALLBACK TaskbarManager::TrampolineGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam) {
    TaskbarManager* self = s_instance;
    if (nCode >= 0 && self && lParam) {
        MSG* msg = reinterpret_cast<MSG*>(lParam);
        if (msg->hwnd == self->pendingTrampolineHwnd_) {
            if (msg->message == self->msgInstallSubclass_) {
                for (auto& st : self->subclassedTrays_) {
                    if (st.trayHwnd == msg->hwnd && !st.installed) {
                        if (SetWindowSubclass(msg->hwnd, &TaskbarManager::TraySubclassProc,
                                              kTaskbarSubclassId, reinterpret_cast<DWORD_PTR>(self))) {
                            st.installed = true;
                        }
                        break;
                    }
                }
                SetEvent(self->subclassAckEvent_);
            } else if (msg->message == self->msgRemoveSubclass_) {
                for (auto& st : self->subclassedTrays_) {
                    if (st.trayHwnd == msg->hwnd && st.installed) {
                        RemoveWindowSubclass(msg->hwnd, &TaskbarManager::TraySubclassProc, kTaskbarSubclassId);
                        st.installed = false;
                        break;
                    }
                }
                SetEvent(self->subclassAckEvent_);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

namespace {

LRESULT HitTestTrayResizeEdge(HWND trayHwnd, LPARAM lParam, const TaskbarManager* self) {
    if (!trayHwnd || !IsWindow(trayHwnd)) return 0;
    RECT rc{};
    if (!GetWindowRect(trayHwnd, &rc)) return 0;
    HMONITOR mon = MonitorFromWindow(trayHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return 0;

    const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
    const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
    if (x < rc.left || x >= rc.right) return 0;
    if (self && !self->IsPointInsideVisibleBar(trayHwnd, POINT{x, (rc.top + rc.bottom) / 2})) {
        return 0;
    }

    const int winDpi = static_cast<int>(GetDpiForWindow(trayHwnd));
    const int dpi = (winDpi > 0) ? winDpi : 96;
    const int edgePx = std::max(5, static_cast<int>(std::lround(6.0f * (static_cast<float>(dpi) / 96.0f))));
    const bool onTop = (rc.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);

    if (!onTop && y >= rc.top - 2 && y <= rc.top + edgePx) {
        return HTTOP;
    }
    if (onTop && y <= rc.bottom + 2 && y >= rc.bottom - edgePx) {
        return HTBOTTOM;
    }
    return 0;
}

} // namespace

LRESULT CALLBACK TaskbarManager::TraySubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {

    auto* self = reinterpret_cast<TaskbarManager*>(dwRefData);
    if (!self || self->shuttingDown_.load()) {
        return DefSubclassProc(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_NCHITTEST: {
        const LRESULT edge = HitTestTrayResizeEdge(hwnd, lParam, self);
        if (edge != 0) {
            return edge;
        }
        break;
    }

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTTOP || LOWORD(lParam) == HTBOTTOM) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZENS));
            return TRUE;
        }
        break;

    case WM_NCLBUTTONDOWN:
        if (wParam == HTTOP || wParam == HTBOTTOM) {
            self->userResizingTray_ = true;
            DefWindowProcW(hwnd, WM_SYSCOMMAND,
                           SC_SIZE | (wParam == HTTOP ? WMSZ_TOP : WMSZ_BOTTOM), lParam);
            self->userResizingTray_ = false;
            return 0;
        }
        break;

    case WM_GETMINMAXINFO: {
        const LRESULT res = DefSubclassProc(hwnd, msg, wParam, lParam);
        if (lParam) {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            const int winDpi = static_cast<int>(GetDpiForWindow(hwnd));
            const int dpi = (winDpi > 0) ? winDpi : 96;
            mmi->ptMinTrackSize.y = ToPx(32.0f, dpi);
            mmi->ptMaxTrackSize.y = std::max(mmi->ptMaxTrackSize.y, static_cast<LONG>(ToPx(96.0f, dpi)));
        }
        return res;
    }

    case WM_SIZING: {
        auto* r = reinterpret_cast<RECT*>(lParam);
        if (r) {
            const int winDpi = static_cast<int>(GetDpiForWindow(hwnd));
            const int dpi = (winDpi > 0) ? winDpi : 96;
            const int minH = ToPx(32.0f, dpi);
            const int maxH = ToPx(64.0f, dpi);
            RECT cur{};
            GetWindowRect(hwnd, &cur);
            r->left = cur.left;
            r->right = cur.right;
            if (self->userResizingTray_) {
                const int rawH = static_cast<int>(r->bottom - r->top);
                const int clampedH = std::clamp(rawH, minH, maxH);
                if (wParam == WMSZ_TOP) {
                    r->bottom = cur.bottom;
                    r->top = r->bottom - clampedH;
                } else {
                    r->top = cur.top;
                    r->bottom = r->top + clampedH;
                }
                {
                    std::lock_guard<std::mutex> lock(self->stateMutex_);
                    self->config_.heightDip = std::clamp(ToDip(clampedH, dpi), 32.0f, 64.0f);
                }
                if (self->notifyHwnd_) {
                    PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 1, reinterpret_cast<LPARAM>(hwnd));
                }
            } else {
                const EffectiveVisualConfig eff = self->ResolveEffectiveConfig();
                const int targetH = std::clamp(ToPx(eff.heightDip, dpi), minH, maxH);
                HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                const bool onTop = GetMonitorInfoW(mon, &mi)
                                       ? (cur.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2)
                                       : (wParam == WMSZ_BOTTOM);
                if (onTop) {
                    r->top = cur.top;
                    r->bottom = r->top + targetH;
                } else {
                    r->bottom = cur.bottom;
                    r->top = r->bottom - targetH;
                }
            }
            return TRUE;
        }
        break;
    }

    case WM_EXITSIZEMOVE:
        if (self->userResizingTray_) {
            TaskbarConfig cfgCopy;
            {
                std::lock_guard<std::mutex> lock(self->stateMutex_);
                cfgCopy = self->config_;
            }
            cfgCopy.SaveToRegistry();
            if (self->notifyHwnd_) {
                PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 1, reinterpret_cast<LPARAM>(hwnd));
            }
        }
        break;

    case WM_ERASEBKGND:
        if (self->customStyleActive_.load()) {
            return 1;
        }
        break;

    case WM_WINDOWPOSCHANGING: {
        const LRESULT res = DefSubclassProc(hwnd, msg, wParam, lParam);
        auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
        if (wp && !(wp->flags & SWP_HIDEWINDOW)) {
            // If Windows's native fullscreen manager lowered Shell_TrayWnd out of the TOPMOST band,
            // leave its position/Z-order completely native.
            if (!IsTrayTopmostNative(hwnd) && !self->startMenuVisible_.load()) {
                return res;
            }
            const EffectiveVisualConfig eff = self->ResolveEffectiveConfig();
            const bool customHeight = (std::abs(eff.heightDip - 48.0f) > 0.25f);
            if (!eff.enabled && !customHeight && !self->applyingMargins_.load()) {
                return res;
            }
            float cachedRawBlend = 0.0f;
            {
                std::lock_guard<std::mutex> lock(self->stateMutex_);
                auto itB = self->slotMaxBlends_.find(hwnd);
                if (itB != self->slotMaxBlends_.end()) {
                    cachedRawBlend = itB->second;
                }
            }
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi)) {
                RECT curRect{};
                GetWindowRect(hwnd, &curRect);
                const int winDpi = static_cast<int>(GetDpiForWindow(hwnd));
                const int dpi = (winDpi > 0) ? winDpi : 96;
                const int barH = std::clamp(ToPx(eff.heightDip, dpi), 28, 96);

                const int curW = static_cast<int>(curRect.right - curRect.left);
                const int curH = static_cast<int>(curRect.bottom - curRect.top);
                const int reqW = !(wp->flags & SWP_NOSIZE) ? wp->cx : curW;
                const int reqH = !(wp->flags & SWP_NOSIZE) ? wp->cy : curH;
                const int monW = mi.rcMonitor.right - mi.rcMonitor.left;

                int sidePx = 0;
                int bottomPx = 0;
                int targetW = monW;
                int targetX = mi.rcMonitor.left;

                if (eff.enabled) {
                    sidePx = ToPx(eff.sideMarginDip, dpi);
                    bottomPx = ToPx(eff.bottomMarginDip, dpi);
                    if (eff.maxMode == TaskbarMaxMode::Flatten) {
                        // Glide only the vertical bottom gap during maximize transitions;
                        // keep Shell_TrayWnd width steady so Windows 11 XAML never triggers
                        // a taskbar layout/refresh animation.
                        bottomPx = static_cast<int>(std::lround(Lerp(static_cast<float>(bottomPx), 0.0f, cachedRawBlend)));
                    }

                    if (self->UseFullWidthTransformMode(eff)) {
                        // Keep Shell_TrayWnd at full monitor width; XAML TranslateTransform
                        // slides SystemTrayFrame (and left anchors) cleanly into the floating pill!
                        targetW = monW;
                        targetX = mi.rcMonitor.left;
                    } else {
                        const int maxAvailW = std::max(320, monW - 2 * sidePx);
                        targetW = maxAvailW;
                        if (eff.widthPct < 99.5f) {
                            const int pctW = static_cast<int>(std::lround(static_cast<double>(monW) * (eff.widthPct / 100.0)));
                            targetW = std::clamp(pctW, std::min(360, maxAvailW), maxAvailW);
                        }
                        targetX = mi.rcMonitor.left + (monW - targetW) / 2;
                    }
                }

                const int refY = !(wp->flags & SWP_NOMOVE) ? wp->y : curRect.top;
                const bool onTop = (refY < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
                const bool autoHidden =
                    (!onTop && refY >= mi.rcMonitor.bottom - 8) ||
                    (onTop && (refY + barH) <= mi.rcMonitor.top + 8);

                const int targetY = onTop ? (mi.rcMonitor.top + bottomPx) : (mi.rcMonitor.bottom - barH - bottomPx);
                if (!autoHidden && (sidePx > 0 || bottomPx > 0 || targetW < monW ||
                                    curRect.left != targetX || curRect.top != targetY ||
                                    std::abs(curH - barH) > 0 || std::abs(reqH - barH) > 0 ||
                                    std::abs(curW - targetW) > 0 || std::abs(reqW - targetW) > 0 ||
                                    self->applyingMargins_.load())) {
                    const bool movingOrSizing = !(wp->flags & SWP_NOMOVE) || !(wp->flags & SWP_NOSIZE) || self->applyingMargins_.load();
                    if (movingOrSizing) {
                        const bool sizeChanged = (curW != targetW) || (curH != barH) ||
                                                 (!(wp->flags & SWP_NOSIZE) && (reqW != targetW || reqH != barH));
                        wp->x = targetX;
                        wp->y = targetY;
                        wp->flags &= ~SWP_NOMOVE;
                        if (sizeChanged) {
                            wp->cx = targetW;
                            wp->cy = barH;
                            wp->flags &= ~SWP_NOSIZE;
                        } else {
                            wp->flags |= SWP_NOSIZE;
                        }
                    }
                }
            }
        }
        return res;
    }

    case WM_WINDOWPOSCHANGED:
        if (self->notifyHwnd_) {
            PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 0, reinterpret_cast<LPARAM>(hwnd));
        }
        break;

    case WM_THEMECHANGED:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
    case WM_DWMCOMPOSITIONCHANGED:
        if (self->customStyleActive_.load()) {
            self->ApplyNativeTrayDwmPolicy(hwnd, true);
            if (self->notifyHwnd_) {
                PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 1, reinterpret_cast<LPARAM>(hwnd));
            }
        }
        break;

    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (self->notifyHwnd_) {
            PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 2, reinterpret_cast<LPARAM>(hwnd));
        }
        break;

    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, &TaskbarManager::TraySubclassProc, uIdSubclass);
        for (auto& st : self->subclassedTrays_) {
            if (st.trayHwnd == hwnd) st.installed = false;
        }
        if (self->notifyHwnd_) {
            PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 2, 0);
        }
        break;
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK TaskbarManager::BackdropWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCALCSIZE && wParam == TRUE) return 0;
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK TaskbarManager::NotifyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TaskbarManager* self = s_instance;
    if (self && hwnd == self->notifyHwnd_) {
        return self->HandleNotifyMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TaskbarManager::HandleNotifyMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (shuttingDown_.load()) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_APP_TRAY_SYNC: {
        if (wParam == 3) {
            maxCheckPosted_.store(false);
            UpdateMaximizedStates();
            if (lParam != 0) {
                // Short trailing settle check catches OS transitions that complete
                // a few ms after MINIMIZESTART/HIDE/Win+D without polling.
                SetTimer(hwnd, kMaxSettleTimerId, 35, nullptr);
            }
            return 0;
        }
        if (wParam == 2) {
            SyncFromOS();
            RefreshTrayWindows();
            UpdateMaximizedStates();
        }
        if (wParam == 1) {
            ApplyXamlOverridesOnDispatcher();
        }
        if (wParam == 4) {
            SetTimer(hwnd, kPostTapSyncTimerId, 35, nullptr);
            return 0;
        }
        HWND targetTray = reinterpret_cast<HWND>(lParam);
        for (auto& slot : slots_) {
            if (!targetTray || slot.trayHwnd == targetTray) {
                SyncSlotGeometryAndRender(slot);
            }
        }
        if (wParam == 2) {
            PublishXamlOffsets(true);
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kAnimTimerId) {
            StepAnimations();
        } else if (wParam == kMaxSettleTimerId) {
            KillTimer(notifyHwnd_, kMaxSettleTimerId);
            UpdateMaximizedStates();
        } else if (wParam == kPostTapSyncTimerId) {
            KillTimer(notifyHwnd_, kPostTapSyncTimerId);
            ForceRepositionAllTrays();
            ApplyXamlOverridesOnDispatcher();
            for (auto& s : slots_) {
                SyncSlotGeometryAndRender(s, false);
            }
            PublishXamlOffsets(true);
            RequestHitCacheRefresh();
        } else if (wParam == kHousekeepTimerId) {
            RefreshTrayWindows();
            UpdateMaximizedStates();
            const EffectiveVisualConfig eff = ResolveEffectiveConfig();
            const bool customHeight = (std::abs(eff.heightDip - 48.0f) > 0.25f);
            if (eff.enabled || customHeight) {
                bool needHeightReassert = false;
                for (auto& s : slots_) {
                    const bool lowered = !IsTrayTopmostNative(s.trayHwnd);
                    s.trayLoweredByOs = lowered;
                    if (lowered && !startMenuVisible_.load()) {
                        if (s.backdropHwnd && IsWindowVisible(s.backdropHwnd)) {
                            ShowWindow(s.backdropHwnd, SW_HIDE);
                        }
                        continue;
                    }
                    if (s.trayHwnd && IsWindow(s.trayHwnd)) {
                        RECT tr{};
                        if (!s.autoHidden && GetWindowRect(s.trayHwnd, &tr)) {
                            const int dpi = (s.dpi > 0) ? s.dpi : 96;
                            const int wantH = std::clamp(ToPx(eff.heightDip, dpi), 28, 96);
                            const int curH = static_cast<int>(tr.bottom - tr.top);
                            if (std::abs(curH - wantH) > 1) {
                                needHeightReassert = true;
                            }
                        }
                        if (eff.enabled && s.backdropHwnd && IsWindow(s.backdropHwnd) &&
                            (GetWindow(s.trayHwnd, GW_HWNDNEXT) != s.backdropHwnd || needHeightReassert)) {
                            SyncSlotGeometryAndRender(s, false);
                        }
                    }
                }
                if (needHeightReassert) {
                    ForceRepositionAllTrays();
                    ApplyXamlOverridesOnDispatcher();
                    for (auto& s : slots_) {
                        SyncSlotGeometryAndRender(s, false);
                    }
                }
            }
        }
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void CALLBACK TaskbarManager::WinEventProc(
    HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject,
    LONG idChild, DWORD, DWORD) {

    TaskbarManager* self = s_instance;
    if (!self || self->shuttingDown_.load() || !self->notifyHwnd_) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    if (!hwnd || hwnd == self->notifyHwnd_) return;

    // Ignore our own taskbar backdrop windows & Shell_TrayWnd so our animations never self-trigger.
    for (const auto& s : self->slots_) {
        if (hwnd == s.backdropHwnd || hwnd == s.trayHwnd) return;
    }

    const bool wasTrackedMax = (self->knownMaximizedHwnds_.find(hwnd) != self->knownMaximizedHwnds_.end());

    // High-frequency location/state events only matter if the window is NOW maximized
    // OR was previously maximized (just un-maximized / snapped / dragged off).
    if (event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_STATECHANGE) {
        if (!wasTrackedMax && !IsZoomed(hwnd)) return;
    } else if (event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE) {
        // Only care about destroy/hide if it was a maximized window or a top-level app window
        if (!wasTrackedMax && GetAncestor(hwnd, GA_ROOT) != hwnd) return;
    }

    const bool needSettle = (event == EVENT_SYSTEM_FOREGROUND ||
                             event == EVENT_SYSTEM_MINIMIZESTART ||
                             event == EVENT_SYSTEM_MINIMIZEEND ||
                             event == EVENT_OBJECT_HIDE ||
                             event == EVENT_OBJECT_SHOW ||
                             event == EVENT_OBJECT_CLOAKED ||
                             event == EVENT_OBJECT_UNCLOAKED ||
                             event == EVENT_OBJECT_DESTROY);

    if (!self->maxCheckPosted_.exchange(true)) {
        PostMessageW(self->notifyHwnd_, WM_APP_TRAY_SYNC, 3, needSettle ? 1 : 0);
    } else if (needSettle) {
        SetTimer(self->notifyHwnd_, kMaxSettleTimerId, 35, nullptr);
    }
}

bool TaskbarManager::EnsureBackdropSurface(TraySlot& slot, int needW, int needH) {
    if (!slot.backdropHwnd || !d3dDevice_ || !d2dCtx_ || !dxgiFactory_) return false;

    const int targetCapW = std::max(256, ((needW + 255) / 256) * 256);
    const int targetCapH = std::max(96, ((needH + 31) / 32) * 32);

    if (slot.swapChain && slot.swapCapW >= needW && slot.swapCapH >= needH) {
        return true;
    }

    slot.compSlot.reset();
    slot.targetBitmap.Reset();
    slot.swapChain.Reset();
    slot.dcompTarget.Reset();
    slot.dcompVisual.Reset();
    slot.dcompEffect.Reset();

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = static_cast<UINT>(targetCapW);
    scDesc.Height = static_cast<UINT>(targetCapH);
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(dxgiFactory_->CreateSwapChainForComposition(
            d3dDevice_, &scDesc, nullptr, slot.swapChain.GetAddressOf())) ||
        !slot.swapChain) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGISurface> dxgiSurface;
    if (FAILED(slot.swapChain->GetBuffer(0, IID_PPV_ARGS(dxgiSurface.GetAddressOf())))) {
        return false;
    }

    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(slot.dpi), static_cast<float>(slot.dpi));

    if (FAILED(d2dCtx_->CreateBitmapFromDxgiSurface(dxgiSurface.Get(), &bp, slot.targetBitmap.GetAddressOf()))) {
        return false;
    }

    slot.swapCapW = targetCapW;
    slot.swapCapH = targetCapH;

    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    if (compHost_ && compHost_->IsAvailable()) {
        if (!compHost_->CreateWindowSlot(
                slot.backdropHwnd, slot.swapChain.Get(),
                static_cast<float>(needW), static_cast<float>(needH),
                eff.cornerRadiusDip * (slot.dpi / 96.0f),
                eff.backdrop, slot.compSlot)) {
            return false;
        }
    } else if (dcompDevice_) {
        dcompDevice_->CreateTargetForHwnd(slot.backdropHwnd, FALSE, slot.dcompTarget.GetAddressOf());
        dcompDevice_->CreateVisual(slot.dcompVisual.GetAddressOf());
        dcompDevice_->CreateEffectGroup(slot.dcompEffect.GetAddressOf());
        if (slot.dcompTarget && slot.dcompVisual && slot.dcompEffect) {
            slot.dcompVisual->SetContent(slot.swapChain.Get());
            slot.dcompVisual->SetEffect(slot.dcompEffect.Get());
            slot.dcompTarget->SetRoot(slot.dcompVisual.Get());
            dcompDevice_->Commit();
        }
    }

    return true;
}

void TaskbarManager::DestroyBackdropSlot(TraySlot& slot) {
    slot.compSlot.reset();
    slot.dcompEffect.Reset();
    slot.dcompVisual.Reset();
    slot.dcompTarget.Reset();
    slot.targetBitmap.Reset();
    slot.swapChain.Reset();
    slot.swapCapW = 0;
    slot.swapCapH = 0;
    if (slot.backdropHwnd) {
        DestroyWindow(slot.backdropHwnd);
        slot.backdropHwnd = nullptr;
    }
}

void TaskbarManager::ForceRepositionAllTrays() {
    if (!inExplorerProcess_) return;
    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    applyingMargins_ = true;
    bool anyRepositioned = false;
    for (auto& slot : slots_) {
        if (!slot.trayHwnd || !IsWindow(slot.trayHwnd)) continue;
        if (!IsTrayTopmostNative(slot.trayHwnd) && !startMenuVisible_.load()) continue;
        HMONITOR mon = MonitorFromWindow(slot.trayHwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(mon, &mi)) continue;

        const int winDpi = static_cast<int>(GetDpiForWindow(slot.trayHwnd));
        if (winDpi > 0) slot.dpi = winDpi;
        const int dpi = (slot.dpi > 0) ? slot.dpi : 96;

        RECT cur{};
        GetWindowRect(slot.trayHwnd, &cur);
        if (!eff.enabled && cur.bottom - cur.top >= 24 && cur.bottom - cur.top <= 120) {
            slot.nativeHeightPx = cur.bottom - cur.top;
        }

        const bool onTop = (cur.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
        int barH = std::clamp(ToPx(eff.heightDip, dpi), 28, 96);
        const int monW = mi.rcMonitor.right - mi.rcMonitor.left;
        int targetX = mi.rcMonitor.left;
        int targetW = monW;
        int y = onTop ? mi.rcMonitor.top : (mi.rcMonitor.bottom - barH);

        if (eff.enabled) {
            const int sidePx = ToPx(eff.sideMarginDip, dpi);
            int bottomPx = ToPx(eff.bottomMarginDip, dpi);
            if (eff.maxMode == TaskbarMaxMode::Flatten) {
                bottomPx = static_cast<int>(std::lround(Lerp(
                    static_cast<float>(bottomPx), 0.0f, slot.maxBlend)));
            }
            if (UseFullWidthTransformMode(eff)) {
                targetW = monW;
                targetX = mi.rcMonitor.left;
            } else {
                const int maxAvailW = std::max(320, monW - 2 * sidePx);
                targetW = maxAvailW;
                if (eff.widthPct < 99.5f) {
                    const int pctW = static_cast<int>(std::lround(static_cast<double>(monW) * (eff.widthPct / 100.0)));
                    targetW = std::clamp(pctW, std::min(360, maxAvailW), maxAvailW);
                }
                targetX = mi.rcMonitor.left + (monW - targetW) / 2;
            }
            y = onTop ? (mi.rcMonitor.top + bottomPx) : (mi.rcMonitor.bottom - barH - bottomPx);
        }

        const bool sizeChanged = ((cur.right - cur.left) != targetW || (cur.bottom - cur.top) != barH);
        if (cur.left != targetX || cur.top != y || sizeChanged) {
            anyRepositioned = true;
            SetWindowPos(slot.trayHwnd, nullptr, targetX, y, targetW, barH,
                         SWP_NOACTIVATE | SWP_NOZORDER | (sizeChanged ? 0 : SWP_NOSIZE));
        }
    }
    applyingMargins_ = false;
    if (anyRepositioned) {
        RequestHitCacheRefresh();
    }
}

void TaskbarManager::RequestHitCacheRefresh() {
    if (!cacheNotifyHwnd_ || shuttingDown_.load()) return;
    const ULONGLONG now = GetTickCount64();
    if (now - lastCacheNotifyTick_ < 60) return;
    lastCacheNotifyTick_ = now;
    PostMessageW(cacheNotifyHwnd_, WM_APP_REFRESH_START_CACHE, 0, 0);
}

void TaskbarManager::SyncSlotGeometryAndRender(TraySlot& slot, bool forceRender) {
    if (!slot.trayHwnd || !IsWindow(slot.trayHwnd) || !slot.backdropHwnd) return;

    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    if (!eff.enabled) {
        if (IsWindowVisible(slot.backdropHwnd)) {
            ShowWindow(slot.backdropHwnd, SW_HIDE);
        }
        slot.sysTrayShiftDip = 0.0f;
        slot.leftShiftDip = 0.0f;
        {
            std::lock_guard<std::mutex> lock(hitRectMutex_);
            slotBackdropRects_.erase(slot.trayHwnd);
        }
        RECT r{};
        if (GetWindowRect(slot.trayHwnd, &r)) {
            slot.actualRectPx = r;
            const int w = std::max(1, static_cast<int>(r.right - r.left));
            const int h = std::max(1, static_cast<int>(r.bottom - r.top));
            if (diagView_ && slot.isPrimary) {
                diagView_->configHeightDip = eff.heightDip;
                diagView_->dpi = slot.dpi;
                diagView_->trayW = w;
                diagView_->trayH = h;
                diagView_->trayTop = r.top;
                diagView_->trayBottom = r.bottom;
                diagView_->backdropW = 0;
                diagView_->backdropH = 0;
                diagView_->xamlFrameH = lastXamlFrameH_;
                diagView_->xamlFrameActualH = lastXamlFrameActualH_;
                diagView_->tapAttached = tapAttached_.load() ? 1 : 0;
                diagView_->fullWidthMode = 0;
                diagView_->sysTrayOffsetX = 0.0f;
            }
        }
        return;
    }

    // Follow Windows's native fullscreen taskbar behavior: whenever Windows's own RudeWindow
    // manager strips WS_EX_TOPMOST from Shell_TrayWnd (e.g. during a fullscreen game or video),
    // hide our topmost Acrylic backdrop immediately so it never overlays or flickers the game.
    // The instant Windows restores WS_EX_TOPMOST (leaving fullscreen / going to Desktop), show it again!
    const bool trayTopmost = IsTrayTopmostNative(slot.trayHwnd);
    slot.trayLoweredByOs = !trayTopmost;
    if (!trayTopmost && !startMenuVisible_.load()) {
        if (IsWindowVisible(slot.backdropHwnd)) {
            ShowWindow(slot.backdropHwnd, SW_HIDE);
        }
        return;
    }

    RECT r{};
    if (!GetWindowRect(slot.trayHwnd, &r)) return;
    slot.actualRectPx = r;

    const int w = std::max(1, static_cast<int>(r.right - r.left));
    const int h = std::max(1, static_cast<int>(r.bottom - r.top));
    if (h >= 24 && h <= 120) {
        slot.nativeHeightPx = h;
    }

    HMONITOR mon = MonitorFromWindow(slot.trayHwnd, MONITOR_DEFAULTTONEAREST);
    slot.monitor = mon;
    const UINT winDpi = GetDpiForWindow(slot.trayHwnd);
    if (winDpi > 0) slot.dpi = static_cast<int>(winDpi);

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    bool autoHidden = false;
    bool onTop = false;
    int monW = w;
    RECT flatRect = r;
    RECT pillRect = r;
    const bool fwMode = UseFullWidthTransformMode(eff);
    if (GetMonitorInfoW(mon, &mi)) {
        onTop = (r.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
        autoHidden = (!onTop && r.top >= mi.rcMonitor.bottom - 8) ||
                     (onTop && r.bottom <= mi.rcMonitor.top + 8);
        monW = std::max(1L, mi.rcMonitor.right - mi.rcMonitor.left);
        flatRect.left = mi.rcMonitor.left;
        flatRect.right = mi.rcMonitor.right;
        flatRect.top = onTop ? mi.rcMonitor.top : (mi.rcMonitor.bottom - h);
        flatRect.bottom = onTop ? (mi.rcMonitor.top + h) : mi.rcMonitor.bottom;
        if (fwMode) {
            const int dpi = (slot.dpi > 0) ? slot.dpi : 96;
            const int sidePx = ToPx(eff.sideMarginDip, dpi);
            const int maxAvailW = std::max(320, monW - 2 * sidePx);
            int pillW = maxAvailW;
            if (eff.widthPct < 99.5f) {
                const int pctW = static_cast<int>(std::lround(static_cast<double>(monW) * (eff.widthPct / 100.0)));
                pillW = std::clamp(pctW, std::min(360, maxAvailW), maxAvailW);
            }
            pillRect.left = mi.rcMonitor.left + (monW - pillW) / 2;
            pillRect.right = pillRect.left + pillW;
            pillRect.top = r.top;
            pillRect.bottom = r.bottom;
        }
    }
    slot.autoHidden = autoHidden;
    slot.visible = (IsWindowVisible(slot.trayHwnd) != FALSE) && !autoHidden && w > 8 && h > 8;

    RECT targetBackdrop = pillRect;
    if (eff.maxMode == TaskbarMaxMode::Flatten && slot.maxBlend > 0.001f) {
        const float b = std::clamp(slot.maxBlend, 0.0f, 1.0f);
        targetBackdrop.left = static_cast<LONG>(std::lround(Lerp(static_cast<float>(pillRect.left), static_cast<float>(flatRect.left), b)));
        targetBackdrop.right = static_cast<LONG>(std::lround(Lerp(static_cast<float>(pillRect.right), static_cast<float>(flatRect.right), b)));
        // Vertical position matches Shell_TrayWnd (which glides smoothly via SWP_NOSIZE) for exact pixel lockstep.
        targetBackdrop.top = r.top;
        targetBackdrop.bottom = r.bottom;
    }
    slot.backdropRectPx = targetBackdrop;
    {
        std::lock_guard<std::mutex> lock(hitRectMutex_);
        slotBackdropRects_[slot.trayHwnd] = targetBackdrop;
    }
    if (fwMode && monW > 0) {
        const int rightGapPx = std::max(0, static_cast<int>(flatRect.right - targetBackdrop.right));
        const int leftGapPx = std::max(0, static_cast<int>(targetBackdrop.left - flatRect.left));
        const int dpi = (slot.dpi > 0) ? slot.dpi : 96;
        slot.sysTrayShiftDip = -ToDip(rightGapPx, dpi);
        slot.leftShiftDip = ToDip(leftGapPx, dpi);
    } else {
        slot.sysTrayShiftDip = 0.0f;
        slot.leftShiftDip = 0.0f;
    }
    PublishXamlOffsets(false);

    const int bw = std::max(1, static_cast<int>(targetBackdrop.right - targetBackdrop.left));
    const int bh = std::max(1, static_cast<int>(targetBackdrop.bottom - targetBackdrop.top));

    if (!slot.visible) {
        if (IsWindowVisible(slot.backdropHwnd)) {
            ShowWindow(slot.backdropHwnd, SW_HIDE);
        }
        return;
    }

    const int allocW = (eff.maxMode == TaskbarMaxMode::Flatten) ? std::max(bw, monW) : bw;
    if (!EnsureBackdropSurface(slot, allocW, bh)) return;

    RECT bcur{};
    GetWindowRect(slot.backdropHwnd, &bcur);
    const bool zOrderWrong = (GetWindow(slot.trayHwnd, GW_HWNDNEXT) != slot.backdropHwnd);
    const bool needShow = (IsWindowVisible(slot.backdropHwnd) == FALSE);
    const bool geomDiff = (bcur.left != targetBackdrop.left || bcur.top != targetBackdrop.top ||
                           (bcur.right - bcur.left) != bw || (bcur.bottom - bcur.top) != bh);

    if (zOrderWrong || needShow || geomDiff) {
        SetWindowPos(slot.backdropHwnd, slot.trayHwnd,
                     targetBackdrop.left, targetBackdrop.top, bw, bh,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    RenderBackdrop(slot, forceRender || needShow || geomDiff);

    if (diagView_ && slot.isPrimary) {
        int brW = 0;
        int brH = 0;
        struct FindBrCtx {
            HWND parent;
            int* w;
            int* h;
        } fctx{slot.trayHwnd, &brW, &brH};
        EnumChildWindows(slot.trayHwnd, [](HWND child, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<FindBrCtx*>(lp);
            if (GetParent(child) != c->parent) return TRUE;
            wchar_t cls[128]{};
            if (GetClassNameW(child, cls, 128) > 0 &&
                wcsstr(cls, L"DesktopWindowContentBridge") != nullptr) {
                RECT cr{};
                if (GetWindowRect(child, &cr)) {
                    *c->w = static_cast<int>(cr.right - cr.left);
                    *c->h = static_cast<int>(cr.bottom - cr.top);
                }
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&fctx));

        diagView_->configHeightDip = eff.heightDip;
        diagView_->dpi = slot.dpi;
        diagView_->trayW = w;
        diagView_->trayH = h;
        diagView_->trayTop = r.top;
        diagView_->trayBottom = r.bottom;
        diagView_->backdropW = bw;
        diagView_->backdropH = bh;
        diagView_->bridgeW = brW;
        diagView_->bridgeH = brH;
        diagView_->xamlFrameH = lastXamlFrameH_;
        diagView_->xamlFrameActualH = lastXamlFrameActualH_;
        diagView_->tapAttached = tapAttached_.load() ? 1 : 0;
        diagView_->fullWidthMode = fwMode ? 1 : 0;
        diagView_->sysTrayCount = systemTrayRootCount_.load();
        diagView_->widgetsCount = widgetsRootCount_.load();
        diagView_->repeaterCount = repeaterCount_.load();
        diagView_->runIndCount = runningIndicatorCount_.load();
    }
}

void TaskbarManager::PublishXamlOffsets(bool forceDispatch) {
    if (shuttingDown_.load() || !tapAttached_.load() || !xamlDispatcher_) return;

    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    const bool fwActive = UseFullWidthTransformMode(eff) && !restoringOriginals_.load();

    XamlOffsetState nextState;
    nextState.active = fwActive;
    nextState.centerAlign = eff.centerAlign;
    bool havePrimary = false;
    nextState.monitors.reserve(slots_.size());
    for (const auto& s : slots_) {
        const int dpi = (s.dpi > 0) ? s.dpi : 96;
        const float scale = static_cast<float>(dpi) / 96.0f;
        float monWidthDip = 0.0f;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (s.monitor && GetMonitorInfoW(s.monitor, &mi)) {
            monWidthDip = ToDip(static_cast<int>(mi.rcMonitor.right - mi.rcMonitor.left), dpi);
        }
        const float sysShift = fwActive ? s.sysTrayShiftDip : 0.0f;
        const float leftShift = fwActive ? s.leftShiftDip : 0.0f;
        nextState.monitors.push_back(MonitorOffsetEntry{monWidthDip, scale, sysShift, leftShift});
        if (s.isPrimary || !havePrimary) {
            nextState.primarySysTrayShiftDip = sysShift;
            nextState.primaryLeftShiftDip = leftShift;
            havePrimary = true;
        }
    }

    const bool changed = forceDispatch ||
                         (nextState.active != lastDispatchedActive_) ||
                         (nextState.centerAlign != lastDispatchedCenter_) ||
                         (std::abs(nextState.primarySysTrayShiftDip - lastDispatchedSysTrayShift_) > 0.05f) ||
                         (std::abs(nextState.primaryLeftShiftDip - lastDispatchedLeftShift_) > 0.05f) ||
                         (nextState.monitors.size() > 1);
    if (!changed) return;

    lastDispatchedActive_ = nextState.active;
    lastDispatchedCenter_ = nextState.centerAlign;
    lastDispatchedSysTrayShift_ = nextState.primarySysTrayShiftDip;
    lastDispatchedLeftShift_ = nextState.primaryLeftShiftDip;

    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        targetXamlOffsets_ = std::move(nextState);
    }

    if (xamlOffsetDispatchPending_.exchange(true)) {
        return;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::UI::Core::ICoreDispatcher> disp;
    if (FAILED(xamlDispatcher_.As(&disp)) || !disp) {
        xamlOffsetDispatchPending_.store(false);
        return;
    }

    auto cb = Microsoft::WRL::Make<XamlDispCallback>([this]() {
        xamlOffsetDispatchPending_.store(false);
        if (shuttingDown_.load()) return;
        ApplyAllSlideTransformsOnXamlThread();
    });
    if (cb) {
        Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncAction> act;
        if (FAILED(disp->RunAsync(ABI::Windows::UI::Core::CoreDispatcherPriority_High, cb.Get(), act.GetAddressOf()))) {
            xamlOffsetDispatchPending_.store(false);
        }
    } else {
        xamlOffsetDispatchPending_.store(false);
    }
}

void TaskbarManager::RenderBackdrop(TraySlot& slot, bool forceRender) {
    if (!d2dCtx_ || !slot.targetBitmap || !slot.swapChain) return;

    const EffectiveVisualConfig eff = ResolveEffectiveConfig();
    if (!eff.enabled || !slot.visible || (slot.trayLoweredByOs && !startMenuVisible_.load())) return;

    const int wPx = std::max(1, static_cast<int>(slot.backdropRectPx.right - slot.backdropRectPx.left));
    const int hPx = std::max(1, static_cast<int>(slot.backdropRectPx.bottom - slot.backdropRectPx.top));
    const float scale = static_cast<float>(slot.dpi) / 96.0f;
    const float wDip = ToDip(wPx, slot.dpi);
    const float hDip = ToDip(hPx, slot.dpi);

    const float blend = std::clamp(slot.maxBlend, 0.0f, 1.0f);
    const bool useDyn = (eff.maxMode != TaskbarMaxMode::Keep);
    const BackdropStyle activeBd = (useDyn && blend >= 0.5f) ? eff.maxBackdrop : eff.backdrop;
    const float curOpacity = useDyn ? Lerp(eff.tintOpacity, eff.maxOpacity, blend) : eff.tintOpacity;
    const float curRadiusDip = (eff.maxMode == TaskbarMaxMode::Flatten)
                                   ? Lerp(eff.cornerRadiusDip, 0.0f, blend)
                                   : eff.cornerRadiusDip;
    const float clampedRadiusDip = std::min(curRadiusDip, std::min(wDip, hDip) * 0.5f);
    const float radiusPx = clampedRadiusDip * scale;

    uint64_t renderHash = 1469598103934665603ULL;
    auto hashCombine = [&](uint64_t v) {
        renderHash ^= v;
        renderHash *= 1099511628211ULL;
    };
    hashCombine(static_cast<uint64_t>(activeBd));
    hashCombine(static_cast<uint64_t>(eff.theme));
    hashCombine(static_cast<uint64_t>(eff.border));
    hashCombine(static_cast<uint64_t>(std::lround(curOpacity * 1000.0f)));
    hashCombine(static_cast<uint64_t>(std::lround(clampedRadiusDip * 100.0f)));
    hashCombine(static_cast<uint64_t>(slot.dpi));

    if (!forceRender && slot.lastRenderW == wPx && slot.lastRenderH == hPx && slot.lastRenderHash == renderHash) {
        return;
    }
    slot.lastRenderW = wPx;
    slot.lastRenderH = hPx;
    slot.lastRenderHash = renderHash;

    if (compHost_ && compHost_->IsAvailable() && slot.compSlot) {
        compHost_->UpdateSlot(
            slot.compSlot.get(), activeBd,
            static_cast<float>(wPx), static_cast<float>(hPx),
            radiusPx, 1.0f);
    } else if (slot.dcompEffect && dcompDevice_) {
        slot.dcompEffect->SetOpacity(1.0f);
        dcompDevice_->Commit();
    }

    const ThemeColors pal = GetThemeColors(eff.theme);
    const float effectiveWash = (activeBd == BackdropStyle::Solid)
                                    ? std::max(0.94f, curOpacity)
                                    : (pal.isLight && activeBd != BackdropStyle::Clear
                                           ? std::max(0.76f, curOpacity)
                                           : curOpacity);

    d2dCtx_->SetTarget(slot.targetBitmap.Get());
    d2dCtx_->SetDpi(static_cast<float>(slot.dpi), static_cast<float>(slot.dpi));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, wDip, hDip), D2D1_ANTIALIAS_MODE_ALIASED);

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bgBrush;
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash), &bgBrush);
    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, wDip, hDip), bgBrush.Get());

    if (eff.border != BorderStyle::None) {
        const float rimAlpha = (eff.border == BorderStyle::Crisp) ? 0.22f : 0.10f;
        const D2D1_COLOR_F rimColor = (eff.border == BorderStyle::Accent)
                                          ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.78f)
                                          : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, rimAlpha);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> rimBrush;
        d2dCtx_->CreateSolidColorBrush(rimColor, &rimBrush);
        const float br = std::max(0.0f, clampedRadiusDip - 0.5f);
        d2dCtx_->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, wDip - 0.6f, hDip - 0.6f), br, br),
            rimBrush.Get(), 1.0f);
    }

    d2dCtx_->PopAxisAlignedClip();
    d2dCtx_->EndDraw();
    slot.swapChain->Present(0, 0);
}

void TaskbarManager::UpdateMaximizedStates() {
    if (!inExplorerProcess_ || slots_.empty()) return;

    struct EnumState {
        std::vector<HMONITOR> maxMonitors;
        std::unordered_set<HWND> maxHwnds;
        HWND desktopHost = nullptr;
    } state;
    state.desktopHost = FindDesktopDefViewHost();

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* st = reinterpret_cast<EnumState*>(lParam);
        // EnumWindows runs strictly front-to-back in Z-order. In Show Desktop (Win+D) mode,
        // Windows raises the Desktop host (WorkerW/Progman owning SHELLDLL_DefView) above app
        // windows without minimizing all of them — stop here so hidden apps behind Desktop don't count!
        if (st->desktopHost && hwnd == st->desktopHost) {
            return FALSE;
        }

        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        if (!IsZoomed(hwnd)) return TRUE;

        const LONG ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
        if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;

        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            return TRUE;
        }

        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
            wcsncmp(cls, L"ModernStart_", 12) == 0) {
            return TRUE;
        }

        st->maxHwnds.insert(hwnd);
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (std::find(st->maxMonitors.begin(), st->maxMonitors.end(), mon) == st->maxMonitors.end()) {
            st->maxMonitors.push_back(mon);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&state));

    knownMaximizedHwnds_ = std::move(state.maxHwnds);

    LARGE_INTEGER nowLi{};
    QueryPerformanceCounter(&nowLi);
    const double nowSec = static_cast<double>(nowLi.QuadPart) * qpcFreqInv_;

    bool needTimer = false;
    const bool menuOpen = startMenuVisible_.load();

    std::vector<HWND> backdropsToHide;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        for (auto& slot : slots_) {
            const bool lowered = !IsTrayTopmostNative(slot.trayHwnd);
            const bool wasLowered = slot.trayLoweredByOs;
            slot.trayLoweredByOs = lowered;
            if (lowered && !menuOpen && slot.backdropHwnd && IsWindowVisible(slot.backdropHwnd)) {
                backdropsToHide.push_back(slot.backdropHwnd);
            } else if (wasLowered && !lowered) {
                slot.lastRenderHash = 0;
            }
            slotMaxBlends_[slot.trayHwnd] = slot.maxBlend;
        }
    }
    for (HWND bh : backdropsToHide) {
        ShowWindow(bh, SW_HIDE);
    }

    for (auto& slot : slots_) {
        if (!slot.trayLoweredByOs && slot.lastRenderHash == 0) {
            SyncSlotGeometryAndRender(slot, true);
        }
        const bool isMax = std::find(state.maxMonitors.begin(), state.maxMonitors.end(), slot.monitor) != state.maxMonitors.end();
        if (isMax != slot.monitorMaximized) {
            slot.monitorMaximized = isMax;
            slot.maxBlendFrom = slot.maxBlend;
            slot.maxBlendTo = isMax ? 1.0f : 0.0f;
            slot.maxBlendStartSec = nowSec;
            if (!slot.trayLoweredByOs || menuOpen) {
                needTimer = true;
            }
        } else if (std::abs(slot.maxBlend - slot.maxBlendTo) > 0.002f && (!slot.trayLoweredByOs || menuOpen)) {
            needTimer = true;
        }
    }

    if (needTimer && notifyHwnd_ && !animTimerActive_) {
        timeBeginPeriod(1);
        animTimerActive_ = true;
        SetTimer(notifyHwnd_, kAnimTimerId, kTaskbarAnimTimerMs, nullptr);
    }
}

void TaskbarManager::StepAnimations() {
    LARGE_INTEGER nowLi{};
    QueryPerformanceCounter(&nowLi);
    const double nowSec = static_cast<double>(nowLi.QuadPart) * qpcFreqInv_;
    const EffectiveVisualConfig eff = ResolveEffectiveConfig();

    bool stillAnimating = false;
    const bool menuOpen = startMenuVisible_.load();
    for (auto& slot : slots_) {
        if (slot.trayLoweredByOs && !menuOpen) {
            slot.maxBlend = slot.maxBlendTo;
            continue;
        }
        if (std::abs(slot.maxBlend - slot.maxBlendTo) > 0.001f) {
            const float rawT = static_cast<float>((nowSec - slot.maxBlendStartSec) / kDynamicAnimSec);
            if (rawT >= 1.0f) {
                slot.maxBlend = slot.maxBlendTo;
            } else {
                slot.maxBlend = Lerp(slot.maxBlendFrom, slot.maxBlendTo, EaseInOutCubic(rawT));
                stillAnimating = true;
            }
            {
                std::lock_guard<std::mutex> lock(stateMutex_);
                slotMaxBlends_[slot.trayHwnd] = slot.maxBlend;
            }
            if (eff.maxMode == TaskbarMaxMode::Flatten) {
                if (eff.enabled && slot.trayHwnd && IsWindow(slot.trayHwnd) && !slot.autoHidden) {
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    RECT cur{};
                    if (GetMonitorInfoW(slot.monitor, &mi) && GetWindowRect(slot.trayHwnd, &cur)) {
                        const int dpi = (slot.dpi > 0) ? slot.dpi : 96;
                        const int barH = std::max(24, static_cast<int>(cur.bottom - cur.top));
                        const bool onTop = (cur.top < (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2);
                        const int bottomPx = static_cast<int>(std::lround(Lerp(
                            static_cast<float>(ToPx(eff.bottomMarginDip, dpi)), 0.0f,
                            slot.maxBlend)));
                        const int trayY = onTop ? (mi.rcMonitor.top + bottomPx)
                                                : (mi.rcMonitor.bottom - barH - bottomPx);
                        // Move Shell_TrayWnd ONLY vertically with SWP_NOSIZE so Windows 11 XAML
                        // never receives a horizontal WM_SIZE or replays its taskbar refresh animation!
                        if (cur.top != trayY) {
                            applyingMargins_ = true;
                            SetWindowPos(slot.trayHwnd, nullptr, cur.left, trayY, 0, 0,
                                         SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
                            applyingMargins_ = false;
                        }
                    }
                }
                SyncSlotGeometryAndRender(slot, true);
            } else {
                RenderBackdrop(slot, true);
            }
        }
    }

    if (!stillAnimating && animTimerActive_) {
        animTimerActive_ = false;
        timeEndPeriod(1);
        if (notifyHwnd_) KillTimer(notifyHwnd_, kAnimTimerId);
        RequestHitCacheRefresh();
    }
}

bool TaskbarManager::AttachXamlTap() {
    wchar_t modulePath[MAX_PATH]{};
    if (GetModuleFileNameW(hInstance_, modulePath, MAX_PATH) == 0) return false;
    std::wstring tapPath(modulePath);
    const size_t slash = tapPath.find_last_of(L"\\/");
    tapPath = ((slash != std::wstring::npos) ? tapPath.substr(0, slash + 1) : L"") + kTapDllName;

    if (GetFileAttributesW(tapPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }

    tapModule_ = LoadLibraryW(tapPath.c_str());
    if (!tapModule_) return false;

    fnTapAttach_ = reinterpret_cast<FnTapAttachHost>(GetProcAddress(tapModule_, "Tap_AttachHost"));
    fnTapUnadvise_ = reinterpret_cast<FnTapUnadviseOnXamlThread>(GetProcAddress(tapModule_, "Tap_UnadviseOnXamlThread"));
    fnTapDetach_ = reinterpret_cast<FnTapDetachHost>(GetProcAddress(tapModule_, "Tap_DetachHost"));
    if (!fnTapAttach_ || !fnTapDetach_) return false;

    fnTapAttach_(this);

    if (attachThread_.joinable()) {
        attachThread_.join();
    }
    attachThread_ = std::thread([this, tapPath]() {
        if (shuttingDown_.load()) return;
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        HMODULE hXaml = GetModuleHandleW(L"Windows.UI.Xaml.dll");
        if (!hXaml) hXaml = LoadLibraryW(L"Windows.UI.Xaml.dll");
        if (hXaml && !shuttingDown_.load()) {
            using FnInitDiag = HRESULT(WINAPI*)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, CLSID, LPCWSTR);
            auto fnInit = reinterpret_cast<FnInitDiag>(GetProcAddress(hXaml, "InitializeXamlDiagnosticsEx"));
            if (fnInit) {
                for (int attempt = 0; attempt < 10 && !shuttingDown_.load() && !tapAttached_.load(); ++attempt) {
                    const HRESULT hr = fnInit(
                        L"VisualDiagConnection1", GetCurrentProcessId(),
                        L"Windows.UI.Xaml.dll", tapPath.c_str(), CLSID_ModernStartTap, nullptr);
                    if (SUCCEEDED(hr) || tapAttached_.load()) {
                        break;
                    }
                    for (int s = 0; s < 5 && !shuttingDown_.load() && !tapAttached_.load(); ++s) {
                        Sleep(50);
                    }
                }
            }
        }
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
    });

    return true;
}

void TaskbarManager::DetachXamlTap() {
    if (attachThread_.joinable()) {
        attachThread_.join();
    }
    if (fnTapDetach_) {
        fnTapDetach_(this);
    }
    bool cleanedOnXamlThread = false;
    if (tapAttached_.load()) {
        cleanedOnXamlThread = RunOnXamlThreadSync([this]() {
            ClearTrackedXamlNodesOnXamlThread(true);
            if (fnTapUnadvise_) {
                fnTapUnadvise_();
            }
            std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
            xamlSite_.Reset();
            xamlDiag_.Reset();
        }, 2500);
    }
    tapAttached_ = false;
    {
        std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
        xamlDispatcher_.Reset();
        if (!cleanedOnXamlThread) {
            xamlDiag_.Reset();
            xamlSite_.Reset();
            xamlNodes_.clear();
            xamlParents_.clear();
            xamlButtonRoots_.clear();
        }
    }
    if (tapModule_) {
        FreeLibrary(tapModule_);
        tapModule_ = nullptr;
    }
    fnTapAttach_ = nullptr;
    fnTapUnadvise_ = nullptr;
    fnTapDetach_ = nullptr;
}

void TaskbarManager::OnXamlSiteAttached(IUnknown* site, IVisualTreeService*, IXamlDiagnostics* diag) {
    if (shuttingDown_.load()) return;

    Microsoft::WRL::ComPtr<IInspectable> disp;
    if (diag) {
        diag->GetDispatcher(disp.GetAddressOf());
    }
    {
        std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
        xamlSite_ = site;
        xamlDiag_ = diag;
        xamlDispatcher_ = disp;
        taskbarFrameHandle_ = 0;
        xamlNodes_.clear();
        xamlParents_.clear();
        xamlButtonRoots_.clear();
    }
    systemTrayRootCount_.store(0);
    widgetsRootCount_.store(0);
    repeaterCount_.store(0);
    runningIndicatorCount_.store(0);
    xamlOffsetDispatchPending_.store(false);
    tapAttached_ = true;
    if (notifyHwnd_) {
        PostMessageW(notifyHwnd_, WM_APP_TRAY_SYNC, 1, 0);
        SetTimer(notifyHwnd_, kPostTapSyncTimerId, 140, nullptr);
    }
}

bool TaskbarManager::IsInsideButtonRootLocked(InstanceHandle handle) const {
    InstanceHandle cur = handle;
    for (int depth = 0; depth < 24 && cur != 0; ++depth) {
        if (xamlButtonRoots_.find(cur) != xamlButtonRoots_.end()) {
            return true;
        }
        auto it = xamlParents_.find(cur);
        if (it == xamlParents_.end() || it->second == cur) break;
        cur = it->second;
    }
    return false;
}

bool TaskbarManager::IsAncestorLocked(InstanceHandle ancestor, InstanceHandle descendant) const {
    if (ancestor == 0 || descendant == 0 || ancestor == descendant) return false;
    InstanceHandle cur = descendant;
    for (int depth = 0; depth < 32 && cur != 0; ++depth) {
        auto it = xamlParents_.find(cur);
        if (it == xamlParents_.end() || it->second == cur) break;
        cur = it->second;
        if (cur == ancestor) return true;
    }
    return false;
}

bool TaskbarManager::HasTrackedAncestorLocked(InstanceHandle handle, bool TrackedXamlNode::*flag) const {
    InstanceHandle cur = handle;
    for (int depth = 0; depth < 32 && cur != 0; ++depth) {
        auto pit = xamlParents_.find(cur);
        if (pit == xamlParents_.end() || pit->second == cur) break;
        cur = pit->second;
        auto nit = xamlNodes_.find(cur);
        if (nit != xamlNodes_.end() && (nit->second.*flag)) {
            return true;
        }
    }
    return false;
}

void TaskbarManager::OnXamlElementAdded(
    InstanceHandle parent, InstanceHandle handle,
    const wchar_t* type, const wchar_t* name, uint32_t numChildren) {

    if (shuttingDown_.load() || !xamlDiag_) return;

    bool insideButton = false;
    bool hasSysTrayAncestor = false;
    bool hasWidgetsAncestor = false;
    bool hasRepeaterAncestor = false;
    {
        std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
        xamlParents_[handle] = parent;
        if (IsButtonRootElement(type, name)) {
            xamlButtonRoots_.insert(handle);
        }
        insideButton = IsInsideButtonRootLocked(handle);
        hasSysTrayAncestor = HasTrackedAncestorLocked(handle, &TrackedXamlNode::isSystemTrayRoot);
        hasWidgetsAncestor = HasTrackedAncestorLocked(handle, &TrackedXamlNode::isWidgetsRoot);
        hasRepeaterAncestor = HasTrackedAncestorLocked(handle, &TrackedXamlNode::isTaskbarRepeater);
    }

    const bool isLeafBg = !insideButton && IsLeafBackgroundName(name);
    const bool isContainerBg = !insideButton && IsContainerBackgroundName(name);
    const bool isFrame = IsTaskbarFrameName(type, name);
    const bool isIcon = IsTaskbarIconName(name);
    const bool isTrayRoot = IsTrayRootName(type, name);
    const bool isTrayItem = IsTrayItemName(type, name);
    const bool isClockStack = IsClockStackName(type, name);
    const bool isTrayContainer = isTrayRoot || isTrayItem;
    const bool isSysTrayRoot = !hasSysTrayAncestor && IsSystemTrayRootName(type, name);
    const bool isWidgetsRoot = !hasWidgetsAncestor && IsWidgetsRootName(type, name);
    const bool isRepeater = !hasRepeaterAncestor && IsTaskbarRepeaterName(name);
    const bool isRunInd = IsRunningIndicatorName(name);
    const bool isBtnPanel = IsButtonPanelName(type, name);
    const bool isMenuFlyout = (type && wcsstr(type, L"MenuFlyoutPresenter") != nullptr);
    if (isFrame) {
        taskbarFrameHandle_ = handle;
    }
    if (!isLeafBg && !isContainerBg && !isFrame && !isIcon && !isTrayContainer &&
        !isSysTrayRoot && !isWidgetsRoot && !isRepeater && !isRunInd && !isMenuFlyout) {
        return;
    }

    Microsoft::WRL::ComPtr<IInspectable> insp;
    if (FAILED(xamlDiag_->GetIInspectableFromHandle(handle, insp.GetAddressOf())) || !insp) {
        return;
    }

    TrackedXamlNode node;
    node.handle = handle;
    node.element = insp;
    node.hideWholeElement = isLeafBg && (numChildren == 0);
    node.clearBackgroundOnly = isContainerBg || (isLeafBg && !node.hideWholeElement);
    node.isTaskbarFrame = isFrame;
    node.isTaskbarIcon = isIcon;
    node.isTrayContainer = isTrayContainer;
    node.isTrayRoot = isTrayRoot;
    node.isButtonPanel = isBtnPanel;
    node.isRunningIndicator = isRunInd;
    node.isSystemTrayRoot = isSysTrayRoot;
    node.isWidgetsRoot = isWidgetsRoot;
    node.isTaskbarRepeater = isRepeater;
    node.isClockStack = isClockStack;
    node.isMenuFlyoutPresenter = isMenuFlyout;

    if (isFrame || isTrayContainer || isIcon || isRunInd) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
        if (SUCCEEDED(insp.As(&fe)) && fe) {
            double h = 0.0, minH = 0.0, maxH = 0.0;
            if (SUCCEEDED(fe->get_Height(&h))) node.origHeight = h;
            if (SUCCEEDED(fe->get_MinHeight(&minH))) node.origMinHeight = minH;
            if (SUCCEEDED(fe->get_MaxHeight(&maxH))) node.origMaxHeight = maxH;
            ABI::Windows::UI::Xaml::VerticalAlignment va = ABI::Windows::UI::Xaml::VerticalAlignment_Stretch;
            if (SUCCEEDED(fe->get_VerticalAlignment(&va))) {
                node.origVertAlign = static_cast<int>(va);
            }
            ABI::Windows::UI::Xaml::Thickness m{};
            if (SUCCEEDED(fe->get_Margin(&m))) {
                node.origMarginL = m.Left;
                node.origMarginT = m.Top;
                node.origMarginR = m.Right;
                node.origMarginB = m.Bottom;
                node.hasOrigMargin = true;
            }
        }
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IControl> ctrl;
        if (SUCCEEDED(insp.As(&ctrl)) && ctrl) {
            ABI::Windows::UI::Xaml::VerticalAlignment vca = ABI::Windows::UI::Xaml::VerticalAlignment_Stretch;
            if (SUCCEEDED(ctrl->get_VerticalContentAlignment(&vca))) {
                node.origVertContentAlign = static_cast<int>(vca);
                node.hasOrigVertContentAlign = true;
            }
        }
    }
    if (isIcon || isSysTrayRoot || isWidgetsRoot || isRepeater) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> xfUie;
        if (SUCCEEDED(insp.As(&xfUie)) && xfUie) {
            ABI::Windows::Foundation::Point pt{0.0f, 0.0f};
            if (SUCCEEDED(xfUie->get_RenderTransformOrigin(&pt))) {
                node.origOriginX = pt.X;
                node.origOriginY = pt.Y;
            }
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> xf;
            if (SUCCEEDED(xfUie->get_RenderTransform(xf.GetAddressOf())) && xf) {
                node.origTransform = xf;
            }
            if (isSysTrayRoot && diagView_) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IRectangleGeometry> clip;
                const bool hasClip = SUCCEEDED(xfUie->get_Clip(clip.GetAddressOf())) && clip != nullptr;
                diagView_->sysTrayHasClip = hasClip ? 1 : 0;
                diagView_->sysTrayHasOrigXf = node.origTransform ? 1 : 0;
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> stFe;
                double aw = 0.0;
                if (SUCCEEDED(insp.As(&stFe)) && stFe && SUCCEEDED(stFe->get_ActualWidth(&aw))) {
                    diagView_->sysTrayActualW = static_cast<float>(aw);
                }
            }
        }
    }

    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> uie;
    if (SUCCEEDED(insp.As(&uie)) && uie) {
        uie->get_Opacity(&node.origOpacity);
        ABI::Windows::UI::Xaml::Visibility vis = ABI::Windows::UI::Xaml::Visibility_Visible;
        uie->get_Visibility(&vis);
        node.origVisibility = static_cast<int>(vis);
    }

    if (node.clearBackgroundOnly) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IBorder> border;
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IPanel> panel;
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IControl> ctrl;
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> brush;
        if (SUCCEEDED(insp.As(&border)) && border) {
            border->get_Background(brush.GetAddressOf());
        } else if (SUCCEEDED(insp.As(&panel)) && panel) {
            panel->get_Background(brush.GetAddressOf());
        } else if (SUCCEEDED(insp.As(&ctrl)) && ctrl) {
            ctrl->get_Background(brush.GetAddressOf());
        }
        node.origBrush = brush;
    }

    if (node.hideWholeElement) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElementStatics> uieStatics;
        if (SUCCEEDED(RoGetActivationFactory(
                Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_Xaml_UIElement).Get(),
                IID_PPV_ARGS(uieStatics.GetAddressOf()))) && uieStatics) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyObject2> dep2;
            if (SUCCEEDED(insp.As(&dep2)) && dep2) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> opProp;
                if (SUCCEEDED(uieStatics->get_OpacityProperty(opProp.GetAddressOf())) && opProp) {
                    auto cb = Microsoft::WRL::Make<PropChangedCallback>(
                        [this](ABI::Windows::UI::Xaml::IDependencyObject* sender) {
                            if (!customStyleActive_.load() || restoringOriginals_.load()) return;
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> u;
                            if (SUCCEEDED(sender->QueryInterface(IID_PPV_ARGS(u.GetAddressOf()))) && u) {
                                double curOp = 0.0;
                                if (SUCCEEDED(u->get_Opacity(&curOp)) && curOp > 0.001) {
                                    u->put_Opacity(0.0);
                                }
                            }
                        });
                    if (cb) {
                        dep2->RegisterPropertyChangedCallback(opProp.Get(), cb.Get(), &node.opacityToken);
                    }
                }
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> visProp;
                if (SUCCEEDED(uieStatics->get_VisibilityProperty(visProp.GetAddressOf())) && visProp) {
                    auto cb = Microsoft::WRL::Make<PropChangedCallback>(
                        [this](ABI::Windows::UI::Xaml::IDependencyObject* sender) {
                            if (!customStyleActive_.load() || restoringOriginals_.load()) return;
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> u;
                            if (SUCCEEDED(sender->QueryInterface(IID_PPV_ARGS(u.GetAddressOf()))) && u) {
                                ABI::Windows::UI::Xaml::Visibility vis = ABI::Windows::UI::Xaml::Visibility_Collapsed;
                                if (SUCCEEDED(u->get_Visibility(&vis)) && vis != ABI::Windows::UI::Xaml::Visibility_Collapsed) {
                                    u->put_Visibility(ABI::Windows::UI::Xaml::Visibility_Collapsed);
                                }
                            }
                        });
                    if (cb) {
                        dep2->RegisterPropertyChangedCallback(visProp.Get(), cb.Get(), &node.visibilityToken);
                    }
                }
            }
        }
    }

    if (node.isTaskbarFrame || node.isTrayRoot) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElementStatics> feStatics;
        if (SUCCEEDED(RoGetActivationFactory(
                Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_Xaml_FrameworkElement).Get(),
                IID_PPV_ARGS(feStatics.GetAddressOf()))) && feStatics) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyObject2> dep2;
            if (SUCCEEDED(insp.As(&dep2)) && dep2) {
                auto makeHeightWatchCb = [this, isFrameNode = node.isTaskbarFrame]() {
                    return Microsoft::WRL::Make<PropChangedCallback>(
                        [this, isFrameNode](ABI::Windows::UI::Xaml::IDependencyObject* sender) {
                            if (restoringOriginals_.load() || shuttingDown_.load()) return;
                            const EffectiveVisualConfig eff = ResolveEffectiveConfig();
                            if (!eff.enabled && std::abs(eff.heightDip - 48.0f) <= 0.25f) return;
                            const double wantH = std::clamp(static_cast<double>(eff.heightDip), 32.0, 64.0);
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
                            if (SUCCEEDED(sender->QueryInterface(IID_PPV_ARGS(fe.GetAddressOf()))) && fe) {
                                double curH = 0.0;
                                double curMin = 0.0;
                                const bool hDrift = SUCCEEDED(fe->get_Height(&curH)) && (std::isnan(curH) || std::abs(curH - wantH) > 0.25);
                                const double wantMin = isFrameNode ? wantH : 0.0;
                                const bool minDrift = SUCCEEDED(fe->get_MinHeight(&curMin)) && std::abs(curMin - wantMin) > 0.25;
                                if ((hDrift || minDrift) && notifyHwnd_) {
                                    PostMessageW(notifyHwnd_, WM_APP_TRAY_SYNC, 4, 0);
                                }
                            }
                        });
                };
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> hProp;
                if (SUCCEEDED(feStatics->get_HeightProperty(hProp.GetAddressOf())) && hProp) {
                    if (auto cb = makeHeightWatchCb()) {
                        dep2->RegisterPropertyChangedCallback(hProp.Get(), cb.Get(), &node.heightToken);
                    }
                }
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> minHProp;
                if (SUCCEEDED(feStatics->get_MinHeightProperty(minHProp.GetAddressOf())) && minHProp) {
                    if (auto cb = makeHeightWatchCb()) {
                        dep2->RegisterPropertyChangedCallback(minHProp.Get(), cb.Get(), &node.minHeightToken);
                    }
                }
            }
        }
    }

    {
        std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
        if (node.isSystemTrayRoot) systemTrayRootCount_.fetch_add(1);
        if (node.isWidgetsRoot) widgetsRootCount_.fetch_add(1);
        if (node.isTaskbarRepeater) repeaterCount_.fetch_add(1);
        if (node.isRunningIndicator) runningIndicatorCount_.fetch_add(1);
        xamlNodes_[handle] = std::move(node);
        if (diagView_) {
            diagView_->xamlNodeCount = static_cast<int>(xamlNodes_.size());
            diagView_->sysTrayCount = systemTrayRootCount_.load();
            diagView_->widgetsCount = widgetsRootCount_.load();
            diagView_->repeaterCount = repeaterCount_.load();
            diagView_->runIndCount = runningIndicatorCount_.load();
        }
    }
    if (notifyHwnd_ && !shuttingDown_.load()) {
        PostMessageW(notifyHwnd_, WM_APP_TRAY_SYNC, isMenuFlyout ? 1 : 4, 0);
    }
}

void TaskbarManager::OnXamlElementRemoved(InstanceHandle handle) {
    bool erased = false;
    {
        std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
        auto it = xamlNodes_.find(handle);
        if (it != xamlNodes_.end()) {
            if (it->second.isSystemTrayRoot) systemTrayRootCount_.fetch_sub(1);
            if (it->second.isWidgetsRoot) widgetsRootCount_.fetch_sub(1);
            if (it->second.isTaskbarRepeater) repeaterCount_.fetch_sub(1);
            if (it->second.isRunningIndicator) runningIndicatorCount_.fetch_sub(1);
            xamlNodes_.erase(it);
            erased = true;
        }
        xamlParents_.erase(handle);
        xamlButtonRoots_.erase(handle);
        if (diagView_) {
            diagView_->xamlNodeCount = static_cast<int>(xamlNodes_.size());
            diagView_->sysTrayCount = systemTrayRootCount_.load();
            diagView_->widgetsCount = widgetsRootCount_.load();
            diagView_->repeaterCount = repeaterCount_.load();
            diagView_->runIndCount = runningIndicatorCount_.load();
        }
    }
    if (erased && notifyHwnd_ && !shuttingDown_.load()) {
        PostMessageW(notifyHwnd_, WM_APP_TRAY_SYNC, 4, 0);
    }
}

void TaskbarManager::OnXamlElementStateChanged(InstanceHandle, VisualElementState, const wchar_t*) {
    // Visual state transitions (hover/press) must not re-apply overrides or interrupt native button animations.
}

void TaskbarManager::ApplyElementOverrideOnXamlThread(TrackedXamlNode& node, bool customActive) {
    if (!node.element) return;

    if (node.hideWholeElement) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> uie;
        if (SUCCEEDED(node.element.As(&uie)) && uie) {
            if (customActive) {
                uie->put_Opacity(0.0);
                uie->put_Visibility(ABI::Windows::UI::Xaml::Visibility_Collapsed);
            } else {
                uie->put_Visibility(static_cast<ABI::Windows::UI::Xaml::Visibility>(node.origVisibility));
                uie->put_Opacity(node.origOpacity);
            }
        }
    } else if (node.clearBackgroundOnly) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IBrush> targetBrush;
        if (!customActive && node.origBrush) {
            node.origBrush.As(&targetBrush);
        }
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IBorder> border;
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IPanel> panel;
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IControl> ctrl;
        if (SUCCEEDED(node.element.As(&border)) && border) {
            border->put_Background(targetBrush.Get());
        } else if (SUCCEEDED(node.element.As(&panel)) && panel) {
            panel->put_Background(targetBrush.Get());
        } else if (SUCCEEDED(node.element.As(&ctrl)) && ctrl) {
            ctrl->put_Background(targetBrush.Get());
        }
    }

    if (node.isTaskbarFrame || node.isTaskbarIcon || node.isTrayContainer || node.isRunningIndicator) {
        const EffectiveVisualConfig eff = ResolveEffectiveConfig();
        const bool applyHeight = !restoringOriginals_.load() && (eff.enabled || std::abs(eff.heightDip - 48.0f) > 0.25f);
        const bool applyIconScale = !restoringOriginals_.load() && (eff.enabled || std::abs(eff.iconScale - 1.0f) > 0.005f);
        if (node.isTaskbarFrame) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
            if (SUCCEEDED(node.element.As(&fe)) && fe) {
                if (applyHeight) {
                    const double targetH = std::clamp(static_cast<double>(eff.heightDip), 32.0, 64.0);
                    fe->put_MinHeight(0.0);
                    fe->put_MaxHeight(targetH);
                    node.modifiedMaxHeight = true;
                    fe->put_MinHeight(targetH);
                    fe->put_Height(targetH);
                    fe->put_VerticalAlignment(ABI::Windows::UI::Xaml::VerticalAlignment_Center);
                    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> uieFrame;
                    if (SUCCEEDED(node.element.As(&uieFrame)) && uieFrame) {
                        uieFrame->InvalidateMeasure();
                    }
                } else {
                    fe->put_MinHeight(0.0);
                    if (node.modifiedMaxHeight) {
                        fe->put_MaxHeight(node.origMaxHeight);
                        node.modifiedMaxHeight = false;
                    }
                    fe->put_MinHeight(node.origMinHeight);
                    fe->put_Height(node.origHeight);
                    fe->put_VerticalAlignment(static_cast<ABI::Windows::UI::Xaml::VerticalAlignment>(node.origVertAlign));
                }
                double curH = -1.0, curActualH = -1.0;
                if (SUCCEEDED(fe->get_Height(&curH))) {
                    lastXamlFrameH_ = static_cast<float>(curH);
                }
                if (SUCCEEDED(fe->get_ActualHeight(&curActualH))) {
                    lastXamlFrameActualH_ = static_cast<float>(curActualH);
                }
                if (diagView_) {
                    diagView_->xamlFrameH = lastXamlFrameH_;
                    diagView_->xamlFrameActualH = lastXamlFrameActualH_;
                }
            }
        }
        if (node.isTrayContainer) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
            if (SUCCEEDED(node.element.As(&fe)) && fe) {
                if (applyHeight) {
                    const double targetH = std::clamp(static_cast<double>(eff.heightDip), 32.0, 64.0);
                    fe->put_MinHeight(0.0);
                    fe->put_MaxHeight(targetH);
                    node.modifiedMaxHeight = true;
                    if (node.isTrayRoot || (!node.isClockStack && (targetH < 46.0 || (!std::isnan(node.origHeight) && node.origHeight > targetH)))) {
                        fe->put_Height(targetH);
                    }
                    fe->put_VerticalAlignment(ABI::Windows::UI::Xaml::VerticalAlignment_Center);
                    if (node.isButtonPanel && node.hasOrigMargin) {
                        const ABI::Windows::UI::Xaml::Thickness wantM =
                            (targetH < 46.0)
                                ? ABI::Windows::UI::Xaml::Thickness{node.origMarginL, 0.0, node.origMarginR, 0.0}
                                : ABI::Windows::UI::Xaml::Thickness{node.origMarginL, node.origMarginT, node.origMarginR, node.origMarginB};
                        fe->put_Margin(wantM);
                    }
                } else {
                    fe->put_MinHeight(node.origMinHeight);
                    if (node.modifiedMaxHeight) {
                        fe->put_MaxHeight(node.origMaxHeight);
                        node.modifiedMaxHeight = false;
                    }
                    fe->put_Height(node.origHeight);
                    fe->put_VerticalAlignment(static_cast<ABI::Windows::UI::Xaml::VerticalAlignment>(node.origVertAlign));
                    if (node.isButtonPanel && node.hasOrigMargin) {
                        fe->put_Margin(ABI::Windows::UI::Xaml::Thickness{
                            node.origMarginL, node.origMarginT, node.origMarginR, node.origMarginB});
                    }
                }
            }
            if (node.hasOrigVertContentAlign) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IControl> ctrl;
                if (SUCCEEDED(node.element.As(&ctrl)) && ctrl) {
                    const auto wantVca = applyHeight
                                             ? ABI::Windows::UI::Xaml::VerticalAlignment_Center
                                             : static_cast<ABI::Windows::UI::Xaml::VerticalAlignment>(node.origVertContentAlign);
                    ctrl->put_VerticalContentAlignment(wantVca);
                }
            }
        }
        if (node.isRunningIndicator) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> indFe;
            if (SUCCEEDED(node.element.As(&indFe)) && indFe) {
                const double targetH = std::clamp(static_cast<double>(eff.heightDip), 32.0, 64.0);
                if (applyHeight && targetH < 46.0) {
                    indFe->put_VerticalAlignment(ABI::Windows::UI::Xaml::VerticalAlignment_Bottom);
                    if (node.hasOrigMargin) {
                        indFe->put_Margin(ABI::Windows::UI::Xaml::Thickness{
                            node.origMarginL, 0.0, node.origMarginR, 2.0});
                    }
                } else {
                    indFe->put_VerticalAlignment(static_cast<ABI::Windows::UI::Xaml::VerticalAlignment>(node.origVertAlign));
                    if (node.hasOrigMargin) {
                        indFe->put_Margin(ABI::Windows::UI::Xaml::Thickness{
                            node.origMarginL, node.origMarginT, node.origMarginR, node.origMarginB});
                    }
                }
            }
        }
        if (node.isTaskbarIcon) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> iconFe;
            if (SUCCEEDED(node.element.As(&iconFe)) && iconFe) {
                const auto wantAlign = applyHeight
                                           ? ABI::Windows::UI::Xaml::VerticalAlignment_Center
                                           : static_cast<ABI::Windows::UI::Xaml::VerticalAlignment>(node.origVertAlign);
                ABI::Windows::UI::Xaml::VerticalAlignment curAlign = wantAlign;
                if (FAILED(iconFe->get_VerticalAlignment(&curAlign)) || curAlign != wantAlign) {
                    iconFe->put_VerticalAlignment(wantAlign);
                }
                if (node.hasOrigMargin) {
                    const ABI::Windows::UI::Xaml::Thickness wantM =
                        applyHeight
                            ? ABI::Windows::UI::Xaml::Thickness{node.origMarginL, 0.0, node.origMarginR, 0.0}
                            : ABI::Windows::UI::Xaml::Thickness{node.origMarginL, node.origMarginT, node.origMarginR, node.origMarginB};
                    iconFe->put_Margin(wantM);
                }
            }
            const float wantScale = applyIconScale ? eff.iconScale : 1.0f;
            if (std::abs(node.appliedIconScale - wantScale) > 0.002f) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> uie;
                if (SUCCEEDED(node.element.As(&uie)) && uie) {
                    if (applyIconScale && std::abs(eff.iconScale - 1.0f) > 0.005f) {
                        Microsoft::WRL::ComPtr<IInspectable> stInsp;
                        if (SUCCEEDED(RoActivateInstance(
                                Microsoft::WRL::Wrappers::HStringReference(
                                    RuntimeClass_Windows_UI_Xaml_Media_ScaleTransform).Get(),
                                stInsp.GetAddressOf())) && stInsp) {
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IScaleTransform> st;
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> xf;
                            if (SUCCEEDED(stInsp.As(&st)) && st &&
                                SUCCEEDED(stInsp.As(&xf)) && xf) {
                                const double s = std::clamp(static_cast<double>(eff.iconScale), 0.65, 1.35);
                                st->put_ScaleX(s);
                                st->put_ScaleY(s);
                                uie->put_RenderTransformOrigin({0.5f, 0.5f});
                                uie->put_RenderTransform(xf.Get());
                                node.appliedIconScale = wantScale;
                            }
                        }
                    } else {
                        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> origXf;
                        if (node.origTransform) {
                            node.origTransform.As(&origXf);
                        }
                        uie->put_RenderTransformOrigin({node.origOriginX, node.origOriginY});
                        uie->put_RenderTransform(origXf.Get());
                        node.appliedIconScale = wantScale;
                    }
                }
            }
        }
    }

    if (customActive && node.isMenuFlyoutPresenter && !node.menuChecked) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IItemsControl> ic;
        if (SUCCEEDED(node.element.As(&ic)) && ic) {
            Microsoft::WRL::ComPtr<__FIObservableVector_1_IInspectable> obsVec;
            if (SUCCEEDED(ic->get_Items(obsVec.GetAddressOf())) && obsVec) {
                Microsoft::WRL::ComPtr<__FIVector_1_IInspectable> vec;
                if (SUCCEEDED(obsVec.As(&vec)) && vec) {
                    UINT32 count = 0;
                    vec->get_Size(&count);
                    if (count == 0) {
                        if (notifyHwnd_ && !shuttingDown_.load()) {
                            PostMessageW(notifyHwnd_, WM_APP_TRAY_SYNC, 4, 0);
                        }
                        return;
                    }
                    node.menuChecked = true;
                    bool isTaskbarMenu = false;
                    bool alreadyPresent = false;
                    UINT32 insertIdx = count;
                    for (UINT32 i = 0; i < count; ++i) {
                        Microsoft::WRL::ComPtr<IInspectable> item;
                        if (FAILED(vec->GetAt(i, item.GetAddressOf())) || !item) continue;
                        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IMenuFlyoutItem> mfi;
                        if (SUCCEEDED(item.As(&mfi)) && mfi) {
                            HSTRING hs = nullptr;
                            if (SUCCEEDED(mfi->get_Text(&hs)) && hs) {
                                const wchar_t* txt = WindowsGetStringRawBuffer(hs, nullptr);
                                if (ContainsCaseInsensitive(txt, L"Edit Taskbar")) {
                                    alreadyPresent = true;
                                }
                                if (ContainsCaseInsensitive(txt, L"Taskbar settings")) {
                                    isTaskbarMenu = true;
                                    insertIdx = i + 1;
                                } else if (ContainsCaseInsensitive(txt, L"Task Manager")) {
                                    isTaskbarMenu = true;
                                }
                                WindowsDeleteString(hs);
                            }
                        }
                        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> feItem;
                        if (SUCCEEDED(item.As(&feItem)) && feItem) {
                            HSTRING nhs = nullptr;
                            if (SUCCEEDED(feItem->get_Name(&nhs)) && nhs) {
                                const wchar_t* ntxt = WindowsGetStringRawBuffer(nhs, nullptr);
                                if (ContainsCaseInsensitive(ntxt, L"TaskbarSettings") ||
                                    ContainsCaseInsensitive(ntxt, L"TaskManager")) {
                                    isTaskbarMenu = true;
                                }
                                WindowsDeleteString(nhs);
                            }
                        }
                        if (alreadyPresent) break;
                    }

                    if (isTaskbarMenu && !alreadyPresent) {
                        Microsoft::WRL::ComPtr<IInspectable> itemInsp;
                        if (SUCCEEDED(RoActivateInstance(
                                Microsoft::WRL::Wrappers::HStringReference(
                                    RuntimeClass_Windows_UI_Xaml_Controls_MenuFlyoutItem).Get(),
                                itemInsp.GetAddressOf())) && itemInsp) {
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IMenuFlyoutItem> mfi;
                            if (SUCCEEDED(itemInsp.As(&mfi)) && mfi) {
                                mfi->put_Text(
                                    Microsoft::WRL::Wrappers::HStringReference(L"Edit Taskbar").Get());

                                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IMenuFlyoutItem2> mfi2;
                                if (SUCCEEDED(itemInsp.As(&mfi2)) && mfi2) {
                                    Microsoft::WRL::ComPtr<IInspectable> symInsp;
                                    if (SUCCEEDED(RoActivateInstance(
                                            Microsoft::WRL::Wrappers::HStringReference(
                                                RuntimeClass_Windows_UI_Xaml_Controls_SymbolIcon).Get(),
                                            symInsp.GetAddressOf())) && symInsp) {
                                        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::ISymbolIcon> sym;
                                        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IIconElement> iconElem;
                                        if (SUCCEEDED(symInsp.As(&sym)) && sym &&
                                            SUCCEEDED(symInsp.As(&iconElem)) && iconElem) {
                                            sym->put_Symbol(ABI::Windows::UI::Xaml::Controls::Symbol_Edit);
                                            mfi2->put_Icon(iconElem.Get());
                                        }
                                    }
                                }

                                auto clickCb = Microsoft::WRL::Make<MenuFlyoutClickCallback>([]() {
                                    if (HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, kTaskbarEventName)) {
                                        SetEvent(hEvt);
                                        CloseHandle(hEvt);
                                    }
                                });
                                if (clickCb) {
                                    mfi->add_Click(clickCb.Get(), &node.menuClickToken);
                                }
                                insertIdx = std::min(insertIdx, count);
                                if (SUCCEEDED(vec->InsertAt(insertIdx, itemInsp.Get()))) {
                                    node.injectedMenuItem = itemInsp;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

void TaskbarManager::ClearTrackedXamlNodesOnXamlThread(bool restoreOriginals) {
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElementStatics> uieStatics;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> opProp;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> visProp;
    if (SUCCEEDED(RoGetActivationFactory(
            Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_Xaml_UIElement).Get(),
            IID_PPV_ARGS(uieStatics.GetAddressOf()))) && uieStatics) {
        uieStatics->get_OpacityProperty(opProp.GetAddressOf());
        uieStatics->get_VisibilityProperty(visProp.GetAddressOf());
    }

    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElementStatics> feStatics;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> hProp;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyProperty> minHProp;
    if (SUCCEEDED(RoGetActivationFactory(
            Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_Xaml_FrameworkElement).Get(),
            IID_PPV_ARGS(feStatics.GetAddressOf()))) && feStatics) {
        feStatics->get_HeightProperty(hProp.GetAddressOf());
        feStatics->get_MinHeightProperty(minHProp.GetAddressOf());
    }

    std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
    for (auto& kv : xamlNodes_) {
        TrackedXamlNode& node = kv.second;
        if (node.element) {
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IDependencyObject2> dep2;
            if (SUCCEEDED(node.element.As(&dep2)) && dep2) {
                if (opProp && node.opacityToken != 0) {
                    dep2->UnregisterPropertyChangedCallback(opProp.Get(), node.opacityToken);
                    node.opacityToken = 0;
                }
                if (visProp && node.visibilityToken != 0) {
                    dep2->UnregisterPropertyChangedCallback(visProp.Get(), node.visibilityToken);
                    node.visibilityToken = 0;
                }
                if (hProp && node.heightToken != 0) {
                    dep2->UnregisterPropertyChangedCallback(hProp.Get(), node.heightToken);
                    node.heightToken = 0;
                }
                if (minHProp && node.minHeightToken != 0) {
                    dep2->UnregisterPropertyChangedCallback(minHProp.Get(), node.minHeightToken);
                    node.minHeightToken = 0;
                }
            }
            if (node.injectedMenuItem && node.menuClickToken.value != 0) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Controls::IMenuFlyoutItem> mfi;
                if (SUCCEEDED(node.injectedMenuItem.As(&mfi)) && mfi) {
                    mfi->remove_Click(node.menuClickToken);
                }
                node.menuClickToken.value = 0;
                node.injectedMenuItem.Reset();
            }
            if (restoreOriginals) {
                ApplySlideTransformOnXamlThread(node, false, 0.0);
                ApplyElementOverrideOnXamlThread(node, false);
            }
        }
    }
    xamlNodes_.clear();
    xamlParents_.clear();
    xamlButtonRoots_.clear();
    systemTrayRootCount_.store(0);
    widgetsRootCount_.store(0);
    repeaterCount_.store(0);
    runningIndicatorCount_.store(0);
    xamlOffsetDispatchPending_.store(false);
}

void TaskbarManager::ApplySlideTransformOnXamlThread(TrackedXamlNode& node, bool active, double dx) {
    if (!node.element) return;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> uie;
    if (FAILED(node.element.As(&uie)) || !uie) return;

    if (!active) {
        if (node.slideTransformAttached) {
            uie->put_RenderTransform(nullptr);
            if (node.appliedTransform) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransformGroup> tg;
                if (SUCCEEDED(node.appliedTransform.As(&tg)) && tg) {
                    Microsoft::WRL::ComPtr<__FIVector_1_Windows__CUI__CXaml__CMedia__CTransform> children;
                    if (SUCCEEDED(tg->get_Children(children.GetAddressOf())) && children) {
                        children->Clear();
                    }
                }
            }
            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> origXf;
            if (node.origTransform) {
                node.origTransform.As(&origXf);
            }
            uie->put_RenderTransform(origXf.Get());
            node.slideTransformAttached = false;
            node.appliedSlideX = 0.0;
            node.slideTransform.Reset();
            node.appliedTransform.Reset();
        }
        return;
    }

    // Fast path: reuse our cached TranslateTransform if it is still attached to the UIElement.
    if (node.slideTransformAttached && node.slideTransform && node.appliedTransform) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> curXf;
        if (SUCCEEDED(uie->get_RenderTransform(curXf.GetAddressOf())) && curXf) {
            Microsoft::WRL::ComPtr<IUnknown> curUnk, appUnk;
            if (SUCCEEDED(curXf.As(&curUnk)) && SUCCEEDED(node.appliedTransform.As(&appUnk)) &&
                curUnk.Get() == appUnk.Get()) {
                if (std::abs(node.appliedSlideX - dx) > 0.01) {
                    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITranslateTransform> tt;
                    if (SUCCEEDED(node.slideTransform.As(&tt)) && tt) {
                        tt->put_X(dx);
                        node.appliedSlideX = dx;
                    }
                }
                return;
            }
        }
        // Windows replaced RenderTransform underneath us; capture the new original and re-wrap.
        node.origTransform = curXf;
        node.slideTransformAttached = false;
        node.appliedTransform.Reset();
    }

    if (!node.slideTransform) {
        Microsoft::WRL::ComPtr<IInspectable> ttInsp;
        if (FAILED(RoActivateInstance(
                Microsoft::WRL::Wrappers::HStringReference(
                    RuntimeClass_Windows_UI_Xaml_Media_TranslateTransform).Get(),
                ttInsp.GetAddressOf())) || !ttInsp) {
            return;
        }
        node.slideTransform = ttInsp;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITranslateTransform> tt;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> ttXf;
    if (FAILED(node.slideTransform.As(&tt)) || !tt ||
        FAILED(node.slideTransform.As(&ttXf)) || !ttXf) {
        return;
    }
    tt->put_X(dx);
    tt->put_Y(0.0);

    int xfMode = 1;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> attachXf = ttXf;
    if (node.origTransform) {
        Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> origXf;
        if (SUCCEEDED(node.origTransform.As(&origXf)) && origXf) {
            Microsoft::WRL::ComPtr<IInspectable> tgInsp;
            if (SUCCEEDED(RoActivateInstance(
                    Microsoft::WRL::Wrappers::HStringReference(
                        RuntimeClass_Windows_UI_Xaml_Media_TransformGroup).Get(),
                    tgInsp.GetAddressOf())) && tgInsp) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransformGroup> tg;
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::ITransform> tgXf;
                if (SUCCEEDED(tgInsp.As(&tg)) && tg && SUCCEEDED(tgInsp.As(&tgXf)) && tgXf) {
                    Microsoft::WRL::ComPtr<__FIVector_1_Windows__CUI__CXaml__CMedia__CTransform> children;
                    if (SUCCEEDED(tg->get_Children(children.GetAddressOf())) && children) {
                        // Detach origXf from uie first so WinUI allows reparenting it into TransformGroup.
                        uie->put_RenderTransform(nullptr);
                        if (SUCCEEDED(children->Append(origXf.Get())) &&
                            SUCCEEDED(children->Append(ttXf.Get()))) {
                            attachXf = tgXf;
                            xfMode = 2;
                        } else {
                            children->Clear();
                            xfMode = 3;
                        }
                    }
                }
            }
        }
    }

    if (SUCCEEDED(uie->put_RenderTransform(attachXf.Get()))) {
        node.appliedTransform = attachXf;
        node.slideTransformAttached = true;
        node.appliedSlideX = dx;
        if (node.isSystemTrayRoot && diagView_) {
            diagView_->sysTrayXfMode = xfMode;
        }
    }
}

void TaskbarManager::ApplyAllSlideTransformsOnXamlThread() {
    XamlOffsetState st;
    {
        std::lock_guard<std::mutex> lock(stateMutex_);
        st = targetXamlOffsets_;
    }

    const bool active = st.active && !restoringOriginals_.load() && !shuttingDown_.load();

    std::lock_guard<std::recursive_mutex> lock(xamlMutex_);

    // Check whether SystemTrayFrame or Widgets lives inside TaskbarFrameRepeater on this OS build.
    bool sysTrayInRepeater = false;
    std::vector<InstanceHandle> repeaterHandles;
    for (const auto& kv : xamlNodes_) {
        if (kv.second.isTaskbarRepeater) {
            repeaterHandles.push_back(kv.first);
        }
    }

    auto resolveMonitorShifts = [&](InstanceHandle nodeHandle, float& outSysShift, float& outLeftShift) {
        outSysShift = st.primarySysTrayShiftDip;
        outLeftShift = st.primaryLeftShiftDip;
        if (st.monitors.size() <= 1) return;

        // Walk up to ancestor TaskbarFrame to match this node to its monitor by ActualWidth.
        InstanceHandle cur = nodeHandle;
        double frameW = 0.0;
        for (int depth = 0; depth < 32 && cur != 0; ++depth) {
            auto nit = xamlNodes_.find(cur);
            if (nit != xamlNodes_.end() && nit->second.isTaskbarFrame && nit->second.element) {
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
                if (SUCCEEDED(nit->second.element.As(&fe)) && fe) {
                    fe->get_ActualWidth(&frameW);
                }
                break;
            }
            auto pit = xamlParents_.find(cur);
            if (pit == xamlParents_.end() || pit->second == cur) break;
            cur = pit->second;
        }
        if (frameW <= 1.0) return;

        float bestDiff = 1e9f;
        for (const auto& m : st.monitors) {
            if (m.monWidthDip <= 1.0f) continue;
            const float diff = std::abs(m.monWidthDip - static_cast<float>(frameW));
            if (diff < bestDiff) {
                bestDiff = diff;
                outSysShift = m.sysTrayShiftDip;
                outLeftShift = m.leftShiftDip;
            }
        }
    };

    bool updatedPrimaryDiag = false;
    for (auto& kv : xamlNodes_) {
        TrackedXamlNode& node = kv.second;
        if (!node.isSystemTrayRoot && !node.isWidgetsRoot && !node.isTaskbarRepeater) continue;

        float sysShift = 0.0f;
        float leftShift = 0.0f;
        resolveMonitorShifts(node.handle, sysShift, leftShift);

        bool insideRep = false;
        if (!node.isTaskbarRepeater) {
            for (InstanceHandle rh : repeaterHandles) {
                if (IsAncestorLocked(rh, node.handle)) {
                    insideRep = true;
                    break;
                }
            }
        }

        if (node.isSystemTrayRoot) {
            if (insideRep) sysTrayInRepeater = true;
            const double dx = (!st.centerAlign && insideRep)
                                  ? static_cast<double>(sysShift - leftShift)
                                  : static_cast<double>(sysShift);
            ApplySlideTransformOnXamlThread(node, active, dx);

            if (diagView_ && !updatedPrimaryDiag) {
                updatedPrimaryDiag = true;
                diagView_->sysTrayOffsetX = static_cast<float>(node.appliedSlideX);
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IFrameworkElement> fe;
                double aw = 0.0;
                if (node.element && SUCCEEDED(node.element.As(&fe)) && fe && SUCCEEDED(fe->get_ActualWidth(&aw))) {
                    diagView_->sysTrayActualW = static_cast<float>(aw);
                }
                Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> stUie;
                if (node.element && SUCCEEDED(node.element.As(&stUie)) && stUie) {
                    Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IGeneralTransform> gt;
                    if (SUCCEEDED(stUie->TransformToVisual(nullptr, gt.GetAddressOf())) && gt) {
                        ABI::Windows::Foundation::Point pt{};
                        if (SUCCEEDED(gt->TransformPoint({0.0f, 0.0f}, &pt))) {
                            diagView_->sysTrayVisX = pt.X;
                        }
                    }
                    // Also check SystemTrayFrame and its ancestor chain up to TaskbarFrame for any Clip.
                    bool anyClip = false;
                    int clipDepth = -1;
                    float clipW = 0.0f;
                    InstanceHandle cur = node.handle;
                    for (int depth = 0; depth < 12 && cur != 0; ++depth) {
                        Microsoft::WRL::ComPtr<IInspectable> ancInsp;
                        if (xamlDiag_ && SUCCEEDED(xamlDiag_->GetIInspectableFromHandle(cur, ancInsp.GetAddressOf())) && ancInsp) {
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::IUIElement> ancUie;
                            Microsoft::WRL::ComPtr<ABI::Windows::UI::Xaml::Media::IRectangleGeometry> clip;
                            if (SUCCEEDED(ancInsp.As(&ancUie)) && ancUie &&
                                SUCCEEDED(ancUie->get_Clip(clip.GetAddressOf())) && clip != nullptr) {
                                anyClip = true;
                                clipDepth = depth;
                                ABI::Windows::Foundation::Rect cr{};
                                if (SUCCEEDED(clip->get_Rect(&cr))) {
                                    clipW = cr.Width;
                                }
                                break;
                            }
                        }
                        auto pit = xamlParents_.find(cur);
                        if (pit == xamlParents_.end() || pit->second == cur) break;
                        cur = pit->second;
                    }
                    diagView_->sysTrayHasClip = anyClip ? 1 : 0;
                    diagView_->sysTrayClipDepth = clipDepth;
                    diagView_->sysTrayClipW = clipW;
                }
            }
        } else if (node.isTaskbarRepeater) {
            const bool shiftRepeater = active && !st.centerAlign;
            ApplySlideTransformOnXamlThread(node, shiftRepeater, static_cast<double>(leftShift));
        } else if (node.isWidgetsRoot) {
            const bool shiftWidgets = active && !(!st.centerAlign && insideRep);
            ApplySlideTransformOnXamlThread(node, shiftWidgets, static_cast<double>(leftShift));
        }
    }

    if (diagView_) {
        diagView_->sysTrayInsideRepeater = sysTrayInRepeater ? 1 : 0;
        if (!updatedPrimaryDiag) {
            diagView_->sysTrayOffsetX = 0.0f;
        }
    }
}

void TaskbarManager::ApplyXamlOverridesOnDispatcher() {
    if (shuttingDown_.load() || !xamlDispatcher_) return;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Core::ICoreDispatcher> disp;
    if (FAILED(xamlDispatcher_.As(&disp)) || !disp) return;

    const bool active = customStyleActive_.load();
    auto cb = Microsoft::WRL::Make<XamlDispCallback>([this, active]() {
        if (shuttingDown_.load()) return;
        {
            std::lock_guard<std::recursive_mutex> lock(xamlMutex_);
            for (auto& kv : xamlNodes_) {
                ApplyElementOverrideOnXamlThread(kv.second, active);
            }
        }
        ApplyAllSlideTransformsOnXamlThread();
    });
    if (cb) {
        Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncAction> act;
        disp->RunAsync(ABI::Windows::UI::Core::CoreDispatcherPriority_Normal, cb.Get(), act.GetAddressOf());
    }
}

bool TaskbarManager::RunOnXamlThreadSync(const std::function<void()>& fn, DWORD timeoutMs) {
    if (!xamlDispatcher_) return false;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Core::ICoreDispatcher> disp;
    if (FAILED(xamlDispatcher_.As(&disp)) || !disp) return false;

    HANDLE doneEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!doneEvt) return false;

    auto cb = Microsoft::WRL::Make<XamlDispCallback>([fn, doneEvt]() {
        fn();
        SetEvent(doneEvt);
    });
    if (!cb) {
        CloseHandle(doneEvt);
        return false;
    }

    Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncAction> act;
    HRESULT hr = disp->RunAsync(ABI::Windows::UI::Core::CoreDispatcherPriority_Normal, cb.Get(), act.GetAddressOf());
    bool ok = false;
    if (SUCCEEDED(hr)) {
        ok = (WaitForSingleObject(doneEvt, timeoutMs) == WAIT_OBJECT_0);
    }
    CloseHandle(doneEvt);
    return ok;
}

} // namespace nsm
