#pragma once

#include "common/Config.h"

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace nsm {

class DesktopWidgets {
public:
    DesktopWidgets();
    ~DesktopWidgets();

    DesktopWidgets(const DesktopWidgets&) = delete;
    DesktopWidgets& operator=(const DesktopWidgets&) = delete;

    bool Create(HINSTANCE hInstance);
    void Destroy();

    void ReloadConfig();

private:
    enum class WidgetKind {
        Clock,
        SysMon,
    };

    struct BackBuffer {
        HDC memDc = nullptr;
        HBITMAP dibBmp = nullptr;
        HBITMAP oldBmp = nullptr;
        void* dibBits = nullptr;
        int widthPx = 0;
        int heightPx = 0;

        bool Ensure(int wPx, int hPx);
        void Release();
    };

    struct SysMonSample {
        int cpuPct = 0;
        int ramPct = 0;
        bool hasBattery = false;
        int batteryPct = 100;
        bool acOnline = true;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(HWND hwnd, WidgetKind kind, UINT msg, WPARAM wParam, LPARAM lParam);

    bool InitD2D();
    void EnsureClockTextFormats();
    void EnsureSysMonTextFormats();
    void UpdateTickTimer();

    void UpdateClockLayoutAndRender(bool forceRender);
    void RenderClock(const std::wstring& greeting,
                     const std::wstring& timeMain,
                     const std::wstring& timeSuffix,
                     const std::wstring& dateStr);

    void SampleSystemMetrics();
    void UpdateSysMonLayoutAndRender(bool forceReposition);
    void RenderSysMon();

    void DrawTextWithShadow(IDWriteTextLayout* layout,
                            float x, float y,
                            const D2D1_COLOR_F& textColor,
                            float shadowAlpha,
                            ID2D1SolidColorBrush* br);

    bool IsOwnHwnd(HWND h) const noexcept;
    static bool IsAnyModernStartWidgetHwnd(HWND h) noexcept;
    void ApplyDesktopZOrder();
    void ApplyWindowPosChangingZOrder(HWND hwnd, WINDOWPOS* wp) const;

    void OpenWidgetSettings() const;
    void ShowContextMenu(HWND ownerHwnd, WidgetKind kind, POINT screenPt);
    void NotifyConfigReload() const;

    int ToPx(float dip, int dpi) const noexcept;
    float ToDip(int px, int dpi) const noexcept;

    HINSTANCE hInstance_ = nullptr;
    HWND clockHwnd_ = nullptr;
    HWND sysMonHwnd_ = nullptr;
    int clockDpi_ = 96;
    int sysMonDpi_ = 96;

    WidgetConfig config_{};
    bool tickTimerActive_ = false;

    // Clock cached layout/state
    float clockWinWidthDip_ = 0.0f;
    float clockWinHeightDip_ = 0.0f;
    std::wstring lastGreeting_;
    std::wstring lastTimeMain_;
    std::wstring lastTimeSuffix_;
    std::wstring lastDateStr_;
    int cachedClockFontStyle_ = -1;
    float cachedClockScale_ = -1.0f;

    // System monitor cached layout/state
    float sysMonWinWidthDip_ = 0.0f;
    float sysMonWinHeightDip_ = 0.0f;
    float cachedSysMonScale_ = -1.0f;
    bool hasPrevCpuTimes_ = false;
    uint64_t prevIdleTime_ = 0;
    uint64_t prevKernelTime_ = 0;
    uint64_t prevUserTime_ = 0;
    SysMonSample sysSample_{};

    // Drag-to-reposition state
    bool mouseDown_ = false;
    bool dragging_ = false;
    HWND dragHwnd_ = nullptr;
    POINT dragStartScreen_{};
    POINT dragStartWinPos_{};

    // Direct2D / DirectWrite resources
    BackBuffer clockBuf_{};
    BackBuffer sysMonBuf_{};
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcTarget_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> clockGreetingFmt_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> clockTimeFmt_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> clockAmPmFmt_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> clockDateFmt_;

    Microsoft::WRL::ComPtr<IDWriteTextFormat> sysLabelFmt_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> sysValueFmt_;
};

} // namespace nsm
