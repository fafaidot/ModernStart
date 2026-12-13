#include "ResourceIds.h"

#include "app/ServiceManager.h"
#include "common/AppResources.h"
#include "common/Config.h"
#include "common/LogoLoader.h"
#include "common/Protocol.h"
#include "common/Version.h"
#include "shell/CompositionHost.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windows.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace nsm {

namespace {

constexpr wchar_t kSetupWindowClass[] = L"ModernStart_SetupWizardWnd";
constexpr float kWinWidthDip = 680.0f;
constexpr float kWinHeightDip = 500.0f;
constexpr float kTitleBarHDip = 48.0f;
constexpr UINT WM_APP_SETUP_PROGRESS = WM_APP + 201;
constexpr UINT WM_APP_SETUP_COMPLETE = WM_APP + 202;
constexpr UINT_PTR kAnimTimerId = 301;

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::clamp(a, 0.0f, 1.0f));
}

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

bool ExtractResourceToFile(HINSTANCE hInst, int resId, const std::wstring& destPath) {
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(resId), RT_RCDATA);
    if (!hRes) return false;
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem) return false;
    const DWORD size = SizeofResource(hInst, hRes);
    const void* data = LockResource(hMem);
    if (!data || size == 0) return false;

    const std::wstring oldPath = destPath + L".old";
    DeleteFileW(oldPath.c_str());

    for (int attempt = 0; attempt < 4; ++attempt) {
        HANDLE hFile = CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            const BOOL ok = WriteFile(hFile, data, size, &written, nullptr);
            CloseHandle(hFile);
            if (ok && written == size) return true;
        }

        // If locked by explorer.exe (e.g. ModernStartTap.dll), check if existing file is identical;
        // if not, rename the locked DLL out of the way (Windows allows renaming loaded DLLs on NTFS).
        HANDLE hRead = CreateFileW(destPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hRead != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER fs{};
            if (GetFileSizeEx(hRead, &fs) && fs.QuadPart == static_cast<LONGLONG>(size)) {
                std::vector<uint8_t> existing(size);
                DWORD readBytes = 0;
                if (ReadFile(hRead, existing.data(), size, &readBytes, nullptr) &&
                    readBytes == size && memcmp(existing.data(), data, size) == 0) {
                    CloseHandle(hRead);
                    return true;
                }
            }
            CloseHandle(hRead);
        }

        MoveFileExW(destPath.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        Sleep(120);
    }
    return false;
}

std::wstring GetDesktopShortcutPath() {
    PWSTR desktop = nullptr;
    std::wstring path;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)) && desktop) {
        path = std::wstring(desktop) + L"\\ModernStart.lnk";
        CoTaskMemFree(desktop);
    }
    return path;
}

bool CreateDesktopShortcut(const std::wstring& targetExe, const std::wstring& workDir) {
    const std::wstring lnkPath = GetDesktopShortcutPath();
    if (lnkPath.empty()) return false;

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && link) {
        link->SetPath(targetExe.c_str());
        link->SetWorkingDirectory(workDir.c_str());
        link->SetDescription(L"ModernStart - Frosted Start Menu, Taskbar & Context Menus");
        link->SetIconLocation(targetExe.c_str(), 0);
        Microsoft::WRL::ComPtr<IPersistFile> pf;
        if (SUCCEEDED(link.As(&pf)) && pf) {
            ok = SUCCEEDED(pf->Save(lnkPath.c_str(), TRUE));
        }
    }
    if (SUCCEEDED(hrCo)) CoUninitialize();
    return ok;
}

void CloseRunningModernStartWindows() {
    if (HWND existing = FindWindowW(kModernStartAppClass, nullptr)) {
        PostMessageW(existing, WM_CLOSE, 0, 0);
        for (int i = 0; i < 20; ++i) {
            if (!IsWindow(existing)) break;
            Sleep(50);
        }
    }
}

class SetupWizardWindow {
public:
    SetupWizardWindow() {
        menuCfg_.LoadFromRegistry();
        alreadyInstalled_ = ServiceManager::IsInstalled();
    }

    ~SetupWizardWindow() { Destroy(); }

    bool Create(HINSTANCE hInstance, bool autoStartUninstall = false) {
        hInstance_ = hInstance;
        if (!InitDeviceResources()) return false;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &SetupWizardWindow::WndProc;
        wc.hInstance = hInstance_;
        wc.hIcon = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hIconSm = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kSetupWindowClass;
        RegisterClassExW(&wc);

        POINT pt{};
        GetCursorPos(&pt);
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(hMon, &mi);

        dpi_ = 96;
        if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            const UINT d = GetDpiForWindow(tray);
            if (d > 0) dpi_ = static_cast<int>(d);
        }

        const int wPx = ToPx(kWinWidthDip);
        const int hPx = ToPx(kWinHeightDip);
        const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - wPx) / 2;
        const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - hPx) / 2;

        hwnd_ = CreateWindowExW(
            WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP,
            kSetupWindowClass,
            L"ModernStart Setup " NSM_VERSION_FULL_WSTR,
            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
            x, y, wPx, hPx,
            nullptr, nullptr, hInstance_, this);
        if (!hwnd_) return false;

        if (!InitSurface()) return false;
        LoadEmbeddedLogoBitmaps(hInstance_, IDR_LOGO_PNG, d2dCtx_.Get(), logoWhiteBmp_, logoDarkBmp_);
        ApplyBackdrop();

        ShowWindow(hwnd_, SW_SHOWNORMAL);
        SetForegroundWindow(hwnd_);
        Render();
        if (autoStartUninstall) {
            StartInstallWorker(true);
        }
        return true;
    }

    int RunMessageLoop() {
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return static_cast<int>(msg.wParam);
    }

    void Destroy() {
        if (worker_.joinable()) {
            worker_.join();
        }
        if (hwnd_) {
            KillTimer(hwnd_, kAnimTimerId);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        compSlot_.reset();
        compHost_.Shutdown();
        logoWhiteBmp_.Reset();
        logoDarkBmp_.Reset();
        targetBitmap_.Reset();
        swapChain_.Reset();
        compVisual_.Reset();
        compTarget_.Reset();
        dcompDevice_.Reset();
        d2dCtx_.Reset();
        d2dDevice_.Reset();
        d2dFactory_.Reset();
        dxgiFactory_.Reset();
        d3dDevice_.Reset();
    }

private:
    enum class Step {
        Welcome = 0,
        Options = 1,
        Progress = 2,
        Complete = 3,
    };

    enum class ControlId {
        None = 0,
        TitleMin,
        TitleClose,
        NextBtn,
        BackBtn,
        InstallBtn,
        UninstallBtn,
        FinishBtn,
        LaunchBtn,
        OptService,
        OptStartShortcut,
        OptDesktopShortcut,
        OptLaunchAfter,
    };

    struct HitCtrl {
        ControlId id = ControlId::None;
        D2D1_RECT_F rect{};
    };

    struct Palette {
        bool isLight = false;
        uint8_t bgR = 22, bgG = 24, bgB = 30;
        uint8_t textR = 244, textG = 246, textB = 250;
        uint8_t mutedR = 156, mutedG = 164, mutedB = 178;
        uint8_t accentR = 0, accentG = 120, accentB = 212;
        uint8_t hoverBase = 255;
    };

    Palette GetPalette() const {
        if (menuCfg_.theme == ThemePreset::Light) {
            return {true, 244, 245, 250, 22, 24, 28, 92, 98, 110, 0, 103, 192, 0};
        }
        if (menuCfg_.theme == ThemePreset::Obsidian) {
            return {false, 12, 12, 16, 246, 248, 252, 148, 154, 168, 59, 130, 246, 255};
        }
        if (menuCfg_.theme == ThemePreset::Slate) {
            return {false, 28, 36, 46, 242, 246, 252, 156, 170, 184, 6, 182, 212, 255};
        }
        if (menuCfg_.theme == ThemePreset::Midnight) {
            return {false, 18, 22, 40, 242, 244, 255, 154, 162, 192, 99, 102, 241, 255};
        }
        return {false, 24, 25, 29, 244, 244, 248, 160, 164, 174, 0, 120, 212, 255};
    }

    int ToPx(float dip) const {
        return static_cast<int>(std::lround(dip * (static_cast<float>(dpi_) / 96.0f)));
    }

    float ToDip(int px) const {
        return static_cast<float>(px) * (96.0f / static_cast<float>(dpi_));
    }

    bool InitDeviceResources() {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL fl{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                     nullptr, 0, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), &fl, nullptr))) {
            if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                         nullptr, 0, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), &fl, nullptr))) {
                return false;
            }
        }

        Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDev;
        if (FAILED(d3dDevice_.As(&dxgiDev))) return false;
        Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgiDev->GetAdapter(&adapter))) return false;
        if (FAILED(adapter->GetParent(IID_PPV_ARGS(dxgiFactory_.GetAddressOf())))) return false;

        D2D1_FACTORY_OPTIONS opts{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                     &opts, reinterpret_cast<void**>(d2dFactory_.GetAddressOf())))) {
            return false;
        }
        if (FAILED(d2dFactory_->CreateDevice(dxgiDev.Get(), d2dDevice_.GetAddressOf()))) return false;
        if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dCtx_.GetAddressOf()))) return false;
        if (FAILED(DCompositionCreateDevice(dxgiDev.Get(), IID_PPV_ARGS(dcompDevice_.GetAddressOf())))) return false;

        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
            return false;
        }

        auto makeFont = [&](float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                            Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
            dwriteFactory_->CreateTextFormat(L"Segoe UI Variable Display", nullptr, weight,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             size, L"en-us", out.GetAddressOf());
            if (!out) {
                dwriteFactory_->CreateTextFormat(L"Segoe UI", nullptr, weight,
                                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                                 size, L"en-us", out.GetAddressOf());
            }
            if (out) {
                out->SetTextAlignment(align);
                out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        };

        makeFont(24.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtHero_);
        makeFont(16.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtBrand_);
        makeFont(13.5f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtLabel_);
        makeFont(13.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtButton_);
        makeFont(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtBody_);
        makeFont(12.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING, fmtValue_);
        makeFont(11.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, fmtStep_);

        compHost_.Initialize();
        return true;
    }

    bool InitSurface() {
        const int wPx = ToPx(kWinWidthDip);
        const int hPx = ToPx(kWinHeightDip);

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = static_cast<UINT>(wPx);
        desc.Height = static_cast<UINT>(hPx);
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

        if (FAILED(dxgiFactory_->CreateSwapChainForComposition(d3dDevice_.Get(), &desc, nullptr, swapChain_.GetAddressOf()))) {
            return false;
        }

        Microsoft::WRL::ComPtr<IDXGISurface> surface;
        if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))) return false;

        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(dpi_), static_cast<float>(dpi_));
        if (FAILED(d2dCtx_->CreateBitmapFromDxgiSurface(surface.Get(), &bp, targetBitmap_.GetAddressOf()))) {
            return false;
        }

        if (compHost_.IsAvailable()) {
            compHost_.CreateWindowSlot(hwnd_, swapChain_.Get(), static_cast<float>(wPx), static_cast<float>(hPx),
                                       static_cast<float>(ToPx(14.0f)), BackdropStyle::Acrylic, compSlot_);
        }
        if (!compSlot_) {
            if (SUCCEEDED(dcompDevice_->CreateTargetForHwnd(hwnd_, TRUE, compTarget_.GetAddressOf())) &&
                SUCCEEDED(dcompDevice_->CreateVisual(compVisual_.GetAddressOf()))) {
                compVisual_->SetContent(swapChain_.Get());
                compTarget_->SetRoot(compVisual_.Get());
                dcompDevice_->Commit();
            }
        }
        return true;
    }

    void ApplyBackdrop() {
        const Palette pal = GetPalette();
        const BOOL dark = pal.isLight ? FALSE : TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
        DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
        if (compSlot_) {
            compHost_.UpdateSlot(compSlot_.get(), BackdropStyle::Acrylic,
                                 static_cast<float>(ToPx(kWinWidthDip)),
                                 static_cast<float>(ToPx(kWinHeightDip)),
                                 static_cast<float>(ToPx(14.0f)), 1.0f);
        }
    }

    void StartInstallWorker(bool uninstallMode) {
        if (worker_.joinable()) worker_.join();
        isUninstallRun_ = uninstallMode;
        step_ = Step::Progress;
        targetProgress_ = 0.08f;
        displayProgress_ = 0.02f;
        {
            std::lock_guard<std::mutex> lock(logMutex_);
            progressLog_.clear();
            currentStatusLine_ = uninstallMode ? L"Stopping ModernStart service..." : L"Preparing installation...";
        }
        SetTimer(hwnd_, kAnimTimerId, 16, nullptr);
        Render();

        const bool optService = optService_;
        const bool optStartShortcut = optStartShortcut_;
        const bool optDesktopShortcut = optDesktopShortcut_;
        HINSTANCE hInst = hInstance_;
        HWND hWnd = hwnd_;

        worker_ = std::thread([=]() {
            auto report = [&](float pct, const std::wstring& msg) {
                {
                    std::lock_guard<std::mutex> lock(logMutex_);
                    currentStatusLine_ = msg;
                    progressLog_.push_back(msg);
                }
                PostMessageW(hWnd, WM_APP_SETUP_PROGRESS, static_cast<WPARAM>(std::lround(pct * 1000.0f)), 0);
            };

            if (uninstallMode) {
                report(0.25f, L"Closing running ModernStart windows...");
                CloseRunningModernStartWindows();
                report(0.55f, L"Stopping service, unloading shell hook, and removing files...");
                std::wstring msg;
                const bool ok = ServiceManager::UninstallApp(&msg);
                const std::wstring desktopLnk = GetDesktopShortcutPath();
                if (!desktopLnk.empty()) DeleteFileW(desktopLnk.c_str());
                report(1.0f, ok ? L"ModernStart uninstalled cleanly." : L"Uninstall completed with warnings.");
                PostMessageW(hWnd, WM_APP_SETUP_COMPLETE, ok ? 1 : 0, 0);
                return;
            }

            report(0.15f, L"Stopping existing service & unloading previous shell hook...");
            CloseRunningModernStartWindows();
            ServiceManager::StopBackgroundService();
            ServiceManager::UnloadShellDll();
            Sleep(180);

            const std::wstring installDir = ServiceManager::GetInstallDir();
            SHCreateDirectoryExW(nullptr, installDir.c_str(), nullptr);

            // Clean up any legacy NewStartMenu* files
            DeleteFileW((installDir + L"\\NewStartMenuShell.dll").c_str());
            DeleteFileW((installDir + L"\\NewStartMenuTap.dll").c_str());
            DeleteFileW((installDir + L"\\NewStartMenuLoader.exe").c_str());

            report(0.38f, L"Extracting ModernStart app and Explorer shell binaries...");
            bool ok = true;
            ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_APP_EXE, installDir + L"\\" + kModernStartExeName);
            ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_SHELL_DLL, installDir + L"\\" + kDllName);
            ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_TAP_DLL, installDir + L"\\" + kTapDllName);
            ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_DWM_DLL, installDir + L"\\" + kDwmDllName);
            ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_LOADER_EXE, installDir + L"\\" + kLoaderExeName);

            // Copy this installer as Uninstall.exe so Windows Settings -> Installed Apps opens the GUI uninstaller
            wchar_t selfPath[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, selfPath, MAX_PATH) > 0) {
                const std::wstring uninstDst = installDir + L"\\Uninstall.exe";
                if (_wcsicmp(selfPath, uninstDst.c_str()) != 0) {
                    CopyFileW(selfPath, uninstDst.c_str(), FALSE);
                }
            }

            if (!ok) {
                report(1.0f, L"Failed to extract payload files to install folder.");
                PostMessageW(hWnd, WM_APP_SETUP_COMPLETE, 0, 0);
                return;
            }

            report(0.68f, L"Registering Installed Apps entry & Start Menu shortcuts...");
            // Run the freshly extracted ModernStart.exe --install to register uninstall entry,
            // Start Menu shortcut, prioritized scheduled task, and start the live service!
            const std::wstring installedExe = installDir + L"\\" + kModernStartExeName;
            if (optService) {
                std::wstring cmd = L"\"" + installedExe + L"\" --install";
                std::vector<wchar_t> buf(cmd.begin(), cmd.end());
                buf.push_back(L'\0');
                STARTUPINFOW si{};
                si.cb = sizeof(si);
                si.dwFlags = STARTF_USESHOWWINDOW;
                si.wShowWindow = SW_HIDE;
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                                   CREATE_NO_WINDOW, nullptr, installDir.c_str(), &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, 10000);
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                }
            } else {
                // Portable install without auto-start service: inject once cleanly
                ServiceManager::InjectShellDll(installDir + L"\\" + kDllName);
            }

            if (!optStartShortcut) {
                PWSTR programs = nullptr;
                if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &programs)) && programs) {
                    DeleteFileW((std::wstring(programs) + L"\\ModernStart.lnk").c_str());
                    CoTaskMemFree(programs);
                }
            }

            if (optDesktopShortcut) {
                report(0.84f, L"Creating Desktop shortcut...");
                CreateDesktopShortcut(installedExe, installDir);
            }

            report(0.94f, L"Verifying live Explorer shell integration...");
            for (int i = 0; i < 16; ++i) {
                if (ServiceManager::IsShellActive()) break;
                Sleep(150);
            }

            const bool active = ServiceManager::IsShellActive();
            report(1.0f, active ? L"ModernStart is installed and active inside explorer.exe!"
                                : L"ModernStart files installed successfully.");
            PostMessageW(hWnd, WM_APP_SETUP_COMPLETE, 1, 0);
        });
    }

    void Render() {
        if (!d2dCtx_ || !targetBitmap_ || !swapChain_) return;

        controls_.clear();
        const Palette pal = GetPalette();
        const float W = kWinWidthDip;
        const float H = kWinHeightDip;
        const float radius = 14.0f;

        d2dCtx_->SetTarget(targetBitmap_.Get());
        d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        d2dCtx_->BeginDraw();
        d2dCtx_->Clear(D2D1::ColorF(0, 0, 0, 0));

        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
        d2dCtx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

        // 1. Frosted background wash
        const D2D1_ROUNDED_RECT winRR = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
        br->SetColor(Rgba(pal.bgR, pal.bgG, pal.bgB, pal.isLight ? 0.72f : 0.62f));
        d2dCtx_->FillRoundedRectangle(winRR, br.Get());

        // 2. Top Header Bar + Embedded modernstart Wordmark Logo + Step Pills
        ID2D1Bitmap1* logoBmp = pal.isLight ? logoDarkBmp_.Get() : logoWhiteBmp_.Get();
        if (logoBmp) {
            const D2D1_SIZE_F sz = logoBmp->GetSize();
            const float maxW = 192.0f;
            const float drawH = (sz.width > 0.0f) ? std::min(22.0f, maxW * (sz.height / sz.width)) : 20.0f;
            const float drawW = (sz.height > 0.0f) ? (drawH * (sz.width / sz.height)) : maxW;
            const float ly = 26.0f - drawH * 0.5f;
            d2dCtx_->DrawBitmap(logoBmp, D2D1::RectF(24.0f, ly, 24.0f + drawW, ly + drawH),
                                0.98f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
            d2dCtx_->DrawTextW(L"modernstart", 11, fmtBrand_.Get(),
                               D2D1::RectF(24.0f, 12.0f, 220.0f, 40.0f), br.Get());
        }
        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.80f));
        d2dCtx_->DrawTextW(kVersionLabelWstr, static_cast<UINT32>(wcslen(kVersionLabelWstr)), fmtStep_.Get(),
                           D2D1::RectF(188.0f, 16.0f, 242.0f, 36.0f), br.Get());

        // Step pills (Welcome -> Options -> Install -> Done)
        const wchar_t* stepNames[4] = {L"1 Welcome", L"2 Options", L"3 Install", L"4 Done"};
        float sx = 248.0f;
        for (int i = 0; i < 4; ++i) {
            const float sw = 76.0f;
            const D2D1_RECT_F sr = D2D1::RectF(sx, 15.0f, sx + sw, 37.0f);
            const bool active = (static_cast<int>(step_) == i);
            const bool done = (static_cast<int>(step_) > i);
            br->SetColor(active ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.90f)
                                : (done ? Rgba(34, 197, 94, 0.25f)
                                        : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.07f)));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(sr, 7.0f, 7.0f), br.Get());
            br->SetColor(active ? Rgba(255, 255, 255, 1.0f)
                                : (done ? Rgba(74, 222, 128, 1.0f)
                                        : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.92f)));
            d2dCtx_->DrawTextW(stepNames[i], static_cast<UINT32>(wcslen(stepNames[i])), fmtStep_.Get(), sr, br.Get());
            sx += sw + 6.0f;
        }

        // Minimize & Close buttons
        {
            const D2D1_RECT_F minR = D2D1::RectF(W - 84.0f, 10.0f, W - 48.0f, 38.0f);
            const D2D1_RECT_F closeR = D2D1::RectF(W - 44.0f, 10.0f, W - 12.0f, 38.0f);
            if (hoveredId_ == ControlId::TitleMin) {
                br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.12f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(minR, 7.0f, 7.0f), br.Get());
            }
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.9f));
            d2dCtx_->DrawLine(D2D1::Point2F(minR.left + 12.0f, 24.0f), D2D1::Point2F(minR.right - 12.0f, 24.0f), br.Get(), 1.8f);
            controls_.push_back({ControlId::TitleMin, minR});

            if (hoveredId_ == ControlId::TitleClose) {
                br->SetColor(Rgba(220, 38, 38, 0.88f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(closeR, 7.0f, 7.0f), br.Get());
                br->SetColor(Rgba(255, 255, 255, 1.0f));
            } else {
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.9f));
            }
            const float cx = (closeR.left + closeR.right) * 0.5f;
            const float cy = 24.0f;
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 5.0f, cy - 5.0f), D2D1::Point2F(cx + 5.0f, cy + 5.0f), br.Get(), 1.8f);
            d2dCtx_->DrawLine(D2D1::Point2F(cx + 5.0f, cy - 5.0f), D2D1::Point2F(cx - 5.0f, cy + 5.0f), br.Get(), 1.8f);
            controls_.push_back({ControlId::TitleClose, closeR});
        }

        // Divider under header
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f));
        d2dCtx_->DrawLine(D2D1::Point2F(20.0f, 52.0f), D2D1::Point2F(W - 20.0f, 52.0f), br.Get(), 1.0f);

        auto drawBtn = [&](float bx, float by, float bw, float bh, const wchar_t* label, ControlId id,
                           bool primary, bool danger = false) {
            const D2D1_RECT_F r = D2D1::RectF(bx, by, bx + bw, by + bh);
            const bool hov = (hoveredId_ == id);
            if (danger) {
                br->SetColor(Rgba(220, 38, 38, hov ? 0.90f : 0.72f));
            } else if (primary) {
                br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, hov ? 1.0f : 0.88f));
            } else {
                br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, hov ? 0.16f : 0.09f));
            }
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), br.Get());
            br->SetColor((primary || danger) ? Rgba(255, 255, 255, 1.0f) : Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
            d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtButton_.Get(), r, br.Get());
            controls_.push_back({id, r});
        };

        const float padX = 32.0f;
        const float contentW = W - padX * 2.0f;
        const float footerY = H - 60.0f;

        if (step_ == Step::Welcome) {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
            const wchar_t* headline = alreadyInstalled_ ? L"ModernStart is Ready to Update"
                                                        : L"Welcome to ModernStart";
            d2dCtx_->DrawTextW(headline, static_cast<UINT32>(wcslen(headline)), fmtHero_.Get(),
                               D2D1::RectF(padX, 68.0f, W - padX, 106.0f), br.Get());

            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.96f));
            const wchar_t* sub = L"Installs the ModernStart desktop settings app and native Windows 11 Explorer shell integration on your PC.";
            d2dCtx_->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), fmtBody_.Get(),
                               D2D1::RectF(padX, 106.0f, W - padX, 146.0f), br.Get());

            struct Feature { const wchar_t* title; const wchar_t* desc; };
            const Feature feats[4] = {
                {L"ModernStart Windows App", L"Full settings app with live previews, one-click visual presets, and .ini backup/restore."},
                {L"Explorer Start Menu & Search", L"Frosted bottom or Spotlight top Start menu, pinned apps strip, and instant file search."},
                {L"Taskbar & Explorer Behavior", L"Custom taskbar height, icon scaling, native or floating pill mode, and Windows 11 tweaks."},
                {L"Frosted Context Menus & Service", L"Live Acrylic right-click menus with automatic background startup and clean uninstall."},
            };

            float fy = 160.0f;
            for (const auto& f : feats) {
                const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(padX, fy, W - padX, fy + 56.0f), 10.0f, 10.0f);
                br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.055f));
                d2dCtx_->FillRoundedRectangle(rr, br.Get());
                br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f));
                d2dCtx_->DrawRoundedRectangle(rr, br.Get(), 1.0f);

                br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f));
                d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(padX + 18.0f, fy + 28.0f), 4.5f, 4.5f), br.Get());

                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                d2dCtx_->DrawTextW(f.title, static_cast<UINT32>(wcslen(f.title)), fmtLabel_.Get(),
                                   D2D1::RectF(padX + 34.0f, fy + 6.0f, W - padX - 14.0f, fy + 28.0f), br.Get());
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.95f));
                d2dCtx_->DrawTextW(f.desc, static_cast<UINT32>(wcslen(f.desc)), fmtBody_.Get(),
                                   D2D1::RectF(padX + 34.0f, fy + 28.0f, W - padX - 14.0f, fy + 50.0f), br.Get());
                fy += 64.0f;
            }

            if (alreadyInstalled_) {
                drawBtn(padX, footerY, 150.0f, 38.0f, L"Uninstall", ControlId::UninstallBtn, false, true);
                drawBtn(W - padX - 170.0f, footerY, 170.0f, 38.0f, L"Update / Repair  ->", ControlId::NextBtn, true);
            } else {
                drawBtn(W - padX - 160.0f, footerY, 160.0f, 38.0f, L"Get Started  ->", ControlId::NextBtn, true);
            }
        } else if (step_ == Step::Options) {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
            d2dCtx_->DrawTextW(L"Installation Options", 20, fmtHero_.Get(),
                               D2D1::RectF(padX, 68.0f, W - padX, 104.0f), br.Get());

            // Install path card
            const std::wstring installDir = ServiceManager::GetInstallDir();
            const D2D1_ROUNDED_RECT pathRR = D2D1::RoundedRect(D2D1::RectF(padX, 114.0f, W - padX, 166.0f), 10.0f, 10.0f);
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.055f));
            d2dCtx_->FillRoundedRectangle(pathRR, br.Get());
            br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f));
            d2dCtx_->DrawTextW(L"INSTALL LOCATION", 16, fmtStep_.Get(),
                               D2D1::RectF(padX + 12.0f, 118.0f, padX + 135.0f, 138.0f), br.Get());
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.95f));
            d2dCtx_->DrawTextW(installDir.c_str(), static_cast<UINT32>(installDir.size()), fmtBody_.Get(),
                               D2D1::RectF(padX + 14.0f, 138.0f, W - padX - 14.0f, 162.0f), br.Get());

            auto drawOptToggle = [&](float ty, const wchar_t* title, const wchar_t* sub, ControlId id, bool on) {
                const D2D1_RECT_F r = D2D1::RectF(padX, ty, W - padX, ty + 54.0f);
                const bool hov = (hoveredId_ == id);
                br->SetColor(on ? Rgba(pal.accentR, pal.accentG, pal.accentB, hov ? 0.28f : 0.20f)
                                : Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, hov ? 0.12f : 0.06f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, 10.0f, 10.0f), br.Get());
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                d2dCtx_->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fmtLabel_.Get(),
                                   D2D1::RectF(r.left + 16.0f, r.top + 6.0f, r.right - 90.0f, r.top + 28.0f), br.Get());
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.95f));
                d2dCtx_->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), fmtBody_.Get(),
                                   D2D1::RectF(r.left + 16.0f, r.top + 28.0f, r.right - 90.0f, r.top + 48.0f), br.Get());
                br->SetColor(on ? Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f)
                                : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.9f));
                const wchar_t* badge = on ? L"ON" : L"OFF";
                d2dCtx_->DrawTextW(badge, static_cast<UINT32>(wcslen(badge)), fmtValue_.Get(),
                                   D2D1::RectF(r.right - 84.0f, r.top, r.right - 16.0f, r.bottom), br.Get());
                controls_.push_back({id, r});
            };

            drawOptToggle(180.0f, L"Prioritized Automatic Service",
                          L"Starts at Windows logon and auto-reopens if Explorer restarts", ControlId::OptService, optService_);
            drawOptToggle(242.0f, L"Create Start Menu Shortcut",
                          L"Adds ModernStart to your Windows Start Menu programs list", ControlId::OptStartShortcut, optStartShortcut_);
            drawOptToggle(304.0f, L"Create Desktop Shortcut",
                          L"Places a quick-launch icon for ModernStart on your Desktop", ControlId::OptDesktopShortcut, optDesktopShortcut_);
            drawOptToggle(366.0f, L"Launch ModernStart After Setup",
                          L"Opens the ModernStart customization app as soon as setup finishes", ControlId::OptLaunchAfter, optLaunchAfter_);

            drawBtn(padX, footerY, 120.0f, 38.0f, L"<-  Back", ControlId::BackBtn, false);
            drawBtn(W - padX - 180.0f, footerY, 180.0f, 38.0f, L"Install ModernStart", ControlId::InstallBtn, true);
        } else if (step_ == Step::Progress) {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
            const wchar_t* title = isUninstallRun_ ? L"Uninstalling ModernStart..." : L"Installing ModernStart...";
            d2dCtx_->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fmtHero_.Get(),
                               D2D1::RectF(padX, 82.0f, W - padX, 120.0f), br.Get());

            std::wstring statusLine;
            std::vector<std::wstring> logs;
            {
                std::lock_guard<std::mutex> lock(logMutex_);
                statusLine = currentStatusLine_;
                logs = progressLog_;
            }

            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.96f));
            d2dCtx_->DrawTextW(statusLine.c_str(), static_cast<UINT32>(statusLine.size()), fmtBody_.Get(),
                               D2D1::RectF(padX, 126.0f, W - padX, 154.0f), br.Get());

            // Animated progress bar
            const D2D1_RECT_F barBg = D2D1::RectF(padX, 168.0f, W - padX, 182.0f);
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.14f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(barBg, 7.0f, 7.0f), br.Get());

            const float fillW = std::max(14.0f, contentW * std::clamp(displayProgress_, 0.0f, 1.0f));
            const D2D1_RECT_F barFill = D2D1::RectF(padX, 168.0f, padX + fillW, 182.0f);
            br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(barFill, 7.0f, 7.0f), br.Get());

            // Live log card
            const D2D1_ROUNDED_RECT logRR = D2D1::RoundedRect(D2D1::RectF(padX, 204.0f, W - padX, H - 40.0f), 12.0f, 12.0f);
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.05f));
            d2dCtx_->FillRoundedRectangle(logRR, br.Get());
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.09f));
            d2dCtx_->DrawRoundedRectangle(logRR, br.Get(), 1.0f);

            float ly = 220.0f;
            const size_t startIdx = (logs.size() > 7) ? (logs.size() - 7) : 0;
            for (size_t i = startIdx; i < logs.size(); ++i) {
                br->SetColor(Rgba(74, 222, 128, 0.95f));
                d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(padX + 20.0f, ly + 12.0f), 3.5f, 3.5f), br.Get());
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.92f));
                d2dCtx_->DrawTextW(logs[i].c_str(), static_cast<UINT32>(logs[i].size()), fmtBody_.Get(),
                                   D2D1::RectF(padX + 34.0f, ly, W - padX - 14.0f, ly + 24.0f), br.Get());
                ly += 30.0f;
            }
        } else {
            // Step::Complete
            const float cx = W * 0.5f;
            const float cy = 148.0f;
            br->SetColor(setupSuccess_ ? Rgba(34, 197, 94, 0.22f) : Rgba(239, 68, 68, 0.22f));
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 38.0f, 38.0f), br.Get());
            br->SetColor(setupSuccess_ ? Rgba(74, 222, 128, 1.0f) : Rgba(248, 113, 113, 1.0f));
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 38.0f, 38.0f), br.Get(), 2.2f);
            if (setupSuccess_) {
                d2dCtx_->DrawLine(D2D1::Point2F(cx - 14.0f, cy + 1.0f), D2D1::Point2F(cx - 4.0f, cy + 12.0f), br.Get(), 3.2f);
                d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.0f, cy + 12.0f), D2D1::Point2F(cx + 16.0f, cy - 11.0f), br.Get(), 3.2f);
            } else {
                d2dCtx_->DrawLine(D2D1::Point2F(cx - 12.0f, cy - 12.0f), D2D1::Point2F(cx + 12.0f, cy + 12.0f), br.Get(), 3.2f);
                d2dCtx_->DrawLine(D2D1::Point2F(cx + 12.0f, cy - 12.0f), D2D1::Point2F(cx - 12.0f, cy + 12.0f), br.Get(), 3.2f);
            }

            const wchar_t* doneTitle = isUninstallRun_
                                           ? L"ModernStart Uninstalled"
                                           : (setupSuccess_ ? L"ModernStart is Installed!" : L"Setup Encountered an Issue");
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
            Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtCenterHero;
            dwriteFactory_->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             24.0f, L"en-us", fmtCenterHero.GetAddressOf());
            if (fmtCenterHero) {
                fmtCenterHero->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmtCenterHero->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                d2dCtx_->DrawTextW(doneTitle, static_cast<UINT32>(wcslen(doneTitle)), fmtCenterHero.Get(),
                                   D2D1::RectF(padX, 204.0f, W - padX, 244.0f), br.Get());
            }

            std::wstring finalMsg;
            {
                std::lock_guard<std::mutex> lock(logMutex_);
                finalMsg = currentStatusLine_;
            }
            Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtCenterBody;
            dwriteFactory_->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                             13.5f, L"en-us", fmtCenterBody.GetAddressOf());
            if (fmtCenterBody) {
                fmtCenterBody->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                fmtCenterBody->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.96f));
                d2dCtx_->DrawTextW(finalMsg.c_str(), static_cast<UINT32>(finalMsg.size()), fmtCenterBody.Get(),
                                   D2D1::RectF(padX + 20.0f, 250.0f, W - padX - 20.0f, 296.0f), br.Get());
            }

            if (!isUninstallRun_ && setupSuccess_) {
                drawBtn(W - padX - 312.0f, footerY, 172.0f, 38.0f, L"Launch ModernStart", ControlId::LaunchBtn, true);
                drawBtn(W - padX - 128.0f, footerY, 128.0f, 38.0f, L"Finish", ControlId::FinishBtn, false);
            } else {
                drawBtn(W - padX - 140.0f, footerY, 140.0f, 38.0f, L"Finish", ControlId::FinishBtn, true);
            }
        }

        // Outer crisp window border
        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, pal.isLight ? 0.18f : 0.14f));
        d2dCtx_->DrawRoundedRectangle(winRR, br.Get(), 1.2f);

        d2dCtx_->EndDraw();
        swapChain_->Present(0, 0);
    }

    ControlId HitTest(float dipX, float dipY) const {
        for (auto it = controls_.rbegin(); it != controls_.rend(); ++it) {
            if (PtInRectF(it->rect, dipX, dipY)) return it->id;
        }
        return ControlId::None;
    }

    void LaunchInstalledApp() {
        const std::wstring exe = ServiceManager::GetInstallDir() + L"\\" + kModernStartExeName;
        ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, ServiceManager::GetInstallDir().c_str(), SW_SHOWNORMAL);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        SetupWizardWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<SetupWizardWindow*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<SetupWizardWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->HandleMessage(hwnd, msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_NCCALCSIZE:
            if (wParam == TRUE) return 0;
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            Render();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_TIMER:
            if (wParam == kAnimTimerId) {
                const float diff = targetProgress_ - displayProgress_;
                if (std::abs(diff) > 0.003f) {
                    displayProgress_ += diff * 0.18f;
                    Render();
                } else {
                    displayProgress_ = targetProgress_;
                    Render();
                    if (step_ != Step::Progress) {
                        KillTimer(hwnd, kAnimTimerId);
                    }
                }
            }
            return 0;

        case WM_APP_SETUP_PROGRESS:
            targetProgress_ = std::clamp(static_cast<float>(wParam) / 1000.0f, 0.0f, 1.0f);
            Render();
            return 0;

        case WM_APP_SETUP_COMPLETE:
            setupSuccess_ = (wParam != 0);
            targetProgress_ = 1.0f;
            displayProgress_ = 1.0f;
            KillTimer(hwnd, kAnimTimerId);
            step_ = Step::Complete;
            Render();
            return 0;

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            const ControlId h = HitTest(ToDip(GET_X_LPARAM(lParam)), ToDip(GET_Y_LPARAM(lParam)));
            if (h != hoveredId_) {
                hoveredId_ = h;
                Render();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            if (hoveredId_ != ControlId::None) {
                hoveredId_ = ControlId::None;
                Render();
            }
            return 0;

        case WM_LBUTTONDOWN: {
            const float dipX = ToDip(GET_X_LPARAM(lParam));
            const float dipY = ToDip(GET_Y_LPARAM(lParam));
            const ControlId hit = HitTest(dipX, dipY);

            switch (hit) {
            case ControlId::TitleMin:
                ShowWindow(hwnd, SW_MINIMIZE);
                return 0;
            case ControlId::TitleClose:
                if (step_ != Step::Progress) PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            case ControlId::NextBtn:
                step_ = Step::Options;
                Render();
                return 0;
            case ControlId::BackBtn:
                step_ = Step::Welcome;
                Render();
                return 0;
            case ControlId::OptService:
                optService_ = !optService_;
                Render();
                return 0;
            case ControlId::OptStartShortcut:
                optStartShortcut_ = !optStartShortcut_;
                Render();
                return 0;
            case ControlId::OptDesktopShortcut:
                optDesktopShortcut_ = !optDesktopShortcut_;
                Render();
                return 0;
            case ControlId::OptLaunchAfter:
                optLaunchAfter_ = !optLaunchAfter_;
                Render();
                return 0;
            case ControlId::InstallBtn:
                StartInstallWorker(false);
                return 0;
            case ControlId::UninstallBtn:
                StartInstallWorker(true);
                return 0;
            case ControlId::LaunchBtn:
                LaunchInstalledApp();
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            case ControlId::FinishBtn:
                if (!isUninstallRun_ && setupSuccess_ && optLaunchAfter_) {
                    LaunchInstalledApp();
                }
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
                return 0;
            case ControlId::None:
                if (dipY <= kTitleBarHDip) {
                    ReleaseCapture();
                    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                }
                return 0;
            }
            return 0;
        }

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HINSTANCE hInstance_ = nullptr;
    HWND hwnd_ = nullptr;
    int dpi_ = 96;
    MenuConfig menuCfg_{};

    Step step_ = Step::Welcome;
    bool alreadyInstalled_ = false;
    bool isUninstallRun_ = false;
    bool setupSuccess_ = false;

    bool optService_ = true;
    bool optStartShortcut_ = true;
    bool optDesktopShortcut_ = true;
    bool optLaunchAfter_ = true;

    float targetProgress_ = 0.0f;
    float displayProgress_ = 0.0f;

    std::mutex logMutex_;
    std::wstring currentStatusLine_;
    std::vector<std::wstring> progressLog_;
    std::thread worker_;

    std::vector<HitCtrl> controls_;
    ControlId hoveredId_ = ControlId::None;

    Microsoft::WRL::ComPtr<ID3D11Device> d3dDevice_;
    Microsoft::WRL::ComPtr<ID2D1Factory1> d2dFactory_;
    Microsoft::WRL::ComPtr<ID2D1Device> d2dDevice_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> d2dCtx_;
    Microsoft::WRL::ComPtr<IDXGIFactory2> dxgiFactory_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcompDevice_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> targetBitmap_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoWhiteBmp_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> logoDarkBmp_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> compTarget_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> compVisual_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwriteFactory_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtHero_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBrand_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtLabel_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtButton_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtBody_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtValue_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmtStep_;

    CompositionHost compHost_;
    std::unique_ptr<CompositionWindowSlot> compSlot_;
};

int RunSilentInstall(HINSTANCE hInst) {
    CloseRunningModernStartWindows();
    ServiceManager::StopBackgroundService();
    ServiceManager::UnloadShellDll();
    Sleep(180);

    const std::wstring installDir = ServiceManager::GetInstallDir();
    SHCreateDirectoryExW(nullptr, installDir.c_str(), nullptr);

    bool ok = true;
    ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_APP_EXE, installDir + L"\\" + kModernStartExeName);
    ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_SHELL_DLL, installDir + L"\\" + kDllName);
    ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_TAP_DLL, installDir + L"\\" + kTapDllName);
    ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_DWM_DLL, installDir + L"\\" + kDwmDllName);
    ok = ok && ExtractResourceToFile(hInst, IDR_PAYLOAD_LOADER_EXE, installDir + L"\\" + kLoaderExeName);
    if (!ok) return 1;

    wchar_t selfPath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, selfPath, MAX_PATH) > 0) {
        const std::wstring uninstDst = installDir + L"\\Uninstall.exe";
        if (_wcsicmp(selfPath, uninstDst.c_str()) != 0) {
            CopyFileW(selfPath, uninstDst.c_str(), FALSE);
        }
    }

    const std::wstring cmd = L"\"" + installDir + L"\\" + kModernStartExeName + L"\" --install";
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, installDir.c_str(), &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 10000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 0;
    }
    return 1;
}

} // namespace

} // namespace nsm

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR cmdLine, int) {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (cmdLine && (wcsstr(cmdLine, L"/S") || wcsstr(cmdLine, L"--silent"))) {
        return nsm::RunSilentInstall(hInstance);
    }

    const bool autoUninstall = (cmdLine && wcsstr(cmdLine, L"--uninstall") != nullptr);

    nsm::SetupWizardWindow wizard;
    if (!wizard.Create(hInstance, autoUninstall)) {
        return 1;
    }
    const int rc = wizard.RunMessageLoop();
    wizard.Destroy();
    return rc;
}
