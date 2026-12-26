#pragma once

#include "common/Config.h"
#include "common/Protocol.h"
#include "shell/AppIndexer.h"
#include "shell/AudioController.h"
#include "shell/CompositionHost.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace nsm {

class TaskbarManager;

class MenuWindow {
public:
    MenuWindow();
    ~MenuWindow();

    MenuWindow(const MenuWindow&) = delete;
    MenuWindow& operator=(const MenuWindow&) = delete;

    bool Create(HINSTANCE hInstance, bool standaloneMode);
    void Destroy();

    HWND Hwnd() const noexcept { return hwnd_; }
    HWND PowerHwnd() const noexcept { return powerHwnd_; }
    HWND ContextHwnd() const noexcept { return contextHwnd_; }
    HWND PropertiesHwnd() const noexcept { return propertiesHwnd_; }
    bool IsCompositionActive() const noexcept { return compHost_.IsAvailable() && mainSlot_ != nullptr; }

    void SetTaskbarManager(TaskbarManager* taskbarMgr) noexcept { taskbarMgr_ = taskbarMgr; }
    void SetWidgetNotifyCallback(std::function<void(UINT, WPARAM, LPARAM)> cb) { widgetNotifyCb_ = std::move(cb); }
    AppIndexer* Indexer() noexcept { return &indexer_; }
    void SetRefreshStartCacheCallback(std::function<void()> cb) { refreshStartCacheCb_ = std::move(cb); }
    ID3D11Device* D3DDevice() const noexcept { return d3dDevice_.Get(); }
    ID2D1DeviceContext* D2DContext() const noexcept { return d2dCtx_.Get(); }
    IDXGIFactory2* DXGIFactory() const noexcept { return dxgiFactory_.Get(); }
    IDCompositionDevice* DCompDevice() const noexcept { return dcompDevice_.Get(); }
    CompositionHost* GetCompositionHost() noexcept { return &compHost_; }

    const MenuConfig& Config() const noexcept { return config_; }
    void ApplyConfig(const MenuConfig& cfg, bool saveToRegistry);

    void ToggleAtPoint(POINT anchorPt, bool forceBottom = false);
    void ShowAtPoint(POINT anchorPt, bool forceBottom = false);
    void Hide();
    bool IsVisible() const noexcept;

    void ShowProperties(int initialTab = 0);
    void HideProperties();
    int PropertiesTab() const noexcept { return propsActiveTab_; }
    void ShowTaskbarContextMenu(POINT screenPt);

private:
    enum class HitZone {
        None,
        SearchInput,
        ClearButton,
        PowerButton,
        ResultItem,
        PinnedTile,
    };

    enum class AnimPhase {
        Hidden,
        Opening,
        Open,
        Closing,
    };

    enum class ContextAction {
        Open,
        RunAsAdmin,
        OpenFileLocation,
        TogglePin,
        CopyName,
        CopyTarget,
        OpenProperties,
        OpenTaskbarEditor,
        OpenTaskManager,
        OpenWindowsTaskbarSettings,
        CloseMenu,
    };

    struct ContextItem {
        ContextAction action;
        std::wstring label;
    };

    struct ThemePalette {
        bool isLight = false;
        uint8_t bgR = 26, bgG = 26, bgB = 28;
        uint8_t textR = 238, textG = 238, textB = 240;
        uint8_t brightR = 255, brightG = 255, brightB = 255;
        uint8_t mutedR = 156, mutedG = 156, mutedB = 162;
        uint8_t accentR = 0, accentG = 103, accentB = 192;
        uint8_t hoverBase = 255; // 255 for dark mode, 0 for light mode
    };

    struct LayoutMetrics {
        float width = 468.0f;
        float height = 48.0f;
        float searchBarY = 0.0f;
        D2D1_RECT_F searchTextRect{};
        D2D1_RECT_F clearBtnRect{};
        D2D1_RECT_F powerBtnRect{};
        std::vector<D2D1_RECT_F> itemRects;
        std::vector<D2D1_RECT_F> pinnedRects;
    };

    enum class PropControlId {
        None = 0,
        CloseBtn,
        DragHeader,
        TabStartMenu,
        TabTaskbar,
        BackdropChips,
        ThemeSwatches,
        OpacitySlider,
        BorderChips,
        WidthSlider,
        PillHeightSlider,
        MaxResultsSlider,
        BottomGapSlider,
        WindowRadiusSlider,
        TbEnableChip,
        TbSyncChip,
        TbDockedChip,
        TbFloatingChip,
        TbBackdropChips,
        TbThemeSwatches,
        TbOpacitySlider,
        TbBorderChips,
        TbHeightSlider,
        TbIconScaleSlider,
        TbWidthSlider,
        TbRadiusSlider,
        TbSideMarginSlider,
        TbBottomMarginSlider,
        TbMaxModeChips,
        TbMaxBackdropChips,
        TbMaxOpacitySlider,
        TbAlignChip,
        TbSizeChip,
        TbSearchChip,
        TbCombineChip,
        TbTaskViewChip,
        TbWidgetsChip,
        TbClockSecChip,
        TbAutoHideChip,
        ResetBtn,
        DoneBtn,
    };

    static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PowerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ContextWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK PropertiesWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleMainMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandlePowerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleContextMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandlePropertiesMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK VolumeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleVolumeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool InitDeviceIndependent();
    bool InitSurface(HWND hwnd, int widthPx, int heightPx, float radiusDip,
                     Microsoft::WRL::ComPtr<IDXGISwapChain1>& swapChain,
                     Microsoft::WRL::ComPtr<IDCompositionTarget>& compTarget,
                     Microsoft::WRL::ComPtr<IDCompositionVisual>& compVisual,
                     Microsoft::WRL::ComPtr<IDCompositionEffectGroup>& effectGroup,
                     std::unique_ptr<CompositionWindowSlot>& winCompSlot,
                     Microsoft::WRL::ComPtr<ID2D1Bitmap1>& targetBitmap);
    void ResizeSurface(HWND hwnd, int widthPx, int heightPx,
                       Microsoft::WRL::ComPtr<IDXGISwapChain1>& swapChain,
                       Microsoft::WRL::ComPtr<ID2D1Bitmap1>& targetBitmap);
    void DiscardGraphicsResources();

    ThemePalette GetPalette() const;
    void ApplyWindowAttributes(HWND hwnd);
    void ApplyAttributesToAllWindows();
    void SyncSlotGeometry(CompositionWindowSlot* slot, IDCompositionEffectGroup* fallbackEffect,
                          float widthDip, float heightDip, float radiusDip, float opacity);
    void UpdateWindowLayoutAndPosition(bool forceResizeSwapchains);
    LayoutMetrics ComputeTargetLayout(const std::vector<SearchHit>& hits, bool showEmptyMsg) const;
    LayoutMetrics ComputeAnimatedLayout(float curHeightDip, const std::vector<SearchHit>& hits, bool showEmptyMsg) const;

    void StartAnimTimer();
    void StopAnimTimerIfIdle();
    void SetHighResTimer(bool enable);
    void StepAnimations();
    void TriggerSelectorAnimation();

    void RenderMain();
    void RenderPowerPopup();
    void RenderContextPopup();
    void RenderPropertiesPopup();
    void RenderVolumeOsd();
    void ShowVolumeOsd(int stepDelta, bool toggleMute, float directScalar = -1.0f);
    void ToggleVolumeExpanded();
    void RefreshVolumeAudioLists();
    float ComputeVolumeTargetHeightDip() const;
    float GetVolumeCornerRadiusDip(float hDip) const;
    void PositionVolumeWindow();
    ID2D1Bitmap1* GetOrCreateExeIconBitmap(const std::wstring& exePath);

    void DrawMagnifier(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush);
    void DrawCloseIcon(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float halfSize, ID2D1Brush* brush);
    void DrawPowerIcon(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush);
    void DrawEnterBadge(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, ID2D1Brush* borderBrush, ID2D1Brush* glyphBrush, float cardRadius);
    void DrawSettingsGear(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush);
    void DrawPowerGlyph(ID2D1DeviceContext* dc, PowerAction action, D2D1_POINT_2F center, float radius, ID2D1Brush* brush);
    void DrawContextGlyph(ID2D1DeviceContext* dc, ContextAction action, D2D1_POINT_2F center, float radius, ID2D1Brush* brush);

    ID2D1Bitmap1* GetOrCreateD2DBitmap(uint32_t entryId);

    void OnQueryChanged(bool allowAutocomplete = true);
    void LaunchSelected(bool runAsAdmin);
    void AcceptAutocomplete();
    void ShowPowerPopup();
    void HidePowerPopup();
    void ShowContextMenu(int itemIndex, POINT screenPt);
    void ShowContextMenuForEntry(const SearchHit& hit, POINT screenPt);
    void ShowPillContextMenu(POINT screenPt);
    void OpenContextPopupAt(POINT screenPt);
    void HideContextMenu();
    void ExecuteContextAction(ContextAction action);
    void CopyTextToClipboard(const std::wstring& text) const;

    void HitTestProperties(float dipX, float dipY, PropControlId& outCtrl, int& outSubIdx, float& outSliderNorm) const;
    void HandlePropertyInteraction(PropControlId ctrl, int subIdx, float sliderNorm, bool isDrag);
    TaskbarConfig ActiveTaskbarConfig() const;
    void CommitTaskbarConfig(const TaskbarConfig& cfg, bool saveNow, bool applyOs);
    LONG ComputeEffectiveWorkBottom(HMONITOR mon, const RECT& workRect) const;

    HitZone HitTestMain(float dipX, float dipY, int& outItemIndex) const;
    int HitTestPower(float dipX, float dipY) const;
    int HitTestContext(float dipX, float dipY) const;
    float DipScale() const;
    double NowSeconds() const;

    HINSTANCE hInstance_ = nullptr;
    bool standaloneMode_ = false;
    HWND hwnd_ = nullptr;
    HWND powerHwnd_ = nullptr;
    HWND contextHwnd_ = nullptr;
    HWND propertiesHwnd_ = nullptr;
    HWND volumeHwnd_ = nullptr;

    bool IsCenterMode() const noexcept { return config_.position == MenuPosition::Center; }
    bool IsTopMode() const noexcept {
        return (!openedFromTaskbar_ && config_.position == MenuPosition::Top) ||
               (config_.position == MenuPosition::Center);
    }
    bool ShowPinnedStripNow() const noexcept {
        return config_.showPinnedStrip && !pinnedApps_.empty() && query_.empty() &&
               hits_.empty() && !emptySearchMessage_ && !fadingOutResults_;
    }
    void RefreshPinnedApps();

    MenuConfig config_;
    bool openedFromTaskbar_ = false;
    std::vector<SearchHit> pinnedApps_;

    int dpi_ = 96;
    POINT lastAnchorPt_{};
    int anchorBottomPx_ = 0;
    int anchorTopPx_ = 0;
    int anchorCenterXPx_ = 0;
    RECT currentMonitorWork_{};

    // Direct2D / D3D11 / DirectComposition state
    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgiFactory_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    CompositionHost compHost_;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> mainSwapChain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> mainCompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> mainCompVisual_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> mainEffectGroup_;
    std::unique_ptr<CompositionWindowSlot> mainSlot_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> mainTargetBitmap_;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> powerSwapChain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> powerCompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> powerCompVisual_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> powerEffectGroup_;
    std::unique_ptr<CompositionWindowSlot> powerSlot_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> powerTargetBitmap_;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> contextSwapChain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> contextCompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> contextCompVisual_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> contextEffectGroup_;
    std::unique_ptr<CompositionWindowSlot> contextSlot_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> contextTargetBitmap_;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> propsSwapChain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> propsCompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> propsCompVisual_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> propsEffectGroup_;
    std::unique_ptr<CompositionWindowSlot> propsSlot_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> propsTargetBitmap_;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> volumeSwapChain_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> volumeCompTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> volumeCompVisual_;
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup> volumeEffectGroup_;
    std::unique_ptr<CompositionWindowSlot> volumeSlot_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> volumeTargetBitmap_;

    // Typography
    Microsoft::WRL::ComPtr<IDWriteTextFormat> inputFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> heroTitleFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> heroSubFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> rowTitleFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> rowCatFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> powerFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> propSectionFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fluentIconFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fluentIconSmallFont_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> propSmallFont_;

    AppIndexer indexer_;
    std::unordered_map<uint32_t, Microsoft::WRL::ComPtr<ID2D1Bitmap1>> iconBitmapCache_;

    // Search state
    std::wstring query_;
    std::wstring autocompleteSuffix_;
    size_t caretPos_ = 0;
    bool selectAll_ = false;
    bool emptySearchMessage_ = false;

    std::vector<SearchHit> hits_;
    std::vector<SearchHit> closingHits_;
    bool closingEmptyMsg_ = false;
    int selectedIndex_ = 0;
    int hoveredIndex_ = -1;
    HitZone hoveredZone_ = HitZone::None;
    int hoveredPowerIndex_ = -1;

    // Context menu state
    std::vector<ContextItem> contextItems_;
    uint32_t contextTargetEntryId_ = 0;
    int contextSelectedIndex_ = -1;
    POINT contextAnchorScreen_{};

    // Properties window state
    AnimPhase propsPhase_ = AnimPhase::Hidden;
    double propsPhaseStart_ = 0.0;
    float propsFade_ = 0.0f;
    float propsSlideYDip_ = 0.0f;
    POINT propsPosPx_{};
    bool propsHasCustomPos_ = false;
    PropControlId propsHoveredCtrl_ = PropControlId::None;
    int propsHoveredSubIdx_ = -1;
    PropControlId propsDraggingSlider_ = PropControlId::None;
    bool propsDraggingWindow_ = false;
    POINT propsDragStartScreen_{};
    POINT propsDragStartWin_{};
    int propsActiveTab_ = 0; // 0 = Start Menu, 1 = Taskbar

    TaskbarManager* taskbarMgr_ = nullptr;
    std::function<void(UINT, WPARAM, LPARAM)> widgetNotifyCb_;
    TaskbarConfig standaloneTaskbarCfg_{};
    std::function<void()> refreshStartCacheCb_;

    // Animation state (high-resolution QPC wall-clock)
    double qpcFreqInv_ = 0.0;
    bool animTimerActive_ = false;
    UINT currentAnimIntervalMs_ = 0;
    bool highResTimerActive_ = false;
    double lastFrameTime_ = 0.0;

    // Main window open/close animation
    AnimPhase mainPhase_ = AnimPhase::Hidden;
    double mainPhaseStart_ = 0.0;
    float mainFade_ = 0.0f;
    float mainSlideYDip_ = 0.0f;

    // Main window height expansion/collapse animation
    float curHeightDip_ = 48.0f;
    float startHeightDip_ = 48.0f;
    float targetHeightDip_ = 48.0f;
    double heightAnimStart_ = 0.0;
    double heightAnimDuration_ = 0.145;

    // Per-row reveal timestamps
    std::vector<double> rowRevealStarts_;
    double resultsFadeOutStart_ = 0.0;
    float resultsFade_ = 1.0f;
    bool fadingOutResults_ = false;

    // Smooth sliding selection card
    float selectorTopDip_ = 0.0f;
    float selectorStartTopDip_ = 0.0f;
    float selectorTargetTopDip_ = 0.0f;
    float selectorHeightDip_ = 60.0f;
    float selectorStartHeightDip_ = 60.0f;
    float selectorTargetHeightDip_ = 60.0f;
    double selectorAnimStart_ = 0.0;
    bool selectorInitialized_ = false;

    // Smooth hover & caret animations
    float clearHoverFade_ = 0.0f;
    float powerHoverFade_ = 0.0f;
    std::vector<float> rowHoverFades_;
    std::vector<float> pinnedHoverPos_;
    std::vector<float> pinnedHoverVel_;
    double caretPulseResetTime_ = 0.0;

    // Power popup animation
    AnimPhase powerPhase_ = AnimPhase::Hidden;
    double powerPhaseStart_ = 0.0;
    float powerFade_ = 0.0f;
    float powerSlideYDip_ = 0.0f;
    float powerHoverTopDip_ = 0.0f;
    float powerHoverStartTopDip_ = 0.0f;
    float powerHoverTargetTopDip_ = 0.0f;
    double powerHoverAnimStart_ = 0.0;
    float powerHoverAlpha_ = 0.0f;
    bool powerHoverInitialized_ = false;

    // Context popup animation
    AnimPhase contextPhase_ = AnimPhase::Hidden;
    double contextPhaseStart_ = 0.0;
    float contextFade_ = 0.0f;
    float contextSlideYDip_ = 0.0f;
    float contextHoverTopDip_ = 0.0f;
    float contextHoverStartTopDip_ = 0.0f;
    float contextHoverTargetTopDip_ = 0.0f;
    double contextHoverAnimStart_ = 0.0;
    float contextHoverAlpha_ = 0.0f;
    bool contextHoverInitialized_ = false;

    // Custom Volume OSD animation & state
    AnimPhase volumePhase_ = AnimPhase::Hidden;
    double volumePhaseStart_ = 0.0;
    double volumeLastActivitySec_ = 0.0;
    float volumeFade_ = 0.0f;
    float volumeSlideYDip_ = 0.0f;
    float volumeCurHeightDip_ = 46.0f;
    float volumeTargetHeightDip_ = 46.0f;
    float volumeExpandBlend_ = 0.0f;
    float volumeTargetLevel_ = 0.5f;
    float volumeDisplayLevel_ = 0.5f;
    bool volumeMuted_ = false;
    bool volumeExpanded_ = false;
    bool volumeHovered_ = false;
    int volumeHoverRow_ = -1;      // -1 none, -2 expand btn, -3 master mute, 0..N device, 100+ session
    int volumeDragTarget_ = -1;    // -1 none, 0 master, 100+i session i
    int volumeDpi_ = 96;
    int volumeAnchorCenterXPx_ = 0;
    int volumeAnchorBottomPx_ = 0;
    std::vector<AudioDeviceItem> volumeDevices_;
    std::vector<AudioSessionItem> volumeSessions_;
    std::unordered_map<std::wstring, Microsoft::WRL::ComPtr<ID2D1Bitmap1>> volumeAppIconCache_;

    static constexpr UINT_PTR kAnimTimerId = 1;
    static constexpr UINT_PTR kCrashGuardTimerId = 2;
};

} // namespace nsm
