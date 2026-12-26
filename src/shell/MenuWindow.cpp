#include "shell/MenuWindow.h"

#include "shell/PowerActions.h"
#include "shell/TaskbarManager.h"

#include <dwmapi.h>
#include <mmsystem.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace nsm {

namespace {

constexpr float kMaxMenuWidthDip = 640.0f;
constexpr float kMaxMenuHeightDip = 520.0f;
constexpr float kHeroRowHeightDip = 60.0f;
constexpr float kNormalRowHeightDip = 38.0f;
constexpr float kEmptyRowHeightDip = 42.0f;
constexpr float kTopPadDip = 8.0f;
constexpr float kBottomGapFromSeparatorDip = 6.0f;
constexpr float kOuterMarginDip = 8.0f;

constexpr float kPowerMenuWidthDip = 166.0f;
constexpr float kPowerRowHeightDip = 34.0f;
constexpr float kPowerPadDip = 6.0f;

constexpr float kContextMenuWidthDip = 204.0f;
constexpr float kContextRowHeightDip = 34.0f;
constexpr float kContextPadDip = 6.0f;
constexpr float kMaxContextHeightDip = 256.0f;

constexpr float kVolumeOsdWidthDip = 328.0f;
constexpr float kVolumeOsdCollapsedHeightDip = 48.0f;
constexpr float kVolumeOsdMaxHeightDip = 480.0f;
constexpr float kVolumeTrackLeftDip = 48.0f;
constexpr float kVolumeTrackRightDip = 244.0f;
constexpr float kVolumeExpandBtnLeftDip = 286.0f;
constexpr double kVolumeOsdHoldSec = 1.85;

constexpr float kPropsWidthDip = 368.0f;
constexpr float kPropsHeightDip = 612.0f;

// Snappy 120fps ease-in-out durations (seconds)
constexpr double kOpenDurationSec = 0.110;
constexpr double kCloseDurationSec = 0.080;
constexpr double kHeightAnimDurationSec = 0.145;
constexpr double kResultsRevealDurationSec = 0.135;
constexpr double kResultsStaggerSec = 0.012;
constexpr double kResultsFadeOutSec = 0.100;
constexpr double kSelectorGlideSec = 0.110;
constexpr double kPopupOpenDurationSec = 0.105;
constexpr double kPopupCloseDurationSec = 0.075;
constexpr double kPopupHoverGlideSec = 0.105;

constexpr UINT kActiveAnimMs = 7;
constexpr UINT kIdleCaretMs = 33;

struct PowerItem {
    PowerAction action;
    const wchar_t* label;
};

const PowerItem kPowerItems[] = {
    {PowerAction::Lock, L"Lock"},
    {PowerAction::Sleep, L"Sleep"},
    {PowerAction::SignOut, L"Sign out"},
    {PowerAction::Restart, L"Restart"},
    {PowerAction::ShutDown, L"Shut down"},
};

// Undocumented Win10/11 fallback if DWMWA_SYSTEMBACKDROP_TYPE is unavailable.
enum ACCENT_STATE {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
    ACCENT_ENABLE_HOSTBACKDROP = 5,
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

float EaseInOutCubic(float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return (t < 0.5f)
               ? (4.0f * t * t * t)
               : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
}

float Lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

float ApproachExp(float current, float target, float speed, float dt) {
    const float k = 1.0f - std::exp(-speed * std::max(0.0f, dt));
    return current + (target - current) * k;
}

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a = 1.0f) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::clamp(a, 0.0f, 1.0f));
}

int ToPx(float dip, int dpi) {
    return static_cast<int>(std::lround(dip * (static_cast<float>(dpi) / 96.0f)));
}

float ToDip(int px, int dpi) {
    return static_cast<float>(px) * (96.0f / static_cast<float>(dpi));
}

bool PtInD2DRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

const wchar_t* kBackdropLabels[] = {L"Acrylic", L"Mica", L"Tabbed", L"Solid"};
const wchar_t* kTbBackdropLabels[] = {L"Clear", L"Acrylic", L"Mica", L"Solid"};
const BackdropStyle kTbBackdropValues[] = {
    BackdropStyle::Clear, BackdropStyle::Acrylic, BackdropStyle::Mica, BackdropStyle::Solid};
const wchar_t* kTbMaxModeLabels[] = {L"Keep", L"Restyle", L"Flatten"};
const wchar_t* kBorderLabels[] = {L"Subtle", L"Crisp", L"Accent", L"None"};
const wchar_t* kThemeNames[] = {L"Charcoal", L"Obsidian", L"Slate", L"Midnight", L"Frosted Light"};

int TaskbarBackdropToChipIndex(BackdropStyle style) {
    for (int i = 0; i < 4; ++i) {
        if (kTbBackdropValues[i] == style) return i;
    }
    return 1;
}

void LayoutChipRow(D2D1_RECT_F* rects, int count, float left, float top, float right, float bottom, float gap = 5.0f) {
    const float w = (right - left - static_cast<float>(count - 1) * gap) / static_cast<float>(count);
    for (int i = 0; i < count; ++i) {
        const float x = left + static_cast<float>(i) * (w + gap);
        rects[i] = D2D1::RectF(x, top, x + w, bottom);
    }
}

struct PropsGeometry {
    D2D1_RECT_F headerRect{0.0f, 0.0f, 326.0f, 38.0f};
    D2D1_RECT_F closeBtn{330.0f, 7.0f, 356.0f, 33.0f};
    D2D1_RECT_F tabStartMenu{16.0f, 40.0f, 181.0f, 66.0f};
    D2D1_RECT_F tabTaskbar{187.0f, 40.0f, 352.0f, 66.0f};

    // Start Menu tab controls
    D2D1_RECT_F backdropChips[4]{};
    D2D1_POINT_2F swatchCenters[5]{};
    float swatchRadius = 10.0f;
    D2D1_RECT_F opacityTrack{112.0f, 181.0f, 304.0f, 187.0f};
    D2D1_RECT_F borderChips[4]{};

    D2D1_RECT_F widthTrack{112.0f, 286.0f, 304.0f, 292.0f};
    D2D1_RECT_F pillHeightTrack{112.0f, 318.0f, 304.0f, 324.0f};
    D2D1_RECT_F maxResultsTrack{112.0f, 350.0f, 304.0f, 356.0f};
    D2D1_RECT_F bottomGapTrack{112.0f, 382.0f, 304.0f, 388.0f};
    D2D1_RECT_F windowRadiusTrack{112.0f, 448.0f, 304.0f, 454.0f};

    // Taskbar tab controls
    D2D1_RECT_F tbQuickChips[4]{}; // Enable, Sync, Docked, Floating
    D2D1_RECT_F tbBackdropChips[4]{};
    D2D1_POINT_2F tbSwatchCenters[5]{};
    D2D1_RECT_F tbOpacityTrack{112.0f, 203.0f, 304.0f, 209.0f};
    D2D1_RECT_F tbBorderChips[4]{};

    D2D1_RECT_F tbWidthTrack{112.0f, 282.0f, 304.0f, 288.0f};
    D2D1_RECT_F tbHeightTrack{112.0f, 304.0f, 304.0f, 310.0f};
    D2D1_RECT_F tbIconScaleTrack{112.0f, 326.0f, 304.0f, 332.0f};
    D2D1_RECT_F tbRadiusTrack{112.0f, 348.0f, 304.0f, 354.0f};
    D2D1_RECT_F tbSideMarginTrack{112.0f, 370.0f, 304.0f, 376.0f};
    D2D1_RECT_F tbBottomMarginTrack{112.0f, 392.0f, 304.0f, 398.0f};

    D2D1_RECT_F tbMaxModeChips[3]{};
    D2D1_RECT_F tbMaxBackdropChips[4]{};
    D2D1_RECT_F tbMaxOpacityTrack{112.0f, 488.0f, 304.0f, 494.0f};

    D2D1_RECT_F tbSysRow1Chips[4]{}; // Align, Size, Search, Combine
    D2D1_RECT_F tbSysRow2Chips[4]{}; // Task View, Widgets, Seconds, Auto-hide

    // Shared footer
    D2D1_RECT_F resetBtn{16.0f, 582.0f, 134.0f, 606.0f};
    D2D1_RECT_F doneBtn{276.0f, 582.0f, 352.0f, 606.0f};
};

PropsGeometry MakePropsGeometry() {
    PropsGeometry g;
    LayoutChipRow(g.backdropChips, 4, 112.0f, 104.0f, 352.0f, 130.0f, 5.0f);
    LayoutChipRow(g.borderChips, 4, 112.0f, 205.0f, 352.0f, 231.0f, 5.0f);
    for (int i = 0; i < 5; ++i) {
        g.swatchCenters[i] = D2D1::Point2F(122.0f + static_cast<float>(i) * 26.0f, 151.0f);
        g.tbSwatchCenters[i] = D2D1::Point2F(122.0f + static_cast<float>(i) * 26.0f, 181.0f);
    }

    LayoutChipRow(g.tbQuickChips, 4, 16.0f, 82.0f, 352.0f, 106.0f, 6.0f);
    LayoutChipRow(g.tbBackdropChips, 4, 112.0f, 138.0f, 352.0f, 162.0f, 5.0f);
    LayoutChipRow(g.tbBorderChips, 4, 112.0f, 225.0f, 352.0f, 249.0f, 5.0f);

    LayoutChipRow(g.tbMaxModeChips, 3, 112.0f, 429.0f, 352.0f, 451.0f, 5.0f);
    LayoutChipRow(g.tbMaxBackdropChips, 4, 112.0f, 456.0f, 352.0f, 478.0f, 5.0f);

    LayoutChipRow(g.tbSysRow1Chips, 4, 16.0f, 526.0f, 352.0f, 546.0f, 6.0f);
    LayoutChipRow(g.tbSysRow2Chips, 4, 16.0f, 550.0f, 352.0f, 570.0f, 6.0f);
    return g;
}

float SliderValueFromNorm(float norm, float minVal, float maxVal) {
    return minVal + std::clamp(norm, 0.0f, 1.0f) * (maxVal - minVal);
}

float SliderNormFromValue(float val, float minVal, float maxVal) {
    return std::clamp((val - minVal) / (maxVal - minVal), 0.0f, 1.0f);
}

// Geometric concentric inner corner radius for a rectangle inset from an outer rounded container.
float ConcentricRadius(float outerRadius, float inset, float maxRadius = 100.0f) {
    return std::clamp(outerRadius - inset, 0.0f, maxRadius);
}

} // namespace

MenuWindow::MenuWindow() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreqInv_ = (freq.QuadPart > 0) ? (1.0 / static_cast<double>(freq.QuadPart)) : 0.0;
    config_.LoadFromRegistry();
    standaloneTaskbarCfg_.LoadFromRegistry();
}

MenuWindow::~MenuWindow() {
    Destroy();
}

double MenuWindow::NowSeconds() const {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return static_cast<double>(now.QuadPart) * qpcFreqInv_;
}

float MenuWindow::DipScale() const {
    return static_cast<float>(dpi_) / 96.0f;
}

bool MenuWindow::IsVisible() const noexcept {
    return mainPhase_ == AnimPhase::Opening || mainPhase_ == AnimPhase::Open;
}

void MenuWindow::SetHighResTimer(bool enable) {
    if (enable && !highResTimerActive_) {
        timeBeginPeriod(1);
        highResTimerActive_ = true;
    } else if (!enable && highResTimerActive_) {
        timeEndPeriod(1);
        highResTimerActive_ = false;
    }
}

MenuWindow::ThemePalette MenuWindow::GetPalette() const {
    ThemePalette p;
    switch (MenuConfig::ResolveAutoTheme(config_.theme, config_.autoTheme)) {
    case ThemePreset::Charcoal:
        p = ThemePalette{false, 26, 26, 28, 238, 238, 240, 255, 255, 255, 156, 156, 162, 0, 103, 192, 255};
        break;
    case ThemePreset::Obsidian:
        p = ThemePalette{false, 12, 12, 15, 238, 240, 244, 255, 255, 255, 144, 148, 156, 59, 130, 246, 255};
        break;
    case ThemePreset::Slate:
        p = ThemePalette{false, 32, 39, 48, 236, 242, 248, 255, 255, 255, 152, 164, 178, 6, 182, 212, 255};
        break;
    case ThemePreset::Midnight:
        p = ThemePalette{false, 18, 22, 38, 236, 238, 250, 255, 255, 255, 148, 154, 182, 99, 102, 241, 255};
        break;
    case ThemePreset::Light:
        p = ThemePalette{true, 250, 250, 252, 18, 20, 24, 0, 0, 0, 92, 96, 106, 0, 103, 192, 0};
        break;
    }
    return p;
}

bool MenuWindow::Create(HINSTANCE hInstance, bool standaloneMode) {
    hInstance_ = hInstance;
    standaloneMode_ = standaloneMode;

    if (!InitDeviceIndependent()) {
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &MenuWindow::MainWndProc;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMenuWindowClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW pwc{};
    pwc.cbSize = sizeof(pwc);
    pwc.style = CS_HREDRAW | CS_VREDRAW;
    pwc.lpfnWndProc = &MenuWindow::PowerWndProc;
    pwc.hInstance = hInstance_;
    pwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    pwc.lpszClassName = kPowerWindowClass;
    RegisterClassExW(&pwc);

    WNDCLASSEXW cwc{};
    cwc.cbSize = sizeof(cwc);
    cwc.style = CS_HREDRAW | CS_VREDRAW;
    cwc.lpfnWndProc = &MenuWindow::ContextWndProc;
    cwc.hInstance = hInstance_;
    cwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cwc.lpszClassName = kContextWindowClass;
    RegisterClassExW(&cwc);

    WNDCLASSEXW rwc{};
    rwc.cbSize = sizeof(rwc);
    rwc.style = CS_HREDRAW | CS_VREDRAW;
    rwc.lpfnWndProc = &MenuWindow::PropertiesWndProc;
    rwc.hInstance = hInstance_;
    rwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    rwc.lpszClassName = kPropertiesWindowClass;
    RegisterClassExW(&rwc);

    WNDCLASSEXW vwc{};
    vwc.cbSize = sizeof(vwc);
    vwc.style = CS_HREDRAW | CS_VREDRAW;
    vwc.lpfnWndProc = &MenuWindow::VolumeWndProc;
    vwc.hInstance = hInstance_;
    vwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    vwc.lpszClassName = kVolumeWindowClass;
    RegisterClassExW(&vwc);

    const DWORD winStyle = compHost_.IsAvailable() ? WS_POPUP : (WS_POPUP | WS_THICKFRAME);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kMenuWindowClass,
        L"ModernStart",
        winStyle,
        0, 0, ToPx(config_.menuWidthDip, 96), ToPx(config_.pillHeightDip, 96),
        nullptr, nullptr, hInstance_, this);

    if (!hwnd_) {
        return false;
    }

    dpi_ = static_cast<int>(GetDpiForWindow(hwnd_));
    if (dpi_ <= 0) dpi_ = 96;

    ApplyWindowAttributes(hwnd_);

    // Pre-allocate swapchain at max width/height so live sizing & animations never call ResizeBuffers.
    if (!InitSurface(hwnd_, ToPx(kMaxMenuWidthDip, dpi_), ToPx(kMaxMenuHeightDip, dpi_), config_.windowRadiusDip,
                     mainSwapChain_, mainCompTarget_, mainCompVisual_, mainEffectGroup_, mainSlot_, mainTargetBitmap_)) {
        return false;
    }

    const float fullPowerH = kPowerPadDip * 2 + kPowerRowHeightDip * static_cast<float>(std::size(kPowerItems));
    const float popupRadius = std::min(config_.windowRadiusDip, 14.0f);
    powerHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kPowerWindowClass,
        L"ModernStartPower",
        winStyle,
        0, 0, ToPx(kPowerMenuWidthDip, dpi_), ToPx(fullPowerH, dpi_),
        hwnd_, nullptr, hInstance_, this);

    if (powerHwnd_) {
        ApplyWindowAttributes(powerHwnd_);
        InitSurface(powerHwnd_, ToPx(kPowerMenuWidthDip, dpi_), ToPx(fullPowerH, dpi_), popupRadius,
                    powerSwapChain_, powerCompTarget_, powerCompVisual_, powerEffectGroup_, powerSlot_, powerTargetBitmap_);
    }

    contextHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kContextWindowClass,
        L"ModernStartContext",
        winStyle,
        0, 0, ToPx(kContextMenuWidthDip, dpi_), ToPx(kMaxContextHeightDip, dpi_),
        hwnd_, nullptr, hInstance_, this);

    if (contextHwnd_) {
        ApplyWindowAttributes(contextHwnd_);
        InitSurface(contextHwnd_, ToPx(kContextMenuWidthDip, dpi_), ToPx(kMaxContextHeightDip, dpi_), popupRadius,
                    contextSwapChain_, contextCompTarget_, contextCompVisual_, contextEffectGroup_, contextSlot_, contextTargetBitmap_);
    }

    propertiesHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kPropertiesWindowClass,
        L"ModernStart Properties",
        winStyle,
        0, 0, ToPx(kPropsWidthDip, dpi_), ToPx(kPropsHeightDip, dpi_),
        hwnd_, nullptr, hInstance_, this);

    if (propertiesHwnd_) {
        ApplyWindowAttributes(propertiesHwnd_);
        InitSurface(propertiesHwnd_, ToPx(kPropsWidthDip, dpi_), ToPx(kPropsHeightDip, dpi_), popupRadius,
                    propsSwapChain_, propsCompTarget_, propsCompVisual_, propsEffectGroup_, propsSlot_, propsTargetBitmap_);
    }

    volumeDpi_ = dpi_;
    volumeHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE,
        kVolumeWindowClass,
        L"ModernStartVolume",
        WS_POPUP,
        0, 0, ToPx(kVolumeOsdWidthDip, volumeDpi_), ToPx(kVolumeOsdMaxHeightDip, volumeDpi_),
        hwnd_, nullptr, hInstance_, this);

    if (volumeHwnd_) {
        ApplyWindowAttributes(volumeHwnd_);
        const float volRad = GetVolumeCornerRadiusDip(kVolumeOsdCollapsedHeightDip);
        InitSurface(volumeHwnd_, ToPx(kVolumeOsdWidthDip, volumeDpi_), ToPx(kVolumeOsdMaxHeightDip, volumeDpi_), volRad,
                    volumeSwapChain_, volumeCompTarget_, volumeCompVisual_, volumeEffectGroup_, volumeSlot_, volumeTargetBitmap_);
    }

    curHeightDip_ = config_.pillHeightDip;
    startHeightDip_ = config_.pillHeightDip;
    targetHeightDip_ = config_.pillHeightDip;

    indexer_.Start(hwnd_);

    if (!standaloneMode_) {
        SetTimer(hwnd_, kCrashGuardTimerId, 8000, nullptr);
    }

    return true;
}

void MenuWindow::Destroy() {
    indexer_.Stop();
    iconBitmapCache_.clear();

    SetHighResTimer(false);
    animTimerActive_ = false;
    currentAnimIntervalMs_ = 0;
    mainPhase_ = AnimPhase::Hidden;
    powerPhase_ = AnimPhase::Hidden;
    contextPhase_ = AnimPhase::Hidden;
    propsPhase_ = AnimPhase::Hidden;
    volumePhase_ = AnimPhase::Hidden;

    if (volumeHwnd_) {
        DestroyWindow(volumeHwnd_);
        volumeHwnd_ = nullptr;
    }
    if (propertiesHwnd_) {
        DestroyWindow(propertiesHwnd_);
        propertiesHwnd_ = nullptr;
    }
    if (contextHwnd_) {
        DestroyWindow(contextHwnd_);
        contextHwnd_ = nullptr;
    }
    if (powerHwnd_) {
        DestroyWindow(powerHwnd_);
        powerHwnd_ = nullptr;
    }
    if (hwnd_) {
        KillTimer(hwnd_, kAnimTimerId);
        KillTimer(hwnd_, kCrashGuardTimerId);
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }

    DiscardGraphicsResources();

    if (hInstance_) {
        UnregisterClassW(kMenuWindowClass, hInstance_);
        UnregisterClassW(kPowerWindowClass, hInstance_);
        UnregisterClassW(kContextWindowClass, hInstance_);
        UnregisterClassW(kPropertiesWindowClass, hInstance_);
        UnregisterClassW(kVolumeWindowClass, hInstance_);
    }
}

bool MenuWindow::InitDeviceIndependent() {
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    const wchar_t* fontName = L"Segoe UI Variable Text";
    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"", inputFont_.GetAddressOf());
    if (inputFont_) {
        inputFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        inputFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 14.5f, L"", heroTitleFont_.GetAddressOf());
    if (heroTitleFont_) {
        heroTitleFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        dwriteFactory_->CreateEllipsisTrimmingSign(heroTitleFont_.Get(), &ellipsis);
        heroTitleFont_->SetTrimming(&trim, ellipsis.Get());
    }

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"", heroSubFont_.GetAddressOf());

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 13.5f, L"", rowTitleFont_.GetAddressOf());
    if (rowTitleFont_) {
        rowTitleFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        rowTitleFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        dwriteFactory_->CreateEllipsisTrimmingSign(rowTitleFont_.Get(), &ellipsis);
        rowTitleFont_->SetTrimming(&trim, ellipsis.Get());
    }

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"", rowCatFont_.GetAddressOf());
    if (rowCatFont_) {
        rowCatFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        rowCatFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        rowCatFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"", powerFont_.GetAddressOf());
    if (powerFont_) {
        powerFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        powerFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 10.5f, L"", propSectionFont_.GetAddressOf());
    if (propSectionFont_) {
        propSectionFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }

    auto makeIconFont = [&](float sz, Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        dwriteFactory_->CreateTextFormat(L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                         DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"", out.GetAddressOf());
        if (!out) {
            dwriteFactory_->CreateTextFormat(L"Segoe MDL2 Assets", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sz, L"", out.GetAddressOf());
        }
        if (out) {
            out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    };
    makeIconFont(15.0f, fluentIconFont_);
    makeIconFont(11.5f, fluentIconSmallFont_);

    dwriteFactory_->CreateTextFormat(fontName, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"", propSmallFont_.GetAddressOf());
    if (propSmallFont_) {
        propSmallFont_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        propSmallFont_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };
    hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        featureLevels, ARRAYSIZE(featureLevels), D3D11_SDK_VERSION,
        d3dDevice_.GetAddressOf(), nullptr, nullptr);
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
            featureLevels, ARRAYSIZE(featureLevels), D3D11_SDK_VERSION,
            d3dDevice_.GetAddressOf(), nullptr, nullptr);
    }
    if (FAILED(hr)) return false;

    hr = d3dDevice_.As(&dxgiDevice_);
    if (FAILED(hr)) return false;

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    dxgiDevice_->GetAdapter(&adapter);
    adapter->GetParent(IID_PPV_ARGS(&dxgiFactory_));

    hr = d2dFactory_->CreateDevice(dxgiDevice_.Get(), d2dDevice_.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dCtx_.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = DCompositionCreateDevice(dxgiDevice_.Get(), IID_PPV_ARGS(&dcompDevice_));
    if (FAILED(hr)) return false;

    compHost_.Initialize();
    return true;
}

bool MenuWindow::InitSurface(
    HWND hwnd, int widthPx, int heightPx, float radiusDip,
    Microsoft::WRL::ComPtr<IDXGISwapChain1>& swapChain,
    Microsoft::WRL::ComPtr<IDCompositionTarget>& compTarget,
    Microsoft::WRL::ComPtr<IDCompositionVisual>& compVisual,
    Microsoft::WRL::ComPtr<IDCompositionEffectGroup>& effectGroup,
    std::unique_ptr<CompositionWindowSlot>& winCompSlot,
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>& targetBitmap) {

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = static_cast<UINT>(std::max(1, widthPx));
    scDesc.Height = static_cast<UINT>(std::max(1, heightPx));
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.Stereo = FALSE;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = dxgiFactory_->CreateSwapChainForComposition(dxgiDevice_.Get(), &scDesc, nullptr, swapChain.GetAddressOf());
    if (FAILED(hr)) return false;

    RECT cur{};
    GetClientRect(hwnd, &cur);
    const float curW = static_cast<float>(std::max<LONG>(1, cur.right - cur.left));
    const float curH = static_cast<float>(std::max<LONG>(1, cur.bottom - cur.top));
    const float radPx = radiusDip * (static_cast<float>(dpi_) / 96.0f);

    if (!compHost_.IsAvailable() ||
        !compHost_.CreateWindowSlot(hwnd, swapChain.Get(), curW, curH, radPx, config_.backdrop, winCompSlot)) {
        hr = dcompDevice_->CreateTargetForHwnd(hwnd, TRUE, compTarget.GetAddressOf());
        if (FAILED(hr)) return false;

        hr = dcompDevice_->CreateVisual(compVisual.GetAddressOf());
        if (FAILED(hr)) return false;

        if (SUCCEEDED(dcompDevice_->CreateEffectGroup(effectGroup.GetAddressOf())) && effectGroup) {
            effectGroup->SetOpacity(1.0f);
            compVisual->SetEffect(effectGroup.Get());
        }

        compVisual->SetContent(swapChain.Get());
        compTarget->SetRoot(compVisual.Get());
        dcompDevice_->Commit();
    }

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&surface));
    if (FAILED(hr)) return false;

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));

    hr = d2dCtx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, targetBitmap.GetAddressOf());
    return SUCCEEDED(hr);
}

void MenuWindow::ResizeSurface(
    HWND hwnd, int widthPx, int heightPx,
    Microsoft::WRL::ComPtr<IDXGISwapChain1>& swapChain,
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>& targetBitmap) {

    if (!swapChain || !d2dCtx_) return;
    d2dCtx_->SetTarget(nullptr);
    targetBitmap.Reset();

    const HRESULT hr = swapChain->ResizeBuffers(
        0, static_cast<UINT>(std::max(1, widthPx)), static_cast<UINT>(std::max(1, heightPx)),
        DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        return;
    }

    Microsoft::WRL::ComPtr<IDXGISurface> surface;
    if (SUCCEEDED(swapChain->GetBuffer(0, IID_PPV_ARGS(&surface)))) {
        const int winDpi = static_cast<int>(GetDpiForWindow(hwnd));
        const float effDpi = static_cast<float>(winDpi > 0 ? winDpi : dpi_);
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            effDpi, effDpi);
        d2dCtx_->CreateBitmapFromDxgiSurface(surface.Get(), &props, targetBitmap.GetAddressOf());
    }
}

void MenuWindow::DiscardGraphicsResources() {
    if (d2dCtx_) d2dCtx_->SetTarget(nullptr);
    mainSlot_.reset();
    mainTargetBitmap_.Reset();
    mainEffectGroup_.Reset();
    mainCompVisual_.Reset();
    mainCompTarget_.Reset();
    mainSwapChain_.Reset();

    powerSlot_.reset();
    powerTargetBitmap_.Reset();
    powerEffectGroup_.Reset();
    powerCompVisual_.Reset();
    powerCompTarget_.Reset();
    powerSwapChain_.Reset();

    contextSlot_.reset();
    contextTargetBitmap_.Reset();
    contextEffectGroup_.Reset();
    contextCompVisual_.Reset();
    contextCompTarget_.Reset();
    contextSwapChain_.Reset();

    propsSlot_.reset();
    propsTargetBitmap_.Reset();
    propsEffectGroup_.Reset();
    propsCompVisual_.Reset();
    propsCompTarget_.Reset();
    propsSwapChain_.Reset();

    volumeSlot_.reset();
    volumeTargetBitmap_.Reset();
    volumeEffectGroup_.Reset();
    volumeCompVisual_.Reset();
    volumeCompTarget_.Reset();
    volumeSwapChain_.Reset();
    volumeAppIconCache_.clear();

    compHost_.Shutdown();
    dcompDevice_.Reset();
    d2dCtx_.Reset();
    d2dDevice_.Reset();
    dxgiFactory_.Reset();
    dxgiDevice_.Reset();
    d3dDevice_.Reset();
}

void MenuWindow::ApplyWindowAttributes(HWND hwnd) {
    if (!hwnd) return;
    const ThemePalette pal = GetPalette();

    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    const BOOL dark = pal.isLight ? FALSE : TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    if (compHost_.IsAvailable()) {
        // Let Windows.UI.Composition render hardware-antialiased custom 0-24px corners + host backdrop blur.
        const BOOL useHostBackdrop = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &useHostBackdrop, sizeof(useHostBackdrop));

        const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

        const DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_NONE;
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));

        const COLORREF borderCol = 0xFFFFFFFE; // DWMWA_COLOR_NONE
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderCol, sizeof(borderCol));
    } else {
        DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
        if (config_.windowRadiusDip < 2.0f) {
            corner = DWMWCP_DONOTROUND;
        } else if (config_.windowRadiusDip < 6.0f) {
            corner = DWMWCP_ROUNDSMALL;
        }
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

        COLORREF borderCol = pal.isLight ? RGB(204, 204, 210) : RGB(72, 72, 76);
        if (config_.border == BorderStyle::Crisp) {
            borderCol = pal.isLight ? RGB(140, 140, 148) : RGB(126, 126, 134);
        } else if (config_.border == BorderStyle::Accent) {
            borderCol = RGB(pal.accentR, pal.accentG, pal.accentB);
        } else if (config_.border == BorderStyle::None) {
            borderCol = 0xFFFFFFFE;
        }
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderCol, sizeof(borderCol));

        DWM_SYSTEMBACKDROP_TYPE backdrop = DWMSBT_TRANSIENTWINDOW;
        if (config_.backdrop == BackdropStyle::Mica) {
            backdrop = DWMSBT_MAINWINDOW;
        } else if (config_.backdrop == BackdropStyle::Tabbed) {
            backdrop = DWMSBT_TABBEDWINDOW;
        } else if (config_.backdrop == BackdropStyle::Solid) {
            backdrop = DWMSBT_NONE;
        }

        const HRESULT hr = DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
        if (FAILED(hr) && config_.backdrop == BackdropStyle::Acrylic) {
            HMODULE user32 = GetModuleHandleW(L"user32.dll");
            if (user32) {
                auto setWca = reinterpret_cast<FnSetWindowCompositionAttribute>(
                    GetProcAddress(user32, "SetWindowCompositionAttribute"));
                if (setWca) {
                    ACCENT_POLICY policy{};
                    policy.AccentState = ACCENT_ENABLE_ACRYLICBLURBEHIND;
                    policy.AccentFlags = 2;
                    policy.GradientColor = pal.isLight ? 0xCCF2F2F6 : 0xCC1E1E20;
                    WINDOWCOMPOSITIONATTRIBDATA data{19, &policy, sizeof(policy)};
                    setWca(hwnd, &data);
                }
            }
        }
    }

    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void MenuWindow::SyncSlotGeometry(
    CompositionWindowSlot* slot, IDCompositionEffectGroup* fallbackEffect,
    float widthDip, float heightDip, float radiusDip, float opacity) {
    if (compHost_.IsAvailable() && slot) {
        const float scale = DipScale();
        compHost_.UpdateSlot(
            slot, config_.backdrop,
            static_cast<float>(ToPx(widthDip, dpi_)),
            static_cast<float>(ToPx(heightDip, dpi_)),
            radiusDip * scale, opacity);
    } else if (fallbackEffect && dcompDevice_) {
        fallbackEffect->SetOpacity(opacity);
    }
}

void MenuWindow::ApplyAttributesToAllWindows() {
    ApplyWindowAttributes(hwnd_);
    ApplyWindowAttributes(powerHwnd_);
    ApplyWindowAttributes(contextHwnd_);
    ApplyWindowAttributes(propertiesHwnd_);
    ApplyWindowAttributes(volumeHwnd_);
}

TaskbarConfig MenuWindow::ActiveTaskbarConfig() const {
    return taskbarMgr_ ? taskbarMgr_->Config() : standaloneTaskbarCfg_;
}

void MenuWindow::CommitTaskbarConfig(const TaskbarConfig& cfg, bool saveNow, bool applyOs) {
    standaloneTaskbarCfg_ = cfg;
    standaloneTaskbarCfg_.Clamp();
    if (taskbarMgr_) {
        taskbarMgr_->ApplyConfig(standaloneTaskbarCfg_, saveNow, applyOs);
    } else if (saveNow) {
        if (applyOs) standaloneTaskbarCfg_.ApplySystemSettingsToOS();
        standaloneTaskbarCfg_.SaveToRegistry();
    }
    if (IsVisible() && currentMonitorWork_.bottom > currentMonitorWork_.top &&
        propsDraggingSlider_ == PropControlId::None) {
        HMONITOR hMon = MonitorFromPoint(lastAnchorPt_, MONITOR_DEFAULTTOPRIMARY);
        const int gapPx = ToPx(config_.bottomGapDip, dpi_);
        anchorBottomPx_ = ComputeEffectiveWorkBottom(hMon, currentMonitorWork_) - gapPx;
        anchorTopPx_ = currentMonitorWork_.top + gapPx;
        UpdateWindowLayoutAndPosition(false);
    }
}

LONG MenuWindow::ComputeEffectiveWorkBottom(HMONITOR mon, const RECT& workRect) const {
    LONG bottom = workRect.bottom;
    LONG tbTop = 0;
    if (taskbarMgr_ && taskbarMgr_->GetBottomTaskbarTopPx(mon, tbTop)) {
        bottom = std::min(bottom, tbTop);
    }
    return bottom;
}

void MenuWindow::ApplyConfig(const MenuConfig& cfg, bool saveToRegistry) {
    const MenuConfig prev = config_;
    config_ = cfg;
    config_.Clamp();

    if (taskbarMgr_) {
        taskbarMgr_->SetMenuConfig(config_);
    }

    const bool attrChanged =
        prev.backdrop != config_.backdrop ||
        prev.theme != config_.theme ||
        prev.border != config_.border ||
        (!compHost_.IsAvailable() && std::abs(prev.windowRadiusDip - config_.windowRadiusDip) > 0.1f);

    if (attrChanged) {
        ApplyAttributesToAllWindows();
    }

    if (currentMonitorWork_.bottom > currentMonitorWork_.top) {
        HMONITOR hMon = MonitorFromPoint(lastAnchorPt_, MONITOR_DEFAULTTOPRIMARY);
        const int gapPx = ToPx(config_.bottomGapDip, dpi_);
        anchorBottomPx_ = ComputeEffectiveWorkBottom(hMon, currentMonitorWork_) - gapPx;
        anchorTopPx_ = currentMonitorWork_.top + gapPx;
    }

    if (prev.maxResults != config_.maxResults && !query_.empty()) {
        OnQueryChanged(false);
    } else {
        RefreshPinnedApps();
        const LayoutMetrics target = ComputeTargetLayout(hits_, emptySearchMessage_);
        curHeightDip_ = target.height;
        startHeightDip_ = target.height;
        targetHeightDip_ = target.height;
        if (selectorInitialized_) {
            selectorInitialized_ = false;
            TriggerSelectorAnimation();
        }
        UpdateWindowLayoutAndPosition(false);
        if (IsVisible()) {
            RenderMain();
        }
    }

    if (powerPhase_ != AnimPhase::Hidden) RenderPowerPopup();
    if (contextPhase_ != AnimPhase::Hidden) RenderContextPopup();
    if (propsPhase_ != AnimPhase::Hidden) RenderPropertiesPopup();

    if (saveToRegistry) {
        config_.SaveToRegistry();
    }
}

void MenuWindow::ToggleAtPoint(POINT anchorPt, bool forceBottom) {
    if (IsVisible()) {
        Hide();
    } else {
        ShowAtPoint(anchorPt, forceBottom);
    }
}

void MenuWindow::RefreshPinnedApps() {
    if (!config_.showPinnedStrip) {
        pinnedApps_.clear();
        return;
    }
    if (indexer_.ReloadPinnedFromRegistry()) {
        iconBitmapCache_.clear();
    }
    const size_t count = static_cast<size_t>(std::clamp(config_.pinnedCount, 3, 8));
    pinnedApps_ = indexer_.GetPinnedOrFrequentApps(count);
    for (const auto& app : pinnedApps_) {
        IconBitmapData dummy;
        indexer_.GetOrRequestIcon(app.entryId, dummy);
    }
}

void MenuWindow::ShowAtPoint(POINT anchorPt, bool forceBottom) {
    if (!hwnd_) return;

    config_.LoadFromRegistry();
    openedFromTaskbar_ = forceBottom;
    ApplyAttributesToAllWindows();

    lastAnchorPt_ = anchorPt;
    HMONITOR hMon = MonitorFromPoint(anchorPt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);
    currentMonitorWork_ = mi.rcWork;

    // Reveal taskbar over fullscreen games or auto-hide when Start Menu opens
    if (taskbarMgr_) {
        taskbarMgr_->OnStartMenuVisibilityChanged(true, hMon);
    }

    query_.clear();
    autocompleteSuffix_.clear();
    caretPos_ = 0;
    selectAll_ = false;
    emptySearchMessage_ = false;
    hits_.clear();
    closingHits_.clear();
    closingEmptyMsg_ = false;
    fadingOutResults_ = false;
    resultsFade_ = 0.0f;
    rowRevealStarts_.clear();
    selectedIndex_ = 0;
    hoveredIndex_ = -1;
    hoveredZone_ = HitZone::None;
    rowHoverFades_.clear();
    pinnedHoverPos_.clear();
    pinnedHoverVel_.clear();
    clearHoverFade_ = 0.0f;
    powerHoverFade_ = 0.0f;
    selectorInitialized_ = false;

    const int approxDpi = static_cast<int>(GetDpiForWindow(hwnd_));
    const bool dpiChanged = (approxDpi > 0 && approxDpi != dpi_);
    if (approxDpi > 0) dpi_ = approxDpi;

    const int gapPx = ToPx(config_.bottomGapDip, dpi_);
    anchorBottomPx_ = ComputeEffectiveWorkBottom(hMon, mi.rcWork) - gapPx;
    anchorCenterXPx_ = (mi.rcWork.left + mi.rcWork.right) / 2;

    const double now = NowSeconds();
    lastFrameTime_ = now;
    caretPulseResetTime_ = now;

    mainPhase_ = AnimPhase::Opening;
    mainPhaseStart_ = now;
    mainFade_ = 0.0f;
    mainSlideYDip_ = IsTopMode() ? -8.0f : 8.0f;
    RefreshPinnedApps();
    // Refresh index in the background if >15s stale (picks up Store/MSIX apps automatically).
    const ULONGLONG lastIdx = indexer_.LastIndexTick64();
    if (lastIdx > 0 && (GetTickCount64() - lastIdx) > 15000ULL) {
        indexer_.RefreshIndexAsync();
    }
    const LayoutMetrics initialLayout = ComputeTargetLayout(hits_, emptySearchMessage_);
    curHeightDip_ = initialLayout.height;
    startHeightDip_ = initialLayout.height;
    targetHeightDip_ = initialLayout.height;
    heightAnimStart_ = now;
    heightAnimDuration_ = kHeightAnimDurationSec;

    const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
    if (IsCenterMode()) {
        const int initHPx = ToPx(initialLayout.height, dpi_);
        anchorTopPx_ = mi.rcWork.top + std::max(gapPx, static_cast<int>(std::lround((workH - initHPx) * 0.38)));
    } else {
        anchorTopPx_ = mi.rcWork.top + gapPx;
    }

    SyncSlotGeometry(mainSlot_.get(), mainEffectGroup_.Get(), config_.menuWidthDip, curHeightDip_, config_.windowRadiusDip, 0.0f);
    if (!compHost_.IsAvailable() && dcompDevice_) {
        dcompDevice_->Commit();
    }

    UpdateWindowLayoutAndPosition(dpiChanged);

    const int finalDpi = static_cast<int>(GetDpiForWindow(hwnd_));
    if (finalDpi > 0 && finalDpi != dpi_) {
        dpi_ = finalDpi;
        const int finalGapPx = ToPx(config_.bottomGapDip, dpi_);
        anchorBottomPx_ = ComputeEffectiveWorkBottom(hMon, mi.rcWork) - finalGapPx;
        if (IsCenterMode()) {
            const int initHPx = ToPx(initialLayout.height, dpi_);
            anchorTopPx_ = mi.rcWork.top + std::max(finalGapPx, static_cast<int>(std::lround((workH - initHPx) * 0.38)));
        } else {
            anchorTopPx_ = mi.rcWork.top + finalGapPx;
        }
        UpdateWindowLayoutAndPosition(true);
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    RenderMain();
    StartAnimTimer();
}

void MenuWindow::Hide() {
    if (mainPhase_ == AnimPhase::Hidden || mainPhase_ == AnimPhase::Closing) {
        return;
    }

    if (taskbarMgr_) {
        taskbarMgr_->OnStartMenuVisibilityChanged(false, nullptr);
    }

    HideProperties();
    HideContextMenu();
    HidePowerPopup();

    const double now = NowSeconds();
    lastFrameTime_ = now;
    mainPhase_ = AnimPhase::Closing;
    mainPhaseStart_ = now;
    targetHeightDip_ = curHeightDip_;
    startHeightDip_ = curHeightDip_;

    StartAnimTimer();
}

MenuWindow::LayoutMetrics MenuWindow::ComputeTargetLayout(const std::vector<SearchHit>& hits, bool showEmptyMsg) const {
    LayoutMetrics m;
    m.width = config_.menuWidthDip;
    const bool isTop = IsTopMode();
    const float kPinnedStripH = config_.showPinnedLabels ? 92.0f : 66.0f;
    const bool showStrip = hits.empty() && !showEmptyMsg && ShowPinnedStripNow();

    auto buildPinnedRects = [&](float topY) {
        const size_t n = pinnedApps_.size();
        if (n == 0) return;
        const float padX = 12.0f;
        const float padTop = config_.showPinnedLabels ? 12.0f : 9.0f;
        const float padBottom = config_.showPinnedLabels ? 10.0f : 9.0f;
        const float gap = 9.0f;
        const float availW = m.width - padX * 2.0f;
        const float tileW = (availW - gap * static_cast<float>(n - 1)) / static_cast<float>(n);
        for (size_t i = 0; i < n; ++i) {
            const float lx = padX + static_cast<float>(i) * (tileW + gap);
            m.pinnedRects.push_back(D2D1::RectF(lx, topY + padTop, lx + tileW, topY + kPinnedStripH - padBottom));
        }
    };

    if (isTop) {
        m.searchBarY = 0.0f;
        float y = config_.pillHeightDip;
        if (showStrip) {
            buildPinnedRects(y);
            y += kPinnedStripH;
        } else if (!hits.empty() || showEmptyMsg) {
            y += kBottomGapFromSeparatorDip;
            if (hits.empty()) {
                m.itemRects.push_back(D2D1::RectF(kOuterMarginDip, y, m.width - kOuterMarginDip, y + kEmptyRowHeightDip));
                y += kEmptyRowHeightDip;
            } else {
                for (size_t i = 0; i < hits.size(); ++i) {
                    const float h = (i == 0) ? kHeroRowHeightDip : kNormalRowHeightDip;
                    m.itemRects.push_back(D2D1::RectF(kOuterMarginDip, y, m.width - kOuterMarginDip, y + h));
                    y += h + 2.0f;
                }
            }
            y += kTopPadDip;
        }
        m.height = y;
    } else {
        float y = 0.0f;
        if (showStrip) {
            buildPinnedRects(0.0f);
            y = kPinnedStripH;
        } else if (!hits.empty() || showEmptyMsg) {
            y = kTopPadDip;
            if (hits.empty()) {
                m.itemRects.push_back(D2D1::RectF(kOuterMarginDip, y, m.width - kOuterMarginDip, y + kEmptyRowHeightDip));
                y += kEmptyRowHeightDip;
            } else {
                for (size_t i = 0; i < hits.size(); ++i) {
                    const float h = (i == 0) ? kHeroRowHeightDip : kNormalRowHeightDip;
                    m.itemRects.push_back(D2D1::RectF(kOuterMarginDip, y, m.width - kOuterMarginDip, y + h));
                    y += h + 2.0f;
                }
            }
            y += kBottomGapFromSeparatorDip;
        }

        m.searchBarY = y;
        m.height = m.searchBarY + config_.pillHeightDip;
    }

    const float barCenterY = m.searchBarY + config_.pillHeightDip * 0.5f;
    m.powerBtnRect = D2D1::RectF(m.width - 42.0f, barCenterY - 15.0f, m.width - 12.0f, barCenterY + 15.0f);
    m.clearBtnRect = D2D1::RectF(m.width - 74.0f, barCenterY - 15.0f, m.width - 44.0f, barCenterY + 15.0f);
    m.searchTextRect = D2D1::RectF(42.0f, m.searchBarY + 4.0f, m.clearBtnRect.left - 6.0f, m.searchBarY + config_.pillHeightDip - 4.0f);

    return m;
}

MenuWindow::LayoutMetrics MenuWindow::ComputeAnimatedLayout(
    float curHeightDip, const std::vector<SearchHit>& hits, bool showEmptyMsg) const {

    LayoutMetrics target = ComputeTargetLayout(hits, showEmptyMsg);
    LayoutMetrics anim = target;
    const bool isTop = IsTopMode();

    anim.height = std::max(config_.pillHeightDip, curHeightDip);
    anim.searchBarY = isTop ? 0.0f : (anim.height - config_.pillHeightDip);

    const float barCenterY = anim.searchBarY + config_.pillHeightDip * 0.5f;
    anim.powerBtnRect = D2D1::RectF(anim.width - 42.0f, barCenterY - 15.0f, anim.width - 12.0f, barCenterY + 15.0f);
    anim.clearBtnRect = D2D1::RectF(anim.width - 74.0f, barCenterY - 15.0f, anim.width - 44.0f, barCenterY + 15.0f);
    anim.searchTextRect = D2D1::RectF(42.0f, anim.searchBarY + 4.0f, anim.clearBtnRect.left - 6.0f, anim.searchBarY + config_.pillHeightDip - 4.0f);

    if (!isTop) {
        const float deltaY = std::min(0.0f, anim.searchBarY - target.searchBarY);
        for (auto& r : anim.itemRects) {
            r.top += deltaY;
            r.bottom += deltaY;
        }
        for (auto& r : anim.pinnedRects) {
            r.top += deltaY;
            r.bottom += deltaY;
        }
    }
    return anim;
}

void MenuWindow::UpdateWindowLayoutAndPosition(bool forceResizeSwapchains) {
    if (!hwnd_) return;

    if (forceResizeSwapchains) {
        ResizeSurface(hwnd_, ToPx(kMaxMenuWidthDip, dpi_), ToPx(kMaxMenuHeightDip, dpi_),
                      mainSwapChain_, mainTargetBitmap_);
        const float fullPowerH = kPowerPadDip * 2 + kPowerRowHeightDip * static_cast<float>(std::size(kPowerItems));
        ResizeSurface(powerHwnd_, ToPx(kPowerMenuWidthDip, dpi_), ToPx(fullPowerH, dpi_),
                      powerSwapChain_, powerTargetBitmap_);
        ResizeSurface(contextHwnd_, ToPx(kContextMenuWidthDip, dpi_), ToPx(kMaxContextHeightDip, dpi_),
                      contextSwapChain_, contextTargetBitmap_);
        ResizeSurface(propertiesHwnd_, ToPx(kPropsWidthDip, dpi_), ToPx(kPropsHeightDip, dpi_),
                      propsSwapChain_, propsTargetBitmap_);
    }

    const int widthPx = ToPx(config_.menuWidthDip, dpi_);
    const int heightPx = std::max(1, ToPx(curHeightDip_, dpi_));
    const int slidePx = ToPx(mainSlideYDip_, dpi_);

    const bool isTop = IsTopMode();
    int x = anchorCenterXPx_ - widthPx / 2;
    int y = isTop ? (anchorTopPx_ + slidePx) : (anchorBottomPx_ - heightPx + slidePx);

    if (currentMonitorWork_.right > currentMonitorWork_.left) {
        const int margin = ToPx(8.0f, dpi_);
        x = std::clamp(x, static_cast<int>(currentMonitorWork_.left) + margin,
                       static_cast<int>(currentMonitorWork_.right) - widthPx - margin);
        if (isTop) {
            y = std::min(y, static_cast<int>(currentMonitorWork_.bottom) - heightPx - margin);
        } else {
            y = std::max(y, static_cast<int>(currentMonitorWork_.top) + margin);
        }
    }

    RECT cur{};
    GetWindowRect(hwnd_, &cur);
    const bool sizeChanged = ((cur.right - cur.left) != widthPx) || ((cur.bottom - cur.top) != heightPx);
    const bool posChanged = (cur.left != x) || (cur.top != y);

    if (sizeChanged || posChanged) {
        UINT flags = SWP_NOACTIVATE | SWP_NOZORDER;
        if (!sizeChanged) flags |= SWP_NOSIZE;
        if (!posChanged) flags |= SWP_NOMOVE;
        SetWindowPos(hwnd_, nullptr, x, y, widthPx, heightPx, flags);
    }
    SyncSlotGeometry(mainSlot_.get(), mainEffectGroup_.Get(), config_.menuWidthDip, curHeightDip_, config_.windowRadiusDip, mainFade_);

    const float popupRadius = std::min(config_.windowRadiusDip, 14.0f);

    if (powerHwnd_ && powerPhase_ != AnimPhase::Hidden) {
        const float fullPowerH = kPowerPadDip * 2 + kPowerRowHeightDip * static_cast<float>(std::size(kPowerItems));
        const int pw = ToPx(kPowerMenuWidthDip, dpi_);
        const int ph = ToPx(fullPowerH, dpi_);
        const int pSlidePx = ToPx(powerSlideYDip_, dpi_);
        const int px = x + widthPx - pw;
        const int py = isTop
                           ? (y + ToPx(config_.pillHeightDip + 6.0f, dpi_) + pSlidePx)
                           : ((y + heightPx) - ToPx(config_.pillHeightDip + 6.0f, dpi_) - ph + pSlidePx);
        SetWindowPos(powerHwnd_, HWND_TOPMOST, px, py, pw, ph, SWP_NOACTIVATE);
        SyncSlotGeometry(powerSlot_.get(), powerEffectGroup_.Get(), kPowerMenuWidthDip, fullPowerH, popupRadius, powerFade_);
    }

    if (contextHwnd_ && contextPhase_ != AnimPhase::Hidden && !contextItems_.empty()) {
        const float fullCtxH = kContextPadDip * 2 + kContextRowHeightDip * static_cast<float>(contextItems_.size());
        const int cw = ToPx(kContextMenuWidthDip, dpi_);
        const int ch = ToPx(fullCtxH, dpi_);
        const int cSlidePx = ToPx(contextSlideYDip_, dpi_);

        int cx = contextAnchorScreen_.x;
        int cy = contextAnchorScreen_.y;
        if (currentMonitorWork_.right > currentMonitorWork_.left) {
            const int margin = ToPx(6.0f, dpi_);
            if (cx + cw > currentMonitorWork_.right - margin) {
                cx = std::max(static_cast<int>(currentMonitorWork_.left) + margin, cx - cw);
            }
            if (cx < currentMonitorWork_.left + margin) {
                cx = static_cast<int>(currentMonitorWork_.left) + margin;
            }
            if (cy + ch > currentMonitorWork_.bottom - margin) {
                cy = std::max(static_cast<int>(currentMonitorWork_.top) + margin,
                              std::min(cy - ch, static_cast<int>(currentMonitorWork_.bottom) - ch - margin));
            }
        }
        SetWindowPos(contextHwnd_, HWND_TOPMOST, cx, cy + cSlidePx, cw, ch, SWP_NOACTIVATE);
        SyncSlotGeometry(contextSlot_.get(), contextEffectGroup_.Get(), kContextMenuWidthDip, fullCtxH, popupRadius, contextFade_);
    }

    if (propertiesHwnd_ && propsPhase_ != AnimPhase::Hidden) {
        const int rw = ToPx(kPropsWidthDip, dpi_);
        const int rh = ToPx(kPropsHeightDip, dpi_);
        const int rSlidePx = ToPx(propsSlideYDip_, dpi_);
        int rx = propsPosPx_.x;
        int ry = propsPosPx_.y;
        if (!propsHasCustomPos_) {
            const int margin = ToPx(12.0f, dpi_);
            if (currentMonitorWork_.right - (x + widthPx) >= rw + margin * 2) {
                rx = x + widthPx + margin;
                ry = std::max(static_cast<int>(currentMonitorWork_.top) + margin,
                              anchorBottomPx_ - rh);
            } else {
                rx = x + (widthPx - rw) / 2;
                ry = std::max(static_cast<int>(currentMonitorWork_.top) + margin,
                              y - rh - margin);
            }
            propsPosPx_ = POINT{rx, ry};
        }
        SetWindowPos(propertiesHwnd_, HWND_TOPMOST, rx, ry + rSlidePx, rw, rh, SWP_NOACTIVATE);
        SyncSlotGeometry(propsSlot_.get(), propsEffectGroup_.Get(), kPropsWidthDip, kPropsHeightDip, popupRadius, propsFade_);
    }
}

void MenuWindow::StartAnimTimer() {
    if (!hwnd_) return;
    SetHighResTimer(true);
    if (!animTimerActive_ || currentAnimIntervalMs_ != kActiveAnimMs) {
        animTimerActive_ = true;
        currentAnimIntervalMs_ = kActiveAnimMs;
        SetTimer(hwnd_, kAnimTimerId, kActiveAnimMs, nullptr);
    }
}

void MenuWindow::StopAnimTimerIfIdle() {
    if (!hwnd_) return;
    if (mainPhase_ == AnimPhase::Hidden &&
        powerPhase_ == AnimPhase::Hidden &&
        contextPhase_ == AnimPhase::Hidden &&
        propsPhase_ == AnimPhase::Hidden) {
        animTimerActive_ = false;
        currentAnimIntervalMs_ = 0;
        SetHighResTimer(false);
        KillTimer(hwnd_, kAnimTimerId);
    }
}

void MenuWindow::TriggerSelectorAnimation() {
    const auto& activeHits = fadingOutResults_ ? closingHits_ : hits_;
    const bool activeEmpty = fadingOutResults_ ? closingEmptyMsg_ : emptySearchMessage_;
    const LayoutMetrics target = ComputeTargetLayout(activeHits, activeEmpty);

    if (activeHits.empty() || selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(target.itemRects.size())) {
        selectorInitialized_ = false;
        return;
    }

    const D2D1_RECT_F& r = target.itemRects[selectedIndex_];
    const float rowTop = r.top;
    const float rowH = r.bottom - r.top;

    if (!selectorInitialized_) {
        selectorTopDip_ = rowTop;
        selectorStartTopDip_ = rowTop;
        selectorTargetTopDip_ = rowTop;
        selectorHeightDip_ = rowH;
        selectorStartHeightDip_ = rowH;
        selectorTargetHeightDip_ = rowH;
        selectorInitialized_ = true;
    } else if (std::abs(selectorTargetTopDip_ - rowTop) > 0.1f ||
               std::abs(selectorTargetHeightDip_ - rowH) > 0.1f) {
        selectorStartTopDip_ = selectorTopDip_;
        selectorTargetTopDip_ = rowTop;
        selectorStartHeightDip_ = selectorHeightDip_;
        selectorTargetHeightDip_ = rowH;
        selectorAnimStart_ = NowSeconds();
        StartAnimTimer();
    }
}

void MenuWindow::StepAnimations() {
    if (!hwnd_) return;

    const double now = NowSeconds();
    const float dt = static_cast<float>(std::clamp(now - lastFrameTime_, 0.001, 0.05));
    lastFrameTime_ = now;

    bool anyActiveMotion = false;
    bool needMainRender = false;
    bool needPowerRender = false;
    bool needContextRender = false;
    bool needPropsRender = false;
    bool needReposition = false;
    bool needDcompCommit = false;

    // 1. Height expansion / collapse during search
    if (std::abs(curHeightDip_ - targetHeightDip_) > 0.05f) {
        const float rawH = static_cast<float>((now - heightAnimStart_) / std::max(0.01, heightAnimDuration_));
        const float eh = EaseInOutCubic(rawH);
        curHeightDip_ = Lerp(startHeightDip_, targetHeightDip_, eh);
        needReposition = true;
        needMainRender = true;
        if (rawH >= 1.0f) {
            curHeightDip_ = targetHeightDip_;
        } else {
            anyActiveMotion = true;
        }
    }

    const float slideOrigin = IsTopMode() ? -8.0f : 8.0f;
    // 2. Main window Open / Close
    if (mainPhase_ == AnimPhase::Opening) {
        const float rawT = static_cast<float>((now - mainPhaseStart_) / kOpenDurationSec);
        const float e = EaseInOutCubic(rawT);
        mainFade_ = e;
        mainSlideYDip_ = Lerp(slideOrigin, 0.0f, e);
        if (!compHost_.IsAvailable() && mainEffectGroup_) {
            mainEffectGroup_->SetOpacity(mainFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needMainRender = true;
        if (rawT >= 1.0f) {
            mainPhase_ = AnimPhase::Open;
            mainFade_ = 1.0f;
            mainSlideYDip_ = 0.0f;
            if (!compHost_.IsAvailable() && mainEffectGroup_) {
                mainEffectGroup_->SetOpacity(1.0f);
                needDcompCommit = true;
            }
        } else {
            anyActiveMotion = true;
        }
    } else if (mainPhase_ == AnimPhase::Closing) {
        const float rawT = static_cast<float>((now - mainPhaseStart_) / kCloseDurationSec);
        const float e = EaseInOutCubic(rawT);
        mainFade_ = 1.0f - e;
        mainSlideYDip_ = Lerp(0.0f, slideOrigin, e);
        if (!compHost_.IsAvailable() && mainEffectGroup_) {
            mainEffectGroup_->SetOpacity(mainFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needMainRender = true;
        if (rawT >= 1.0f) {
            mainPhase_ = AnimPhase::Hidden;
            mainFade_ = 0.0f;
            closingHits_.clear();
            closingEmptyMsg_ = false;
            fadingOutResults_ = false;
            rowRevealStarts_.clear();
            if (!compHost_.IsAvailable() && needDcompCommit && dcompDevice_) dcompDevice_->Commit();
            ShowWindow(hwnd_, SW_HIDE);
            StopAnimTimerIfIdle();
            return;
        } else {
            anyActiveMotion = true;
        }
    }

    if (mainPhase_ == AnimPhase::Opening || mainPhase_ == AnimPhase::Open) {
        if (fadingOutResults_) {
            const float rawT = static_cast<float>((now - resultsFadeOutStart_) / kResultsFadeOutSec);
            const float e = EaseInOutCubic(rawT);
            resultsFade_ = 1.0f - e;
            needMainRender = true;
            if (rawT >= 1.0f) {
                fadingOutResults_ = false;
                closingHits_.clear();
                closingEmptyMsg_ = false;
                resultsFade_ = 0.0f;
            } else {
                anyActiveMotion = true;
            }
        } else if (!hits_.empty() || emptySearchMessage_) {
            bool anyRowAnimating = false;
            for (double startT : rowRevealStarts_) {
                if (now - startT < kResultsRevealDurationSec) {
                    anyRowAnimating = true;
                    break;
                }
            }
            if (anyRowAnimating) {
                needMainRender = true;
                anyActiveMotion = true;
            }
        }

        if (selectorInitialized_ &&
            (std::abs(selectorTopDip_ - selectorTargetTopDip_) > 0.05f ||
             std::abs(selectorHeightDip_ - selectorTargetHeightDip_) > 0.05f)) {
            const float rawT = static_cast<float>((now - selectorAnimStart_) / kSelectorGlideSec);
            const float e = EaseInOutCubic(rawT);
            selectorTopDip_ = Lerp(selectorStartTopDip_, selectorTargetTopDip_, e);
            selectorHeightDip_ = Lerp(selectorStartHeightDip_, selectorTargetHeightDip_, e);
            needMainRender = true;
            if (rawT >= 1.0f) {
                selectorTopDip_ = selectorTargetTopDip_;
                selectorHeightDip_ = selectorTargetHeightDip_;
            } else {
                anyActiveMotion = true;
            }
        }

        const float clearTarget = (hoveredZone_ == HitZone::ClearButton) ? 1.0f : 0.0f;
        const float powerTarget = (hoveredZone_ == HitZone::PowerButton || powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) ? 1.0f : 0.0f;

        if (std::abs(clearHoverFade_ - clearTarget) > 0.008f) {
            clearHoverFade_ = ApproachExp(clearHoverFade_, clearTarget, 18.0f, dt);
            needMainRender = true;
            anyActiveMotion = true;
        } else {
            clearHoverFade_ = clearTarget;
        }

        if (std::abs(powerHoverFade_ - powerTarget) > 0.008f) {
            powerHoverFade_ = ApproachExp(powerHoverFade_, powerTarget, 18.0f, dt);
            needMainRender = true;
            anyActiveMotion = true;
        } else {
            powerHoverFade_ = powerTarget;
        }

        if (rowHoverFades_.size() != hits_.size()) {
            rowHoverFades_.assign(hits_.size(), 0.0f);
        }
        for (size_t i = 0; i < rowHoverFades_.size(); ++i) {
            const float target = (hoveredZone_ == HitZone::ResultItem && static_cast<int>(i) == hoveredIndex_) ? 1.0f : 0.0f;
            if (std::abs(rowHoverFades_[i] - target) > 0.008f) {
                rowHoverFades_[i] = ApproachExp(rowHoverFades_[i], target, 18.0f, dt);
                needMainRender = true;
                anyActiveMotion = true;
            } else {
                rowHoverFades_[i] = target;
            }
        }

        if (pinnedHoverPos_.size() != pinnedApps_.size()) {
            pinnedHoverPos_.assign(pinnedApps_.size(), 0.0f);
            pinnedHoverVel_.assign(pinnedApps_.size(), 0.0f);
        }
        const float springDt = std::min(dt, 0.025f);
        for (size_t i = 0; i < pinnedHoverPos_.size(); ++i) {
            float target = 0.0f;
            if (hoveredZone_ == HitZone::PinnedTile && hoveredIndex_ >= 0) {
                const int dist = std::abs(static_cast<int>(i) - hoveredIndex_);
                if (dist == 0) target = 1.0f;
                else if (dist == 1) target = 0.24f;
            }
            float& pos = pinnedHoverPos_[i];
            float& vel = pinnedHoverVel_[i];
            if (std::abs(pos - target) > 0.004f || std::abs(vel) > 0.01f) {
                const float force = (target - pos) * 380.0f - vel * 21.0f;
                vel += force * springDt;
                pos += vel * springDt;
                needMainRender = true;
                anyActiveMotion = true;
            } else {
                pos = target;
                vel = 0.0f;
            }
        }
        if (ShowPinnedStripNow() && hits_.empty() && (now - mainPhaseStart_) < 0.38) {
            needMainRender = true;
            anyActiveMotion = true;
        }
    }

    // 3. Power popup animation
    if (powerPhase_ == AnimPhase::Opening) {
        const float rawT = static_cast<float>((now - powerPhaseStart_) / kPopupOpenDurationSec);
        const float e = EaseInOutCubic(rawT);
        powerFade_ = e;
        powerSlideYDip_ = Lerp(7.0f, 0.0f, e);
        if (powerEffectGroup_) {
            powerEffectGroup_->SetOpacity(powerFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needPowerRender = true;
        if (rawT >= 1.0f) {
            powerPhase_ = AnimPhase::Open;
            powerFade_ = 1.0f;
            powerSlideYDip_ = 0.0f;
            if (powerEffectGroup_) {
                powerEffectGroup_->SetOpacity(1.0f);
                needDcompCommit = true;
            }
        } else {
            anyActiveMotion = true;
        }
    } else if (powerPhase_ == AnimPhase::Closing) {
        const float rawT = static_cast<float>((now - powerPhaseStart_) / kPopupCloseDurationSec);
        const float e = EaseInOutCubic(rawT);
        powerFade_ = 1.0f - e;
        powerSlideYDip_ = Lerp(0.0f, 6.0f, e);
        if (powerEffectGroup_) {
            powerEffectGroup_->SetOpacity(powerFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needPowerRender = true;
        if (rawT >= 1.0f) {
            powerPhase_ = AnimPhase::Hidden;
            powerFade_ = 0.0f;
            hoveredPowerIndex_ = -1;
            powerHoverInitialized_ = false;
            if (powerHwnd_) ShowWindow(powerHwnd_, SW_HIDE);
        } else {
            anyActiveMotion = true;
        }
    } else if (powerPhase_ == AnimPhase::Open) {
        const float targetAlpha = (hoveredPowerIndex_ >= 0) ? 1.0f : 0.0f;
        if (std::abs(powerHoverAlpha_ - targetAlpha) > 0.008f) {
            powerHoverAlpha_ = ApproachExp(powerHoverAlpha_, targetAlpha, 20.0f, dt);
            needPowerRender = true;
            anyActiveMotion = true;
        } else {
            powerHoverAlpha_ = targetAlpha;
        }
        if (powerHoverInitialized_ && std::abs(powerHoverTopDip_ - powerHoverTargetTopDip_) > 0.05f) {
            const float rawT = static_cast<float>((now - powerHoverAnimStart_) / kPopupHoverGlideSec);
            const float e = EaseInOutCubic(rawT);
            powerHoverTopDip_ = Lerp(powerHoverStartTopDip_, powerHoverTargetTopDip_, e);
            needPowerRender = true;
            if (rawT >= 1.0f) {
                powerHoverTopDip_ = powerHoverTargetTopDip_;
            } else {
                anyActiveMotion = true;
            }
        }
    }

    // 4. Context popup animation
    if (contextPhase_ == AnimPhase::Opening) {
        const float rawT = static_cast<float>((now - contextPhaseStart_) / kPopupOpenDurationSec);
        const float e = EaseInOutCubic(rawT);
        contextFade_ = e;
        contextSlideYDip_ = Lerp(6.0f, 0.0f, e);
        if (contextEffectGroup_) {
            contextEffectGroup_->SetOpacity(contextFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needContextRender = true;
        if (rawT >= 1.0f) {
            contextPhase_ = AnimPhase::Open;
            contextFade_ = 1.0f;
            contextSlideYDip_ = 0.0f;
            if (contextEffectGroup_) {
                contextEffectGroup_->SetOpacity(1.0f);
                needDcompCommit = true;
            }
        } else {
            anyActiveMotion = true;
        }
    } else if (contextPhase_ == AnimPhase::Closing) {
        const float rawT = static_cast<float>((now - contextPhaseStart_) / kPopupCloseDurationSec);
        const float e = EaseInOutCubic(rawT);
        contextFade_ = 1.0f - e;
        contextSlideYDip_ = Lerp(0.0f, 5.0f, e);
        if (contextEffectGroup_) {
            contextEffectGroup_->SetOpacity(contextFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needContextRender = true;
        if (rawT >= 1.0f) {
            contextPhase_ = AnimPhase::Hidden;
            contextFade_ = 0.0f;
            contextSelectedIndex_ = -1;
            contextHoverInitialized_ = false;
            if (contextHwnd_) ShowWindow(contextHwnd_, SW_HIDE);
        } else {
            anyActiveMotion = true;
        }
    } else if (contextPhase_ == AnimPhase::Open) {
        const float targetAlpha = (contextSelectedIndex_ >= 0) ? 1.0f : 0.0f;
        if (std::abs(contextHoverAlpha_ - targetAlpha) > 0.008f) {
            contextHoverAlpha_ = ApproachExp(contextHoverAlpha_, targetAlpha, 20.0f, dt);
            needContextRender = true;
            anyActiveMotion = true;
        } else {
            contextHoverAlpha_ = targetAlpha;
        }
        if (contextHoverInitialized_ && std::abs(contextHoverTopDip_ - contextHoverTargetTopDip_) > 0.05f) {
            const float rawT = static_cast<float>((now - contextHoverAnimStart_) / kPopupHoverGlideSec);
            const float e = EaseInOutCubic(rawT);
            contextHoverTopDip_ = Lerp(contextHoverStartTopDip_, contextHoverTargetTopDip_, e);
            needContextRender = true;
            if (rawT >= 1.0f) {
                contextHoverTopDip_ = contextHoverTargetTopDip_;
            } else {
                anyActiveMotion = true;
            }
        }
    }

    // 5. Properties window open / close
    if (propsPhase_ == AnimPhase::Opening) {
        const float rawT = static_cast<float>((now - propsPhaseStart_) / kPopupOpenDurationSec);
        const float e = EaseInOutCubic(rawT);
        propsFade_ = e;
        propsSlideYDip_ = Lerp(8.0f, 0.0f, e);
        if (propsEffectGroup_) {
            propsEffectGroup_->SetOpacity(propsFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needPropsRender = true;
        if (rawT >= 1.0f) {
            propsPhase_ = AnimPhase::Open;
            propsFade_ = 1.0f;
            propsSlideYDip_ = 0.0f;
            if (propsEffectGroup_) {
                propsEffectGroup_->SetOpacity(1.0f);
                needDcompCommit = true;
            }
        } else {
            anyActiveMotion = true;
        }
    } else if (propsPhase_ == AnimPhase::Closing) {
        const float rawT = static_cast<float>((now - propsPhaseStart_) / kPopupCloseDurationSec);
        const float e = EaseInOutCubic(rawT);
        propsFade_ = 1.0f - e;
        propsSlideYDip_ = Lerp(0.0f, 7.0f, e);
        if (propsEffectGroup_) {
            propsEffectGroup_->SetOpacity(propsFade_);
            needDcompCommit = true;
        }
        needReposition = true;
        needPropsRender = true;
        if (rawT >= 1.0f) {
            propsPhase_ = AnimPhase::Hidden;
            propsFade_ = 0.0f;
            if (propertiesHwnd_) ShowWindow(propertiesHwnd_, SW_HIDE);
        } else {
            anyActiveMotion = true;
        }
    }

    // 5b. Custom Volume OSD animation, height morph & auto-dismiss
    bool needVolumeRender = false;
    bool needVolumePos = false;
    if (volumePhase_ == AnimPhase::Opening) {
        const float rawT = static_cast<float>((now - volumePhaseStart_) / 0.16);
        const float ease = EaseInOutCubic(rawT);
        volumeFade_ = ease;
        volumeSlideYDip_ = (1.0f - ease) * 10.0f;
        needVolumePos = true;
        needVolumeRender = true;
        if (rawT >= 1.0f) {
            volumePhase_ = AnimPhase::Open;
            volumeFade_ = 1.0f;
            volumeSlideYDip_ = 0.0f;
        } else {
            anyActiveMotion = true;
        }
    } else if (volumePhase_ == AnimPhase::Open) {
        if (!volumeExpanded_ && !volumeHovered_ && volumeDragTarget_ < 0 &&
            (now - volumeLastActivitySec_) >= kVolumeOsdHoldSec) {
            volumePhase_ = AnimPhase::Closing;
            volumePhaseStart_ = now;
            anyActiveMotion = true;
        }
    } else if (volumePhase_ == AnimPhase::Closing) {
        const float rawT = static_cast<float>((now - volumePhaseStart_) / 0.15);
        const float ease = EaseInOutCubic(rawT);
        volumeFade_ = 1.0f - ease;
        volumeSlideYDip_ = ease * 10.0f;
        needVolumePos = true;
        needVolumeRender = true;
        if (rawT >= 1.0f) {
            volumePhase_ = AnimPhase::Hidden;
            volumeFade_ = 0.0f;
            volumeExpanded_ = false;
            volumeHovered_ = false;
            volumeDragTarget_ = -1;
            volumeCurHeightDip_ = kVolumeOsdCollapsedHeightDip;
            volumeTargetHeightDip_ = kVolumeOsdCollapsedHeightDip;
            volumeExpandBlend_ = 0.0f;
            if (volumeHwnd_) ShowWindow(volumeHwnd_, SW_HIDE);
        } else {
            anyActiveMotion = true;
        }
    }

    if (volumePhase_ != AnimPhase::Hidden) {
        const float hDiff = volumeTargetHeightDip_ - volumeCurHeightDip_;
        if (std::abs(hDiff) > 0.35f) {
            volumeCurHeightDip_ += hDiff * std::min(1.0f, dt * 18.0f);
            needVolumePos = true;
            needVolumeRender = true;
            anyActiveMotion = true;
        } else if (volumeCurHeightDip_ != volumeTargetHeightDip_) {
            volumeCurHeightDip_ = volumeTargetHeightDip_;
            needVolumePos = true;
            needVolumeRender = true;
        }

        const float expTarget = volumeExpanded_ ? 1.0f : 0.0f;
        const float expDiff = expTarget - volumeExpandBlend_;
        if (std::abs(expDiff) > 0.005f) {
            volumeExpandBlend_ += expDiff * std::min(1.0f, dt * 16.0f);
            needVolumeRender = true;
            anyActiveMotion = true;
        } else if (volumeExpandBlend_ != expTarget) {
            volumeExpandBlend_ = expTarget;
            needVolumeRender = true;
        }

        const float diff = volumeTargetLevel_ - volumeDisplayLevel_;
        if (std::abs(diff) > 0.002f) {
            volumeDisplayLevel_ += diff * std::min(1.0f, dt * 24.0f);
            needVolumeRender = true;
            anyActiveMotion = true;
        } else if (volumeDisplayLevel_ != volumeTargetLevel_) {
            volumeDisplayLevel_ = volumeTargetLevel_;
            needVolumeRender = true;
        }

        for (auto& s : volumeSessions_) {
            const float sd = s.volume - s.displayVolume;
            if (std::abs(sd) > 0.002f) {
                s.displayVolume += sd * std::min(1.0f, dt * 24.0f);
                needVolumeRender = true;
                anyActiveMotion = true;
            } else if (s.displayVolume != s.volume) {
                s.displayVolume = s.volume;
                needVolumeRender = true;
            }
        }

        if (needVolumePos) {
            const float volRad = GetVolumeCornerRadiusDip(volumeCurHeightDip_);
            SyncSlotGeometry(volumeSlot_.get(), volumeEffectGroup_.Get(),
                             kVolumeOsdWidthDip, volumeCurHeightDip_, volRad, volumeFade_);
            needDcompCommit = true;
            PositionVolumeWindow();
        }
        if (volumePhase_ == AnimPhase::Open && !volumeExpanded_) {
            anyActiveMotion = true;
        }
    }

    if (needDcompCommit && dcompDevice_) {
        dcompDevice_->Commit();
    }
    if (needReposition) {
        UpdateWindowLayoutAndPosition(false);
    }

    if (mainPhase_ == AnimPhase::Open && !selectAll_) {
        needMainRender = true;
    }

    if (needMainRender) RenderMain();
    if (needPowerRender && powerPhase_ != AnimPhase::Hidden) RenderPowerPopup();
    if (needContextRender && contextPhase_ != AnimPhase::Hidden) RenderContextPopup();
    if (needPropsRender && propsPhase_ != AnimPhase::Hidden) RenderPropertiesPopup();
    if (needVolumeRender && volumePhase_ != AnimPhase::Hidden) RenderVolumeOsd();

    SetHighResTimer(anyActiveMotion);
    if (mainPhase_ == AnimPhase::Hidden && propsPhase_ == AnimPhase::Hidden &&
        powerPhase_ == AnimPhase::Hidden && contextPhase_ == AnimPhase::Hidden &&
        volumePhase_ == AnimPhase::Hidden) {
        StopAnimTimerIfIdle();
    } else {
        const UINT desiredMs = anyActiveMotion ? kActiveAnimMs : kIdleCaretMs;
        if (!animTimerActive_ || currentAnimIntervalMs_ != desiredMs) {
            animTimerActive_ = true;
            currentAnimIntervalMs_ = desiredMs;
            SetTimer(hwnd_, kAnimTimerId, desiredMs, nullptr);
        }
    }
}

ID2D1Bitmap1* MenuWindow::GetOrCreateD2DBitmap(uint32_t entryId) {
    auto cacheIt = iconBitmapCache_.find(entryId);
    if (cacheIt != iconBitmapCache_.end()) {
        return cacheIt->second.Get();
    }

    IconBitmapData iconData;
    if (!indexer_.GetOrRequestIcon(entryId, iconData) || !iconData.valid || iconData.bgraPremul.empty()) {
        return nullptr;
    }

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bmp;
    const HRESULT hr = d2dCtx_->CreateBitmap(
        D2D1::SizeU(static_cast<UINT32>(iconData.width), static_cast<UINT32>(iconData.height)),
        iconData.bgraPremul.data(),
        static_cast<UINT32>(iconData.width * 4),
        &props,
        bmp.GetAddressOf());

    if (SUCCEEDED(hr) && bmp) {
        ID2D1Bitmap1* raw = bmp.Get();
        iconBitmapCache_[entryId] = std::move(bmp);
        return raw;
    }
    return nullptr;
}

void MenuWindow::RenderMain() {
    if (!d2dCtx_ || !mainTargetBitmap_ || !mainSwapChain_) return;

    const double now = NowSeconds();
    const ThemePalette pal = GetPalette();
    const auto& renderHits = fadingOutResults_ ? closingHits_ : hits_;
    const bool renderEmpty = fadingOutResults_ ? closingEmptyMsg_ : emptySearchMessage_;
    const LayoutMetrics m = ComputeAnimatedLayout(curHeightDip_, renderHits, renderEmpty);
    const float globalAlpha = std::clamp(mainFade_, 0.0f, 1.0f);
    const float winRadius = std::min(config_.windowRadiusDip, std::min(m.width, m.height) * 0.5f);
    const float itemRadius = ConcentricRadius(winRadius, kOuterMarginDip, 18.0f);
    const float effectiveWash = (config_.backdrop == BackdropStyle::Solid)
                                    ? std::max(0.94f, config_.tintOpacity)
                                    : (pal.isLight && config_.backdrop != BackdropStyle::Clear
                                           ? std::max(0.76f, config_.tintOpacity)
                                           : config_.tintOpacity);

    d2dCtx_->SetTarget(mainTargetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, m.width, m.height), D2D1_ANTIALIAS_MODE_ALIASED);

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bgWash;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textPrimary;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textMuted;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textBright;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textOnAccent;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> iconBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> cardBorder;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> accentBlue;

    d2dCtx_->CreateSolidColorBrush(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash * globalAlpha), &bgWash);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, globalAlpha), &textPrimary);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, globalAlpha), &textMuted);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.brightR, pal.brightG, pal.brightB, globalAlpha), &textBright);
    d2dCtx_->CreateSolidColorBrush(Rgba(255, 255, 255, globalAlpha), &textOnAccent);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, globalAlpha), &iconBrush);

    float rimAlpha = (config_.border == BorderStyle::None) ? 0.0f : (config_.border == BorderStyle::Crisp ? 0.22f : 0.09f);
    D2D1_COLOR_F rimColor = (config_.border == BorderStyle::Accent)
                                ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.72f * globalAlpha)
                                : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, rimAlpha * globalAlpha);
    d2dCtx_->CreateSolidColorBrush(rimColor, &cardBorder);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.92f * globalAlpha), &accentBlue);

    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, m.width, m.height), bgWash.Get());

    if (config_.border != BorderStyle::None) {
        const float br = std::max(0.0f, winRadius - 0.5f);
        d2dCtx_->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, m.width - 0.6f, m.height - 0.6f), br, br),
            cardBorder.Get(), 1.0f);
    }

    const bool isTop = IsTopMode();
    const bool hasDrawerSpace = isTop ? (m.height > config_.pillHeightDip + 2.0f) : (m.searchBarY > 2.0f);
    if ((!renderHits.empty() || renderEmpty) && hasDrawerSpace) {
        const float drawerAlpha = globalAlpha * std::clamp(resultsFade_, 0.0f, 1.0f);

        const D2D1_RECT_F drawerClip = isTop
                                           ? D2D1::RectF(0.0f, config_.pillHeightDip + 1.0f, m.width, m.height)
                                           : D2D1::RectF(0.0f, 0.0f, m.width, std::max(0.0f, m.searchBarY - 1.0f));
        d2dCtx_->PushAxisAlignedClip(drawerClip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (renderHits.empty()) {
            const double startT = !rowRevealStarts_.empty() ? rowRevealStarts_[0] : resultsFadeOutStart_;
            const float t = static_cast<float>((now - startT) / kResultsRevealDurationSec);
            const float e = fadingOutResults_ ? 1.0f : EaseInOutCubic(t);
            const float rowA = drawerAlpha * e;
            const float slide = (1.0f - e) * 6.0f;

            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> emptyBrush;
            d2dCtx_->CreateSolidColorBrush(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, rowA), &emptyBrush);
            const D2D1_RECT_F r = m.itemRects[0];
            d2dCtx_->DrawTextW(
                L"No matching apps or settings", 28, rowTitleFont_.Get(),
                D2D1::RectF(r.left + 12.0f, r.top + slide, r.right - 12.0f, r.bottom + slide), emptyBrush.Get());
        } else {
            if (selectorInitialized_ && !fadingOutResults_) {
                const LayoutMetrics targetM = ComputeTargetLayout(renderHits, renderEmpty);
                const float drawerOffsetY = isTop ? 0.0f : std::min(0.0f, m.searchBarY - targetM.searchBarY);
                const float selTop = selectorTopDip_ + drawerOffsetY;
                const D2D1_RECT_F selRect = D2D1::RectF(
                    kOuterMarginDip, selTop, m.width - kOuterMarginDip, selTop + selectorHeightDip_);
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> selBg;
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> selBorder;
                if (pal.isLight) {
                    d2dCtx_->CreateSolidColorBrush(Rgba(255, 255, 255, 0.72f * drawerAlpha), &selBg);
                    d2dCtx_->CreateSolidColorBrush(Rgba(0, 0, 0, 0.08f * drawerAlpha), &selBorder);
                } else {
                    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.085f * drawerAlpha), &selBg);
                    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.095f * drawerAlpha), &selBorder);
                }
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(selRect, itemRadius, itemRadius), selBg.Get());
                d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(selRect, itemRadius, itemRadius), selBorder.Get(), 1.0f);
            }

            for (size_t i = 0; i < renderHits.size(); ++i) {
                const SearchHit& hit = renderHits[i];
                D2D1_RECT_F r = m.itemRects[i];

                float itemEase = 1.0f;
                if (!fadingOutResults_ && i < rowRevealStarts_.size()) {
                    const float rawT = static_cast<float>((now - rowRevealStarts_[i]) / kResultsRevealDurationSec);
                    itemEase = EaseInOutCubic(rawT);
                }
                const float itemAlpha = drawerAlpha * itemEase;
                const float itemSlide = (1.0f - itemEase) * 7.0f;
                r.top += itemSlide;
                r.bottom += itemSlide;

                if (itemAlpha <= 0.005f) continue;

                const bool isSelected = !fadingOutResults_ && (static_cast<int>(i) == selectedIndex_);
                const float hoverAmt = (!fadingOutResults_ && i < rowHoverFades_.size()) ? rowHoverFades_[i] : 0.0f;

                if ((hoverAmt > 0.01f && !isSelected) || (i == 0 && !isSelected)) {
                    const float bgAlpha = (i == 0) ? std::max(0.03f, hoverAmt * 0.06f) : (hoverAmt * 0.06f);
                    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> rowBg;
                    const D2D1_COLOR_F rowCol = pal.isLight
                        ? Rgba(255, 255, 255, std::min(0.65f, bgAlpha * 6.5f) * itemAlpha)
                        : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, bgAlpha * itemAlpha);
                    d2dCtx_->CreateSolidColorBrush(rowCol, &rowBg);
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, itemRadius, itemRadius), rowBg.Get());
                }

                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> itemBright;
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> itemPrimary;
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> itemMuted;
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> itemBadgeBorder;
                Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> itemPlaceholder;
                d2dCtx_->CreateSolidColorBrush(Rgba(pal.brightR, pal.brightG, pal.brightB, itemAlpha), &itemBright);
                d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, itemAlpha), &itemPrimary);
                d2dCtx_->CreateSolidColorBrush(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, itemAlpha), &itemMuted);
                d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.24f * itemAlpha), &itemBadgeBorder);
                d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f * itemAlpha), &itemPlaceholder);

                if (i == 0) {
                    const float iconSize = 36.0f;
                    const float iconX = r.left + 14.0f;
                    const float iconY = r.top + (kHeroRowHeightDip - iconSize) * 0.5f;
                    if (hit.kind == EntryKind::Settings) {
                        DrawSettingsGear(d2dCtx_.Get(), D2D1::Point2F(iconX + iconSize * 0.5f, iconY + iconSize * 0.5f), 13.0f, itemPrimary.Get());
                    } else if (ID2D1Bitmap1* bmp = GetOrCreateD2DBitmap(hit.entryId)) {
                        d2dCtx_->DrawBitmap(bmp, D2D1::RectF(iconX, iconY, iconX + iconSize, iconY + iconSize),
                                            itemAlpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    } else {
                        const float phR = ConcentricRadius(itemRadius, 2.0f, 6.0f);
                        d2dCtx_->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(iconX + 2, iconY + 2, iconX + iconSize - 2, iconY + iconSize - 2), phR, phR),
                            itemPlaceholder.Get());
                    }

                    const float textLeft = iconX + iconSize + 14.0f;
                    const float textRight = r.right - (isSelected ? 46.0f : 16.0f);
                    d2dCtx_->DrawTextW(
                        hit.title.c_str(), static_cast<UINT32>(hit.title.size()),
                        heroTitleFont_.Get(),
                        D2D1::RectF(textLeft, r.top + 11.0f, textRight, r.top + 33.0f),
                        itemBright.Get());

                    d2dCtx_->DrawTextW(
                        hit.categoryLabel.c_str(), static_cast<UINT32>(hit.categoryLabel.size()),
                        heroSubFont_.Get(),
                        D2D1::RectF(textLeft, r.top + 32.0f, textRight, r.bottom - 6.0f),
                        itemMuted.Get());

                    if (isSelected) {
                        const float badgeW = 26.0f;
                        const float badgeH = 22.0f;
                        const D2D1_RECT_F badgeRect = D2D1::RectF(
                            r.right - 14.0f - badgeW,
                            r.top + (kHeroRowHeightDip - badgeH) * 0.5f,
                            r.right - 14.0f,
                            r.top + (kHeroRowHeightDip + badgeH) * 0.5f);
                        DrawEnterBadge(d2dCtx_.Get(), badgeRect, itemBadgeBorder.Get(), itemMuted.Get(), itemRadius);
                    }
                } else {
                    const float iconSize = 18.0f;
                    const float iconX = r.left + 16.0f;
                    const float iconY = r.top + (kNormalRowHeightDip - iconSize) * 0.5f;
                    if (hit.kind == EntryKind::Settings) {
                        DrawSettingsGear(d2dCtx_.Get(), D2D1::Point2F(iconX + iconSize * 0.5f, iconY + iconSize * 0.5f), 7.5f, itemPrimary.Get());
                    } else if (ID2D1Bitmap1* bmp = GetOrCreateD2DBitmap(hit.entryId)) {
                        d2dCtx_->DrawBitmap(bmp, D2D1::RectF(iconX, iconY, iconX + iconSize, iconY + iconSize),
                                            itemAlpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    } else {
                        const float phR = ConcentricRadius(itemRadius, 2.0f, 4.0f);
                        d2dCtx_->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(iconX, iconY, iconX + iconSize, iconY + iconSize), phR, phR),
                            itemPlaceholder.Get());
                    }

                    const float catWidth = (hit.kind == EntryKind::Settings) ? 62.0f : 0.0f;
                    const float badgeSpace = isSelected ? 36.0f : 0.0f;
                    const float textLeft = iconX + iconSize + 14.0f;
                    const float textRight = r.right - 14.0f - catWidth - badgeSpace;

                    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
                    if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                            hit.title.c_str(), static_cast<UINT32>(hit.title.size()),
                            rowTitleFont_.Get(), std::max(40.0f, textRight - textLeft), kNormalRowHeightDip,
                            layout.GetAddressOf()))) {
                        for (const auto& span : hit.boldSpans) {
                            if (span.start < hit.title.size() && span.length > 0) {
                                const UINT32 safeLen = std::min<UINT32>(span.length, static_cast<UINT32>(hit.title.size() - span.start));
                                layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_RANGE{span.start, safeLen});
                            }
                        }
                        d2dCtx_->DrawTextLayout(D2D1::Point2F(textLeft, r.top), layout.Get(), itemPrimary.Get());
                    }

                    if (hit.kind == EntryKind::Settings) {
                        const float catRight = r.right - 14.0f - badgeSpace;
                        d2dCtx_->DrawTextW(
                            hit.categoryLabel.c_str(), static_cast<UINT32>(hit.categoryLabel.size()),
                            rowCatFont_.Get(),
                            D2D1::RectF(catRight - 64.0f, r.top, catRight, r.bottom),
                            itemMuted.Get());
                    }

                    if (isSelected) {
                        const float badgeW = 24.0f;
                        const float badgeH = 20.0f;
                        const D2D1_RECT_F badgeRect = D2D1::RectF(
                            r.right - 12.0f - badgeW,
                            r.top + (kNormalRowHeightDip - badgeH) * 0.5f,
                            r.right - 12.0f,
                            r.top + (kNormalRowHeightDip + badgeH) * 0.5f);
                        DrawEnterBadge(d2dCtx_.Get(), badgeRect, itemBadgeBorder.Get(), itemMuted.Get(), itemRadius);
                    }
                }
            }
        }

        d2dCtx_->PopAxisAlignedClip();

        const float sepY = isTop ? config_.pillHeightDip : m.searchBarY;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> sepDynamic;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * drawerAlpha), &sepDynamic);
        d2dCtx_->DrawLine(
            D2D1::Point2F(14.0f, sepY),
            D2D1::Point2F(m.width - 14.0f, sepY),
            sepDynamic.Get(), 1.0f);
    }

    const float tileRadius = (winRadius <= 1.0f) ? 0.0f : std::clamp(winRadius - 10.0f, 6.0f, 12.0f);
    const bool showingPinnedStrip = (!m.pinnedRects.empty() && hasDrawerSpace && renderHits.empty() && !renderEmpty);

    if (showingPinnedStrip) {
        const D2D1_RECT_F stripClip = isTop
                                          ? D2D1::RectF(0.0f, config_.pillHeightDip + 1.0f, m.width, m.height)
                                          : D2D1::RectF(0.0f, 0.0f, m.width, std::max(0.0f, m.searchBarY));
        d2dCtx_->PushAxisAlignedClip(stripClip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> tileBg;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> tileText;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> sepPipe;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * globalAlpha), &tileBg);
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, 0.80f * globalAlpha), &tileText);
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.16f * globalAlpha), &sepPipe);

        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsisSign;
        if (dwriteFactory_ && propSmallFont_) {
            dwriteFactory_->CreateEllipsisTrimmingSign(propSmallFont_.Get(), &ellipsisSign);
        }
        DWRITE_TRIMMING trimOpts{};
        trimOpts.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;

        const size_t n = std::min(m.pinnedRects.size(), pinnedApps_.size());
        for (size_t i = 0; i < n; ++i) {
            const D2D1_RECT_F& baseTr = m.pinnedRects[i];
            const SearchHit& app = pinnedApps_[i];
            const float spring = (i < pinnedHoverPos_.size()) ? pinnedHoverPos_[i] : 0.0f;
            const float hoverAmt = std::clamp(spring, 0.0f, 1.0f);

            // Staggered springy entrance wave when the menu opens
            const double age = (now - mainPhaseStart_) - static_cast<double>(i) * 0.024;
            const float rawReveal = static_cast<float>(std::clamp(age / 0.19, 0.0, 1.0));
            const float u = rawReveal - 1.0f;
            const float backOvershoot = 1.0f + 2.35f * (u * u * u) + 1.35f * (u * u); // crisp easeOutBack
            const float revealAlpha = std::clamp(rawReveal * 1.4f, 0.0f, 1.0f) * globalAlpha;
            const float revealSlideY = (1.0f - backOvershoot) * 7.5f;
            const float revealScale = 0.86f + 0.14f * backOvershoot;

            // Lively spring hover lift + optional borderless hover highlight
            const float tileLift = -spring * 2.0f + revealSlideY;
            const D2D1_RECT_F tr = D2D1::RectF(baseTr.left, baseTr.top + tileLift, baseTr.right, baseTr.bottom + tileLift);
            if (config_.showPinnedHoverBg && hoverAmt > 0.01f) {
                tileBg->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase,
                                      (pal.isLight ? 0.095f : 0.11f) * hoverAmt * revealAlpha));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(tr, tileRadius, tileRadius), tileBg.Get());
            }

            const float cx = (tr.left + tr.right) * 0.5f;
            const float iconSize = (28.0f + spring * 4.5f) * revealScale;
            const float iconCenterY = config_.showPinnedLabels
                                          ? (tr.top + 24.0f - spring * 2.5f)
                                          : ((tr.top + tr.bottom) * 0.5f - spring * 2.5f);
            const D2D1_RECT_F iconR = D2D1::RectF(
                cx - iconSize * 0.5f, iconCenterY - iconSize * 0.5f,
                cx + iconSize * 0.5f, iconCenterY + iconSize * 0.5f);
            if (ID2D1Bitmap1* bmp = GetOrCreateD2DBitmap(app.entryId)) {
                d2dCtx_->DrawBitmap(bmp, iconR, revealAlpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            } else {
                tileBg->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.28f * revealAlpha));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(iconR, 6.0f, 6.0f), tileBg.Get());
            }

            if (config_.showPinnedLabels) {
                // Single baseline, uniform weight/size, 80% opacity at rest -> 98% on hover, ellipsis-trimmed
                tileText->SetColor(Rgba(pal.textR, pal.textG, pal.textB, (0.80f + 0.18f * hoverAmt) * revealAlpha));
                const D2D1_RECT_F lblR = D2D1::RectF(tr.left + 4.0f, tr.top + 45.0f, tr.right - 4.0f, tr.bottom - 7.0f);
                Microsoft::WRL::ComPtr<IDWriteTextLayout> lblLayout;
                if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                        app.title.c_str(), static_cast<UINT32>(app.title.size()), propSmallFont_.Get(),
                        std::max(10.0f, lblR.right - lblR.left), std::max(10.0f, lblR.bottom - lblR.top), &lblLayout)) && lblLayout) {
                    lblLayout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    lblLayout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    lblLayout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                    if (ellipsisSign) {
                        lblLayout->SetTrimming(&trimOpts, ellipsisSign.Get());
                    }
                    d2dCtx_->DrawTextLayout(D2D1::Point2F(lblR.left, lblR.top), lblLayout.Get(), tileText.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }

            // Crisp vertical | divider centered between adjacent apps
            if (i + 1 < n) {
                const float nextSpring = (i + 1 < pinnedHoverPos_.size()) ? pinnedHoverPos_[i + 1] : 0.0f;
                const float adjHover = std::clamp(std::max(spring, nextSpring), 0.0f, 1.0f);
                const float sepX = (baseTr.right + m.pinnedRects[i + 1].left) * 0.5f;
                const float pipeAlpha = ((pal.isLight ? 0.16f : 0.18f) * (1.0f - (config_.showPinnedHoverBg ? 0.55f * adjHover : 0.0f))) * globalAlpha;
                const float pipeInset = config_.showPinnedLabels ? 16.0f : 11.0f;
                sepPipe->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, pipeAlpha));
                d2dCtx_->DrawLine(
                    D2D1::Point2F(sepX, baseTr.top + pipeInset),
                    D2D1::Point2F(sepX, baseTr.bottom - pipeInset),
                    sepPipe.Get(), 1.0f);
            }
        }

        d2dCtx_->PopAxisAlignedClip();

        // Subtle inset separator line between app strip and search bar (not edge-to-edge)
        const float sepY = isTop ? config_.pillHeightDip : m.searchBarY;
        const float sepInset = 28.0f;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> sepStrip;
        d2dCtx_->CreateSolidColorBrush(
            Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, (pal.isLight ? 0.10f : 0.11f) * globalAlpha), &sepStrip);
        d2dCtx_->DrawLine(
            D2D1::Point2F(sepInset, sepY),
            D2D1::Point2F(m.width - sepInset, sepY),
            sepStrip.Get(), 1.0f);
    }

    // Bottom search bar (borderless, unified inside the main frosted panel)
    const float barSlide = (mainPhase_ == AnimPhase::Opening || mainPhase_ == AnimPhase::Closing)
                               ? (1.0f - globalAlpha) * 3.0f
                               : 0.0f;
    const float barCenterY = m.searchBarY + config_.pillHeightDip * 0.5f + barSlide;
    DrawMagnifier(d2dCtx_.Get(), D2D1::Point2F(24.0f, barCenterY - 1.0f), 5.5f, iconBrush.Get());

    {
        const float textX = m.searchTextRect.left;
        const float textW = std::max(40.0f, m.searchTextRect.right - m.searchTextRect.left);
        const float textH = m.searchTextRect.bottom - m.searchTextRect.top;

        std::wstring displayStr = query_;
        const bool showAuto = !autocompleteSuffix_.empty() && caretPos_ == query_.size() && !selectAll_;
        if (showAuto) {
            displayStr += autocompleteSuffix_;
        }

        Microsoft::WRL::ComPtr<IDWriteTextLayout> inputLayout;
        if (SUCCEEDED(dwriteFactory_->CreateTextLayout(
                displayStr.c_str(), static_cast<UINT32>(displayStr.size()),
                inputFont_.Get(), textW, textH, inputLayout.GetAddressOf()))) {

            if (selectAll_ && !query_.empty()) {
                DWRITE_HIT_TEST_METRICS htm{};
                FLOAT px = 0, py = 0;
                inputLayout->HitTestTextPosition(static_cast<UINT32>(query_.size()), FALSE, &px, &py, &htm);
                d2dCtx_->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(textX, barCenterY - 10.0f, textX + px + 2.0f, barCenterY + 10.0f), 2.0f, 2.0f),
                    accentBlue.Get());
            } else if (showAuto) {
                FLOAT qx = 0, qy = 0, ex = 0, ey = 0;
                DWRITE_HIT_TEST_METRICS htm1{}, htm2{};
                inputLayout->HitTestTextPosition(static_cast<UINT32>(query_.size()), FALSE, &qx, &qy, &htm1);
                inputLayout->HitTestTextPosition(static_cast<UINT32>(displayStr.size()), FALSE, &ex, &ey, &htm2);
                if (ex > qx) {
                    d2dCtx_->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(textX + qx, barCenterY - 10.0f, textX + ex + 3.0f, barCenterY + 10.0f), 2.5f, 2.5f),
                        accentBlue.Get());
                }
            }

            // In Light mode, keep text inside the accent selection pill white for contrast.
            if (pal.isLight && (selectAll_ || showAuto)) {
                Microsoft::WRL::ComPtr<IDWriteTextLayout> typedOnlyLayout;
                if (selectAll_) {
                    d2dCtx_->DrawTextLayout(D2D1::Point2F(textX, m.searchTextRect.top + barSlide), inputLayout.Get(), textOnAccent.Get());
                } else {
                    inputLayout->SetDrawingEffect(textOnAccent.Get(), DWRITE_TEXT_RANGE{
                        static_cast<UINT32>(query_.size()), static_cast<UINT32>(autocompleteSuffix_.size())});
                    d2dCtx_->DrawTextLayout(D2D1::Point2F(textX, m.searchTextRect.top + barSlide), inputLayout.Get(), textBright.Get());
                }
            } else {
                d2dCtx_->DrawTextLayout(D2D1::Point2F(textX, m.searchTextRect.top + barSlide), inputLayout.Get(), textBright.Get());
            }

            if (!selectAll_ && mainPhase_ == AnimPhase::Open) {
                const double phase = std::fmod(std::max(0.0, now - caretPulseResetTime_), 1.06) / 1.06;
                const float wave = 0.5f + 0.5f * std::cos(static_cast<float>(phase) * 6.2831853f);
                const float caretAlpha = (0.18f + 0.82f * EaseInOutCubic(wave)) * globalAlpha;

                FLOAT cx = 0, cy = 0;
                DWRITE_HIT_TEST_METRICS htm{};
                inputLayout->HitTestTextPosition(static_cast<UINT32>(caretPos_), FALSE, &cx, &cy, &htm);
                if (cx <= textW) {
                    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> caretBrush;
                    d2dCtx_->CreateSolidColorBrush(Rgba(pal.brightR, pal.brightG, pal.brightB, caretAlpha), &caretBrush);
                    d2dCtx_->DrawLine(
                        D2D1::Point2F(textX + cx + 0.5f, barCenterY - 9.0f),
                        D2D1::Point2F(textX + cx + 0.5f, barCenterY + 9.0f),
                        caretBrush.Get(), 1.25f);
                }
            }
        }
    }

    const float pillBtnInset = std::min(12.0f, std::max(kOuterMarginDip, (config_.pillHeightDip - 30.0f) * 0.5f));
    const float btnR = ConcentricRadius(winRadius, pillBtnInset, 15.0f);

    // Clear (X) button
    {
        D2D1_RECT_F cr = m.clearBtnRect;
        cr.top += barSlide;
        cr.bottom += barSlide;
        if (clearHoverFade_ > 0.01f) {
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> btnFill;
            d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f * clearHoverFade_ * globalAlpha), &btnFill);
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(cr, btnR, btnR), btnFill.Get());
        }
        const uint8_t crCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedR), static_cast<float>(pal.brightR), clearHoverFade_));
        const uint8_t cgCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedG), static_cast<float>(pal.brightG), clearHoverFade_));
        const uint8_t cbCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedB), static_cast<float>(pal.brightB), clearHoverFade_));
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> cBrush;
        d2dCtx_->CreateSolidColorBrush(Rgba(crCol, cgCol, cbCol, globalAlpha), &cBrush);
        DrawCloseIcon(
            d2dCtx_.Get(),
            D2D1::Point2F((cr.left + cr.right) * 0.5f, (cr.top + cr.bottom) * 0.5f),
            4.5f, cBrush.Get());
    }

    // Power button
    {
        D2D1_RECT_F pr = m.powerBtnRect;
        pr.top += barSlide;
        pr.bottom += barSlide;
        if (powerHoverFade_ > 0.01f) {
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> btnFill;
            d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f * powerHoverFade_ * globalAlpha), &btnFill);
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(pr, btnR, btnR), btnFill.Get());
        }
        const uint8_t prCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedR), static_cast<float>(pal.brightR), powerHoverFade_));
        const uint8_t pgCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedG), static_cast<float>(pal.brightG), powerHoverFade_));
        const uint8_t pbCol = static_cast<uint8_t>(Lerp(static_cast<float>(pal.mutedB), static_cast<float>(pal.brightB), powerHoverFade_));
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> pBrush;
        d2dCtx_->CreateSolidColorBrush(Rgba(prCol, pgCol, pbCol, globalAlpha), &pBrush);
        DrawPowerIcon(
            d2dCtx_.Get(),
            D2D1::Point2F((pr.left + pr.right) * 0.5f, (pr.top + pr.bottom) * 0.5f),
            6.0f, pBrush.Get());
    }

    d2dCtx_->PopAxisAlignedClip();
    d2dCtx_->EndDraw();
    mainSwapChain_->Present(0, 0);
}

void MenuWindow::RenderPowerPopup() {
    if (!d2dCtx_ || !powerTargetBitmap_ || !powerSwapChain_) return;

    const double now = NowSeconds();
    const ThemePalette pal = GetPalette();
    const float w = kPowerMenuWidthDip;
    const float h = kPowerPadDip * 2 + kPowerRowHeightDip * static_cast<float>(std::size(kPowerItems));
    const float globalAlpha = std::clamp(powerFade_, 0.0f, 1.0f);
    const float effectiveWash = (config_.backdrop == BackdropStyle::Solid)
                                    ? 0.96f
                                    : std::max(pal.isLight ? 0.76f : 0.48f, config_.tintOpacity);
    const float winR = std::min(config_.windowRadiusDip, 14.0f);
    const float itemR = ConcentricRadius(winR, kPowerPadDip);

    d2dCtx_->SetTarget(powerTargetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash * globalAlpha));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> borderBrush;
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * globalAlpha), &borderBrush);
    if (config_.border != BorderStyle::None) {
        const float br = std::max(0.0f, winR - 0.5f);
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, w - 0.6f, h - 0.6f), br, br), borderBrush.Get(), 1.0f);
    }

    if (powerHoverInitialized_ && powerHoverAlpha_ > 0.01f) {
        const D2D1_RECT_F hRect = D2D1::RectF(kPowerPadDip, powerHoverTopDip_, w - kPowerPadDip, powerHoverTopDip_ + kPowerRowHeightDip);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> hFill;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * powerHoverAlpha_ * globalAlpha), &hFill);
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(hRect, itemR, itemR), hFill.Get());
    }

    const int count = static_cast<int>(std::size(kPowerItems));
    for (int i = 0; i < count; ++i) {
        const int revIdx = count - 1 - i;
        float rowEase = 1.0f;
        if (powerPhase_ == AnimPhase::Opening) {
            const float rawT = static_cast<float>((now - powerPhaseStart_ - revIdx * 0.012) / kPopupOpenDurationSec);
            rowEase = EaseInOutCubic(rawT);
        }

        const float rowAlpha = globalAlpha * rowEase;
        if (rowAlpha <= 0.005f) continue;

        const float slide = (1.0f - rowEase) * 4.0f;
        const float top = kPowerPadDip + i * kPowerRowHeightDip + slide;
        const D2D1_RECT_F rowRect = D2D1::RectF(kPowerPadDip, top, w - kPowerPadDip, top + kPowerRowHeightDip);

        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textBrush;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, rowAlpha), &textBrush);

        const float cy = (rowRect.top + rowRect.bottom) * 0.5f;
        DrawPowerGlyph(d2dCtx_.Get(), kPowerItems[i].action, D2D1::Point2F(rowRect.left + 16.0f, cy), 5.5f, textBrush.Get());
        d2dCtx_->DrawTextW(
            kPowerItems[i].label,
            static_cast<UINT32>(wcslen(kPowerItems[i].label)),
            powerFont_.Get(),
            D2D1::RectF(rowRect.left + 34.0f, rowRect.top, rowRect.right - 8.0f, rowRect.bottom),
            textBrush.Get());
    }

    d2dCtx_->EndDraw();
    powerSwapChain_->Present(0, 0);
}

void MenuWindow::RenderContextPopup() {
    if (!d2dCtx_ || !contextTargetBitmap_ || !contextSwapChain_ || contextItems_.empty()) return;

    const double now = NowSeconds();
    const ThemePalette pal = GetPalette();
    const float w = kContextMenuWidthDip;
    const float h = kContextPadDip * 2 + kContextRowHeightDip * static_cast<float>(contextItems_.size());
    const float globalAlpha = std::clamp(contextFade_, 0.0f, 1.0f);
    const float effectiveWash = (config_.backdrop == BackdropStyle::Solid)
                                    ? 0.96f
                                    : std::max(pal.isLight ? 0.76f : 0.50f, config_.tintOpacity);
    const float winR = std::min(config_.windowRadiusDip, 14.0f);
    const float itemR = ConcentricRadius(winR, kContextPadDip);

    d2dCtx_->SetTarget(contextTargetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, w, h), D2D1_ANTIALIAS_MODE_ALIASED);

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> bgWash;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> borderBrush;
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash * globalAlpha), &bgWash);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.095f * globalAlpha), &borderBrush);

    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), bgWash.Get());
    if (config_.border != BorderStyle::None) {
        const float br = std::max(0.0f, winR - 0.5f);
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, w - 0.6f, h - 0.6f), br, br), borderBrush.Get(), 1.0f);
    }

    if (contextHoverInitialized_ && contextHoverAlpha_ > 0.01f) {
        const D2D1_RECT_F hRect = D2D1::RectF(kContextPadDip, contextHoverTopDip_, w - kContextPadDip, contextHoverTopDip_ + kContextRowHeightDip);
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> hFill;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * contextHoverAlpha_ * globalAlpha), &hFill);
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(hRect, itemR, itemR), hFill.Get());
    }

    const int count = static_cast<int>(contextItems_.size());
    for (int i = 0; i < count; ++i) {
        float rowEase = 1.0f;
        if (contextPhase_ == AnimPhase::Opening) {
            const float rawT = static_cast<float>((now - contextPhaseStart_ - i * 0.012) / kPopupOpenDurationSec);
            rowEase = EaseInOutCubic(rawT);
        }
        const float rowAlpha = globalAlpha * rowEase;
        if (rowAlpha <= 0.005f) continue;

        const float slide = (1.0f - rowEase) * 4.0f;
        const float top = kContextPadDip + i * kContextRowHeightDip + slide;
        const D2D1_RECT_F rowRect = D2D1::RectF(kContextPadDip, top, w - kContextPadDip, top + kContextRowHeightDip);

        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textBrush;
        d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, rowAlpha), &textBrush);

        const float cy = (rowRect.top + rowRect.bottom) * 0.5f;
        DrawContextGlyph(d2dCtx_.Get(), contextItems_[i].action, D2D1::Point2F(rowRect.left + 16.0f, cy), 5.5f, textBrush.Get());
        d2dCtx_->DrawTextW(
            contextItems_[i].label.c_str(),
            static_cast<UINT32>(contextItems_[i].label.size()),
            powerFont_.Get(),
            D2D1::RectF(rowRect.left + 34.0f, rowRect.top, rowRect.right - 8.0f, rowRect.bottom),
            textBrush.Get());
    }

    d2dCtx_->PopAxisAlignedClip();
    d2dCtx_->EndDraw();
    contextSwapChain_->Present(0, 0);
}

void MenuWindow::RenderPropertiesPopup() {
    if (!d2dCtx_ || !propsTargetBitmap_ || !propsSwapChain_) return;

    const ThemePalette pal = GetPalette();
    const PropsGeometry g = MakePropsGeometry();
    const float w = kPropsWidthDip;
    const float h = kPropsHeightDip;
    const float globalAlpha = std::clamp(propsFade_, 0.0f, 1.0f);
    const float effectiveWash = (config_.backdrop == BackdropStyle::Solid)
                                    ? 0.96f
                                    : std::max(pal.isLight ? 0.76f : 0.55f, config_.tintOpacity);
    const float winR = std::min(config_.windowRadiusDip, 14.0f);
    const float btnR = ConcentricRadius(winR, 8.0f, 6.0f);

    d2dCtx_->SetTarget(propsTargetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash * globalAlpha));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textPrimary;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textBright;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textMuted;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> textOnAccent;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> borderBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> sepBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> chipIdle;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> chipHover;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> accentBrush;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> trackBg;

    d2dCtx_->CreateSolidColorBrush(Rgba(pal.textR, pal.textG, pal.textB, globalAlpha), &textPrimary);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.brightR, pal.brightG, pal.brightB, globalAlpha), &textBright);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, globalAlpha), &textMuted);
    d2dCtx_->CreateSolidColorBrush(Rgba(255, 255, 255, globalAlpha), &textOnAccent);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.12f * globalAlpha), &borderBrush);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f * globalAlpha), &sepBrush);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.055f * globalAlpha), &chipIdle);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.11f * globalAlpha), &chipHover);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.94f * globalAlpha), &accentBrush);
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.16f * globalAlpha), &trackBg);

    if (config_.border != BorderStyle::None) {
        const float br = std::max(0.0f, winR - 0.5f);
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, w - 0.6f, h - 0.6f), br, br), borderBrush.Get(), 1.0f);
    }

    // Header + Tab switcher
    d2dCtx_->DrawTextW(L"Properties", 10, heroTitleFont_.Get(),
                       D2D1::RectF(16.0f, 8.0f, 260.0f, 34.0f), textBright.Get());
    if (propsHoveredCtrl_ == PropControlId::CloseBtn) {
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(g.closeBtn, btnR, btnR), chipHover.Get());
    }
    DrawCloseIcon(d2dCtx_.Get(), D2D1::Point2F((g.closeBtn.left + g.closeBtn.right) * 0.5f, (g.closeBtn.top + g.closeBtn.bottom) * 0.5f), 4.5f, textPrimary.Get());

    auto drawChip = [&](const D2D1_RECT_F& rect, const wchar_t* label, bool active, PropControlId cid, int subIdx = -1) {
        const bool hovered = (propsHoveredCtrl_ == cid && (subIdx < 0 || propsHoveredSubIdx_ == subIdx));
        ID2D1Brush* fill = active ? accentBrush.Get() : (hovered ? chipHover.Get() : chipIdle.Get());
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rect, btnR, btnR), fill);
        if (!active) {
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(rect, btnR, btnR), borderBrush.Get(), 0.75f);
        }
        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), propSmallFont_.Get(),
                           rect, active ? textOnAccent.Get() : textPrimary.Get());
        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    };

    drawChip(g.tabStartMenu, L"Start Menu", propsActiveTab_ == 0, PropControlId::TabStartMenu);
    drawChip(g.tabTaskbar, L"Taskbar", propsActiveTab_ == 1, PropControlId::TabTaskbar);
    d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 74.0f), D2D1::Point2F(w - 14.0f, 74.0f), sepBrush.Get(), 1.0f);

    auto drawSection = [&](const wchar_t* title, float y) {
        d2dCtx_->DrawTextW(title, static_cast<UINT32>(wcslen(title)), propSectionFont_.Get(),
                           D2D1::RectF(16.0f, y, 240.0f, y + 16.0f), textMuted.Get());
    };

    auto drawRowLabel = [&](const wchar_t* label, float yTop, float yBot) {
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), propSmallFont_.Get(),
                           D2D1::RectF(16.0f, yTop, 108.0f, yBot), textPrimary.Get());
    };

    auto drawChipGroup = [&](const D2D1_RECT_F* rects, const wchar_t* const* labels, int count, int activeIdx, PropControlId cid) {
        for (int i = 0; i < count; ++i) {
            drawChip(rects[i], labels[i], i == activeIdx, cid, i);
        }
    };

    auto drawSlider = [&](const wchar_t* label, const D2D1_RECT_F& track, float norm, const std::wstring& valueText, PropControlId cid) {
        drawRowLabel(label, track.top - 9.0f, track.bottom + 9.0f);
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(track, 2.5f, 2.5f), trackBg.Get());

        const float knobX = track.left + std::clamp(norm, 0.0f, 1.0f) * (track.right - track.left);
        const float cy = (track.top + track.bottom) * 0.5f;
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(track.left, track.top, knobX, track.bottom), 2.5f, 2.5f),
            accentBrush.Get());

        const bool active = (propsHoveredCtrl_ == cid || propsDraggingSlider_ == cid);
        const float outerR = active ? 7.0f : 6.0f;
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, cy), outerR, outerR), textBright.Get());
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, cy), 3.2f, 3.2f), accentBrush.Get());

        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        d2dCtx_->DrawTextW(valueText.c_str(), static_cast<UINT32>(valueText.size()), propSmallFont_.Get(),
                           D2D1::RectF(306.0f, track.top - 9.0f, 352.0f, track.bottom + 9.0f), textMuted.Get());
        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    };

    const D2D1_COLOR_F swatchColors[5] = {
        Rgba(36, 36, 40, globalAlpha),
        Rgba(12, 12, 16, globalAlpha),
        Rgba(44, 58, 74, globalAlpha),
        Rgba(24, 32, 68, globalAlpha),
        Rgba(238, 238, 244, globalAlpha),
    };
    auto drawSwatches = [&](const D2D1_POINT_2F* centers, ThemePreset activeTheme, PropControlId cid, float labelTop, float labelBot) {
        drawRowLabel(L"Theme", labelTop, labelBot);
        for (int i = 0; i < 5; ++i) {
            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> swBrush;
            d2dCtx_->CreateSolidColorBrush(swatchColors[i], &swBrush);
            d2dCtx_->FillEllipse(D2D1::Ellipse(centers[i], g.swatchRadius, g.swatchRadius), swBrush.Get());
            const bool active = (static_cast<int>(activeTheme) == i);
            const bool hovered = (propsHoveredCtrl_ == cid && propsHoveredSubIdx_ == i);
            if (active || hovered) {
                d2dCtx_->DrawEllipse(
                    D2D1::Ellipse(centers[i], g.swatchRadius + 2.2f, g.swatchRadius + 2.2f),
                    active ? accentBrush.Get() : borderBrush.Get(), active ? 2.0f : 1.2f);
            } else {
                d2dCtx_->DrawEllipse(D2D1::Ellipse(centers[i], g.swatchRadius, g.swatchRadius), borderBrush.Get(), 1.0f);
            }
        }
        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        const wchar_t* themeName = kThemeNames[static_cast<int>(activeTheme)];
        d2dCtx_->DrawTextW(themeName, static_cast<UINT32>(wcslen(themeName)), propSmallFont_.Get(),
                           D2D1::RectF(248.0f, labelTop, 352.0f, labelBot), textMuted.Get());
        propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    };

    wchar_t buf[32]{};
    if (propsActiveTab_ == 0) {
        // Tab 0: Start Menu
        drawSection(L"LOOKS", 84.0f);
        drawRowLabel(L"Backdrop", 104.0f, 130.0f);
        drawChipGroup(g.backdropChips, kBackdropLabels, 4, static_cast<int>(config_.backdrop), PropControlId::BackdropChips);
        drawSwatches(g.swatchCenters, config_.theme, PropControlId::ThemeSwatches, 138.0f, 164.0f);

        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(config_.tintOpacity * 100.0f)));
        drawSlider(L"Opacity", g.opacityTrack, SliderNormFromValue(config_.tintOpacity, 0.05f, 0.92f), buf, PropControlId::OpacitySlider);

        drawRowLabel(L"Border", 205.0f, 231.0f);
        drawChipGroup(g.borderChips, kBorderLabels, 4, static_cast<int>(config_.border), PropControlId::BorderChips);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 244.0f), D2D1::Point2F(w - 14.0f, 244.0f), sepBrush.Get(), 1.0f);

        drawSection(L"SIZE", 256.0f);
        swprintf_s(buf, L"%d", static_cast<int>(std::lround(config_.menuWidthDip)));
        drawSlider(L"Width", g.widthTrack, SliderNormFromValue(config_.menuWidthDip, 380.0f, 640.0f), buf, PropControlId::WidthSlider);

        swprintf_s(buf, L"%d", static_cast<int>(std::lround(config_.pillHeightDip)));
        drawSlider(L"Bar height", g.pillHeightTrack, SliderNormFromValue(config_.pillHeightDip, 40.0f, 60.0f), buf, PropControlId::PillHeightSlider);

        swprintf_s(buf, L"%d", config_.maxResults);
        drawSlider(L"Results", g.maxResultsTrack, SliderNormFromValue(static_cast<float>(config_.maxResults), 4.0f, 10.0f), buf, PropControlId::MaxResultsSlider);

        swprintf_s(buf, L"%d", static_cast<int>(std::lround(config_.bottomGapDip)));
        drawSlider(L"Bottom gap", g.bottomGapTrack, SliderNormFromValue(config_.bottomGapDip, 0.0f, 32.0f), buf, PropControlId::BottomGapSlider);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 406.0f), D2D1::Point2F(w - 14.0f, 406.0f), sepBrush.Get(), 1.0f);

        drawSection(L"CORNERS", 418.0f);
        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(config_.windowRadiusDip)));
        drawSlider(L"Window radius", g.windowRadiusTrack, SliderNormFromValue(config_.windowRadiusDip, 0.0f, 24.0f), buf, PropControlId::WindowRadiusSlider);
    } else {
        // Tab 1: Taskbar Editor
        const TaskbarConfig tb = ActiveTaskbarConfig();
        const BackdropStyle visBackdrop = tb.syncWithMenu ? config_.backdrop : tb.backdrop;
        const ThemePreset visTheme = tb.syncWithMenu ? config_.theme : tb.theme;
        const float visOpacity = tb.syncWithMenu ? config_.tintOpacity : tb.tintOpacity;
        const BorderStyle visBorder = tb.syncWithMenu ? config_.border : tb.border;
        const float visRadius = tb.syncWithMenu ? config_.windowRadiusDip : tb.cornerRadiusDip;

        const bool isDocked = (tb.widthPct >= 99.5f && tb.sideMarginDip < 0.5f && tb.bottomMarginDip < 0.5f && visRadius < 0.5f);
        const bool isFloating = (tb.sideMarginDip >= 4.0f && tb.bottomMarginDip >= 4.0f) || tb.widthPct < 99.5f;
        drawChip(g.tbQuickChips[0], tb.enabled ? L"Style: On" : L"Style: Off", tb.enabled, PropControlId::TbEnableChip);
        drawChip(g.tbQuickChips[1], L"Sync Menu", tb.syncWithMenu, PropControlId::TbSyncChip);
        drawChip(g.tbQuickChips[2], L"Docked", isDocked, PropControlId::TbDockedChip);
        drawChip(g.tbQuickChips[3], L"Floating", isFloating, PropControlId::TbFloatingChip);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 114.0f), D2D1::Point2F(w - 14.0f, 114.0f), sepBrush.Get(), 1.0f);

        drawSection(L"LOOKS", 120.0f);
        drawRowLabel(L"Backdrop", 138.0f, 162.0f);
        drawChipGroup(g.tbBackdropChips, kTbBackdropLabels, 4, TaskbarBackdropToChipIndex(visBackdrop), PropControlId::TbBackdropChips);
        drawSwatches(g.tbSwatchCenters, visTheme, PropControlId::TbThemeSwatches, 168.0f, 194.0f);

        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(visOpacity * 100.0f)));
        drawSlider(L"Opacity", g.tbOpacityTrack, SliderNormFromValue(visOpacity, 0.0f, 0.96f), buf, PropControlId::TbOpacitySlider);

        drawRowLabel(L"Border", 225.0f, 249.0f);
        drawChipGroup(g.tbBorderChips, kBorderLabels, 4, static_cast<int>(visBorder), PropControlId::TbBorderChips);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 258.0f), D2D1::Point2F(w - 14.0f, 258.0f), sepBrush.Get(), 1.0f);

        drawSection(L"FLOATING & CORNERS", 264.0f);
        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tb.widthPct)));
        drawSlider(L"Width", g.tbWidthTrack, SliderNormFromValue(tb.widthPct, 30.0f, 100.0f), buf, PropControlId::TbWidthSlider);

        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tb.heightDip)));
        drawSlider(L"Height", g.tbHeightTrack, SliderNormFromValue(tb.heightDip, 32.0f, 64.0f), buf, PropControlId::TbHeightSlider);

        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tb.iconScale * 100.0f)));
        drawSlider(L"Icon size", g.tbIconScaleTrack, SliderNormFromValue(tb.iconScale, 0.65f, 1.35f), buf, PropControlId::TbIconScaleSlider);

        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(visRadius)));
        drawSlider(L"Corner radius", g.tbRadiusTrack, SliderNormFromValue(visRadius, 0.0f, 24.0f), buf, PropControlId::TbRadiusSlider);

        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tb.sideMarginDip)));
        drawSlider(L"Side margin", g.tbSideMarginTrack, SliderNormFromValue(tb.sideMarginDip, 0.0f, 48.0f), buf, PropControlId::TbSideMarginSlider);

        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tb.bottomMarginDip)));
        drawSlider(L"Bottom margin", g.tbBottomMarginTrack, SliderNormFromValue(tb.bottomMarginDip, 0.0f, 20.0f), buf, PropControlId::TbBottomMarginSlider);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 406.0f), D2D1::Point2F(w - 14.0f, 406.0f), sepBrush.Get(), 1.0f);

        drawSection(L"DYNAMIC (MAXIMIZED)", 412.0f);
        drawRowLabel(L"On max", 429.0f, 451.0f);
        drawChipGroup(g.tbMaxModeChips, kTbMaxModeLabels, 3, static_cast<int>(tb.maxMode), PropControlId::TbMaxModeChips);

        drawRowLabel(L"Max look", 456.0f, 478.0f);
        drawChipGroup(g.tbMaxBackdropChips, kTbBackdropLabels, 4, TaskbarBackdropToChipIndex(tb.maxBackdrop), PropControlId::TbMaxBackdropChips);

        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tb.maxOpacity * 100.0f)));
        drawSlider(L"Max alpha", g.tbMaxOpacityTrack, SliderNormFromValue(tb.maxOpacity, 0.0f, 0.96f), buf, PropControlId::TbMaxOpacitySlider);

        d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 503.0f), D2D1::Point2F(w - 14.0f, 503.0f), sepBrush.Get(), 1.0f);

        drawSection(L"SYSTEM TASKBAR", 509.0f);
        const wchar_t* searchTxt = (tb.searchMode == 0) ? L"Search: Off" : (tb.searchMode == 1 ? L"Search: Icon" : L"Search: Box");
        const wchar_t* combTxt = (tb.combineMode == TaskbarCombine::Always)
                                     ? L"Label: Hide"
                                     : (tb.combineMode == TaskbarCombine::WhenFull ? L"Label: Full" : L"Label: Show");
        drawChip(g.tbSysRow1Chips[0], tb.centerAlign ? L"Align: Ctr" : L"Align: Left", tb.centerAlign, PropControlId::TbAlignChip);
        drawChip(g.tbSysRow1Chips[1], tb.compactIcons ? L"Size: Small" : L"Size: Std", tb.compactIcons, PropControlId::TbSizeChip);
        drawChip(g.tbSysRow1Chips[2], searchTxt, tb.searchMode != 0, PropControlId::TbSearchChip);
        drawChip(g.tbSysRow1Chips[3], combTxt, tb.combineMode != TaskbarCombine::Always, PropControlId::TbCombineChip);

        drawChip(g.tbSysRow2Chips[0], L"Task View", tb.showTaskView, PropControlId::TbTaskViewChip);
        drawChip(g.tbSysRow2Chips[1], L"Widgets", tb.showWidgets, PropControlId::TbWidgetsChip);
        drawChip(g.tbSysRow2Chips[2], L"Seconds", tb.showClockSeconds, PropControlId::TbClockSecChip);
        drawChip(g.tbSysRow2Chips[3], L"Auto-hide", tb.autoHide, PropControlId::TbAutoHideChip);
    }

    d2dCtx_->DrawLine(D2D1::Point2F(14.0f, 576.0f), D2D1::Point2F(w - 14.0f, 576.0f), sepBrush.Get(), 1.0f);

    // Footer buttons
    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(g.resetBtn, btnR, btnR),
                                  propsHoveredCtrl_ == PropControlId::ResetBtn ? chipHover.Get() : chipIdle.Get());
    d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(g.resetBtn, btnR, btnR), borderBrush.Get(), 0.75f);
    propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    d2dCtx_->DrawTextW(L"Reset defaults", 14, propSmallFont_.Get(), g.resetBtn, textPrimary.Get());

    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(g.doneBtn, btnR, btnR), accentBrush.Get());
    d2dCtx_->DrawTextW(L"Done", 4, propSmallFont_.Get(), g.doneBtn, textOnAccent.Get());
    propSmallFont_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    d2dCtx_->EndDraw();
    propsSwapChain_->Present(0, 0);
}

void MenuWindow::HitTestProperties(float dipX, float dipY, PropControlId& outCtrl, int& outSubIdx, float& outSliderNorm) const {
    outCtrl = PropControlId::None;
    outSubIdx = -1;
    outSliderNorm = 0.0f;

    const PropsGeometry g = MakePropsGeometry();
    if (PtInD2DRect(g.closeBtn, dipX, dipY)) { outCtrl = PropControlId::CloseBtn; return; }
    if (PtInD2DRect(g.headerRect, dipX, dipY)) { outCtrl = PropControlId::DragHeader; return; }
    if (PtInD2DRect(g.tabStartMenu, dipX, dipY)) { outCtrl = PropControlId::TabStartMenu; return; }
    if (PtInD2DRect(g.tabTaskbar, dipX, dipY)) { outCtrl = PropControlId::TabTaskbar; return; }
    if (PtInD2DRect(g.resetBtn, dipX, dipY)) { outCtrl = PropControlId::ResetBtn; return; }
    if (PtInD2DRect(g.doneBtn, dipX, dipY)) { outCtrl = PropControlId::DoneBtn; return; }

    auto hitSlider = [&](const D2D1_RECT_F& track, PropControlId cid) -> bool {
        const D2D1_RECT_F hitBox = D2D1::RectF(track.left - 8.0f, track.top - 8.0f, track.right + 8.0f, track.bottom + 8.0f);
        if (PtInD2DRect(hitBox, dipX, dipY)) {
            outCtrl = cid;
            outSliderNorm = std::clamp((dipX - track.left) / (track.right - track.left), 0.0f, 1.0f);
            return true;
        }
        return false;
    };

    auto hitSwatches = [&](const D2D1_POINT_2F* centers, PropControlId cid) -> bool {
        for (int i = 0; i < 5; ++i) {
            const float dx = dipX - centers[i].x;
            const float dy = dipY - centers[i].y;
            if (dx * dx + dy * dy <= (g.swatchRadius + 3.5f) * (g.swatchRadius + 3.5f)) {
                outCtrl = cid;
                outSubIdx = i;
                return true;
            }
        }
        return false;
    };

    if (propsActiveTab_ == 0) {
        for (int i = 0; i < 4; ++i) {
            if (PtInD2DRect(g.backdropChips[i], dipX, dipY)) { outCtrl = PropControlId::BackdropChips; outSubIdx = i; return; }
            if (PtInD2DRect(g.borderChips[i], dipX, dipY)) { outCtrl = PropControlId::BorderChips; outSubIdx = i; return; }
        }
        if (hitSwatches(g.swatchCenters, PropControlId::ThemeSwatches)) return;

        if (hitSlider(g.opacityTrack, PropControlId::OpacitySlider)) return;
        if (hitSlider(g.widthTrack, PropControlId::WidthSlider)) return;
        if (hitSlider(g.pillHeightTrack, PropControlId::PillHeightSlider)) return;
        if (hitSlider(g.maxResultsTrack, PropControlId::MaxResultsSlider)) return;
        if (hitSlider(g.bottomGapTrack, PropControlId::BottomGapSlider)) return;
        if (hitSlider(g.windowRadiusTrack, PropControlId::WindowRadiusSlider)) return;
    } else {
        if (PtInD2DRect(g.tbQuickChips[0], dipX, dipY)) { outCtrl = PropControlId::TbEnableChip; return; }
        if (PtInD2DRect(g.tbQuickChips[1], dipX, dipY)) { outCtrl = PropControlId::TbSyncChip; return; }
        if (PtInD2DRect(g.tbQuickChips[2], dipX, dipY)) { outCtrl = PropControlId::TbDockedChip; return; }
        if (PtInD2DRect(g.tbQuickChips[3], dipX, dipY)) { outCtrl = PropControlId::TbFloatingChip; return; }

        for (int i = 0; i < 4; ++i) {
            if (PtInD2DRect(g.tbBackdropChips[i], dipX, dipY)) { outCtrl = PropControlId::TbBackdropChips; outSubIdx = i; return; }
            if (PtInD2DRect(g.tbBorderChips[i], dipX, dipY)) { outCtrl = PropControlId::TbBorderChips; outSubIdx = i; return; }
            if (PtInD2DRect(g.tbMaxBackdropChips[i], dipX, dipY)) { outCtrl = PropControlId::TbMaxBackdropChips; outSubIdx = i; return; }
        }
        for (int i = 0; i < 3; ++i) {
            if (PtInD2DRect(g.tbMaxModeChips[i], dipX, dipY)) { outCtrl = PropControlId::TbMaxModeChips; outSubIdx = i; return; }
        }
        if (hitSwatches(g.tbSwatchCenters, PropControlId::TbThemeSwatches)) return;

        if (hitSlider(g.tbOpacityTrack, PropControlId::TbOpacitySlider)) return;
        if (hitSlider(g.tbWidthTrack, PropControlId::TbWidthSlider)) return;
        if (hitSlider(g.tbHeightTrack, PropControlId::TbHeightSlider)) return;
        if (hitSlider(g.tbIconScaleTrack, PropControlId::TbIconScaleSlider)) return;
        if (hitSlider(g.tbRadiusTrack, PropControlId::TbRadiusSlider)) return;
        if (hitSlider(g.tbSideMarginTrack, PropControlId::TbSideMarginSlider)) return;
        if (hitSlider(g.tbBottomMarginTrack, PropControlId::TbBottomMarginSlider)) return;
        if (hitSlider(g.tbMaxOpacityTrack, PropControlId::TbMaxOpacitySlider)) return;

        if (PtInD2DRect(g.tbSysRow1Chips[0], dipX, dipY)) { outCtrl = PropControlId::TbAlignChip; return; }
        if (PtInD2DRect(g.tbSysRow1Chips[1], dipX, dipY)) { outCtrl = PropControlId::TbSizeChip; return; }
        if (PtInD2DRect(g.tbSysRow1Chips[2], dipX, dipY)) { outCtrl = PropControlId::TbSearchChip; return; }
        if (PtInD2DRect(g.tbSysRow1Chips[3], dipX, dipY)) { outCtrl = PropControlId::TbCombineChip; return; }

        if (PtInD2DRect(g.tbSysRow2Chips[0], dipX, dipY)) { outCtrl = PropControlId::TbTaskViewChip; return; }
        if (PtInD2DRect(g.tbSysRow2Chips[1], dipX, dipY)) { outCtrl = PropControlId::TbWidgetsChip; return; }
        if (PtInD2DRect(g.tbSysRow2Chips[2], dipX, dipY)) { outCtrl = PropControlId::TbClockSecChip; return; }
        if (PtInD2DRect(g.tbSysRow2Chips[3], dipX, dipY)) { outCtrl = PropControlId::TbAutoHideChip; return; }
    }
}

void MenuWindow::HandlePropertyInteraction(PropControlId ctrl, int subIdx, float sliderNorm, bool isDrag) {
    bool saveNow = !isDrag;

    if (ctrl == PropControlId::TabStartMenu || ctrl == PropControlId::TabTaskbar) {
        if (!isDrag) {
            const int nextTab = (ctrl == PropControlId::TabTaskbar) ? 1 : 0;
            if (nextTab != propsActiveTab_) {
                propsActiveTab_ = nextTab;
                if (propsActiveTab_ == 1 && taskbarMgr_) {
                    taskbarMgr_->SyncFromOS();
                }
                propsHoveredCtrl_ = PropControlId::None;
                propsHoveredSubIdx_ = -1;
                propsDraggingSlider_ = PropControlId::None;
                RenderPropertiesPopup();
            }
        }
        return;
    }

    if (ctrl == PropControlId::CloseBtn || ctrl == PropControlId::DoneBtn) {
        if (!isDrag) {
            config_.SaveToRegistry();
            CommitTaskbarConfig(ActiveTaskbarConfig(), true, false);
            HideProperties();
        }
        return;
    }

    if (ctrl == PropControlId::ResetBtn) {
        if (!isDrag) {
            if (propsActiveTab_ == 0) {
                ApplyConfig(MenuConfig::Defaults(), true);
            } else {
                TaskbarConfig resetTb = TaskbarConfig::Defaults();
                resetTb.SyncSystemSettingsFromOS();
                CommitTaskbarConfig(resetTb, true, false);
                RenderPropertiesPopup();
            }
        }
        return;
    }

    if (propsActiveTab_ == 0) {
        MenuConfig next = config_;
        switch (ctrl) {
        case PropControlId::BackdropChips:
            if (subIdx >= 0 && subIdx < 4) next.backdrop = static_cast<BackdropStyle>(subIdx);
            break;
        case PropControlId::ThemeSwatches:
            if (subIdx >= 0 && subIdx < 5) {
                next.theme = static_cast<ThemePreset>(subIdx);
                if (next.theme == ThemePreset::Light && config_.theme != ThemePreset::Light && next.tintOpacity < 0.62f) {
                    next.tintOpacity = 0.68f;
                } else if (next.theme != ThemePreset::Light && config_.theme == ThemePreset::Light && next.tintOpacity > 0.62f) {
                    next.tintOpacity = 0.44f;
                }
            }
            break;
        case PropControlId::BorderChips:
            if (subIdx >= 0 && subIdx < 4) next.border = static_cast<BorderStyle>(subIdx);
            break;
        case PropControlId::WindowRadiusSlider:
            next.windowRadiusDip = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 24.0f));
            break;
        case PropControlId::OpacitySlider:
            next.tintOpacity = std::round(SliderValueFromNorm(sliderNorm, 0.05f, 0.92f) * 100.0f) / 100.0f;
            break;
        case PropControlId::WidthSlider:
            next.menuWidthDip = std::round(SliderValueFromNorm(sliderNorm, 380.0f, 640.0f));
            break;
        case PropControlId::PillHeightSlider:
            next.pillHeightDip = std::round(SliderValueFromNorm(sliderNorm, 40.0f, 60.0f));
            break;
        case PropControlId::MaxResultsSlider:
            next.maxResults = static_cast<int>(std::lround(SliderValueFromNorm(sliderNorm, 4.0f, 10.0f)));
            break;
        case PropControlId::BottomGapSlider:
            next.bottomGapDip = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 32.0f));
            break;
        default:
            return;
        }
        ApplyConfig(next, saveNow);
        return;
    }

    // Tab 1: Taskbar configuration
    TaskbarConfig tb = ActiveTaskbarConfig();
    bool applyOs = false;
    auto breakSyncWithMenu = [&]() {
        if (tb.syncWithMenu) {
            tb.syncWithMenu = false;
            tb.backdrop = config_.backdrop;
            tb.theme = config_.theme;
            tb.border = config_.border;
            tb.tintOpacity = config_.tintOpacity;
            tb.cornerRadiusDip = config_.windowRadiusDip;
        }
    };

    switch (ctrl) {
    case PropControlId::TbEnableChip:
        if (isDrag) return;
        tb.enabled = !tb.enabled;
        break;
    case PropControlId::TbSyncChip:
        if (isDrag) return;
        tb.syncWithMenu = !tb.syncWithMenu;
        break;
    case PropControlId::TbDockedChip:
        if (isDrag) return;
        breakSyncWithMenu();
        tb.widthPct = 100.0f;
        tb.sideMarginDip = 0.0f;
        tb.bottomMarginDip = 0.0f;
        tb.cornerRadiusDip = 0.0f;
        break;
    case PropControlId::TbFloatingChip:
        if (isDrag) return;
        breakSyncWithMenu();
        tb.sideMarginDip = 10.0f;
        tb.bottomMarginDip = 6.0f;
        tb.cornerRadiusDip = 12.0f;
        break;
    case PropControlId::TbBackdropChips:
        if (subIdx >= 0 && subIdx < 4) {
            breakSyncWithMenu();
            tb.backdrop = kTbBackdropValues[subIdx];
        }
        break;
    case PropControlId::TbThemeSwatches:
        if (subIdx >= 0 && subIdx < 5) {
            breakSyncWithMenu();
            const ThemePreset prevTheme = tb.theme;
            tb.theme = static_cast<ThemePreset>(subIdx);
            if (tb.theme == ThemePreset::Light && prevTheme != ThemePreset::Light && tb.tintOpacity < 0.55f) {
                tb.tintOpacity = 0.64f;
            } else if (tb.theme != ThemePreset::Light && prevTheme == ThemePreset::Light && tb.tintOpacity > 0.55f) {
                tb.tintOpacity = 0.40f;
            }
        }
        break;
    case PropControlId::TbOpacitySlider:
        breakSyncWithMenu();
        tb.tintOpacity = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 0.96f) * 100.0f) / 100.0f;
        break;
    case PropControlId::TbBorderChips:
        if (subIdx >= 0 && subIdx < 4) {
            breakSyncWithMenu();
            tb.border = static_cast<BorderStyle>(subIdx);
        }
        break;
    case PropControlId::TbWidthSlider:
        tb.widthPct = std::round(SliderValueFromNorm(sliderNorm, 30.0f, 100.0f));
        break;
    case PropControlId::TbHeightSlider:
        tb.heightDip = std::round(SliderValueFromNorm(sliderNorm, 32.0f, 64.0f));
        break;
    case PropControlId::TbIconScaleSlider:
        tb.iconScale = std::round(SliderValueFromNorm(sliderNorm, 0.65f, 1.35f) * 100.0f) / 100.0f;
        break;
    case PropControlId::TbRadiusSlider:
        breakSyncWithMenu();
        tb.cornerRadiusDip = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 24.0f));
        break;
    case PropControlId::TbSideMarginSlider:
        tb.sideMarginDip = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 48.0f));
        break;
    case PropControlId::TbBottomMarginSlider:
        tb.bottomMarginDip = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 20.0f));
        break;
    case PropControlId::TbMaxModeChips:
        if (subIdx >= 0 && subIdx < 3) tb.maxMode = static_cast<TaskbarMaxMode>(subIdx);
        break;
    case PropControlId::TbMaxBackdropChips:
        if (subIdx >= 0 && subIdx < 4) tb.maxBackdrop = kTbBackdropValues[subIdx];
        break;
    case PropControlId::TbMaxOpacitySlider:
        tb.maxOpacity = std::round(SliderValueFromNorm(sliderNorm, 0.0f, 0.96f) * 100.0f) / 100.0f;
        break;
    case PropControlId::TbAlignChip:
        if (isDrag) return;
        tb.centerAlign = !tb.centerAlign;
        applyOs = true;
        break;
    case PropControlId::TbSizeChip:
        if (isDrag) return;
        tb.compactIcons = !tb.compactIcons;
        tb.heightDip = tb.compactIcons ? 40.0f : 48.0f;
        applyOs = true;
        break;
    case PropControlId::TbSearchChip:
        if (isDrag) return;
        tb.searchMode = (tb.searchMode + 1) % 3;
        applyOs = true;
        break;
    case PropControlId::TbCombineChip:
        if (isDrag) return;
        tb.combineMode = static_cast<TaskbarCombine>((static_cast<int>(tb.combineMode) + 1) % 3);
        applyOs = true;
        break;
    case PropControlId::TbTaskViewChip:
        if (isDrag) return;
        tb.showTaskView = !tb.showTaskView;
        applyOs = true;
        break;
    case PropControlId::TbWidgetsChip:
        if (isDrag) return;
        tb.showWidgets = !tb.showWidgets;
        applyOs = true;
        break;
    case PropControlId::TbClockSecChip:
        if (isDrag) return;
        tb.showClockSeconds = !tb.showClockSeconds;
        applyOs = true;
        break;
    case PropControlId::TbAutoHideChip:
        if (isDrag) return;
        tb.autoHide = !tb.autoHide;
        applyOs = true;
        break;
    default:
        return;
    }

    CommitTaskbarConfig(tb, saveNow, applyOs);
    RenderPropertiesPopup();
}

void MenuWindow::ShowProperties(int initialTab) {
    if (!propertiesHwnd_) return;
    HideContextMenu();
    HidePowerPopup();

    const int nextTab = std::clamp(initialTab, 0, 1);
    const int appTab = (nextTab == 1) ? 2 : 1; // ModernStart app: 1 = Start Menu, 2 = Taskbar

    // When running inside explorer.exe, prefer opening the dedicated ModernStart app window.
    if (!standaloneMode_ && hInstance_) {
        if (HWND existingApp = FindWindowW(kModernStartAppClass, nullptr)) {
            if (IsIconic(existingApp)) {
                ShowWindow(existingApp, SW_RESTORE);
            }
            PostMessageW(existingApp, WM_APP_SWITCH_TAB, static_cast<WPARAM>(appTab), 0);
            SetForegroundWindow(existingApp);
            Hide();
            return;
        }
        wchar_t modPath[MAX_PATH]{};
        std::wstring exePath;
        if (GetModuleFileNameW(hInstance_, modPath, MAX_PATH) > 0) {
            std::wstring dir(modPath);
            const size_t slash = dir.find_last_of(L"\\/");
            const std::wstring candidate = ((slash != std::wstring::npos) ? dir.substr(0, slash + 1) : L"") + kModernStartExeName;
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                exePath = candidate;
            }
        }
        if (exePath.empty()) {
            PWSTR localAppData = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
                const std::wstring candidate = std::wstring(localAppData) + L"\\Programs\\ModernStart\\" + kModernStartExeName;
                CoTaskMemFree(localAppData);
                if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    exePath = candidate;
                }
            }
        }
        if (!exePath.empty()) {
            const wchar_t* arg = (nextTab == 1) ? L"--tab taskbar" : L"--tab startmenu";
            ShellExecuteW(nullptr, L"open", exePath.c_str(), arg, nullptr, SW_SHOWNORMAL);
            Hide();
            return;
        }
    }

    const bool tabChanged = (propsActiveTab_ != nextTab);
    propsActiveTab_ = nextTab;
    if (propsActiveTab_ == 1 && taskbarMgr_) {
        taskbarMgr_->SyncFromOS();
    }

    if (!IsVisible()) {
        POINT pt{};
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            RECT r{};
            GetWindowRect(primary, &r);
            pt = POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        } else {
            GetCursorPos(&pt);
        }
        ShowAtPoint(pt);
    }

    if (propsPhase_ == AnimPhase::Opening || propsPhase_ == AnimPhase::Open) {
        if (tabChanged) RenderPropertiesPopup();
        return;
    }

    const double now = NowSeconds();
    propsPhase_ = AnimPhase::Opening;
    propsPhaseStart_ = now;
    propsFade_ = 0.0f;
    propsSlideYDip_ = 8.0f;
    propsHasCustomPos_ = false;
    propsHoveredCtrl_ = PropControlId::None;
    propsHoveredSubIdx_ = -1;
    propsDraggingSlider_ = PropControlId::None;

    if (propsEffectGroup_) {
        propsEffectGroup_->SetOpacity(0.0f);
        dcompDevice_->Commit();
    }

    UpdateWindowLayoutAndPosition(false);
    ShowWindow(propertiesHwnd_, SW_SHOWNOACTIVATE);
    RenderPropertiesPopup();
    StartAnimTimer();
}

void MenuWindow::HideProperties() {
    if (propsPhase_ == AnimPhase::Hidden || propsPhase_ == AnimPhase::Closing) return;
    propsDraggingSlider_ = PropControlId::None;
    propsDraggingWindow_ = false;
    ReleaseCapture();
    propsPhase_ = AnimPhase::Closing;
    propsPhaseStart_ = NowSeconds();
    StartAnimTimer();
}

void MenuWindow::DrawMagnifier(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(center.x - 1.0f, center.y - 1.0f), radius, radius), brush, 1.4f);
    const float startOff = radius * 0.72f;
    const float endOff = radius * 1.45f;
    dc->DrawLine(
        D2D1::Point2F(center.x - 1.0f + startOff, center.y - 1.0f + startOff),
        D2D1::Point2F(center.x - 1.0f + endOff, center.y - 1.0f + endOff),
        brush, 1.5f);
}

void MenuWindow::DrawCloseIcon(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float halfSize, ID2D1Brush* brush) {
    dc->DrawLine(D2D1::Point2F(center.x - halfSize, center.y - halfSize),
                 D2D1::Point2F(center.x + halfSize, center.y + halfSize), brush, 1.35f);
    dc->DrawLine(D2D1::Point2F(center.x + halfSize, center.y - halfSize),
                 D2D1::Point2F(center.x - halfSize, center.y + halfSize), brush, 1.35f);
}

void MenuWindow::DrawPowerIcon(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
    if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&path))) {
        Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(path->Open(&sink))) {
            const float angleRad = 0.65f;
            const float sx = center.x + radius * std::sin(angleRad);
            const float sy = center.y - radius * std::cos(angleRad);
            const float ex = center.x - radius * std::sin(angleRad);
            const float ey = sy;

            sink->BeginFigure(D2D1::Point2F(sx, sy), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddArc(D2D1::ArcSegment(
                D2D1::Point2F(ex, ey),
                D2D1::SizeF(radius, radius),
                0.0f,
                D2D1_SWEEP_DIRECTION_CLOCKWISE,
                D2D1_ARC_SIZE_LARGE));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            dc->DrawGeometry(path.Get(), brush, 1.4f);
        }
    }
    dc->DrawLine(D2D1::Point2F(center.x, center.y - radius - 1.2f),
                 D2D1::Point2F(center.x, center.y + 0.4f), brush, 1.4f);
}

void MenuWindow::DrawEnterBadge(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, ID2D1Brush* borderBrush, ID2D1Brush* glyphBrush, float cardRadius) {
    const float br = ConcentricRadius(cardRadius, 4.0f, 6.0f);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(rect, br, br), borderBrush, 1.0f);
    const float cx = (rect.left + rect.right) * 0.5f;
    const float cy = (rect.top + rect.bottom) * 0.5f;
    dc->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 3.5f), D2D1::Point2F(cx + 4.5f, cy + 1.5f), glyphBrush, 1.2f);
    dc->DrawLine(D2D1::Point2F(cx + 4.5f, cy + 1.5f), D2D1::Point2F(cx - 4.5f, cy + 1.5f), glyphBrush, 1.2f);
    dc->DrawLine(D2D1::Point2F(cx - 4.5f, cy + 1.5f), D2D1::Point2F(cx - 1.5f, cy - 1.2f), glyphBrush, 1.2f);
    dc->DrawLine(D2D1::Point2F(cx - 4.5f, cy + 1.5f), D2D1::Point2F(cx - 1.5f, cy + 4.2f), glyphBrush, 1.2f);
}

void MenuWindow::DrawSettingsGear(ID2D1DeviceContext* dc, D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
    const float innerR = radius * 0.42f;
    const float ringR = radius * 0.72f;
    dc->DrawEllipse(D2D1::Ellipse(center, innerR, innerR), brush, 1.2f);
    dc->DrawEllipse(D2D1::Ellipse(center, ringR, ringR), brush, 1.3f);
    for (int i = 0; i < 8; ++i) {
        const float a = static_cast<float>(i) * 3.14159265f / 4.0f;
        const float x1 = center.x + (ringR + 0.5f) * std::cos(a);
        const float y1 = center.y + (ringR + 0.5f) * std::sin(a);
        const float x2 = center.x + (radius + 1.1f) * std::cos(a);
        const float y2 = center.y + (radius + 1.1f) * std::sin(a);
        dc->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush, 1.8f);
    }
}

void MenuWindow::DrawPowerGlyph(ID2D1DeviceContext* dc, PowerAction action, D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
    switch (action) {
    case PowerAction::Lock: {
        const D2D1_RECT_F body = D2D1::RectF(center.x - 4.5f, center.y - 0.5f, center.x + 4.5f, center.y + 5.5f);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(body, 1.5f, 1.5f), brush, 1.25f);
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(center.x, center.y - 3.0f), 2.7f, 2.8f), brush, 1.2f);
        break;
    }
    case PowerAction::Sleep:
        dc->DrawEllipse(D2D1::Ellipse(center, radius * 0.85f, radius * 0.85f), brush, 1.25f);
        break;
    case PowerAction::SignOut:
        dc->DrawLine(D2D1::Point2F(center.x - 4.0f, center.y - 4.5f), D2D1::Point2F(center.x - 4.0f, center.y + 4.5f), brush, 1.25f);
        dc->DrawLine(D2D1::Point2F(center.x - 1.0f, center.y), D2D1::Point2F(center.x + 5.0f, center.y), brush, 1.25f);
        dc->DrawLine(D2D1::Point2F(center.x + 5.0f, center.y), D2D1::Point2F(center.x + 2.0f, center.y - 3.0f), brush, 1.25f);
        dc->DrawLine(D2D1::Point2F(center.x + 5.0f, center.y), D2D1::Point2F(center.x + 2.0f, center.y + 3.0f), brush, 1.25f);
        break;
    case PowerAction::Restart:
        dc->DrawEllipse(D2D1::Ellipse(center, radius * 0.85f, radius * 0.85f), brush, 1.25f);
        dc->DrawLine(D2D1::Point2F(center.x + 2.0f, center.y - radius), D2D1::Point2F(center.x + 5.0f, center.y - radius + 2.5f), brush, 1.25f);
        break;
    case PowerAction::ShutDown:
        DrawPowerIcon(dc, center, radius, brush);
        break;
    }
}

void MenuWindow::DrawContextGlyph(ID2D1DeviceContext* dc, ContextAction action, D2D1_POINT_2F center, float radius, ID2D1Brush* brush) {
    switch (action) {
    case ContextAction::Open:
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(center.x - 4.5f, center.y - 4.5f, center.x + 4.5f, center.y + 4.5f), 1.5f, 1.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 1.5f, center.y + 1.5f), D2D1::Point2F(center.x + 3.0f, center.y - 3.0f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x + 0.5f, center.y - 3.0f), D2D1::Point2F(center.x + 3.0f, center.y - 3.0f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x + 3.0f, center.y - 3.0f), D2D1::Point2F(center.x + 3.0f, center.y - 0.5f), brush, 1.2f);
        break;

    case ContextAction::RunAsAdmin: {
        Microsoft::WRL::ComPtr<ID2D1PathGeometry> path;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&path))) {
            Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(path->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(center.x, center.y - 5.2f), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLine(D2D1::Point2F(center.x + 4.5f, center.y - 3.5f));
                sink->AddLine(D2D1::Point2F(center.x + 4.0f, center.y + 1.5f));
                sink->AddLine(D2D1::Point2F(center.x, center.y + 5.2f));
                sink->AddLine(D2D1::Point2F(center.x - 4.0f, center.y + 1.5f));
                sink->AddLine(D2D1::Point2F(center.x - 4.5f, center.y - 3.5f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                dc->DrawGeometry(path.Get(), brush, 1.2f);
            }
        }
        break;
    }

    case ContextAction::OpenFileLocation:
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(center.x - 5.0f, center.y - 2.5f, center.x + 5.0f, center.y + 4.5f), 1.3f, 1.3f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 4.5f, center.y - 2.5f), D2D1::Point2F(center.x - 3.0f, center.y - 4.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 3.0f, center.y - 4.5f), D2D1::Point2F(center.x + 0.2f, center.y - 4.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x + 0.2f, center.y - 4.5f), D2D1::Point2F(center.x + 1.5f, center.y - 2.5f), brush, 1.2f);
        break;

    case ContextAction::CopyName:
    case ContextAction::CopyTarget:
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(center.x - 2.0f, center.y - 4.5f, center.x + 4.5f, center.y + 2.5f), 1.0f, 1.0f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 4.5f, center.y - 2.0f), D2D1::Point2F(center.x - 4.5f, center.y + 4.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 4.5f, center.y + 4.5f), D2D1::Point2F(center.x + 2.0f, center.y + 4.5f), brush, 1.2f);
        break;

    case ContextAction::OpenProperties:
    case ContextAction::OpenTaskbarEditor:
        DrawSettingsGear(dc, center, 4.8f, brush);
        break;

    case ContextAction::OpenTaskManager:
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(center.x - 5.2f, center.y - 4.2f, center.x + 5.2f, center.y + 4.2f), 1.5f, 1.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 4.2f, center.y + 0.5f), D2D1::Point2F(center.x - 2.0f, center.y + 0.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 2.0f, center.y + 0.5f), D2D1::Point2F(center.x - 0.6f, center.y - 2.6f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 0.6f, center.y - 2.6f), D2D1::Point2F(center.x + 1.0f, center.y + 2.4f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x + 1.0f, center.y + 2.4f), D2D1::Point2F(center.x + 2.4f, center.y + 0.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x + 2.4f, center.y + 0.5f), D2D1::Point2F(center.x + 4.2f, center.y + 0.5f), brush, 1.2f);
        break;

    case ContextAction::OpenWindowsTaskbarSettings:
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(center.x - 5.2f, center.y - 4.2f, center.x + 5.2f, center.y + 4.2f), 1.5f, 1.5f), brush, 1.2f);
        dc->DrawLine(D2D1::Point2F(center.x - 4.5f, center.y + 1.4f), D2D1::Point2F(center.x + 4.5f, center.y + 1.4f), brush, 1.2f);
        dc->FillRectangle(D2D1::RectF(center.x - 2.6f, center.y + 2.2f, center.x - 1.2f, center.y + 3.4f), brush);
        dc->FillRectangle(D2D1::RectF(center.x - 0.5f, center.y + 2.2f, center.x + 0.9f, center.y + 3.4f), brush);
        dc->FillRectangle(D2D1::RectF(center.x + 1.6f, center.y + 2.2f, center.x + 3.0f, center.y + 3.4f), brush);
        break;

    case ContextAction::CloseMenu:
        DrawCloseIcon(dc, center, 4.2f, brush);
        break;
    }
    (void)radius;
}

void MenuWindow::OnQueryChanged(bool allowAutocomplete) {
    const double now = NowSeconds();
    caretPulseResetTime_ = now;
    HideContextMenu();

    const bool hasNonSpace = std::any_of(query_.begin(), query_.end(), [](wchar_t ch) {
        return !std::iswspace(ch);
    });

    if (!hasNonSpace) {
        if (!hits_.empty() || emptySearchMessage_) {
            closingHits_ = std::move(hits_);
            closingEmptyMsg_ = emptySearchMessage_;
            fadingOutResults_ = true;
            resultsFadeOutStart_ = now;
        }
        hits_.clear();
        autocompleteSuffix_.clear();
        emptySearchMessage_ = false;
        selectedIndex_ = 0;
        hoveredIndex_ = -1;
        rowHoverFades_.clear();
    pinnedHoverPos_.clear();
    pinnedHoverVel_.clear();
        rowRevealStarts_.clear();
        selectorInitialized_ = false;
    } else {
        std::vector<SearchHit> prevHits = std::move(hits_);
        std::vector<double> prevReveals = std::move(rowRevealStarts_);
        const int prevSelected = selectedIndex_;

        SearchResponse resp = indexer_.Search(query_, static_cast<size_t>(config_.maxResults), config_.searchFiles);
        closingHits_.clear();
        closingEmptyMsg_ = false;
        fadingOutResults_ = false;
        hits_ = std::move(resp.hits);
        autocompleteSuffix_ = allowAutocomplete ? std::move(resp.autocompleteSuffix) : L"";
        emptySearchMessage_ = hits_.empty();

        const bool sameHero = !prevHits.empty() && !hits_.empty() && prevHits[0].entryId == hits_[0].entryId;
        selectedIndex_ = 0;
        hoveredIndex_ = -1;
        rowHoverFades_.assign(hits_.size(), 0.0f);
        resultsFade_ = 1.0f;

        if (hits_.empty()) {
            rowRevealStarts_.assign(1, now);
            selectorInitialized_ = false;
        } else {
            rowRevealStarts_.resize(hits_.size());
            int newOrder = 0;
            for (size_t i = 0; i < hits_.size(); ++i) {
                const bool sameAtSlot = (i < prevHits.size() && i < prevReveals.size() &&
                                         prevHits[i].entryId == hits_[i].entryId);
                if (sameAtSlot) {
                    rowRevealStarts_[i] = prevReveals[i];
                } else {
                    rowRevealStarts_[i] = now + static_cast<double>(newOrder++) * kResultsStaggerSec;
                }
            }

            if (!(sameHero && prevSelected == 0 && selectorInitialized_)) {
                selectorInitialized_ = false;
                TriggerSelectorAnimation();
            }
        }

        for (const auto& h : hits_) {
            IconBitmapData dummy;
            indexer_.GetOrRequestIcon(h.entryId, dummy);
        }
    }

    const LayoutMetrics target = ComputeTargetLayout(hits_, emptySearchMessage_);
    startHeightDip_ = curHeightDip_;
    targetHeightDip_ = target.height;
    heightAnimStart_ = now;
    heightAnimDuration_ = kHeightAnimDurationSec;

    RenderMain();
    StartAnimTimer();
}

void MenuWindow::AcceptAutocomplete() {
    if (!autocompleteSuffix_.empty() && caretPos_ == query_.size() && !selectAll_) {
        query_ += autocompleteSuffix_;
        caretPos_ = query_.size();
        autocompleteSuffix_.clear();
        OnQueryChanged(false);
    }
}

void MenuWindow::LaunchSelected(bool runAsAdmin) {
    if (hits_.empty()) return;
    const int idx = std::clamp(selectedIndex_, 0, static_cast<int>(hits_.size()) - 1);
    const uint32_t id = hits_[idx].entryId;
    Hide();
    indexer_.LaunchEntry(id, runAsAdmin);
}

void MenuWindow::ShowPowerPopup() {
    if (!powerHwnd_ || !hwnd_) return;
    HideContextMenu();
    if (powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) {
        HidePowerPopup();
        return;
    }

    const double now = NowSeconds();
    powerPhase_ = AnimPhase::Opening;
    powerPhaseStart_ = now;
    powerFade_ = 0.0f;
    powerSlideYDip_ = 7.0f;
    hoveredPowerIndex_ = -1;
    powerHoverAlpha_ = 0.0f;
    powerHoverInitialized_ = false;

    if (powerEffectGroup_) {
        powerEffectGroup_->SetOpacity(0.0f);
        dcompDevice_->Commit();
    }

    UpdateWindowLayoutAndPosition(false);
    ShowWindow(powerHwnd_, SW_SHOWNOACTIVATE);
    RenderPowerPopup();
    StartAnimTimer();
}

void MenuWindow::HidePowerPopup() {
    if (powerPhase_ == AnimPhase::Hidden || powerPhase_ == AnimPhase::Closing) return;

    powerPhase_ = AnimPhase::Closing;
    powerPhaseStart_ = NowSeconds();
    StartAnimTimer();
}

void MenuWindow::ShowContextMenu(int itemIndex, POINT screenPt) {
    if (!contextHwnd_ || itemIndex < 0 || itemIndex >= static_cast<int>(hits_.size())) return;
    ShowContextMenuForEntry(hits_[itemIndex], screenPt);
}

void MenuWindow::ShowContextMenuForEntry(const SearchHit& hit, POINT screenPt) {
    if (!contextHwnd_) return;
    HidePowerPopup();
    contextTargetEntryId_ = hit.entryId;
    contextItems_.clear();
    contextItems_.push_back({ContextAction::Open, L"Open"});
    if (hit.kind == EntryKind::App) {
        contextItems_.push_back({ContextAction::RunAsAdmin, L"Run as administrator"});
        contextItems_.push_back({ContextAction::TogglePin,
                                 indexer_.IsPinned(hit.entryId) ? L"Unpin from strip" : L"Pin to strip"});
        if (indexer_.CanOpenEntryLocation(hit.entryId)) {
            contextItems_.push_back({ContextAction::OpenFileLocation, L"Open file location"});
        }
        contextItems_.push_back({ContextAction::CopyName, L"Copy name"});
    } else if (hit.kind == EntryKind::File || hit.kind == EntryKind::Folder) {
        contextItems_.push_back({ContextAction::OpenFileLocation, L"Open file location"});
        contextItems_.push_back({ContextAction::CopyTarget, L"Copy path"});
        contextItems_.push_back({ContextAction::CopyName, L"Copy name"});
    } else {
        contextItems_.push_back({ContextAction::CopyTarget, L"Copy settings link"});
        contextItems_.push_back({ContextAction::CopyName, L"Copy name"});
    }
    contextItems_.push_back({ContextAction::OpenProperties, L"Properties..."});
    OpenContextPopupAt(screenPt);
}

void MenuWindow::OpenContextPopupAt(POINT screenPt) {
    const double now = NowSeconds();
    contextAnchorScreen_ = screenPt;
    contextPhase_ = AnimPhase::Opening;
    contextPhaseStart_ = now;
    contextFade_ = 0.0f;
    contextSlideYDip_ = 6.0f;
    contextSelectedIndex_ = -1;
    contextHoverAlpha_ = 0.0f;
    contextHoverInitialized_ = false;

    if (contextEffectGroup_) {
        contextEffectGroup_->SetOpacity(0.0f);
        dcompDevice_->Commit();
    }

    UpdateWindowLayoutAndPosition(false);
    ShowWindow(contextHwnd_, SW_SHOWNOACTIVATE);
    RenderContextPopup();
    StartAnimTimer();
}

void MenuWindow::ShowTaskbarContextMenu(POINT screenPt) {
    if (!contextHwnd_) return;

    HidePowerPopup();
    if (!IsVisible()) {
        config_.LoadFromRegistry();
        ApplyAttributesToAllWindows();

        HMONITOR hMon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        HWND underPt = WindowFromPoint(screenPt);
        HWND rootTray = underPt ? GetAncestor(underPt, GA_ROOT) : FindWindowW(L"Shell_TrayWnd", nullptr);
        if (GetMonitorInfoW(hMon, &mi)) {
            currentMonitorWork_ = mi.rcWork;
            LONG trayTop = 0;
            if (taskbarMgr_ && taskbarMgr_->GetBottomTaskbarTopPx(hMon, trayTop)) {
                currentMonitorWork_.bottom = std::min(currentMonitorWork_.bottom, trayTop);
            } else if (rootTray && IsWindow(rootTray)) {
                RECT tr{};
                if (GetWindowRect(rootTray, &tr) && tr.top > (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2) {
                    currentMonitorWork_.bottom = std::min(currentMonitorWork_.bottom, tr.top);
                }
            }
        }
        const int monDpi = rootTray ? static_cast<int>(GetDpiForWindow(rootTray)) : 0;
        if (monDpi > 0 && monDpi != dpi_) {
            dpi_ = monDpi;
            const float popupRadius = ConcentricRadius(config_.windowRadiusDip, 4.0f, 16.0f);
            InitSurface(contextHwnd_, ToPx(kContextMenuWidthDip, dpi_), ToPx(kMaxContextHeightDip, dpi_),
                        popupRadius, contextSwapChain_, contextCompTarget_, contextCompVisual_,
                        contextEffectGroup_, contextSlot_, contextTargetBitmap_);
        }
    }

    contextTargetEntryId_ = 0;
    contextItems_.clear();
    contextItems_.push_back({ContextAction::OpenTaskbarEditor, L"Properties"});
    contextItems_.push_back({ContextAction::OpenTaskManager, L"Task Manager"});
    contextItems_.push_back({ContextAction::OpenWindowsTaskbarSettings, L"Taskbar settings"});

    OpenContextPopupAt(screenPt);
}

void MenuWindow::ShowPillContextMenu(POINT screenPt) {
    if (!contextHwnd_) return;

    HidePowerPopup();
    contextTargetEntryId_ = 0;
    contextItems_.clear();
    contextItems_.push_back({ContextAction::OpenProperties, L"Properties"});

    OpenContextPopupAt(screenPt);
}

void MenuWindow::HideContextMenu() {
    if (contextPhase_ == AnimPhase::Hidden || contextPhase_ == AnimPhase::Closing) return;
    contextPhase_ = AnimPhase::Closing;
    contextPhaseStart_ = NowSeconds();
    StartAnimTimer();
}

void MenuWindow::CopyTextToClipboard(const std::wstring& text) const {
    if (text.empty() || !OpenClipboard(hwnd_)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* ptr = GlobalLock(hMem);
        if (ptr) {
            memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void MenuWindow::ExecuteContextAction(ContextAction action) {
    const uint32_t entryId = contextTargetEntryId_;
    HideContextMenu();

    switch (action) {
    case ContextAction::Open:
        Hide();
        indexer_.LaunchEntry(entryId, false);
        break;

    case ContextAction::RunAsAdmin:
        Hide();
        indexer_.LaunchEntry(entryId, true);
        break;

    case ContextAction::OpenFileLocation:
        Hide();
        indexer_.OpenEntryLocation(entryId);
        break;

    case ContextAction::TogglePin:
        indexer_.TogglePin(entryId);
        RefreshPinnedApps();
        RenderMain();
        break;

    case ContextAction::CopyName:
    case ContextAction::CopyTarget: {
        std::wstring title, target;
        EntryKind kind = EntryKind::App;
        if (indexer_.GetEntryCopyInfo(entryId, title, target, kind)) {
            CopyTextToClipboard(action == ContextAction::CopyName ? title : target);
        }
        break;
    }

    case ContextAction::OpenProperties:
        ShowProperties(0);
        break;

    case ContextAction::OpenTaskbarEditor:
        ShowProperties(1);
        break;

    case ContextAction::OpenTaskManager:
        ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
        break;

    case ContextAction::OpenWindowsTaskbarSettings:
        ShellExecuteW(nullptr, L"open", L"ms-settings:taskbar", nullptr, nullptr, SW_SHOWNORMAL);
        break;

    case ContextAction::CloseMenu:
        Hide();
        break;
    }
}

MenuWindow::HitZone MenuWindow::HitTestMain(float dipX, float dipY, int& outItemIndex) const {
    outItemIndex = -1;
    const LayoutMetrics m = ComputeAnimatedLayout(curHeightDip_, hits_, emptySearchMessage_);
    if (PtInD2DRect(m.powerBtnRect, dipX, dipY)) return HitZone::PowerButton;
    if (PtInD2DRect(m.clearBtnRect, dipX, dipY)) return HitZone::ClearButton;
    const bool inSearchBar = (dipY >= m.searchBarY && dipY <= m.searchBarY + config_.pillHeightDip);
    if (PtInD2DRect(m.searchTextRect, dipX, dipY) || inSearchBar) return HitZone::SearchInput;
    if (!m.pinnedRects.empty()) {
        for (size_t i = 0; i < m.pinnedRects.size(); ++i) {
            if (PtInD2DRect(m.pinnedRects[i], dipX, dipY)) {
                outItemIndex = static_cast<int>(i);
                return HitZone::PinnedTile;
            }
        }
    }
    if (!hits_.empty()) {
        for (size_t i = 0; i < m.itemRects.size(); ++i) {
            if (PtInD2DRect(m.itemRects[i], dipX, dipY)) {
                outItemIndex = static_cast<int>(i);
                return HitZone::ResultItem;
            }
        }
    }
    return HitZone::None;
}

int MenuWindow::HitTestPower(float dipX, float dipY) const {
    if (dipX < kPowerPadDip || dipX > kPowerMenuWidthDip - kPowerPadDip) return -1;
    const float relY = dipY - kPowerPadDip;
    if (relY < 0.0f) return -1;
    const int idx = static_cast<int>(relY / kPowerRowHeightDip);
    if (idx >= 0 && idx < static_cast<int>(std::size(kPowerItems))) {
        return idx;
    }
    return -1;
}

int MenuWindow::HitTestContext(float dipX, float dipY) const {
    if (dipX < kContextPadDip || dipX > kContextMenuWidthDip - kContextPadDip) return -1;
    const float relY = dipY - kContextPadDip;
    if (relY < 0.0f) return -1;
    const int idx = static_cast<int>(relY / kContextRowHeightDip);
    if (idx >= 0 && idx < static_cast<int>(contextItems_.size())) {
        return idx;
    }
    return -1;
}

LRESULT CALLBACK MenuWindow::MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MenuWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMainMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MenuWindow::PowerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MenuWindow*>(cs->lpCreateParams);
        self->powerHwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandlePowerMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MenuWindow::ContextWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MenuWindow*>(cs->lpCreateParams);
        self->contextHwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleContextMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MenuWindow::PropertiesWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<MenuWindow*>(cs->lpCreateParams);
        self->propertiesHwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandlePropertiesMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuWindow::HandleMainMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) return 0;
        break;

    case WM_NCHITTEST:
        return HTCLIENT;

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd_, &ps);
        RenderMain();
        EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        if (dpi_ <= 0) dpi_ = 96;
        UpdateWindowLayoutAndPosition(true);
        RenderMain();
        return 0;
    }

    case WM_ACTIVATE: {
        if (LOWORD(wParam) == WA_INACTIVE) {
            HWND activated = reinterpret_cast<HWND>(lParam);
            if (activated != powerHwnd_ && activated != contextHwnd_ && activated != propertiesHwnd_ && IsVisible()) {
                Hide();
            }
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kAnimTimerId) {
            StepAnimations();
        } else if (wParam == kCrashGuardTimerId) {
            KillTimer(hwnd_, kCrashGuardTimerId);
            CrashGuardState::MarkInitStable();
        }
        return 0;

    case WM_APP_TOGGLE_START:
        ToggleAtPoint(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}, wParam != 0);
        return 0;

    case WM_APP_SHOW_START:
        ShowAtPoint(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}, wParam != 0);
        return 0;

    case WM_APP_VOLUME_STEP: {
        ShowVolumeOsd(static_cast<intptr_t>(wParam) > 0 ? 1 : -1, false);
        return 0;
    }

    case WM_APP_HIDE_START:
        Hide();
        return 0;

    case WM_APP_OPEN_PROPERTIES:
        ShowProperties(0);
        return 0;

    case WM_APP_OPEN_TASKBAR:
        ShowProperties(1);
        return 0;

    case WM_APP_TASKBAR_CONTEXT:
        ShowTaskbarContextMenu(POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;

    case WM_APP_DISMISS_POPUPS:
        if (!IsVisible()) {
            HideContextMenu();
            HidePowerPopup();
        }
        return 0;

    case WM_APP_REFRESH_START_CACHE:
        if (refreshStartCacheCb_) {
            refreshStartCacheCb_();
        }
        return 0;

    case WM_APP_ICON_READY:
    case WM_APP_INDEX_READY:
        if (widgetNotifyCb_) {
            widgetNotifyCb_(msg, wParam, lParam);
        }
        if (msg == WM_APP_ICON_READY) {
            iconBitmapCache_.erase(static_cast<uint32_t>(wParam));
        } else {
            iconBitmapCache_.clear();
        }
        if (IsVisible()) {
            if (msg == WM_APP_INDEX_READY) {
                if (!query_.empty()) {
                    OnQueryChanged(true);
                } else {
                    RefreshPinnedApps();
                    RenderMain();
                }
            } else {
                RenderMain();
            }
        }
        return 0;

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
        TrackMouseEvent(&tme);

        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        int itemIdx = -1;
        const HitZone zone = HitTestMain(x, y, itemIdx);
        if (zone != hoveredZone_ || itemIdx != hoveredIndex_) {
            hoveredZone_ = zone;
            hoveredIndex_ = itemIdx;
            StartAnimTimer();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hoveredZone_ != HitZone::None || hoveredIndex_ != -1) {
            hoveredZone_ = HitZone::None;
            hoveredIndex_ = -1;
            StartAnimTimer();
        }
        return 0;

    case WM_RBUTTONUP: {
        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        int itemIdx = -1;
        const HitZone zone = HitTestMain(x, y, itemIdx);
        POINT screenPt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ClientToScreen(hwnd_, &screenPt);
        if (zone == HitZone::ResultItem && itemIdx >= 0 && itemIdx < static_cast<int>(hits_.size())) {
            selectedIndex_ = itemIdx;
            TriggerSelectorAnimation();
            RenderMain();
            ShowContextMenu(itemIdx, screenPt);
        } else if (zone == HitZone::PinnedTile && itemIdx >= 0 && itemIdx < static_cast<int>(pinnedApps_.size())) {
            ShowContextMenuForEntry(pinnedApps_[itemIdx], screenPt);
        } else {
            ShowPillContextMenu(screenPt);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        int itemIdx = -1;
        const HitZone zone = HitTestMain(x, y, itemIdx);

        if (contextPhase_ == AnimPhase::Opening || contextPhase_ == AnimPhase::Open) {
            HideContextMenu();
        }

        if (zone == HitZone::PowerButton) {
            ShowPowerPopup();
            return 0;
        }
        if (powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) {
            HidePowerPopup();
        }

        if (zone == HitZone::ClearButton) {
            if (!query_.empty()) {
                query_.clear();
                caretPos_ = 0;
                selectAll_ = false;
                OnQueryChanged(false);
            } else {
                Hide();
            }
            return 0;
        }

        if (zone == HitZone::PinnedTile && itemIdx >= 0 && itemIdx < static_cast<int>(pinnedApps_.size())) {
            const uint32_t entryId = pinnedApps_[itemIdx].entryId;
            const bool admin = (GetKeyState(VK_CONTROL) < 0) && (GetKeyState(VK_SHIFT) < 0);
            Hide();
            indexer_.LaunchEntry(entryId, admin);
            return 0;
        }

        if (zone == HitZone::ResultItem && itemIdx >= 0 && itemIdx < static_cast<int>(hits_.size())) {
            selectedIndex_ = itemIdx;
            const bool admin = (GetKeyState(VK_CONTROL) < 0) && (GetKeyState(VK_SHIFT) < 0);
            LaunchSelected(admin);
            return 0;
        }

        if (zone == HitZone::SearchInput) {
            selectAll_ = false;
            autocompleteSuffix_.clear();
            caretPos_ = query_.size();
            caretPulseResetTime_ = NowSeconds();
            RenderMain();
        }
        return 0;
    }

    case WM_KEYDOWN: {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        const bool contextOpen = (contextPhase_ == AnimPhase::Opening || contextPhase_ == AnimPhase::Open);

        if (ctrl && wParam == VK_OEM_COMMA) {
            ShowProperties();
            return 0;
        }

        if (contextOpen) {
            if (wParam == VK_ESCAPE) {
                HideContextMenu();
                return 0;
            }
            if (wParam == VK_UP || wParam == VK_DOWN) {
                const int count = static_cast<int>(contextItems_.size());
                if (count > 0) {
                    if (contextSelectedIndex_ < 0) {
                        contextSelectedIndex_ = (wParam == VK_DOWN) ? 0 : (count - 1);
                    } else if (wParam == VK_DOWN) {
                        contextSelectedIndex_ = (contextSelectedIndex_ + 1) % count;
                    } else {
                        contextSelectedIndex_ = (contextSelectedIndex_ > 0) ? (contextSelectedIndex_ - 1) : (count - 1);
                    }
                    const float targetTop = kContextPadDip + static_cast<float>(contextSelectedIndex_) * kContextRowHeightDip;
                    if (!contextHoverInitialized_) {
                        contextHoverTopDip_ = targetTop;
                        contextHoverStartTopDip_ = targetTop;
                        contextHoverTargetTopDip_ = targetTop;
                        contextHoverInitialized_ = true;
                    } else {
                        contextHoverStartTopDip_ = contextHoverTopDip_;
                        contextHoverTargetTopDip_ = targetTop;
                        contextHoverAnimStart_ = NowSeconds();
                    }
                    StartAnimTimer();
                }
                return 0;
            }
            if (wParam == VK_RETURN && contextSelectedIndex_ >= 0 &&
                contextSelectedIndex_ < static_cast<int>(contextItems_.size())) {
                ExecuteContextAction(contextItems_[contextSelectedIndex_].action);
                return 0;
            }
        }

        if (wParam == VK_APPS || (wParam == VK_F10 && shift)) {
            if (!hits_.empty() && selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(hits_.size())) {
                const LayoutMetrics m = ComputeAnimatedLayout(curHeightDip_, hits_, emptySearchMessage_);
                if (selectedIndex_ < static_cast<int>(m.itemRects.size())) {
                    const D2D1_RECT_F& r = m.itemRects[selectedIndex_];
                    POINT pt{ToPx((r.left + r.right) * 0.55f, dpi_), ToPx((r.top + r.bottom) * 0.5f, dpi_)};
                    ClientToScreen(hwnd_, &pt);
                    ShowContextMenu(selectedIndex_, pt);
                }
            } else {
                RECT wr{};
                GetWindowRect(hwnd_, &wr);
                ShowPillContextMenu(POINT{(wr.left + wr.right) / 2, wr.top});
            }
            return 0;
        }

        switch (wParam) {
        case VK_ESCAPE:
            if (powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) {
                HidePowerPopup();
            } else if (propsPhase_ == AnimPhase::Opening || propsPhase_ == AnimPhase::Open) {
                HideProperties();
            } else {
                Hide();
            }
            return 0;

        case VK_RETURN:
            if ((powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) && hoveredPowerIndex_ >= 0) {
                const PowerAction act = kPowerItems[hoveredPowerIndex_].action;
                Hide();
                ExecutePowerAction(act);
            } else if (ctrl && !shift && !hits_.empty() && selectedIndex_ >= 0 &&
                       selectedIndex_ < static_cast<int>(hits_.size()) &&
                       indexer_.CanOpenEntryLocation(hits_[selectedIndex_].entryId)) {
                const uint32_t entryId = hits_[selectedIndex_].entryId;
                Hide();
                indexer_.OpenEntryLocation(entryId);
            } else {
                LaunchSelected(ctrl && shift);
            }
            return 0;

        case VK_UP:
            if (!hits_.empty()) {
                selectedIndex_ = (selectedIndex_ > 0) ? (selectedIndex_ - 1) : static_cast<int>(hits_.size() - 1);
                TriggerSelectorAnimation();
                RenderMain();
            }
            return 0;

        case VK_DOWN:
            if (!hits_.empty()) {
                selectedIndex_ = (selectedIndex_ + 1) % static_cast<int>(hits_.size());
                TriggerSelectorAnimation();
                RenderMain();
            }
            return 0;

        case '1': case '2': case '3': case '4': case '5': case '6': case '7': case '8':
            if (ctrl && ShowPinnedStripNow()) {
                const size_t idx = static_cast<size_t>(wParam - '1');
                if (idx < pinnedApps_.size()) {
                    const uint32_t entryId = pinnedApps_[idx].entryId;
                    Hide();
                    indexer_.LaunchEntry(entryId, shift);
                    return 0;
                }
            }
            break;

        case VK_TAB:
            AcceptAutocomplete();
            return 0;

        case VK_RIGHT:
            if (selectAll_) {
                selectAll_ = false;
                caretPos_ = query_.size();
                caretPulseResetTime_ = NowSeconds();
                RenderMain();
            } else if (!autocompleteSuffix_.empty() && caretPos_ == query_.size()) {
                AcceptAutocomplete();
            } else if (caretPos_ < query_.size()) {
                caretPos_++;
                caretPulseResetTime_ = NowSeconds();
                RenderMain();
            }
            return 0;

        case VK_LEFT:
            if (selectAll_) {
                selectAll_ = false;
                caretPos_ = 0;
                caretPulseResetTime_ = NowSeconds();
                RenderMain();
            } else if (caretPos_ > 0) {
                caretPos_--;
                caretPulseResetTime_ = NowSeconds();
                RenderMain();
            }
            return 0;

        case VK_HOME:
            selectAll_ = false;
            caretPos_ = 0;
            caretPulseResetTime_ = NowSeconds();
            RenderMain();
            return 0;

        case VK_END:
            selectAll_ = false;
            caretPos_ = query_.size();
            caretPulseResetTime_ = NowSeconds();
            RenderMain();
            return 0;

        case VK_BACK:
            if (selectAll_) {
                query_.clear();
                caretPos_ = 0;
                selectAll_ = false;
                OnQueryChanged(false);
            } else if (ctrl && caretPos_ > 0) {
                size_t pos = caretPos_;
                while (pos > 0 && query_[pos - 1] == L' ') --pos;
                while (pos > 0 && query_[pos - 1] != L' ') --pos;
                query_.erase(pos, caretPos_ - pos);
                caretPos_ = pos;
                OnQueryChanged(false);
            } else if (caretPos_ > 0) {
                query_.erase(caretPos_ - 1, 1);
                caretPos_--;
                OnQueryChanged(false);
            }
            return 0;

        case VK_DELETE:
            if (selectAll_) {
                query_.clear();
                caretPos_ = 0;
                selectAll_ = false;
                OnQueryChanged(false);
            } else if (caretPos_ < query_.size()) {
                query_.erase(caretPos_, 1);
                OnQueryChanged(false);
            }
            return 0;

        case 'A':
            if (ctrl) {
                selectAll_ = !query_.empty();
                caretPos_ = query_.size();
                RenderMain();
                return 0;
            }
            break;

        case 'V':
            if (ctrl) {
                if (OpenClipboard(hwnd_)) {
                    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
                    if (hData) {
                        const wchar_t* clip = static_cast<const wchar_t*>(GlobalLock(hData));
                        if (clip) {
                            std::wstring pasted(clip);
                            GlobalUnlock(hData);
                            for (wchar_t& c : pasted) {
                                if (c == L'\r' || c == L'\n') c = L' ';
                            }
                            if (selectAll_) {
                                query_.clear();
                                caretPos_ = 0;
                                selectAll_ = false;
                            }
                            query_.insert(caretPos_, pasted);
                            caretPos_ += pasted.size();
                            OnQueryChanged(true);
                        }
                    }
                    CloseClipboard();
                }
                return 0;
            }
            break;
        }
        return 0;
    }

    case WM_CHAR: {
        const wchar_t ch = static_cast<wchar_t>(wParam);
        if (ch < 0x20 || ch == 0x7F) {
            return 0;
        }
        if (contextPhase_ == AnimPhase::Opening || contextPhase_ == AnimPhase::Open) {
            HideContextMenu();
        }
        if (powerPhase_ == AnimPhase::Opening || powerPhase_ == AnimPhase::Open) {
            HidePowerPopup();
        }
        if (selectAll_) {
            query_.clear();
            caretPos_ = 0;
            selectAll_ = false;
        }
        query_.insert(caretPos_, 1, ch);
        caretPos_++;
        OnQueryChanged(true);
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuWindow::HandlePowerMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) return 0;
        break;

    case WM_NCHITTEST:
        return HTCLIENT;

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(powerHwnd_, &ps);
        RenderPowerPopup();
        EndPaint(powerHwnd_, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, powerHwnd_, 0};
        TrackMouseEvent(&tme);

        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        const int idx = HitTestPower(x, y);
        if (idx != hoveredPowerIndex_) {
            hoveredPowerIndex_ = idx;
            if (idx >= 0) {
                const float targetTop = kPowerPadDip + static_cast<float>(idx) * kPowerRowHeightDip;
                if (!powerHoverInitialized_) {
                    powerHoverTopDip_ = targetTop;
                    powerHoverStartTopDip_ = targetTop;
                    powerHoverTargetTopDip_ = targetTop;
                    powerHoverInitialized_ = true;
                } else {
                    powerHoverStartTopDip_ = powerHoverTopDip_;
                    powerHoverTargetTopDip_ = targetTop;
                    powerHoverAnimStart_ = NowSeconds();
                }
            }
            StartAnimTimer();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hoveredPowerIndex_ != -1) {
            hoveredPowerIndex_ = -1;
            StartAnimTimer();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        const int idx = HitTestPower(x, y);
        if (idx >= 0 && idx < static_cast<int>(std::size(kPowerItems))) {
            const PowerAction action = kPowerItems[idx].action;
            Hide();
            ExecutePowerAction(action);
        }
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuWindow::HandleContextMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) return 0;
        break;

    case WM_NCHITTEST:
        return HTCLIENT;

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(contextHwnd_, &ps);
        RenderContextPopup();
        EndPaint(contextHwnd_, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, contextHwnd_, 0};
        TrackMouseEvent(&tme);

        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        const int idx = HitTestContext(x, y);
        if (idx != contextSelectedIndex_) {
            contextSelectedIndex_ = idx;
            if (idx >= 0) {
                const float targetTop = kContextPadDip + static_cast<float>(idx) * kContextRowHeightDip;
                if (!contextHoverInitialized_) {
                    contextHoverTopDip_ = targetTop;
                    contextHoverStartTopDip_ = targetTop;
                    contextHoverTargetTopDip_ = targetTop;
                    contextHoverInitialized_ = true;
                } else {
                    contextHoverStartTopDip_ = contextHoverTopDip_;
                    contextHoverTargetTopDip_ = targetTop;
                    contextHoverAnimStart_ = NowSeconds();
                }
            }
            StartAnimTimer();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (contextSelectedIndex_ != -1) {
            contextSelectedIndex_ = -1;
            StartAnimTimer();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        const int idx = HitTestContext(x, y);
        if (idx >= 0 && idx < static_cast<int>(contextItems_.size())) {
            ExecuteContextAction(contextItems_[idx].action);
        } else {
            HideContextMenu();
        }
        return 0;
    }

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuWindow::HandlePropertiesMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) return 0;
        break;

    case WM_NCHITTEST:
        return HTCLIENT;

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(propertiesHwnd_, &ps);
        RenderPropertiesPopup();
        EndPaint(propertiesHwnd_, &ps);
        return 0;
    }

    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, propertiesHwnd_, 0};
        TrackMouseEvent(&tme);

        if (propsDraggingWindow_) {
            POINT pt{};
            GetCursorPos(&pt);
            propsHasCustomPos_ = true;
            propsPosPx_.x = propsDragStartWin_.x + (pt.x - propsDragStartScreen_.x);
            propsPosPx_.y = propsDragStartWin_.y + (pt.y - propsDragStartScreen_.y);
            UpdateWindowLayoutAndPosition(false);
            return 0;
        }

        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);

        auto sliderTrackFor = [](const PropsGeometry& geom, PropControlId cid, D2D1_RECT_F& outTrack) -> bool {
            switch (cid) {
            case PropControlId::OpacitySlider: outTrack = geom.opacityTrack; return true;
            case PropControlId::WidthSlider: outTrack = geom.widthTrack; return true;
            case PropControlId::PillHeightSlider: outTrack = geom.pillHeightTrack; return true;
            case PropControlId::MaxResultsSlider: outTrack = geom.maxResultsTrack; return true;
            case PropControlId::BottomGapSlider: outTrack = geom.bottomGapTrack; return true;
            case PropControlId::WindowRadiusSlider: outTrack = geom.windowRadiusTrack; return true;
            case PropControlId::TbOpacitySlider: outTrack = geom.tbOpacityTrack; return true;
            case PropControlId::TbWidthSlider: outTrack = geom.tbWidthTrack; return true;
            case PropControlId::TbHeightSlider: outTrack = geom.tbHeightTrack; return true;
            case PropControlId::TbIconScaleSlider: outTrack = geom.tbIconScaleTrack; return true;
            case PropControlId::TbRadiusSlider: outTrack = geom.tbRadiusTrack; return true;
            case PropControlId::TbSideMarginSlider: outTrack = geom.tbSideMarginTrack; return true;
            case PropControlId::TbBottomMarginSlider: outTrack = geom.tbBottomMarginTrack; return true;
            case PropControlId::TbMaxOpacitySlider: outTrack = geom.tbMaxOpacityTrack; return true;
            default: return false;
            }
        };

        if (propsDraggingSlider_ != PropControlId::None) {
            const PropsGeometry g = MakePropsGeometry();
            D2D1_RECT_F track = g.opacityTrack;
            sliderTrackFor(g, propsDraggingSlider_, track);

            const float norm = std::clamp((x - track.left) / (track.right - track.left), 0.0f, 1.0f);
            HandlePropertyInteraction(propsDraggingSlider_, -1, norm, true);
            return 0;
        }

        PropControlId ctrl = PropControlId::None;
        int subIdx = -1;
        float norm = 0.0f;
        HitTestProperties(x, y, ctrl, subIdx, norm);
        if (ctrl != propsHoveredCtrl_ || subIdx != propsHoveredSubIdx_) {
            propsHoveredCtrl_ = ctrl;
            propsHoveredSubIdx_ = subIdx;
            RenderPropertiesPopup();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (!propsDraggingWindow_ && propsDraggingSlider_ == PropControlId::None &&
            (propsHoveredCtrl_ != PropControlId::None || propsHoveredSubIdx_ != -1)) {
            propsHoveredCtrl_ = PropControlId::None;
            propsHoveredSubIdx_ = -1;
            RenderPropertiesPopup();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float x = ToDip(GET_X_LPARAM(lParam), dpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), dpi_);
        PropControlId ctrl = PropControlId::None;
        int subIdx = -1;
        float norm = 0.0f;
        HitTestProperties(x, y, ctrl, subIdx, norm);

        if (ctrl == PropControlId::DragHeader) {
            propsDraggingWindow_ = true;
            GetCursorPos(&propsDragStartScreen_);
            RECT wr{};
            GetWindowRect(propertiesHwnd_, &wr);
            propsDragStartWin_ = POINT{wr.left, wr.top};
            SetCapture(propertiesHwnd_);
            return 0;
        }

        if (ctrl == PropControlId::OpacitySlider ||
            ctrl == PropControlId::WidthSlider ||
            ctrl == PropControlId::PillHeightSlider ||
            ctrl == PropControlId::MaxResultsSlider ||
            ctrl == PropControlId::BottomGapSlider ||
            ctrl == PropControlId::WindowRadiusSlider ||
            ctrl == PropControlId::TbOpacitySlider ||
            ctrl == PropControlId::TbWidthSlider ||
            ctrl == PropControlId::TbHeightSlider ||
            ctrl == PropControlId::TbIconScaleSlider ||
            ctrl == PropControlId::TbRadiusSlider ||
            ctrl == PropControlId::TbSideMarginSlider ||
            ctrl == PropControlId::TbBottomMarginSlider ||
            ctrl == PropControlId::TbMaxOpacitySlider) {
            propsDraggingSlider_ = ctrl;
            SetCapture(propertiesHwnd_);
            HandlePropertyInteraction(ctrl, -1, norm, true);
            return 0;
        }

        if (ctrl != PropControlId::None) {
            HandlePropertyInteraction(ctrl, subIdx, norm, false);
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        if (reinterpret_cast<HWND>(lParam) != propertiesHwnd_) {
            if (propsDraggingWindow_) {
                propsDraggingWindow_ = false;
            }
            if (propsDraggingSlider_ != PropControlId::None) {
                propsDraggingSlider_ = PropControlId::None;
                if (propsActiveTab_ == 0) {
                    config_.SaveToRegistry();
                } else {
                    CommitTaskbarConfig(ActiveTaskbarConfig(), true, false);
                }
                RenderPropertiesPopup();
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (propsDraggingWindow_) {
            propsDraggingWindow_ = false;
            ReleaseCapture();
        }
        if (propsDraggingSlider_ != PropControlId::None) {
            propsDraggingSlider_ = PropControlId::None;
            ReleaseCapture();
            if (propsActiveTab_ == 0) {
                config_.SaveToRegistry();
            } else {
                CommitTaskbarConfig(ActiveTaskbarConfig(), true, false);
            }
            RenderPropertiesPopup();
        }
        return 0;

    default:
        break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void MenuWindow::RefreshVolumeAudioLists() {
    volumeDevices_ = AudioController::EnumerateOutputDevices();
    if (volumeDevices_.size() > 5) volumeDevices_.resize(5);

    auto freshSessions = AudioController::EnumerateAppSessions();
    if (freshSessions.size() > 6) freshSessions.resize(6);
    // Preserve smooth displayVolume for existing sessions
    for (auto& ns : freshSessions) {
        for (const auto& old : volumeSessions_) {
            if (old.isSystemSounds == ns.isSystemSounds && old.pid == ns.pid) {
                ns.displayVolume = old.displayVolume;
                break;
            }
        }
    }
    volumeSessions_ = std::move(freshSessions);
}

float MenuWindow::ComputeVolumeTargetHeightDip() const {
    if (!volumeExpanded_) return kVolumeOsdCollapsedHeightDip;
    float drawerH = 14.0f; // top padding
    // Output device section
    drawerH += 26.0f; // "Output device" header
    const size_t devCount = std::max<size_t>(1, volumeDevices_.size());
    drawerH += static_cast<float>(devCount) * 36.0f + 10.0f;
    // Volume mixer section
    drawerH += 1.0f + 12.0f + 26.0f; // divider + gap + "Volume mixer" header
    if (volumeSessions_.empty()) {
        drawerH += 32.0f;
    } else {
        drawerH += static_cast<float>(volumeSessions_.size()) * 38.0f;
    }
    drawerH += 10.0f; // bottom gap above master divider
    return std::min(kVolumeOsdMaxHeightDip, drawerH + kVolumeOsdCollapsedHeightDip);
}

float MenuWindow::GetVolumeCornerRadiusDip(float hDip) const {
    const TaskbarConfig tb = ActiveTaskbarConfig();
    const float raw = tb.syncWithMenu ? config_.windowRadiusDip : tb.cornerRadiusDip;
    return std::clamp(raw, 0.0f, std::max(0.0f, hDip * 0.5f));
}

ID2D1Bitmap1* MenuWindow::GetOrCreateExeIconBitmap(const std::wstring& exePath) {
    if (exePath.empty() || !d2dCtx_) return nullptr;
    auto it = volumeAppIconCache_.find(exePath);
    if (it != volumeAppIconCache_.end()) {
        return it->second.Get();
    }

    SHFILEINFOW sfi{};
    if (!SHGetFileInfoW(exePath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) || !sfi.hIcon) {
        volumeAppIconCache_[exePath] = nullptr;
        return nullptr;
    }

    ICONINFO ii{};
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bmp;
    if (GetIconInfo(sfi.hIcon, &ii)) {
        BITMAP bm{};
        HBITMAP hBmp = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
        if (hBmp && GetObjectW(hBmp, sizeof(bm), &bm) > 0) {
            const int w = std::max(1, static_cast<int>(bm.bmWidth));
            const int h = std::max(1, ii.hbmColor ? static_cast<int>(bm.bmHeight) : static_cast<int>(bm.bmHeight / 2));
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = w;
            bi.bmiHeader.biHeight = -h;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;

            std::vector<uint8_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
            HDC memDc = CreateCompatibleDC(nullptr);
            if (memDc) {
                HBITMAP dib = CreateDIBSection(memDc, &bi, DIB_RGB_COLORS, nullptr, nullptr, 0);
                if (dib) {
                    HGDIOBJ oldObj = SelectObject(memDc, dib);
                    DrawIconEx(memDc, 0, 0, sfi.hIcon, w, h, 0, nullptr, DI_NORMAL);
                    GetDIBits(memDc, dib, 0, static_cast<UINT>(h), pixels.data(), &bi, DIB_RGB_COLORS);
                    SelectObject(memDc, oldObj);
                    DeleteObject(dib);

                    // Premultiply alpha for Direct2D
                    bool anyAlpha = false;
                    for (size_t p = 3; p < pixels.size(); p += 4) {
                        if (pixels[p] != 0) { anyAlpha = true; break; }
                    }
                    for (size_t p = 0; p < pixels.size(); p += 4) {
                        uint8_t a = anyAlpha ? pixels[p + 3] : 255;
                        pixels[p + 3] = a;
                        pixels[p + 0] = static_cast<uint8_t>((static_cast<uint32_t>(pixels[p + 0]) * a) / 255u);
                        pixels[p + 1] = static_cast<uint8_t>((static_cast<uint32_t>(pixels[p + 1]) * a) / 255u);
                        pixels[p + 2] = static_cast<uint8_t>((static_cast<uint32_t>(pixels[p + 2]) * a) / 255u);
                    }

                    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                        D2D1_BITMAP_OPTIONS_NONE,
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
                    d2dCtx_->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(h)),
                                          pixels.data(), static_cast<UINT32>(w * 4), &bp, bmp.GetAddressOf());
                }
                DeleteDC(memDc);
            }
        }
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
    }
    DestroyIcon(sfi.hIcon);

    ID2D1Bitmap1* rawPtr = bmp.Get();
    volumeAppIconCache_[exePath] = std::move(bmp);
    return rawPtr;
}

void MenuWindow::PositionVolumeWindow() {
    if (!volumeHwnd_) return;
    const int wPx = ToPx(kVolumeOsdWidthDip, volumeDpi_);
    const int hPx = ToPx(volumeCurHeightDip_, volumeDpi_);
    const int slidePx = ToPx(volumeSlideYDip_, volumeDpi_);
    const int x = volumeAnchorCenterXPx_ - wPx / 2;
    const int y = volumeAnchorBottomPx_ - hPx + slidePx;
    SetWindowPos(volumeHwnd_, HWND_TOPMOST, x, y, wPx, hPx, SWP_NOACTIVATE);
}

void MenuWindow::ToggleVolumeExpanded() {
    volumeExpanded_ = !volumeExpanded_;
    volumeLastActivitySec_ = NowSeconds();
    if (volumeExpanded_) {
        RefreshVolumeAudioLists();
    }
    volumeTargetHeightDip_ = ComputeVolumeTargetHeightDip();
    RenderVolumeOsd();
    StartAnimTimer();
}

void MenuWindow::ShowVolumeOsd(int stepDelta, bool toggleMute, float directScalar) {
    if (!volumeHwnd_) return;

    float level = volumeTargetLevel_;
    bool muted = volumeMuted_;
    if (!AudioController::AdjustMasterVolume(stepDelta, toggleMute, directScalar, level, muted)) {
        return;
    }

    const double now = NowSeconds();
    volumeTargetLevel_ = level;
    volumeMuted_ = muted;
    volumeLastActivitySec_ = now;

    if (volumePhase_ == AnimPhase::Hidden) {
        volumeDisplayLevel_ = level;
        volumeExpanded_ = false;
        volumeCurHeightDip_ = kVolumeOsdCollapsedHeightDip;
        volumeTargetHeightDip_ = kVolumeOsdCollapsedHeightDip;
        volumeExpandBlend_ = 0.0f;
        config_.LoadFromRegistry();
        ApplyWindowAttributes(volumeHwnd_);
    }

    // Anchor horizontally centered just above the taskbar on the cursor's monitor
    if (volumePhase_ == AnimPhase::Hidden || volumePhase_ == AnimPhase::Closing) {
        POINT pt{};
        GetCursorPos(&pt);
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hMon, &mi)) {
            const UINT monDpi = GetDpiForWindow(hwnd_ ? hwnd_ : volumeHwnd_);
            const int useDpi = (monDpi > 0) ? static_cast<int>(monDpi) : dpi_;
            if (useDpi != volumeDpi_) {
                volumeDpi_ = useDpi;
                const float volRad = GetVolumeCornerRadiusDip(volumeCurHeightDip_);
                InitSurface(volumeHwnd_, ToPx(kVolumeOsdWidthDip, volumeDpi_), ToPx(kVolumeOsdMaxHeightDip, volumeDpi_),
                            volRad, volumeSwapChain_, volumeCompTarget_, volumeCompVisual_, volumeEffectGroup_,
                            volumeSlot_, volumeTargetBitmap_);
            }
            const LONG workBottom = ComputeEffectiveWorkBottom(hMon, mi.rcWork);
            volumeAnchorCenterXPx_ = mi.rcMonitor.left + (mi.rcMonitor.right - mi.rcMonitor.left) / 2;
            volumeAnchorBottomPx_ = static_cast<int>(workBottom) - ToPx(14.0f, volumeDpi_);
        }

        volumePhase_ = AnimPhase::Opening;
        volumePhaseStart_ = now;
        volumeFade_ = 0.0f;
        volumeSlideYDip_ = 10.0f;
        const float volRad = GetVolumeCornerRadiusDip(volumeCurHeightDip_);
        SyncSlotGeometry(volumeSlot_.get(), volumeEffectGroup_.Get(),
                         kVolumeOsdWidthDip, volumeCurHeightDip_, volRad, 0.0f);
        if (dcompDevice_) dcompDevice_->Commit();
        PositionVolumeWindow();
        ShowWindow(volumeHwnd_, SW_SHOWNOACTIVATE);
    }

    RenderVolumeOsd();
    StartAnimTimer();
}

void MenuWindow::RenderVolumeOsd() {
    if (!d2dCtx_ || !volumeTargetBitmap_ || !volumeSwapChain_) return;

    const ThemePalette pal = GetPalette();
    const float w = kVolumeOsdWidthDip;
    const float h = volumeCurHeightDip_;
    const float globalAlpha = std::clamp(volumeFade_, 0.0f, 1.0f);
    const float effectiveWash = (config_.backdrop == BackdropStyle::Solid)
                                    ? 0.96f
                                    : std::max(pal.isLight ? 0.76f : 0.50f, config_.tintOpacity);
    const float winR = GetVolumeCornerRadiusDip(h);

    d2dCtx_->SetTarget(volumeTargetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(volumeDpi_), static_cast<float>(volumeDpi_));
    d2dCtx_->BeginDraw();

    d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, w, h), D2D1_ANTIALIAS_MODE_ALIASED);

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    d2dCtx_->CreateSolidColorBrush(Rgba(pal.bgR, pal.bgG, pal.bgB, effectiveWash * globalAlpha), &br);
    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), br.Get());

    if (config_.border != BorderStyle::None) {
        const float rimA = (config_.border == BorderStyle::Crisp) ? 0.22f : 0.11f;
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, rimA * globalAlpha));
        d2dCtx_->DrawRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.6f, 0.6f, w - 0.6f, h - 0.6f), std::max(0.0f, winR - 0.5f), std::max(0.0f, winR - 0.5f)),
            br.Get(), 1.0f);
    }

    auto drawFluentSpeaker = [&](float cx, float cy, float level, bool muted, float alpha, bool smallIcon = false) {
        wchar_t glyph = L'\uE995';
        if (muted || level <= 0.005f) glyph = L'\uE74F';
        else if (level <= 0.33f) glyph = L'\uE993';
        else if (level <= 0.66f) glyph = L'\uE994';
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, (muted ? 0.45f : 0.96f) * alpha));
        IDWriteTextFormat* fmt = smallIcon ? fluentIconSmallFont_.Get() : fluentIconFont_.Get();
        if (fmt) {
            d2dCtx_->DrawTextW(&glyph, 1, fmt, D2D1::RectF(cx - 12.0f, cy - 12.0f, cx + 12.0f, cy + 12.0f), br.Get());
        }
    };

    auto drawWin11Slider = [&](float left, float right, float cy, float level, bool muted, bool activeHover, bool dragging, float alpha) {
        const float trackW = std::max(1.0f, right - left);
        const float fillLvl = muted ? 0.0f : std::clamp(level, 0.0f, 1.0f);
        const float fillX = left + trackW * fillLvl;

        // Track (4px native Windows 11 rail)
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, (pal.isLight ? 0.18f : 0.22f) * alpha));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, cy - 2.0f, right, cy + 2.0f), 2.0f, 2.0f), br.Get());

        // Accent fill
        if (fillX > left + 1.0f) {
            br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.96f * alpha));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(left, cy - 2.0f, fillX, cy + 2.0f), 2.0f, 2.0f), br.Get());
        }

        // Native Windows 11 circular thumb (outer raised ring + inner accent dot)
        const float outerR = 9.0f;
        const float innerR = dragging ? 4.2f : (activeHover ? 6.0f : 5.0f);
        if (pal.isLight) {
            br->SetColor(Rgba(255, 255, 255, 0.98f * alpha));
        } else {
            br->SetColor(Rgba(69, 69, 74, 0.98f * alpha));
        }
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, cy), outerR, outerR), br.Get());
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, (pal.isLight ? 0.14f : 0.18f) * alpha));
        d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, cy), outerR, outerR), br.Get(), 0.9f);

        br->SetColor(muted ? Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.70f * alpha)
                           : Rgba(pal.accentR, pal.accentG, pal.accentB, 0.98f * alpha));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, cy), innerR, innerR), br.Get());
    };

    const float masterTop = h - kVolumeOsdCollapsedHeightDip;

    // 1. Expanded Output Device & Volume Mixer Drawer (matching Windows 11 flyout style)
    if (volumeExpandBlend_ > 0.02f && masterTop > 8.0f) {
        const float drawerA = globalAlpha * std::clamp(volumeExpandBlend_, 0.0f, 1.0f);
        d2dCtx_->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, w, masterTop), D2D1_ANTIALIAS_MODE_ALIASED);

        float y = 14.0f;
        br->SetColor(Rgba(pal.brightR, pal.brightG, pal.brightB, 0.98f * drawerA));
        if (heroTitleFont_) {
            d2dCtx_->DrawTextW(L"Output device", 13, heroTitleFont_.Get(),
                               D2D1::RectF(16.0f, y, w - 16.0f, y + 22.0f), br.Get());
        }
        y += 26.0f;

        if (volumeDevices_.empty()) {
            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.75f * drawerA));
            if (rowTitleFont_) {
                d2dCtx_->DrawTextW(L"No output devices", 17, rowTitleFont_.Get(),
                                   D2D1::RectF(16.0f, y, w - 16.0f, y + 32.0f), br.Get());
            }
            y += 36.0f;
        } else {
            for (size_t i = 0; i < volumeDevices_.size(); ++i) {
                const auto& dev = volumeDevices_[i];
                const D2D1_RECT_F rowR = D2D1::RectF(10.0f, y, w - 10.0f, y + 34.0f);
                const bool hov = (volumeHoverRow_ == static_cast<int>(i));
                if (dev.isDefault || hov) {
                    const float fillA = dev.isDefault ? (pal.isLight ? 0.65f : 0.08f) : (pal.isLight ? 0.40f : 0.05f);
                    br->SetColor(pal.isLight ? Rgba(255, 255, 255, fillA * drawerA)
                                             : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, fillA * drawerA));
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rowR, 6.0f, 6.0f), br.Get());
                }
                const float rCy = (rowR.top + rowR.bottom) * 0.5f;
                // Windows 11 left vertical accent pill on the active output device
                if (dev.isDefault) {
                    br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.98f * drawerA));
                    d2dCtx_->FillRoundedRectangle(
                        D2D1::RoundedRect(D2D1::RectF(rowR.left + 1.0f, rCy - 8.0f, rowR.left + 4.0f, rCy + 8.0f), 1.5f, 1.5f),
                        br.Get());
                }
                // Fluent device glyph (headset vs speaker)
                std::wstring lowerName = dev.name;
                for (auto& ch : lowerName) ch = static_cast<wchar_t>(std::towlower(ch));
                const bool isHeadset = (lowerName.find(L"headset") != std::wstring::npos ||
                                        lowerName.find(L"headphone") != std::wstring::npos ||
                                        lowerName.find(L"earphone") != std::wstring::npos ||
                                        lowerName.find(L"buds") != std::wstring::npos ||
                                        lowerName.find(L"airpods") != std::wstring::npos);
                const wchar_t devGlyph = isHeadset ? L'\uE95B' : L'\uE7F5';
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, (dev.isDefault ? 0.96f : 0.80f) * drawerA));
                if (fluentIconFont_) {
                    d2dCtx_->DrawTextW(&devGlyph, 1, fluentIconFont_.Get(),
                                       D2D1::RectF(rowR.left + 10.0f, rCy - 12.0f, rowR.left + 34.0f, rCy + 12.0f), br.Get());
                }
                br->SetColor(dev.isDefault ? Rgba(pal.brightR, pal.brightG, pal.brightB, drawerA)
                                           : Rgba(pal.textR, pal.textG, pal.textB, 0.88f * drawerA));
                if (rowTitleFont_) {
                    d2dCtx_->DrawTextW(dev.name.c_str(), static_cast<UINT32>(dev.name.size()), rowTitleFont_.Get(),
                                       D2D1::RectF(rowR.left + 40.0f, rowR.top, rowR.right - 10.0f, rowR.bottom), br.Get());
                }
                y += 36.0f;
            }
        }

        y += 10.0f;
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * drawerA));
        d2dCtx_->DrawLine(D2D1::Point2F(16.0f, y), D2D1::Point2F(w - 16.0f, y), br.Get(), 1.0f);
        y += 13.0f;

        // Volume mixer header + Settings gear button
        br->SetColor(Rgba(pal.brightR, pal.brightG, pal.brightB, 0.98f * drawerA));
        if (heroTitleFont_) {
            d2dCtx_->DrawTextW(L"Volume mixer", 12, heroTitleFont_.Get(),
                               D2D1::RectF(16.0f, y, w - 44.0f, y + 22.0f), br.Get());
        }
        const D2D1_RECT_F gearR = D2D1::RectF(w - 38.0f, y - 2.0f, w - 12.0f, y + 24.0f);
        if (volumeHoverRow_ == -4) {
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * drawerA));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(gearR, 6.0f, 6.0f), br.Get());
        }
        const wchar_t gearGlyph = L'\uE713';
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.86f * drawerA));
        if (fluentIconFont_) {
            d2dCtx_->DrawTextW(&gearGlyph, 1, fluentIconFont_.Get(), gearR, br.Get());
        }
        y += 26.0f;

        if (volumeSessions_.empty()) {
            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.72f * drawerA));
            if (rowTitleFont_) {
                d2dCtx_->DrawTextW(L"No active app audio", 19, rowTitleFont_.Get(),
                                   D2D1::RectF(16.0f, y, w - 16.0f, y + 28.0f), br.Get());
            }
        } else {
            for (size_t i = 0; i < volumeSessions_.size(); ++i) {
                const auto& s = volumeSessions_[i];
                const float rowTop = y;
                const float rowCy = rowTop + 19.0f;
                const bool hov = (volumeHoverRow_ == 100 + static_cast<int>(i));
                const bool drag = (volumeDragTarget_ == 100 + static_cast<int>(i));

                // Clean icon on left (app icon or Fluent display/system icon for System Sounds)
                ID2D1Bitmap1* appBmp = s.isSystemSounds ? nullptr : GetOrCreateExeIconBitmap(s.exePath);
                if (appBmp) {
                    const D2D1_RECT_F icoR = D2D1::RectF(16.0f, rowCy - 10.0f, 36.0f, rowCy + 10.0f);
                    d2dCtx_->DrawBitmap(appBmp, icoR, (s.muted ? 0.35f : 1.0f) * drawerA, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    const wchar_t sysGlyph = L'\uE7F4';
                    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, (s.muted ? 0.40f : 0.92f) * drawerA));
                    if (fluentIconFont_) {
                        d2dCtx_->DrawTextW(&sysGlyph, 1, fluentIconFont_.Get(),
                                           D2D1::RectF(14.0f, rowCy - 12.0f, 38.0f, rowCy + 12.0f), br.Get());
                    }
                }

                // Full-width native Windows 11 slider directly aligned with the icon
                drawWin11Slider(kVolumeTrackLeftDip, w - 20.0f, rowCy, s.displayVolume, s.muted, hov, drag, drawerA);
                y += 38.0f;
            }
        }

        d2dCtx_->PopAxisAlignedClip();

        // Subtle divider above master row
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.10f * drawerA));
        d2dCtx_->DrawLine(D2D1::Point2F(16.0f, masterTop), D2D1::Point2F(w - 16.0f, masterTop), br.Get(), 1.0f);
    }

    // 2. Master Volume Row (always anchored at bottom)
    const float cy = masterTop + kVolumeOsdCollapsedHeightDip * 0.5f;

    if (volumeHoverRow_ == -3) {
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f * globalAlpha));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(10.0f, masterTop + 8.0f, 40.0f, masterTop + 40.0f), 8.0f, 8.0f), br.Get());
    }
    drawFluentSpeaker(25.0f, cy, volumeDisplayLevel_, volumeMuted_, globalAlpha, false);

    // Native Windows 11 master slider
    drawWin11Slider(kVolumeTrackLeftDip, kVolumeTrackRightDip, cy, volumeDisplayLevel_, volumeMuted_,
                    volumeHovered_ && volumeHoverRow_ == -1, volumeDragTarget_ == 0, globalAlpha);

    // Percentage readout
    wchar_t pctBuf[16]{};
    const int pct = volumeMuted_ ? 0 : static_cast<int>(std::lround(std::clamp(volumeTargetLevel_, 0.0f, 1.0f) * 100.0f));
    swprintf_s(pctBuf, L"%d", pct);
    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, (volumeMuted_ ? 0.55f : 0.96f) * globalAlpha));
    if (rowCatFont_) {
        d2dCtx_->DrawTextW(pctBuf, static_cast<UINT32>(wcslen(pctBuf)), rowCatFont_.Get(),
                           D2D1::RectF(kVolumeTrackRightDip + 6.0f, masterTop, kVolumeExpandBtnLeftDip - 4.0f, h), br.Get());
    }

    // Expand / Mixer chevron button (Segoe Fluent Icons)
    const D2D1_RECT_F expR = D2D1::RectF(kVolumeExpandBtnLeftDip, masterTop + 9.0f, w - 10.0f, h - 9.0f);
    if (volumeHoverRow_ == -2 || volumeExpanded_) {
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, (volumeExpanded_ ? 0.12f : 0.08f) * globalAlpha));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(expR, 8.0f, 8.0f), br.Get());
    }
    const wchar_t chevGlyph = volumeExpanded_ ? L'\uE70D' : L'\uE70E';
    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.88f * globalAlpha));
    if (fluentIconSmallFont_) {
        d2dCtx_->DrawTextW(&chevGlyph, 1, fluentIconSmallFont_.Get(), expR, br.Get());
    }

    d2dCtx_->PopAxisAlignedClip();
    d2dCtx_->EndDraw();
    volumeSwapChain_->Present(0, 0);
}

LRESULT CALLBACK MenuWindow::VolumeWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    MenuWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MenuWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MenuWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleVolumeMessage(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT MenuWindow::HandleVolumeMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto hitTestRow = [&](float x, float y) -> int {
        const float masterTop = volumeCurHeightDip_ - kVolumeOsdCollapsedHeightDip;
        if (y >= masterTop) {
            if (x < 38.0f) return -3;
            if (x >= kVolumeExpandBtnLeftDip) return -2;
            return -1;
        }
        if (!volumeExpanded_) return -1;
        float curY = 40.0f; // 14 + 26
        if (volumeDevices_.empty()) {
            curY += 36.0f;
        } else {
            for (size_t i = 0; i < volumeDevices_.size(); ++i) {
                if (y >= curY && y < curY + 36.0f) return static_cast<int>(i);
                curY += 36.0f;
            }
        }
        curY += 10.0f + 13.0f;
        if (y >= curY - 2.0f && y < curY + 24.0f && x >= kVolumeOsdWidthDip - 40.0f) return -4;
        curY += 26.0f;
        for (size_t i = 0; i < volumeSessions_.size(); ++i) {
            if (y >= curY && y < curY + 38.0f) return 100 + static_cast<int>(i);
            curY += 38.0f;
        }
        return -1;
    };

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) return 0;
        break;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEACTIVATE:
        return volumeExpanded_ ? MA_ACTIVATE : MA_NOACTIVATE;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && volumeExpanded_ && volumePhase_ != AnimPhase::Hidden) {
            volumeExpanded_ = false;
            volumePhase_ = AnimPhase::Closing;
            volumePhaseStart_ = NowSeconds();
            StartAnimTimer();
        }
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE && volumePhase_ != AnimPhase::Hidden) {
            volumeExpanded_ = false;
            volumePhase_ = AnimPhase::Closing;
            volumePhaseStart_ = NowSeconds();
            StartAnimTimer();
            return 0;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        RenderVolumeOsd();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (delta == 0) return 0;
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &pt);
        const float x = ToDip(pt.x, volumeDpi_);
        const float y = ToDip(pt.y, volumeDpi_);
        const int row = hitTestRow(x, y);
        if (row >= 100 && static_cast<size_t>(row - 100) < volumeSessions_.size()) {
            auto& s = volumeSessions_[static_cast<size_t>(row - 100)];
            float nv = s.volume;
            bool nm = s.muted;
            if (AudioController::SetAppSessionVolume(s.pid, s.isSystemSounds, -1.0f, delta > 0 ? 1 : -1, false, nv, nm)) {
                s.volume = nv;
                s.muted = nm;
                volumeLastActivitySec_ = NowSeconds();
                RenderVolumeOsd();
                StartAnimTimer();
            }
        } else {
            ShowVolumeOsd(delta > 0 ? 1 : -1, false);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float x = ToDip(GET_X_LPARAM(lParam), volumeDpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), volumeDpi_);
        volumeLastActivitySec_ = NowSeconds();
        const int row = hitTestRow(x, y);
        const float masterTop = volumeCurHeightDip_ - kVolumeOsdCollapsedHeightDip;

        if (y >= masterTop) {
            if (row == -3) {
                ShowVolumeOsd(0, true);
            } else if (row == -2) {
                ToggleVolumeExpanded();
                if (volumeExpanded_) {
                    SetForegroundWindow(hwnd);
                }
            } else {
                volumeDragTarget_ = 0;
                SetCapture(hwnd);
                const float norm = (x - kVolumeTrackLeftDip) / (kVolumeTrackRightDip - kVolumeTrackLeftDip);
                ShowVolumeOsd(0, false, std::clamp(norm, 0.0f, 1.0f));
            }
            return 0;
        }

        if (row == -4) {
            ShellExecuteW(nullptr, L"open", L"ms-settings:apps-volume", nullptr, nullptr, SW_SHOWNORMAL);
            volumeExpanded_ = false;
            volumePhase_ = AnimPhase::Closing;
            volumePhaseStart_ = NowSeconds();
            StartAnimTimer();
            return 0;
        }

        if (row >= 0 && row < static_cast<int>(volumeDevices_.size())) {
            const std::wstring targetId = volumeDevices_[static_cast<size_t>(row)].id;
            if (AudioController::SetDefaultOutputDevice(targetId)) {
                RefreshVolumeAudioLists();
                float lv = volumeTargetLevel_;
                bool mu = volumeMuted_;
                if (AudioController::AdjustMasterVolume(0, false, -1.0f, lv, mu)) {
                    volumeTargetLevel_ = lv;
                    volumeMuted_ = mu;
                }
                volumeTargetHeightDip_ = ComputeVolumeTargetHeightDip();
                RenderVolumeOsd();
                StartAnimTimer();
            }
            return 0;
        }

        if (row >= 100 && static_cast<size_t>(row - 100) < volumeSessions_.size()) {
            const size_t idx = static_cast<size_t>(row - 100);
            auto& s = volumeSessions_[idx];
            if (x < 38.0f) {
                float nv = s.volume;
                bool nm = s.muted;
                if (AudioController::SetAppSessionVolume(s.pid, s.isSystemSounds, -1.0f, 0, true, nv, nm)) {
                    s.volume = nv;
                    s.muted = nm;
                    RenderVolumeOsd();
                }
            } else {
                volumeDragTarget_ = row;
                SetCapture(hwnd);
                const float sTrackR = kVolumeOsdWidthDip - 16.0f;
                const float norm = std::clamp((x - kVolumeTrackLeftDip) / (sTrackR - kVolumeTrackLeftDip), 0.0f, 1.0f);
                float nv = s.volume;
                bool nm = s.muted;
                if (AudioController::SetAppSessionVolume(s.pid, s.isSystemSounds, norm, 0, false, nv, nm)) {
                    s.volume = nv;
                    s.muted = nm;
                    RenderVolumeOsd();
                    StartAnimTimer();
                }
            }
            return 0;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (!volumeHovered_) {
            volumeHovered_ = true;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
        }
        const float x = ToDip(GET_X_LPARAM(lParam), volumeDpi_);
        const float y = ToDip(GET_Y_LPARAM(lParam), volumeDpi_);
        volumeLastActivitySec_ = NowSeconds();

        if (volumeDragTarget_ == 0) {
            const float norm = (x - kVolumeTrackLeftDip) / (kVolumeTrackRightDip - kVolumeTrackLeftDip);
            ShowVolumeOsd(0, false, std::clamp(norm, 0.0f, 1.0f));
            return 0;
        }
        if (volumeDragTarget_ >= 100 && static_cast<size_t>(volumeDragTarget_ - 100) < volumeSessions_.size()) {
            auto& s = volumeSessions_[static_cast<size_t>(volumeDragTarget_ - 100)];
            const float sTrackR = kVolumeOsdWidthDip - 16.0f;
            const float norm = std::clamp((x - kVolumeTrackLeftDip) / (sTrackR - kVolumeTrackLeftDip), 0.0f, 1.0f);
            float nv = s.volume;
            bool nm = s.muted;
            if (AudioController::SetAppSessionVolume(s.pid, s.isSystemSounds, norm, 0, false, nv, nm)) {
                s.volume = nv;
                s.muted = nm;
                RenderVolumeOsd();
                StartAnimTimer();
            }
            return 0;
        }

        const int newHover = hitTestRow(x, y);
        if (newHover != volumeHoverRow_) {
            volumeHoverRow_ = newHover;
            RenderVolumeOsd();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        volumeHovered_ = false;
        volumeHoverRow_ = -1;
        volumeLastActivitySec_ = NowSeconds();
        RenderVolumeOsd();
        return 0;
    case WM_LBUTTONUP:
        if (volumeDragTarget_ >= 0) {
            volumeDragTarget_ = -1;
            ReleaseCapture();
            volumeLastActivitySec_ = NowSeconds();
        }
        return 0;
    case WM_CAPTURECHANGED:
        volumeDragTarget_ = -1;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace nsm
