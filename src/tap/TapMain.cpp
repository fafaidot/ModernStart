#include "tap/TapHost.h"

#include <ocidl.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <mutex>

namespace {

using namespace Microsoft::WRL;

class ModernStartTap;

std::recursive_mutex g_tapMutex;
nsm::ITapSink* g_sink = nullptr;
ComPtr<ModernStartTap> g_activeTap;

class ModernStartTap final
    : public RuntimeClass<
          RuntimeClassFlags<ClassicCom>,
          IObjectWithSite,
          IVisualTreeServiceCallback2> {
public:
    IFACEMETHODIMP SetSite(IUnknown* pUnkSite) override {
        ComPtr<IVisualTreeService> vts;
        ComPtr<IXamlDiagnostics> diag;
        {
            std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
            if (site_ && vts_) {
                vts_->UnadviseVisualTreeChange(this);
            }
            site_ = pUnkSite;
            vts_.Reset();
            diag_.Reset();

            if (pUnkSite) {
                g_activeTap = this;
                pUnkSite->QueryInterface(IID_PPV_ARGS(vts.GetAddressOf()));
                pUnkSite->QueryInterface(IID_PPV_ARGS(diag.GetAddressOf()));
                vts_ = vts;
                diag_ = diag;
                if (g_sink) {
                    g_sink->OnXamlSiteAttached(pUnkSite, vts.Get(), diag.Get());
                }
            } else {
                if (g_activeTap.Get() == this) {
                    g_activeTap.Reset();
                }
            }
        }

        if (vts) {
            vts->AdviseVisualTreeChange(this);
        }
        return S_OK;
    }

    IFACEMETHODIMP GetSite(REFIID riid, void** ppvSite) override {
        if (!ppvSite) return E_POINTER;
        std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
        if (!site_) {
            *ppvSite = nullptr;
            return E_FAIL;
        }
        return site_.CopyTo(riid, ppvSite);
    }

    IFACEMETHODIMP OnVisualTreeChange(
        ParentChildRelation relation,
        VisualElement element,
        VisualMutationType mutationType) override {

        {
            std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
            if (g_sink) {
                if (mutationType == Add) {
                    g_sink->OnXamlElementAdded(
                        relation.Parent,
                        element.Handle,
                        element.Type ? element.Type : L"",
                        element.Name ? element.Name : L"",
                        element.NumChildren);
                } else {
                    g_sink->OnXamlElementRemoved(element.Handle);
                }
            }
        }

        SysFreeString(element.Type);
        SysFreeString(element.Name);
        SysFreeString(element.SrcInfo.FileName);
        SysFreeString(element.SrcInfo.Hash);
        return S_OK;
    }

    IFACEMETHODIMP OnElementStateChanged(
        InstanceHandle element,
        VisualElementState elementState,
        LPCWSTR context) override {

        std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
        if (g_sink) {
            g_sink->OnXamlElementStateChanged(element, elementState, context ? context : L"");
        }
        return S_OK;
    }

    void ClearCallbacks() {
        std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
        if (vts_) {
            vts_->UnadviseVisualTreeChange(this);
        }
        vts_.Reset();
        diag_.Reset();
        site_.Reset();
    }

private:
    ComPtr<IUnknown> site_;
    ComPtr<IVisualTreeService> vts_;
    ComPtr<IXamlDiagnostics> diag_;
};

class ModernStartTapFactory final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory> {
public:
    IFACEMETHODIMP CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        auto tap = Make<ModernStartTap>();
        if (!tap) return E_OUTOFMEMORY;
        return tap.CopyTo(riid, ppv);
    }

    IFACEMETHODIMP LockServer(BOOL) override {
        return S_OK;
    }
};

} // namespace

extern "C" HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (rclsid == nsm::CLSID_ModernStartTap) {
        auto factory = Make<ModernStartTapFactory>();
        return factory ? factory.CopyTo(riid, ppv) : E_OUTOFMEMORY;
    }
    *ppv = nullptr;
    return CLASS_E_CLASSNOTAVAILABLE;
}

extern "C" void WINAPI Tap_AttachHost(nsm::ITapSink* sink) {
    std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
    g_sink = sink;
}

extern "C" void WINAPI Tap_UnadviseOnXamlThread() {
    ComPtr<ModernStartTap> active;
    {
        std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
        active = g_activeTap;
        g_activeTap.Reset();
    }
    if (active) {
        active->ClearCallbacks();
    }
}

extern "C" void WINAPI Tap_DetachHost(nsm::ITapSink* sink) {
    std::lock_guard<std::recursive_mutex> lock(g_tapMutex);
    if (g_sink == sink) {
        g_sink = nullptr;
    }
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}
