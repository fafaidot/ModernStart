#pragma once

#include "common/Config.h"
#include "shell/AppIndexer.h"

#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace nsm {

class WidgetWindow {
public:
    WidgetWindow();
    ~WidgetWindow();

    WidgetWindow(const WidgetWindow&) = delete;
    WidgetWindow& operator=(const WidgetWindow&) = delete;

    bool Create(HINSTANCE hInstance, AppIndexer* indexer, int barIdx = 0);
    void Destroy();

    HWND Hwnd() const noexcept { return hwnd_; }
    int BarIndex() const noexcept { return barIdx_; }
    const AppBarConfig& Config() const noexcept { return config_; }

    void ReloadConfig();
    void RefreshItems(bool clearIconCache = false);

private:
    struct DetachedTile {
        HWND hwnd = nullptr;
        size_t itemIndex = 0;
        float posXPct = 0.50f;
        float posYPct = 0.14f;
        float hoverT = 0.0f;
        float widthDip = 0.0f;
        float heightDip = 0.0f;
        D2D1_RECT_F iconRect{};
    };

    struct PaddingMetrics {
        float left = 20.0f;
        float right = 20.0f;
        float top = 16.0f;
        float bottom = 16.0f;
        float tilePadX = 11.0f;
        float tilePadY = 10.0f;
        float labelAreaH = 0.0f;
    };

    struct IconCacheKey {
        uint32_t entryId = 0;
        int targetPx = 0;
        bool operator==(const IconCacheKey& other) const noexcept {
            return entryId == other.entryId && targetPx == other.targetPx;
        }
    };

    struct IconCacheKeyHash {
        size_t operator()(const IconCacheKey& k) const noexcept {
            return (static_cast<size_t>(k.entryId) << 16) ^ static_cast<size_t>(k.targetPx);
        }
    };

    struct CachedIcon {
        Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap;
        int pixelSize = 0;
        bool isHiRes = false;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleDetachedMessage(HWND hwnd, int tileIdx, UINT msg, WPARAM wParam, LPARAM lParam);

    bool InitD2D();
    void EnsureLabelFormat();
    bool EnsureBackBuffer(int wPx, int hPx);
    void ReleaseBackBuffer();
    void DestroyDetachedTiles();
    PaddingMetrics ComputePaddingMetrics(bool grouped) const;
    void UpdateWindowLayoutAndRender();
    void UpdateDetachedLayoutAndRender();
    void RenderLayered();
    void RenderDetachedTile(size_t tileIdx);
    void DrawSoftRadialEllipse(float cx, float cy, float rx, float ry, float alpha);
    void DrawItemShadow(const D2D1_RECT_F& baseR, float scale, float liftY);
    void DrawSingleItem(size_t itemIdx, const D2D1_RECT_F& baseR, float hoverT,
                        bool drawTileCard, float tilePadX, float tilePadY,
                        ID2D1SolidColorBrush* br);
    bool IsOurWidgetHwnd(HWND h) const noexcept;
    int FindDetachedTileByHwnd(HWND h) const noexcept;
    void ApplyDesktopZOrder();
    void ApplyWindowPosChangingZOrder(HWND hwnd, WINDOWPOS* wp) const;
    void StepHoverAnim();
    void StartAnimTimer();
    int HitTestIcon(float dipX, float dipY) const;
    ID2D1Bitmap* GetIconBitmap(uint32_t entryId, int targetPx, int& outBmpPx);
    void OpenWidgetSettings();
    void ShowContextMenu(HWND ownerHwnd, POINT screenPt);
    void SaveDetachedTilePosition(size_t tileIdx) const;

    int ToPx(float dip) const noexcept;
    float ToDip(int px) const noexcept;

    HINSTANCE hInstance_ = nullptr;
    AppIndexer* indexer_ = nullptr;
    HWND hwnd_ = nullptr;
    int barIdx_ = 0;
    int dpi_ = 96;

    bool globalEnabled_ = false;
    bool snapToGrid_ = true;
    float gridSizeDip_ = 16.0f;
    bool squircle_ = false;
    AppBarConfig config_{};
    std::vector<SearchHit> items_;
    std::vector<D2D1_RECT_F> itemRects_;
    std::vector<float> hoverT_;
    int hoveredIndex_ = -1;
    int pressedIndex_ = -1;

    // Detached / Separate mode tiles
    std::vector<DetachedTile> detachedTiles_;
    int hoveredDetachedIndex_ = -1;
    int dragTileIndex_ = -1;

    // Drag-to-reposition state
    bool mouseDown_ = false;
    bool dragging_ = false;
    POINT dragStartScreen_{};
    POINT dragStartWinPos_{};

    // Animation timer
    bool animTimerActive_ = false;
    double qpcFreqInv_ = 0.0;
    double lastAnimSec_ = 0.0;

    // Layered offscreen DIB + Direct2D DC render target
    HDC memDc_ = nullptr;
    HBITMAP dibBmp_ = nullptr;
    HBITMAP oldBmp_ = nullptr;
    void* dibBits_ = nullptr;
    int bufWidthPx_ = 0;
    int bufHeightPx_ = 0;
    float winWidthDip_ = 0.0f;
    float winHeightDip_ = 0.0f;
    PaddingMetrics lastPad_{};

    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> labelFmt_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory_;
    float labelFmtSizeDip_ = 0.0f;
    std::unordered_map<IconCacheKey, CachedIcon, IconCacheKeyHash> iconCache_;
};

} // namespace nsm
