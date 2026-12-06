#include "shell/CompositionHost.h"

#include <roapi.h>
#include <windows.foundation.h>
#include <windows.graphics.effects.h>
#include <windows.graphics.effects.interop.h>
#include <winstring.h>
#include <wrl/implements.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <cwchar>

namespace nsm {

namespace {

using namespace ABI::Windows::Foundation;
using namespace ABI::Windows::Graphics::Effects;
using namespace ABI::Windows::UI::Composition;
using namespace ABI::Windows::UI::Composition::Desktop;
using namespace Microsoft::WRL;
using namespace Microsoft::WRL::Wrappers;

constexpr GUID kClsidD2D1GaussianBlur = {
    0x1feb6d69, 0x2fe6, 0x4ac9, {0x8c, 0x58, 0x1d, 0x7f, 0x93, 0xe7, 0xa6, 0xa5}};

class GaussianBlurEffect final
    : public RuntimeClass<
          RuntimeClassFlags<WinRtClassicComMix>,
          IGraphicsEffect,
          IGraphicsEffectSource,
          IGraphicsEffectD2D1Interop> {
public:
    HRESULT RuntimeClassInitialize(
        float blurAmount,
        IGraphicsEffectSource* source,
        IPropertyValueStatics* propStatics) {
        blurAmount_ = blurAmount;
        source_ = source;
        propStatics_ = propStatics;
        return name_.Set(L"Blur");
    }

    // IGraphicsEffect
    IFACEMETHODIMP get_Name(HSTRING* name) override {
        return name_.CopyTo(name);
    }

    IFACEMETHODIMP put_Name(HSTRING name) override {
        return name_.Set(name);
    }

    // IGraphicsEffectD2D1Interop
    IFACEMETHODIMP GetEffectId(GUID* id) override {
        if (!id) return E_POINTER;
        *id = kClsidD2D1GaussianBlur;
        return S_OK;
    }

    IFACEMETHODIMP GetNamedPropertyMapping(
        LPCWSTR name, UINT* index, GRAPHICS_EFFECT_PROPERTY_MAPPING* mapping) override {
        if (!name || !index || !mapping) return E_POINTER;
        if (_wcsicmp(name, L"BlurAmount") == 0 || _wcsicmp(name, L"StandardDeviation") == 0) {
            *index = 0;
            *mapping = GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (_wcsicmp(name, L"Optimization") == 0) {
            *index = 1;
            *mapping = GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        if (_wcsicmp(name, L"BorderMode") == 0) {
            *index = 2;
            *mapping = GRAPHICS_EFFECT_PROPERTY_MAPPING_DIRECT;
            return S_OK;
        }
        return E_INVALIDARG;
    }

    IFACEMETHODIMP GetPropertyCount(UINT* count) override {
        if (!count) return E_POINTER;
        *count = 3;
        return S_OK;
    }

    IFACEMETHODIMP GetProperty(UINT index, IPropertyValue** value) override {
        if (!value || !propStatics_) return E_POINTER;
        *value = nullptr;
        ComPtr<IInspectable> insp;
        HRESULT hr = E_INVALIDARG;
        if (index == 0) {
            hr = propStatics_->CreateSingle(blurAmount_, insp.GetAddressOf());
        } else if (index == 1) {
            // D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED = 1
            hr = propStatics_->CreateUInt32(1, insp.GetAddressOf());
        } else if (index == 2) {
            // D2D1_BORDER_MODE_HARD = 1 (prevents transparent edge halo)
            hr = propStatics_->CreateUInt32(1, insp.GetAddressOf());
        }
        if (FAILED(hr) || !insp) return hr;
        return insp.CopyTo(value);
    }

    IFACEMETHODIMP GetSource(UINT index, IGraphicsEffectSource** source) override {
        if (!source) return E_POINTER;
        if (index != 0) return E_INVALIDARG;
        return source_.CopyTo(source);
    }

    IFACEMETHODIMP GetSourceCount(UINT* count) override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }

private:
    float blurAmount_ = 24.0f;
    HString name_;
    ComPtr<IGraphicsEffectSource> source_;
    ComPtr<IPropertyValueStatics> propStatics_;
};

} // namespace

CompositionHost::~CompositionHost() {
    Shutdown();
}

bool CompositionHost::Initialize() {
    if (available_) return true;

    const HRESULT roHr = RoInitialize(RO_INIT_SINGLETHREADED);
    roInitialized_ = (roHr == S_OK || roHr == S_FALSE);

    DispatcherQueueOptions dqOpts{};
    dqOpts.dwSize = sizeof(dqOpts);
    dqOpts.threadType = DQTYPE_THREAD_CURRENT;
    dqOpts.apartmentType = DQTAT_COM_STA;
    const HRESULT dqHr = CreateDispatcherQueueController(dqOpts, dqController_.GetAddressOf());
    // Note: if thread already had a DispatcherQueue, dqHr can fail while Compositor still works.
    (void)dqHr;

    ComPtr<IInspectable> insp;
    HRESULT hr = RoActivateInstance(
        HStringReference(RuntimeClass_Windows_UI_Composition_Compositor).Get(),
        insp.GetAddressOf());
    if (FAILED(hr) || !insp) {
        return false;
    }

    if (FAILED(insp.As(&compositor_)) || !compositor_) return false;
    if (FAILED(compositor_.As(&compositor3_)) || !compositor3_) return false;
    if (FAILED(compositor_.As(&compositor5_)) || !compositor5_) return false;
    if (FAILED(compositor_.As(&compositor6_)) || !compositor6_) return false;
    if (FAILED(compositor_.As(&compositorInterop_)) || !compositorInterop_) return false;
    if (FAILED(compositor_.As(&desktopInterop_)) || !desktopInterop_) return false;

    if (!BuildBlurBrush(24.0f, acrylicBrush_)) {
        Shutdown();
        return false;
    }
    if (!BuildBlurBrush(54.0f, micaBrush_)) {
        micaBrush_ = acrylicBrush_;
    }

    available_ = true;
    return true;
}

void CompositionHost::Shutdown() {
    available_ = false;
    acrylicBrush_.Reset();
    micaBrush_.Reset();
    desktopInterop_.Reset();
    compositorInterop_.Reset();
    compositor6_.Reset();
    compositor5_.Reset();
    compositor3_.Reset();
    compositor_.Reset();
    if (dqController_) {
        ABI::Windows::Foundation::IAsyncAction* actionRaw = nullptr;
        if (SUCCEEDED(dqController_->ShutdownQueueAsync(&actionRaw)) && actionRaw) {
            actionRaw->Release();
        }
        dqController_.Reset();
    }
    if (roInitialized_) {
        RoUninitialize();
        roInitialized_ = false;
    }
}

bool CompositionHost::BuildBlurBrush(float blurStdDev, ComPtr<ICompositionBrush>& outBrush) {
    ComPtr<IPropertyValueStatics> propStatics;
    HRESULT hr = RoGetActivationFactory(
        HStringReference(RuntimeClass_Windows_Foundation_PropertyValue).Get(),
        IID_PPV_ARGS(propStatics.GetAddressOf()));
    if (FAILED(hr) || !propStatics) return false;

    ComPtr<ICompositionEffectSourceParameterFactory> srcFactory;
    hr = RoGetActivationFactory(
        HStringReference(RuntimeClass_Windows_UI_Composition_CompositionEffectSourceParameter).Get(),
        IID_PPV_ARGS(srcFactory.GetAddressOf()));
    if (FAILED(hr) || !srcFactory) return false;

    ComPtr<ICompositionEffectSourceParameter> srcParam;
    hr = srcFactory->Create(HStringReference(L"Source").Get(), srcParam.GetAddressOf());
    if (FAILED(hr) || !srcParam) return false;

    ComPtr<IGraphicsEffectSource> srcGeo;
    if (FAILED(srcParam.As(&srcGeo))) return false;

    ComPtr<GaussianBlurEffect> blurEffect;
    hr = MakeAndInitialize<GaussianBlurEffect>(&blurEffect, blurStdDev, srcGeo.Get(), propStatics.Get());
    if (FAILED(hr) || !blurEffect) return false;

    ComPtr<IGraphicsEffect> graphicsEffect;
    if (FAILED(blurEffect.As(&graphicsEffect))) return false;

    ComPtr<ICompositionEffectFactory> effectFactory;
    hr = compositor_->CreateEffectFactory(graphicsEffect.Get(), effectFactory.GetAddressOf());
    if (FAILED(hr) || !effectFactory) return false;

    ComPtr<ICompositionEffectBrush> effectBrush;
    hr = effectFactory->CreateBrush(effectBrush.GetAddressOf());
    if (FAILED(hr) || !effectBrush) return false;

    ComPtr<ICompositionBackdropBrush> hostBackdrop;
    hr = compositor3_->CreateHostBackdropBrush(hostBackdrop.GetAddressOf());
    if (FAILED(hr) || !hostBackdrop) return false;

    ComPtr<ICompositionBrush> hostBrush;
    if (FAILED(hostBackdrop.As(&hostBrush))) return false;

    hr = effectBrush->SetSourceParameter(HStringReference(L"Source").Get(), hostBrush.Get());
    if (FAILED(hr)) return false;

    return SUCCEEDED(effectBrush.As(&outBrush));
}

bool CompositionHost::CreateWindowSlot(
    HWND hwnd, IDXGISwapChain1* swapChain, float widthPx, float heightPx,
    float radiusPx, BackdropStyle backdrop, std::unique_ptr<CompositionWindowSlot>& outSlot) {

    if (!available_ || !hwnd || !swapChain) return false;

    auto slot = std::make_unique<CompositionWindowSlot>();

    HRESULT hr = desktopInterop_->CreateDesktopWindowTarget(hwnd, TRUE, slot->target.GetAddressOf());
    if (FAILED(hr) || !slot->target) return false;

    hr = compositor_->CreateContainerVisual(slot->rootContainer.GetAddressOf());
    if (FAILED(hr) || !slot->rootContainer) return false;
    if (FAILED(slot->rootContainer.As(&slot->rootVisual))) return false;

    hr = compositor5_->CreateRoundedRectangleGeometry(slot->roundedGeo.GetAddressOf());
    if (FAILED(hr) || !slot->roundedGeo) return false;

    ComPtr<ICompositionGeometry> geo;
    if (FAILED(slot->roundedGeo.As(&geo))) return false;

    ComPtr<ICompositionGeometricClip> geoClip;
    hr = compositor6_->CreateGeometricClipWithGeometry(geo.Get(), geoClip.GetAddressOf());
    if (FAILED(hr) || !geoClip) return false;

    ComPtr<ICompositionClip> clip;
    if (FAILED(geoClip.As(&clip))) return false;
    slot->rootVisual->put_Clip(clip.Get());

    ComPtr<IVisualCollection> children;
    if (FAILED(slot->rootContainer->get_Children(children.GetAddressOf())) || !children) return false;

    // Child 0: Blurred host backdrop
    hr = compositor_->CreateSpriteVisual(slot->backdropSprite.GetAddressOf());
    if (FAILED(hr) || !slot->backdropSprite) return false;
    if (FAILED(slot->backdropSprite.As(&slot->backdropVisual))) return false;
    children->InsertAtTop(slot->backdropVisual.Get());

    // Child 1: Direct2D / DXGI SwapChain surface
    hr = compositor_->CreateSpriteVisual(slot->uiSprite.GetAddressOf());
    if (FAILED(hr) || !slot->uiSprite) return false;
    if (FAILED(slot->uiSprite.As(&slot->uiVisual))) return false;

    ComPtr<ICompositionSurface> compSurface;
    hr = compositorInterop_->CreateCompositionSurfaceForSwapChain(swapChain, compSurface.GetAddressOf());
    if (FAILED(hr) || !compSurface) return false;

    ComPtr<ICompositionSurfaceBrush> surfBrush;
    hr = compositor_->CreateSurfaceBrushWithSurface(compSurface.Get(), surfBrush.GetAddressOf());
    if (FAILED(hr) || !surfBrush) return false;

    surfBrush->put_Stretch(CompositionStretch_None);
    surfBrush->put_HorizontalAlignmentRatio(0.0f);
    surfBrush->put_VerticalAlignmentRatio(0.0f);

    ComPtr<ICompositionBrush> uiBrush;
    if (FAILED(surfBrush.As(&uiBrush))) return false;
    slot->uiSprite->put_Brush(uiBrush.Get());
    children->InsertAtTop(slot->uiVisual.Get());

    ComPtr<ICompositionTarget> compTarget;
    if (FAILED(slot->target.As(&compTarget)) || !compTarget) return false;
    hr = compTarget->put_Root(slot->rootVisual.Get());
    if (FAILED(hr)) return false;

    UpdateSlot(slot.get(), backdrop, widthPx, heightPx, radiusPx, 1.0f);
    outSlot = std::move(slot);
    return true;
}

void CompositionHost::UpdateSlot(
    CompositionWindowSlot* slot, BackdropStyle backdrop,
    float widthPx, float heightPx, float radiusPx, float opacity) {

    if (!available_ || !slot) return;

    const float w = std::max(1.0f, widthPx);
    const float h = std::max(1.0f, heightPx);
    const float r = std::clamp(radiusPx, 0.0f, std::min(w, h) * 0.5f);

    const Numerics::Vector2 size{w, h};
    const Numerics::Vector2 corner{r, r};

    slot->rootVisual->put_Size(size);
    slot->rootVisual->put_Opacity(std::clamp(opacity, 0.0f, 1.0f));
    slot->roundedGeo->put_Size(size);
    slot->roundedGeo->put_CornerRadius(corner);
    slot->backdropVisual->put_Size(size);
    slot->uiVisual->put_Size(size);

    if (!slot->backdropBound || slot->activeBackdrop != backdrop) {
        slot->activeBackdrop = backdrop;
        slot->backdropBound = true;
        if (backdrop == BackdropStyle::Solid || backdrop == BackdropStyle::Clear) {
            slot->backdropSprite->put_Brush(nullptr);
        } else if (backdrop == BackdropStyle::Mica || backdrop == BackdropStyle::Tabbed) {
            slot->backdropSprite->put_Brush(micaBrush_.Get());
        } else {
            slot->backdropSprite->put_Brush(acrylicBrush_.Get());
        }
    }
}

} // namespace nsm
