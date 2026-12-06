#pragma once

#include "common/Config.h"

#include <DispatcherQueue.h>
#include <dxgi1_2.h>
#include <windows.h>
#include <windows.ui.composition.desktop.h>
#include <windows.ui.composition.h>
#include <windows.ui.composition.interop.h>
#include <wrl/client.h>

#include <memory>

namespace nsm {

struct CompositionWindowSlot {
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::Desktop::IDesktopWindowTarget> target;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::IContainerVisual> rootContainer;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::IVisual> rootVisual;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositionRoundedRectangleGeometry> roundedGeo;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ISpriteVisual> backdropSprite;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::IVisual> backdropVisual;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ISpriteVisual> uiSprite;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::IVisual> uiVisual;
    BackdropStyle activeBackdrop = BackdropStyle::Solid;
    bool backdropBound = false;
};

class CompositionHost {
public:
    CompositionHost() = default;
    ~CompositionHost();

    CompositionHost(const CompositionHost&) = delete;
    CompositionHost& operator=(const CompositionHost&) = delete;

    bool Initialize();
    void Shutdown();
    bool IsAvailable() const noexcept { return available_; }

    bool CreateWindowSlot(HWND hwnd, IDXGISwapChain1* swapChain, float widthPx, float heightPx,
                          float radiusPx, BackdropStyle backdrop,
                          std::unique_ptr<CompositionWindowSlot>& outSlot);

    void UpdateSlot(CompositionWindowSlot* slot, BackdropStyle backdrop,
                    float widthPx, float heightPx, float radiusPx, float opacity);

private:
    bool BuildBlurBrush(float blurStdDev, Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositionBrush>& outBrush);

    bool available_ = false;
    bool roInitialized_ = false;

    Microsoft::WRL::ComPtr<ABI::Windows::System::IDispatcherQueueController> dqController_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositor> compositor_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositor3> compositor3_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositor5> compositor5_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositor6> compositor6_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositorInterop> compositorInterop_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::Desktop::ICompositorDesktopInterop> desktopInterop_;

    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositionBrush> acrylicBrush_;
    Microsoft::WRL::ComPtr<ABI::Windows::UI::Composition::ICompositionBrush> micaBrush_;
};

} // namespace nsm
