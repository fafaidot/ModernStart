#pragma once

#include "common/Config.h"

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace nsm {

// Replaces the visual appearance of classic Win32 context menus (#32768) inside explorer.exe
// (Desktop, File Explorer, shell extensions, submenus) with ModernStart's full frosted glass
// aesthetic: live Acrylic/Mica backdrop across the entire menu, rounded corners, bold DirectWrite
// typography, rounded pill hover highlights, subtle separators, and preserved native icons/submenus.
class ContextMenuStyler {
public:
    ContextMenuStyler() = default;
    ~ContextMenuStyler();

    ContextMenuStyler(const ContextMenuStyler&) = delete;
    ContextMenuStyler& operator=(const ContextMenuStyler&) = delete;

    bool Initialize(HINSTANCE hInstance, bool inExplorerProcess, const MenuConfig& menuCfg, const ContextMenuConfig& ctxCfg);
    void Shutdown();
    void ApplyConfig(const MenuConfig& menuCfg, const ContextMenuConfig& ctxCfg);

private:
    static void CALLBACK WinEventProc(
        HWINEVENTHOOK hook, DWORD event, HWND hwnd,
        LONG idObject, LONG idChild, DWORD eventThread, DWORD eventTime);

    static LRESULT CALLBACK TrampolineCallWndProc(int nCode, WPARAM wParam, LPARAM lParam);

    static LRESULT CALLBACK MenuSubclassProc(
        HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
        UINT_PTR uIdSubclass, DWORD_PTR dwRefData);

    bool EnsureD2DResources();
    void AttachToMenuWindow(HWND hwnd);
    void ApplyBackdropToMenu(HWND hwnd) const;
    void PaintModernMenu(HWND hwnd, HDC targetDc);

    static ContextMenuStyler* s_instance;

    bool inExplorerProcess_ = false;
    std::atomic<bool> shuttingDown_{false};
    HWINEVENTHOOK popupHook_ = nullptr;
    HWINEVENTHOOK showHook_ = nullptr;
    UINT msgInstallSubclass_ = 0;
    HWND pendingMenuHwnd_ = nullptr;
    HHOOK trampolineHook_ = nullptr;

    ContextMenuConfig EffectiveConfig() const;

    mutable std::mutex cfgMutex_;
    MenuConfig menuConfig_{};
    ContextMenuConfig ctxConfig_{};

    struct CachedMenuIcons {
        int width = 0;
        int height = 0;
        std::vector<uint8_t> premulBgra;
    };

    std::mutex paintMutex_;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> dcRenderTarget_;
    float cachedRtDpi_ = 0.0f;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtItem_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtAccel_;
    bool cachedBoldText_ = true;
    int cachedDensity_ = 1;

    std::mutex iconCacheMutex_;
    std::unordered_map<HWND, CachedMenuIcons> iconCache_;
};

} // namespace nsm
