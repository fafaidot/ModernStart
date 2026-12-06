#pragma once

#include <windows.h>
#include <xamlom.h>

#include <cstdint>

namespace nsm {

// {9F4C2A10-63B7-4E2D-8A11-5E3C8B904122}
inline constexpr CLSID CLSID_ModernStartTap = {
    0x9f4c2a10, 0x63b7, 0x4e2d, {0x8a, 0x11, 0x5e, 0x3c, 0x8b, 0x90, 0x41, 0x22}};

class ITapSink {
public:
    virtual ~ITapSink() = default;
    virtual void OnXamlSiteAttached(IUnknown* site, IVisualTreeService* vts, IXamlDiagnostics* diag) = 0;
    virtual void OnXamlElementAdded(InstanceHandle parent, InstanceHandle handle,
                                    const wchar_t* type, const wchar_t* name, uint32_t numChildren) = 0;
    virtual void OnXamlElementRemoved(InstanceHandle handle) = 0;
    virtual void OnXamlElementStateChanged(InstanceHandle handle, VisualElementState state,
                                           const wchar_t* context) = 0;
};

using FnTapAttachHost = void(WINAPI*)(ITapSink* sink);
using FnTapUnadviseOnXamlThread = void(WINAPI*)();
using FnTapDetachHost = void(WINAPI*)(ITapSink* sink);

} // namespace nsm
