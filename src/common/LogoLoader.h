#pragma once

#include <d2d1_1.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <vector>

namespace nsm {

// Loads a PNG embedded as an RCDATA resource into two premultiplied ID2D1Bitmaps:
// outWhiteBitmap (original white logo for dark themes) and outDarkBitmap (dark-tinted for Light theme).
inline bool LoadEmbeddedLogoBitmaps(
    HINSTANCE hInst,
    int resourceId,
    ID2D1DeviceContext* d2dCtx,
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>& outWhiteBitmap,
    Microsoft::WRL::ComPtr<ID2D1Bitmap1>& outDarkBitmap) {

    if (!d2dCtx) return false;
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) return false;
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem) return false;
    const DWORD size = SizeofResource(hInst, hRes);
    const void* data = LockResource(hMem);
    if (!data || size == 0) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;

    Microsoft::WRL::ComPtr<IWICImagingFactory> wic;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) && wic) {
        Microsoft::WRL::ComPtr<IWICStream> stream;
        if (SUCCEEDED(wic->CreateStream(&stream)) && stream &&
            SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)), size))) {
            Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
            if (SUCCEEDED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) && decoder) {
                Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
                if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                    Microsoft::WRL::ComPtr<IWICFormatConverter> conv;
                    if (SUCCEEDED(wic->CreateFormatConverter(&conv)) && conv &&
                        SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                                   WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                        UINT w = 0, h = 0;
                        if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0) {
                            const UINT stride = w * 4;
                            std::vector<uint8_t> pixels(static_cast<size_t>(stride) * h);
                            if (SUCCEEDED(conv->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data()))) {
                                D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
                                    D2D1_BITMAP_OPTIONS_NONE,
                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

                                const HRESULT hrW = d2dCtx->CreateBitmap(D2D1::SizeU(w, h), pixels.data(), stride, &bp, outWhiteBitmap.GetAddressOf());

                                // Build dark-tinted copy for Light theme (keep alpha, tint RGB to #16181C)
                                std::vector<uint8_t> darkPixels = pixels;
                                for (size_t i = 0; i < darkPixels.size(); i += 4) {
                                    const uint32_t a = darkPixels[i + 3];
                                    darkPixels[i + 0] = static_cast<uint8_t>((28u * a) / 255u);
                                    darkPixels[i + 1] = static_cast<uint8_t>((24u * a) / 255u);
                                    darkPixels[i + 2] = static_cast<uint8_t>((22u * a) / 255u);
                                }
                                d2dCtx->CreateBitmap(D2D1::SizeU(w, h), darkPixels.data(), stride, &bp, outDarkBitmap.GetAddressOf());
                                ok = SUCCEEDED(hrW) && outWhiteBitmap != nullptr;
                            }
                        }
                    }
                }
            }
        }
    }

    if (SUCCEEDED(hrCo)) CoUninitialize();
    return ok;
}

} // namespace nsm
