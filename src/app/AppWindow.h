#pragma once

#include "app/ServiceManager.h"
#include "common/Config.h"
#include "common/Protocol.h"
#include "shell/CompositionHost.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace nsm {

class AppWindow {
public:
    AppWindow();
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    bool Create(HINSTANCE hInstance, int initialTab = 0);
    int RunMessageLoop();
    void Destroy();

    HWND Hwnd() const noexcept { return hwnd_; }
    void SwitchTab(int tab);

private:
    enum class ControlKind {
        NavTab,
        TitleMin,
        TitleMax,
        TitleClose,
        Chip,
        Swatch,
        Slider,
        Button,
        PresetCard,
    };

    enum class ControlId {
        None = 0,
        NavWelcome,
        NavStartMenu,
        NavTaskbar,
        NavWidgets,
        NavContextMenu,
        NavCorners,
        NavAdvanced,
        SidebarReload,
        TitleMin,
        TitleMax,
        TitleClose,

        // Welcome quick presets & toggles
        PresetWin11Glass,
        PresetSpotlight,
        PresetFloatingPill,
        PresetFrostedLight,
        QuickStartPos,

        // Start Menu controls
        SmEnabled,
        SmBackdrop,
        SmTheme,
        SmAutoTheme,
        SmBorder,
        SmPosition,
        SmOpacity,
        SmWidth,
        SmPillHeight,
        SmRadius,
        SmBottomGap,
        SmMaxResults,
        SmPinnedCount,
        SmPinnedStrip,
        SmPinnedLabels,
        SmPinnedHoverBg,
        SmSearchFiles,
        SmAppFilter,
        SmAppFilterClear,
        SmAppTogglePin,
        SmAppMoveUp,
        SmAppMoveDown,
        SmAppSetIcon,
        SmAppClearIcon,
        SmAppShowAll,
        SmAppClearPins,
        SmReset,

        // Taskbar controls
        TbPreset,
        TbEnabled,
        TbSyncMenu,
        TbScrollVolume,
        TbBackdrop,
        TbTheme,
        TbBorder,
        TbOpacity,
        TbWidth,
        TbHeight,
        TbIconScale,
        TbRadius,
        TbSideMargin,
        TbBottomMargin,
        TbMaxMode,
        TbMaxBackdrop,
        TbMaxOpacity,
        // Windows 11 system taskbar behavior controls
        TbAlign,
        TbCombine,
        TbSearchMode,
        TbTaskView,
        TbWidgets,
        TbClockSeconds,
        TbAutoHide,
        TbReset,

        // Context Menu controls
        CtxEnabled,
        CtxSyncMenu,
        CtxBackdrop,
        CtxTheme,
        CtxBorder,
        CtxOpacity,
        CtxCorners,
        CtxDensity,
        CtxBoldText,
        CtxAccentBar,
        CtxHoverRadius,
        CtxReset,

        // Desktop Widgets controls
        WdgEnabled,
        WdgSnapGrid,
        WdgGridSize,
        WdgSquircle,
        WdgBarSelect,
        WdgBarAdd,
        WdgBarRemove,
        WdgAppsEnabled,
        WdgLayout,
        WdgGridCols,
        WdgSeparate,
        WdgIconSize,
        WdgIconSpacing,
        WdgIconOpacity,
        WdgHoverScale,
        WdgBackdropStyle,
        WdgBackdropOpacity,
        WdgCornerRadius,
        WdgShowDividers,
        WdgShadowStyle,
        WdgShadowOpacity,
        WdgShadowSoftness,
        WdgShadowOffsetY,
        WdgShadowWidth,
        WdgShowLabels,
        WdgLabelSize,
        WdgLockPos,
        WdgCenterPos,
        WdgAppFilter,
        WdgAppFilterClear,
        WdgAppToggle,
        WdgAppMoveUp,
        WdgAppMoveDown,
        WdgAppShowAll,
        WdgAppClear,
        WdgClockEnabled,
        WdgClockFont,
        WdgClockScale,
        WdgClock24Hour,
        WdgClockSeconds,
        WdgClockGreeting,
        WdgClockDate,
        WdgClockShowBg,
        WdgClockCenter,
        WdgSysMonEnabled,
        WdgSysMonScale,
        WdgSysMonCpu,
        WdgSysMonRam,
        WdgSysMonBattery,
        WdgSysMonShowBg,
        WdgSysMonResetPos,
        WdgReset,

        // Window Corners (dwm.exe) controls
        CorEnabled,
        CorPreset,
        CorRadius,
        CorSmallRadius,
        CorTooltipRadius,
        CorMaxMode,
        CorAttach,
        CorUnload,
        CorReset,

        // Advanced / Service / Backup controls
        SvcAppAcrylicBg,
        SvcCheckUpdate,
        SvcExport,
        SvcImport,
        SvcInstall,
        SvcRestartApp,
        SvcRestartExplorer,
        SvcRestart,
        SvcReloadHook,
        SvcOpenFolder,
        SvcUninstall,
    };

    struct HitControl {
        ControlId id = ControlId::None;
        ControlKind kind = ControlKind::Button;
        int subIdx = 0;
        D2D1_RECT_F rect{};
        D2D1_RECT_F trackRect{}; // for sliders
        bool scrollable = true;
    };

    struct Palette {
        bool isLight = false;
        uint8_t canvasR = 21, canvasG = 23, canvasB = 26;
        uint8_t railR = 15, railG = 17, railB = 20;
        uint8_t surfR = 28, surfG = 31, surfB = 36;
        uint8_t raisedR = 40, raisedG = 45, raisedB = 53;
        uint8_t borderR = 43, borderG = 48, borderB = 56;
        uint8_t textR = 240, textG = 242, textB = 245;
        uint8_t mutedR = 140, mutedG = 147, mutedB = 160;
        uint8_t accentR = 59, accentG = 130, accentB = 246;
        uint8_t hoverBase = 255;
    };

    struct InstalledAppItem {
        std::wstring title;
        std::wstring titleLower;
        std::wstring regKey;
        bool pinned = false;
        uint32_t pinOrder = 0;
        bool widgetPinned = false;
        uint32_t widgetOrder = 0;
        bool hasCustomIcon = false;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool InitDeviceResources();
    bool InitSurface();
    bool ResizeSurface(int wPx, int hPx);
    void ApplyWindowAttributes();
    void LoadAppPrefs();
    void SaveAppPrefs() const;
    void StartUpdateCheck(bool userInitiated);
    void StartUpdateDownload();
    void RefreshLiveStatus(bool checkScheduledTask = false);
    void CommitChanges(bool saveMenu, bool saveTaskbar, bool saveCtx, bool applyOsSettings, bool immediateSignal,
                       bool saveWidgets = false, bool saveBar = false, bool savePositions = false, bool saveCorners = false);
    void StartDwmAction(bool inject);
    bool ExportSettingsToIni();
    bool ImportSettingsFromIni();
    void ShowToast(const std::wstring& message);
    void LoadInstalledApps(bool forceReload = false);
    void ReloadWidgetAppsSelection();
    void SelectWidgetBar(int barIdx);
    void SortInstalledApps();
    void SavePinnedOrderToRegistry();
    void SaveWidgetAppsToRegistry();
    void ToggleInstalledAppPin(int appIndex);
    void MoveInstalledAppPin(int appIndex, int delta);
    void ToggleWidgetApp(int appIndex);
    void MoveWidgetApp(int appIndex, int delta);
    void PickCustomIconForApp(int appIndex);
    void ClearCustomIconForApp(int appIndex);
    void ClearAllPinnedApps();
    void ClearAllWidgetApps();

    static Palette PaletteForTheme(ThemePreset theme);
    Palette ActivePalette() const;
    int ToPx(float dip) const;
    float ToDip(int px) const;

    void Render();
    void DrawNavIcon(ID2D1SolidColorBrush* br, int tabIdx, float cx, float cy, bool inverted, float alpha);
    void StartAnimTimer();
    void StepAnimations();
    float GetSwitchAnim(ControlId id, bool targetOn);

    bool HitTest(float dipX, float dipY, HitControl& outCtrl) const;
    void HandleControlAction(const HitControl& ctrl, float dipX, bool isDrag, bool isRelease);

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    int dpi_ = 96;
    float winWidthDip_ = 980.0f;
    float winHeightDip_ = 680.0f;
    int surfaceWidthPx_ = 0;
    int surfaceHeightPx_ = 0;
    int activeTab_ = 0; // 0 = Overview, 1 = Start Menu, 2 = Taskbar, 3 = Widgets, 4 = Context Menus, 5 = Window Corners, 6 = System
    float scrollYDip_ = 0.0f;
    float maxScrollYDip_ = 0.0f;

    // Top-bar & control animation state
    bool animTimerActive_ = false;
    double qpcFreqInv_ = 0.0;
    double lastAnimSec_ = 0.0;
    float navIndX_ = 0.0f;
    float navIndW_ = 0.0f;
    float targetNavIndX_ = 0.0f;
    float targetNavIndW_ = 0.0f;
    bool navIndInitialized_ = false;
    float tabActiveBlend_[7] = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float contentSlideY_ = 0.0f;
    std::unordered_map<int, float> switchAnim_;

    MenuConfig menuCfg_{};
    TaskbarConfig tbCfg_{};
    ContextMenuConfig ctxCfg_{};
    WidgetConfig widgetCfg_{};
    AppBarConfig barCfg_{};
    WindowCornersConfig cornersCfg_{};
    int selectedBarIdx_ = 0;
    bool appAcrylicBg_ = true;

    // Cached live service/shell status
    bool svcRunning_ = false;
    bool svcTaskInstalled_ = false;
    bool appInstalled_ = false;
    bool shellActive_ = false;
    bool dwmActive_ = false;
    bool dwmSymbolsCached_ = false;
    bool dwmBusy_ = false;
    std::wstring dwmStatusMsg_;
    std::mutex dwmMutex_;
    bool pendingDwmOk_ = false;
    bool pendingDwmInject_ = false;
    std::wstring pendingDwmMsg_;
    bool hasDiag_ = false;
    TaskbarDiagSnapshot diag_{};
    std::wstring statusBanner_;
    ULONGLONG toastExpireTick_ = 0;

    // GitHub auto-updater state
    bool updateChecking_ = false;
    bool updateDownloading_ = false;
    bool updateAvailable_ = false;
    bool updateUserInitiated_ = false;
    std::wstring updateLatestVer_;
    std::wstring updateDownloadUrl_;
    std::wstring updateStatusText_;
    std::mutex updateMutex_;
    ServiceManager::UpdateCheckResult pendingUpdateResult_{};
    bool pendingDownloadOk_ = false;
    std::wstring pendingDownloadErr_;

    // App picker state
    std::vector<InstalledAppItem> installedApps_;
    bool appsLoaded_ = false;
    bool appFilterFocused_ = false;
    bool showAllApps_ = false;
    std::wstring appFilterQuery_;

    // Interaction state
    std::vector<HitControl> controls_;
    ControlId hoveredId_ = ControlId::None;
    int hoveredSubIdx_ = -1;
    ControlId draggingSlider_ = ControlId::None;
    D2D1_RECT_F draggingTrack_{};
    ULONGLONG lastDragSignalTick_ = 0;

    // DirectX / Direct2D / DirectWrite / DirectComposition
    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgiFactory_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoWhiteBmp_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoDarkBmp_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> compVisual_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBrand_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtPageTitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSubtitle_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSection_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtNav_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtLabel_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtValue_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtChip_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtSmall_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtMini_;

    CompositionHost compHost_;
    std::unique_ptr<CompositionWindowSlot> compSlot_;
};

} // namespace nsm
