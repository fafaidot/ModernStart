#include "shell/DesktopWidgets.h"

#include "common/Protocol.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace nsm {

namespace {

constexpr wchar_t kExtraWidgetWindowClass[] = L"ModernStartDesktopExtraWidgetWnd";
constexpr wchar_t kAppsWidgetWindowClass[] = L"ModernStartDesktopWidgetWnd";
constexpr UINT_PTR kDesktopWidgetsTickTimerId = 501;

constexpr UINT kCmdWidgetSettings = 201;
constexpr UINT kCmdLockPosition = 202;
constexpr UINT kCmdCenterHorizontally = 203;
constexpr UINT kCmdHideWidget = 204;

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

uint64_t FileTimeToU64(const FILETIME& ft) noexcept {
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;
    return ui.QuadPart;
}

std::wstring FormatGreeting(WORD hour) {
    if (hour >= 5 && hour < 12) return L"Good morning,";
    if (hour >= 12 && hour < 17) return L"Good afternoon,";
    if (hour >= 17 && hour < 22) return L"Good evening,";
    return L"Good night,";
}

std::wstring FormatDateLine(const SYSTEMTIME& st) {
    wchar_t buf[128]{};
    if (GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, L"dddd, MMMM d", buf, 128, nullptr) > 0) {
        return std::wstring(buf);
    }
    static constexpr const wchar_t* kDays[] = {
        L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"
    };
    static constexpr const wchar_t* kMonths[] = {
        L"January", L"February", L"March", L"April", L"May", L"June",
        L"July", L"August", L"September", L"October", L"November", L"December"
    };
    const wchar_t* dayName = (st.wDayOfWeek < 7) ? kDays[st.wDayOfWeek] : L"";
    const wchar_t* monName = (st.wMonth >= 1 && st.wMonth <= 12) ? kMonths[st.wMonth - 1] : L"";
    swprintf_s(buf, L"%s, %s %u", dayName, monName, static_cast<unsigned>(st.wDay));
    return std::wstring(buf);
}

D2D1_COLOR_F MetricAccentColor(int pct, int kindIdx, bool acOnline, bool hasBattery) {
    // kindIdx: 0 = CPU, 1 = RAM, 2 = Battery/Power
    if (kindIdx == 2) {
        if (!hasBattery) {
            return D2D1::ColorF(0x60 / 255.0f, 0xA5 / 255.0f, 0xFA / 255.0f, 0.92f);
        }
        if (pct <= 12 && !acOnline) {
            return D2D1::ColorF(0xF8 / 255.0f, 0x71 / 255.0f, 0x71 / 255.0f, 0.95f);
        }
        if (pct <= 25 && !acOnline) {
            return D2D1::ColorF(0xFB / 255.0f, 0xBF / 255.0f, 0x24 / 255.0f, 0.95f);
        }
        return D2D1::ColorF(0x34 / 255.0f, 0xD3 / 255.0f, 0x99 / 255.0f, 0.95f);
    }
    if (kindIdx == 0) {
        if (pct >= 90) return D2D1::ColorF(0xF8 / 255.0f, 0x71 / 255.0f, 0x71 / 255.0f, 0.95f);
        if (pct >= 75) return D2D1::ColorF(0xFB / 255.0f, 0xBF / 255.0f, 0x24 / 255.0f, 0.95f);
        return D2D1::ColorF(0x60 / 255.0f, 0xA5 / 255.0f, 0xFA / 255.0f, 0.95f);
    }
    // RAM
    if (pct >= 92) return D2D1::ColorF(0xF8 / 255.0f, 0x71 / 255.0f, 0x71 / 255.0f, 0.95f);
    if (pct >= 80) return D2D1::ColorF(0xFB / 255.0f, 0xBF / 255.0f, 0x24 / 255.0f, 0.95f);
    return D2D1::ColorF(0xA7 / 255.0f, 0x8B / 255.0f, 0xFA / 255.0f, 0.95f);
}

} // namespace

bool DesktopWidgets::BackBuffer::Ensure(int wPx, int hPx) {
    if (wPx < 1) wPx = 1;
    if (hPx < 1) hPx = 1;
    if (memDc && dibBmp && widthPx == wPx && heightPx == hPx) {
        return true;
    }
    Release();

    HDC screenDc = GetDC(nullptr);
    memDc = CreateCompatibleDC(screenDc);
    ReleaseDC(nullptr, screenDc);
    if (!memDc) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = wPx;
    bmi.bmiHeader.biHeight = -hPx; // top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    dibBmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (!dibBmp) {
        Release();
        return false;
    }
    oldBmp = static_cast<HBITMAP>(SelectObject(memDc, dibBmp));
    widthPx = wPx;
    heightPx = hPx;
    return true;
}

void DesktopWidgets::BackBuffer::Release() {
    if (memDc) {
        if (oldBmp) {
            SelectObject(memDc, oldBmp);
            oldBmp = nullptr;
        }
        if (dibBmp) {
            DeleteObject(dibBmp);
            dibBmp = nullptr;
        }
        DeleteDC(memDc);
        memDc = nullptr;
    }
    dibBits = nullptr;
    widthPx = 0;
    heightPx = 0;
}

DesktopWidgets::DesktopWidgets() = default;

DesktopWidgets::~DesktopWidgets() {
    Destroy();
}

int DesktopWidgets::ToPx(float dip, int dpi) const noexcept {
    return static_cast<int>(std::lround(dip * static_cast<float>(dpi) / 96.0f));
}

float DesktopWidgets::ToDip(int px, int dpi) const noexcept {
    return static_cast<float>(px) * 96.0f / static_cast<float>(dpi);
}

bool DesktopWidgets::InitD2D() {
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
    if (!dcTarget_ && d2dFactory_) {
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(clockDpi_), static_cast<float>(clockDpi_),
            D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
        if (FAILED(d2dFactory_->CreateDCRenderTarget(&props, dcTarget_.GetAddressOf()))) {
            return false;
        }
        dcTarget_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    return dcTarget_ != nullptr;
}

void DesktopWidgets::EnsureClockTextFormats() {
    if (!dwriteFactory_) return;
    if (clockTimeFmt_ &&
        cachedClockFontStyle_ == config_.clockFontStyle &&
        std::abs(cachedClockScale_ - config_.clockScale) <= 0.005f) {
        return;
    }

    clockGreetingFmt_.Reset();
    clockTimeFmt_.Reset();
    clockAmPmFmt_.Reset();
    clockDateFmt_.Reset();
    cachedClockFontStyle_ = config_.clockFontStyle;
    cachedClockScale_ = config_.clockScale;

    const float s = config_.clockScale;
    const wchar_t* family = L"Georgia";
    DWRITE_FONT_WEIGHT greetingWeight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE greetingStyle = DWRITE_FONT_STYLE_ITALIC;
    DWRITE_FONT_WEIGHT timeWeight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_WEIGHT ampmWeight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_WEIGHT dateWeight = DWRITE_FONT_WEIGHT_NORMAL;

    if (config_.clockFontStyle == 0) {
        family = L"Segoe UI Variable Display";
        greetingWeight = DWRITE_FONT_WEIGHT_LIGHT;
        greetingStyle = DWRITE_FONT_STYLE_NORMAL;
        timeWeight = DWRITE_FONT_WEIGHT_SEMI_LIGHT;
        ampmWeight = DWRITE_FONT_WEIGHT_REGULAR;
        dateWeight = DWRITE_FONT_WEIGHT_REGULAR;
    } else if (config_.clockFontStyle == 2) {
        family = L"Cascadia Mono";
        greetingWeight = DWRITE_FONT_WEIGHT_NORMAL;
        greetingStyle = DWRITE_FONT_STYLE_NORMAL;
        timeWeight = DWRITE_FONT_WEIGHT_SEMI_BOLD;
        ampmWeight = DWRITE_FONT_WEIGHT_NORMAL;
        dateWeight = DWRITE_FONT_WEIGHT_NORMAL;
    }

    dwriteFactory_->CreateTextFormat(
        family, nullptr, greetingWeight, greetingStyle, DWRITE_FONT_STRETCH_NORMAL,
        22.0f * s, L"", clockGreetingFmt_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(
        family, nullptr, timeWeight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        64.0f * s, L"", clockTimeFmt_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(
        family, nullptr, ampmWeight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        22.0f * s, L"", clockAmPmFmt_.GetAddressOf());
    dwriteFactory_->CreateTextFormat(
        family, nullptr, dateWeight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        16.0f * s, L"", clockDateFmt_.GetAddressOf());

    if (clockGreetingFmt_) {
        clockGreetingFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (clockTimeFmt_) {
        clockTimeFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (clockAmPmFmt_) {
        clockAmPmFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
    if (clockDateFmt_) {
        clockDateFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
}

void DesktopWidgets::EnsureSysMonTextFormats() {
    if (!dwriteFactory_) return;
    if (sysLabelFmt_ && sysValueFmt_ && std::abs(cachedSysMonScale_ - config_.sysMonScale) <= 0.005f) {
        return;
    }

    sysLabelFmt_.Reset();
    sysValueFmt_.Reset();
    cachedSysMonScale_ = config_.sysMonScale;

    const float s = config_.sysMonScale;
    dwriteFactory_->CreateTextFormat(
        L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        10.5f * s, L"", sysLabelFmt_.GetAddressOf());
    if (!sysLabelFmt_) {
        dwriteFactory_->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            10.5f * s, L"", sysLabelFmt_.GetAddressOf());
    }
    if (sysLabelFmt_) {
        sysLabelFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        sysLabelFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        sysLabelFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    dwriteFactory_->CreateTextFormat(
        L"Cascadia Mono", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
        12.5f * s, L"", sysValueFmt_.GetAddressOf());
    if (!sysValueFmt_) {
        dwriteFactory_->CreateTextFormat(
            L"Consolas", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            12.5f * s, L"", sysValueFmt_.GetAddressOf());
    }
    if (sysValueFmt_) {
        sysValueFmt_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        sysValueFmt_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        sysValueFmt_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }
}

bool DesktopWidgets::Create(HINSTANCE hInstance) {
    hInstance_ = hInstance;
    config_.LoadFromRegistry();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &DesktopWidgets::WndProc;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kExtraWidgetWindowClass;
    RegisterClassExW(&wc);

    clockHwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kExtraWidgetWindowClass,
        L"ModernStart Desktop Clock Widget",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr, nullptr, hInstance_, this);

    sysMonHwnd_ = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kExtraWidgetWindowClass,
        L"ModernStart Desktop System Monitor Widget",
        WS_POPUP,
        0, 0, 10, 10,
        nullptr, nullptr, hInstance_, this);

    if (!clockHwnd_ || !sysMonHwnd_) {
        Destroy();
        return false;
    }

    const UINT cd = GetDpiForWindow(clockHwnd_);
    clockDpi_ = (cd > 0) ? static_cast<int>(cd) : 96;
    const UINT sd = GetDpiForWindow(sysMonHwnd_);
    sysMonDpi_ = (sd > 0) ? static_cast<int>(sd) : 96;

    if (!InitD2D()) {
        Destroy();
        return false;
    }

    SampleSystemMetrics();
    UpdateClockLayoutAndRender(true);
    UpdateSysMonLayoutAndRender(true);
    UpdateTickTimer();
    return true;
}

void DesktopWidgets::Destroy() {
    if (clockHwnd_) {
        if (tickTimerActive_) {
            KillTimer(clockHwnd_, kDesktopWidgetsTickTimerId);
            tickTimerActive_ = false;
        }
        DestroyWindow(clockHwnd_);
        clockHwnd_ = nullptr;
    }
    if (sysMonHwnd_) {
        DestroyWindow(sysMonHwnd_);
        sysMonHwnd_ = nullptr;
    }

    clockBuf_.Release();
    sysMonBuf_.Release();
    clockGreetingFmt_.Reset();
    clockTimeFmt_.Reset();
    clockAmPmFmt_.Reset();
    clockDateFmt_.Reset();
    sysLabelFmt_.Reset();
    sysValueFmt_.Reset();
    dcTarget_.Reset();
    dwriteFactory_.Reset();
    d2dFactory_.Reset();

    cachedClockFontStyle_ = -1;
    cachedClockScale_ = -1.0f;
    cachedSysMonScale_ = -1.0f;
}

void DesktopWidgets::UpdateTickTimer() {
    if (!clockHwnd_) return;
    const bool anyActive = config_.enabled && (config_.clockWidgetEnabled || config_.sysMonEnabled);
    if (anyActive && !tickTimerActive_) {
        SetTimer(clockHwnd_, kDesktopWidgetsTickTimerId, 1000, nullptr);
        tickTimerActive_ = true;
    } else if (!anyActive && tickTimerActive_) {
        KillTimer(clockHwnd_, kDesktopWidgetsTickTimerId);
        tickTimerActive_ = false;
    }
}

void DesktopWidgets::ReloadConfig() {
    config_.LoadFromRegistry();
    EnsureClockTextFormats();
    EnsureSysMonTextFormats();
    SampleSystemMetrics();
    UpdateClockLayoutAndRender(true);
    UpdateSysMonLayoutAndRender(true);
    UpdateTickTimer();
}

bool DesktopWidgets::IsOwnHwnd(HWND h) const noexcept {
    return h != nullptr && (h == clockHwnd_ || h == sysMonHwnd_);
}

bool DesktopWidgets::IsAnyModernStartWidgetHwnd(HWND h) noexcept {
    if (!h) return false;
    wchar_t cls[64]{};
    const int len = GetClassNameW(h, cls, 64);
    if (len <= 0) return false;
    return wcscmp(cls, kExtraWidgetWindowClass) == 0 || wcscmp(cls, kAppsWidgetWindowClass) == 0;
}

void DesktopWidgets::ApplyWindowPosChangingZOrder(HWND hwnd, WINDOWPOS* wp) const {
    if (!wp) return;
    wp->flags |= SWP_NOACTIVATE;
    if (wp->flags & SWP_NOZORDER) return;

    HWND deskHost = FindDesktopViewHost();
    if (!deskHost) {
        wp->hwndInsertAfter = HWND_BOTTOM;
        return;
    }

    // Walk upward from desktop host skipping all ModernStart widget windows to find the lowest normal app window.
    bool alreadyInBlock = false;
    HWND cur = GetWindow(deskHost, GW_HWNDPREV);
    while (cur && (IsOwnHwnd(cur) || IsAnyModernStartWidgetHwnd(cur))) {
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

void DesktopWidgets::ApplyDesktopZOrder() {
    std::vector<HWND> visibleHwnds;
    if (clockHwnd_ && IsWindowVisible(clockHwnd_)) {
        visibleHwnds.push_back(clockHwnd_);
    }
    if (sysMonHwnd_ && IsWindowVisible(sysMonHwnd_)) {
        visibleHwnds.push_back(sysMonHwnd_);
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

    size_t matchedCount = 0;
    HWND cur = GetWindow(deskHost, GW_HWNDPREV);
    while (cur && (IsOwnHwnd(cur) || IsAnyModernStartWidgetHwnd(cur))) {
        if (IsOwnHwnd(cur) && IsWindowVisible(cur)) {
            ++matchedCount;
        }
        cur = GetWindow(cur, GW_HWNDPREV);
    }
    if (matchedCount == visibleHwnds.size()) {
        return;
    }

    HWND insertAfter = cur ? cur : HWND_TOP;
    for (HWND h : visibleHwnds) {
        SetWindowPos(h, insertAfter, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
        insertAfter = h;
    }
}

void DesktopWidgets::DrawTextWithShadow(IDWriteTextLayout* layout,
                                        float x, float y,
                                        const D2D1_COLOR_F& textColor,
                                        float shadowAlpha,
                                        ID2D1SolidColorBrush* br) {
    if (!dcTarget_ || !layout || !br) return;

    if (shadowAlpha > 0.001f) {
        // Soft ambient drop shadow
        br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, shadowAlpha * 0.48f));
        dcTarget_->DrawTextLayout(D2D1::Point2F(x, y + 2.5f), layout, br);
        // Tight contact shadow
        br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, shadowAlpha * 0.78f));
        dcTarget_->DrawTextLayout(D2D1::Point2F(x, y + 1.0f), layout, br);
    }

    br->SetColor(textColor);
    dcTarget_->DrawTextLayout(D2D1::Point2F(x, y), layout, br);
}

void DesktopWidgets::UpdateClockLayoutAndRender(bool forceRender) {
    if (!clockHwnd_) return;

    const bool shouldShow = config_.enabled && config_.clockWidgetEnabled;
    if (!shouldShow) {
        if (IsWindowVisible(clockHwnd_)) {
            ShowWindow(clockHwnd_, SW_HIDE);
        }
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);

    const std::wstring greeting = config_.clockShowGreeting ? FormatGreeting(st.wHour) : L"";
    const std::wstring dateStr = config_.clockShowDate ? FormatDateLine(st) : L"";

    wchar_t timeBuf[32]{};
    std::wstring timeSuffix;
    if (config_.clock24Hour) {
        if (config_.clockShowSeconds) {
            swprintf_s(timeBuf, L"%02u:%02u:%02u",
                       static_cast<unsigned>(st.wHour),
                       static_cast<unsigned>(st.wMinute),
                       static_cast<unsigned>(st.wSecond));
        } else {
            swprintf_s(timeBuf, L"%02u:%02u",
                       static_cast<unsigned>(st.wHour),
                       static_cast<unsigned>(st.wMinute));
        }
    } else {
        const unsigned h12 = (st.wHour % 12 == 0) ? 12U : static_cast<unsigned>(st.wHour % 12);
        if (config_.clockShowSeconds) {
            swprintf_s(timeBuf, L"%u:%02u:%02u",
                       h12,
                       static_cast<unsigned>(st.wMinute),
                       static_cast<unsigned>(st.wSecond));
        } else {
            swprintf_s(timeBuf, L"%u:%02u",
                       h12,
                       static_cast<unsigned>(st.wMinute));
        }
        timeSuffix = (st.wHour >= 12) ? L"PM" : L"AM";
    }
    const std::wstring timeMain(timeBuf);

    if (!forceRender &&
        IsWindowVisible(clockHwnd_) &&
        greeting == lastGreeting_ &&
        timeMain == lastTimeMain_ &&
        timeSuffix == lastTimeSuffix_ &&
        dateStr == lastDateStr_) {
        return;
    }

    lastGreeting_ = greeting;
    lastTimeMain_ = timeMain;
    lastTimeSuffix_ = timeSuffix;
    lastDateStr_ = dateStr;

    EnsureClockTextFormats();
    if (!dwriteFactory_ || !clockTimeFmt_) return;

    const float s = config_.clockScale;
    const float padX = (config_.clockShowBg ? 30.0f : 22.0f) * s;
    const float padY = (config_.clockShowBg ? 22.0f : 16.0f) * s;
    const float gapGreeting = 2.0f * s;
    const float gapDate = 6.0f * s;
    const float ampmGap = 8.0f * s;

    // Measure reference time width (using wide digits so window width stays rock-steady as time ticks)
    const std::wstring refTime = config_.clockShowSeconds ? L"00:00:00" : L"00:00";
    Microsoft::WRL::ComPtr<IDWriteTextLayout> refTimeLayout;
    dwriteFactory_->CreateTextLayout(refTime.c_str(), static_cast<UINT32>(refTime.size()),
                                     clockTimeFmt_.Get(), 2000.0f, 400.0f, refTimeLayout.GetAddressOf());
    DWRITE_TEXT_METRICS refTm{};
    if (refTimeLayout) refTimeLayout->GetMetrics(&refTm);

    float ampmW = 0.0f;
    if (!timeSuffix.empty() && clockAmPmFmt_) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> ampmLayout;
        dwriteFactory_->CreateTextLayout(L"PM", 2, clockAmPmFmt_.Get(), 400.0f, 200.0f, ampmLayout.GetAddressOf());
        if (ampmLayout) {
            DWRITE_TEXT_METRICS m{};
            ampmLayout->GetMetrics(&m);
            ampmW = m.widthIncludingTrailingWhitespace + ampmGap;
        }
    }

    float contentW = refTm.widthIncludingTrailingWhitespace + ampmW;
    float contentH = refTm.height;

    if (!greeting.empty() && clockGreetingFmt_) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> gLayout;
        dwriteFactory_->CreateTextLayout(greeting.c_str(), static_cast<UINT32>(greeting.size()),
                                         clockGreetingFmt_.Get(), 2000.0f, 200.0f, gLayout.GetAddressOf());
        if (gLayout) {
            DWRITE_TEXT_METRICS m{};
            gLayout->GetMetrics(&m);
            contentW = std::max(contentW, m.widthIncludingTrailingWhitespace);
            contentH += m.height + gapGreeting;
        }
    }

    if (!dateStr.empty() && clockDateFmt_) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> dLayout;
        dwriteFactory_->CreateTextLayout(dateStr.c_str(), static_cast<UINT32>(dateStr.size()),
                                         clockDateFmt_.Get(), 2000.0f, 200.0f, dLayout.GetAddressOf());
        if (dLayout) {
            DWRITE_TEXT_METRICS m{};
            dLayout->GetMetrics(&m);
            contentW = std::max(contentW, m.widthIncludingTrailingWhitespace);
            contentH += m.height + gapDate;
        }
    }

    const float newW = std::ceil(contentW + padX * 2.0f);
    const float newH = std::ceil(contentH + padY * 2.0f);
    const bool sizeChanged = (std::abs(newW - clockWinWidthDip_) > 0.5f ||
                              std::abs(newH - clockWinHeightDip_) > 0.5f);
    clockWinWidthDip_ = newW;
    clockWinHeightDip_ = newH;

    if (forceRender || sizeChanged || !IsWindowVisible(clockHwnd_)) {
        const int wPx = ToPx(clockWinWidthDip_, clockDpi_);
        const int hPx = ToPx(clockWinHeightDip_, clockDpi_);

        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(mon, &mi);
        const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
        const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));

        const int centerX = mi.rcWork.left + static_cast<int>(std::lround(workW * config_.clockPosXPct));
        const int centerY = mi.rcWork.top + static_cast<int>(std::lround(workH * config_.clockPosYPct));
        const int xPx = std::clamp(centerX - wPx / 2, static_cast<int>(mi.rcWork.left),
                                   std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - wPx));
        const int yPx = std::clamp(centerY - hPx / 2, static_cast<int>(mi.rcWork.top),
                                   std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - hPx));

        SetWindowPos(clockHwnd_, HWND_BOTTOM, xPx, yPx, wPx, hPx,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
    }

    RenderClock(greeting, timeMain, timeSuffix, dateStr);
    ApplyDesktopZOrder();
}

void DesktopWidgets::RenderClock(const std::wstring& greeting,
                                 const std::wstring& timeMain,
                                 const std::wstring& timeSuffix,
                                 const std::wstring& dateStr) {
    if (!clockHwnd_ || !dcTarget_ || !dwriteFactory_ || !clockTimeFmt_) return;

    const int wPx = ToPx(clockWinWidthDip_, clockDpi_);
    const int hPx = ToPx(clockWinHeightDip_, clockDpi_);
    if (!clockBuf_.Ensure(wPx, hPx)) return;

    const RECT bindRect{0, 0, wPx, hPx};
    dcTarget_->SetDpi(static_cast<float>(clockDpi_), static_cast<float>(clockDpi_));
    if (FAILED(dcTarget_->BindDC(clockBuf_.memDc, &bindRect))) return;

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    dcTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

    const float s = config_.clockScale;
    const float wDip = clockWinWidthDip_;
    const float hDip = clockWinHeightDip_;

    if (br) {
        const D2D1_RECT_F cardR = D2D1::RectF(2.0f, 2.0f, std::max(4.0f, wDip - 2.0f), std::max(4.0f, hDip - 2.0f));
        const float minDim = std::min(cardR.right - cardR.left, cardR.bottom - cardR.top);
        const float rad = std::min(20.0f * s, minDim * 0.5f);

        if (config_.clockShowBg) {
            br->SetColor(D2D1::ColorF(12.0f / 255.0f, 13.0f / 255.0f, 16.0f / 255.0f, 0.58f));
            dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(cardR, rad, rad), br.Get());
            br->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
            dcTarget_->DrawRoundedRectangle(D2D1::RoundedRect(cardR, rad, rad), br.Get(), 1.0f);
        } else {
            // Invisible alpha=1/255 hit rect so dragging & right-clicking work anywhere on the widget.
            br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f / 255.0f));
            dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(cardR, rad, rad), br.Get());
        }
    }

    const float padY = (config_.clockShowBg ? 22.0f : 16.0f) * s;
    const float gapGreeting = 2.0f * s;
    const float gapDate = 6.0f * s;
    const float ampmGap = 8.0f * s;
    const float shadowAlpha = config_.clockShowBg ? 0.35f : 0.72f;

    float curY = padY;

    // 1. Greeting line
    if (!greeting.empty() && clockGreetingFmt_ && br) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> gLayout;
        dwriteFactory_->CreateTextLayout(greeting.c_str(), static_cast<UINT32>(greeting.size()),
                                         clockGreetingFmt_.Get(), wDip, 200.0f, gLayout.GetAddressOf());
        if (gLayout) {
            DWRITE_TEXT_METRICS m{};
            gLayout->GetMetrics(&m);
            const float x = (wDip - m.widthIncludingTrailingWhitespace) * 0.5f;
            DrawTextWithShadow(gLayout.Get(), x, curY,
                               D2D1::ColorF(0.96f, 0.96f, 0.98f, 0.88f), shadowAlpha, br.Get());
            curY += m.height + gapGreeting;
        }
    }

    // 2. Large Time + optional small AM/PM
    if (clockTimeFmt_ && br) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> tLayout;
        dwriteFactory_->CreateTextLayout(timeMain.c_str(), static_cast<UINT32>(timeMain.size()),
                                         clockTimeFmt_.Get(), wDip, 400.0f, tLayout.GetAddressOf());
        DWRITE_TEXT_METRICS tm{};
        if (tLayout) tLayout->GetMetrics(&tm);

        Microsoft::WRL::ComPtr<IDWriteTextLayout> aLayout;
        DWRITE_TEXT_METRICS am{};
        float totalTimeW = tm.widthIncludingTrailingWhitespace;
        if (!timeSuffix.empty() && clockAmPmFmt_) {
            dwriteFactory_->CreateTextLayout(timeSuffix.c_str(), static_cast<UINT32>(timeSuffix.size()),
                                             clockAmPmFmt_.Get(), wDip, 200.0f, aLayout.GetAddressOf());
            if (aLayout) {
                aLayout->GetMetrics(&am);
                totalTimeW += ampmGap + am.widthIncludingTrailingWhitespace;
            }
        }

        const float startX = (wDip - totalTimeW) * 0.5f;
        if (tLayout) {
            DrawTextWithShadow(tLayout.Get(), startX, curY,
                               D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f), shadowAlpha, br.Get());
        }
        if (aLayout) {
            // Align AM/PM near the visual baseline of the large time digits
            const float amY = curY + std::max(0.0f, tm.height - am.height - 10.0f * s);
            DrawTextWithShadow(aLayout.Get(), startX + tm.widthIncludingTrailingWhitespace + ampmGap, amY,
                               D2D1::ColorF(0.94f, 0.95f, 0.98f, 0.82f), shadowAlpha, br.Get());
        }
        curY += tm.height + gapDate;
    }

    // 3. Date line
    if (!dateStr.empty() && clockDateFmt_ && br) {
        Microsoft::WRL::ComPtr<IDWriteTextLayout> dLayout;
        dwriteFactory_->CreateTextLayout(dateStr.c_str(), static_cast<UINT32>(dateStr.size()),
                                         clockDateFmt_.Get(), wDip, 200.0f, dLayout.GetAddressOf());
        if (dLayout) {
            DWRITE_TEXT_METRICS m{};
            dLayout->GetMetrics(&m);
            const float x = (wDip - m.widthIncludingTrailingWhitespace) * 0.5f;
            DrawTextWithShadow(dLayout.Get(), x, curY,
                               D2D1::ColorF(0.94f, 0.95f, 0.98f, 0.84f), shadowAlpha, br.Get());
        }
    }

    const HRESULT hr = dcTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        dcTarget_.Reset();
        InitD2D();
        return;
    }

    RECT wr{};
    GetWindowRect(clockHwnd_, &wr);
    POINT dstPt{wr.left, wr.top};
    SIZE winSz{wPx, hPx};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(clockHwnd_, nullptr, &dstPt, &winSz, clockBuf_.memDc, &srcPt, 0, &bf, ULW_ALPHA);
}

void DesktopWidgets::SampleSystemMetrics() {
    // CPU usage via GetSystemTimes delta
    FILETIME idleFt{}, kernelFt{}, userFt{};
    if (GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
        const uint64_t idle = FileTimeToU64(idleFt);
        const uint64_t kernel = FileTimeToU64(kernelFt);
        const uint64_t user = FileTimeToU64(userFt);
        if (hasPrevCpuTimes_) {
            const uint64_t dIdle = idle - prevIdleTime_;
            const uint64_t dKernel = kernel - prevKernelTime_;
            const uint64_t dUser = user - prevUserTime_;
            const uint64_t dTotal = dKernel + dUser;
            if (dTotal > 0 && dTotal >= dIdle) {
                const double busyPct = static_cast<double>(dTotal - dIdle) * 100.0 / static_cast<double>(dTotal);
                sysSample_.cpuPct = std::clamp(static_cast<int>(std::lround(busyPct)), 0, 100);
            }
        }
        prevIdleTime_ = idle;
        prevKernelTime_ = kernel;
        prevUserTime_ = user;
        hasPrevCpuTimes_ = true;
    }

    // RAM usage via GlobalMemoryStatusEx
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        sysSample_.ramPct = std::clamp(static_cast<int>(ms.dwMemoryLoad), 0, 100);
    }

    // Battery / Power via GetSystemPowerStatus
    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        sysSample_.acOnline = (sps.ACLineStatus == 1);
        const bool noBat = ((sps.BatteryFlag & 128) != 0) || (sps.BatteryLifePercent == 255);
        sysSample_.hasBattery = !noBat;
        sysSample_.batteryPct = noBat ? 100 : std::clamp(static_cast<int>(sps.BatteryLifePercent), 0, 100);
    }
}

void DesktopWidgets::UpdateSysMonLayoutAndRender(bool forceReposition) {
    if (!sysMonHwnd_) return;

    const int metricCount = (config_.sysMonShowCpu ? 1 : 0) +
                            (config_.sysMonShowRam ? 1 : 0) +
                            (config_.sysMonShowBattery ? 1 : 0);
    const bool shouldShow = config_.enabled && config_.sysMonEnabled && metricCount > 0;
    if (!shouldShow) {
        if (IsWindowVisible(sysMonHwnd_)) {
            ShowWindow(sysMonHwnd_, SW_HIDE);
        }
        return;
    }

    EnsureSysMonTextFormats();

    const float s = config_.sysMonScale;
    const float padX = 16.0f * s;
    const float padY = 12.0f * s;
    const float colW = 78.0f * s;
    const float colGap = 20.0f * s;
    const float contentW = static_cast<float>(metricCount) * colW +
                           static_cast<float>(std::max(0, metricCount - 1)) * colGap;
    const float contentH = 28.0f * s;

    const float newW = std::ceil(contentW + padX * 2.0f);
    const float newH = std::ceil(contentH + padY * 2.0f);
    const bool sizeChanged = (std::abs(newW - sysMonWinWidthDip_) > 0.5f ||
                              std::abs(newH - sysMonWinHeightDip_) > 0.5f);
    sysMonWinWidthDip_ = newW;
    sysMonWinHeightDip_ = newH;

    if (forceReposition || sizeChanged || !IsWindowVisible(sysMonHwnd_)) {
        const int wPx = ToPx(sysMonWinWidthDip_, sysMonDpi_);
        const int hPx = ToPx(sysMonWinHeightDip_, sysMonDpi_);

        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(mon, &mi);
        const int workW = std::max(1, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
        const int workH = std::max(1, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));

        const int centerX = mi.rcWork.left + static_cast<int>(std::lround(workW * config_.sysMonPosXPct));
        const int centerY = mi.rcWork.top + static_cast<int>(std::lround(workH * config_.sysMonPosYPct));
        const int xPx = std::clamp(centerX - wPx / 2, static_cast<int>(mi.rcWork.left),
                                   std::max(static_cast<int>(mi.rcWork.left), static_cast<int>(mi.rcWork.right) - wPx));
        const int yPx = std::clamp(centerY - hPx / 2, static_cast<int>(mi.rcWork.top),
                                   std::max(static_cast<int>(mi.rcWork.top), static_cast<int>(mi.rcWork.bottom) - hPx));

        SetWindowPos(sysMonHwnd_, HWND_BOTTOM, xPx, yPx, wPx, hPx,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOSENDCHANGING);
    }

    RenderSysMon();
    ApplyDesktopZOrder();
}

void DesktopWidgets::RenderSysMon() {
    if (!sysMonHwnd_ || !dcTarget_ || !sysLabelFmt_ || !sysValueFmt_) return;

    struct MetricItem {
        const wchar_t* label;
        std::wstring valueStr;
        int pct;
        int kindIdx;
    };
    std::vector<MetricItem> metrics;
    metrics.reserve(3);
    wchar_t valBuf[16]{};

    if (config_.sysMonShowCpu) {
        swprintf_s(valBuf, L"%d%%", sysSample_.cpuPct);
        metrics.push_back({L"CPU", valBuf, sysSample_.cpuPct, 0});
    }
    if (config_.sysMonShowRam) {
        swprintf_s(valBuf, L"%d%%", sysSample_.ramPct);
        metrics.push_back({L"RAM", valBuf, sysSample_.ramPct, 1});
    }
    if (config_.sysMonShowBattery) {
        if (sysSample_.hasBattery) {
            swprintf_s(valBuf, L"%d%%", sysSample_.batteryPct);
            metrics.push_back({sysSample_.acOnline ? L"CHG" : L"BAT", valBuf, sysSample_.batteryPct, 2});
        } else {
            metrics.push_back({L"PWR", L"AC", 100, 2});
        }
    }
    if (metrics.empty()) return;

    const int wPx = ToPx(sysMonWinWidthDip_, sysMonDpi_);
    const int hPx = ToPx(sysMonWinHeightDip_, sysMonDpi_);
    if (!sysMonBuf_.Ensure(wPx, hPx)) return;

    const RECT bindRect{0, 0, wPx, hPx};
    dcTarget_->SetDpi(static_cast<float>(sysMonDpi_), static_cast<float>(sysMonDpi_));
    if (FAILED(dcTarget_->BindDC(sysMonBuf_.memDc, &bindRect))) return;

    dcTarget_->BeginDraw();
    dcTarget_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    dcTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

    const float s = config_.sysMonScale;
    const float wDip = sysMonWinWidthDip_;
    const float hDip = sysMonWinHeightDip_;

    if (br) {
        const D2D1_RECT_F pillR = D2D1::RectF(1.5f, 1.5f, std::max(3.5f, wDip - 1.5f), std::max(3.5f, hDip - 1.5f));
        const float minDim = std::min(pillR.right - pillR.left, pillR.bottom - pillR.top);
        const float rad = std::min(14.0f * s, minDim * 0.5f);

        if (config_.sysMonShowBg) {
            const float bgAlpha = 0.62f;
            br->SetColor(D2D1::ColorF(12.0f / 255.0f, 13.0f / 255.0f, 16.0f / 255.0f, bgAlpha));
            dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(pillR, rad, rad), br.Get());
            br->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
            dcTarget_->DrawRoundedRectangle(D2D1::RoundedRect(pillR, rad, rad), br.Get(), 1.0f);
        } else {
            // Invisible alpha=1/255 hit rect so dragging & right-clicking work anywhere on the widget.
            br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f / 255.0f));
            dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(pillR, rad, rad), br.Get());
        }
    }

    const float padX = 16.0f * s;
    const float padY = 12.0f * s;
    const float colW = 78.0f * s;
    const float colGap = 20.0f * s;
    const float textRowH = 16.0f * s;
    const float barH = 3.5f * s;
    const float barY = padY + textRowH + 6.5f * s;
    const float barRad = barH * 0.5f;

    for (size_t i = 0; i < metrics.size(); ++i) {
        const float colL = padX + static_cast<float>(i) * (colW + colGap);
        const float colR = colL + colW;

        // Subtle hairline divider between columns
        if (i > 0 && br) {
            const float divX = colL - colGap * 0.5f;
            br->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, config_.sysMonShowBg ? 0.11f : 0.22f));
            dcTarget_->DrawLine(D2D1::Point2F(divX, padY + 2.0f * s),
                                D2D1::Point2F(divX, hDip - padY - 2.0f * s), br.Get(), 1.0f);
        }

        const D2D1_RECT_F textR = D2D1::RectF(colL, padY, colR, padY + textRowH);

        if (br) {
            if (!config_.sysMonShowBg) {
                // Crisp shadow when rendered directly over wallpaper
                const D2D1_RECT_F shR = D2D1::RectF(textR.left, textR.top + 1.0f, textR.right, textR.bottom + 1.0f);
                br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f));
                dcTarget_->DrawTextW(metrics[i].label, static_cast<UINT32>(wcslen(metrics[i].label)),
                                     sysLabelFmt_.Get(), shR, br.Get());
                dcTarget_->DrawTextW(metrics[i].valueStr.c_str(), static_cast<UINT32>(metrics[i].valueStr.size()),
                                     sysValueFmt_.Get(), shR, br.Get());
            }

            // Label (left)
            br->SetColor(D2D1::ColorF(0.92f, 0.94f, 0.98f, 0.65f));
            dcTarget_->DrawTextW(metrics[i].label, static_cast<UINT32>(wcslen(metrics[i].label)),
                                 sysLabelFmt_.Get(), textR, br.Get());

            // Value (right)
            br->SetColor(D2D1::ColorF(0.98f, 0.98f, 1.0f, 0.97f));
            dcTarget_->DrawTextW(metrics[i].valueStr.c_str(), static_cast<UINT32>(metrics[i].valueStr.size()),
                                 sysValueFmt_.Get(), textR, br.Get());

            // Progress bar track
            const D2D1_RECT_F trackR = D2D1::RectF(colL, barY, colR, barY + barH);
            if (!config_.sysMonShowBg) {
                br->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.45f));
                dcTarget_->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(trackR.left, trackR.top + 1.0f, trackR.right, trackR.bottom + 1.0f),
                                      barRad, barRad),
                    br.Get());
            }
            br->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
            dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(trackR, barRad, barRad), br.Get());

            // Progress bar fill
            const float fillFrac = std::clamp(static_cast<float>(metrics[i].pct) / 100.0f, 0.0f, 1.0f);
            const float fillW = std::max(barH, colW * fillFrac);
            if (metrics[i].pct > 0) {
                const D2D1_RECT_F fillR = D2D1::RectF(colL, barY, std::min(colR, colL + fillW), barY + barH);
                br->SetColor(MetricAccentColor(metrics[i].pct, metrics[i].kindIdx,
                                               sysSample_.acOnline, sysSample_.hasBattery));
                dcTarget_->FillRoundedRectangle(D2D1::RoundedRect(fillR, barRad, barRad), br.Get());
            }
        }
    }

    const HRESULT hr = dcTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        dcTarget_.Reset();
        InitD2D();
        return;
    }

    RECT wr{};
    GetWindowRect(sysMonHwnd_, &wr);
    POINT dstPt{wr.left, wr.top};
    SIZE winSz{wPx, hPx};
    POINT srcPt{0, 0};
    BLENDFUNCTION bf{};
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(sysMonHwnd_, nullptr, &dstPt, &winSz, sysMonBuf_.memDc, &srcPt, 0, &bf, ULW_ALPHA);
}

void DesktopWidgets::OpenWidgetSettings() const {
    wchar_t modPath[MAX_PATH]{};
    GetModuleFileNameW(hInstance_, modPath, MAX_PATH);
    std::wstring dir(modPath);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash + 1);
    const std::wstring appExe = dir + L"ModernStart.exe";
    ShellExecuteW(nullptr, L"open", appExe.c_str(), L"--widgets", dir.c_str(), SW_SHOWNORMAL);
}

void DesktopWidgets::NotifyConfigReload() const {
    if (HANDLE hEvent = OpenEventW(EVENT_MODIFY_STATE, FALSE, kReloadConfigEventName)) {
        SetEvent(hEvent);
        CloseHandle(hEvent);
    }
}

void DesktopWidgets::ShowContextMenu(HWND ownerHwnd, WidgetKind kind, POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, kCmdWidgetSettings, L"Widget settings...");
    AppendMenuW(hMenu, MF_STRING | (config_.lockPosition ? MF_CHECKED : MF_UNCHECKED), kCmdLockPosition, L"Lock position");
    AppendMenuW(hMenu, MF_STRING, kCmdCenterHorizontally, L"Center horizontally");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, kCmdHideWidget, L"Hide widget");

    SetForegroundWindow(ownerHwnd);
    const UINT cmd = TrackPopupMenu(hMenu, TPM_RIGHTBUTTON | TPM_RETURNCMD, screenPt.x, screenPt.y, 0, ownerHwnd, nullptr);
    DestroyMenu(hMenu);

    if (cmd == kCmdWidgetSettings) {
        OpenWidgetSettings();
    } else if (cmd == kCmdLockPosition) {
        config_.LoadFromRegistry();
        config_.lockPosition = !config_.lockPosition;
        config_.SaveToRegistry();
        NotifyConfigReload();
    } else if (cmd == kCmdCenterHorizontally) {
        config_.LoadFromRegistry();
        if (kind == WidgetKind::Clock) {
            config_.clockPosXPct = 0.50f;
            WidgetConfig::SaveClockPositionToRegistry(config_.clockPosXPct, config_.clockPosYPct);
            UpdateClockLayoutAndRender(true);
        } else {
            config_.sysMonPosXPct = 0.50f;
            WidgetConfig::SaveSysMonPositionToRegistry(config_.sysMonPosXPct, config_.sysMonPosYPct);
            UpdateSysMonLayoutAndRender(true);
        }
    } else if (cmd == kCmdHideWidget) {
        config_.LoadFromRegistry();
        if (kind == WidgetKind::Clock) {
            config_.clockWidgetEnabled = false;
            config_.SaveToRegistry();
            UpdateClockLayoutAndRender(true);
        } else {
            config_.sysMonEnabled = false;
            config_.SaveToRegistry();
            UpdateSysMonLayoutAndRender(true);
        }
        UpdateTickTimer();
    }
    ApplyDesktopZOrder();
}

LRESULT CALLBACK DesktopWidgets::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DesktopWidgets* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DesktopWidgets*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<DesktopWidgets*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    const WidgetKind kind = (hwnd == self->sysMonHwnd_) ? WidgetKind::SysMon : WidgetKind::Clock;
    return self->HandleMessage(hwnd, kind, msg, wParam, lParam);
}

LRESULT DesktopWidgets::HandleMessage(HWND hwnd, WidgetKind kind, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_WINDOWPOSCHANGING:
        ApplyWindowPosChangingZOrder(hwnd, reinterpret_cast<WINDOWPOS*>(lParam));
        return 0;

    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        const UINT d = GetDpiForWindow(hwnd);
        if (d > 0) {
            if (kind == WidgetKind::Clock) {
                clockDpi_ = static_cast<int>(d);
            } else {
                sysMonDpi_ = static_cast<int>(d);
            }
        }
        if (kind == WidgetKind::Clock) {
            UpdateClockLayoutAndRender(true);
        } else {
            UpdateSysMonLayoutAndRender(true);
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kDesktopWidgetsTickTimerId) {
            ApplyDesktopZOrder();
            if (config_.enabled && config_.clockWidgetEnabled) {
                UpdateClockLayoutAndRender(false);
            }
            if (config_.enabled && config_.sysMonEnabled) {
                SampleSystemMetrics();
                RenderSysMon();
            }
        }
        return 0;

    case WM_LBUTTONDOWN:
        if (!config_.lockPosition) {
            mouseDown_ = true;
            dragging_ = false;
            dragHwnd_ = hwnd;
            GetCursorPos(&dragStartScreen_);
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            dragStartWinPos_ = POINT{wr.left, wr.top};
            SetCapture(hwnd);
        }
        return 0;

    case WM_MOUSEMOVE:
        if (mouseDown_ && dragHwnd_ == hwnd && !config_.lockPosition) {
            POINT cur{};
            GetCursorPos(&cur);
            const int dx = cur.x - dragStartScreen_.x;
            const int dy = cur.y - dragStartScreen_.y;
            if (!dragging_ && (std::abs(dx) > 4 || std::abs(dy) > 4)) {
                dragging_ = true;
            }
            if (dragging_) {
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                const int d = (hwnd == clockHwnd_) ? clockDpi_ : sysMonDpi_;
                const POINT snapped = WidgetConfig::SnapDragPosition(
                    dragStartWinPos_.x + dx, dragStartWinPos_.y + dy,
                    wr.right - wr.left, wr.bottom - wr.top, d, config_.snapToGrid, config_.gridSizeDip);
                SetWindowPos(hwnd, HWND_BOTTOM, snapped.x, snapped.y,
                             0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOZORDER);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (mouseDown_ && dragHwnd_ == hwnd) {
            const bool wasDragging = dragging_;
            mouseDown_ = false;
            dragging_ = false;
            dragHwnd_ = nullptr;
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
                const float pctX = std::clamp(static_cast<float>(cx - mi.rcWork.left) / static_cast<float>(workW), 0.05f, 0.95f);
                const float pctY = std::clamp(static_cast<float>(cy - mi.rcWork.top) / static_cast<float>(workH), 0.04f, 0.92f);

                config_.LoadFromRegistry();
                if (kind == WidgetKind::Clock) {
                    config_.clockPosXPct = pctX;
                    config_.clockPosYPct = pctY;
                    WidgetConfig::SaveClockPositionToRegistry(pctX, pctY);
                } else {
                    config_.sysMonPosXPct = pctX;
                    config_.sysMonPosYPct = pctY;
                    WidgetConfig::SaveSysMonPositionToRegistry(pctX, pctY);
                }
            }
            ApplyDesktopZOrder();
        }
        return 0;

    case WM_CAPTURECHANGED:
        mouseDown_ = false;
        dragging_ = false;
        dragHwnd_ = nullptr;
        return 0;

    case WM_RBUTTONUP: {
        POINT pt{};
        GetCursorPos(&pt);
        ShowContextMenu(hwnd, kind, pt);
        return 0;
    }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace nsm
