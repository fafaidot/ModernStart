#include "shell/WidgetWindow.h"
#include "common/SquircleGeometry.h"

#include "common/Protocol.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nsm {

namespace {

constexpr wchar_t kWidgetWindowClass[] = L"ModernStartDesktopWidgetWnd";
constexpr UINT_PTR kWidgetAnimTimerId = 401;
constexpr UINT_PTR kWidgetZOrderTimerId = 402;
constexpr float kMinPadX = 20.0f;
constexpr float kMinPadY = 16.0f;
constexpr float kTilePadX = 11.0f;
constexpr float kTilePadY = 10.0f;
constexpr float kPillPadX = 14.0f;
constexpr float kPillPadY = 12.0f;

constexpr UINT kCmdWidgetSettings = 101;
constexpr UINT kCmdLockPosition = 102;
constexpr UINT kCmdCenterOrReset = 103;
constexpr UINT kCmdHideWidget = 104;

// Find the desktop SHELLDLL_DefView parent (Progman or WorkerW) to stay visible above wallpaper on Win+D.
HWND FindDesktopViewHost() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr)) {
        return progman;
    }
    HWND found = nullptr;
    EnumWindows(
        [](HWND top, LPARAM lp) -> BOOL {
            if (FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr)) {
                *reinterpret_cast<HWND*>(lp) = top;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found ? found : progman;
}

// High-quality bicubic downscale (or exact copy) of a premultiplied BGRA icon to targetPx x targetPx.
bool DownscaleIconWic(IWICImagingFactory* wic, const IconBitmapData& src, int targetPx, std::vector<uint8_t>& outBgra) {
    if (!wic || !src.valid || src.width <= 0 || src.height <= 0 || targetPx <= 0) {
        return false;
    }
    const size_t expectedSrcBytes = static_cast<size_t>(src.width) * static_cast<size_t>(src.height) * 4;
    if (src.bgraPremul.size() < expectedSrcBytes) {
        return false;
    }

    if (src.width == targetPx && src.height == targetPx) {
        outBgra = src.bgraPremul;
        return true;
    }

    Microsoft::WRL::ComPtr<IWICBitmap> srcBmp;
    HRESULT hr = wic->CreateBitmapFromMemory(
        static_cast<UINT>(src.width),
        static_cast<UINT>(src.height),
        GUID_WICPixelFormat32bppPBGRA,
        static_cast<UINT>(src.width * 4),
        static_cast<UINT>(expectedSrcBytes),
        const_cast<BYTE*>(src.bgraPremul.data()),
        srcBmp.GetAddressOf());
    if (FAILED(hr) || !srcBmp) {
        return false;
    }

    const double scale = std::min(
        static_cast<double>(targetPx) / static_cast<double>(src.width),
        static_cast<double>(targetPx) / static_cast<double>(src.height));
    const UINT dstW = std::max(1U, static_cast<UINT>(std::lround(static_cast<double>(src.width) * scale)));
    const UINT dstH = std::max(1U, static_cast<UINT>(std::lround(static_cast<double>(src.height) * scale)));

    Microsoft::WRL::ComPtr<IWICBitmapScaler> scaler;
    hr = wic->CreateBitmapScaler(scaler.GetAddressOf());
    if (FAILED(hr) || !scaler) {
        return false;
    }
    hr = scaler->Initialize(srcBmp.Get(), dstW, dstH, WICBitmapInterpolationModeHighQualityCubic);
    if (FAILED(hr)) {
        return false;
    }

    std::vector<uint8_t> scaled(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4);
    hr = scaler->CopyPixels(nullptr, dstW * 4, static_cast<UINT>(scaled.size()), scaled.data());
    if (FAILED(hr)) {
        return false;
    }

    // Clamp premultiplied channels <= alpha to eliminate any bicubic ringing on transparent edges.
    for (size_t i = 0; i < scaled.size(); i += 4) {
        const uint8_t a = scaled[i + 3];
        if (scaled[i + 0] > a) scaled[i + 0] = a;
        if (scaled[i + 1] > a) scaled[i + 1] = a;
        if (scaled[i + 2] > a) scaled[i + 2] = a;
    }

    if (static_cast<int>(dstW) == targetPx && static_cast<int>(dstH) == targetPx) {
        outBgra = std::move(scaled);
        return true;
    }

    outBgra.assign(static_cast<size_t>(targetPx) * static_cast<size_t>(targetPx) * 4, 0);
    const UINT offX = (static_cast<UINT>(targetPx) - dstW) / 2;
    const UINT offY = (static_cast<UINT>(targetPx) - dstH) / 2;
    for (UINT row = 0; row < dstH; ++row) {
        std::memcpy(
            &outBgra[(static_cast<size_t>(offY + row) * static_cast<size_t>(targetPx) + offX) * 4],
            &scaled[static_cast<size_t>(row) * dstW * 4],
            static_cast<size_t>(dstW) * 4);
    }
    return true;
}

} // namespace

WidgetWindow::WidgetWindow() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreqInv_ = (freq.QuadPart > 0) ? (1.0 / static_cast<double>(freq.QuadPart)) : 0.0;
}

WidgetWindow::~WidgetWindow() {
    Destroy();
}

int WidgetWindow::ToPx(float dip) const noexcept {
    return static_cast<int>(std::lround(dip * static_cast<float>(dpi_) / 96.0f));
}

float WidgetWindow::ToDip(int px) const noexcept {
    return static_cast<float>(px) * 96.0f / static_cast<float>(dpi_);
}

void WidgetWindow::EnsureLabelFormat() {
    if (!dwriteFactory_) return;
    if (labelFmt_ && std::abs(labelFmtSizeDip_ - config_.labelSizeDip) <= 0.05f) {
        return;
    }
    labelFmt_.Reset();
    labelFmtSizeDip_ = config_.labelSizeDip;

    dwriteFactory_->CreateTextFormat(
        L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, config_.labelSizeDip, L"", labelFmt_.GetAddressOf());
    if (!labelFmt_) {
        dwriteFactory_->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, config_.labelSizeDip, L"", labelFmt_.GetAddressOf());
    }
    if (labelFmt_) {
        labelFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        labelFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        labelFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        Microsoft::WRL::ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(labelFmt_.Get(), ellipsis.GetAddressOf()))) {
            labelFmt_->SetTrimming(&trim, ellipsis.Get());
        }
    }
}

bool WidgetWindow::InitD2D() {
    if (!d2dFactory_) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2dFactory_.GetAddressOf()))) {
            return false;
        }
    }
    if (!dwriteFactory_) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
            return false;
        }
    }
    if (!wicFactory_) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(wicFactory_.GetAddressOf()));
    }
    EnsureLabelFormat();
    if (!dcTarget_ && d2dFactory_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi_), static_cast<float>(dpi_),
            D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) {
            return false;
        }
        dcTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    return dcTarget_ != nullptr;
}

bool WidgetWindow::EnsureBackBuffer(int wPx, int hPx) {
    if (wPx < 1) wPx = 1;
    if (hPx < 1) hPx = 1;
    if (memDc_ && dibBmp_ && bufWidthPx_ == wPx && bufHeightPx_ == hPx) {
        return true;
    }
    ReleaseBackBuffer();

    HDC screenDc = GetDC(nullptr);
    memDc_ = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);
    if (!memDc_) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = wPx;
    bmi.bmiHeader.biHeight = -hPx; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    dibBmp_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
    if (!dibBmp_) {
        ReleaseBackBuffer();
        return false;
    }
    oldBmp_ = static_cast<HBITMAP>(SelectObject(memDc_, dibBmp_));
    bufWidthPx_ = wPx;
    bufHeightPx_ = hPx;
    return true;
}

void WidgetWindow::ReleaseBackBuffer() {
    if (memDc_) {
        if (oldBmp_) {
            SelectObject(memDc_, oldBmp_);
            oldBmp_ = nullptr;
        }
        if (dibBmp_) {
            DeleteObject(dibBmp_);
            dibBmp_ = nullptr;
        }
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    dibBits_ = nullptr;
    bufWidthPx_ = 0;
    bufHeightPx_ = 0;
}

void WidgetWindow::DestroyDetachedTiles() {
    for (auto& tile : detachedTiles_) {
        if (tile.hwnd) {
            DestroyWindow(tile.hwnd);
            tile.hwnd = nullptr;
        }
    }
    detachedTiles_.clear();
    hoveredDetachedIndex_ = -1;
    dragTileIndex_ = -1;
}

bool WidgetWindow::Create(HINSTANCE hInstance, AppIndexer* indexer, int barIdx) {
    hInstance_ = hInstance;
    indexer_ = indexer;
    barIdx_ = std::max(0, barIdx);
    WidgetConfig globalCfg;
    globalCfg.LoadFromRegistry();
    globalEnabled_ = globalCfg.enabled;
    snapToGrid_ = globalCfg.snapToGrid;
    gridSizeDip_ = globalCfg.gridSizeDip;
    squircle_ = globalCfg.squircle;
    config_.LoadFromRegistry(barIdx_);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &WidgetWindow::WndProc;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kWidgetWindowClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kWidgetWindowClass,
        L"ModernStart Desktop Apps Widget",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr, nullptr, hInstance_, this);
    if (!hwnd_) return false;

    const UINT d = GetDpiForWindow(hwnd_);
    dpi_ = (d > 0) ? static_cast<int>(d) : 96;

    if (!InitD2D()) {
        Destroy();
        return false;
    }

    SetTimer(hwnd_, kWidgetZOrderTimerId, 1000, nullptr);
    RefreshItems(false);
    return true;
}

void WidgetWindow::Destroy() {
    DestroyDetachedTiles();
    if (hwnd_) {
        KillTimer(hwnd_, kWidgetAnimTimerId);
        KillTimer(hwnd_, kWidgetZOrderTimerId);
        animTimerActive_ = false;
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    iconCache_.clear();
    ReleaseBackBuffer();
    dcTarget_.Reset();
    labelFmt_.Reset();
    labelFmtSizeDip_ = 0.0f;
    wicFactory_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();
}

void WidgetWindow::ReloadConfig() {
    WidgetConfig globalCfg;
    globalCfg.LoadFromRegistry();
    globalEnabled_ = globalCfg.enabled;
    snapToGrid_ = globalCfg.snapToGrid;
    gridSizeDip_ = globalCfg.gridSizeDip;
    squircle_ = globalCfg.squircle;
    config_.LoadFromRegistry(barIdx_);
    EnsureLabelFormat();
    RefreshItems(true);
}

void WidgetWindow::RefreshItems(bool clearIconCache) {
    if (clearIconCache) {
        iconCache_.clear();
    }
    items_.clear();
    if (indexer_ && globalEnabled_ && config_.enabled) {
        const std::wstring appsSubkey = AppBarConfig::AppsSubkeyName(barIdx_);
        items_ = indexer_->GetAppsByRegistrySubkey(appsSubkey.c_str(), 12);
        if (items_.empty() && barIdx_ == 0) {
            // Sensible default for Bar 1: mirror the first 5 pinned/frequent apps until customized
            items_ = indexer_->GetPinnedOrFrequentApps(5);
        }
    }
    hoverT_.assign(items_.size(), 0.0f);
    if (hoveredIndex_ >= static_cast<int>(items_.size())) {
        hoveredIndex_ = -1;
    }
    if (hoveredDetachedIndex_ >= static_cast<int>(items_.size())) {
        hoveredDetachedIndex_ = -1;
    }
    UpdateWindowLayoutAndRender();
}

bool WidgetWindow::IsOurWidgetHwnd(HWND h) const noexcept {
    if (!h) return false;
    if (h == hwnd_) return true;
    for (const auto& tile : detachedTiles_) {
        if (tile.hwnd == h) return true;
    }
    return false;
}

int WidgetWindow::FindDetachedTileByHwnd(HWND h) const noexcept {
    for (size_t i = 0; i < detachedTiles_.size(); ++i) {
        if (detachedTiles_[i].hwnd == h) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void WidgetWindow::ApplyWindowPosChangingZOrder(HWND hwnd, WINDOWPOS* wp) const {
    if (!wp) return;
    wp->flags |= SWP_NOACTIVATE;
    if (wp->flags & SWP_NOZORDER) return;

    HWND deskHost = FindDesktopViewHost();
    if (!deskHost) {
        wp->hwndInsertAfter = HWND_BOTTOM;
        return;
    }

    // Walk upward from desktop host skipping our own widget windows to find the lowest normal app window.
    bool alreadyInBlock = false;
    HWND cur = GetWindow(deskHost, GW_HWNDPREV);
    while (cur && IsOurWidgetHwnd(cur)) {
        if (cur == hwnd) {
            alreadyInBlock = true;
        }
        cur = GetWindow(cur, GW_HWNDPREV);
    }

    if (alreadyInBlock) {
        wp->flags |= SWP_NOZORDER;
    } else {
        wp->hwndInsertAfter = cur ? cur : HWND_TOP;
    }
}

void WidgetWindow::ApplyDesktopZOrder() {
    std::vector<HWND> visibleHwnds;
    if (config_.separateMode) {
        for (const auto& tile : detachedTiles_) {
            if (tile.hwnd && IsWindowVisible(tile.hwnd)) {
                visibleHwnds.push_back(tile.hwnd);
            }
        }
    } else if (hwnd_ && IsWindowVisible(hwnd_)) {
        visibleHwnds.push_back(hwnd_);
    }

    if (visibleHwnds.empty()) return;

    HWND deskHost = FindDesktopViewHost();
    if (!deskHost) {
        for (HWND h : visibleHwnds) {
            SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
        }
        return;
    }

    // Check whether all visible widget windows are already sitting contiguously right above deskHost.
    size_t matchedCount = 0;
    HWND cur = GetWindow(deskHost, GW_HWNDPREV);
    while (cur && IsOurWidgetHwnd(cur)) {
        if (IsWindowVisible(cur)) {
            ++matchedCount;
        }
        cur = GetWindow(cur, GW_HWNDPREV);
    }
    if (matchedCount == visibleHwnds.size()) {
        return;
    }

    // Place all visible widget windows immediately below `cur` (the lowest normal app window) and above deskHost.
    HWND insertAfter = cur ? cur : HWND_TOP;
    for (HWND h : visibleHwnds) {
        SetWindowPos(h, insertAfter, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
        insertAfter = h;
    }
}

WidgetWindow::PaddingMetrics WidgetWindow::ComputePaddingMetrics(bool grouped) const {
    PaddingMetrics pm{};
    const float icoSz = config_.iconSizeDip;
    const float baseHalf = icoSz * 0.5f;
    const float maxScale = config_.hoverScale;
    const float liftDelta = (maxScale > 1.001f) ? (maxScale - 1.0f) : 0.0f;
    const float hoverHalfGrow = baseHalf * liftDelta;
    const float maxLiftY = liftDelta * 24.0f;

    pm.labelAreaH = config_.showLabels ? (config_.labelSizeDip + 10.0f) : 0.0f;

    if (grouped && config_.backdropStyle == WidgetBackdropStyle::Tiles) {
        // Prevent adjacent tile cards from overlapping when spacing is small.
        pm.tilePadX = std::min(kTilePadX, std::max(4.0f, (config_.iconSpacingDip - 4.0f) * 0.5f));
        pm.tilePadY = std::min(kTilePadY, std::max(4.0f, (config_.iconSpacingDip - 4.0f) * 0.5f));
    } else {
        pm.tilePadX = kTilePadX;
        pm.tilePadY = kTilePadY;
    }

    float shadowPadX = 0.0f;
    float shadowPadTop = 0.0f;
    float shadowPadBottom = 0.0f;
    if (config_.shadowStyle != WidgetShadowStyle::None && config_.shadowOpacity > 0.001f) {
        const float s = config_.shadowSoftness;
        const bool hasGround = (config_.shadowStyle == WidgetShadowStyle::Ground ||
                                config_.shadowStyle == WidgetShadowStyle::Both);
        const bool hasAmbient = (config_.shadowStyle == WidgetShadowStyle::Ambient ||
                                 config_.shadowStyle == WidgetShadowStyle::Both);
        if (hasGround) {
            const float gndRx = baseHalf * config_.shadowWidth * (0.85f + s * 0.35f) * (1.0f + liftDelta * 0.45f);
            const float gndRy = std::max(3.5f, baseHalf * (0.14f + s * 0.18f)) * (1.0f + liftDelta * 0.25f);
            shadowPadX = std::max(shadowPadX, std::max(0.0f, gndRx - baseHalf));
            shadowPadBottom = std::max(shadowPadBottom, config_.shadowOffsetY + gndRy);
        }
        if (hasAmbient) {
            const float ambR = (baseHalf * maxScale) * (0.85f + config_.shadowWidth * 0.30f) * (0.90f + s * 0.35f);
            shadowPadX = std::max(shadowPadX, std::max(0.0f, ambR - baseHalf));
            shadowPadTop = std::max(shadowPadTop, std::max(0.0f, ambR - baseHalf - config_.shadowOffsetY * 0.6f + maxLiftY * 0.4f));
            shadowPadBottom = std::max(shadowPadBottom, std::max(0.0f, config_.shadowOffsetY * 0.6f + ambR - baseHalf));
        }
    }

    const float backdropExtraX = (config_.backdropStyle == WidgetBackdropStyle::Pill && grouped)
                                     ? (kPillPadX + 6.0f)
                                     : ((config_.backdropStyle != WidgetBackdropStyle::None) ? (pm.tilePadX + 6.0f) : 0.0f);
    const float backdropExtraY = (config_.backdropStyle == WidgetBackdropStyle::Pill && grouped)
                                     ? (kPillPadY + 6.0f)
                                     : ((config_.backdropStyle != WidgetBackdropStyle::None) ? (pm.tilePadY + 6.0f) : 0.0f);

    // Extra width if labels are wider than icon in detached mode or single-column mode
    float labelOverhangX = 0.0f;
    if (config_.showLabels) {
        const float maxLblHalf = (icoSz + std::max(config_.iconSpacingDip * 0.85f, 24.0f)) * 0.5f;
        labelOverhangX = std::max(0.0f, maxLblHalf - baseHalf) + 4.0f;
    }

    const float padX = std::max({kMinPadX, hoverHalfGrow + 8.0f, shadowPadX + 6.0f, backdropExtraX, labelOverhangX});
    pm.left = padX;
    pm.right = padX;
    pm.top = std::max({kMinPadY, hoverHalfGrow + maxLiftY + 8.0f, shadowPadTop + 6.0f, backdropExtraY});
    const float bottomBeyondCell = std::max(0.0f, shadowPadBottom + 6.0f - pm.labelAreaH);
    pm.bottom = std::max({kMinPadY, hoverHalfGrow + 8.0f, bottomBeyondCell, backdropExtraY});
    return pm;
}

void WidgetWindow::UpdateWindowLayoutAndRender() {
    if (!hwnd_) return;

    const bool shouldShow = globalEnabled_ && config_.enabled && !items_.empty();
    if (!shouldShow) {
        DestroyDetachedTiles();
        if (IsWindowVisible(hwnd_)) {
            ShowWindow(hwnd_, SW_HIDE);
        }
        return;
    }

    EnsureLabelFormat();

    if (config_.separateMode) {
        UpdateDetachedLayoutAndRender();
        return;
    }

    // Grouped mode: destroy any detached tiles first
    DestroyDetachedTiles();

    lastPad_ = ComputePaddingMetrics(true);

    const int n = static_cast<int>(items_.size());
    const float icoSz = config_.iconSizeDip;
    const float gap = config_.iconSpacingDip;
    const float cellH = icoSz + lastPad_.labelAreaH;

    int cols = n;
    int rows = 1;
    if (config_.layout == WidgetLayout::Vertical) {
        cols = 1;
        rows = n;
    } else if (config_.layout == WidgetLayout::Grid) {
        cols = std::min(n, std::clamp(config_.gridColumns, 2, 6));
        rows = (n + cols - 1) / cols;
    }

    const float contentW = static_cast<float>(cols) * icoSz + static_cast<float>(std::max(0, cols - 1)) * gap;
    const float contentH = static_cast<float>(rows) * cellH + static_cast<float>(std::max(0, rows - 1)) * gap;

    winWidthDip_ = contentW + lastPad_.left + lastPad_.right;
    winHeightDip_ = contentH + lastPad_.top + lastPad_.bottom;

    itemRects_.resize(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const int c = (cols > 0) ? (i % cols) : 0;
        const int r = (cols > 0) ? (i / cols) : 0;
        const float ix = lastPad_.left + static_cast<float>(c) * (icoSz + gap);
        const float iy = lastPad_.top + static_cast<float>(r) * (cellH + gap);
        itemRects_[static_cast<size_t>(i)] = D2D1::RectF(ix, iy, ix + icoSz, iy + icoSz);
    }

    const int wPx = ToPx(winWidthDip_);
    const int hPx = ToPx(winHeightDip_);

    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
    const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));

    const int centerX = mi.rcWork.left + static_cast<int>(std::lround(workW * config_.posXPct));
    const int centerY = mi.rcWork.top + static_cast<int>(std::lround(workH * config_.posYPct));
    const int xPx = std::clamp(centerX - wPx / 2, static_cast<int>(mi.rcWork.left),
                               std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - wPx));
    const int yPx = std::clamp(centerY - hPx / 2, static_cast<int>(mi.rcWork.top),
                               std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - hPx));

    SetWindowPos(hwnd_, HWND_BOTTOM, xPx, yPx, wPx, hPx, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
    RenderLayered();
    ApplyDesktopZOrder();
}

void WidgetWindow::UpdateDetachedLayoutAndRender() {
    if (IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_HIDE);
    }

    lastPad_ = ComputePaddingMetrics(false);

    const int n = static_cast<int>(items_.size());
    const float icoSz = config_.iconSizeDip;
    const float gap = config_.iconSpacingDip;
    const float cellH = icoSz + lastPad_.labelAreaH;

    // Compute virtual grouped slots so newly detached icons stay right where they were until dragged.
    int cols = n;
    int rows = 1;
    if (config_.layout == WidgetLayout::Vertical) {
        cols = 1;
        rows = n;
    } else if (config_.layout == WidgetLayout::Grid) {
        cols = std::min(n, std::clamp(config_.gridColumns, 2, 6));
        rows = (n + cols - 1) / cols;
    }
    const float groupW = static_cast<float>(cols) * icoSz + static_cast<float>(std::max(0, cols - 1)) * gap;
    const float groupH = static_cast<float>(rows) * cellH + static_cast<float>(std::max(0, rows - 1)) * gap;

    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
    const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
    const float groupCenterXPx = static_cast<float>(mi.rcWork.left) + static_cast<float>(workW) * config_.posXPct;
    const float groupCenterYPx = static_cast<float>(mi.rcWork.top) + static_cast<float>(workH) * config_.posYPct;
    const float groupLeftPx = groupCenterXPx - static_cast<float>(ToPx(groupW)) * 0.5f;
    const float groupTopPx = groupCenterYPx - static_cast<float>(ToPx(groupH)) * 0.5f;

    // Adjust detachedTiles_ count while reusing existing HWNDs
    while (detachedTiles_.size() > items_.size()) {
        if (detachedTiles_.back().hwnd) {
            DestroyWindow(detachedTiles_.back().hwnd);
        }
        detachedTiles_.pop_back();
    }
    while (detachedTiles_.size() < items_.size()) {
        DetachedTile tile{};
        tile.hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            kWidgetWindowClass,
            L"ModernStart Desktop App Tile",
            WS_POPUP,
            0, 0, 10, 10,
            nullptr, nullptr, hInstance_, this);
        detachedTiles_.push_back(tile);
    }

    HKEY hPosKey = nullptr;
    const std::wstring posSubkey = AppBarConfig::DetachedPosSubkeyPath(barIdx_);
    const bool hasPosKey = (RegOpenKeyExW(HKEY_CURRENT_USER, posSubkey.c_str(), 0, KEY_READ, &hPosKey) == ERROR_SUCCESS);

    const float tileW = icoSz + lastPad_.left + lastPad_.right;
    const float tileH = cellH + lastPad_.top + lastPad_.bottom;
    const int wPx = ToPx(tileW);
    const int hPx = ToPx(tileH);

    for (size_t i = 0; i < items_.size(); ++i) {
        DetachedTile& tile = detachedTiles_[i];
        tile.itemIndex = i;
        tile.widthDip = tileW;
        tile.heightDip = tileH;
        tile.iconRect = D2D1::RectF(lastPad_.left, lastPad_.top, lastPad_.left + icoSz, lastPad_.top + icoSz);

        bool loadedSaved = false;
        if (hasPosKey && !items_[i].title.empty()) {
            DWORD packed = 0;
            DWORD sz = sizeof(packed);
            if (RegQueryValueExW(hPosKey, items_[i].title.c_str(), nullptr, nullptr,
                                 reinterpret_cast<LPBYTE>(&packed), &sz) == ERROR_SUCCESS) {
                const DWORD x1000 = (packed >> 16) & 0xFFFFUL;
                const DWORD y1000 = packed & 0xFFFFUL;
                tile.posXPct = std::clamp(static_cast<float>(x1000) / 1000.0f, 0.02f, 0.98f);
                tile.posYPct = std::clamp(static_cast<float>(y1000) / 1000.0f, 0.02f, 0.98f);
                loadedSaved = true;
            }
        }

        if (!loadedSaved) {
            const int idx = static_cast<int>(i);
            const int c = (cols > 0) ? (idx % cols) : 0;
            const int r = (cols > 0) ? (idx / cols) : 0;
            const float slotCxPx = groupLeftPx + static_cast<float>(ToPx(static_cast<float>(c) * (icoSz + gap) + icoSz * 0.5f));
            const float slotCyPx = groupTopPx + static_cast<float>(ToPx(static_cast<float>(r) * (cellH + gap) + cellH * 0.5f));
            tile.posXPct = std::clamp((slotCxPx - static_cast<float>(mi.rcWork.left)) / static_cast<float>(workW), 0.02f, 0.98f);
            tile.posYPct = std::clamp((slotCyPx - static_cast<float>(mi.rcWork.top)) / static_cast<float>(workH), 0.02f, 0.98f);
        }

        if (tile.hwnd) {
            const int cx = mi.rcWork.left + static_cast<int>(std::lround(workW * tile.posXPct));
            const int cy = mi.rcWork.top + static_cast<int>(std::lround(workH * tile.posYPct));
            const int xPx = std::clamp(cx - wPx / 2, static_cast<int>(mi.rcWork.left),
                                       std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - wPx));
            const int yPx = std::clamp(cy - hPx / 2, static_cast<int>(mi.rcWork.top),
                                       std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - hPx));
            SetWindowPos(tile.hwnd, HWND_BOTTOM, xPx, yPx, wPx, hPx, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
            RenderDetachedTile(i);
        }
    }

    if (hasPosKey) {
        RegCloseKey(hPosKey);
    }

    ApplyDesktopZOrder();
}

void WidgetWindow::SaveDetachedTilePosition(size_t tileIdx) const {
    if (tileIdx >= detachedTiles_.size()) return;
    const DetachedTile& tile = detachedTiles_[tileIdx];
    if (tile.itemIndex >= items_.size() || items_[tile.itemIndex].title.empty()) return;

    HKEY hKey = nullptr;
    const std::wstring posSubkey = AppBarConfig::DetachedPosSubkeyPath(barIdx_);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, posSubkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return;
    }
    const DWORD x1000 = static_cast<DWORD>(std::clamp(static_cast<int>(std::lround(tile.posXPct * 1000.0f)), 20, 980));
    const DWORD y1000 = static_cast<DWORD>(std::clamp(static_cast<int>(std::lround(tile.posYPct * 1000.0f)), 20, 980));
    const DWORD packed = (x1000 << 16) | (y1000 & 0xFFFFUL);
    RegSetValueExW(hKey, items_[tile.itemIndex].title.c_str(), 0, REG_DWORD,
                   reinterpret_cast<const BYTE*>(&packed), sizeof(packed));
    RegCloseKey(hKey);
}

ID2D1Bitmap* WidgetWindow::GetIconBitmap(uint32_t entryId, int targetPx, int& outBmpPx) {
    outBmpPx = 0;
    if (!dcTarget_ || !indexer_) return nullptr;

    const int clampedPx = std::clamp(targetPx, 16, 512);
    const IconCacheKey key{entryId, clampedPx};

    IconBitmapData data;
    bool gotHiRes = false;

    auto it = iconCache_.find(key);
    if (it != iconCache_.end()) {
        if (it->second.isHiRes) {
            outBmpPx = it->second.pixelSize;
            return it->second.bitmap.Get();
        }
        // Upgrade from temporary standard-res fallback as soon as hi-res is ready.
        if (!indexer_->GetOrRequestHiResIcon(entryId, data) || !data.valid || data.width <= 0 || data.height <= 0) {
            outBmpPx = it->second.pixelSize;
            return it->second.bitmap.Get();
        }
        gotHiRes = true;
    } else {
        gotHiRes = indexer_->GetOrRequestHiResIcon(entryId, data);
        if (!gotHiRes || !data.valid || data.width <= 0 || data.height <= 0) {
            gotHiRes = false;
            if (!indexer_->GetOrRequestIcon(entryId, data) || !data.valid || data.width <= 0 || data.height <= 0) {
                return nullptr;
            }
        }
    }

    int bmpW = data.width;
    int bmpH = data.height;
    const uint8_t* pixels = data.bgraPremul.data();
    std::vector<uint8_t> scaledBgra;
    if (wicFactory_ && DownscaleIconWic(wicFactory_.Get(), data, clampedPx, scaledBgra)) {
        bmpW = clampedPx;
        bmpH = clampedPx;
        pixels = scaledBgra.data();
    }

    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        static_cast<float>(dpi_), static_cast<float>(dpi_));
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bmp;
    const HRESULT hr = dcTarget_->CreateBitmap(
        D2D1::SizeU(static_cast<UINT32>(bmpW), static_cast<UINT32>(bmpH)),
        pixels,
        static_cast<UINT32>(bmpW * 4),
        props,
        bmp.GetAddressOf());
    if (FAILED(hr) || !bmp) return nullptr;

    ID2D1Bitmap* raw = bmp.Get();
    outBmpPx = (bmpW == bmpH) ? bmpW : 0;
    iconCache_[key] = CachedIcon{std::move(bmp), outBmpPx, gotHiRes};
    return raw;
}

void WidgetWindow::DrawSoftRadialEllipse(float cx, float cy, float rx, float ry, float alpha) {
    if (!dcTarget_ || alpha <= 0.001f || rx <= 0.5f || ry <= 0.5f) return;

    const float s = config_.shadowSoftness;
    const D2D1_GRADIENT_STOP stops[4] = {
        {0.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha)},
        {0.30f + (1.0f - s) * 0.40f, D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha * (0.55f + (1.0f - s) * 0.30f))},
        {0.65f + (1.0f - s) * 0.25f, D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha * 0.16f)},
        {1.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f)},
    };

    Microsoft::WRL::ComPtr<ID2D1GradientStopCollection> stopCol;
    if (FAILED(dcTarget_->CreateGradientStopCollection(stops, 4, stopCol.GetAddressOf())) || !stopCol) {
        return;
    }

    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES gradProps{};
    gradProps.center = D2D1::Point2F(cx, cy);
    gradProps.gradientOriginOffset = D2D1::Point2F(0.0f, 0.0f);
    gradProps.radiusX = rx;
    gradProps.radiusY = ry;

    Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> gradBrush;
    if (FAILED(dcTarget_->CreateRadialGradientBrush(gradProps, stopCol.Get(), gradBrush.GetAddressOf())) || !gradBrush) {
        return;
    }

    dcTarget_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), gradBrush.Get());
}

void WidgetWindow::DrawItemShadow(const D2D1_RECT_F& baseR, float scale, float liftY) {
    if (config_.shadowStyle == WidgetShadowStyle::None || config_.shadowOpacity <= 0.001f) {
        return;
    }

    const float a = config_.shadowOpacity;
    const float s = config_.shadowSoftness;
    const float cx = (baseR.left + baseR.right) * 0.5f;
    const float cy = (baseR.top + baseR.bottom) * 0.5f;
    const float baseHalf = (baseR.right - baseR.left) * 0.5f;
    const float scaledHalf = baseHalf * scale;
    const float liftDelta = std::max(0.0f, scale - 1.0f);

    const bool drawAmbient = (config_.shadowStyle == WidgetShadowStyle::Ambient ||
                              config_.shadowStyle == WidgetShadowStyle::Both);
    const bool drawGround = (config_.shadowStyle == WidgetShadowStyle::Ground ||
                             config_.shadowStyle == WidgetShadowStyle::Both);

    if (drawAmbient) {
        const float ambAlpha = (config_.shadowStyle == WidgetShadowStyle::Both) ? (a * 0.55f) : (a * 0.85f);
        const float ambR = scaledHalf * (0.85f + config_.shadowWidth * 0.30f) * (0.90f + s * 0.35f);
        DrawSoftRadialEllipse(cx, cy + config_.shadowOffsetY * 0.6f - liftY * 0.4f, ambR, ambR, ambAlpha);
    }

    if (drawGround) {
        const float gndBaseAlpha = (config_.shadowStyle == WidgetShadowStyle::Both) ? (a * 0.85f) : a;
        const float gndAlpha = gndBaseAlpha * std::max(0.25f, 1.0f - liftDelta * 0.6f);
        const float gndRx = baseHalf * config_.shadowWidth * (0.85f + s * 0.35f) * (1.0f + liftDelta * 0.45f);
        const float gndRy = std::max(3.5f, baseHalf * (0.14f + s * 0.18f)) * (1.0f + liftDelta * 0.25f);
        DrawSoftRadialEllipse(cx, baseR.bottom + config_.shadowOffsetY, gndRx, gndRy, gndAlpha);
    }
}

void WidgetWindow::DrawSingleItem(size_t itemIdx, const D2D1_RECT_F& baseR, float hoverT,
                                  bool drawTileCard, float tilePadX, float tilePadY,
                                  ID2D1SolidColorBrush* br) {
    if (itemIdx >= items_.size() || !dcTarget_) return;

    const float clampedT = std::clamp(hoverT, 0.0f, 1.0f);
    const float scale = (config_.hoverScale > 1.001f) ? (1.0f + (config_.hoverScale - 1.0f) * clampedT) : 1.0f;
    const float cx = (baseR.left + baseR.right) * 0.5f;
    const float cy = (baseR.top + baseR.bottom) * 0.5f;
    const float half = ((baseR.right - baseR.left) * 0.5f) * scale;
    const float liftY = (config_.hoverScale > 1.001f) ? (scale - 1.0f) * 24.0f : 0.0f;
    D2D1_RECT_F drawR = D2D1::RectF(cx - half, cy - half - liftY, cx + half, cy + half - liftY);

    const float dpiScale = static_cast<float>(dpi_) / 96.0f;
    const float invDpiScale = 96.0f / static_cast<float>(dpi_);
    const int baseIconPx = std::max(1, static_cast<int>(std::lround((baseR.right - baseR.left) * dpiScale)));
    const int hoveredIconPx = (config_.hoverScale > 1.001f)
                                  ? std::max(1, static_cast<int>(std::lround((baseR.right - baseR.left) * config_.hoverScale * dpiScale)))
                                  : baseIconPx;
    const bool isStationaryIdle = (clampedT <= 0.0005f);
    const bool isStationaryHovered = (config_.hoverScale > 1.001f && clampedT >= 0.9995f);
    const int targetIconPx = isStationaryIdle ? baseIconPx : hoveredIconPx;

    // Snap stationary icon rects to nearest integer physical pixels so downsampled icons render 1:1 razor-sharp.
    if (isStationaryIdle || isStationaryHovered) {
        const float snappedLeftPx = std::round(drawR.left * dpiScale);
        const float snappedTopPx = std::round(drawR.top * dpiScale);
        drawR = D2D1::RectF(
            snappedLeftPx * invDpiScale,
            snappedTopPx * invDpiScale,
            (snappedLeftPx + static_cast<float>(targetIconPx)) * invDpiScale,
            (snappedTopPx + static_cast<float>(targetIconPx)) * invDpiScale);
    }

    // Optional individual obsidian tile card behind icon (+ label if shown)
    if (drawTileCard && br) {
        const D2D1_RECT_F tileR = D2D1::RectF(
            baseR.left - tilePadX,
            baseR.top - tilePadY,
            baseR.right + tilePadX,
            baseR.bottom + lastPad_.labelAreaH + tilePadY);
        const float minDim = std::min(tileR.right - tileR.left, tileR.bottom - tileR.top);
        const float rad = std::min(config_.cornerRadiusDip, minDim * 0.5f);
        FillAndStrokeWidgetShape(
            dcTarget_.Get(), d2dFactory_.Get(), tileR, rad, squircle_, br,
            D2D1::ColorF(12.0f / 255.0f, 13.0f / 255.0f, 16.0f / 255.0f, config_.backdropOpacity),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f + clampedT * 0.16f), 1.0f);
    }

    // Nearly-invisible alpha=1/255 hit target so clicks inside transparent cutouts of icons never fall through
    if (br) {
        const D2D1_RECT_F hitTile = D2D1::RectF(
            baseR.left - 4.0f,
            baseR.top - 4.0f,
            baseR.right + 4.0f,
            baseR.bottom + 4.0f + lastPad_.labelAreaH);
        br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f / 255.0f));
        dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(hitTile, 12.0f, 12.0f), br);
    }

    // Editable multi-stop soft radial shadow
    DrawItemShadow(baseR, scale, liftY);

    // Icon bitmap with hover opacity crisp-up (optionally clipped to a continuous squircle)
    const float icoAlpha = std::clamp(config_.iconOpacity + (1.0f - config_.iconOpacity) * clampedT, 0.0f, 1.0f);
    int bmpPx = 0;
    if (ID2D1Bitmap* ico = GetIconBitmap(items_[itemIdx].entryId, targetIconPx, bmpPx)) {
        const bool isPixelExact = (isStationaryIdle || isStationaryHovered) && (bmpPx == targetIconPx);
        const D2D1_BITMAP_INTERPOLATION_MODE interp = isPixelExact
            ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR
            : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;

        Microsoft::WRL::ComPtr<ID2D1PathGeometry> sqGeo;
        Microsoft::WRL::ComPtr<ID2D1Layer> sqLayer;
        const bool clipSquircle = squircle_ &&
            CreateSquircleGeometry(d2dFactory_.Get(), drawR, (drawR.right - drawR.left) * 0.24f, sqGeo) &&
            SUCCEEDED(dcTarget_->CreateLayer(nullptr, sqLayer.GetAddressOf()));

        if (clipSquircle) {
            dcTarget_->PushLayer(
                D2D1::LayerParameters(drawR, sqGeo.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE),
                sqLayer.Get());
        }
        dcTarget_->DrawBitmap(ico, drawR, icoAlpha, interp);
        if (clipSquircle) {
            dcTarget_->PopLayer();
        }
    } else if (br) {
        FillAndStrokeWidgetShape(
            dcTarget_.Get(), d2dFactory_.Get(), drawR,
            squircle_ ? ((drawR.right - drawR.left) * 0.24f) : 14.0f, squircle_, br,
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f * icoAlpha),
            D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f), 0.0f);
    }

    // Optional app label
    if (config_.showLabels && labelFmt_ && br) {
        const float lblW = (baseR.right - baseR.left) + std::max(config_.iconSpacingDip * 0.85f, 24.0f);
        const float lblTop = baseR.bottom + 4.0f;
        const float lblH = config_.labelSizeDip + 6.0f;
        const D2D1_RECT_F lblR = D2D1::RectF(cx - lblW * 0.5f, lblTop, cx + lblW * 0.5f, lblTop + lblH);
        br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f));
        dcTarget_->DrawTextW(items_[itemIdx].title.c_str(), static_cast<UINT32>(items_[itemIdx].title.size()),
                             labelFmt_.Get(),
                             D2D1::RectF(lblR.left, lblR.top + 1.0f, lblR.right, lblR.bottom + 1.0f),
                             br);
        br->SetColor(D2D1::ColorF(0.96f, 0.96f, 0.97f, 0.96f));
        dcTarget_->DrawTextW(items_[itemIdx].title.c_str(), static_cast<UINT32>(items_[itemIdx].title.size()),
                             labelFmt_.Get(), lblR, br);
    }
}

void WidgetWindow::RenderLayered() {
    if (!hwnd_ || !dcTarget_ || items_.empty() || config_.separateMode) return;

    const int wPx = ToPx(winWidthDip_);
    const int hPx = ToPx(winHeightDip_);
    if (!EnsureBackBuffer(wPx, hPx)) return;

    const RECT bindRect{0, 0, wPx, hPx};
    dcTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    if (FAILED(dcTarget_->BindDC(memDc_, &bindRect))) return;

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    dcTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

    // Optional grouped obsidian Pill backdrop + subtle dividers
    if (config_.backdropStyle == WidgetBackdropStyle::Pill && br && !itemRects_.empty()) {
        float minL = itemRects_[0].left;
        float minT = itemRects_[0].top;
        float maxR = itemRects_[0].right;
        float maxB = itemRects_[0].bottom + lastPad_.labelAreaH;
        for (const auto& r : itemRects_) {
            minL = std::min(minL, r.left);
            minT = std::min(minT, r.top);
            maxR = std::max(maxR, r.right);
            maxB = std::max(maxB, r.bottom + lastPad_.labelAreaH);
        }
        const D2D1_RECT_F pillR = D2D1::RectF(
            std::max(2.0f, minL - kPillPadX),
            std::max(2.0f, minT - kPillPadY),
            std::min(winWidthDip_ - 2.0f, maxR + kPillPadX),
            std::min(winHeightDip_ - 2.0f, maxB + kPillPadY));
        const float minDim = std::min(pillR.right - pillR.left, pillR.bottom - pillR.top);
        const float rad = std::min(config_.cornerRadiusDip, minDim * 0.5f);
        FillAndStrokeWidgetShape(
            dcTarget_.Get(), d2dFactory_.Get(), pillR, rad, squircle_, br.Get(),
            D2D1::ColorF(12.0f / 255.0f, 13.0f / 255.0f, 16.0f / 255.0f, config_.backdropOpacity),
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f), 1.0f);

        if (config_.showDividers && config_.layout != WidgetLayout::Grid && itemRects_.size() > 1) {
            br->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
            for (size_t i = 0; i + 1 < itemRects_.size(); ++i) {
                if (config_.layout == WidgetLayout::Horizontal) {
                    const float divX = (itemRects_[i].right + itemRects_[i + 1].left) * 0.5f;
                    dcTarget_->DrawLine(D2D1::Point2F(divX, pillR.top + 10.0f),
                                        D2D1::Point2F(divX, pillR.bottom - 10.0f), br.Get(), 1.0f);
                } else if (config_.layout == WidgetLayout::Vertical) {
                    const float divY = (itemRects_[i].bottom + lastPad_.labelAreaH + itemRects_[i + 1].top) * 0.5f;
                    dcTarget_->DrawLine(D2D1::Point2F(pillR.left + 10.0f, divY),
                                        D2D1::Point2F(pillR.right - 10.0f, divY), br.Get(), 1.0f);
                }
            }
        }
    }

    const bool drawTiles = (config_.backdropStyle == WidgetBackdropStyle::Tiles);
    for (size_t i = 0; i < items_.size() && i < itemRects_.size(); ++i) {
        const float hT = (i < hoverT_.size()) ? hoverT_[i] : 0.0f;
        DrawSingleItem(i, itemRects_[i], hT, drawTiles, lastPad_.tilePadX, lastPad_.tilePadY, br.Get());
    }

    const HRESULT hr = dcTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        iconCache_.clear();
        dcTarget_.Reset();
        InitD2D();
        return;
    }

    RECT wr{};
    GetWindowRect(hwnd_, &wr);
    POINT dstPt{wr.left, wr.top};
    SIZE winSz{wPx, hPx};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd_, nullptr, &dstPt, &winSz, memDc_, &srcPt, 0, &bf, ULW_ALPHA);
}

void WidgetWindow::RenderDetachedTile(size_t tileIdx) {
    if (tileIdx >= detachedTiles_.size() || !dcTarget_) return;
    const DetachedTile& tile = detachedTiles_[tileIdx];
    if (!tile.hwnd || tile.itemIndex >= items_.size()) return;

    const int wPx = ToPx(tile.widthDip);
    const int hPx = ToPx(tile.heightDip);
    if (!EnsureBackBuffer(wPx, hPx)) return;

    const RECT bindRect{0, 0, wPx, hPx};
    dcTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    if (FAILED(dcTarget_->BindDC(memDc_, &bindRect))) return;

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    dcTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

    const bool drawCard = (config_.backdropStyle != WidgetBackdropStyle::None);
    DrawSingleItem(tile.itemIndex, tile.iconRect, tile.hoverT, drawCard, lastPad_.tilePadX, lastPad_.tilePadY, br.Get());

    const HRESULT hr = dcTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        iconCache_.clear();
        dcTarget_.Reset();
        InitD2D();
        return;
    }

    RECT wr{};
    GetWindowRect(tile.hwnd, &wr);
    POINT dstPt{wr.left, wr.top};
    SIZE winSz{wPx, hPx};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(tile.hwnd, nullptr, &dstPt, &winSz, memDc_, &srcPt, 0, &bf, ULW_ALPHA);
}

int WidgetWindow::HitTestIcon(float dipX, float dipY) const {
    for (size_t i = 0; i < itemRects_.size(); ++i) {
        const D2D1_RECT_F& r = itemRects_[i];
        const float pad = 6.0f;
        if (dipX >= r.left - pad && dipX <= r.right + pad &&
            dipY >= r.top - pad && dipY <= r.bottom + pad + lastPad_.labelAreaH) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void WidgetWindow::StartAnimTimer() {
    if (!hwnd_ || animTimerActive_) return;
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    lastAnimSec_ = static_cast<double>(li.QuadPart) * qpcFreqInv_;
    animTimerActive_ = true;
    SetTimer(hwnd_, kWidgetAnimTimerId, 12, nullptr);
}

void WidgetWindow::StepHoverAnim() {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    const double nowSec = static_cast<double>(li.QuadPart) * qpcFreqInv_;
    const float dt = std::clamp(static_cast<float>(nowSec - lastAnimSec_), 0.001f, 0.05f);
    lastAnimSec_ = nowSec;

    const float ease = 1.0f - std::exp(-20.0f * dt);
    bool anyActive = false;

    if (config_.separateMode) {
        for (size_t i = 0; i < detachedTiles_.size(); ++i) {
            const float target = (!dragging_ && static_cast<int>(i) == hoveredDetachedIndex_) ? 1.0f : 0.0f;
            const float prev = detachedTiles_[i].hoverT;
            if (std::abs(prev - target) > 0.003f) {
                detachedTiles_[i].hoverT = prev + (target - prev) * ease;
                anyActive = true;
            } else {
                detachedTiles_[i].hoverT = target;
            }
            if (std::abs(detachedTiles_[i].hoverT - prev) > 0.0005f) {
                RenderDetachedTile(i);
            }
        }
    } else {
        for (size_t i = 0; i < hoverT_.size(); ++i) {
            const float target = (!dragging_ && static_cast<int>(i) == hoveredIndex_) ? 1.0f : 0.0f;
            if (std::abs(hoverT_[i] - target) > 0.003f) {
                hoverT_[i] += (target - hoverT_[i]) * ease;
                anyActive = true;
            } else {
                hoverT_[i] = target;
            }
        }
        RenderLayered();
    }

    if (!anyActive && animTimerActive_) {
        animTimerActive_ = false;
        if (hwnd_) KillTimer(hwnd_, kWidgetAnimTimerId);
    }
}

void WidgetWindow::OpenWidgetSettings() {
    wchar_t modPath[MAX_PATH]{};
    GetModuleFileNameW(hInstance_, modPath, MAX_PATH);
    std::wstring dir(modPath);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash + 1);
    const std::wstring appExe = dir + L"ModernStart.exe";
    ShellExecuteW(nullptr, L"open", appExe.c_str(), L"--widgets", dir.c_str(), SW_SHOWNORMAL);
}

void WidgetWindow::ShowContextMenu(HWND ownerHwnd, POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    AppendMenuW(hMenu, MF_STRING, kCmdWidgetSettings, L"Widget settings...");
    AppendMenuW(hMenu, MF_STRING | (config_.lockPosition ? MF_CHECKED : MF_UNCHECKED), kCmdLockPosition, L"Lock position");
    AppendMenuW(hMenu, MF_STRING, kCmdCenterOrReset,
                config_.separateMode ? L"Reset positions" : L"Center horizontally");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, kCmdHideWidget, L"Hide apps widget");

    SetForegroundWindow(ownerHwnd);
    const UINT cmd = TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_RETURNCMD, screenPt.x, screenPt.y, 0, ownerHwnd, nullptr);
    DestroyMenu(hMenu);

    if (cmd == kCmdWidgetSettings) {
        OpenWidgetSettings();
    } else if (cmd == kCmdLockPosition) {
        config_.lockPosition = !config_.lockPosition;
        config_.SaveToRegistry(barIdx_, false);
    } else if (cmd == kCmdCenterOrReset) {
        if (config_.separateMode) {
            AppBarConfig::ClearDetachedPositions(barIdx_);
            UpdateWindowLayoutAndRender();
        } else {
            config_.posXPct = 0.50f;
            AppBarConfig::SavePositionToRegistry(barIdx_, config_.posXPct, config_.posYPct);
            UpdateWindowLayoutAndRender();
        }
    } else if (cmd == kCmdHideWidget) {
        config_.enabled = false;
        config_.SaveToRegistry(barIdx_, false);
        UpdateWindowLayoutAndRender();
    }
    ApplyDesktopZOrder();
}

LRESULT CALLBACK WidgetWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    WidgetWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<WidgetWindow*>(cs->lpCreateParams);
        if (self && !self->hwnd_) {
            self->hwnd_ = hwnd;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<WidgetWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WidgetWindow::HandleDetachedMessage(HWND hwnd, int tileIdx, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_WINDOWPOSCHANGING:
        ApplyWindowPosChangingZOrder(hwnd, reinterpret_cast<WINDOWPOS*>(lParam));
        return 0;

    case WM_MOUSEMOVE: {
        if (mouseDown_ && dragTileIndex_ == tileIdx && !config_.lockPosition) {
            POINT cur{};
            GetCursorPos(&cur);
            const int dx = cur.x - dragStartScreen_.x;
            const int dy = cur.y - dragStartScreen_.y;
            if (!dragging_ && (std::abs(dx) > 6 || std::abs(dy) > 6)) {
                dragging_ = true;
                hoveredDetachedIndex_ = -1;
                StartAnimTimer();
            }
            if (dragging_) {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const POINT snapped = WidgetConfig::SnapDragPosition(
                    dragStartWinPos_.x + dx, dragStartWinPos_.y + dy,
                    wr.right - wr.left, wr.bottom - wr.top, dpi_, snapToGrid_, gridSizeDip_);
                SetWindowPos(hwnd, HWND_BOTTOM, snapped.x, snapped.y,
                             0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
                return 0;
            }
        }

        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);

        if (hoveredDetachedIndex_ != tileIdx) {
            hoveredDetachedIndex_ = tileIdx;
            StartAnimTimer();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hoveredDetachedIndex_ == tileIdx) {
            hoveredDetachedIndex_ = -1;
            StartAnimTimer();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        dragTileIndex_ = tileIdx;
        mouseDown_ = true;
        dragging_ = false;
        GetCursorPos(&dragStartScreen_);
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        dragStartWinPos_ = POINT{wr.left, wr.top};
        SetCapture(hwnd);
        return 0;
    }

    case WM_LBUTTONUP: {
        if (mouseDown_ && dragTileIndex_ == tileIdx) {
            const bool wasDragging = dragging_;
            mouseDown_ = false;
            dragging_ = false;
            dragTileIndex_ = -1;
            ReleaseCapture();

            if (tileIdx >= 0 && static_cast<size_t>(tileIdx) < detachedTiles_.size()) {
                if (wasDragging) {
                    RECT wr{};
                    GetWindowRect(hwnd, &wr);
                    const int cx = (wr.left + wr.right) / 2;
                    const int cy = (wr.top + wr.bottom) / 2;
                    HMONITOR mon = MonitorFromPoint(POINT{cx, cy}, MONITOR_DEFAULTTOPRIMARY);
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    GetMonitorInfoW(mon, &mi);
                    const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
                    const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
                    DetachedTile& tile = detachedTiles_[static_cast<size_t>(tileIdx)];
                    tile.posXPct = std::clamp(static_cast<float>(cx - mi.rcWork.left) / static_cast<float>(workW), 0.02f, 0.98f);
                    tile.posYPct = std::clamp(static_cast<float>(cy - mi.rcWork.top) / static_cast<float>(workH), 0.02f, 0.98f);
                    SaveDetachedTilePosition(static_cast<size_t>(tileIdx));
                } else {
                    const size_t itemIdx = detachedTiles_[static_cast<size_t>(tileIdx)].itemIndex;
                    if (itemIdx < items_.size() && indexer_) {
                        indexer_->LaunchEntry(items_[itemIdx].entryId, false);
                    }
                }
            }
            ApplyDesktopZOrder();
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        mouseDown_ = false;
        dragging_ = false;
        dragTileIndex_ = -1;
        return 0;

    case WM_RBUTTONUP: {
        POINT pt{};
        GetCursorPos(&pt);
        ShowContextMenu(hwnd, pt);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WidgetWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (hwnd != hwnd_) {
        const int tileIdx = FindDetachedTileByHwnd(hwnd);
        if (tileIdx >= 0) {
            return HandleDetachedMessage(hwnd, tileIdx, msg, wParam, lParam);
        }
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (msg == WM_WINDOWPOSCHANGING) {
            ApplyWindowPosChangingZOrder(hwnd, reinterpret_cast<WINDOWPOS*>(lParam));
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_WINDOWPOSCHANGING:
        ApplyWindowPosChangingZOrder(hwnd, reinterpret_cast<WINDOWPOS*>(lParam));
        return 0;

    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        const UINT d = GetDpiForWindow(hwnd);
        if (d > 0 && static_cast<int>(d) != dpi_) {
            dpi_ = static_cast<int>(d);
            iconCache_.clear();
        }
        UpdateWindowLayoutAndRender();
        return 0;
    }

    case WM_APP_INDEX_READY:
        RefreshItems(true);
        return 0;

    case WM_APP_ICON_READY: {
        const uint32_t entryId = static_cast<uint32_t>(wParam);
        for (auto it = iconCache_.begin(); it != iconCache_.end(); ) {
            if (it->first.entryId == entryId) {
                it = iconCache_.erase(it);
            } else {
                ++it;
            }
        }
        if (config_.separateMode) {
            for (size_t i = 0; i < detachedTiles_.size(); ++i) {
                const size_t itemIdx = detachedTiles_[i].itemIndex;
                if (itemIdx < items_.size() && items_[itemIdx].entryId == entryId) {
                    RenderDetachedTile(i);
                }
            }
        } else {
            RenderLayered();
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kWidgetAnimTimerId) {
            StepHoverAnim();
        } else if (wParam == kWidgetZOrderTimerId) {
            ApplyDesktopZOrder();
        }
        return 0;

    case WM_MOUSEMOVE: {
        const float dipX = ToDip(GET_X_LPARAM(lParam));
        const float dipY = ToDip(GET_Y_LPARAM(lParam));

        if (mouseDown_ && !config_.lockPosition) {
            POINT cur{};
            GetCursorPos(&cur);
            const int dx = cur.x - dragStartScreen_.x;
            const int dy = cur.y - dragStartScreen_.y;
            if (!dragging_ && (std::abs(dx) > 6 || std::abs(dy) > 6)) {
                dragging_ = true;
                hoveredIndex_ = -1;
                StartAnimTimer();
            }
            if (dragging_) {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const POINT snapped = WidgetConfig::SnapDragPosition(
                    dragStartWinPos_.x + dx, dragStartWinPos_.y + dy,
                    wr.right - wr.left, wr.bottom - wr.top, dpi_, snapToGrid_, gridSizeDip_);
                SetWindowPos(hwnd, HWND_BOTTOM, snapped.x, snapped.y,
                             0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
                return 0;
            }
        }

        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);

        const int hit = HitTestIcon(dipX, dipY);
        if (hit != hoveredIndex_) {
            hoveredIndex_ = hit;
            StartAnimTimer();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hoveredIndex_ != -1) {
            hoveredIndex_ = -1;
            StartAnimTimer();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float dipX = ToDip(GET_X_LPARAM(lParam));
        const float dipY = ToDip(GET_Y_LPARAM(lParam));
        pressedIndex_ = HitTestIcon(dipX, dipY);
        mouseDown_ = true;
        dragging_ = false;
        GetCursorPos(&dragStartScreen_);
        RECT wr{};
        GetWindowRect(hwnd, &wr);
        dragStartWinPos_ = POINT{wr.left, wr.top};
        SetCapture(hwnd);
        return 0;
    }

    case WM_LBUTTONUP: {
        if (mouseDown_) {
            const bool wasDragging = dragging_;
            const int savedPressed = pressedIndex_;
            mouseDown_ = false;
            dragging_ = false;
            pressedIndex_ = -1;
            ReleaseCapture();
            if (wasDragging) {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const int cx = (wr.left + wr.right) / 2;
                const int cy = (wr.top + wr.bottom) / 2;
                HMONITOR mon = MonitorFromPoint(POINT{cx, cy}, MONITOR_DEFAULTTOPRIMARY);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                GetMonitorInfoW(mon, &mi);
                const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
                const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
                config_.posXPct = std::clamp(static_cast<float>(cx - mi.rcWork.left) / static_cast<float>(workW), 0.05f, 0.95f);
                config_.posYPct = std::clamp(static_cast<float>(cy - mi.rcWork.top) / static_cast<float>(workH), 0.04f, 0.92f);
                AppBarConfig::SavePositionToRegistry(barIdx_, config_.posXPct, config_.posYPct);
            } else {
                const float dipX = ToDip(GET_X_LPARAM(lParam));
                const float dipY = ToDip(GET_Y_LPARAM(lParam));
                const int hit = HitTestIcon(dipX, dipY);
                const int launchIdx = (hit >= 0) ? hit : savedPressed;
                if (launchIdx >= 0 && launchIdx < static_cast<int>(items_.size()) && indexer_) {
                    indexer_->LaunchEntry(items_[static_cast<size_t>(launchIdx)].entryId, false);
                }
            }
            ApplyDesktopZOrder();
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        mouseDown_ = false;
        dragging_ = false;
        pressedIndex_ = -1;
        return 0;

    case WM_RBUTTONUP: {
        POINT pt{};
        GetCursorPos(&pt);
        ShowContextMenu(hwnd, pt);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace nsm
