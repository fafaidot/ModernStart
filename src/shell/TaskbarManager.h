#pragma once

#include "common/Config.h"
#include "common/Protocol.h"
#include "shell/CompositionHost.h"
#include "tap/TapHost.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nsm {

class TaskbarManager final : public ITapSink {
public:
    TaskbarManager();
    ~TaskbarManager() override;

    TaskbarManager(const TaskbarManager&) = delete;
    TaskbarManager& operator=(const TaskbarManager&) = delete;

    bool Initialize(
        HINSTANCE hInstance,
        bool inExplorerProcess,
        ID3D11Device* d3dDevice,
        ID2D1DeviceContext* d2dCtx,
        IDXGIFactory2* dxgiFactory,
        IDCompositionDevice* dcompDevice,
        CompositionHost* compHost,
        const MenuConfig& menuCfg);

    void Shutdown();

    TaskbarConfig Config() const {
        std::lock_guard<std::mutex> lock(stateMutex_);
        return config_;
    }
    void ApplyConfig(const TaskbarConfig& cfg, bool saveToRegistry, bool applyOsSettings = false);
    void SetMenuConfig(const MenuConfig& menuCfg);
    void SetCacheNotifyHwnd(HWND hwnd) noexcept { cacheNotifyHwnd_ = hwnd; }
    void OnStartMenuVisibilityChanged(bool visible, HMONITOR mon);
    void SyncFromOS();

    bool GetBottomTaskbarTopPx(HMONITOR mon, LONG& outTopPx) const;
    bool IsPointInsideVisibleBar(HWND trayHwnd, POINT pt) const;
    bool IsTapAttached() const noexcept { return tapAttached_.load(); }

    // ITapSink callbacks (invoked on Explorer's XAML thread)
    void OnXamlSiteAttached(IUnknown* site, IVisualTreeService* vts, IXamlDiagnostics* diag) override;
    void OnXamlElementAdded(InstanceHandle parent, InstanceHandle handle,
                            const wchar_t* type, const wchar_t* name, uint32_t numChildren) override;
    void OnXamlElementRemoved(InstanceHandle handle) override;
    void OnXamlElementStateChanged(InstanceHandle handle, VisualElementState state,
                                   const wchar_t* context) override;

private:
    struct TraySlot {
        HWND trayHwnd = nullptr;
        HWND backdropHwnd = nullptr;
        HMONITOR monitor = nullptr;
        int dpi = 96;
        int nativeHeightPx = 48;
        RECT actualRectPx{};
        RECT backdropRectPx{};
        bool isPrimary = false;
        bool visible = false;
        bool autoHidden = false;
        bool monitorMaximized = false;
        bool trayLoweredByOs = false;
        bool revealedForStartMenu = false;

        int swapCapW = 0;
        int swapCapH = 0;
        int lastRenderW = 0;
        int lastRenderH = 0;
        uint64_t lastRenderHash = 0;
        Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap;
        std::unique_ptr<CompositionWindowSlot> compSlot;
        Microsoft::WRL::ComPtr<IDCompositionTarget> dcompTarget;
        Microsoft::WRL::ComPtr<IDCompositionVisual> dcompVisual;
        Microsoft::WRL::ComPtr<IDCompositionEffectGroup> dcompEffect;

        // 120fps ease-in-out blend for Dynamic Maximize state (0 = normal, 1 = maximized)
        float maxBlend = 0.0f;
        float maxBlendFrom = 0.0f;
        float maxBlendTo = 0.0f;
        double maxBlendStartSec = 0.0;

        // XAML TranslateTransform horizontal shifts (in DIPs) when Shell_TrayWnd stays full-width
        float sysTrayShiftDip = 0.0f;
        float leftShiftDip = 0.0f;
    };

    struct SubclassedTray {
        HWND trayHwnd = nullptr;
        DWORD threadId = 0;
        bool installed = false;
    };

    struct TrackedXamlNode {
        InstanceHandle handle = 0;
        bool hideWholeElement = false;
        bool clearBackgroundOnly = false;
        bool isTaskbarFrame = false;
        bool isTaskbarIcon = false;
        bool isTrayContainer = false;
        bool isTrayRoot = false;
        bool isButtonPanel = false;
        bool isRunningIndicator = false;
        bool isSystemTrayRoot = false;
        bool isWidgetsRoot = false;
        bool isTaskbarRepeater = false;
        bool isClockStack = false;
        bool isMenuFlyoutPresenter = false;
        bool menuChecked = false;
        bool slideTransformAttached = false;
        double appliedSlideX = 0.0;
        double origOpacity = 1.0;
        double origHeight = std::numeric_limits<double>::quiet_NaN();
        double origMinHeight = 0.0;
        double origMaxHeight = std::numeric_limits<double>::infinity();
        bool modifiedMaxHeight = false;
        int origVisibility = 0;
        int origVertAlign = 3;
        int origVertContentAlign = 3;
        bool hasOrigVertContentAlign = false;
        double origMarginL = 0.0;
        double origMarginT = 0.0;
        double origMarginR = 0.0;
        double origMarginB = 0.0;
        bool hasOrigMargin = false;
        float origOriginX = 0.0f;
        float origOriginY = 0.0f;
        float appliedIconScale = -1.0f;
        double appliedFrameH = -1.0;
        INT64 opacityToken = 0;
        INT64 visibilityToken = 0;
        INT64 heightToken = 0;
        INT64 minHeightToken = 0;
        EventRegistrationToken menuClickToken{};
        Microsoft::WRL::ComPtr<IInspectable> element;
        Microsoft::WRL::ComPtr<IInspectable> origBrush;
        Microsoft::WRL::ComPtr<IInspectable> origTransform;
        Microsoft::WRL::ComPtr<IInspectable> slideTransform;
        Microsoft::WRL::ComPtr<IInspectable> appliedTransform;
        Microsoft::WRL::ComPtr<IInspectable> injectedMenuItem;
    };

    struct EffectiveVisualConfig {
        bool enabled = true;
        bool centerAlign = true;
        BackdropStyle backdrop = BackdropStyle::Acrylic;
        ThemePreset theme = ThemePreset::Charcoal;
        BorderStyle border = BorderStyle::Subtle;
        float tintOpacity = 0.40f;
        float cornerRadiusDip = 10.0f;
        float heightDip = 48.0f;
        float iconScale = 1.00f;
        float widthPct = 100.0f;
        float sideMarginDip = 8.0f;
        float bottomMarginDip = 6.0f;
        TaskbarMaxMode maxMode = TaskbarMaxMode::Flatten;
        BackdropStyle maxBackdrop = BackdropStyle::Acrylic;
        float maxOpacity = 0.72f;
    };

    static LRESULT CALLBACK NotifyWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK BackdropWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK TraySubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR uIdSubclass, DWORD_PTR dwRefData);
    static LRESULT CALLBACK TrampolineGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam);
    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject,
                                      LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);

    LRESULT HandleNotifyMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void RefreshTrayWindows();
    bool SubclassTrayWindow(HWND trayHwnd);
    void UnsubclassAllTrays();
    bool EnsureBackdropSurface(TraySlot& slot, int needW, int needH);
    void DestroyBackdropSlot(TraySlot& slot);
    void SyncSlotGeometryAndRender(TraySlot& slot, bool forceRender = false);
    void RenderBackdrop(TraySlot& slot, bool forceRender = false);
    void UpdateMaximizedStates();
    void StepAnimations();
    void ForceRepositionAllTrays();
    void ApplyNativeTrayDwmPolicy(HWND trayHwnd, bool customActive);
    EffectiveVisualConfig ResolveEffectiveConfig() const;
    bool UseFullWidthTransformMode(const EffectiveVisualConfig& eff) const noexcept;
    void PublishXamlOffsets(bool forceDispatch = false);

    // XAML visual tree helpers
    bool AttachXamlTap();
    void DetachXamlTap();
    void ApplyXamlOverridesOnDispatcher();
    void ApplyElementOverrideOnXamlThread(TrackedXamlNode& node, bool customActive);
    void ApplySlideTransformOnXamlThread(TrackedXamlNode& node, bool active, double dx);
    void ApplyAllSlideTransformsOnXamlThread();
    bool RunOnXamlThreadSync(const std::function<void()>& fn, DWORD timeoutMs);
    void ClearTrackedXamlNodesOnXamlThread(bool restoreOriginals);

    static TaskbarManager* s_instance;

    HINSTANCE hInstance_ = nullptr;
    bool inExplorerProcess_ = false;
    bool initialized_ = false;
    std::atomic<bool> shuttingDown_{false};

    HWND notifyHwnd_ = nullptr;
    HWINEVENTHOOK winEventHook_ = nullptr;
    HWINEVENTHOOK winEventObjHook_ = nullptr;
    HWINEVENTHOOK winEventLocHook_ = nullptr;
    HWINEVENTHOOK winEventCloakHook_ = nullptr;
    std::unordered_set<HWND> knownMaximizedHwnds_;
    std::atomic<bool> maxCheckPosted_{false};

    ID3D11Device* d3dDevice_ = nullptr;
    ID2D1DeviceContext* d2dCtx_ = nullptr;
    IDXGIFactory2* dxgiFactory_ = nullptr;
    IDCompositionDevice* dcompDevice_ = nullptr;
    CompositionHost* compHost_ = nullptr;

    TaskbarConfig config_{};
    MenuConfig menuConfig_{};
    mutable std::mutex stateMutex_;

    std::vector<TraySlot> slots_;
    std::vector<SubclassedTray> subclassedTrays_;

    // Trampoline subclassing sync
    DWORD pendingTrampolineTid_ = 0;
    HWND pendingTrampolineHwnd_ = nullptr;
    HHOOK trampolineHook_ = nullptr;
    UINT msgInstallSubclass_ = 0;
    UINT msgRemoveSubclass_ = 0;
    HANDLE subclassAckEvent_ = nullptr;
    std::atomic<bool> restoringOriginals_{false};

    // XAML TAP state
    HMODULE tapModule_ = nullptr;
    FnTapAttachHost fnTapAttach_ = nullptr;
    FnTapUnadviseOnXamlThread fnTapUnadvise_ = nullptr;
    FnTapDetachHost fnTapDetach_ = nullptr;
    std::atomic<bool> tapAttached_{false};
    std::atomic<bool> customStyleActive_{true};
    std::atomic<bool> applyingMargins_{false};
    std::atomic<bool> startMenuVisible_{false};
    std::unordered_map<HWND, float> slotMaxBlends_;
    mutable std::mutex hitRectMutex_;
    std::unordered_map<HWND, RECT> slotBackdropRects_;
    bool userResizingTray_ = false;
    HWND cacheNotifyHwnd_ = nullptr;
    ULONGLONG lastCacheNotifyTick_ = 0;

    struct MonitorOffsetEntry {
        float monWidthDip = 0.0f;
        float scale = 1.0f;
        float sysTrayShiftDip = 0.0f;
        float leftShiftDip = 0.0f;
    };
    struct XamlOffsetState {
        bool active = false;
        bool centerAlign = true;
        float primarySysTrayShiftDip = 0.0f;
        float primaryLeftShiftDip = 0.0f;
        std::vector<MonitorOffsetEntry> monitors;
    };
    XamlOffsetState targetXamlOffsets_{};
    bool lastDispatchedActive_ = false;
    bool lastDispatchedCenter_ = true;
    float lastDispatchedSysTrayShift_ = 0.0f;
    float lastDispatchedLeftShift_ = 0.0f;
    std::atomic<int> systemTrayRootCount_{0};
    std::atomic<int> widgetsRootCount_{0};
    std::atomic<int> repeaterCount_{0};
    std::atomic<int> runningIndicatorCount_{0};
    std::atomic<bool> xamlOffsetDispatchPending_{false};

    void RequestHitCacheRefresh();
    bool IsInsideButtonRootLocked(InstanceHandle handle) const;
    bool IsAncestorLocked(InstanceHandle ancestor, InstanceHandle descendant) const;
    bool HasTrackedAncestorLocked(InstanceHandle handle, bool TrackedXamlNode::*flag) const;
    std::thread attachThread_;
    Microsoft::WRL::ComPtr<IUnknown> xamlSite_;
    Microsoft::WRL::ComPtr<IXamlDiagnostics> xamlDiag_;
    Microsoft::WRL::ComPtr<IInspectable> xamlDispatcher_;
    InstanceHandle taskbarFrameHandle_ = 0;
    std::unordered_map<InstanceHandle, TrackedXamlNode> xamlNodes_;
    std::unordered_map<InstanceHandle, InstanceHandle> xamlParents_;
    std::unordered_set<InstanceHandle> xamlButtonRoots_;
    std::recursive_mutex xamlMutex_;
    HANDLE diagMapping_ = nullptr;
    TaskbarDiagSnapshot* diagView_ = nullptr;
    float lastXamlFrameH_ = -1.0f;
    float lastXamlFrameActualH_ = -1.0f;

    // Timing
    double qpcFreqInv_ = 0.0;
    bool animTimerActive_ = false;
    double lastMaxCheckSec_ = 0.0;

    static constexpr UINT_PTR kAnimTimerId = 101;
    static constexpr UINT_PTR kHousekeepTimerId = 102;
    static constexpr UINT_PTR kPostTapSyncTimerId = 103;
    static constexpr UINT_PTR kMaxSettleTimerId = 104;
};

} // namespace nsm
