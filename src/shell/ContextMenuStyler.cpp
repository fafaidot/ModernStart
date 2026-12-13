#include "shell/ContextMenuStyler.h"

#include <commctrl.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace nsm {

namespace {

thread_local bool s_inSelfPrintClient = false;

constexpr UINT_PTR kContextMenuSubclassId = 0x4E534D43ULL; // "NSMC"
constexpr UINT kMsgMnGetHMenu = 0x01E1;
constexpr UINT kMsgMnSelectItem = 0x01E5;

enum WINDOWCOMPOSITIONATTRIB {
    WCA_ACCENT_POLICY = 19,
};

enum ACCENT_STATE {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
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

struct MenuPalette {
    bool isLight = false;
    uint8_t bgR = 26, bgG = 26, bgB = 29;
    uint8_t textR = 244, textG = 244, textB = 248;
    uint8_t mutedR = 148, mutedG = 152, mutedB = 162;
    uint8_t accentR = 0, accentG = 120, accentB = 212;
    uint8_t hoverBase = 255;
};

MenuPalette GetMenuPalette(ThemePreset theme) {
    switch (theme) {
    case ThemePreset::Charcoal:
        return {false, 26, 26, 29, 244, 244, 248, 148, 152, 162, 0, 120, 212, 255};
    case ThemePreset::Obsidian:
        return {false, 12, 12, 16, 246, 248, 252, 140, 146, 160, 59, 130, 246, 255};
    case ThemePreset::Slate:
        return {false, 30, 38, 48, 242, 246, 252, 150, 164, 178, 6, 182, 212, 255};
    case ThemePreset::Midnight:
        return {false, 18, 22, 40, 242, 244, 255, 148, 154, 184, 99, 102, 241, 255};
    case ThemePreset::Light:
        return {true, 250, 250, 252, 18, 20, 24, 92, 96, 106, 0, 103, 192, 0};
    }
    return {false, 26, 26, 29, 244, 244, 248, 148, 152, 162, 0, 120, 212, 255};
}

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::clamp(a, 0.0f, 1.0f));
}

bool IsClassicPopupMenuWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    wchar_t cls[32]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) <= 0) return false;
    return wcscmp(cls, L"#32768") == 0;
}

std::wstring StripMnemonicAndAccel(const std::wstring& raw, std::wstring& outAccel) {
    outAccel.clear();
    std::wstring mainPart = raw;
    const size_t tabPos = raw.find(L'\t');
    if (tabPos != std::wstring::npos) {
        mainPart = raw.substr(0, tabPos);
        outAccel = raw.substr(tabPos + 1);
    }
    std::wstring clean;
    clean.reserve(mainPart.size());
    for (size_t i = 0; i < mainPart.size(); ++i) {
        if (mainPart[i] == L'&') {
            if (i + 1 < mainPart.size() && mainPart[i + 1] == L'&') {
                clean.push_back(L'&');
                ++i;
            }
            continue;
        }
        clean.push_back(mainPart[i]);
    }
    return clean;
}

// Alpha-over blends a source pixel (with computed alpha a) onto a premultiplied BGRA destination pixel.
inline void BlendOverPremul(uint8_t* dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) return;
    if (sa == 255) {
        dst[0] = sb;
        dst[1] = sg;
        dst[2] = sr;
        dst[3] = 255;
        return;
    }
    const uint32_t invA = 255u - sa;
    const uint32_t psb = (static_cast<uint32_t>(sb) * sa) / 255u;
    const uint32_t psg = (static_cast<uint32_t>(sg) * sa) / 255u;
    const uint32_t psr = (static_cast<uint32_t>(sr) * sa) / 255u;
    dst[0] = static_cast<uint8_t>(std::min(255u, psb + (static_cast<uint32_t>(dst[0]) * invA) / 255u));
    dst[1] = static_cast<uint8_t>(std::min(255u, psg + (static_cast<uint32_t>(dst[1]) * invA) / 255u));
    dst[2] = static_cast<uint8_t>(std::min(255u, psr + (static_cast<uint32_t>(dst[2]) * invA) / 255u));
    dst[3] = static_cast<uint8_t>(std::min(255u, static_cast<uint32_t>(sa) + (static_cast<uint32_t>(dst[3]) * invA) / 255u));
}

int GetHighlightedMenuItem(HWND hwnd) {
    HMENU hMenu = reinterpret_cast<HMENU>(SendMessageW(hwnd, kMsgMnGetHMenu, 0, 0));
    if (!hMenu) return -1;
    const int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; ++i) {
        const UINT st = GetMenuState(hMenu, static_cast<UINT>(i), MF_BYPOSITION);
        if (st != static_cast<UINT>(-1) && (st & MF_HILITE) != 0) {
            return i;
        }
    }
    return -1;
}

} // namespace

ContextMenuStyler* ContextMenuStyler::s_instance = nullptr;

ContextMenuStyler::~ContextMenuStyler() {
    Shutdown();
}

bool ContextMenuStyler::EnsureD2DResources() {
    if (!d2dFactory_) {
        D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, d2dFactory_.GetAddressOf());
    }
    if (!dwriteFactory_) {
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf()));
    }
    return d2dFactory_ != nullptr && dwriteFactory_ != nullptr;
}

bool ContextMenuStyler::Initialize(HINSTANCE, bool inExplorerProcess, const MenuConfig& menuCfg, const ContextMenuConfig& ctxCfg) {
    Shutdown();
    inExplorerProcess_ = inExplorerProcess;
    shuttingDown_.store(false);
    {
        std::lock_guard<std::mutex> lock(cfgMutex_);
        menuConfig_ = menuCfg;
        ctxConfig_ = ctxCfg;
    }

    if (!inExplorerProcess_) {
        return true;
    }

    EnsureD2DResources();
    s_instance = this;
    msgInstallSubclass_ = RegisterWindowMessageW(L"ModernStart_InstallCtxMenuSubclass_v1");

    const DWORD pid = GetCurrentProcessId();
    popupHook_ = SetWinEventHook(
        EVENT_SYSTEM_MENUPOPUPSTART, EVENT_SYSTEM_MENUPOPUPSTART,
        nullptr, &ContextMenuStyler::WinEventProc,
        pid, 0, WINEVENT_OUTOFCONTEXT);

    showHook_ = SetWinEventHook(
        EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW,
        nullptr, &ContextMenuStyler::WinEventProc,
        pid, 0, WINEVENT_OUTOFCONTEXT);

    return popupHook_ != nullptr || showHook_ != nullptr;
}

void ContextMenuStyler::Shutdown() {
    shuttingDown_.store(true);
    if (popupHook_) {
        UnhookWinEvent(popupHook_);
        popupHook_ = nullptr;
    }
    if (showHook_) {
        UnhookWinEvent(showHook_);
        showHook_ = nullptr;
    }
    if (trampolineHook_) {
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
    pendingMenuHwnd_ = nullptr;
    {
        std::lock_guard<std::mutex> lock(iconCacheMutex_);
        iconCache_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(paintMutex_);
        dcRenderTarget_.Reset();
        cachedRtDpi_ = 0.0f;
        fmtItem_.Reset();
        fmtAccel_.Reset();
        dwriteFactory_.Reset();
        d2dFactory_.Reset();
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

void ContextMenuStyler::ApplyConfig(const MenuConfig& menuCfg, const ContextMenuConfig& ctxCfg) {
    std::lock_guard<std::mutex> lock(cfgMutex_);
    menuConfig_ = menuCfg;
    ctxConfig_ = ctxCfg;
}

ContextMenuConfig ContextMenuStyler::EffectiveConfig() const {
    std::lock_guard<std::mutex> lock(cfgMutex_);
    ContextMenuConfig eff = ctxConfig_;
    if (eff.syncWithMenu) {
        eff.backdrop = menuConfig_.backdrop;
        eff.theme = menuConfig_.theme;
        eff.border = menuConfig_.border;
        eff.tintOpacity = menuConfig_.tintOpacity;
        eff.cornerRadiusDip = menuConfig_.windowRadiusDip;
    }
    eff.theme = MenuConfig::ResolveAutoTheme(eff.theme, menuConfig_.autoTheme);
    eff.Clamp();
    return eff;
}

void CALLBACK ContextMenuStyler::WinEventProc(
    HWINEVENTHOOK, DWORD event, HWND hwnd,
    LONG idObject, LONG idChild, DWORD, DWORD) {

    ContextMenuStyler* self = s_instance;
    if (!self || self->shuttingDown_.load()) return;
    if (idChild != CHILDID_SELF) return;
    if (event == EVENT_SYSTEM_MENUPOPUPSTART) {
        if (idObject != OBJID_MENU && idObject != OBJID_WINDOW) return;
    } else if (event == EVENT_OBJECT_SHOW) {
        if (idObject != OBJID_WINDOW) return;
    } else {
        return;
    }
    if (!IsClassicPopupMenuWindow(hwnd)) return;
    if (!self->EffectiveConfig().enabled) return;

    self->AttachToMenuWindow(hwnd);
}

LRESULT CALLBACK ContextMenuStyler::TrampolineCallWndProc(int nCode, WPARAM wParam, LPARAM lParam) {
    ContextMenuStyler* self = s_instance;
    if (nCode >= 0 && self && lParam && !self->shuttingDown_.load()) {
        const auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lParam);
        if (cwp->hwnd == self->pendingMenuHwnd_ && cwp->message == self->msgInstallSubclass_) {
            DWORD_PTR existingRef = 0;
            if (!GetWindowSubclass(cwp->hwnd, &ContextMenuStyler::MenuSubclassProc, kContextMenuSubclassId, &existingRef)) {
                SetWindowSubclass(cwp->hwnd, &ContextMenuStyler::MenuSubclassProc,
                                  kContextMenuSubclassId, reinterpret_cast<DWORD_PTR>(self));
            }
            InvalidateRect(cwp->hwnd, nullptr, TRUE);
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void ContextMenuStyler::AttachToMenuWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || shuttingDown_.load()) return;

    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || tid == 0) return;

    ApplyBackdropToMenu(hwnd);

    if (tid == GetCurrentThreadId()) {
        DWORD_PTR existingRef = 0;
        if (!GetWindowSubclass(hwnd, &ContextMenuStyler::MenuSubclassProc, kContextMenuSubclassId, &existingRef)) {
            SetWindowSubclass(hwnd, &ContextMenuStyler::MenuSubclassProc,
                              kContextMenuSubclassId, reinterpret_cast<DWORD_PTR>(this));
        }
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
        return;
    }

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ContextMenuStyler::TrampolineCallWndProc), &hMod);

    pendingMenuHwnd_ = hwnd;
    trampolineHook_ = SetWindowsHookExW(WH_CALLWNDPROC, &ContextMenuStyler::TrampolineCallWndProc, hMod, tid);
    if (trampolineHook_) {
        SendMessageTimeoutW(hwnd, msgInstallSubclass_, 0, 0, SMTO_ABORTIFHUNG, 150, nullptr);
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
    pendingMenuHwnd_ = nullptr;
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
}

void ContextMenuStyler::ApplyBackdropToMenu(HWND hwnd) const {
    if (!hwnd || !IsWindow(hwnd)) return;

    const ContextMenuConfig cfg = EffectiveConfig();
    if (!cfg.enabled) return;
    const MenuPalette pal = GetMenuPalette(cfg.theme);

    const BOOL dark = pal.isLight ? FALSE : TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    const DWM_WINDOW_CORNER_PREFERENCE corner =
        (cfg.cornerRadiusDip <= 2.0f) ? DWMWCP_DONOTROUND
                                      : ((cfg.cornerRadiusDip <= 6.0f) ? DWMWCP_ROUNDSMALL : DWMWCP_ROUND);
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    COLORREF borderCol = DWMWA_COLOR_DEFAULT;
    switch (cfg.border) {
    case BorderStyle::Accent:
        borderCol = RGB(pal.accentR, pal.accentG, pal.accentB);
        break;
    case BorderStyle::Crisp:
        borderCol = pal.isLight ? RGB(195, 198, 208) : RGB(84, 88, 98);
        break;
    case BorderStyle::Subtle:
        borderCol = pal.isLight ? RGB(214, 216, 224) : RGB(58, 60, 68);
        break;
    case BorderStyle::None:
        borderCol = DWMWA_COLOR_NONE;
        break;
    }
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &borderCol, sizeof(borderCol));

    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);

    // Disable DWMWA_SYSTEMBACKDROP_TYPE (which turns opaque gray on unfocused #32768 popup menus)
    // and use WCA ACCENT_ENABLE_ACRYLICBLURBEHIND with AccentFlags=0 (no legacy square inner border)
    // so the menu stays live frosted glass with smooth DWMWA_WINDOW_CORNER_PREFERENCE rounding.
    const DWM_SYSTEMBACKDROP_TYPE sbNone = DWMSBT_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &sbNone, sizeof(sbNone));

    if (HMODULE hUser = GetModuleHandleW(L"user32.dll")) {
        auto fnAttr = reinterpret_cast<FnSetWindowCompositionAttribute>(
            GetProcAddress(hUser, "SetWindowCompositionAttribute"));
        if (fnAttr) {
            int state = ACCENT_ENABLE_ACRYLICBLURBEHIND;
            float effAlpha = std::clamp(cfg.tintOpacity, 0.16f, 0.86f);
            if (cfg.backdrop == BackdropStyle::Solid) {
                state = ACCENT_ENABLE_GRADIENT;
                effAlpha = 0.96f;
            } else if (cfg.backdrop == BackdropStyle::Clear) {
                effAlpha = std::clamp(cfg.tintOpacity * 0.40f, 0.12f, 0.34f);
            } else if (cfg.backdrop == BackdropStyle::Mica || cfg.backdrop == BackdropStyle::Tabbed) {
                effAlpha = std::clamp(cfg.tintOpacity * 0.78f + 0.14f, 0.34f, 0.78f);
            }
            if (pal.isLight && cfg.backdrop != BackdropStyle::Clear) {
                effAlpha = std::max(0.76f, effAlpha);
            }
            const DWORD a = static_cast<DWORD>(std::lround(effAlpha * 255.0f));
            const DWORD col = (a << 24) | (static_cast<DWORD>(pal.bgB) << 16) |
                              (static_cast<DWORD>(pal.bgG) << 8) | static_cast<DWORD>(pal.bgR);
            ACCENT_POLICY pol{state, 0, col, 0};
            WINDOWCOMPOSITIONATTRIBDATA data{WCA_ACCENT_POLICY, &pol, sizeof(pol)};
            fnAttr(hwnd, &data);
        }
    }
}

void ContextMenuStyler::PaintModernMenu(HWND hwnd, HDC targetDc) {
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return;
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const ContextMenuConfig cfg = EffectiveConfig();
    const MenuPalette pal = GetMenuPalette(cfg.theme);

    const UINT winDpi = GetDpiForWindow(hwnd);
    const float dpi = static_cast<float>(winDpi > 0 ? winDpi : 96);
    const float scale = dpi / 96.0f;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    // 1. Prepare clean 32-bit premultiplied output DIB for ModernStart rendering.
    void* outBits = nullptr;
    HDC outDc = CreateCompatibleDC(targetDc);
    HBITMAP outDib = outDc ? CreateDIBSection(outDc, &bmi, DIB_RGB_COLORS, &outBits, nullptr, 0) : nullptr;
    if (!outDc || !outDib || !outBits) {
        if (outDib) DeleteObject(outDib);
        if (outDc) DeleteDC(outDc);
        return;
    }
    HGDIOBJ oldOutBmp = SelectObject(outDc, outDib);
    std::memset(outBits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    auto* dstPx = static_cast<uint8_t*>(outBits);

    HMENU hMenu = reinterpret_cast<HMENU>(SendMessageW(hwnd, kMsgMnGetHMenu, 0, 0));
    const int itemCount = hMenu ? GetMenuItemCount(hMenu) : 0;

    if (hMenu && itemCount > 0) {
        std::lock_guard<std::mutex> paintLock(paintMutex_);
        if (shuttingDown_.load() || !EnsureD2DResources()) {
            SelectObject(outDc, oldOutBmp);
            DeleteObject(outDib);
            DeleteDC(outDc);
            return;
        }
        if (!dcRenderTarget_ || std::abs(cachedRtDpi_ - dpi) > 0.5f) {
            dcRenderTarget_.Reset();
            cachedRtDpi_ = dpi;
            const D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                dpi, dpi);
            d2dFactory_->CreateDCRenderTarget(&rtProps, dcRenderTarget_.GetAddressOf());
        }

        ID2D1DCRenderTarget* rt = dcRenderTarget_.Get();
        if (rt && SUCCEEDED(rt->BindDC(outDc, &rc))) {

            if (!fmtItem_ || cachedBoldText_ != cfg.boldText || cachedDensity_ != cfg.density) {
                fmtItem_.Reset();
                cachedBoldText_ = cfg.boldText;
                cachedDensity_ = cfg.density;
                const DWRITE_FONT_WEIGHT itemWeight = cfg.boldText ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_SEMI_BOLD;
                const float fontSize = (cfg.density == 0) ? 12.0f : ((cfg.density == 2) ? 14.0f : 13.0f);
                dwriteFactory_->CreateTextFormat(
                    L"Segoe UI Variable Display", nullptr, itemWeight,
                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    fontSize, L"en-us", fmtItem_.GetAddressOf());
                if (!fmtItem_) {
                    dwriteFactory_->CreateTextFormat(
                        L"Segoe UI", nullptr, itemWeight,
                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                        fontSize, L"en-us", fmtItem_.GetAddressOf());
                }
                if (fmtItem_) {
                    fmtItem_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
                    fmtItem_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    fmtItem_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                }
            }
            if (!fmtAccel_) {
                dwriteFactory_->CreateTextFormat(
                    L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                    DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    11.5f, L"en-us", fmtAccel_.GetAddressOf());
                if (fmtAccel_) {
                    fmtAccel_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                    fmtAccel_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                    fmtAccel_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                }
            }
            IDWriteTextFormat* fmtItem = fmtItem_.Get();
            IDWriteTextFormat* fmtAccel = fmtAccel_.Get();

            Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
            rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

            POINT clientOrigin{0, 0};
            ClientToScreen(hwnd, &clientOrigin);

            struct ItemRenderInfo {
                RECT localPx{};
                bool isSep = false;
                bool isHilite = false;
                bool isDisabled = false;
                bool isChecked = false;
                bool hasSubmenu = false;
                bool hasIcon = false;
                bool isOwnerDrawNoText = false;
                std::wstring label;
                std::wstring accel;
            };
            std::vector<ItemRenderInfo> items;
            items.reserve(static_cast<size_t>(itemCount));

            for (int i = 0; i < itemCount; ++i) {
                RECT sr{};
                if (!GetMenuItemRect(nullptr, hMenu, static_cast<UINT>(i), &sr)) continue;
                ItemRenderInfo info;
                info.localPx = RECT{
                    sr.left - clientOrigin.x,
                    sr.top - clientOrigin.y,
                    sr.right - clientOrigin.x,
                    sr.bottom - clientOrigin.y
                };

                wchar_t textBuf[256]{};
                MENUITEMINFOW mii{};
                mii.cbSize = sizeof(mii);
                mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_SUBMENU | MIIM_STRING | MIIM_BITMAP;
                mii.dwTypeData = textBuf;
                mii.cch = static_cast<UINT>(std::size(textBuf));
                if (!GetMenuItemInfoW(hMenu, static_cast<UINT>(i), TRUE, &mii)) continue;

                info.isSep = ((mii.fType & MFT_SEPARATOR) != 0);
                info.isHilite = ((mii.fState & MFS_HILITE) != 0);
                info.isDisabled = ((mii.fState & (MFS_DISABLED | MFS_GRAYED)) != 0);
                info.isChecked = ((mii.fState & MFS_CHECKED) != 0);
                info.hasSubmenu = (mii.hSubMenu != nullptr);
                info.hasIcon = (mii.hbmpItem != nullptr) || ((mii.fType & MFT_OWNERDRAW) != 0);

                if (!info.isSep) {
                    if (textBuf[0] != L'\0') {
                        info.label = StripMnemonicAndAccel(textBuf, info.accel);
                    } else if ((mii.fType & MFT_OWNERDRAW) != 0) {
                        info.isOwnerDrawNoText = true;
                    }
                }
                items.push_back(std::move(info));
            }

            const float wDip = static_cast<float>(w) / scale;
            const float iconColDip = 32.0f;

            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            rt->BeginDraw();
            rt->Clear(D2D1::ColorF(0, 0, 0, 0));

            for (const auto& it : items) {
                const float topDip = static_cast<float>(it.localPx.top) / scale;
                const float botDip = static_cast<float>(it.localPx.bottom) / scale;
                const float midY = (topDip + botDip) * 0.5f;

                if (it.isSep) {
                    br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, pal.isLight ? 0.14f : 0.10f));
                    rt->DrawLine(D2D1::Point2F(12.0f, midY), D2D1::Point2F(wDip - 12.0f, midY), br.Get(), 1.0f);
                    continue;
                }

                if (it.isHilite && !it.isDisabled) {
                    const float hr = std::clamp(cfg.hoverRadiusDip, 0.0f, 12.0f);
                    const float padX = (cfg.density == 0) ? 7.0f : ((cfg.density == 2) ? 3.0f : 5.0f);
                    const float padY = (cfg.density == 0) ? 2.5f : ((cfg.density == 2) ? 0.5f : 1.5f);
                    const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
                        D2D1::RectF(padX, topDip + padY, wDip - padX, botDip - padY), hr, hr);
                    br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, pal.isLight ? 0.10f : 0.12f));
                    rt->FillRoundedRectangle(pill, br.Get());
                    if (cfg.showAccentBar) {
                        const float barInsetY = (cfg.density == 0) ? 6.5f : ((cfg.density == 2) ? 4.5f : 5.5f);
                        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f));
                        rt->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(padX + 2.5f, topDip + barInsetY, padX + 5.5f, botDip - barInsetY), 1.5f, 1.5f),
                            br.Get());
                    }
                }

                if (!it.isOwnerDrawNoText && fmtItem && !it.label.empty()) {
                    const float textRight = it.hasSubmenu ? (wDip - 28.0f) : (wDip - 14.0f);
                    br->SetColor(it.isDisabled
                                     ? Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.72f)
                                     : Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                    rt->DrawTextW(it.label.c_str(), static_cast<UINT32>(it.label.size()), fmtItem,
                                  D2D1::RectF(iconColDip, topDip, textRight, botDip), br.Get());

                    if (!it.accel.empty() && fmtAccel) {
                        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.85f));
                        rt->DrawTextW(it.accel.c_str(), static_cast<UINT32>(it.accel.size()), fmtAccel,
                                      D2D1::RectF(iconColDip, topDip, textRight, botDip), br.Get());
                    }
                }

                if (it.hasSubmenu) {
                    const float cx = wDip - 16.0f;
                    br->SetColor(it.isDisabled
                                     ? Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.65f)
                                     : Rgba(pal.textR, pal.textG, pal.textB, 0.85f));
                    rt->DrawLine(D2D1::Point2F(cx - 2.5f, midY - 4.0f), D2D1::Point2F(cx + 2.0f, midY), br.Get(), 1.6f);
                    rt->DrawLine(D2D1::Point2F(cx + 2.0f, midY), D2D1::Point2F(cx - 2.5f, midY + 4.0f), br.Get(), 1.6f);
                }

                if (it.isChecked) {
                    const float cx = 19.0f;
                    br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
                    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, midY), 3.2f, 3.2f), br.Get());
                }
            }

            if (rt->EndDraw() == D2DERR_RECREATE_TARGET) {
                dcRenderTarget_.Reset();
            }

            // 2. Capture native shell-extension icons ONCE per menu HWND into a cached premultiplied layer,
            // then composite cached icons in microseconds on hover (eliminates WM_PRINTCLIENT hover lag/flicker).
            std::vector<uint8_t> cachedLayer;
            bool hasCached = false;
            {
                std::lock_guard<std::mutex> lock(iconCacheMutex_);
                auto itC = iconCache_.find(hwnd);
                if (itC != iconCache_.end() && itC->second.width == w && itC->second.height == h &&
                    itC->second.premulBgra.size() == static_cast<size_t>(w) * static_cast<size_t>(h) * 4) {
                    cachedLayer = itC->second.premulBgra;
                    hasCached = true;
                }
            }

            if (!hasCached) {
                cachedLayer.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
                void* srcBits = nullptr;
                HDC srcDc = CreateCompatibleDC(targetDc);
                HBITMAP srcDib = srcDc ? CreateDIBSection(srcDc, &bmi, DIB_RGB_COLORS, &srcBits, nullptr, 0) : nullptr;
                if (srcDc && srcDib && srcBits) {
                    HGDIOBJ oldSrcBmp = SelectObject(srcDc, srcDib);
                    std::memset(srcBits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
                    s_inSelfPrintClient = true;
                    DefSubclassProc(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(srcDc), PRF_CLIENT | PRF_ERASEBKGND);
                    s_inSelfPrintClient = false;

                    const auto* srcPx = static_cast<const uint8_t*>(srcBits);
                    const int sampleIdx = ((std::min(1, h - 1) * w) + std::min(1, w - 1)) * 4;
                    const int bgB = srcPx[sampleIdx + 0];
                    const int bgG = srcPx[sampleIdx + 1];
                    const int bgR = srcPx[sampleIdx + 2];

                    auto extractKeyedToCache = [&](int x0, int y0, int x1, int y1, int rowBgR, int rowBgG, int rowBgB) {
                        x0 = std::clamp(x0, 0, w);
                        x1 = std::clamp(x1, 0, w);
                        y0 = std::clamp(y0, 0, h);
                        y1 = std::clamp(y1, 0, h);
                        if (x1 - x0 <= 2 || y1 - y0 <= 2) return;
                        const size_t cIdx = (static_cast<size_t>(y0) * static_cast<size_t>(w) + static_cast<size_t>(x0)) * 4;
                        const int gBgB = srcPx[cIdx + 0];
                        const int gBgG = srcPx[cIdx + 1];
                        const int gBgR = srcPx[cIdx + 2];
                        for (int py = y0; py < y1; ++py) {
                            for (int px = x0; px < x1; ++px) {
                                const size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 4;
                                const int b = srcPx[idx + 0];
                                const int g = srcPx[idx + 1];
                                const int r = srcPx[idx + 2];
                                const int dRow = std::max({std::abs(b - rowBgB), std::abs(g - rowBgG), std::abs(r - rowBgR)});
                                const int dGut = std::max({std::abs(b - gBgB), std::abs(g - gBgG), std::abs(r - gBgR)});
                                const int d = std::min(dRow, dGut);
                                if (d > 14) {
                                    const uint8_t a = static_cast<uint8_t>(std::min(255, (d - 10) * 10));
                                    BlendOverPremul(cachedLayer.data() + idx, static_cast<uint8_t>(r), static_cast<uint8_t>(g), static_cast<uint8_t>(b), a);
                                }
                            }
                        }
                    };

                    const int iconLeftInset = static_cast<int>(std::lround(4.0f * scale));
                    const int iconColPx = static_cast<int>(std::lround(30.0f * scale));
                    for (const auto& it : items) {
                        if (it.isSep) continue;
                        if (!it.hasIcon && !it.isOwnerDrawNoText) continue;

                        const int sy = std::clamp<int>(static_cast<int>(it.localPx.top) + 2, 0, h - 1);
                        const int sx = std::clamp<int>(static_cast<int>(it.localPx.right) - 2, 0, w - 1);
                        const size_t sIdx = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(sx)) * 4;
                        const int rBgB = it.isHilite ? srcPx[sIdx + 0] : bgB;
                        const int rBgG = it.isHilite ? srcPx[sIdx + 1] : bgG;
                        const int rBgR = it.isHilite ? srcPx[sIdx + 2] : bgR;

                        if (it.isOwnerDrawNoText) {
                            extractKeyedToCache(it.localPx.left + 4, it.localPx.top + 1,
                                                it.localPx.right - 4, it.localPx.bottom - 1,
                                                rBgR, rBgG, rBgB);
                        } else if (!it.isChecked) {
                            extractKeyedToCache(it.localPx.left + iconLeftInset, it.localPx.top + 2,
                                                std::min<int>(static_cast<int>(it.localPx.right), static_cast<int>(it.localPx.left) + iconColPx),
                                                it.localPx.bottom - 2,
                                                rBgR, rBgG, rBgB);
                        }
                    }

                    SelectObject(srcDc, oldSrcBmp);
                }
                if (srcDib) DeleteObject(srcDib);
                if (srcDc) DeleteDC(srcDc);

                std::lock_guard<std::mutex> lock(iconCacheMutex_);
                iconCache_[hwnd] = CachedMenuIcons{w, h, cachedLayer};
            }

            // Fast premultiplied alpha-over composite of cached icon pixels onto dstPx
            const size_t totalBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
            for (size_t i = 0; i < totalBytes; i += 4) {
                const uint8_t sa = cachedLayer[i + 3];
                if (sa == 0) continue;
                if (sa == 255) {
                    dstPx[i + 0] = cachedLayer[i + 0];
                    dstPx[i + 1] = cachedLayer[i + 1];
                    dstPx[i + 2] = cachedLayer[i + 2];
                    dstPx[i + 3] = 255;
                } else {
                    const uint32_t invA = 255u - sa;
                    dstPx[i + 0] = static_cast<uint8_t>(std::min(255u, static_cast<uint32_t>(cachedLayer[i + 0]) + (static_cast<uint32_t>(dstPx[i + 0]) * invA) / 255u));
                    dstPx[i + 1] = static_cast<uint8_t>(std::min(255u, static_cast<uint32_t>(cachedLayer[i + 1]) + (static_cast<uint32_t>(dstPx[i + 1]) * invA) / 255u));
                    dstPx[i + 2] = static_cast<uint8_t>(std::min(255u, static_cast<uint32_t>(cachedLayer[i + 2]) + (static_cast<uint32_t>(dstPx[i + 2]) * invA) / 255u));
                    dstPx[i + 3] = static_cast<uint8_t>(std::min(255u, static_cast<uint32_t>(sa) + (static_cast<uint32_t>(dstPx[i + 3]) * invA) / 255u));
                }
            }
        }
    }

    BitBlt(targetDc, 0, 0, w, h, outDc, 0, 0, SRCCOPY);

    SelectObject(outDc, oldOutBmp);
    DeleteObject(outDib);
    DeleteDC(outDc);
}

LRESULT CALLBACK ContextMenuStyler::MenuSubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {

    auto* self = reinterpret_cast<ContextMenuStyler*>(dwRefData);
    if (!self || self->shuttingDown_.load()) {
        RemoveWindowSubclass(hwnd, &ContextMenuStyler::MenuSubclassProc, uIdSubclass);
        return DefSubclassProc(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_ERASEBKGND:
        return 1;

    case WM_NCPAINT: {
        HDC wdc = GetWindowDC(hwnd);
        if (wdc) {
            RECT wr{}, cr{};
            GetWindowRect(hwnd, &wr);
            GetClientRect(hwnd, &cr);
            MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&cr), 2);
            const int bw = wr.right - wr.left;
            const int bh = wr.bottom - wr.top;
            const int cl = cr.left - wr.left;
            const int ct = cr.top - wr.top;
            const int crR = cr.right - wr.left;
            const int cb = cr.bottom - wr.top;
            ExcludeClipRect(wdc, cl, ct, crR, cb);
            PatBlt(wdc, 0, 0, bw, bh, BLACKNESS);
            ReleaseDC(hwnd, wdc);
        }
        return 0;
    }

    case WM_PRINTCLIENT:
        if (!s_inSelfPrintClient && wParam) {
            self->PaintModernMenu(hwnd, reinterpret_cast<HDC>(wParam));
            return 0;
        }
        break;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (hdc) {
            self->PaintModernMenu(hwnd, hdc);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case kMsgMnSelectItem:
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
    case WM_KEYDOWN: {
        const int prevHilite = GetHighlightedMenuItem(hwnd);
        const LRESULT res = DefSubclassProc(hwnd, msg, wParam, lParam);
        const int nextHilite = GetHighlightedMenuItem(hwnd);
        if (nextHilite != prevHilite) {
            HDC hdc = GetDC(hwnd);
            if (hdc) {
                self->PaintModernMenu(hwnd, hdc);
                ReleaseDC(hwnd, hdc);
                ValidateRect(hwnd, nullptr);
            }
        }
        return res;
    }

    case WM_SHOWWINDOW:
        if (wParam == TRUE) {
            self->ApplyBackdropToMenu(hwnd);
        }
        break;

    case WM_NCDESTROY: {
        {
            std::lock_guard<std::mutex> lock(self->iconCacheMutex_);
            self->iconCache_.erase(hwnd);
        }
        RemoveWindowSubclass(hwnd, &ContextMenuStyler::MenuSubclassProc, uIdSubclass);
        break;
    }
    }

    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

int GetHighlightedMenuItem(HWND hwnd) {
    HMENU hMenu = reinterpret_cast<HMENU>(SendMessageW(hwnd, kMsgMnGetHMenu, 0, 0));
    if (!hMenu) return -1;
    const int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; ++i) {
        const UINT st = GetMenuState(hMenu, static_cast<UINT>(i), MF_BYPOSITION);
        if (st != static_cast<UINT>(-1) && (st & MF_HILITE) != 0) {
            return i;
        }
    }
    return -1;
}

} // namespace nsm
