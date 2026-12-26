#include "app/AppWindow.h"

#include "app/DwmCornerManager.h"
#include "app/ServiceManager.h"
#include "common/AppResources.h"
#include "common/LogoLoader.h"
#include "common/Version.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwctype>
#include <thread>
#include <unordered_map>

namespace nsm {

namespace {

constexpr float kDefaultWinWidthDip = 980.0f;
constexpr float kDefaultWinHeightDip = 700.0f;
constexpr float kMinWinWidthDip = 640.0f;
constexpr float kMinWinHeightDip = 460.0f;
constexpr float kCaptionBtnWDip = 46.0f;
constexpr float kCaptionBtnHDip = 36.0f;
constexpr float kTitleDragHDip = 40.0f;
constexpr float kTopNavHDip = 52.0f;
constexpr float kTopChromeHDip = kTitleDragHDip + kTopNavHDip;
constexpr float kFooterHDip = 0.0f;
constexpr float kCardRadiusDip = 24.0f;
constexpr float kResizeBorderDip = 6.0f;
constexpr UINT_PTR kStatusTimerId = 201;
constexpr UINT_PTR kAnimTimerId = 202;
constexpr UINT WM_APP_UPDATE_CHECK_DONE = WM_APP + 102;
constexpr UINT WM_APP_UPDATE_DL_DONE = WM_APP + 103;
constexpr UINT WM_APP_DWM_ACTION_DONE = WM_APP + 104;

D2D1_COLOR_F Rgba(uint8_t r, uint8_t g, uint8_t b, float a) {
    return D2D1::ColorF(r / 255.0f, g / 255.0f, b / 255.0f, std::clamp(a, 0.0f, 1.0f));
}

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

float NormFromVal(float val, float minV, float maxV) {
    if (maxV <= minV) return 0.0f;
    return std::clamp((val - minV) / (maxV - minV), 0.0f, 1.0f);
}

float ValFromNorm(float norm, float minV, float maxV) {
    return minV + std::clamp(norm, 0.0f, 1.0f) * (maxV - minV);
}

constexpr BackdropStyle kBackdrops[4] = {
    BackdropStyle::Acrylic,
    BackdropStyle::Mica,
    BackdropStyle::Solid,
    BackdropStyle::Clear,
};

constexpr const wchar_t* kBackdropNames[4] = {
    L"Acrylic", L"Mica", L"Solid", L"Clear"
};

constexpr const wchar_t* kBorderNames[4] = {
    L"Subtle", L"Crisp", L"Accent", L"None"
};

constexpr const wchar_t* kThemeNames[5] = {
    L"Charcoal", L"Obsidian", L"Slate", L"Midnight", L"Light"
};

int BackdropIndex(BackdropStyle b) {
    for (int i = 0; i < 4; ++i) {
        if (kBackdrops[i] == b) return i;
    }
    return 0;
}

constexpr const wchar_t* kMaxModeNames[3] = {
    L"Keep pill", L"Restyle", L"Full width"
};

constexpr BackdropStyle kCtxBackdrops[3] = {
    BackdropStyle::Acrylic,
    BackdropStyle::Clear,
    BackdropStyle::Solid,
};

constexpr const wchar_t* kCtxBackdropNames[3] = {
    L"Acrylic", L"Clear", L"Solid"
};

int CtxBackdropIndex(BackdropStyle b) {
    if (b == BackdropStyle::Clear) return 1;
    if (b == BackdropStyle::Solid) return 2;
    return 0;
}

constexpr const wchar_t* kCornerStyleNames[3] = {
    L"Sharp", L"Small", L"Rounded"
};

constexpr const wchar_t* kMenuPositionNames[3] = {
    L"Bottom", L"Top", L"Center"
};

constexpr const wchar_t* kCtxDensityNames[3] = {
    L"Compact", L"Normal", L"Spacious"
};

constexpr const wchar_t* kAlignNames[2] = {
    L"Left", L"Center"
};

constexpr const wchar_t* kCombineNames[3] = {
    L"Always", L"When full", L"Never"
};

constexpr const wchar_t* kSearchModeNames[3] = {
    L"Hidden", L"Icon", L"Box"
};

constexpr const wchar_t* kWidgetLayoutNames[3] = {
    L"Row", L"Column", L"Grid"
};

constexpr const wchar_t* kWidgetBackdropNames[3] = {
    L"None", L"Pill", L"Tiles"
};

constexpr const wchar_t* kWidgetShadowNames[4] = {
    L"None", L"Ground", L"Ambient", L"Both"
};

constexpr const wchar_t* kClockFontNames[3] = {
    L"Sans", L"Serif", L"Mono"
};

constexpr const wchar_t* kCornerPresetNames[4] = {
    L"Sharp (0)", L"Subtle (6)", L"Soft (12)", L"Pill (20)"
};

constexpr const wchar_t* kMaxCornerModeNames[3] = {
    L"Square", L"Snapped", L"Snapped & Max"
};

int CornerStyleIndex(float radiusDip) {
    if (radiusDip <= 2.0f) return 0;
    if (radiusDip <= 6.0f) return 1;
    return 2;
}

constexpr uint8_t kThemeSwatches[5][3] = {
    {42, 44, 50},   // Charcoal
    {15, 16, 20},   // Obsidian
    {36, 50, 66},   // Slate
    {26, 33, 62},   // Midnight
    {240, 242, 246} // Light
};

void WriteIniInt(const wchar_t* path, const wchar_t* section, const wchar_t* key, int value) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"%d", value);
    WritePrivateProfileStringW(section, key, buf, path);
}

std::wstring FileBaseName(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

} // namespace

AppWindow::AppWindow() {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFreqInv_ = (freq.QuadPart > 0) ? (1.0 / static_cast<double>(freq.QuadPart)) : 0.0;
    menuCfg_.LoadFromRegistry();
    tbCfg_.LoadFromRegistry();
    ctxCfg_.LoadFromRegistry();
    widgetCfg_.LoadFromRegistry();
    selectedBarIdx_ = 0;
    barCfg_.LoadFromRegistry(selectedBarIdx_);
    cornersCfg_.LoadFromRegistry();
}

AppWindow::~AppWindow() {
    Destroy();
}

int AppWindow::ToPx(float dip) const {
    return static_cast<int>(std::lround(dip * (static_cast<float>(dpi_) / 96.0f)));
}

float AppWindow::ToDip(int px) const {
    return static_cast<float>(px) * (96.0f / static_cast<float>(dpi_));
}

AppWindow::Palette AppWindow::PaletteForTheme(ThemePreset) {
    // Obsidian monochrome palette: jet-black canvas (#080809), elevated dark cards (#101114),
    // subtle hairline borders (#222429), crisp white active accents (#F4F4F5), cool gray secondary text (#8A8D96).
    return {false,
            8, 8, 9,       // canvas (#080809)
            12, 13, 15,    // rail / recessed (#0C0D0F)
            16, 17, 20,    // surf / card (#101114)
            27, 29, 34,    // raised / hover (#1B1D22)
            34, 36, 41,    // border (#222429)
            244, 244, 245, // text (#F4F4F5)
            161, 164, 173, // muted (#A1A4AD)
            244, 244, 245, // accent (#F4F4F5 monochrome white)
            255};
}

AppWindow::Palette AppWindow::ActivePalette() const {
    return PaletteForTheme(menuCfg_.theme);
}

void AppWindow::ShowToast(const std::wstring& message) {
    statusBanner_ = message;
    toastExpireTick_ = GetTickCount64() + 4500ULL;
}

void AppWindow::SortInstalledApps() {
    std::stable_sort(installedApps_.begin(), installedApps_.end(),
                     [](const InstalledAppItem& a, const InstalledAppItem& b) {
                         if (a.pinned != b.pinned) return a.pinned > b.pinned;
                         if (a.pinned && b.pinned && a.pinOrder != b.pinOrder) return a.pinOrder < b.pinOrder;
                         return a.titleLower < b.titleLower;
                     });
}

void AppWindow::SavePinnedOrderToRegistry() {
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Pinned";
    RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD order = 1;
        for (auto& app : installedApps_) {
            if (!app.pinned) {
                app.pinOrder = 0;
                continue;
            }
            app.pinOrder = order;
            RegSetValueExW(hKey, app.regKey.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&order), sizeof(order));
            ++order;
        }
        RegCloseKey(hKey);
    }
}

void AppWindow::LoadInstalledApps(bool forceReload) {
    if (appsLoaded_ && !forceReload) return;
    appsLoaded_ = true;
    installedApps_.clear();

    auto toLower = [](const std::wstring& s) {
        std::wstring out = s;
        for (wchar_t& c : out) c = static_cast<wchar_t>(std::towlower(c));
        return out;
    };

    // Read pinned keys & order from HKCU\Software\ModernStart\Pinned
    std::unordered_map<std::wstring, uint32_t> pinnedKeys;
    HKEY hPin = nullptr;
    const std::wstring pinSubkey = std::wstring(kRegistrySubkey) + L"\\Pinned";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, pinSubkey.c_str(), 0, KEY_READ, &hPin) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[512]{};
        DWORD valNameLen = 512;
        DWORD valType = 0;
        DWORD valData = 0;
        DWORD valSize = sizeof(valData);
        while (RegEnumValueW(hPin, idx++, valName, &valNameLen, nullptr, &valType,
                             reinterpret_cast<LPBYTE>(&valData), &valSize) == ERROR_SUCCESS) {
            if (valType == REG_DWORD && valData != 0) {
                pinnedKeys[valName] = valData;
            }
            valNameLen = 512;
            valSize = sizeof(valData);
        }
        RegCloseKey(hPin);
    }

    // Read widget apps & order for selectedBarIdx_
    std::unordered_map<std::wstring, uint32_t> widgetKeys;
    HKEY hWdg = nullptr;
    const std::wstring wdgSubkey = std::wstring(kRegistrySubkey) + L"\\" + AppBarConfig::AppsSubkeyName(selectedBarIdx_);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, wdgSubkey.c_str(), 0, KEY_READ, &hWdg) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[512]{};
        DWORD valNameLen = 512;
        DWORD valType = 0;
        DWORD valData = 0;
        DWORD valSize = sizeof(valData);
        while (RegEnumValueW(hWdg, idx++, valName, &valNameLen, nullptr, &valType,
                             reinterpret_cast<LPBYTE>(&valData), &valSize) == ERROR_SUCCESS) {
            if (valType == REG_DWORD && valData != 0) {
                widgetKeys[valName] = valData;
            }
            valNameLen = 512;
            valSize = sizeof(valData);
        }
        RegCloseKey(hWdg);
    }

    // Read custom icon overrides from HKCU\Software\ModernStart\CustomIcons
    std::unordered_map<std::wstring, bool> customIconKeys;
    HKEY hIcon = nullptr;
    const std::wstring iconSubkey = std::wstring(kRegistrySubkey) + L"\\CustomIcons";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, iconSubkey.c_str(), 0, KEY_READ, &hIcon) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[512]{};
        DWORD valNameLen = 512;
        DWORD valType = 0;
        while (RegEnumValueW(hIcon, idx++, valName, &valNameLen, nullptr, &valType, nullptr, nullptr) == ERROR_SUCCESS) {
            if (valType == REG_SZ) {
                customIconKeys[valName] = true;
            }
            valNameLen = 512;
        }
        RegCloseKey(hIcon);
    }

    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Microsoft::WRL::ComPtr<IShellItem> appsFolder;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&appsFolder))) && appsFolder) {
        Microsoft::WRL::ComPtr<IEnumShellItems> enumerator;
        if (SUCCEEDED(appsFolder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&enumerator))) && enumerator) {
            std::unordered_map<std::wstring, size_t> seenLower;
            Microsoft::WRL::ComPtr<IShellItem> item;
            ULONG fetched = 0;
            while (enumerator->Next(1, item.ReleaseAndGetAddressOf(), &fetched) == S_OK && fetched == 1) {
                PWSTR nameStr = nullptr;
                PWSTR parseStr = nullptr;
                const HRESULT hrName = item->GetDisplayName(SIGDN_NORMALDISPLAY, &nameStr);
                const HRESULT hrParse = item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parseStr);
                if (SUCCEEDED(hrName) && nameStr && nameStr[0] != L'\0') {
                    InstalledAppItem entry;
                    entry.title = nameStr;
                    entry.titleLower = toLower(entry.title);
                    entry.regKey = (SUCCEEDED(hrParse) && parseStr && parseStr[0] != L'\0')
                                       ? std::wstring(parseStr)
                                       : entry.titleLower;
                    auto pit = pinnedKeys.find(entry.regKey);
                    if (pit != pinnedKeys.end()) {
                        entry.pinned = true;
                        entry.pinOrder = pit->second;
                    }
                    auto wit = widgetKeys.find(entry.regKey);
                    if (wit != widgetKeys.end()) {
                        entry.widgetPinned = true;
                        entry.widgetOrder = wit->second;
                    }
                    entry.hasCustomIcon = (customIconKeys.find(entry.regKey) != customIconKeys.end());

                    auto it = seenLower.find(entry.titleLower);
                    if (it == seenLower.end()) {
                        seenLower[entry.titleLower] = installedApps_.size();
                        installedApps_.push_back(std::move(entry));
                    } else if (entry.pinned && !installedApps_[it->second].pinned) {
                        installedApps_[it->second] = std::move(entry);
                    }
                }
                if (nameStr) CoTaskMemFree(nameStr);
                if (parseStr) CoTaskMemFree(parseStr);
            }
        }
    }
    if (SUCCEEDED(coHr)) CoUninitialize();

    SortInstalledApps();
}

void AppWindow::ToggleInstalledAppPin(int appIndex) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    auto& app = installedApps_[static_cast<size_t>(appIndex)];
    app.pinned = !app.pinned;
    if (app.pinned) {
        uint32_t maxOrder = 0;
        for (const auto& a : installedApps_) {
            if (a.pinned && &a != &app && a.pinOrder > maxOrder) maxOrder = a.pinOrder;
        }
        app.pinOrder = maxOrder + 1;
    } else {
        app.pinOrder = 0;
    }

    const std::wstring toastName = app.title;
    const bool nowPinned = app.pinned;
    SortInstalledApps();
    SavePinnedOrderToRegistry();
    ServiceManager::SignalLiveConfigReload(false);
    ShowToast(nowPinned ? (L"Pinned " + toastName + L" to app strip.")
                        : (L"Unpinned " + toastName + L" from app strip."));
    Render();
}

void AppWindow::MoveInstalledAppPin(int appIndex, int delta) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    if (!installedApps_[static_cast<size_t>(appIndex)].pinned) return;

    int pinnedCount = 0;
    for (const auto& a : installedApps_) {
        if (a.pinned) ++pinnedCount;
        else break;
    }
    const int targetIdx = appIndex + delta;
    if (targetIdx < 0 || targetIdx >= pinnedCount) return;

    std::swap(installedApps_[static_cast<size_t>(appIndex)], installedApps_[static_cast<size_t>(targetIdx)]);
    SavePinnedOrderToRegistry();
    ServiceManager::SignalLiveConfigReload(false);
    Render();
}

void AppWindow::PickCustomIconForApp(int appIndex) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    auto& app = installedApps_[static_cast<size_t>(appIndex)];

    wchar_t fileBuf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"Icons and Images (*.svg;*.png;*.ico;*.jpg;*.bmp;*.exe)\0*.svg;*.png;*.ico;*.jpg;*.jpeg;*.bmp;*.webp;*.exe;*.dll\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"Choose custom app icon";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\CustomIcons";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        const std::wstring pathStr = fileBuf;
        RegSetValueExW(hKey, app.regKey.c_str(), 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(pathStr.c_str()),
                       static_cast<DWORD>((pathStr.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(hKey);
        app.hasCustomIcon = true;
        ServiceManager::SignalLiveConfigReload(false);
        ShowToast(L"Updated icon for " + app.title + L".");
        Render();
    }
}

void AppWindow::ClearCustomIconForApp(int appIndex) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    auto& app = installedApps_[static_cast<size_t>(appIndex)];

    HKEY hKey = nullptr;
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\CustomIcons";
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_WRITE, &hKey) == ERROR_SUCCESS) {
        RegDeleteValueW(hKey, app.regKey.c_str());
        RegCloseKey(hKey);
    }
    app.hasCustomIcon = false;
    ServiceManager::SignalLiveConfigReload(false);
    ShowToast(L"Restored default icon for " + app.title + L".");
    Render();
}

void AppWindow::ClearAllPinnedApps() {
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\Pinned";
    RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
    for (auto& app : installedApps_) {
        app.pinned = false;
        app.pinOrder = 0;
    }
    SortInstalledApps();
    ServiceManager::SignalLiveConfigReload(false);
    ShowToast(L"Cleared all pinned apps.");
    Render();
}

void AppWindow::ReloadWidgetAppsSelection() {
    std::unordered_map<std::wstring, uint32_t> widgetKeys;
    HKEY hWdg = nullptr;
    const std::wstring wdgSubkey = std::wstring(kRegistrySubkey) + L"\\" + AppBarConfig::AppsSubkeyName(selectedBarIdx_);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, wdgSubkey.c_str(), 0, KEY_READ, &hWdg) == ERROR_SUCCESS) {
        DWORD idx = 0;
        wchar_t valName[512]{};
        DWORD valNameLen = 512;
        DWORD valType = 0;
        DWORD valData = 0;
        DWORD valSize = sizeof(valData);
        while (RegEnumValueW(hWdg, idx++, valName, &valNameLen, nullptr, &valType,
                             reinterpret_cast<LPBYTE>(&valData), &valSize) == ERROR_SUCCESS) {
            if (valType == REG_DWORD && valData != 0) {
                widgetKeys[valName] = valData;
            }
            valNameLen = 512;
            valSize = sizeof(valData);
        }
        RegCloseKey(hWdg);
    }
    for (auto& app : installedApps_) {
        auto wit = widgetKeys.find(app.regKey);
        if (wit != widgetKeys.end()) {
            app.widgetPinned = true;
            app.widgetOrder = wit->second;
        } else {
            app.widgetPinned = false;
            app.widgetOrder = 0;
        }
    }
}

void AppWindow::SelectWidgetBar(int barIdx) {
    selectedBarIdx_ = std::clamp(barIdx, 0, std::max(0, widgetCfg_.appBarCount - 1));
    barCfg_.LoadFromRegistry(selectedBarIdx_);
    if (appsLoaded_) {
        ReloadWidgetAppsSelection();
    }
    Render();
}

void AppWindow::SaveWidgetAppsToRegistry() {
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\" + AppBarConfig::AppsSubkeyName(selectedBarIdx_);
    RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());

    std::vector<InstalledAppItem*> selected;
    for (auto& app : installedApps_) {
        if (app.widgetPinned) selected.push_back(&app);
    }
    std::stable_sort(selected.begin(), selected.end(), [](const InstalledAppItem* a, const InstalledAppItem* b) {
        if (a->widgetOrder != b->widgetOrder) return a->widgetOrder < b->widgetOrder;
        return a->titleLower < b->titleLower;
    });

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD order = 1;
        for (auto* app : selected) {
            app->widgetOrder = order;
            RegSetValueExW(hKey, app->regKey.c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&order), sizeof(order));
            ++order;
        }
        RegCloseKey(hKey);
    }
}

void AppWindow::ToggleWidgetApp(int appIndex) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    auto& app = installedApps_[static_cast<size_t>(appIndex)];
    app.widgetPinned = !app.widgetPinned;
    if (app.widgetPinned) {
        uint32_t maxOrder = 0;
        for (const auto& a : installedApps_) {
            if (a.widgetPinned && &a != &app && a.widgetOrder > maxOrder) maxOrder = a.widgetOrder;
        }
        app.widgetOrder = maxOrder + 1;
        if (!widgetCfg_.enabled) {
            widgetCfg_.enabled = true;
            widgetCfg_.SaveToRegistry(false);
        }
        if (!barCfg_.enabled) {
            barCfg_.enabled = true;
            barCfg_.SaveToRegistry(selectedBarIdx_, false);
        }
    } else {
        app.widgetOrder = 0;
    }
    SaveWidgetAppsToRegistry();
    ServiceManager::SignalLiveConfigReload(false);
    ShowToast(app.widgetPinned ? (L"Added " + app.title + L" to App Bar " + std::to_wstring(selectedBarIdx_ + 1) + L".")
                               : (L"Removed " + app.title + L" from App Bar " + std::to_wstring(selectedBarIdx_ + 1) + L"."));
    Render();
}

void AppWindow::MoveWidgetApp(int appIndex, int delta) {
    if (appIndex < 0 || appIndex >= static_cast<int>(installedApps_.size())) return;
    if (!installedApps_[static_cast<size_t>(appIndex)].widgetPinned) return;

    std::vector<int> ordered;
    for (int i = 0; i < static_cast<int>(installedApps_.size()); ++i) {
        if (installedApps_[static_cast<size_t>(i)].widgetPinned) ordered.push_back(i);
    }
    std::stable_sort(ordered.begin(), ordered.end(), [&](int a, int b) {
        const auto& ia = installedApps_[static_cast<size_t>(a)];
        const auto& ib = installedApps_[static_cast<size_t>(b)];
        if (ia.widgetOrder != ib.widgetOrder) return ia.widgetOrder < ib.widgetOrder;
        return ia.titleLower < ib.titleLower;
    });

    int pos = -1;
    for (int i = 0; i < static_cast<int>(ordered.size()); ++i) {
        if (ordered[static_cast<size_t>(i)] == appIndex) { pos = i; break; }
    }
    const int targetPos = pos + delta;
    if (pos < 0 || targetPos < 0 || targetPos >= static_cast<int>(ordered.size())) return;

    std::swap(ordered[static_cast<size_t>(pos)], ordered[static_cast<size_t>(targetPos)]);
    for (int i = 0; i < static_cast<int>(ordered.size()); ++i) {
        installedApps_[static_cast<size_t>(ordered[static_cast<size_t>(i)])].widgetOrder = static_cast<uint32_t>(i + 1);
    }
    SaveWidgetAppsToRegistry();
    ServiceManager::SignalLiveConfigReload(false);
    Render();
}

void AppWindow::ClearAllWidgetApps() {
    const std::wstring subkey = std::wstring(kRegistrySubkey) + L"\\" + AppBarConfig::AppsSubkeyName(selectedBarIdx_);
    RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
    for (auto& app : installedApps_) {
        app.widgetPinned = false;
        app.widgetOrder = 0;
    }
    ServiceManager::SignalLiveConfigReload(false);
    ShowToast(L"Cleared all desktop widget apps.");
    Render();
}

bool AppWindow::InitDeviceResources() {
    D3D_FEATURE_LEVEL fl{};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                 nullptr, 0, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), &fl, nullptr))) {
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                                     nullptr, 0, D3D11_SDK_VERSION, d3dDevice_.GetAddressOf(), &fl, nullptr))) {
            return false;
        }
    }

    Microsoft::WRL::ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(d3dDevice_.As(&dxgiDevice))) return false;

    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(dxgiFactory_.GetAddressOf())))) return false;

    D2D1_FACTORY_OPTIONS opts{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                 &opts, reinterpret_cast<void**>(d2dFactory_.GetAddressOf())))) {
        return false;
    }
    if (FAILED(d2dFactory_->CreateDevice(dxgiDevice.Get(), d2dDevice_.GetAddressOf()))) return false;
    if (FAILED(d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dCtx_.GetAddressOf()))) return false;
    if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(dcompDevice_.GetAddressOf())))) return false;

    compHost_.Initialize();

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwriteFactory_.GetAddressOf())))) {
        return false;
    }

    auto makeFmt = [&](const wchar_t* family, float sizeDip, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                       Microsoft::WRL::ComPtr<IDWriteTextFormat>& out) {
        dwriteFactory_->CreateTextFormat(
            family, nullptr, weight,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            sizeDip, L"en-us", out.GetAddressOf());
        if (!out) {
            dwriteFactory_->CreateTextFormat(
                L"Segoe UI", nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                sizeDip, L"en-us", out.GetAddressOf());
        }
        if (out) {
            out->SetTextAlignment(align);
            out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    };

    makeFmt(L"Segoe UI Variable Display", 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtBrand_);
    makeFmt(L"Segoe UI Variable Display", 24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtPageTitle_);
    makeFmt(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSubtitle_);
    makeFmt(L"Segoe UI Variable Text", 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSection_);
    makeFmt(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, fmtNav_);
    makeFmt(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, fmtLabel_);
    makeFmt(L"Segoe UI Variable Text", 13.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_TRAILING, fmtValue_);
    makeFmt(L"Segoe UI Variable Text", 12.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, fmtChip_);
    makeFmt(L"Segoe UI Variable Text", 12.0f, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_LEADING, fmtSmall_);
    makeFmt(L"Segoe UI Variable Text", 11.0f, DWRITE_FONT_WEIGHT_REGULAR, DWRITE_TEXT_ALIGNMENT_LEADING, fmtMini_);

    return true;
}

bool AppWindow::InitSurface() {
    if (!hwnd_ || !dxgiFactory_ || !d2dCtx_) return false;

    compSlot_.reset();
    if (d2dCtx_) d2dCtx_->SetTarget(nullptr);
    targetBitmap_.Reset();
    swapChain_.Reset();
    compTarget_.Reset();
    compVisual_.Reset();

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const int wPx = std::max(1, static_cast<int>(rc.right - rc.left));
    const int hPx = std::max(1, static_cast<int>(rc.bottom - rc.top));
    surfaceWidthPx_ = wPx;
    surfaceHeightPx_ = hPx;
    winWidthDip_ = ToDip(wPx);
    winHeightDip_ = ToDip(hPx);

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = static_cast<UINT>(wPx);
    scDesc.Height = static_cast<UINT>(hPx);
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(dxgiFactory_->CreateSwapChainForComposition(
            d3dDevice_.Get(), &scDesc, nullptr, swapChain_.GetAddressOf())) || !swapChain_) {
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
        compHost_.CreateWindowSlot(
            hwnd_, swapChain_.Get(),
            static_cast<float>(wPx), static_cast<float>(hPx),
            0.0f, appAcrylicBg_ ? BackdropStyle::Acrylic : BackdropStyle::Solid, compSlot_);
    } else if (dcompDevice_) {
        dcompDevice_->CreateTargetForHwnd(hwnd_, FALSE, compTarget_.GetAddressOf());
        dcompDevice_->CreateVisual(compVisual_.GetAddressOf());
        if (compTarget_ && compVisual_) {
            compVisual_->SetContent(swapChain_.Get());
            compTarget_->SetRoot(compVisual_.Get());
            dcompDevice_->Commit();
        }
    }
    return true;
}

bool AppWindow::ResizeSurface(int wPx, int hPx) {
    if (!hwnd_ || !swapChain_ || !d2dCtx_ || wPx <= 0 || hPx <= 0) return false;
    winWidthDip_ = ToDip(wPx);
    winHeightDip_ = ToDip(hPx);

    if (wPx == surfaceWidthPx_ && hPx == surfaceHeightPx_) {
        if (compHost_.IsAvailable() && compSlot_) {
            compHost_.UpdateSlot(compSlot_.get(), appAcrylicBg_ ? BackdropStyle::Acrylic : BackdropStyle::Solid,
                                 static_cast<float>(wPx), static_cast<float>(hPx), 0.0f, 1.0f);
        }
        return true;
    }

    d2dCtx_->SetTarget(nullptr);
    targetBitmap_.Reset();

    if (FAILED(swapChain_->ResizeBuffers(0, static_cast<UINT>(wPx), static_cast<UINT>(hPx),
                                         DXGI_FORMAT_UNKNOWN, 0))) {
        return InitSurface();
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

    surfaceWidthPx_ = wPx;
    surfaceHeightPx_ = hPx;

    if (compHost_.IsAvailable() && compSlot_) {
        compHost_.UpdateSlot(compSlot_.get(), appAcrylicBg_ ? BackdropStyle::Acrylic : BackdropStyle::Solid,
                             static_cast<float>(wPx), static_cast<float>(hPx), 0.0f, 1.0f);
    } else if (dcompDevice_) {
        dcompDevice_->Commit();
    }
    return true;
}

void AppWindow::ApplyWindowAttributes() {
    if (!hwnd_) return;
    const Palette pal = ActivePalette();
    const BOOL dark = pal.isLight ? FALSE : TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd_, &margins);

    const BOOL useHostBackdrop = (appAcrylicBg_ && compHost_.IsAvailable()) ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_HOSTBACKDROPBRUSH, &useHostBackdrop, sizeof(useHostBackdrop));
    const DWM_WINDOW_CORNER_PREFERENCE roundCorner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &roundCorner, sizeof(roundCorner));
    const DWM_SYSTEMBACKDROP_TYPE backdropAttr = appAcrylicBg_
        ? (compHost_.IsAvailable() ? DWMSBT_NONE : DWMSBT_TRANSIENTWINDOW)
        : DWMSBT_NONE;
    DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdropAttr, sizeof(backdropAttr));
    const COLORREF borderCol = RGB(pal.borderR, pal.borderG, pal.borderB);
    DwmSetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &borderCol, sizeof(borderCol));

    if (compHost_.IsAvailable() && compSlot_) {
        const float wPx = static_cast<float>(std::max(1, surfaceWidthPx_));
        const float hPx = static_cast<float>(std::max(1, surfaceHeightPx_));
        compHost_.UpdateSlot(compSlot_.get(), appAcrylicBg_ ? BackdropStyle::Acrylic : BackdropStyle::Solid,
                             wPx, hPx, 0.0f, 1.0f);
    }
}

void AppWindow::LoadAppPrefs() {
    appAcrylicBg_ = true;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\ModernStart", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD val = 1;
        DWORD cb = sizeof(val);
        if (RegQueryValueExW(key, L"AppAcrylicBg", nullptr, nullptr, reinterpret_cast<BYTE*>(&val), &cb) == ERROR_SUCCESS) {
            appAcrylicBg_ = (val != 0);
        }
        RegCloseKey(key);
    }
}

void AppWindow::SaveAppPrefs() const {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\ModernStart", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        const DWORD val = appAcrylicBg_ ? 1u : 0u;
        RegSetValueExW(key, L"AppAcrylicBg", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(key);
    }
}

bool AppWindow::Create(HINSTANCE hInstance, int initialTab) {
    hInstance_ = hInstance;
    LoadAppPrefs();
    activeTab_ = std::clamp(initialTab, 0, 6);
    for (int i = 0; i < 7; ++i) {
        tabActiveBlend_[i] = (i == activeTab_) ? 1.0f : 0.0f;
    }
    navIndInitialized_ = false;

    if (!InitDeviceResources()) return false;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &AppWindow::WndProc;
    wc.hInstance = hInstance_;
    wc.hIcon = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(hInstance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kModernStartAppClass;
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

    const int maxW = std::max(ToPx(kMinWinWidthDip), static_cast<int>(mi.rcWork.right - mi.rcWork.left - 48));
    const int maxH = std::max(ToPx(kMinWinHeightDip), static_cast<int>(mi.rcWork.bottom - mi.rcWork.top - 48));
    const int wPx = std::min(ToPx(kDefaultWinWidthDip), maxW);
    const int hPx = std::min(ToPx(kDefaultWinHeightDip), maxH);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - wPx) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - hPx) / 2;

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kModernStartAppClass,
        L"ModernStart",
        WS_OVERLAPPEDWINDOW,
        x, y, wPx, hPx,
        nullptr, nullptr, hInstance_, this);
    if (!hwnd_) return false;

    const UINT actualDpi = GetDpiForWindow(hwnd_);
    if (actualDpi > 0 && static_cast<int>(actualDpi) != dpi_) {
        dpi_ = static_cast<int>(actualDpi);
        const int rw = std::min(ToPx(kDefaultWinWidthDip), maxW);
        const int rh = std::min(ToPx(kDefaultWinHeightDip), maxH);
        const int rx = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - rw) / 2;
        const int ry = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - rh) / 2;
        SetWindowPos(hwnd_, nullptr, rx, ry, rw, rh, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    } else {
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }

    if (!InitSurface()) return false;
    LoadEmbeddedLogoBitmaps(hInstance_, IDR_LOGO_PNG, d2dCtx_.Get(), logoWhiteBmp_, logoDarkBmp_);
    ApplyWindowAttributes();
    tbCfg_.SyncSystemSettingsFromOS();
    RefreshLiveStatus(true);

    if (activeTab_ == 1 || activeTab_ == 3) {
        LoadInstalledApps();
    }
    SetTimer(hwnd_, kStatusTimerId, 1500, nullptr);
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd_);
    Render();
    StartUpdateCheck(false);
    return true;
}

void AppWindow::StartUpdateCheck(bool userInitiated) {
    if (updateChecking_ || updateDownloading_ || !hwnd_) return;
    updateChecking_ = true;
    updateUserInitiated_ = userInitiated;
    updateStatusText_ = L"Checking GitHub releases...";
    if (activeTab_ == 6) Render();

    HWND targetHwnd = hwnd_;
    std::thread([this, targetHwnd]() {
        ServiceManager::UpdateCheckResult res = ServiceManager::CheckForGitHubUpdate();
        {
            std::lock_guard<std::mutex> lock(updateMutex_);
            pendingUpdateResult_ = std::move(res);
        }
        if (IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, WM_APP_UPDATE_CHECK_DONE, 0, 0);
        }
    }).detach();
}

void AppWindow::StartUpdateDownload() {
    if (updateDownloading_ || !updateAvailable_ || updateDownloadUrl_.empty() || !hwnd_) return;
    updateDownloading_ = true;
    updateStatusText_ = L"Downloading " + updateLatestVer_ + L"...";
    Render();

    HWND targetHwnd = hwnd_;
    std::wstring url = updateDownloadUrl_;
    std::thread([this, targetHwnd, url]() {
        std::wstring err;
        const bool ok = ServiceManager::DownloadAndLaunchUpdate(url, &err);
        {
            std::lock_guard<std::mutex> lock(updateMutex_);
            pendingDownloadOk_ = ok;
            pendingDownloadErr_ = std::move(err);
        }
        if (IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, WM_APP_UPDATE_DL_DONE, 0, 0);
        }
    }).detach();
}

void AppWindow::Destroy() {
    if (hwnd_) {
        KillTimer(hwnd_, kStatusTimerId);
        KillTimer(hwnd_, kAnimTimerId);
        animTimerActive_ = false;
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

void AppWindow::StartAnimTimer() {
    if (!hwnd_ || animTimerActive_) return;
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    lastAnimSec_ = static_cast<double>(li.QuadPart) * qpcFreqInv_;
    animTimerActive_ = true;
    SetTimer(hwnd_, kAnimTimerId, 8, nullptr);
}

float AppWindow::GetSwitchAnim(ControlId id, bool targetOn) {
    const int key = static_cast<int>(id);
    const float target = targetOn ? 1.0f : 0.0f;
    auto it = switchAnim_.find(key);
    if (it == switchAnim_.end()) {
        switchAnim_[key] = target;
        return target;
    }
    if (std::abs(it->second - target) > 0.005f) {
        StartAnimTimer();
    }
    return it->second;
}

void AppWindow::StepAnimations() {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    const double nowSec = static_cast<double>(li.QuadPart) * qpcFreqInv_;
    const float dt = std::clamp(static_cast<float>(nowSec - lastAnimSec_), 0.001f, 0.05f);
    lastAnimSec_ = nowSec;

    const float fastEase = 1.0f - std::exp(-22.0f * dt);
    const float medEase = 1.0f - std::exp(-16.0f * dt);
    bool stillActive = false;

    if (navIndInitialized_) {
        if (std::abs(navIndX_ - targetNavIndX_) > 0.25f || std::abs(navIndW_ - targetNavIndW_) > 0.25f) {
            navIndX_ += (targetNavIndX_ - navIndX_) * fastEase;
            navIndW_ += (targetNavIndW_ - navIndW_) * fastEase;
            stillActive = true;
        } else {
            navIndX_ = targetNavIndX_;
            navIndW_ = targetNavIndW_;
        }
    }

    for (int i = 0; i < 7; ++i) {
        const float target = (i == activeTab_) ? 1.0f : 0.0f;
        if (std::abs(tabActiveBlend_[i] - target) > 0.005f) {
            tabActiveBlend_[i] += (target - tabActiveBlend_[i]) * medEase;
            stillActive = true;
        } else {
            tabActiveBlend_[i] = target;
        }
    }

    if (std::abs(contentSlideY_) > 0.15f) {
        contentSlideY_ *= (1.0f - fastEase);
        stillActive = true;
    } else {
        contentSlideY_ = 0.0f;
    }

    auto targetSwitchVal = [&](ControlId id, bool& outVal) -> bool {
        switch (id) {
        case ControlId::SmEnabled: outVal = menuCfg_.enabled; return true;
        case ControlId::SmAutoTheme: outVal = menuCfg_.autoTheme; return true;
        case ControlId::TbEnabled: outVal = tbCfg_.enabled; return true;
        case ControlId::TbSyncMenu: outVal = tbCfg_.syncWithMenu; return true;
        case ControlId::TbScrollVolume: outVal = tbCfg_.scrollVolume; return true;
        case ControlId::TbTaskView: outVal = tbCfg_.showTaskView; return true;
        case ControlId::TbWidgets: outVal = tbCfg_.showWidgets; return true;
        case ControlId::TbClockSeconds: outVal = tbCfg_.showClockSeconds; return true;
        case ControlId::TbAutoHide: outVal = tbCfg_.autoHide; return true;
        case ControlId::CtxEnabled: outVal = ctxCfg_.enabled; return true;
        case ControlId::CtxSyncMenu: outVal = ctxCfg_.syncWithMenu; return true;
        case ControlId::CtxBoldText: outVal = ctxCfg_.boldText; return true;
        case ControlId::CtxAccentBar: outVal = ctxCfg_.showAccentBar; return true;
        case ControlId::QuickStartPos: outVal = (menuCfg_.position == MenuPosition::Top); return true;
        case ControlId::SmPinnedStrip: outVal = menuCfg_.showPinnedStrip; return true;
        case ControlId::SmPinnedLabels: outVal = menuCfg_.showPinnedLabels; return true;
        case ControlId::SmPinnedHoverBg: outVal = menuCfg_.showPinnedHoverBg; return true;
        case ControlId::SmSearchFiles: outVal = menuCfg_.searchFiles; return true;
        case ControlId::WdgEnabled: outVal = widgetCfg_.enabled; return true;
        case ControlId::WdgSnapGrid: outVal = widgetCfg_.snapToGrid; return true;
        case ControlId::WdgSquircle: outVal = widgetCfg_.squircle; return true;
        case ControlId::WdgAppsEnabled: outVal = barCfg_.enabled; return true;
        case ControlId::WdgSeparate: outVal = barCfg_.separateMode; return true;
        case ControlId::WdgShowDividers: outVal = barCfg_.showDividers; return true;
        case ControlId::WdgShowLabels: outVal = barCfg_.showLabels; return true;
        case ControlId::WdgLockPos: outVal = barCfg_.lockPosition; return true;
        case ControlId::WdgClockEnabled: outVal = widgetCfg_.clockWidgetEnabled; return true;
        case ControlId::WdgClock24Hour: outVal = widgetCfg_.clock24Hour; return true;
        case ControlId::WdgClockSeconds: outVal = widgetCfg_.clockShowSeconds; return true;
        case ControlId::WdgClockGreeting: outVal = widgetCfg_.clockShowGreeting; return true;
        case ControlId::WdgClockDate: outVal = widgetCfg_.clockShowDate; return true;
        case ControlId::WdgClockShowBg: outVal = widgetCfg_.clockShowBg; return true;
        case ControlId::SvcAppAcrylicBg: outVal = appAcrylicBg_; return true;
        case ControlId::WdgSysMonEnabled: outVal = widgetCfg_.sysMonEnabled; return true;
        case ControlId::WdgSysMonCpu: outVal = widgetCfg_.sysMonShowCpu; return true;
        case ControlId::WdgSysMonRam: outVal = widgetCfg_.sysMonShowRam; return true;
        case ControlId::WdgSysMonBattery: outVal = widgetCfg_.sysMonShowBattery; return true;
        case ControlId::WdgSysMonShowBg: outVal = widgetCfg_.sysMonShowBg; return true;
        case ControlId::CorEnabled: outVal = cornersCfg_.enabled; return true;
        default: return false;
        }
    };
    for (auto& kv : switchAnim_) {
        bool targetOn = false;
        if (targetSwitchVal(static_cast<ControlId>(kv.first), targetOn)) {
            const float target = targetOn ? 1.0f : 0.0f;
            if (std::abs(kv.second - target) > 0.005f) {
                kv.second += (target - kv.second) * fastEase;
                stillActive = true;
            } else {
                kv.second = target;
            }
        }
    }

    Render();

    if (!stillActive && animTimerActive_) {
        animTimerActive_ = false;
        if (hwnd_) KillTimer(hwnd_, kAnimTimerId);
    }
}

void AppWindow::SwitchTab(int tab) {
    const int clamped = std::clamp(tab, 0, 6);
    if (hwnd_) {
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
    }
    if (clamped != activeTab_) {
        activeTab_ = clamped;
        scrollYDip_ = 0.0f;
        appFilterFocused_ = false;
        contentSlideY_ = 10.0f;
        if (activeTab_ == 1 || activeTab_ == 3) {
            LoadInstalledApps();
        } else if (activeTab_ == 2) {
            tbCfg_.SyncSystemSettingsFromOS();
        } else if (activeTab_ == 0 || activeTab_ == 5 || activeTab_ == 6) {
            RefreshLiveStatus(activeTab_ == 6);
        }
        StartAnimTimer();
        Render();
    } else if (hwnd_) {
        for (int i = 0; i < 7; ++i) {
            tabActiveBlend_[i] = (i == activeTab_) ? 1.0f : 0.0f;
        }
        navIndInitialized_ = false;
        Render();
    }
}

void AppWindow::RefreshLiveStatus(bool checkScheduledTask) {
    svcRunning_ = ServiceManager::IsServiceRunning();
    if (checkScheduledTask) {
        svcTaskInstalled_ = ServiceManager::IsServiceTaskInstalled();
    }
    appInstalled_ = ServiceManager::IsInstalled();
    shellActive_ = ServiceManager::IsShellActive();
    dwmActive_ = DwmCornerManager::IsDwmHookActive();
    dwmSymbolsCached_ = DwmCornerManager::AreSymbolsCached();
    hasDiag_ = shellActive_ && ServiceManager::ReadDiagSnapshot(diag_);
}

void AppWindow::StartDwmAction(bool inject) {
    if (dwmBusy_ || !hwnd_) return;
    dwmBusy_ = true;
    dwmStatusMsg_ = inject ? L"Resolving uDWM.dll symbols & attaching to dwm.exe..." : L"Unloading from dwm.exe...";
    Render();

    const WindowCornersConfig cfgCopy = cornersCfg_;
    HWND targetHwnd = hwnd_;
    std::thread([this, targetHwnd, inject, cfgCopy]() {
        std::wstring err;
        bool ok = false;
        if (inject) {
            ok = DwmCornerManager::InjectDwmDll(cfgCopy, true, &err);
        } else {
            ok = DwmCornerManager::UnloadDwmDll(true, &err);
        }
        {
            std::lock_guard<std::mutex> lock(dwmMutex_);
            pendingDwmOk_ = ok;
            pendingDwmInject_ = inject;
            pendingDwmMsg_ = ok
                ? (inject ? L"Attached to dwm.exe. Window corner radius is live." : L"Unloaded from dwm.exe. Default corners restored.")
                : (err.empty() ? (inject ? L"Failed to attach to dwm.exe." : L"Failed to unload from dwm.exe.") : err);
        }
        if (IsWindow(targetHwnd)) {
            PostMessageW(targetHwnd, WM_APP_DWM_ACTION_DONE, 0, 0);
        }
    }).detach();
}

void AppWindow::CommitChanges(bool saveMenu, bool saveTaskbar, bool saveCtx, bool applyOsSettings, bool immediateSignal,
                              bool saveWidgets, bool saveBar, bool savePositions, bool saveCorners) {
    if (saveMenu) {
        menuCfg_.Clamp();
        menuCfg_.SaveToRegistry();
        ApplyWindowAttributes();
    }
    if (saveTaskbar) {
        tbCfg_.Clamp();
        tbCfg_.SaveToRegistry();
        if (applyOsSettings) {
            tbCfg_.ApplySystemSettingsToOS();
        }
    }
    if (saveCtx) {
        ctxCfg_.Clamp();
        ctxCfg_.SaveToRegistry();
    }
    if (saveWidgets) {
        widgetCfg_.Clamp();
        widgetCfg_.SaveToRegistry(savePositions);
    }
    if (saveBar) {
        barCfg_.Clamp();
        barCfg_.SaveToRegistry(selectedBarIdx_, savePositions);
    }
    if (saveCorners) {
        cornersCfg_.Clamp();
        cornersCfg_.SaveToRegistry();
        const ULONGLONG now = GetTickCount64();
        if (immediateSignal || (now - lastDragSignalTick_ >= 24)) {
            lastDragSignalTick_ = now;
            DwmCornerManager::SyncConfigAndNotify(cornersCfg_);
        }
        if (!saveMenu && !saveTaskbar && !saveCtx && !saveWidgets && !saveBar) {
            return;
        }
    }

    const ULONGLONG now = GetTickCount64();
    if (immediateSignal || (now - lastDragSignalTick_ >= 24)) {
        lastDragSignalTick_ = now;
        ServiceManager::SignalLiveConfigReload(applyOsSettings);
    }
}

bool AppWindow::ExportSettingsToIni() {
    wchar_t fileBuf[MAX_PATH] = L"ModernStartSettings.ini";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"ModernStart Settings (*.ini)\0*.ini\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"ini";
    ofn.lpstrTitle = L"Export ModernStart settings";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return false;

    const wchar_t* p = fileBuf;
    DeleteFileW(p);

    WriteIniInt(p, L"StartMenu", L"Enabled", menuCfg_.enabled ? 1 : 0);
    WriteIniInt(p, L"StartMenu", L"Backdrop", static_cast<int>(menuCfg_.backdrop));
    WriteIniInt(p, L"StartMenu", L"Theme", static_cast<int>(menuCfg_.theme));
    WriteIniInt(p, L"StartMenu", L"Border", static_cast<int>(menuCfg_.border));
    WriteIniInt(p, L"StartMenu", L"Position", static_cast<int>(menuCfg_.position));
    WriteIniInt(p, L"StartMenu", L"TintOpacityPct", static_cast<int>(std::lround(menuCfg_.tintOpacity * 100.0f)));
    WriteIniInt(p, L"StartMenu", L"MenuWidthDip", static_cast<int>(std::lround(menuCfg_.menuWidthDip)));
    WriteIniInt(p, L"StartMenu", L"PillHeightDip", static_cast<int>(std::lround(menuCfg_.pillHeightDip)));
    WriteIniInt(p, L"StartMenu", L"WindowRadiusDip", static_cast<int>(std::lround(menuCfg_.windowRadiusDip)));
    WriteIniInt(p, L"StartMenu", L"BottomGapDip", static_cast<int>(std::lround(menuCfg_.bottomGapDip)));
    WriteIniInt(p, L"StartMenu", L"MaxResults", menuCfg_.maxResults);
    WriteIniInt(p, L"StartMenu", L"PinnedCount", menuCfg_.pinnedCount);
    WriteIniInt(p, L"StartMenu", L"ShowPinnedStrip", menuCfg_.showPinnedStrip ? 1 : 0);
    WriteIniInt(p, L"StartMenu", L"ShowPinnedLabels", menuCfg_.showPinnedLabels ? 1 : 0);
    WriteIniInt(p, L"StartMenu", L"ShowPinnedHoverBg", menuCfg_.showPinnedHoverBg ? 1 : 0);
    WriteIniInt(p, L"StartMenu", L"SearchFiles", menuCfg_.searchFiles ? 1 : 0);

    WriteIniInt(p, L"Taskbar", L"Enabled", tbCfg_.enabled ? 1 : 0);
    WriteIniInt(p, L"Taskbar", L"SyncWithMenu", tbCfg_.syncWithMenu ? 1 : 0);
    WriteIniInt(p, L"Taskbar", L"Backdrop", static_cast<int>(tbCfg_.backdrop));
    WriteIniInt(p, L"Taskbar", L"Theme", static_cast<int>(tbCfg_.theme));
    WriteIniInt(p, L"Taskbar", L"Border", static_cast<int>(tbCfg_.border));
    WriteIniInt(p, L"Taskbar", L"TintOpacityPct", static_cast<int>(std::lround(tbCfg_.tintOpacity * 100.0f)));
    WriteIniInt(p, L"Taskbar", L"CornerRadiusDip", static_cast<int>(std::lround(tbCfg_.cornerRadiusDip)));
    WriteIniInt(p, L"Taskbar", L"HeightDip", static_cast<int>(std::lround(tbCfg_.heightDip)));
    WriteIniInt(p, L"Taskbar", L"IconScalePct", static_cast<int>(std::lround(tbCfg_.iconScale * 100.0f)));
    WriteIniInt(p, L"Taskbar", L"WidthPct", static_cast<int>(std::lround(tbCfg_.widthPct)));
    WriteIniInt(p, L"Taskbar", L"SideMarginDip", static_cast<int>(std::lround(tbCfg_.sideMarginDip)));
    WriteIniInt(p, L"Taskbar", L"BottomMarginDip", static_cast<int>(std::lround(tbCfg_.bottomMarginDip)));
    WriteIniInt(p, L"Taskbar", L"MaxMode", static_cast<int>(tbCfg_.maxMode));
    WriteIniInt(p, L"Taskbar", L"MaxBackdrop", static_cast<int>(tbCfg_.maxBackdrop));
    WriteIniInt(p, L"Taskbar", L"MaxOpacityPct", static_cast<int>(std::lround(tbCfg_.maxOpacity * 100.0f)));
    WriteIniInt(p, L"Taskbar", L"ScrollVolume", tbCfg_.scrollVolume ? 1 : 0);

    WriteIniInt(p, L"ContextMenu", L"Enabled", ctxCfg_.enabled ? 1 : 0);
    WriteIniInt(p, L"ContextMenu", L"SyncWithMenu", ctxCfg_.syncWithMenu ? 1 : 0);
    WriteIniInt(p, L"ContextMenu", L"Backdrop", static_cast<int>(ctxCfg_.backdrop));
    WriteIniInt(p, L"ContextMenu", L"Theme", static_cast<int>(ctxCfg_.theme));
    WriteIniInt(p, L"ContextMenu", L"Border", static_cast<int>(ctxCfg_.border));
    WriteIniInt(p, L"ContextMenu", L"TintOpacityPct", static_cast<int>(std::lround(ctxCfg_.tintOpacity * 100.0f)));
    WriteIniInt(p, L"ContextMenu", L"CornerRadiusDip", static_cast<int>(std::lround(ctxCfg_.cornerRadiusDip)));
    WriteIniInt(p, L"ContextMenu", L"BoldText", ctxCfg_.boldText ? 1 : 0);
    WriteIniInt(p, L"ContextMenu", L"ShowAccentBar", ctxCfg_.showAccentBar ? 1 : 0);
    WriteIniInt(p, L"ContextMenu", L"HoverRadiusDip", static_cast<int>(std::lround(ctxCfg_.hoverRadiusDip)));
    WriteIniInt(p, L"ContextMenu", L"Density", ctxCfg_.density);

    WriteIniInt(p, L"WindowCorners", L"Enabled", cornersCfg_.enabled ? 1 : 0);
    WriteIniInt(p, L"WindowCorners", L"RadiusPx", cornersCfg_.radiusPx);
    WriteIniInt(p, L"WindowCorners", L"SmallRadiusPx", cornersCfg_.smallRadiusPx);
    WriteIniInt(p, L"WindowCorners", L"TooltipRadiusPx", cornersCfg_.tooltipRadiusPx);
    WriteIniInt(p, L"WindowCorners", L"RoundMaximized", static_cast<int>(cornersCfg_.roundMaximized));

    ShowToast(L"Exported settings to " + FileBaseName(fileBuf));
    Render();
    return true;
}

bool AppWindow::ImportSettingsFromIni() {
    wchar_t fileBuf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"ModernStart Settings (*.ini)\0*.ini\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"Import ModernStart settings";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return false;

    const wchar_t* p = fileBuf;
    auto readInt = [&](const wchar_t* sec, const wchar_t* key, int fallback) {
        return static_cast<int>(GetPrivateProfileIntW(sec, key, fallback, p));
    };

    menuCfg_.enabled = (readInt(L"StartMenu", L"Enabled", menuCfg_.enabled ? 1 : 0) != 0);
    menuCfg_.backdrop = static_cast<BackdropStyle>(readInt(L"StartMenu", L"Backdrop", static_cast<int>(menuCfg_.backdrop)));
    menuCfg_.theme = static_cast<ThemePreset>(readInt(L"StartMenu", L"Theme", static_cast<int>(menuCfg_.theme)));
    menuCfg_.border = static_cast<BorderStyle>(readInt(L"StartMenu", L"Border", static_cast<int>(menuCfg_.border)));
    menuCfg_.position = static_cast<MenuPosition>(readInt(L"StartMenu", L"Position", static_cast<int>(menuCfg_.position)));
    menuCfg_.tintOpacity = static_cast<float>(readInt(L"StartMenu", L"TintOpacityPct", static_cast<int>(std::lround(menuCfg_.tintOpacity * 100.0f)))) / 100.0f;
    menuCfg_.menuWidthDip = static_cast<float>(readInt(L"StartMenu", L"MenuWidthDip", static_cast<int>(std::lround(menuCfg_.menuWidthDip))));
    menuCfg_.pillHeightDip = static_cast<float>(readInt(L"StartMenu", L"PillHeightDip", static_cast<int>(std::lround(menuCfg_.pillHeightDip))));
    menuCfg_.windowRadiusDip = static_cast<float>(readInt(L"StartMenu", L"WindowRadiusDip", static_cast<int>(std::lround(menuCfg_.windowRadiusDip))));
    menuCfg_.bottomGapDip = static_cast<float>(readInt(L"StartMenu", L"BottomGapDip", static_cast<int>(std::lround(menuCfg_.bottomGapDip))));
    menuCfg_.maxResults = readInt(L"StartMenu", L"MaxResults", menuCfg_.maxResults);
    menuCfg_.pinnedCount = readInt(L"StartMenu", L"PinnedCount", menuCfg_.pinnedCount);
    menuCfg_.showPinnedStrip = (readInt(L"StartMenu", L"ShowPinnedStrip", menuCfg_.showPinnedStrip ? 1 : 0) != 0);
    menuCfg_.showPinnedLabels = (readInt(L"StartMenu", L"ShowPinnedLabels", menuCfg_.showPinnedLabels ? 1 : 0) != 0);
    menuCfg_.showPinnedHoverBg = (readInt(L"StartMenu", L"ShowPinnedHoverBg", menuCfg_.showPinnedHoverBg ? 1 : 0) != 0);
    menuCfg_.searchFiles = (readInt(L"StartMenu", L"SearchFiles", menuCfg_.searchFiles ? 1 : 0) != 0);

    tbCfg_.enabled = (readInt(L"Taskbar", L"Enabled", tbCfg_.enabled ? 1 : 0) != 0);
    tbCfg_.syncWithMenu = (readInt(L"Taskbar", L"SyncWithMenu", tbCfg_.syncWithMenu ? 1 : 0) != 0);
    tbCfg_.backdrop = static_cast<BackdropStyle>(readInt(L"Taskbar", L"Backdrop", static_cast<int>(tbCfg_.backdrop)));
    tbCfg_.theme = static_cast<ThemePreset>(readInt(L"Taskbar", L"Theme", static_cast<int>(tbCfg_.theme)));
    tbCfg_.border = static_cast<BorderStyle>(readInt(L"Taskbar", L"Border", static_cast<int>(tbCfg_.border)));
    tbCfg_.tintOpacity = static_cast<float>(readInt(L"Taskbar", L"TintOpacityPct", static_cast<int>(std::lround(tbCfg_.tintOpacity * 100.0f)))) / 100.0f;
    tbCfg_.cornerRadiusDip = static_cast<float>(readInt(L"Taskbar", L"CornerRadiusDip", static_cast<int>(std::lround(tbCfg_.cornerRadiusDip))));
    tbCfg_.heightDip = static_cast<float>(readInt(L"Taskbar", L"HeightDip", static_cast<int>(std::lround(tbCfg_.heightDip))));
    tbCfg_.iconScale = static_cast<float>(readInt(L"Taskbar", L"IconScalePct", static_cast<int>(std::lround(tbCfg_.iconScale * 100.0f)))) / 100.0f;
    tbCfg_.widthPct = static_cast<float>(readInt(L"Taskbar", L"WidthPct", static_cast<int>(std::lround(tbCfg_.widthPct))));
    tbCfg_.sideMarginDip = static_cast<float>(readInt(L"Taskbar", L"SideMarginDip", static_cast<int>(std::lround(tbCfg_.sideMarginDip))));
    tbCfg_.bottomMarginDip = static_cast<float>(readInt(L"Taskbar", L"BottomMarginDip", static_cast<int>(std::lround(tbCfg_.bottomMarginDip))));
    tbCfg_.maxMode = static_cast<TaskbarMaxMode>(readInt(L"Taskbar", L"MaxMode", static_cast<int>(tbCfg_.maxMode)));
    tbCfg_.maxBackdrop = static_cast<BackdropStyle>(readInt(L"Taskbar", L"MaxBackdrop", static_cast<int>(tbCfg_.maxBackdrop)));
    tbCfg_.maxOpacity = static_cast<float>(readInt(L"Taskbar", L"MaxOpacityPct", static_cast<int>(std::lround(tbCfg_.maxOpacity * 100.0f)))) / 100.0f;
    tbCfg_.scrollVolume = (readInt(L"Taskbar", L"ScrollVolume", tbCfg_.scrollVolume ? 1 : 0) != 0);

    ctxCfg_.enabled = (readInt(L"ContextMenu", L"Enabled", ctxCfg_.enabled ? 1 : 0) != 0);
    ctxCfg_.syncWithMenu = (readInt(L"ContextMenu", L"SyncWithMenu", ctxCfg_.syncWithMenu ? 1 : 0) != 0);
    ctxCfg_.backdrop = static_cast<BackdropStyle>(readInt(L"ContextMenu", L"Backdrop", static_cast<int>(ctxCfg_.backdrop)));
    ctxCfg_.theme = static_cast<ThemePreset>(readInt(L"ContextMenu", L"Theme", static_cast<int>(ctxCfg_.theme)));
    ctxCfg_.border = static_cast<BorderStyle>(readInt(L"ContextMenu", L"Border", static_cast<int>(ctxCfg_.border)));
    ctxCfg_.tintOpacity = static_cast<float>(readInt(L"ContextMenu", L"TintOpacityPct", static_cast<int>(std::lround(ctxCfg_.tintOpacity * 100.0f)))) / 100.0f;
    ctxCfg_.cornerRadiusDip = static_cast<float>(readInt(L"ContextMenu", L"CornerRadiusDip", static_cast<int>(std::lround(ctxCfg_.cornerRadiusDip))));
    ctxCfg_.boldText = (readInt(L"ContextMenu", L"BoldText", ctxCfg_.boldText ? 1 : 0) != 0);
    ctxCfg_.showAccentBar = (readInt(L"ContextMenu", L"ShowAccentBar", ctxCfg_.showAccentBar ? 1 : 0) != 0);
    ctxCfg_.hoverRadiusDip = static_cast<float>(readInt(L"ContextMenu", L"HoverRadiusDip", static_cast<int>(std::lround(ctxCfg_.hoverRadiusDip))));
    ctxCfg_.density = readInt(L"ContextMenu", L"Density", ctxCfg_.density);

    cornersCfg_.enabled = (readInt(L"WindowCorners", L"Enabled", cornersCfg_.enabled ? 1 : 0) != 0);
    cornersCfg_.radiusPx = readInt(L"WindowCorners", L"RadiusPx", cornersCfg_.radiusPx);
    cornersCfg_.smallRadiusPx = readInt(L"WindowCorners", L"SmallRadiusPx", cornersCfg_.smallRadiusPx);
    cornersCfg_.tooltipRadiusPx = readInt(L"WindowCorners", L"TooltipRadiusPx", cornersCfg_.tooltipRadiusPx);
    cornersCfg_.roundMaximized = static_cast<MaximizedCornerMode>(
        readInt(L"WindowCorners", L"RoundMaximized", static_cast<int>(cornersCfg_.roundMaximized)));

    CommitChanges(true, true, true, false, true, false, false, false, true);
    ShowToast(L"Imported settings from " + FileBaseName(fileBuf));
    Render();
    return true;
}

int AppWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void AppWindow::DrawNavIcon(ID2D1SolidColorBrush* br, int tabIdx, float cx, float cy, bool inverted, float alpha) {
    const Palette pal = ActivePalette();
    if (inverted) {
        br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, alpha));
    } else {
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, alpha));
    }
    if (tabIdx == 0) {
        // Overview: crisp 2x2 grid
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 2; ++c) {
                const float x0 = cx - 6.0f + c * 7.0f;
                const float y0 = cy - 6.0f + r * 7.0f;
                d2dCtx_->DrawRectangle(D2D1::RectF(x0, y0, x0 + 5.0f, y0 + 5.0f), br, 1.4f);
            }
        }
    } else if (tabIdx == 1) {
        // Start Menu: panel + search bar + rows
        d2dCtx_->DrawRectangle(D2D1::RectF(cx - 6.5f, cy - 6.5f, cx + 6.5f, cy + 6.5f), br, 1.4f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.5f, cy - 2.5f), D2D1::Point2F(cx + 3.5f, cy - 2.5f), br, 1.4f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.5f, cy + 1.0f), D2D1::Point2F(cx + 2.0f, cy + 1.0f), br, 1.4f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.5f, cy + 4.0f), D2D1::Point2F(cx + 3.5f, cy + 4.0f), br, 1.4f);
    } else if (tabIdx == 2) {
        // Taskbar: screen frame + bottom dock
        d2dCtx_->DrawRectangle(D2D1::RectF(cx - 7.0f, cy - 5.5f, cx + 7.0f, cy + 5.5f), br, 1.4f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 6.5f, cy + 2.0f), D2D1::Point2F(cx + 6.5f, cy + 2.0f), br, 1.4f);
        for (int i = -1; i <= 1; ++i) {
            d2dCtx_->FillRectangle(D2D1::RectF(cx + i * 3.2f - 0.8f, cy + 3.2f, cx + i * 3.2f + 0.8f, cy + 4.6f), br);
        }
    } else if (tabIdx == 3) {
        // Widgets: 3 floating rounded widget tiles
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.5f, cy - 6.0f, cx + 6.5f, cy - 0.5f), 2.0f, 2.0f), br, 1.4f);
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.5f, cy + 1.5f, cx - 0.5f, cy + 6.5f), 1.8f, 1.8f), br, 1.4f);
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx + 1.5f, cy + 1.5f, cx + 6.5f, cy + 6.5f), 1.8f, 1.8f), br, 1.4f);
    } else if (tabIdx == 4) {
        // Context Menus: menu frame + highlighted line
        d2dCtx_->DrawRectangle(D2D1::RectF(cx - 5.5f, cy - 6.5f, cx + 5.5f, cy + 6.5f), br, 1.4f);
        d2dCtx_->FillRectangle(D2D1::RectF(cx - 3.5f, cy - 1.5f, cx + 3.5f, cy + 1.5f), br);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.0f, cy - 4.0f), D2D1::Point2F(cx + 3.0f, cy - 4.0f), br, 1.4f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 3.0f, cy + 4.0f), D2D1::Point2F(cx + 2.0f, cy + 4.0f), br, 1.4f);
    } else if (tabIdx == 5) {
        // Window Corners: rounded window frame with bold corner radius indicator
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 6.5f, cy - 6.0f, cx + 6.5f, cy + 6.0f), 4.0f, 4.0f), br, 1.5f);
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 2.8f, cy - 2.4f), 1.4f, 1.4f), br);
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 2.8f, cy + 2.4f), 1.4f, 1.4f), br);
    } else {
        // System: 3 precision slider bars
        const float ys[3] = {cy - 4.5f, cy, cy + 4.5f};
        const float ks[3] = {cx - 2.5f, cx + 2.5f, cx - 0.5f};
        for (int i = 0; i < 3; ++i) {
            d2dCtx_->DrawLine(D2D1::Point2F(cx - 6.5f, ys[i]), D2D1::Point2F(cx + 6.5f, ys[i]), br, 1.4f);
            d2dCtx_->FillRectangle(D2D1::RectF(ks[i] - 1.5f, ys[i] - 1.5f, ks[i] + 1.5f, ys[i] + 1.5f), br);
        }
    }
}

void AppWindow::Render() {
    if (!d2dCtx_ || !targetBitmap_ || !swapChain_) return;

    controls_.clear();

    const Palette pal = ActivePalette();
    const float W = std::max(kMinWinWidthDip * 0.5f, winWidthDip_);
    const float H = std::max(kMinWinHeightDip * 0.5f, winHeightDip_);
    const bool zoomed = (hwnd_ && IsZoomed(hwnd_));

    d2dCtx_->SetTarget(targetBitmap_.Get());
    d2dCtx_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    d2dCtx_->BeginDraw();

    // 1. Deep obsidian Acrylic glass canvas
    d2dCtx_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
    d2dCtx_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), br.GetAddressOf());

    br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, appAcrylicBg_ ? 0.56f : 1.0f));
    d2dCtx_->FillRectangle(D2D1::RectF(0.0f, 0.0f, W, H), br.Get());

    // 2. Top Header Chrome (Launch Tile logo + Brand wordmark + version on left, native window buttons on right)
    const float padX = std::clamp(W * 0.04f, 20.0f, 56.0f);
    const float contentW = std::max(320.0f, W - padX * 2.0f);
    const float contentX = (W - contentW) * 0.5f;

    // Crisp vector Launch Tile symbol (20x20 dip on 256u grid)
    const float icoSz = 20.0f;
    const float icoS = icoSz / 256.0f;
    const float icoX = contentX;
    const float icoY = kTitleDragHDip * 0.5f - icoSz * 0.5f + 1.0f;
    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
    d2dCtx_->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(icoX + 24.0f * icoS, icoY + 56.0f * icoS,
                                      icoX + 200.0f * icoS, icoY + 232.0f * icoS),
                          36.0f * icoS, 36.0f * icoS),
        br.Get());
    br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, appAcrylicBg_ ? 0.56f : 1.0f));
    d2dCtx_->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(icoX + 124.0f * icoS, icoY + 48.0f * icoS,
                                      icoX + 208.0f * icoS, icoY + 132.0f * icoS),
                          14.0f * icoS, 14.0f * icoS),
        br.Get());
    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
    d2dCtx_->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(icoX + 148.0f * icoS, icoY + 24.0f * icoS,
                                      icoX + 232.0f * icoS, icoY + 108.0f * icoS),
                          24.0f * icoS, 24.0f * icoS),
        br.Get());

    const float wordmarkX = icoX + icoSz + 9.0f;
    ID2D1Bitmap1* logoBmp = logoWhiteBmp_.Get();
    float logoRightX = wordmarkX;
    if (logoBmp) {
        const D2D1_SIZE_F sz = logoBmp->GetSize();
        const float maxW = 148.0f;
        const float drawH = (sz.width > 0.0f) ? std::min(17.0f, maxW * (sz.height / sz.width)) : 16.0f;
        const float drawW = (sz.height > 0.0f) ? (drawH * (sz.width / sz.height)) : maxW;
        const float ly = kTitleDragHDip * 0.5f - drawH * 0.5f + 1.0f;
        d2dCtx_->DrawBitmap(logoBmp, D2D1::RectF(wordmarkX, ly, wordmarkX + drawW, ly + drawH),
                            0.95f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        logoRightX = wordmarkX + drawW + 10.0f;
    } else {
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        d2dCtx_->DrawTextW(L"modernstart", 11, fmtBrand_.Get(),
                           D2D1::RectF(wordmarkX, 6.0f, wordmarkX + 150.0f, kTitleDragHDip), br.Get());
        logoRightX = wordmarkX + 128.0f;
    }

    br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.72f));
    d2dCtx_->DrawTextW(kVersionLabelWstr, static_cast<UINT32>(wcslen(kVersionLabelWstr)), fmtSmall_.Get(),
                       D2D1::RectF(logoRightX, 9.0f, logoRightX + 64.0f, kTitleDragHDip - 6.0f), br.Get());

    // 3. Flush native-style Windows top-right caption buttons
    {
        const D2D1_RECT_F closeR = D2D1::RectF(W - kCaptionBtnWDip, 0.0f, W, kCaptionBtnHDip);
        const D2D1_RECT_F maxR = D2D1::RectF(W - kCaptionBtnWDip * 2.0f, 0.0f, W - kCaptionBtnWDip, kCaptionBtnHDip);
        const D2D1_RECT_F minR = D2D1::RectF(W - kCaptionBtnWDip * 3.0f, 0.0f, W - kCaptionBtnWDip * 2.0f, kCaptionBtnHDip);

        if (hoveredId_ == ControlId::TitleMin) {
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(minR.left + 4.0f, minR.top + 4.0f, minR.right - 4.0f, minR.bottom - 4.0f), 14.0f, 14.0f), br.Get());
        }
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.85f));
        d2dCtx_->DrawLine(D2D1::Point2F(minR.left + 18.0f, (minR.top + minR.bottom) * 0.5f),
                          D2D1::Point2F(minR.right - 18.0f, (minR.top + minR.bottom) * 0.5f), br.Get(), 1.1f);
        controls_.push_back({ControlId::TitleMin, ControlKind::TitleMin, 0, minR, {}, false});

        if (hoveredId_ == ControlId::TitleMax) {
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.08f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(maxR.left + 4.0f, maxR.top + 4.0f, maxR.right - 4.0f, maxR.bottom - 4.0f), 14.0f, 14.0f), br.Get());
        }
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.85f));
        const float mx = (maxR.left + maxR.right) * 0.5f;
        const float my = (maxR.top + maxR.bottom) * 0.5f;
        if (zoomed) {
            d2dCtx_->DrawRectangle(D2D1::RectF(mx - 4.5f, my - 2.5f, mx + 2.5f, my + 4.5f), br.Get(), 1.1f);
            d2dCtx_->DrawLine(D2D1::Point2F(mx - 2.5f, my - 4.5f), D2D1::Point2F(mx + 4.5f, my - 4.5f), br.Get(), 1.1f);
            d2dCtx_->DrawLine(D2D1::Point2F(mx + 4.5f, my - 4.5f), D2D1::Point2F(mx + 4.5f, my + 2.5f), br.Get(), 1.1f);
        } else {
            d2dCtx_->DrawRectangle(D2D1::RectF(mx - 4.5f, my - 4.5f, mx + 4.5f, my + 4.5f), br.Get(), 1.1f);
        }
        controls_.push_back({ControlId::TitleMax, ControlKind::TitleMax, 0, maxR, {}, false});

        if (hoveredId_ == ControlId::TitleClose) {
            br->SetColor(Rgba(196, 43, 28, 1.0f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(closeR.left + 4.0f, closeR.top + 4.0f, closeR.right - 4.0f, closeR.bottom - 4.0f), 14.0f, 14.0f), br.Get());
            br->SetColor(Rgba(255, 255, 255, 1.0f));
        } else {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.85f));
        }
        const float cx = (closeR.left + closeR.right) * 0.5f;
        const float cy = (closeR.top + closeR.bottom) * 0.5f;
        d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 4.5f), br.Get(), 1.15f);
        d2dCtx_->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx - 4.5f, cy + 4.5f), br.Get(), 1.15f);
        controls_.push_back({ControlId::TitleClose, ControlKind::TitleClose, 0, closeR, {}, false});
    }

    // 4. Animated Top Navigation Bar (reference-style circular icon badges + hairline connectors + gliding indicator)
    {
        struct NavEntry { ControlId id; int tab; const wchar_t* label; float approxTextW; };
        const NavEntry navs[7] = {
            {ControlId::NavWelcome, 0, L"Overview", 66.0f},
            {ControlId::NavStartMenu, 1, L"Start Menu", 76.0f},
            {ControlId::NavTaskbar, 2, L"Taskbar", 58.0f},
            {ControlId::NavWidgets, 3, L"Widgets", 60.0f},
            {ControlId::NavContextMenu, 4, L"Context", 58.0f},
            {ControlId::NavCorners, 5, L"Corners", 58.0f},
            {ControlId::NavAdvanced, 6, L"System", 54.0f},
        };

        const float barTop = kTitleDragHDip;
        const float barBot = kTopChromeHDip;
        const float midY = (barTop + barBot) * 0.5f;

        // Bottom hairline divider under top navigation bar
        br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 0.85f));
        d2dCtx_->DrawLine(D2D1::Point2F(0.0f, barBot - 0.5f), D2D1::Point2F(W, barBot - 0.5f), br.Get(), 1.0f);

        // Compute evenly distributed tab rects across contentW (fluidly scaling for both narrow and wide windows)
        float itemW[7]{};
        float totalItemsW = 0.0f;
        for (int i = 0; i < 7; ++i) {
            itemW[i] = 36.0f + navs[i].approxTextW + 8.0f;
            totalItemsW += itemW[i];
        }
        float connGap = (contentW - totalItemsW) / 6.0f;
        if (connGap < 6.0f) {
            const float availForItems = std::max(260.0f, contentW - 6.0f * 6.0f);
            const float scale = availForItems / totalItemsW;
            totalItemsW = 0.0f;
            for (int i = 0; i < 7; ++i) {
                itemW[i] *= scale;
                totalItemsW += itemW[i];
            }
            connGap = 6.0f;
        }

        D2D1_RECT_F tabRects[7]{};
        float curX = contentX;
        for (int i = 0; i < 7; ++i) {
            tabRects[i] = D2D1::RectF(curX, barTop + 6.0f, curX + itemW[i], barBot - 6.0f);
            curX += itemW[i] + connGap;
        }

        // Update animated indicator target
        targetNavIndX_ = tabRects[activeTab_].left;
        targetNavIndW_ = tabRects[activeTab_].right - tabRects[activeTab_].left;
        if (!navIndInitialized_) {
            navIndX_ = targetNavIndX_;
            navIndW_ = targetNavIndW_;
            navIndInitialized_ = true;
        }

        // Draw subtle horizontal connector hairlines between tabs (just like reference screenshot)
        br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 0.85f));
        for (int i = 0; i < 6; ++i) {
            const float lx1 = tabRects[i].right + 8.0f;
            const float lx2 = tabRects[i + 1].left - 8.0f;
            if (lx2 > lx1 + 4.0f) {
                d2dCtx_->DrawLine(D2D1::Point2F(lx1, midY), D2D1::Point2F(lx2, midY), br.Get(), 1.0f);
            }
        }

        // Draw each tab item
        for (int i = 0; i < 7; ++i) {
            const D2D1_RECT_F r = tabRects[i];
            const float blend = std::clamp(tabActiveBlend_[i], 0.0f, 1.0f);
            const bool hov = (hoveredId_ == navs[i].id);

            if (hov && blend < 0.8f) {
                br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.045f));
                const float nr = std::min(kCardRadiusDip, (r.bottom - r.top) * 0.5f);
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, nr, nr), br.Get());
            }

            // Circular icon badge: transitions smoothly from frosted glass to crisp white #F4F4F5 when active
            const float iconCx = r.left + 16.0f;
            const float iconRadius = 13.5f;
            const float idleAlpha = hov ? 0.14f : 0.08f;
            const uint8_t bgR = static_cast<uint8_t>(std::lround(255.0f + (pal.accentR - 255.0f) * blend));
            const uint8_t bgG = static_cast<uint8_t>(std::lround(255.0f + (pal.accentG - 255.0f) * blend));
            const uint8_t bgB = static_cast<uint8_t>(std::lround(255.0f + (pal.accentB - 255.0f) * blend));
            const float badgeAlpha = idleAlpha + (1.0f - idleAlpha) * blend;
            br->SetColor(Rgba(bgR, bgG, bgB, badgeAlpha));
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(iconCx, midY), iconRadius, iconRadius), br.Get());
            if (blend < 0.95f) {
                br->SetColor(Rgba(255, 255, 255, (1.0f - blend) * (hov ? 0.24f : 0.14f)));
                d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(iconCx, midY), iconRadius, iconRadius), br.Get(), 1.0f);
            }

            const bool useDarkIcon = (blend >= 0.5f);
            DrawNavIcon(br.Get(), navs[i].tab, iconCx, midY, useDarkIcon, useDarkIcon ? 1.0f : (hov ? 0.92f : 0.65f));

            const uint8_t tR = static_cast<uint8_t>(std::lround(pal.mutedR + (pal.textR - pal.mutedR) * (hov ? std::max(blend, 0.7f) : blend)));
            const uint8_t tG = static_cast<uint8_t>(std::lround(pal.mutedG + (pal.textG - pal.mutedG) * (hov ? std::max(blend, 0.7f) : blend)));
            const uint8_t tB = static_cast<uint8_t>(std::lround(pal.mutedB + (pal.textB - pal.mutedB) * (hov ? std::max(blend, 0.7f) : blend)));
            br->SetColor(Rgba(tR, tG, tB, 1.0f));
            d2dCtx_->DrawTextW(navs[i].label, static_cast<UINT32>(wcslen(navs[i].label)), fmtNav_.Get(),
                               D2D1::RectF(r.left + 36.0f, r.top, r.right, r.bottom), br.Get());

            controls_.push_back({navs[i].id, ControlKind::NavTab, navs[i].tab, r, {}, false});
        }

        // Gliding crisp white active indicator underline along bottom of top nav bar
        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(navIndX_, barBot - 2.5f, navIndX_ + navIndW_, barBot), 1.5f, 1.5f), br.Get());
    }

    // 5. Scrollable Centered Main Workspace
    const float workTop = kTopChromeHDip;
    const float workBot = H - kFooterHDip;
    const D2D1_RECT_F clipR = D2D1::RectF(1.0f, workTop, W - 2.0f, workBot);
    d2dCtx_->PushAxisAlignedClip(clipR, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    float y = workTop + 24.0f - scrollYDip_ + contentSlideY_;

    // Page header inside workspace: crisp title + muted description
    const wchar_t* pageTitle = L"Overview";
    const wchar_t* pageDesc = L"Check shell status, apply a preset, or toggle core features";
    if (activeTab_ == 1) {
        pageTitle = L"Start Menu";
        pageDesc = L"Control how the custom Start menu looks, opens, pins apps, and searches";
    } else if (activeTab_ == 2) {
        pageTitle = L"Taskbar";
        pageDesc = L"Enable custom taskbar styling and presets, or adjust height and icon size";
    } else if (activeTab_ == 3) {
        pageTitle = L"Widgets";
        pageDesc = L"Display floating app shortcuts, clock, and system monitor widgets on your desktop";
    } else if (activeTab_ == 4) {
        pageTitle = L"Context Menus";
        pageDesc = L"Customize classic right-click menus with frosted blur and spacing controls";
    } else if (activeTab_ == 5) {
        pageTitle = L"Window Corners";
        pageDesc = L"Override Windows 11 window corner radius system-wide via dwm.exe (uDWM.dll)";
    } else if (activeTab_ == 6) {
        pageTitle = L"System";
        pageDesc = L"Manage window appearance, background service, Explorer hook, and backups";
    }

    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 1.0f));
    d2dCtx_->DrawTextW(pageTitle, static_cast<UINT32>(wcslen(pageTitle)), fmtPageTitle_.Get(),
                       D2D1::RectF(contentX, y, contentX + contentW, y + 32.0f), br.Get());
    br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
    d2dCtx_->DrawTextW(pageDesc, static_cast<UINT32>(wcslen(pageDesc)), fmtSubtitle_.Get(),
                       D2D1::RectF(contentX, y + 32.0f, contentX + contentW, y + 52.0f), br.Get());
    y += 64.0f;

    // --- Architectural Settings Table Primitives ---
    bool inGroup = false;
    int groupRowIdx = 0;

    auto drawHeading = [&](const wchar_t* title) {
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        d2dCtx_->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fmtSection_.Get(),
                           D2D1::RectF(contentX, y, contentX + contentW, y + 20.0f), br.Get());
        y += 28.0f;
    };

    // Draw a bordered solid obsidian card (#101114, 24px corners) behind upcoming rows
    auto beginGroup = [&](float groupH) {
        const float r = std::min(kCardRadiusDip, groupH * 0.5f);
        const D2D1_ROUNDED_RECT gr = D2D1::RoundedRect(
            D2D1::RectF(contentX, y, contentX + contentW, y + groupH), r, r);
        br->SetColor(Rgba(255, 255, 255, 0.06f));
        d2dCtx_->FillRoundedRectangle(gr, br.Get());
        br->SetColor(Rgba(255, 255, 255, 0.12f));
        d2dCtx_->DrawRoundedRectangle(gr, br.Get(), 1.0f);
        inGroup = true;
        groupRowIdx = 0;
    };

    auto endGroup = [&]() {
        inGroup = false;
        y += 24.0f;
    };

    auto drawRowDividerIfNeeded = [&]() {
        if (inGroup && groupRowIdx > 0) {
            br->SetColor(Rgba(255, 255, 255, 0.08f));
            d2dCtx_->DrawLine(D2D1::Point2F(contentX + 20.0f, y), D2D1::Point2F(contentX + contentW - 20.0f, y), br.Get(), 1.0f);
        }
        ++groupRowIdx;
    };

    // 1. Real tactile toggle switch row (48dip or 58dip with subtitle)
    auto drawSwitchRow = [&](const wchar_t* label, const wchar_t* desc, ControlId id, bool isOn) {
        const float rowH = desc ? 58.0f : 48.0f;
        drawRowDividerIfNeeded();
        const D2D1_RECT_F rowR = D2D1::RectF(contentX + 4.0f, y + 3.0f, contentX + contentW - 4.0f, y + rowH - 3.0f);
        const bool hov = (hoveredId_ == id);
        if (hov) {
            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.035f));
            const float hr = std::min(20.0f, (rowR.bottom - rowR.top) * 0.5f);
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rowR, hr, hr), br.Get());
        }

        if (desc) {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
            d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                               D2D1::RectF(contentX + 16.0f, y + 9.0f, contentX + contentW - 110.0f, y + 30.0f), br.Get());
            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
            d2dCtx_->DrawTextW(desc, static_cast<UINT32>(wcslen(desc)), fmtSmall_.Get(),
                               D2D1::RectF(contentX + 16.0f, y + 30.0f, contentX + contentW - 110.0f, y + 49.0f), br.Get());
        } else {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
            d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                               D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 110.0f, y + rowH), br.Get());
        }

        // Right-aligned tactile white/dark pill toggle switch (matching reference "Start with Windows")
        const float swW = 42.0f;
        const float swH = 22.0f;
        const float swR = contentX + contentW - 16.0f;
        const float swL = swR - swW;
        const float swT = y + (rowH - swH) * 0.5f;
        const D2D1_ROUNDED_RECT trackRR = D2D1::RoundedRect(D2D1::RectF(swL, swT, swR, swT + swH), 11.0f, 11.0f);

        const float anim = std::clamp(GetSwitchAnim(id, isOn), 0.0f, 1.0f);
        const wchar_t* stateStr = isOn ? L"On" : L"Off";
        br->SetColor(isOn ? Rgba(pal.textR, pal.textG, pal.textB, 0.90f) : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.85f));
        d2dCtx_->DrawTextW(stateStr, static_cast<UINT32>(wcslen(stateStr)), fmtValue_.Get(),
                           D2D1::RectF(swL - 44.0f, y, swL - 10.0f, y + rowH), br.Get());

        const uint8_t trR = static_cast<uint8_t>(std::lround(255.0f + (pal.accentR - 255.0f) * anim));
        const uint8_t trG = static_cast<uint8_t>(std::lround(255.0f + (pal.accentG - 255.0f) * anim));
        const uint8_t trB = static_cast<uint8_t>(std::lround(255.0f + (pal.accentB - 255.0f) * anim));
        br->SetColor(Rgba(trR, trG, trB, 0.08f + 0.92f * anim));
        d2dCtx_->FillRoundedRectangle(trackRR, br.Get());
        if (anim < 0.95f) {
            br->SetColor(Rgba(255, 255, 255, (1.0f - anim) * 0.16f));
            d2dCtx_->DrawRoundedRectangle(trackRR, br.Get(), 1.2f);
        }

        const float knobX = (swL + 11.0f) + anim * (swW - 22.0f);
        const float knobY = swT + swH * 0.5f;
        const uint8_t kR = static_cast<uint8_t>(std::lround(pal.mutedR + (pal.canvasR - pal.mutedR) * anim));
        const uint8_t kG = static_cast<uint8_t>(std::lround(pal.mutedG + (pal.canvasG - pal.mutedG) * anim));
        const uint8_t kB = static_cast<uint8_t>(std::lround(pal.mutedB + (pal.canvasB - pal.mutedB) * anim));
        br->SetColor(Rgba(kR, kG, kB, 1.0f));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, knobY), 7.2f, 7.2f), br.Get());

        controls_.push_back({id, ControlKind::Button, 0, rowR, {}, true});
        y += rowH;
    };

    // 2. Unified segmented control row (48dip)
    auto drawSegmentedRow = [&](const wchar_t* label, ControlId id, const wchar_t* const* names, int count, int selectedIdx) {
        const float rowH = 48.0f;
        drawRowDividerIfNeeded();
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                           D2D1::RectF(contentX + 16.0f, y, contentX + 210.0f, y + rowH), br.Get());

        const float segW = std::clamp(contentW * 0.44f, 220.0f, std::min(460.0f, std::max(220.0f, contentW - 210.0f)));
        const float segR = contentX + contentW - 16.0f;
        const float segL = segR - segW;
        const float segT = y + 9.0f;
        const float segB = y + rowH - 9.0f;

        const float segRad = std::min(kCardRadiusDip, (segB - segT) * 0.5f);
        const D2D1_ROUNDED_RECT railRR = D2D1::RoundedRect(D2D1::RectF(segL, segT, segR, segB), segRad, segRad);
        br->SetColor(Rgba(255, 255, 255, 0.055f));
        d2dCtx_->FillRoundedRectangle(railRR, br.Get());
        br->SetColor(Rgba(255, 255, 255, 0.11f));
        d2dCtx_->DrawRoundedRectangle(railRR, br.Get(), 1.0f);

        const float itemW = (segW - 4.0f) / static_cast<float>(count);
        const float itemRad = std::max(4.0f, segRad - 2.0f);
        for (int i = 0; i < count; ++i) {
            const D2D1_RECT_F ir = D2D1::RectF(segL + 2.0f + i * itemW, segT + 2.0f,
                                               segL + 2.0f + (i + 1) * itemW, segB - 2.0f);
            const bool sel = (i == selectedIdx);
            const bool hov = (hoveredId_ == id && hoveredSubIdx_ == i);
            if (sel) {
                br->SetColor(Rgba(255, 255, 255, 0.14f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(ir, itemRad, itemRad), br.Get());
                br->SetColor(Rgba(255, 255, 255, 0.18f));
                d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(ir, itemRad, itemRad), br.Get(), 1.0f);
                br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f));
                d2dCtx_->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(ir.left + 12.0f, ir.bottom - 2.0f, ir.right - 12.0f, ir.bottom), 1.0f, 1.0f), br.Get());
            } else if (hov) {
                br->SetColor(Rgba(255, 255, 255, 0.08f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(ir, itemRad, itemRad), br.Get());
            }
            br->SetColor(sel ? Rgba(pal.textR, pal.textG, pal.textB, 1.0f)
                             : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
            d2dCtx_->DrawTextW(names[i], static_cast<UINT32>(wcslen(names[i])), fmtChip_.Get(), ir, br.Get());
            controls_.push_back({id, ControlKind::Chip, i, ir, {}, true});
        }
        y += rowH;
    };

    // 3. Color theme swatch row with active theme name (48dip)
    auto drawThemeRow = [&](const wchar_t* label, ControlId id, ThemePreset selectedTheme) {
        const float rowH = 48.0f;
        drawRowDividerIfNeeded();
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                           D2D1::RectF(contentX + 16.0f, y, contentX + 210.0f, y + rowH), br.Get());

        const int selIdx = std::clamp(static_cast<int>(selectedTheme), 0, 4);
        const float rightEdge = contentX + contentW - 16.0f;
        const float swatchSpan = 5.0f * 34.0f;
        const float startX = rightEdge - swatchSpan + 17.0f;

        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
        d2dCtx_->DrawTextW(kThemeNames[selIdx], static_cast<UINT32>(wcslen(kThemeNames[selIdx])), fmtValue_.Get(),
                           D2D1::RectF(startX - 96.0f, y, startX - 18.0f, y + rowH), br.Get());

        for (int i = 0; i < 5; ++i) {
            const float cx = startX + i * 34.0f;
            const float cy = y + rowH * 0.5f;
            const D2D1_RECT_F hitR = D2D1::RectF(cx - 14.0f, cy - 14.0f, cx + 14.0f, cy + 14.0f);
            const bool sel = (selIdx == i);
            const bool hov = (hoveredId_ == id && hoveredSubIdx_ == i);
            if (sel || hov) {
                br->SetColor(sel ? Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f)
                                 : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.6f));
                d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 12.5f, 12.5f), br.Get(), sel ? 2.0f : 1.2f);
            }
            br->SetColor(Rgba(kThemeSwatches[i][0], kThemeSwatches[i][1], kThemeSwatches[i][2], 1.0f));
            d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f, 9.0f), br.Get());
            br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 0.9f));
            d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 9.0f, 9.0f), br.Get(), 0.9f);
            controls_.push_back({id, ControlKind::Swatch, i, hitR, {}, true});
        }
        y += rowH;
    };

    // 4. Precision slider row (48dip)
    auto drawSliderRow = [&](const wchar_t* label, ControlId id, float norm, const wchar_t* valText) {
        const float rowH = 48.0f;
        drawRowDividerIfNeeded();
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                           D2D1::RectF(contentX + 16.0f, y, contentX + 210.0f, y + rowH), br.Get());

        const float valW = 64.0f;
        const float trackR = contentX + contentW - 16.0f - valW - 12.0f;
        const float desiredTrackW = std::clamp(contentW * 0.34f, 140.0f, 380.0f);
        const float trackL = std::max(contentX + 206.0f, trackR - desiredTrackW);
        const float midY = y + rowH * 0.5f;
        const D2D1_RECT_F trackRect = D2D1::RectF(trackL, midY - 2.0f, trackR, midY + 2.0f);
        const D2D1_RECT_F hitRect = D2D1::RectF(trackL - 10.0f, y + 6.0f, trackR + 10.0f, y + rowH - 6.0f);

        br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 1.0f));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(trackRect, 2.0f, 2.0f), br.Get());

        const float knobX = trackL + std::clamp(norm, 0.0f, 1.0f) * (trackR - trackL);
        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(trackL, midY - 2.0f, knobX, midY + 2.0f), 2.0f, 2.0f), br.Get());

        const bool active = (draggingSlider_ == id || hoveredId_ == id);
        br->SetColor(Rgba(pal.surfR, pal.surfG, pal.surfB, 1.0f));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, midY), active ? 8.5f : 7.5f, active ? 8.5f : 7.5f), br.Get());
        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, midY), active ? 6.0f : 5.0f, active ? 6.0f : 5.0f), br.Get());

        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.90f));
        d2dCtx_->DrawTextW(valText, static_cast<UINT32>(wcslen(valText)), fmtValue_.Get(),
                           D2D1::RectF(trackR + 10.0f, y, contentX + contentW - 16.0f, y + rowH), br.Get());

        controls_.push_back({id, ControlKind::Slider, 0, hitRect, trackRect, true});
        y += rowH;
    };

    // 5. Action row inside a group (54dip: label + description on left, crisp button on right)
    auto drawActionRow = [&](const wchar_t* label, const wchar_t* desc, const wchar_t* btnText, ControlId id,
                             bool primary = false, bool danger = false) {
        const float rowH = desc ? 58.0f : 48.0f;
        drawRowDividerIfNeeded();
        if (desc) {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
            d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                               D2D1::RectF(contentX + 16.0f, y + 9.0f, contentX + contentW - 190.0f, y + 30.0f), br.Get());
            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
            d2dCtx_->DrawTextW(desc, static_cast<UINT32>(wcslen(desc)), fmtSmall_.Get(),
                               D2D1::RectF(contentX + 16.0f, y + 30.0f, contentX + contentW - 190.0f, y + 49.0f), br.Get());
        } else {
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
            d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                               D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 190.0f, y + rowH), br.Get());
        }

        const float btnW = 156.0f;
        const float btnH = 30.0f;
        const D2D1_RECT_F r = D2D1::RectF(contentX + contentW - 16.0f - btnW, y + (rowH - btnH) * 0.5f,
                                          contentX + contentW - 16.0f, y + (rowH + btnH) * 0.5f);
        const bool hov = (hoveredId_ == id);
        const float btnRad = std::min(kCardRadiusDip, btnH * 0.5f);
        if (danger) {
            br->SetColor(hov ? Rgba(220, 38, 38, 1.0f) : Rgba(185, 28, 28, 0.92f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, btnRad, btnRad), br.Get());
            br->SetColor(Rgba(255, 255, 255, 1.0f));
        } else if (primary) {
            br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, hov ? 1.0f : 0.92f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, btnRad, btnRad), br.Get());
            br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, 1.0f));
        } else {
            br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, btnRad, btnRad), br.Get());
            br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(r, btnRad, btnRad), br.Get(), 1.0f);
            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
        }
        d2dCtx_->DrawTextW(btnText, static_cast<UINT32>(wcslen(btnText)), fmtChip_.Get(), r, br.Get());
        controls_.push_back({id, ControlKind::Button, 0, r, {}, true});
        y += rowH;
    };

    auto drawInfoRow = [&](const wchar_t* label, const std::wstring& val, bool good) {
        const float rowH = 44.0f;
        drawRowDividerIfNeeded();
        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtLabel_.Get(),
                           D2D1::RectF(contentX + 16.0f, y, contentX + 220.0f, y + rowH), br.Get());
        br->SetColor(good ? Rgba(pal.textR, pal.textG, pal.textB, 0.96f) : Rgba(248, 113, 113, 1.0f));
        d2dCtx_->DrawTextW(val.c_str(), static_cast<UINT32>(val.size()), fmtValue_.Get(),
                           D2D1::RectF(contentX + 220.0f, y, contentX + contentW - 16.0f, y + rowH), br.Get());
        y += rowH;
    };

    auto drawResetButton = [&](const wchar_t* label, ControlId id) {
        const float bw = 196.0f;
        const D2D1_RECT_F r = D2D1::RectF(contentX, y, contentX + bw, y + 34.0f);
        const bool hov = (hoveredId_ == id);
        br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, 17.0f, 17.0f), br.Get());
        br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(r, 17.0f, 17.0f), br.Get(), 1.0f);
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.92f));
        d2dCtx_->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fmtChip_.Get(), r, br.Get());
        controls_.push_back({id, ControlKind::Button, 0, r, {}, true});
        y += 50.0f;
    };

    wchar_t buf[64]{};

    if (activeTab_ == 0) {
        // --- TAB 0: OVERVIEW ---
        // Single architectural 4-column feature summary strip (Explorer hook & service live in System)
        {
            const float stripH = 64.0f;
            const D2D1_ROUNDED_RECT sr = D2D1::RoundedRect(D2D1::RectF(contentX, y, contentX + contentW, y + stripH), kCardRadiusDip, kCardRadiusDip);
            br->SetColor(Rgba(255, 255, 255, 0.06f));
            d2dCtx_->FillRoundedRectangle(sr, br.Get());
            br->SetColor(Rgba(255, 255, 255, 0.12f));
            d2dCtx_->DrawRoundedRectangle(sr, br.Get(), 1.0f);

            wchar_t tbVal[64]{};
            swprintf_s(tbVal, L"%s, %d px", tbCfg_.enabled ? L"Custom" : L"Native",
                       static_cast<int>(std::lround(tbCfg_.heightDip)));
            std::wstring smVal = L"Native";
            if (menuCfg_.enabled) {
                smVal = menuCfg_.position == MenuPosition::Center ? L"Center"
                      : (menuCfg_.position == MenuPosition::Top ? L"Top" : L"Bottom");
            }
            struct ColStat { const wchar_t* label; std::wstring val; bool good; bool dot; };
            const ColStat cols[4] = {
                {L"Start menu", smVal, menuCfg_.enabled, true},
                {L"Taskbar", tbVal, tbCfg_.enabled, true},
                {L"Context menus", ctxCfg_.enabled ? L"Custom glass" : L"Native", ctxCfg_.enabled, true},
                {L"Version", kVersionLabelWstr, true, false},
            };

            const float colW = contentW * 0.25f;
            for (int i = 0; i < 4; ++i) {
                const float cx = contentX + i * colW;
                if (i > 0) {
                    br->SetColor(Rgba(255, 255, 255, 0.08f));
                    d2dCtx_->DrawLine(D2D1::Point2F(cx, y + 14.0f), D2D1::Point2F(cx, y + stripH - 14.0f), br.Get(), 1.0f);
                }
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                d2dCtx_->DrawTextW(cols[i].label, static_cast<UINT32>(wcslen(cols[i].label)), fmtSmall_.Get(),
                                   D2D1::RectF(cx + 18.0f, y + 12.0f, cx + colW - 12.0f, y + 30.0f), br.Get());

                float valX = cx + 18.0f;
                if (cols[i].dot) {
                    br->SetColor(cols[i].good ? Rgba(34, 197, 94, 1.0f) : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.55f));
                    d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(valX + 3.5f, y + 43.0f), 3.2f, 3.2f), br.Get());
                    valX += 12.0f;
                }
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, cols[i].good ? 0.98f : 0.65f));
                d2dCtx_->DrawTextW(cols[i].val.c_str(), static_cast<UINT32>(cols[i].val.size()), fmtLabel_.Get(),
                                   D2D1::RectF(valX, y + 32.0f, cx + colW - 12.0f, y + 54.0f), br.Get());
            }
            y += stripH + 26.0f;
        }

        drawHeading(L"Presets");
        {
            struct PresetInfo {
                ControlId id;
                const wchar_t* title;
                int themeIdx;
                bool active;
            };
            const auto approxEq = [](float a, float b, float tol = 1.5f) { return std::abs(a - b) <= tol; };
            const PresetInfo presets[2] = {
                {ControlId::PresetFloatingPill, L"Floating", 1,
                 menuCfg_.enabled && tbCfg_.enabled && tbCfg_.syncWithMenu && approxEq(tbCfg_.widthPct, 74.0f) &&
                     approxEq(tbCfg_.heightDip, 40.0f) && approxEq(menuCfg_.menuWidthDip, 520.0f)},
                {ControlId::PresetWin11Glass, L"Professional", 0,
                 menuCfg_.enabled && tbCfg_.enabled && !tbCfg_.syncWithMenu && approxEq(tbCfg_.widthPct, 100.0f) &&
                     approxEq(tbCfg_.heightDip, 38.0f) && approxEq(menuCfg_.menuWidthDip, 640.0f)},
            };

            const float gap = 12.0f;
            const float cardW = (contentW - gap) * 0.5f;
            const float cardH = 52.0f;
            for (int i = 0; i < 2; ++i) {
                const float cx = contentX + i * (cardW + gap);
                const float cy = y;
                const D2D1_RECT_F r = D2D1::RectF(cx, cy, cx + cardW, cy + cardH);
                const bool hov = (hoveredId_ == presets[i].id);

                br->SetColor(Rgba(255, 255, 255, hov ? 0.12f : 0.06f));
                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(r, kCardRadiusDip, kCardRadiusDip), br.Get());
                br->SetColor((presets[i].active || hov)
                                 ? Rgba(pal.accentR, pal.accentG, pal.accentB, presets[i].active ? 0.95f : 0.45f)
                                 : Rgba(255, 255, 255, 0.12f));
                d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(r, kCardRadiusDip, kCardRadiusDip), br.Get(), presets[i].active ? 1.4f : 1.0f);

                const float midY = r.top + cardH * 0.5f;
                const uint8_t* sw = kThemeSwatches[presets[i].themeIdx];
                br->SetColor(Rgba(sw[0], sw[1], sw[2], 1.0f));
                d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 24.0f, midY), 5.0f, 5.0f), br.Get());
                br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 1.0f));
                d2dCtx_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + 24.0f, midY), 5.0f, 5.0f), br.Get(), 0.9f);

                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                d2dCtx_->DrawTextW(presets[i].title, static_cast<UINT32>(wcslen(presets[i].title)), fmtLabel_.Get(),
                                   D2D1::RectF(r.left + 38.0f, r.top, r.right - 18.0f, r.bottom), br.Get());

                controls_.push_back({presets[i].id, ControlKind::PresetCard, i, r, {}, true});
            }
            y += cardH + 24.0f;
        }

        drawHeading(L"Quick settings");
        beginGroup(58.0f * 5.0f);
        drawSwitchRow(L"Custom start menu", L"Replace the Windows Start menu with ModernStart search and pinned apps",
                      ControlId::SmEnabled, menuCfg_.enabled);
        drawSwitchRow(L"Custom taskbar", L"Enable custom taskbar styling, layout, and maximize behavior",
                      ControlId::TbEnabled, tbCfg_.enabled);
        drawSwitchRow(L"Desktop widgets", L"Show floating app icons directly on your desktop wallpaper",
                      ControlId::WdgEnabled, widgetCfg_.enabled);
        drawSwitchRow(L"Glass context menus", L"Style classic right-click menus with Acrylic blur and rounded corners",
                      ControlId::CtxEnabled, ctxCfg_.enabled);
        drawSwitchRow(L"Taskbar scroll volume", L"Adjust system volume by scrolling the mouse wheel over the taskbar",
                      ControlId::TbScrollVolume, tbCfg_.scrollVolume);
        endGroup();
    } else if (activeTab_ == 1) {
        // --- TAB 1: START MENU ---
        beginGroup(58.0f);
        drawSwitchRow(L"Custom start menu",
                      L"Replace the Windows Start menu with ModernStart search, pinned apps, and styling.",
                      ControlId::SmEnabled, menuCfg_.enabled);
        endGroup();

        if (menuCfg_.enabled) {
            const bool showOpacity = (menuCfg_.backdrop != BackdropStyle::Solid);
            drawHeading(L"Appearance");
            beginGroup((showOpacity ? 48.0f * 4.0f : 48.0f * 3.0f) + 58.0f);
            drawSegmentedRow(L"Backdrop", ControlId::SmBackdrop, kBackdropNames, 4, BackdropIndex(menuCfg_.backdrop));
            drawThemeRow(L"Color theme", ControlId::SmTheme, menuCfg_.theme);
            drawSwitchRow(L"Auto light/dark theme", L"Switch Light and Dark theme automatically with Windows",
                          ControlId::SmAutoTheme, menuCfg_.autoTheme);
            drawSegmentedRow(L"Border", ControlId::SmBorder, kBorderNames, 4, static_cast<int>(menuCfg_.border));
            if (showOpacity) {
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(menuCfg_.tintOpacity * 100.0f)));
                drawSliderRow(L"Surface opacity", ControlId::SmOpacity, NormFromVal(menuCfg_.tintOpacity, 0.05f, 0.92f), buf);
            }
            endGroup();

            drawHeading(L"Layout");
            beginGroup(48.0f * 6.0f);
            drawSegmentedRow(L"Open position", ControlId::SmPosition, kMenuPositionNames, 3, static_cast<int>(menuCfg_.position));
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(menuCfg_.menuWidthDip)));
            drawSliderRow(L"Menu width", ControlId::SmWidth, NormFromVal(menuCfg_.menuWidthDip, 380.0f, 640.0f), buf);
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(menuCfg_.pillHeightDip)));
            drawSliderRow(L"Search bar height", ControlId::SmPillHeight, NormFromVal(menuCfg_.pillHeightDip, 40.0f, 60.0f), buf);
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(menuCfg_.windowRadiusDip)));
            drawSliderRow(L"Corner radius", ControlId::SmRadius, NormFromVal(menuCfg_.windowRadiusDip, 0.0f, 24.0f), buf);
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(menuCfg_.bottomGapDip)));
            drawSliderRow(L"Edge gap", ControlId::SmBottomGap, NormFromVal(menuCfg_.bottomGapDip, 0.0f, 32.0f), buf);
            swprintf_s(buf, L"%d", menuCfg_.maxResults);
            drawSliderRow(L"Visible results", ControlId::SmMaxResults, NormFromVal(static_cast<float>(menuCfg_.maxResults), 4.0f, 10.0f), buf);
            endGroup();

            drawHeading(L"Search and pins");
            beginGroup(menuCfg_.showPinnedStrip ? (58.0f * 2.0f + 48.0f * 3.0f) : (58.0f * 2.0f));
            drawSwitchRow(L"Pinned apps strip", L"Show pinned and frequent apps above the search bar",
                          ControlId::SmPinnedStrip, menuCfg_.showPinnedStrip);
            if (menuCfg_.showPinnedStrip) {
                swprintf_s(buf, L"%d apps", menuCfg_.pinnedCount);
                drawSliderRow(L"Apps in strip", ControlId::SmPinnedCount,
                              NormFromVal(static_cast<float>(menuCfg_.pinnedCount), 3.0f, 8.0f), buf);
                drawSwitchRow(L"Show app labels", nullptr, ControlId::SmPinnedLabels, menuCfg_.showPinnedLabels);
                drawSwitchRow(L"Hover highlight", nullptr, ControlId::SmPinnedHoverBg, menuCfg_.showPinnedHoverBg);
            }
            drawSwitchRow(L"File and folder search", L"Include Desktop, Downloads, Documents, Pictures, and Music",
                          ControlId::SmSearchFiles, menuCfg_.searchFiles);
            endGroup();

            if (menuCfg_.showPinnedStrip) {
            LoadInstalledApps();

            int pinnedTotal = 0;
            for (const auto& a : installedApps_) {
                if (a.pinned) ++pinnedTotal;
            }

            // Section header row with summary count & optional Clear pins action
            {
                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
                d2dCtx_->DrawTextW(L"App picker", 10, fmtSection_.Get(),
                                   D2D1::RectF(contentX, y, contentX + 180.0f, y + 22.0f), br.Get());

                wchar_t countStr[64]{};
                swprintf_s(countStr, L"%d pinned, %d slots", pinnedTotal, menuCfg_.pinnedCount);
                const float clearBtnW = (pinnedTotal > 0) ? 84.0f : 0.0f;
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                d2dCtx_->DrawTextW(countStr, static_cast<UINT32>(wcslen(countStr)), fmtValue_.Get(),
                                   D2D1::RectF(contentX + 180.0f, y, contentX + contentW - clearBtnW - (pinnedTotal > 0 ? 10.0f : 0.0f), y + 22.0f), br.Get());

                if (pinnedTotal > 0) {
                    const D2D1_RECT_F clrR = D2D1::RectF(contentX + contentW - clearBtnW, y - 2.0f, contentX + contentW, y + 24.0f);
                    const bool hov = (hoveredId_ == ControlId::SmAppClearPins);
                    br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(clrR, 13.0f, 13.0f), br.Get());
                    br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                    d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(clrR, 13.0f, 13.0f), br.Get(), 1.0f);
                    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.92f));
                    d2dCtx_->DrawTextW(L"Clear pins", 10, fmtChip_.Get(), clrR, br.Get());
                    controls_.push_back({ControlId::SmAppClearPins, ControlKind::Button, 0, clrR, {}, true});
                }
                y += 30.0f;
            }

            // Inline search/filter box
            {
                const D2D1_RECT_F filterR = D2D1::RectF(contentX, y, contentX + contentW, y + 38.0f);
                const D2D1_ROUNDED_RECT fRR = D2D1::RoundedRect(filterR, 19.0f, 19.0f);
                br->SetColor(Rgba(255, 255, 255, appFilterFocused_ ? 0.08f : 0.055f));
                d2dCtx_->FillRoundedRectangle(fRR, br.Get());
                br->SetColor(appFilterFocused_ ? Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f)
                                               : Rgba(255, 255, 255, 0.12f));
                d2dCtx_->DrawRoundedRectangle(fRR, br.Get(), appFilterFocused_ ? 1.4f : 1.0f);

                const bool emptyQ = appFilterQuery_.empty();
                std::wstring shown = emptyQ ? L"Filter installed apps" : appFilterQuery_;
                if (appFilterFocused_ && !emptyQ) {
                    shown += L"|";
                } else if (appFilterFocused_ && emptyQ) {
                    shown = L"|";
                }
                br->SetColor((emptyQ && !appFilterFocused_) ? Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.85f)
                                                            : Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                d2dCtx_->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), fmtLabel_.Get(),
                                   D2D1::RectF(filterR.left + 16.0f, filterR.top, filterR.right - 38.0f, filterR.bottom), br.Get());
                controls_.push_back({ControlId::SmAppFilter, ControlKind::Button, 0, filterR, {}, true});

                if (!emptyQ) {
                    const D2D1_RECT_F clrBtnR = D2D1::RectF(filterR.right - 34.0f, filterR.top + 5.0f, filterR.right - 6.0f, filterR.bottom - 5.0f);
                    const bool hov = (hoveredId_ == ControlId::SmAppFilterClear);
                    if (hov) {
                        br->SetColor(Rgba(pal.raisedR, pal.raisedG, pal.raisedB, 1.0f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(clrBtnR, 14.0f, 14.0f), br.Get());
                    }
                    const float cx = (clrBtnR.left + clrBtnR.right) * 0.5f;
                    const float cy = (clrBtnR.top + clrBtnR.bottom) * 0.5f;
                    br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                    d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy + 4.0f), br.Get(), 1.3f);
                    d2dCtx_->DrawLine(D2D1::Point2F(cx + 4.0f, cy - 4.0f), D2D1::Point2F(cx - 4.0f, cy + 4.0f), br.Get(), 1.3f);
                    controls_.push_back({ControlId::SmAppFilterClear, ControlKind::Button, 0, clrBtnR, {}, true});
                }
                y += 46.0f;
            }

            // Build filtered indices
            std::wstring qLower = appFilterQuery_;
            for (wchar_t& c : qLower) c = static_cast<wchar_t>(std::towlower(c));
            std::vector<int> matchedIndices;
            matchedIndices.reserve(installedApps_.size());
            for (size_t i = 0; i < installedApps_.size(); ++i) {
                if (qLower.empty() || installedApps_[i].titleLower.find(qLower) != std::wstring::npos) {
                    matchedIndices.push_back(static_cast<int>(i));
                }
            }

            const size_t totalMatched = matchedIndices.size();
            const size_t maxDisplay = (showAllApps_ || !qLower.empty())
                                          ? std::min<size_t>(totalMatched, 60)
                                          : std::min<size_t>(totalMatched, 10);
            const bool hasExpandRow = qLower.empty() && totalMatched > 10;

            if (maxDisplay == 0) {
                beginGroup(48.0f);
                br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                d2dCtx_->DrawTextW(L"No matching apps found.", 23, fmtLabel_.Get(),
                                   D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 16.0f, y + 48.0f), br.Get());
                y += 48.0f;
                endGroup();
            } else {
                const float appRowH = 42.0f;
                beginGroup(appRowH * static_cast<float>(maxDisplay) + (hasExpandRow ? 40.0f : 0.0f));
                for (size_t k = 0; k < maxDisplay; ++k) {
                    const int appIdx = matchedIndices[k];
                    const auto& app = installedApps_[static_cast<size_t>(appIdx)];
                    drawRowDividerIfNeeded();
                    const D2D1_RECT_F rowR = D2D1::RectF(contentX + 4.0f, y + 2.0f, contentX + contentW - 4.0f, y + appRowH - 2.0f);
                    const bool hov = (hoveredId_ == ControlId::SmAppTogglePin && hoveredSubIdx_ == appIdx);
                    if (hov) {
                        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.035f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rowR, 19.0f, 19.0f), br.Get());
                    }

                    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, app.pinned ? 1.0f : 0.90f));
                    d2dCtx_->DrawTextW(app.title.c_str(), static_cast<UINT32>(app.title.size()), fmtLabel_.Get(),
                                       D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 260.0f, y + appRowH), br.Get());

                    const D2D1_RECT_F btnR = D2D1::RectF(contentX + contentW - 92.0f, y + 8.0f, contentX + contentW - 16.0f, y + appRowH - 8.0f);
                    if (app.pinned) {
                        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, hov ? 1.0f : 0.92f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get());
                        br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, 1.0f));
                        d2dCtx_->DrawTextW(L"Pinned", 6, fmtChip_.Get(), btnR, br.Get());
                    } else {
                        br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get());
                        br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get(), 1.0f);
                        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                        d2dCtx_->DrawTextW(L"Pin", 3, fmtChip_.Get(), btnR, br.Get());
                    }

                    controls_.push_back({ControlId::SmAppTogglePin, ControlKind::Button, appIdx, rowR, {}, true});

                    float rightCursor = btnR.left - 8.0f;

                    // Reorder buttons (Up / Down) for pinned apps so user can rearrange strip order
                    if (app.pinned && pinnedTotal > 1) {
                        const bool canUp = (appIdx > 0);
                        const bool canDown = (appIdx + 1 < pinnedTotal);
                        const D2D1_RECT_F downR = D2D1::RectF(rightCursor - 26.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                        const D2D1_RECT_F upR = D2D1::RectF(downR.left - 30.0f, y + 8.0f, downR.left - 4.0f, y + appRowH - 8.0f);
                        rightCursor = upR.left - 6.0f;

                        auto drawMoveBtn = [&](const D2D1_RECT_F& mr, ControlId mid, bool enabled, bool isUp) {
                            const bool mHov = enabled && (hoveredId_ == mid && hoveredSubIdx_ == appIdx);
                            br->SetColor(Rgba(255, 255, 255, mHov ? 0.14f : (enabled ? 0.07f : 0.03f)));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(mr, 13.0f, 13.0f), br.Get());
                            br->SetColor(Rgba(255, 255, 255, enabled ? 0.12f : 0.06f));
                            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(mr, 13.0f, 13.0f), br.Get(), 1.0f);
                            const float mx = (mr.left + mr.right) * 0.5f;
                            const float my = (mr.top + mr.bottom) * 0.5f;
                            br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, enabled ? 0.92f : 0.30f));
                            if (isUp) {
                                d2dCtx_->DrawLine(D2D1::Point2F(mx - 4.0f, my + 2.0f), D2D1::Point2F(mx, my - 2.5f), br.Get(), 1.4f);
                                d2dCtx_->DrawLine(D2D1::Point2F(mx, my - 2.5f), D2D1::Point2F(mx + 4.0f, my + 2.0f), br.Get(), 1.4f);
                            } else {
                                d2dCtx_->DrawLine(D2D1::Point2F(mx - 4.0f, my - 2.0f), D2D1::Point2F(mx, my + 2.5f), br.Get(), 1.4f);
                                d2dCtx_->DrawLine(D2D1::Point2F(mx, my + 2.5f), D2D1::Point2F(mx + 4.0f, my - 2.0f), br.Get(), 1.4f);
                            }
                            if (enabled) {
                                controls_.push_back({mid, ControlKind::Button, appIdx, mr, {}, true});
                            }
                        };

                        drawMoveBtn(upR, ControlId::SmAppMoveUp, canUp, true);
                        drawMoveBtn(downR, ControlId::SmAppMoveDown, canDown, false);
                    }

                    // Custom Icon button (+ quick Reset X button when a custom icon is set)
                    {
                        if (app.hasCustomIcon) {
                            const D2D1_RECT_F rstR = D2D1::RectF(rightCursor - 24.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                            const bool rHov = (hoveredId_ == ControlId::SmAppClearIcon && hoveredSubIdx_ == appIdx);
                            br->SetColor(rHov ? Rgba(185, 28, 28, 0.90f) : Rgba(255, 255, 255, 0.07f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rstR, 12.0f, 12.0f), br.Get());
                            br->SetColor(Rgba(255, 255, 255, 0.12f));
                            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(rstR, 12.0f, 12.0f), br.Get(), 1.0f);
                            const float rx = (rstR.left + rstR.right) * 0.5f;
                            const float ry = (rstR.top + rstR.bottom) * 0.5f;
                            br->SetColor(rHov ? Rgba(255, 255, 255, 1.0f) : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                            d2dCtx_->DrawLine(D2D1::Point2F(rx - 3.5f, ry - 3.5f), D2D1::Point2F(rx + 3.5f, ry + 3.5f), br.Get(), 1.3f);
                            d2dCtx_->DrawLine(D2D1::Point2F(rx + 3.5f, ry - 3.5f), D2D1::Point2F(rx - 3.5f, ry + 3.5f), br.Get(), 1.3f);
                            controls_.push_back({ControlId::SmAppClearIcon, ControlKind::Button, appIdx, rstR, {}, true});
                            rightCursor = rstR.left - 4.0f;
                        }

                        const D2D1_RECT_F icoBtnR = D2D1::RectF(rightCursor - 54.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                        const bool iHov = (hoveredId_ == ControlId::SmAppSetIcon && hoveredSubIdx_ == appIdx);
                        br->SetColor(Rgba(255, 255, 255, iHov ? 0.14f : 0.07f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(icoBtnR, 13.0f, 13.0f), br.Get());
                        br->SetColor(app.hasCustomIcon ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.90f)
                                                       : Rgba(255, 255, 255, iHov ? 0.22f : 0.12f));
                        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(icoBtnR, 13.0f, 13.0f), br.Get(), 1.0f);
                        br->SetColor(app.hasCustomIcon ? Rgba(pal.textR, pal.textG, pal.textB, 0.98f)
                                                       : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                        d2dCtx_->DrawTextW(L"Icon", 4, fmtChip_.Get(), icoBtnR, br.Get());
                        controls_.push_back({ControlId::SmAppSetIcon, ControlKind::Button, appIdx, icoBtnR, {}, true});
                    }
                    y += appRowH;
                }

                if (hasExpandRow) {
                    drawRowDividerIfNeeded();
                    const D2D1_RECT_F expR = D2D1::RectF(contentX + 4.0f, y + 2.0f, contentX + contentW - 4.0f, y + 38.0f);
                    const bool hov = (hoveredId_ == ControlId::SmAppShowAll);
                    if (hov) {
                        br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.04f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(expR, 18.0f, 18.0f), br.Get());
                    }
                    wchar_t expText[64]{};
                    if (showAllApps_) {
                        swprintf_s(expText, L"Show fewer apps");
                    } else {
                        swprintf_s(expText, L"Show more apps (%zu total)", totalMatched);
                    }
                    br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
                    d2dCtx_->DrawTextW(expText, static_cast<UINT32>(wcslen(expText)), fmtChip_.Get(), expR, br.Get());
                    controls_.push_back({ControlId::SmAppShowAll, ControlKind::Button, 0, expR, {}, true});
                    y += 40.0f;
                }
                endGroup();
            }
        }
        }

        drawResetButton(L"Reset Start Menu defaults", ControlId::SmReset);
    } else if (activeTab_ == 2) {
        // --- TAB 2: TASKBAR ---
        TaskbarConfig effTb = tbCfg_;
        if (effTb.syncWithMenu) {
            effTb.backdrop = menuCfg_.backdrop;
            effTb.theme = menuCfg_.theme;
            effTb.border = menuCfg_.border;
            effTb.tintOpacity = menuCfg_.tintOpacity;
            effTb.cornerRadiusDip = menuCfg_.windowRadiusDip;
        }

        // First setting: Custom taskbar master switch
        beginGroup(58.0f);
        drawSwitchRow(L"Custom taskbar",
                      L"Enable custom taskbar styling, presets, and layout. When off, only height and icon size are editable.",
                      ControlId::TbEnabled, tbCfg_.enabled);
        endGroup();

        // Always available: Height & icon size
        drawHeading(L"Height and icon size");
        beginGroup(48.0f * 2.0f);
        swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tbCfg_.heightDip)));
        drawSliderRow(L"Taskbar height", ControlId::TbHeight, NormFromVal(tbCfg_.heightDip, 32.0f, 64.0f), buf);
        swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tbCfg_.iconScale * 100.0f)));
        drawSliderRow(L"Icon scale", ControlId::TbIconScale, NormFromVal(tbCfg_.iconScale, 0.65f, 1.35f), buf);
        endGroup();

        // Full custom taskbar controls only when Custom taskbar is enabled
        if (tbCfg_.enabled) {
            const bool showTbOpacity = (effTb.backdrop != BackdropStyle::Solid);
            drawHeading(L"Appearance");
            beginGroup(58.0f + (showTbOpacity ? 48.0f * 5.0f : 48.0f * 4.0f));
            drawSwitchRow(L"Match Start menu theme", L"Reuse Start menu backdrop, colors, and corner radius",
                          ControlId::TbSyncMenu, tbCfg_.syncWithMenu);
            drawSegmentedRow(L"Backdrop", ControlId::TbBackdrop, kBackdropNames, 4, BackdropIndex(effTb.backdrop));
            drawThemeRow(L"Color theme", ControlId::TbTheme, effTb.theme);
            drawSegmentedRow(L"Border", ControlId::TbBorder, kBorderNames, 4, static_cast<int>(effTb.border));
            if (showTbOpacity) {
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(effTb.tintOpacity * 100.0f)));
                drawSliderRow(L"Surface opacity", ControlId::TbOpacity, NormFromVal(effTb.tintOpacity, 0.0f, 0.96f), buf);
            }
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(effTb.cornerRadiusDip)));
            drawSliderRow(L"Corner radius", ControlId::TbRadius, NormFromVal(effTb.cornerRadiusDip, 0.0f, 24.0f), buf);
            endGroup();

            drawHeading(L"Dimensions and margins");
            beginGroup(48.0f * 3.0f);
            swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tbCfg_.widthPct)));
            drawSliderRow(L"Bar width", ControlId::TbWidth, NormFromVal(tbCfg_.widthPct, 30.0f, 100.0f), buf);
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tbCfg_.sideMarginDip)));
            drawSliderRow(L"Side margin", ControlId::TbSideMargin, NormFromVal(tbCfg_.sideMarginDip, 0.0f, 48.0f), buf);
            swprintf_s(buf, L"%d px", static_cast<int>(std::lround(tbCfg_.bottomMarginDip)));
            drawSliderRow(L"Bottom margin", ControlId::TbBottomMargin, NormFromVal(tbCfg_.bottomMarginDip, 0.0f, 20.0f), buf);
            endGroup();

            const bool showMaxStyle = (tbCfg_.maxMode != TaskbarMaxMode::Keep);
            const bool showMaxOpacity = showMaxStyle && (tbCfg_.maxBackdrop != BackdropStyle::Solid);
            const float maxH = !showMaxStyle ? 48.0f : (showMaxOpacity ? 48.0f * 3.0f : 48.0f * 2.0f);
            drawHeading(L"Maximized windows");
            beginGroup(maxH);
            drawSegmentedRow(L"Behavior", ControlId::TbMaxMode, kMaxModeNames, 3, static_cast<int>(tbCfg_.maxMode));
            if (showMaxStyle) {
                drawSegmentedRow(L"Maximized backdrop", ControlId::TbMaxBackdrop, kBackdropNames, 4, BackdropIndex(tbCfg_.maxBackdrop));
                if (showMaxOpacity) {
                    swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(tbCfg_.maxOpacity * 100.0f)));
                    drawSliderRow(L"Maximized opacity", ControlId::TbMaxOpacity, NormFromVal(tbCfg_.maxOpacity, 0.0f, 0.96f), buf);
                }
            }
            endGroup();

            drawHeading(L"Taskbar behavior");
            beginGroup(58.0f + 48.0f * 7.0f);
            drawSwitchRow(L"Scroll wheel volume", L"Scroll anywhere on the taskbar to change system volume",
                          ControlId::TbScrollVolume, tbCfg_.scrollVolume);
            drawSegmentedRow(L"Icon alignment", ControlId::TbAlign, kAlignNames, 2, tbCfg_.centerAlign ? 1 : 0);
            drawSegmentedRow(L"Combine buttons", ControlId::TbCombine, kCombineNames, 3, static_cast<int>(tbCfg_.combineMode));
            drawSegmentedRow(L"Search bar", ControlId::TbSearchMode, kSearchModeNames, 3, std::clamp(tbCfg_.searchMode, 0, 2));
            drawSwitchRow(L"Task View button", nullptr, ControlId::TbTaskView, tbCfg_.showTaskView);
            drawSwitchRow(L"Widgets button", nullptr, ControlId::TbWidgets, tbCfg_.showWidgets);
            drawSwitchRow(L"Show seconds in clock", nullptr, ControlId::TbClockSeconds, tbCfg_.showClockSeconds);
            drawSwitchRow(L"Automatically hide taskbar", nullptr, ControlId::TbAutoHide, tbCfg_.autoHide);
            endGroup();
        }

        drawResetButton(L"Reset Taskbar defaults", ControlId::TbReset);
    } else if (activeTab_ == 3) {
        // --- TAB 3: WIDGETS ---
        beginGroup(widgetCfg_.enabled ? (widgetCfg_.snapToGrid ? (58.0f * 3.0f + 48.0f) : 58.0f * 3.0f) : 58.0f);
        drawSwitchRow(L"Desktop widgets",
                      L"Display floating ModernStart widgets pinned cleanly to your Windows desktop.",
                      ControlId::WdgEnabled, widgetCfg_.enabled);
        if (widgetCfg_.enabled) {
            drawSwitchRow(L"Snap to grid",
                          L"Align widgets and centerlines to an invisible desktop grid while dragging (hold Alt to bypass)",
                          ControlId::WdgSnapGrid, widgetCfg_.snapToGrid);
            if (widgetCfg_.snapToGrid) {
                swprintf_s(buf, L"%d px", static_cast<int>(std::lround(widgetCfg_.gridSizeDip)));
                drawSliderRow(L"Grid size", ControlId::WdgGridSize,
                              NormFromVal(widgetCfg_.gridSizeDip, 8.0f, 64.0f), buf);
            }
            drawSwitchRow(L"Squircle icons & cards",
                          L"Clip widget app icons and backdrops into smooth continuous squircles",
                          ControlId::WdgSquircle, widgetCfg_.squircle);
        }
        endGroup();

        if (widgetCfg_.enabled) {
            drawHeading(L"Apps bars");
            // Bar selector pill row: Bar 1, Bar 2, ... + Add bar + Remove
            {
                const float barRowH = 38.0f;
                float bx = contentX;
                for (int i = 0; i < widgetCfg_.appBarCount; ++i) {
                    wchar_t blbl[24]{};
                    swprintf_s(blbl, L"Bar %d", i + 1);
                    const float bw = 68.0f;
                    const D2D1_RECT_F brR = D2D1::RectF(bx, y, bx + bw, y + 30.0f);
                    const bool sel = (i == selectedBarIdx_);
                    const bool hov = (hoveredId_ == ControlId::WdgBarSelect && hoveredSubIdx_ == i);
                    br->SetColor(sel ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.95f)
                                     : Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(brR, 15.0f, 15.0f), br.Get());
                    if (!sel) {
                        br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(brR, 15.0f, 15.0f), br.Get(), 1.0f);
                    }
                    br->SetColor(sel ? Rgba(pal.canvasR, pal.canvasG, pal.canvasB, 1.0f)
                                     : Rgba(pal.textR, pal.textG, pal.textB, 0.92f));
                    d2dCtx_->DrawTextW(blbl, static_cast<UINT32>(wcslen(blbl)), fmtChip_.Get(), brR, br.Get());
                    controls_.push_back({ControlId::WdgBarSelect, ControlKind::Button, i, brR, {}, true});
                    bx += bw + 8.0f;
                }

                if (widgetCfg_.appBarCount < 8) {
                    const float addW = 86.0f;
                    const D2D1_RECT_F addR = D2D1::RectF(bx, y, bx + addW, y + 30.0f);
                    const bool hov = (hoveredId_ == ControlId::WdgBarAdd);
                    br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(addR, 15.0f, 15.0f), br.Get());
                    br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                    d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(addR, 15.0f, 15.0f), br.Get(), 1.0f);
                    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.95f));
                    d2dCtx_->DrawTextW(L"+ Add bar", 9, fmtChip_.Get(), addR, br.Get());
                    controls_.push_back({ControlId::WdgBarAdd, ControlKind::Button, 0, addR, {}, true});
                }

                if (widgetCfg_.appBarCount > 1 && selectedBarIdx_ > 0) {
                    const float remW = 92.0f;
                    const D2D1_RECT_F remR = D2D1::RectF(contentX + contentW - remW, y, contentX + contentW, y + 30.0f);
                    const bool hov = (hoveredId_ == ControlId::WdgBarRemove);
                    br->SetColor(hov ? Rgba(185, 28, 28, 0.92f) : Rgba(255, 255, 255, 0.07f));
                    d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(remR, 15.0f, 15.0f), br.Get());
                    br->SetColor(hov ? Rgba(220, 38, 38, 1.0f) : Rgba(pal.borderR, pal.borderG, pal.borderB, 1.0f));
                    d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(remR, 15.0f, 15.0f), br.Get(), 1.0f);
                    br->SetColor(hov ? Rgba(255, 255, 255, 1.0f) : Rgba(248, 113, 113, 1.0f));
                    d2dCtx_->DrawTextW(L"Remove bar", 10, fmtChip_.Get(), remR, br.Get());
                    controls_.push_back({ControlId::WdgBarRemove, ControlKind::Button, 0, remR, {}, true});
                }
                y += barRowH;
            }

            wchar_t barToggleTitle[48]{};
            swprintf_s(barToggleTitle, L"Show App Bar %d", selectedBarIdx_ + 1);
            beginGroup(58.0f);
            drawSwitchRow(barToggleTitle, L"Display this bar's selected app icons on your desktop wallpaper",
                          ControlId::WdgAppsEnabled, barCfg_.enabled);
            endGroup();

            if (barCfg_.enabled) {
                // Layout group
                const bool showGridCols = (barCfg_.layout == WidgetLayout::Grid && !barCfg_.separateMode);
                const bool showSpacing = !barCfg_.separateMode;
                const float layoutH = 48.0f + (showGridCols ? 48.0f : 0.0f) + 58.0f + 48.0f +
                                      (showSpacing ? 48.0f : 0.0f) + 58.0f + 58.0f;
                drawHeading(L"Layout");
                beginGroup(layoutH);
                drawSegmentedRow(L"Orientation", ControlId::WdgLayout, kWidgetLayoutNames, 3,
                                 std::clamp(static_cast<int>(barCfg_.layout), 0, 2));
                if (showGridCols) {
                    swprintf_s(buf, L"%d cols", barCfg_.gridColumns);
                    drawSliderRow(L"Grid columns", ControlId::WdgGridCols,
                                  NormFromVal(static_cast<float>(barCfg_.gridColumns), 2.0f, 6.0f), buf);
                }
                drawSwitchRow(L"Detach icons",
                              L"Separate each app icon so you can drag it independently on your desktop",
                              ControlId::WdgSeparate, barCfg_.separateMode);
                swprintf_s(buf, L"%d px", static_cast<int>(std::lround(barCfg_.iconSizeDip)));
                drawSliderRow(L"Icon size", ControlId::WdgIconSize,
                              NormFromVal(barCfg_.iconSizeDip, 32.0f, 96.0f), buf);
                if (showSpacing) {
                    swprintf_s(buf, L"%d px", static_cast<int>(std::lround(barCfg_.iconSpacingDip)));
                    drawSliderRow(L"Icon spacing", ControlId::WdgIconSpacing,
                                  NormFromVal(barCfg_.iconSpacingDip, 8.0f, 72.0f), buf);
                }
                drawSwitchRow(L"Lock position",
                              L"When unlocked, drag the widget anywhere on your desktop to move it",
                              ControlId::WdgLockPos, barCfg_.lockPosition);
                if (barCfg_.separateMode) {
                    drawActionRow(L"Reset icon positions",
                                  L"Snap all detached icons back to the default layout on your primary screen",
                                  L"Reset positions", ControlId::WdgCenterPos);
                } else {
                    drawActionRow(L"Center on desktop",
                                  L"Reset this app bar back to upper-center of your primary screen",
                                  L"Center widget", ControlId::WdgCenterPos);
                }
                endGroup();

                // Appearance group
                const bool showBgOpts = (barCfg_.backdropStyle != WidgetBackdropStyle::None);
                const bool showDivOpt = (!barCfg_.separateMode &&
                                         barCfg_.backdropStyle == WidgetBackdropStyle::Pill &&
                                         barCfg_.layout != WidgetLayout::Grid);
                const float appearH = 48.0f + (showBgOpts ? 48.0f * 2.0f : 0.0f) +
                                      (showDivOpt ? 48.0f : 0.0f) + 48.0f * 3.0f +
                                      (barCfg_.showLabels ? 48.0f : 0.0f);
                drawHeading(L"Appearance");
                beginGroup(appearH);
                drawSegmentedRow(L"Backdrop", ControlId::WdgBackdropStyle, kWidgetBackdropNames, 3,
                                 std::clamp(static_cast<int>(barCfg_.backdropStyle), 0, 2));
                if (showBgOpts) {
                    swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(barCfg_.backdropOpacity * 100.0f)));
                    drawSliderRow(L"Backdrop opacity", ControlId::WdgBackdropOpacity,
                                  NormFromVal(barCfg_.backdropOpacity, 0.15f, 0.90f), buf);
                    swprintf_s(buf, L"%d px", static_cast<int>(std::lround(barCfg_.cornerRadiusDip)));
                    drawSliderRow(L"Corner radius", ControlId::WdgCornerRadius,
                                  NormFromVal(barCfg_.cornerRadiusDip, 0.0f, 32.0f), buf);
                }
                if (showDivOpt) {
                    drawSwitchRow(L"Subtle dividers", nullptr, ControlId::WdgShowDividers, barCfg_.showDividers);
                }
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(barCfg_.iconOpacity * 100.0f)));
                drawSliderRow(L"Icon opacity", ControlId::WdgIconOpacity,
                              NormFromVal(barCfg_.iconOpacity, 0.30f, 1.00f), buf);
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround((barCfg_.hoverScale - 1.0f) * 100.0f)));
                drawSliderRow(L"Hover zoom", ControlId::WdgHoverScale,
                              NormFromVal(barCfg_.hoverScale, 1.00f, 1.30f), buf);
                drawSwitchRow(L"Show app labels", nullptr, ControlId::WdgShowLabels, barCfg_.showLabels);
                if (barCfg_.showLabels) {
                    swprintf_s(buf, L"%d px", static_cast<int>(std::lround(barCfg_.labelSizeDip)));
                    drawSliderRow(L"Label size", ControlId::WdgLabelSize,
                                  NormFromVal(barCfg_.labelSizeDip, 10.0f, 16.0f), buf);
                }
                endGroup();

                // Shadow group
                const bool showShadowOpts = (barCfg_.shadowStyle != WidgetShadowStyle::None);
                const float shadowH = showShadowOpts ? (48.0f * 5.0f) : 48.0f;
                drawHeading(L"Shadow");
                beginGroup(shadowH);
                drawSegmentedRow(L"Shadow style", ControlId::WdgShadowStyle, kWidgetShadowNames, 4,
                                 std::clamp(static_cast<int>(barCfg_.shadowStyle), 0, 3));
                if (showShadowOpts) {
                    swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(barCfg_.shadowOpacity * 100.0f)));
                    drawSliderRow(L"Shadow opacity", ControlId::WdgShadowOpacity,
                                  NormFromVal(barCfg_.shadowOpacity, 0.00f, 0.85f), buf);
                    swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(barCfg_.shadowSoftness * 100.0f)));
                    drawSliderRow(L"Shadow softness", ControlId::WdgShadowSoftness,
                                  NormFromVal(barCfg_.shadowSoftness, 0.00f, 1.00f), buf);
                    swprintf_s(buf, L"%d px", static_cast<int>(std::lround(barCfg_.shadowOffsetY)));
                    drawSliderRow(L"Shadow offset", ControlId::WdgShadowOffsetY,
                                  NormFromVal(barCfg_.shadowOffsetY, 0.0f, 24.0f), buf);
                    swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(barCfg_.shadowWidth * 100.0f)));
                    drawSliderRow(L"Shadow width", ControlId::WdgShadowWidth,
                                  NormFromVal(barCfg_.shadowWidth, 0.40f, 1.40f), buf);
                }
                endGroup();

                LoadInstalledApps();

                // Build ordered indices: selected widget apps first (sorted by widgetOrder), then remaining apps alphabetically
                std::vector<int> orderedAll;
                orderedAll.reserve(installedApps_.size());
                int selectedTotal = 0;
                for (int i = 0; i < static_cast<int>(installedApps_.size()); ++i) {
                    if (installedApps_[static_cast<size_t>(i)].widgetPinned) ++selectedTotal;
                    orderedAll.push_back(i);
                }
                std::stable_sort(orderedAll.begin(), orderedAll.end(), [&](int a, int b) {
                    const auto& ia = installedApps_[static_cast<size_t>(a)];
                    const auto& ib = installedApps_[static_cast<size_t>(b)];
                    if (ia.widgetPinned != ib.widgetPinned) return ia.widgetPinned > ib.widgetPinned;
                    if (ia.widgetPinned && ib.widgetPinned && ia.widgetOrder != ib.widgetOrder) return ia.widgetOrder < ib.widgetOrder;
                    return ia.titleLower < ib.titleLower;
                });

                // Header row with selected count + Clear all button
                {
                    wchar_t pickerTitle[64]{};
                    swprintf_s(pickerTitle, L"App Bar %d apps", selectedBarIdx_ + 1);
                    br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.96f));
                    d2dCtx_->DrawTextW(pickerTitle, static_cast<UINT32>(wcslen(pickerTitle)), fmtSection_.Get(),
                                       D2D1::RectF(contentX, y, contentX + 220.0f, y + 22.0f), br.Get());

                    wchar_t countStr[64]{};
                    if (selectedTotal > 0) {
                        swprintf_s(countStr, L"%d selected", selectedTotal);
                    } else if (selectedBarIdx_ == 0) {
                        swprintf_s(countStr, L"Using default pinned apps");
                    } else {
                        swprintf_s(countStr, L"Select apps below");
                    }
                    const float clearBtnW = (selectedTotal > 0) ? 84.0f : 0.0f;
                    br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                    d2dCtx_->DrawTextW(countStr, static_cast<UINT32>(wcslen(countStr)), fmtValue_.Get(),
                                       D2D1::RectF(contentX + 220.0f, y, contentX + contentW - clearBtnW - (selectedTotal > 0 ? 10.0f : 0.0f), y + 22.0f), br.Get());

                    if (selectedTotal > 0) {
                        const D2D1_RECT_F clrR = D2D1::RectF(contentX + contentW - clearBtnW, y - 2.0f, contentX + contentW, y + 24.0f);
                        const bool hov = (hoveredId_ == ControlId::WdgAppClear);
                        br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                        d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(clrR, 13.0f, 13.0f), br.Get());
                        br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                        d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(clrR, 13.0f, 13.0f), br.Get(), 1.0f);
                        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.92f));
                        d2dCtx_->DrawTextW(L"Clear all", 9, fmtChip_.Get(), clrR, br.Get());
                        controls_.push_back({ControlId::WdgAppClear, ControlKind::Button, 0, clrR, {}, true});
                    }
                    y += 30.0f;
                }

                // Search/filter input
                {
                    const D2D1_RECT_F filterR = D2D1::RectF(contentX, y, contentX + contentW, y + 38.0f);
                    const D2D1_ROUNDED_RECT fRR = D2D1::RoundedRect(filterR, 19.0f, 19.0f);
                    br->SetColor(Rgba(255, 255, 255, appFilterFocused_ ? 0.08f : 0.055f));
                    d2dCtx_->FillRoundedRectangle(fRR, br.Get());
                    br->SetColor(appFilterFocused_ ? Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f)
                                                   : Rgba(255, 255, 255, 0.12f));
                    d2dCtx_->DrawRoundedRectangle(fRR, br.Get(), appFilterFocused_ ? 1.4f : 1.0f);

                    const bool emptyQ = appFilterQuery_.empty();
                    std::wstring shown = emptyQ ? L"Filter installed apps" : appFilterQuery_;
                    if (appFilterFocused_ && !emptyQ) shown += L"|";
                    else if (appFilterFocused_ && emptyQ) shown = L"|";

                    br->SetColor((emptyQ && !appFilterFocused_) ? Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.85f)
                                                                : Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
                    d2dCtx_->DrawTextW(shown.c_str(), static_cast<UINT32>(shown.size()), fmtLabel_.Get(),
                                       D2D1::RectF(filterR.left + 16.0f, filterR.top, filterR.right - 38.0f, filterR.bottom), br.Get());
                    controls_.push_back({ControlId::WdgAppFilter, ControlKind::Button, 0, filterR, {}, true});

                    if (!emptyQ) {
                        const D2D1_RECT_F clrBtnR = D2D1::RectF(filterR.right - 34.0f, filterR.top + 5.0f, filterR.right - 6.0f, filterR.bottom - 5.0f);
                        const bool hov = (hoveredId_ == ControlId::WdgAppFilterClear);
                        if (hov) {
                            br->SetColor(Rgba(pal.raisedR, pal.raisedG, pal.raisedB, 1.0f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(clrBtnR, 14.0f, 14.0f), br.Get());
                        }
                        const float cx = (clrBtnR.left + clrBtnR.right) * 0.5f;
                        const float cy = (clrBtnR.top + clrBtnR.bottom) * 0.5f;
                        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                        d2dCtx_->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 4.0f), D2D1::Point2F(cx + 4.0f, cy + 4.0f), br.Get(), 1.3f);
                        d2dCtx_->DrawLine(D2D1::Point2F(cx + 4.0f, cy - 4.0f), D2D1::Point2F(cx - 4.0f, cy + 4.0f), br.Get(), 1.3f);
                        controls_.push_back({ControlId::WdgAppFilterClear, ControlKind::Button, 0, clrBtnR, {}, true});
                    }
                    y += 46.0f;
                }

                std::wstring qLower = appFilterQuery_;
                for (wchar_t& c : qLower) c = static_cast<wchar_t>(std::towlower(c));
                std::vector<int> matched;
                matched.reserve(orderedAll.size());
                for (int idx : orderedAll) {
                    if (qLower.empty() || installedApps_[static_cast<size_t>(idx)].titleLower.find(qLower) != std::wstring::npos) {
                        matched.push_back(idx);
                    }
                }

                const size_t totalMatched = matched.size();
                const size_t maxDisplay = (showAllApps_ || !qLower.empty())
                                              ? std::min<size_t>(totalMatched, 60)
                                              : std::min<size_t>(totalMatched, 10);
                const bool hasExpandRow = qLower.empty() && totalMatched > 10;

                if (maxDisplay == 0) {
                    beginGroup(48.0f);
                    br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                    d2dCtx_->DrawTextW(L"No matching apps found.", 23, fmtLabel_.Get(),
                                       D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 16.0f, y + 48.0f), br.Get());
                    y += 48.0f;
                    endGroup();
                } else {
                    const float appRowH = 42.0f;
                    beginGroup(appRowH * static_cast<float>(maxDisplay) + (hasExpandRow ? 40.0f : 0.0f));
                    int selectedSeenIdx = 0;
                    for (size_t k = 0; k < maxDisplay; ++k) {
                        const int appIdx = matched[k];
                        const auto& app = installedApps_[static_cast<size_t>(appIdx)];
                        drawRowDividerIfNeeded();
                        const D2D1_RECT_F rowR = D2D1::RectF(contentX + 4.0f, y + 2.0f, contentX + contentW - 4.0f, y + appRowH - 2.0f);
                        const bool hov = (hoveredId_ == ControlId::WdgAppToggle && hoveredSubIdx_ == appIdx);
                        if (hov) {
                            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.035f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rowR, 19.0f, 19.0f), br.Get());
                        }

                        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, app.widgetPinned ? 1.0f : 0.90f));
                        d2dCtx_->DrawTextW(app.title.c_str(), static_cast<UINT32>(app.title.size()), fmtLabel_.Get(),
                                           D2D1::RectF(contentX + 16.0f, y, contentX + contentW - 260.0f, y + appRowH), br.Get());

                        const D2D1_RECT_F btnR = D2D1::RectF(contentX + contentW - 92.0f, y + 8.0f, contentX + contentW - 16.0f, y + appRowH - 8.0f);
                        if (app.widgetPinned) {
                            br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, hov ? 1.0f : 0.92f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get());
                            br->SetColor(Rgba(pal.canvasR, pal.canvasG, pal.canvasB, 1.0f));
                            d2dCtx_->DrawTextW(L"Shown", 5, fmtChip_.Get(), btnR, br.Get());
                        } else {
                            br->SetColor(Rgba(255, 255, 255, hov ? 0.14f : 0.07f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get());
                            br->SetColor(Rgba(255, 255, 255, hov ? 0.22f : 0.12f));
                            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(btnR, 13.0f, 13.0f), br.Get(), 1.0f);
                            br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                            d2dCtx_->DrawTextW(L"Add", 3, fmtChip_.Get(), btnR, br.Get());
                        }
                        controls_.push_back({ControlId::WdgAppToggle, ControlKind::Button, appIdx, rowR, {}, true});

                        float rightCursor = btnR.left - 8.0f;
                        if (app.widgetPinned && selectedTotal > 1) {
                            const bool canUp = (selectedSeenIdx > 0);
                            const bool canDown = (selectedSeenIdx + 1 < selectedTotal);
                            ++selectedSeenIdx;
                            const D2D1_RECT_F downR = D2D1::RectF(rightCursor - 26.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                            const D2D1_RECT_F upR = D2D1::RectF(downR.left - 30.0f, y + 8.0f, downR.left - 4.0f, y + appRowH - 8.0f);
                            rightCursor = upR.left - 6.0f;

                            auto drawMoveBtn = [&](const D2D1_RECT_F& mr, ControlId mid, bool enabled, bool isUp) {
                                const bool mHov = enabled && (hoveredId_ == mid && hoveredSubIdx_ == appIdx);
                                br->SetColor(Rgba(255, 255, 255, mHov ? 0.14f : (enabled ? 0.07f : 0.03f)));
                                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(mr, 13.0f, 13.0f), br.Get());
                                br->SetColor(Rgba(255, 255, 255, enabled ? 0.12f : 0.06f));
                                d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(mr, 13.0f, 13.0f), br.Get(), 1.0f);
                                const float mx = (mr.left + mr.right) * 0.5f;
                                const float my = (mr.top + mr.bottom) * 0.5f;
                                br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, enabled ? 0.92f : 0.30f));
                                if (isUp) {
                                    d2dCtx_->DrawLine(D2D1::Point2F(mx - 4.0f, my + 2.0f), D2D1::Point2F(mx, my - 2.5f), br.Get(), 1.4f);
                                    d2dCtx_->DrawLine(D2D1::Point2F(mx, my - 2.5f), D2D1::Point2F(mx + 4.0f, my + 2.0f), br.Get(), 1.4f);
                                } else {
                                    d2dCtx_->DrawLine(D2D1::Point2F(mx - 4.0f, my - 2.0f), D2D1::Point2F(mx, my + 2.5f), br.Get(), 1.4f);
                                    d2dCtx_->DrawLine(D2D1::Point2F(mx, my + 2.5f), D2D1::Point2F(mx + 4.0f, my - 2.0f), br.Get(), 1.4f);
                                }
                                if (enabled) {
                                    controls_.push_back({mid, ControlKind::Button, appIdx, mr, {}, true});
                                }
                            };
                            drawMoveBtn(upR, ControlId::WdgAppMoveUp, canUp, true);
                            drawMoveBtn(downR, ControlId::WdgAppMoveDown, canDown, false);
                        }

                        // Reuse custom icon override button right here too
                        {
                            if (app.hasCustomIcon) {
                                const D2D1_RECT_F rstR = D2D1::RectF(rightCursor - 24.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                                const bool rHov = (hoveredId_ == ControlId::SmAppClearIcon && hoveredSubIdx_ == appIdx);
                                br->SetColor(rHov ? Rgba(185, 28, 28, 0.90f) : Rgba(255, 255, 255, 0.07f));
                                d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(rstR, 12.0f, 12.0f), br.Get());
                                br->SetColor(Rgba(255, 255, 255, 0.12f));
                                d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(rstR, 12.0f, 12.0f), br.Get(), 1.0f);
                                const float rx = (rstR.left + rstR.right) * 0.5f;
                                const float ry = (rstR.top + rstR.bottom) * 0.5f;
                                br->SetColor(rHov ? Rgba(255, 255, 255, 1.0f) : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                                d2dCtx_->DrawLine(D2D1::Point2F(rx - 3.5f, ry - 3.5f), D2D1::Point2F(rx + 3.5f, ry + 3.5f), br.Get(), 1.3f);
                                d2dCtx_->DrawLine(D2D1::Point2F(rx + 3.5f, ry - 3.5f), D2D1::Point2F(rx - 3.5f, ry + 3.5f), br.Get(), 1.3f);
                                controls_.push_back({ControlId::SmAppClearIcon, ControlKind::Button, appIdx, rstR, {}, true});
                                rightCursor = rstR.left - 4.0f;
                            }

                            const D2D1_RECT_F icoBtnR = D2D1::RectF(rightCursor - 54.0f, y + 8.0f, rightCursor, y + appRowH - 8.0f);
                            const bool iHov = (hoveredId_ == ControlId::SmAppSetIcon && hoveredSubIdx_ == appIdx);
                            br->SetColor(Rgba(255, 255, 255, iHov ? 0.14f : 0.07f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(icoBtnR, 13.0f, 13.0f), br.Get());
                            br->SetColor(app.hasCustomIcon ? Rgba(pal.accentR, pal.accentG, pal.accentB, 0.90f)
                                                           : Rgba(255, 255, 255, iHov ? 0.22f : 0.12f));
                            d2dCtx_->DrawRoundedRectangle(D2D1::RoundedRect(icoBtnR, 13.0f, 13.0f), br.Get(), 1.0f);
                            br->SetColor(app.hasCustomIcon ? Rgba(pal.textR, pal.textG, pal.textB, 0.98f)
                                                           : Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 1.0f));
                            d2dCtx_->DrawTextW(L"Icon", 4, fmtChip_.Get(), icoBtnR, br.Get());
                            controls_.push_back({ControlId::SmAppSetIcon, ControlKind::Button, appIdx, icoBtnR, {}, true});
                        }
                        y += appRowH;
                    }

                    if (hasExpandRow) {
                        drawRowDividerIfNeeded();
                        const D2D1_RECT_F expR = D2D1::RectF(contentX + 4.0f, y + 2.0f, contentX + contentW - 4.0f, y + 38.0f);
                        const bool hov = (hoveredId_ == ControlId::WdgAppShowAll);
                        if (hov) {
                            br->SetColor(Rgba(pal.hoverBase, pal.hoverBase, pal.hoverBase, 0.04f));
                            d2dCtx_->FillRoundedRectangle(D2D1::RoundedRect(expR, 18.0f, 18.0f), br.Get());
                        }
                        wchar_t expText[64]{};
                        if (showAllApps_) swprintf_s(expText, L"Show fewer apps");
                        else swprintf_s(expText, L"Show more apps (%zu total)", totalMatched);
                        br->SetColor(Rgba(pal.accentR, pal.accentG, pal.accentB, 1.0f));
                        d2dCtx_->DrawTextW(expText, static_cast<UINT32>(wcslen(expText)), fmtChip_.Get(), expR, br.Get());
                        controls_.push_back({ControlId::WdgAppShowAll, ControlKind::Button, 0, expR, {}, true});
                        y += 40.0f;
                    }
                    endGroup();
                }
            }

            // Clock & greeting widget card
            drawHeading(L"Clock and greeting widget");
            if (!widgetCfg_.clockWidgetEnabled) {
                beginGroup(58.0f);
                drawSwitchRow(L"Show clock widget",
                              L"Display a crisp desktop clock, greeting, and date pinned cleanly to your wallpaper",
                              ControlId::WdgClockEnabled, widgetCfg_.clockWidgetEnabled);
                endGroup();
            } else {
                beginGroup(58.0f * 2.0f + 48.0f * 7.0f);
                drawSwitchRow(L"Show clock widget",
                              L"Display a crisp desktop clock, greeting, and date pinned cleanly to your wallpaper",
                              ControlId::WdgClockEnabled, widgetCfg_.clockWidgetEnabled);
                drawSegmentedRow(L"Font style", ControlId::WdgClockFont, kClockFontNames, 3,
                                 std::clamp(widgetCfg_.clockFontStyle, 0, 2));
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(widgetCfg_.clockScale * 100.0f)));
                drawSliderRow(L"Clock size", ControlId::WdgClockScale,
                              NormFromVal(widgetCfg_.clockScale, 0.60f, 1.60f), buf);
                drawSwitchRow(L"24-hour format", nullptr, ControlId::WdgClock24Hour, widgetCfg_.clock24Hour);
                drawSwitchRow(L"Show seconds", nullptr, ControlId::WdgClockSeconds, widgetCfg_.clockShowSeconds);
                drawSwitchRow(L"Show greeting", nullptr, ControlId::WdgClockGreeting, widgetCfg_.clockShowGreeting);
                drawSwitchRow(L"Show date", nullptr, ControlId::WdgClockDate, widgetCfg_.clockShowDate);
                drawSwitchRow(L"Show backdrop pill", nullptr, ControlId::WdgClockShowBg, widgetCfg_.clockShowBg);
                drawActionRow(L"Center on desktop",
                              L"Reset the clock widget back to the center of your primary screen",
                              L"Center clock", ControlId::WdgClockCenter);
                endGroup();
            }

            // System monitor widget card
            drawHeading(L"System monitor widget");
            if (!widgetCfg_.sysMonEnabled) {
                beginGroup(58.0f);
                drawSwitchRow(L"Show system monitor",
                              L"Display live CPU, memory, and battery metrics pinned cleanly to your desktop",
                              ControlId::WdgSysMonEnabled, widgetCfg_.sysMonEnabled);
                endGroup();
            } else {
                beginGroup(58.0f * 2.0f + 48.0f * 5.0f);
                drawSwitchRow(L"Show system monitor",
                              L"Display live CPU, memory, and battery metrics pinned cleanly to your desktop",
                              ControlId::WdgSysMonEnabled, widgetCfg_.sysMonEnabled);
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(widgetCfg_.sysMonScale * 100.0f)));
                drawSliderRow(L"Widget size", ControlId::WdgSysMonScale,
                              NormFromVal(widgetCfg_.sysMonScale, 0.70f, 1.50f), buf);
                drawSwitchRow(L"Show CPU", nullptr, ControlId::WdgSysMonCpu, widgetCfg_.sysMonShowCpu);
                drawSwitchRow(L"Show memory", nullptr, ControlId::WdgSysMonRam, widgetCfg_.sysMonShowRam);
                drawSwitchRow(L"Show battery", nullptr, ControlId::WdgSysMonBattery, widgetCfg_.sysMonShowBattery);
                drawSwitchRow(L"Show backdrop pill", nullptr, ControlId::WdgSysMonShowBg, widgetCfg_.sysMonShowBg);
                drawActionRow(L"Reset position",
                              L"Move the system monitor back to the top-right corner of your primary screen",
                              L"Reset position", ControlId::WdgSysMonResetPos);
                endGroup();
            }
        }

        drawResetButton(L"Reset Widget defaults", ControlId::WdgReset);
    } else if (activeTab_ == 4) {
        // --- TAB 4: CONTEXT MENUS ---
        ContextMenuConfig eff = ctxCfg_;
        if (eff.syncWithMenu) {
            eff.backdrop = menuCfg_.backdrop;
            eff.theme = menuCfg_.theme;
            eff.border = menuCfg_.border;
            eff.tintOpacity = menuCfg_.tintOpacity;
            eff.cornerRadiusDip = menuCfg_.windowRadiusDip;
        }

        drawHeading(L"General");
        beginGroup(ctxCfg_.enabled ? 58.0f * 2.0f : 58.0f);
        drawSwitchRow(L"Style classic context menus", L"Apply custom blur, border, and hover highlights to right-click menus",
                      ControlId::CtxEnabled, ctxCfg_.enabled);
        if (ctxCfg_.enabled) {
            drawSwitchRow(L"Match Start menu theme", L"Reuse Start menu backdrop, colors, and corner style",
                          ControlId::CtxSyncMenu, ctxCfg_.syncWithMenu);
        }
        endGroup();

        if (ctxCfg_.enabled) {
            const bool showCtxOpacity = (eff.backdrop != BackdropStyle::Solid);
            drawHeading(L"Appearance");
            beginGroup(showCtxOpacity ? 48.0f * 4.0f : 48.0f * 3.0f);
            drawSegmentedRow(L"Backdrop", ControlId::CtxBackdrop, kCtxBackdropNames, 3, CtxBackdropIndex(eff.backdrop));
            drawThemeRow(L"Color theme", ControlId::CtxTheme, eff.theme);
            drawSegmentedRow(L"Border", ControlId::CtxBorder, kBorderNames, 4, static_cast<int>(eff.border));
            if (showCtxOpacity) {
                swprintf_s(buf, L"%d%%", static_cast<int>(std::lround(eff.tintOpacity * 100.0f)));
                drawSliderRow(L"Surface opacity", ControlId::CtxOpacity, NormFromVal(eff.tintOpacity, 0.05f, 0.92f), buf);
            }
            endGroup();

            drawHeading(L"Typography and spacing");
            beginGroup(48.0f * 5.0f);
            drawSegmentedRow(L"Menu corners", ControlId::CtxCorners, kCornerStyleNames, 3, CornerStyleIndex(eff.cornerRadiusDip));
            drawSegmentedRow(L"Row density", ControlId::CtxDensity, kCtxDensityNames, 3, std::clamp(ctxCfg_.density, 0, 2));
            drawSwitchRow(L"Bold menu labels", nullptr, ControlId::CtxBoldText, ctxCfg_.boldText);
            drawSwitchRow(L"Hover accent indicator", nullptr, ControlId::CtxAccentBar, ctxCfg_.showAccentBar);
            swprintf_s(buf, L"%.0f px", ctxCfg_.hoverRadiusDip);
            drawSliderRow(L"Hover corner radius", ControlId::CtxHoverRadius, NormFromVal(ctxCfg_.hoverRadiusDip, 0.0f, 12.0f), buf);
            endGroup();

            drawResetButton(L"Reset Context Menu defaults", ControlId::CtxReset);
        }
    } else if (activeTab_ == 5) {
        // --- TAB 5: WINDOW CORNERS (dwm.exe / uDWM.dll) ---
        drawHeading(L"DWM Hook Status");
        beginGroup(44.0f * 2.0f + 58.0f);
        drawInfoRow(L"dwm.exe corner hook",
                    dwmBusy_ ? dwmStatusMsg_ : (dwmActive_ ? L"Active inside dwm.exe (live)" : L"Inactive"),
                    dwmActive_);
        drawInfoRow(L"uDWM.dll symbols",
                    dwmSymbolsCached_ ? L"Cached & verified for this Windows build" : L"Auto-downloads from Microsoft Symbol Server",
                    dwmSymbolsCached_);
        drawSwitchRow(L"Custom window corner radius",
                      L"Hooks uDWM.dll inside dwm.exe (requires Administrator UAC once to attach)",
                      ControlId::CorEnabled, cornersCfg_.enabled);
        endGroup();

        drawHeading(L"Quick presets");
        beginGroup(48.0f);
        int activePreset = -1;
        if (cornersCfg_.radiusPx == 0) activePreset = 0;
        else if (cornersCfg_.radiusPx == 6) activePreset = 1;
        else if (cornersCfg_.radiusPx == 12) activePreset = 2;
        else if (cornersCfg_.radiusPx == 20) activePreset = 3;
        drawSegmentedRow(L"Corner style", ControlId::CorPreset, kCornerPresetNames, 4, activePreset);
        endGroup();

        drawHeading(L"Radius & window state");
        beginGroup(48.0f * 4.0f);
        swprintf_s(buf, L"%d px", cornersCfg_.radiusPx);
        drawSliderRow(L"Window corner radius (Win11 default: 8 px)", ControlId::CorRadius,
                      NormFromVal(static_cast<float>(cornersCfg_.radiusPx), 0.0f, 32.0f), buf);

        if (cornersCfg_.smallRadiusPx < 0) {
            swprintf_s(buf, L"Default (4 px)");
        } else {
            swprintf_s(buf, L"%d px", cornersCfg_.smallRadiusPx);
        }
        drawSliderRow(L"Small corners (menus & flyouts)", ControlId::CorSmallRadius,
                      NormFromVal(static_cast<float>(cornersCfg_.smallRadiusPx), -1.0f, 20.0f), buf);

        if (cornersCfg_.tooltipRadiusPx < 0) {
            swprintf_s(buf, L"Default");
        } else {
            swprintf_s(buf, L"%d px", cornersCfg_.tooltipRadiusPx);
        }
        drawSliderRow(L"Classic tooltips", ControlId::CorTooltipRadius,
                      NormFromVal(static_cast<float>(cornersCfg_.tooltipRadiusPx), -1.0f, 16.0f), buf);

        drawSegmentedRow(L"Maximized & snapped", ControlId::CorMaxMode, kMaxCornerModeNames, 3,
                         std::clamp(static_cast<int>(cornersCfg_.roundMaximized), 0, 2));
        endGroup();

        drawHeading(L"DWM Controls");
        beginGroup(58.0f * 2.0f);
        drawActionRow(L"Attach / Reattach to dwm.exe",
                      L"Resolve uDWM.dll PDB symbols and inject ModernStartDwm.dll into dwm.exe",
                      dwmBusy_ ? L"Working..." : (dwmActive_ ? L"Reattach" : L"Attach DWM"),
                      ControlId::CorAttach, !dwmActive_);
        drawActionRow(L"Unload from dwm.exe",
                      L"Cleanly unhook uDWM.dll and immediately restore default Windows 11 corners",
                      L"Unload DWM", ControlId::CorUnload);
        endGroup();

        drawResetButton(L"Reset Window Corners defaults", ControlId::CorReset);
    } else {
        // --- TAB 6: SYSTEM ---
        drawHeading(L"Appearance");
        beginGroup(58.0f);
        drawSwitchRow(L"Acrylic background", L"Use translucent Acrylic glass behind the ModernStart settings window",
                      ControlId::SvcAppAcrylicBg, appAcrylicBg_);
        endGroup();

        drawHeading(L"Updates");
        beginGroup(58.0f);
        {
            const std::wstring updDesc = updateStatusText_.empty()
                ? (std::wstring(L"Current version ") + kVersionLabelWstr + L" · Check GitHub releases")
                : updateStatusText_;
            const wchar_t* updBtn = updateDownloading_ ? L"Downloading..."
                                  : (updateChecking_ ? L"Checking..."
                                  : (updateAvailable_ ? L"Install update" : L"Check updates"));
            drawActionRow(L"GitHub auto-updater", updDesc.c_str(), updBtn, ControlId::SvcCheckUpdate, updateAvailable_);
        }
        endGroup();

        drawHeading(L"Diagnostics");
        beginGroup(44.0f * 6.0f);
        drawInfoRow(L"Version", kVersionLabelWstr, true);
        drawInfoRow(L"Background service", svcRunning_ ? L"Running (high priority)" : L"Stopped", svcRunning_);
        std::wstring hookStr = L"Inactive";
        if (shellActive_) {
            if (hasDiag_) {
                wchar_t dbuf[128]{};
                swprintf_s(dbuf, L"Active (%dx%d, %.0f px, TAP %s)",
                           diag_.trayW, diag_.trayH, diag_.configHeightDip,
                           diag_.tapAttached ? L"attached" : L"waiting");
                hookStr = dbuf;
            } else {
                hookStr = L"Active inside explorer.exe";
            }
        }
        drawInfoRow(L"Explorer shell hook", hookStr, shellActive_);
        drawInfoRow(L"DWM corner hook", dwmActive_ ? L"Active inside dwm.exe" : L"Inactive", dwmActive_);
        drawInfoRow(L"Logon startup task", svcTaskInstalled_ ? L"Registered (ModernStartService)" : L"Not registered", svcTaskInstalled_);
        drawInfoRow(L"Installation", appInstalled_ ? L"Installed in LocalAppData" : L"Portable mode", appInstalled_);
        endGroup();

        drawHeading(L"Backup and restore");
        beginGroup(58.0f * 2.0f);
        drawActionRow(L"Export configuration", L"Save all Start menu, taskbar, and context menu settings to an .ini file",
                      L"Export .ini", ControlId::SvcExport);
        drawActionRow(L"Import configuration", L"Load settings from a previously exported ModernStart .ini file",
                      L"Import .ini", ControlId::SvcImport);
        endGroup();

        drawHeading(L"Service and shell controls");
        beginGroup(58.0f * 6.0f);
        drawActionRow(L"Install or repair app", L"Copy binaries to LocalAppData and register startup integration",
                      appInstalled_ ? L"Repair install" : L"Install app", ControlId::SvcInstall, true);
        drawActionRow(L"Reload Explorer hook", L"Unload and reattach ModernStartShell.dll without restarting Explorer",
                      L"Reload hook", ControlId::SvcReloadHook);
        drawActionRow(L"Restart background service", L"Restart the logon watchdog process that keeps Explorer attached",
                      L"Restart service", ControlId::SvcRestart);
        drawActionRow(L"Restart Windows Explorer", L"Safely unhook, restart explorer.exe, and reattach automatically",
                      L"Restart Explorer", ControlId::SvcRestartExplorer);
        drawActionRow(L"Restart ModernStart", L"Restart both the background service and this settings window",
                      L"Restart app", ControlId::SvcRestartApp);
        drawActionRow(L"Open installation folder", L"Browse installed binaries in File Explorer",
                      L"Open folder", ControlId::SvcOpenFolder);
        endGroup();

        drawHeading(L"Remove");
        beginGroup(58.0f);
        drawActionRow(L"Uninstall ModernStart", L"Stop service, unload Explorer hook, and remove installed files",
                      L"Uninstall", ControlId::SvcUninstall, false, true);
        endGroup();
    }

    const float totalContentH = (y + scrollYDip_ - contentSlideY_) - workTop + 24.0f;
    const float visibleH = std::max(1.0f, workBot - workTop);
    maxScrollYDip_ = std::max(0.0f, totalContentH - visibleH);
    scrollYDip_ = std::clamp(scrollYDip_, 0.0f, maxScrollYDip_);

    d2dCtx_->PopAxisAlignedClip();

    // Minimal scrollbar thumb when scrollable
    if (maxScrollYDip_ > 1.0f) {
        const float trackTop = workTop + 8.0f;
        const float trackH = std::max(24.0f, workBot - trackTop - 8.0f);
        const float thumbH = std::max(36.0f, trackH * (visibleH / (visibleH + maxScrollYDip_)));
        const float thumbY = trackTop + (scrollYDip_ / maxScrollYDip_) * (trackH - thumbH);
        br->SetColor(Rgba(pal.mutedR, pal.mutedG, pal.mutedB, 0.35f));
        d2dCtx_->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(W - 8.0f, thumbY, W - 4.0f, thumbY + thumbH), 2.0f, 2.0f), br.Get());
    }

    // 6. Floating confirmation toast pill (bottom-right, auto-dismissed; Explorer hook controls live in System tab)
    if (!statusBanner_.empty() && GetTickCount64() < toastExpireTick_) {
        const float toastH = 40.0f;
        const float toastW = std::clamp(static_cast<float>(statusBanner_.size()) * 7.5f + 48.0f, 180.0f, std::min(440.0f, W - 40.0f));
        const D2D1_RECT_F tr = D2D1::RectF(W - toastW - 20.0f, H - toastH - 18.0f, W - 20.0f, H - 18.0f);
        const D2D1_ROUNDED_RECT tRR = D2D1::RoundedRect(tr, 20.0f, 20.0f);
        br->SetColor(Rgba(pal.raisedR, pal.raisedG, pal.raisedB, 0.98f));
        d2dCtx_->FillRoundedRectangle(tRR, br.Get());
        br->SetColor(Rgba(pal.borderR, pal.borderG, pal.borderB, 1.0f));
        d2dCtx_->DrawRoundedRectangle(tRR, br.Get(), 1.0f);
        br->SetColor(Rgba(34, 197, 94, 1.0f));
        d2dCtx_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tr.left + 18.0f, (tr.top + tr.bottom) * 0.5f), 3.6f, 3.6f), br.Get());
        br->SetColor(Rgba(pal.textR, pal.textG, pal.textB, 0.98f));
        d2dCtx_->DrawTextW(statusBanner_.c_str(), static_cast<UINT32>(statusBanner_.size()), fmtSmall_.Get(),
                           D2D1::RectF(tr.left + 30.0f, tr.top, tr.right - 16.0f, tr.bottom), br.Get());
    }

    d2dCtx_->EndDraw();
    swapChain_->Present(0, 0);
}

bool AppWindow::HitTest(float dipX, float dipY, HitControl& outCtrl) const {
    for (auto it = controls_.rbegin(); it != controls_.rend(); ++it) {
        if (it->scrollable && (dipY < kTopChromeHDip || dipY > winHeightDip_ - kFooterHDip)) {
            continue;
        }
        if (PtInRectF(it->rect, dipX, dipY)) {
            outCtrl = *it;
            return true;
        }
    }
    return false;
}

void AppWindow::HandleControlAction(const HitControl& ctrl, float dipX, bool isDrag, bool isRelease) {
    bool saveMenu = false;
    bool saveTb = false;
    bool saveCtx = false;
    bool saveWdg = false;
    bool saveBar = false;
    bool savePositions = false;
    bool saveCorners = false;
    bool applyOs = false;

    const float sliderNorm = (ctrl.kind == ControlKind::Slider && ctrl.trackRect.right > ctrl.trackRect.left)
                                 ? std::clamp((dipX - ctrl.trackRect.left) / (ctrl.trackRect.right - ctrl.trackRect.left), 0.0f, 1.0f)
                                 : 0.0f;

    switch (ctrl.id) {
    case ControlId::NavWelcome:
    case ControlId::NavStartMenu:
    case ControlId::NavTaskbar:
    case ControlId::NavWidgets:
    case ControlId::NavContextMenu:
    case ControlId::NavCorners:
    case ControlId::NavAdvanced:
        if (!isDrag) SwitchTab(ctrl.subIdx);
        return;

    case ControlId::TitleMin:
        if (!isDrag) ShowWindow(hwnd_, SW_MINIMIZE);
        return;

    case ControlId::TitleMax:
        if (!isDrag) ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
        return;

    case ControlId::TitleClose:
        if (!isDrag) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        return;

    case ControlId::SidebarReload:
        if (!isDrag) {
            ShowToast(ServiceManager::ReloadShellDll()
                          ? L"Reloaded Explorer hook."
                          : L"Could not reload Explorer hook.");
            RefreshLiveStatus();
            Render();
        }
        return;

    // Presets (Floating & Professional)
    case ControlId::PresetFloatingPill:
        if (!isDrag) {
            menuCfg_.enabled = true;
            menuCfg_.backdrop = BackdropStyle::Acrylic;
            menuCfg_.theme = ThemePreset::Obsidian;
            menuCfg_.border = BorderStyle::Subtle;
            menuCfg_.tintOpacity = 0.44f;
            menuCfg_.position = MenuPosition::Bottom;
            menuCfg_.menuWidthDip = 520.0f;
            menuCfg_.pillHeightDip = 52.0f;
            menuCfg_.windowRadiusDip = 24.0f;
            menuCfg_.bottomGapDip = 27.0f;
            menuCfg_.maxResults = 8;
            menuCfg_.showPinnedStrip = true;
            menuCfg_.pinnedCount = 6;
            menuCfg_.showPinnedLabels = false;
            menuCfg_.showPinnedHoverBg = false;
            menuCfg_.searchFiles = true;

            tbCfg_.enabled = true;
            tbCfg_.heightDip = 40.0f;
            tbCfg_.iconScale = 0.90f;
            tbCfg_.syncWithMenu = true;
            tbCfg_.backdrop = BackdropStyle::Acrylic;
            tbCfg_.theme = ThemePreset::Obsidian;
            tbCfg_.border = BorderStyle::Subtle;
            tbCfg_.tintOpacity = 0.44f;
            tbCfg_.cornerRadiusDip = 24.0f;
            tbCfg_.widthPct = 74.0f;
            tbCfg_.sideMarginDip = 8.0f;
            tbCfg_.bottomMarginDip = 8.0f;
            tbCfg_.maxMode = TaskbarMaxMode::Flatten;
            tbCfg_.maxBackdrop = BackdropStyle::Acrylic;
            tbCfg_.maxOpacity = 0.72f;

            saveMenu = saveTb = true;
            ShowToast(L"Applied Floating preset.");
        }
        break;
    case ControlId::PresetWin11Glass:
        if (!isDrag) {
            menuCfg_.enabled = true;
            menuCfg_.backdrop = BackdropStyle::Acrylic;
            menuCfg_.theme = ThemePreset::Obsidian;
            menuCfg_.border = BorderStyle::Subtle;
            menuCfg_.tintOpacity = 0.44f;
            menuCfg_.position = MenuPosition::Bottom;
            menuCfg_.menuWidthDip = 640.0f;
            menuCfg_.pillHeightDip = 60.0f;
            menuCfg_.windowRadiusDip = 24.0f;
            menuCfg_.bottomGapDip = 27.0f;
            menuCfg_.maxResults = 8;
            menuCfg_.showPinnedStrip = true;
            menuCfg_.pinnedCount = 6;
            menuCfg_.showPinnedLabels = false;
            menuCfg_.showPinnedHoverBg = false;
            menuCfg_.searchFiles = true;

            tbCfg_.enabled = true;
            tbCfg_.heightDip = 38.0f;
            tbCfg_.iconScale = 0.90f;
            tbCfg_.syncWithMenu = false;
            tbCfg_.backdrop = BackdropStyle::Acrylic;
            tbCfg_.theme = ThemePreset::Charcoal;
            tbCfg_.border = BorderStyle::Subtle;
            tbCfg_.tintOpacity = 0.58f;
            tbCfg_.cornerRadiusDip = 0.0f;
            tbCfg_.widthPct = 100.0f;
            tbCfg_.sideMarginDip = 0.0f;
            tbCfg_.bottomMarginDip = 0.0f;
            tbCfg_.maxMode = TaskbarMaxMode::Restyle;
            tbCfg_.maxBackdrop = BackdropStyle::Acrylic;
            tbCfg_.maxOpacity = 0.78f;

            saveMenu = saveTb = true;
            ShowToast(L"Applied Professional preset.");
        }
        break;
    case ControlId::PresetSpotlight:
    case ControlId::PresetFrostedLight:
        break;
    case ControlId::QuickStartPos:
        if (!isDrag) {
            menuCfg_.position = (menuCfg_.position == MenuPosition::Top) ? MenuPosition::Bottom : MenuPosition::Top;
            saveMenu = true;
        }
        break;

    // Start Menu
    case ControlId::SmEnabled:
        if (!isDrag) {
            menuCfg_.enabled = !menuCfg_.enabled;
            saveMenu = true;
        }
        break;
    case ControlId::SmBackdrop:
        menuCfg_.backdrop = kBackdrops[std::clamp(ctrl.subIdx, 0, 3)];
        saveMenu = true;
        break;
    case ControlId::SmTheme:
        menuCfg_.theme = static_cast<ThemePreset>(std::clamp(ctrl.subIdx, 0, 4));
        saveMenu = true;
        break;
    case ControlId::SmAutoTheme:
        if (!isDrag) {
            menuCfg_.autoTheme = !menuCfg_.autoTheme;
            saveMenu = true;
        }
        break;
    case ControlId::SmBorder:
        menuCfg_.border = static_cast<BorderStyle>(std::clamp(ctrl.subIdx, 0, 3));
        saveMenu = true;
        break;
    case ControlId::SmPosition:
        menuCfg_.position = static_cast<MenuPosition>(std::clamp(ctrl.subIdx, 0, 2));
        saveMenu = true;
        break;
    case ControlId::SmOpacity:
        menuCfg_.tintOpacity = std::round(ValFromNorm(sliderNorm, 0.05f, 0.92f) * 100.0f) / 100.0f;
        saveMenu = true;
        break;
    case ControlId::SmWidth:
        menuCfg_.menuWidthDip = std::round(ValFromNorm(sliderNorm, 380.0f, 640.0f));
        saveMenu = true;
        break;
    case ControlId::SmPillHeight:
        menuCfg_.pillHeightDip = std::round(ValFromNorm(sliderNorm, 40.0f, 60.0f));
        saveMenu = true;
        break;
    case ControlId::SmRadius:
        menuCfg_.windowRadiusDip = std::round(ValFromNorm(sliderNorm, 0.0f, 24.0f));
        saveMenu = true;
        break;
    case ControlId::SmBottomGap:
        menuCfg_.bottomGapDip = std::round(ValFromNorm(sliderNorm, 0.0f, 32.0f));
        saveMenu = true;
        break;
    case ControlId::SmMaxResults:
        menuCfg_.maxResults = static_cast<int>(std::lround(ValFromNorm(sliderNorm, 4.0f, 10.0f)));
        saveMenu = true;
        break;
    case ControlId::SmPinnedCount:
        menuCfg_.pinnedCount = static_cast<int>(std::lround(ValFromNorm(sliderNorm, 3.0f, 8.0f)));
        saveMenu = true;
        break;
    case ControlId::SmPinnedStrip:
        if (!isDrag) { menuCfg_.showPinnedStrip = !menuCfg_.showPinnedStrip; saveMenu = true; }
        break;
    case ControlId::SmPinnedLabels:
        if (!isDrag) { menuCfg_.showPinnedLabels = !menuCfg_.showPinnedLabels; saveMenu = true; }
        break;
    case ControlId::SmPinnedHoverBg:
        if (!isDrag) { menuCfg_.showPinnedHoverBg = !menuCfg_.showPinnedHoverBg; saveMenu = true; }
        break;
    case ControlId::SmSearchFiles:
        if (!isDrag) { menuCfg_.searchFiles = !menuCfg_.searchFiles; saveMenu = true; }
        break;
    case ControlId::SmAppFilter:
        if (!isDrag) {
            appFilterFocused_ = true;
            Render();
        }
        return;
    case ControlId::SmAppFilterClear:
        if (!isDrag) {
            appFilterQuery_.clear();
            appFilterFocused_ = true;
            Render();
        }
        return;
    case ControlId::SmAppTogglePin:
        if (!isDrag) {
            ToggleInstalledAppPin(ctrl.subIdx);
        }
        return;
    case ControlId::SmAppMoveUp:
        if (!isDrag) {
            MoveInstalledAppPin(ctrl.subIdx, -1);
        }
        return;
    case ControlId::SmAppMoveDown:
        if (!isDrag) {
            MoveInstalledAppPin(ctrl.subIdx, 1);
        }
        return;
    case ControlId::SmAppSetIcon:
        if (!isDrag) {
            PickCustomIconForApp(ctrl.subIdx);
        }
        return;
    case ControlId::SmAppClearIcon:
        if (!isDrag) {
            ClearCustomIconForApp(ctrl.subIdx);
        }
        return;
    case ControlId::SmAppShowAll:
        if (!isDrag) {
            showAllApps_ = !showAllApps_;
            Render();
        }
        return;
    case ControlId::SmAppClearPins:
        if (!isDrag) {
            ClearAllPinnedApps();
        }
        return;
    case ControlId::SmReset:
        if (!isDrag) {
            menuCfg_ = MenuConfig::Defaults();
            saveMenu = true;
            ShowToast(L"Reset Start Menu defaults.");
        }
        break;

    // Taskbar
    case ControlId::TbEnabled:
        if (!isDrag) { tbCfg_.enabled = !tbCfg_.enabled; saveTb = true; }
        break;
    case ControlId::TbSyncMenu:
        if (!isDrag) { tbCfg_.syncWithMenu = !tbCfg_.syncWithMenu; saveTb = true; }
        break;
    case ControlId::TbScrollVolume:
        if (!isDrag) { tbCfg_.scrollVolume = !tbCfg_.scrollVolume; saveTb = true; }
        break;
    case ControlId::TbBackdrop:
        tbCfg_.syncWithMenu = false;
        tbCfg_.backdrop = kBackdrops[std::clamp(ctrl.subIdx, 0, 3)];
        saveTb = true;
        break;
    case ControlId::TbTheme:
        tbCfg_.syncWithMenu = false;
        tbCfg_.theme = static_cast<ThemePreset>(std::clamp(ctrl.subIdx, 0, 4));
        saveTb = true;
        break;
    case ControlId::TbBorder:
        tbCfg_.syncWithMenu = false;
        tbCfg_.border = static_cast<BorderStyle>(std::clamp(ctrl.subIdx, 0, 3));
        saveTb = true;
        break;
    case ControlId::TbOpacity:
        tbCfg_.syncWithMenu = false;
        tbCfg_.tintOpacity = std::round(ValFromNorm(sliderNorm, 0.0f, 0.96f) * 100.0f) / 100.0f;
        saveTb = true;
        break;
    case ControlId::TbWidth:
        tbCfg_.widthPct = std::round(ValFromNorm(sliderNorm, 30.0f, 100.0f));
        saveTb = true;
        break;
    case ControlId::TbHeight:
        tbCfg_.heightDip = std::round(ValFromNorm(sliderNorm, 32.0f, 64.0f));
        saveTb = true;
        break;
    case ControlId::TbIconScale:
        tbCfg_.iconScale = std::round(ValFromNorm(sliderNorm, 0.65f, 1.35f) * 100.0f) / 100.0f;
        saveTb = true;
        break;
    case ControlId::TbRadius:
        tbCfg_.syncWithMenu = false;
        tbCfg_.cornerRadiusDip = std::round(ValFromNorm(sliderNorm, 0.0f, 24.0f));
        saveTb = true;
        break;
    case ControlId::TbSideMargin:
        tbCfg_.sideMarginDip = std::round(ValFromNorm(sliderNorm, 0.0f, 48.0f));
        saveTb = true;
        break;
    case ControlId::TbBottomMargin:
        tbCfg_.bottomMarginDip = std::round(ValFromNorm(sliderNorm, 0.0f, 20.0f));
        saveTb = true;
        break;
    case ControlId::TbMaxMode:
        tbCfg_.maxMode = static_cast<TaskbarMaxMode>(std::clamp(ctrl.subIdx, 0, 2));
        saveTb = true;
        break;
    case ControlId::TbMaxBackdrop:
        tbCfg_.maxBackdrop = kBackdrops[std::clamp(ctrl.subIdx, 0, 3)];
        saveTb = true;
        break;
    case ControlId::TbMaxOpacity:
        tbCfg_.maxOpacity = std::round(ValFromNorm(sliderNorm, 0.0f, 0.96f) * 100.0f) / 100.0f;
        saveTb = true;
        break;
    case ControlId::TbAlign:
        tbCfg_.centerAlign = (ctrl.subIdx != 0);
        saveTb = true;
        applyOs = true;
        break;
    case ControlId::TbCombine:
        tbCfg_.combineMode = static_cast<TaskbarCombine>(std::clamp(ctrl.subIdx, 0, 2));
        saveTb = true;
        applyOs = true;
        break;
    case ControlId::TbSearchMode:
        tbCfg_.searchMode = std::clamp(ctrl.subIdx, 0, 2);
        saveTb = true;
        applyOs = true;
        break;
    case ControlId::TbTaskView:
        if (!isDrag) { tbCfg_.showTaskView = !tbCfg_.showTaskView; saveTb = true; applyOs = true; }
        break;
    case ControlId::TbWidgets:
        if (!isDrag) { tbCfg_.showWidgets = !tbCfg_.showWidgets; saveTb = true; applyOs = true; }
        break;
    case ControlId::TbClockSeconds:
        if (!isDrag) { tbCfg_.showClockSeconds = !tbCfg_.showClockSeconds; saveTb = true; applyOs = true; }
        break;
    case ControlId::TbAutoHide:
        if (!isDrag) { tbCfg_.autoHide = !tbCfg_.autoHide; saveTb = true; applyOs = true; }
        break;
    case ControlId::TbPreset:
        if (!isDrag) {
            tbCfg_.enabled = true;
            if (ctrl.subIdx == 0) {
                // Floating
                menuCfg_.backdrop = BackdropStyle::Acrylic;
                menuCfg_.theme = ThemePreset::Obsidian;
                menuCfg_.border = BorderStyle::Subtle;
                menuCfg_.tintOpacity = 0.44f;
                menuCfg_.position = MenuPosition::Bottom;
                menuCfg_.menuWidthDip = 520.0f;
                menuCfg_.pillHeightDip = 52.0f;
                menuCfg_.windowRadiusDip = 24.0f;
                menuCfg_.bottomGapDip = 27.0f;
                menuCfg_.maxResults = 8;
                menuCfg_.showPinnedStrip = true;
                menuCfg_.pinnedCount = 6;
                menuCfg_.showPinnedLabels = false;
                menuCfg_.showPinnedHoverBg = false;
                menuCfg_.searchFiles = true;

                tbCfg_.heightDip = 40.0f;
                tbCfg_.iconScale = 0.90f;
                tbCfg_.syncWithMenu = true;
                tbCfg_.backdrop = BackdropStyle::Acrylic;
                tbCfg_.theme = ThemePreset::Obsidian;
                tbCfg_.border = BorderStyle::Subtle;
                tbCfg_.tintOpacity = 0.44f;
                tbCfg_.cornerRadiusDip = 24.0f;
                tbCfg_.widthPct = 74.0f;
                tbCfg_.sideMarginDip = 8.0f;
                tbCfg_.bottomMarginDip = 8.0f;
                tbCfg_.maxMode = TaskbarMaxMode::Flatten;
                tbCfg_.maxBackdrop = BackdropStyle::Acrylic;
                tbCfg_.maxOpacity = 0.72f;
                saveMenu = saveTb = true;
                ShowToast(L"Applied Floating preset.");
            } else {
                // Professional
                menuCfg_.backdrop = BackdropStyle::Acrylic;
                menuCfg_.theme = ThemePreset::Obsidian;
                menuCfg_.border = BorderStyle::Subtle;
                menuCfg_.tintOpacity = 0.44f;
                menuCfg_.position = MenuPosition::Bottom;
                menuCfg_.menuWidthDip = 640.0f;
                menuCfg_.pillHeightDip = 60.0f;
                menuCfg_.windowRadiusDip = 24.0f;
                menuCfg_.bottomGapDip = 27.0f;
                menuCfg_.maxResults = 8;
                menuCfg_.showPinnedStrip = true;
                menuCfg_.pinnedCount = 6;
                menuCfg_.showPinnedLabels = false;
                menuCfg_.showPinnedHoverBg = false;
                menuCfg_.searchFiles = true;

                tbCfg_.heightDip = 38.0f;
                tbCfg_.iconScale = 0.90f;
                tbCfg_.syncWithMenu = false;
                tbCfg_.backdrop = BackdropStyle::Acrylic;
                tbCfg_.theme = ThemePreset::Charcoal;
                tbCfg_.border = BorderStyle::Subtle;
                tbCfg_.tintOpacity = 0.58f;
                tbCfg_.cornerRadiusDip = 0.0f;
                tbCfg_.widthPct = 100.0f;
                tbCfg_.sideMarginDip = 0.0f;
                tbCfg_.bottomMarginDip = 0.0f;
                tbCfg_.maxMode = TaskbarMaxMode::Restyle;
                tbCfg_.maxBackdrop = BackdropStyle::Acrylic;
                tbCfg_.maxOpacity = 0.78f;
                saveMenu = saveTb = true;
                ShowToast(L"Applied Professional preset.");
            }
        }
        break;
    case ControlId::TbReset:
        if (!isDrag) {
            tbCfg_ = TaskbarConfig::Defaults();
            tbCfg_.SyncSystemSettingsFromOS();
            saveTb = true;
            ShowToast(L"Reset Taskbar defaults.");
        }
        break;

    // Context Menu
    case ControlId::CtxEnabled:
        if (!isDrag) { ctxCfg_.enabled = !ctxCfg_.enabled; saveCtx = true; }
        break;
    case ControlId::CtxSyncMenu:
        if (!isDrag) { ctxCfg_.syncWithMenu = !ctxCfg_.syncWithMenu; saveCtx = true; }
        break;
    case ControlId::CtxBackdrop:
        ctxCfg_.syncWithMenu = false;
        ctxCfg_.backdrop = kCtxBackdrops[std::clamp(ctrl.subIdx, 0, 2)];
        saveCtx = true;
        break;
    case ControlId::CtxTheme:
        ctxCfg_.syncWithMenu = false;
        ctxCfg_.theme = static_cast<ThemePreset>(std::clamp(ctrl.subIdx, 0, 4));
        saveCtx = true;
        break;
    case ControlId::CtxBorder:
        ctxCfg_.syncWithMenu = false;
        ctxCfg_.border = static_cast<BorderStyle>(std::clamp(ctrl.subIdx, 0, 3));
        saveCtx = true;
        break;
    case ControlId::CtxOpacity:
        ctxCfg_.syncWithMenu = false;
        ctxCfg_.tintOpacity = std::round(ValFromNorm(sliderNorm, 0.05f, 0.92f) * 100.0f) / 100.0f;
        saveCtx = true;
        break;
    case ControlId::CtxCorners:
        ctxCfg_.syncWithMenu = false;
        ctxCfg_.cornerRadiusDip = (ctrl.subIdx == 0) ? 0.0f : ((ctrl.subIdx == 1) ? 4.0f : 10.0f);
        saveCtx = true;
        break;
    case ControlId::CtxDensity:
        ctxCfg_.density = std::clamp(ctrl.subIdx, 0, 2);
        saveCtx = true;
        break;
    case ControlId::CtxBoldText:
        if (!isDrag) { ctxCfg_.boldText = !ctxCfg_.boldText; saveCtx = true; }
        break;
    case ControlId::CtxAccentBar:
        if (!isDrag) { ctxCfg_.showAccentBar = !ctxCfg_.showAccentBar; saveCtx = true; }
        break;
    case ControlId::CtxHoverRadius:
        ctxCfg_.hoverRadiusDip = std::round(ValFromNorm(sliderNorm, 0.0f, 12.0f));
        saveCtx = true;
        break;
    case ControlId::CtxReset:
        if (!isDrag) {
            ctxCfg_ = ContextMenuConfig::Defaults();
            saveCtx = true;
            ShowToast(L"Reset Context Menu defaults.");
        }
        break;

    // Desktop Widgets
    case ControlId::WdgEnabled:
        if (!isDrag) { widgetCfg_.enabled = !widgetCfg_.enabled; saveWdg = true; }
        break;
    case ControlId::WdgSnapGrid:
        if (!isDrag) { widgetCfg_.snapToGrid = !widgetCfg_.snapToGrid; saveWdg = true; }
        break;
    case ControlId::WdgGridSize:
        widgetCfg_.gridSizeDip = std::round(ValFromNorm(sliderNorm, 8.0f, 64.0f));
        saveWdg = true;
        break;
    case ControlId::WdgSquircle:
        if (!isDrag) { widgetCfg_.squircle = !widgetCfg_.squircle; saveWdg = true; }
        break;
    case ControlId::WdgBarSelect:
        if (!isDrag) { SelectWidgetBar(ctrl.subIdx); }
        return;
    case ControlId::WdgBarAdd:
        if (!isDrag && widgetCfg_.appBarCount < 8) {
            const int newIdx = widgetCfg_.appBarCount;
            widgetCfg_.appBarCount += 1;
            AppBarConfig newBar = AppBarConfig::Defaults(newIdx);
            newBar.SaveToRegistry(newIdx, true);
            widgetCfg_.SaveToRegistry(false);
            SelectWidgetBar(newIdx);
            ServiceManager::SignalLiveConfigReload(false);
            ShowToast(L"Added App Bar " + std::to_wstring(newIdx + 1) + L".");
        }
        return;
    case ControlId::WdgBarRemove:
        if (!isDrag && widgetCfg_.appBarCount > 1 && selectedBarIdx_ > 0) {
            const int removedNum = selectedBarIdx_ + 1;
            AppBarConfig::RemoveBarAndShift(selectedBarIdx_, widgetCfg_.appBarCount);
            widgetCfg_.SaveToRegistry(false);
            SelectWidgetBar(std::min(selectedBarIdx_, widgetCfg_.appBarCount - 1));
            ServiceManager::SignalLiveConfigReload(false);
            ShowToast(L"Removed App Bar " + std::to_wstring(removedNum) + L".");
        }
        return;
    case ControlId::WdgAppsEnabled:
        if (!isDrag) { barCfg_.enabled = !barCfg_.enabled; saveBar = true; }
        break;
    case ControlId::WdgLayout:
        barCfg_.layout = static_cast<WidgetLayout>(std::clamp(ctrl.subIdx, 0, 2));
        saveBar = true;
        break;
    case ControlId::WdgGridCols:
        barCfg_.gridColumns = static_cast<int>(std::lround(ValFromNorm(sliderNorm, 2.0f, 6.0f)));
        saveBar = true;
        break;
    case ControlId::WdgSeparate:
        if (!isDrag) { barCfg_.separateMode = !barCfg_.separateMode; saveBar = true; }
        break;
    case ControlId::WdgIconSize:
        barCfg_.iconSizeDip = std::round(ValFromNorm(sliderNorm, 32.0f, 96.0f));
        saveBar = true;
        break;
    case ControlId::WdgIconSpacing:
        barCfg_.iconSpacingDip = std::round(ValFromNorm(sliderNorm, 8.0f, 72.0f));
        saveBar = true;
        break;
    case ControlId::WdgIconOpacity:
        barCfg_.iconOpacity = std::round(ValFromNorm(sliderNorm, 0.30f, 1.00f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgHoverScale:
        barCfg_.hoverScale = std::round(ValFromNorm(sliderNorm, 1.00f, 1.30f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgBackdropStyle:
        barCfg_.backdropStyle = static_cast<WidgetBackdropStyle>(std::clamp(ctrl.subIdx, 0, 2));
        saveBar = true;
        break;
    case ControlId::WdgBackdropOpacity:
        barCfg_.backdropOpacity = std::round(ValFromNorm(sliderNorm, 0.15f, 0.90f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgCornerRadius:
        barCfg_.cornerRadiusDip = std::round(ValFromNorm(sliderNorm, 0.0f, 32.0f));
        saveBar = true;
        break;
    case ControlId::WdgShowDividers:
        if (!isDrag) { barCfg_.showDividers = !barCfg_.showDividers; saveBar = true; }
        break;
    case ControlId::WdgShadowStyle:
        barCfg_.shadowStyle = static_cast<WidgetShadowStyle>(std::clamp(ctrl.subIdx, 0, 3));
        saveBar = true;
        break;
    case ControlId::WdgShadowOpacity:
        barCfg_.shadowOpacity = std::round(ValFromNorm(sliderNorm, 0.00f, 0.85f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgShadowSoftness:
        barCfg_.shadowSoftness = std::round(ValFromNorm(sliderNorm, 0.00f, 1.00f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgShadowOffsetY:
        barCfg_.shadowOffsetY = std::round(ValFromNorm(sliderNorm, 0.0f, 24.0f));
        saveBar = true;
        break;
    case ControlId::WdgShadowWidth:
        barCfg_.shadowWidth = std::round(ValFromNorm(sliderNorm, 0.40f, 1.40f) * 100.0f) / 100.0f;
        saveBar = true;
        break;
    case ControlId::WdgShowLabels:
        if (!isDrag) { barCfg_.showLabels = !barCfg_.showLabels; saveBar = true; }
        break;
    case ControlId::WdgLabelSize:
        barCfg_.labelSizeDip = std::round(ValFromNorm(sliderNorm, 10.0f, 16.0f));
        saveBar = true;
        break;
    case ControlId::WdgLockPos:
        if (!isDrag) { barCfg_.lockPosition = !barCfg_.lockPosition; saveBar = true; }
        break;
    case ControlId::WdgCenterPos:
        if (!isDrag) {
            if (barCfg_.separateMode) {
                AppBarConfig::ClearDetachedPositions(selectedBarIdx_);
                ServiceManager::SignalLiveConfigReload(false);
                ShowToast(L"Reset detached icon positions.");
            } else {
                const AppBarConfig def = AppBarConfig::Defaults(selectedBarIdx_);
                barCfg_.posXPct = def.posXPct;
                barCfg_.posYPct = def.posYPct;
                AppBarConfig::SavePositionToRegistry(selectedBarIdx_, barCfg_.posXPct, barCfg_.posYPct);
                ServiceManager::SignalLiveConfigReload(false);
                ShowToast(L"Centered App Bar " + std::to_wstring(selectedBarIdx_ + 1) + L".");
            }
            Render();
        }
        return;
    case ControlId::WdgAppFilter:
        if (!isDrag) { appFilterFocused_ = true; Render(); }
        return;
    case ControlId::WdgAppFilterClear:
        if (!isDrag) { appFilterQuery_.clear(); appFilterFocused_ = true; Render(); }
        return;
    case ControlId::WdgAppToggle:
        if (!isDrag) ToggleWidgetApp(ctrl.subIdx);
        return;
    case ControlId::WdgAppMoveUp:
        if (!isDrag) MoveWidgetApp(ctrl.subIdx, -1);
        return;
    case ControlId::WdgAppMoveDown:
        if (!isDrag) MoveWidgetApp(ctrl.subIdx, +1);
        return;
    case ControlId::WdgAppShowAll:
        if (!isDrag) { showAllApps_ = !showAllApps_; Render(); }
        return;
    case ControlId::WdgAppClear:
        if (!isDrag) ClearAllWidgetApps();
        return;
    case ControlId::WdgClockEnabled:
        if (!isDrag) { widgetCfg_.clockWidgetEnabled = !widgetCfg_.clockWidgetEnabled; saveWdg = true; }
        break;
    case ControlId::WdgClockFont:
        widgetCfg_.clockFontStyle = std::clamp(ctrl.subIdx, 0, 2);
        saveWdg = true;
        break;
    case ControlId::WdgClockScale:
        widgetCfg_.clockScale = std::round(ValFromNorm(sliderNorm, 0.60f, 1.60f) * 100.0f) / 100.0f;
        saveWdg = true;
        break;
    case ControlId::WdgClock24Hour:
        if (!isDrag) { widgetCfg_.clock24Hour = !widgetCfg_.clock24Hour; saveWdg = true; }
        break;
    case ControlId::WdgClockSeconds:
        if (!isDrag) { widgetCfg_.clockShowSeconds = !widgetCfg_.clockShowSeconds; saveWdg = true; }
        break;
    case ControlId::WdgClockGreeting:
        if (!isDrag) { widgetCfg_.clockShowGreeting = !widgetCfg_.clockShowGreeting; saveWdg = true; }
        break;
    case ControlId::WdgClockDate:
        if (!isDrag) { widgetCfg_.clockShowDate = !widgetCfg_.clockShowDate; saveWdg = true; }
        break;
    case ControlId::WdgClockShowBg:
        if (!isDrag) { widgetCfg_.clockShowBg = !widgetCfg_.clockShowBg; saveWdg = true; }
        break;
    case ControlId::WdgClockCenter:
        if (!isDrag) {
            widgetCfg_.clockPosXPct = 0.50f;
            widgetCfg_.clockPosYPct = 0.48f;
            WidgetConfig::SaveClockPositionToRegistry(widgetCfg_.clockPosXPct, widgetCfg_.clockPosYPct);
            ServiceManager::SignalLiveConfigReload(false);
            ShowToast(L"Centered clock widget.");
            Render();
        }
        return;
    case ControlId::WdgSysMonEnabled:
        if (!isDrag) { widgetCfg_.sysMonEnabled = !widgetCfg_.sysMonEnabled; saveWdg = true; }
        break;
    case ControlId::WdgSysMonScale:
        widgetCfg_.sysMonScale = std::round(ValFromNorm(sliderNorm, 0.70f, 1.50f) * 100.0f) / 100.0f;
        saveWdg = true;
        break;
    case ControlId::WdgSysMonCpu:
        if (!isDrag) { widgetCfg_.sysMonShowCpu = !widgetCfg_.sysMonShowCpu; saveWdg = true; }
        break;
    case ControlId::WdgSysMonRam:
        if (!isDrag) { widgetCfg_.sysMonShowRam = !widgetCfg_.sysMonShowRam; saveWdg = true; }
        break;
    case ControlId::WdgSysMonBattery:
        if (!isDrag) { widgetCfg_.sysMonShowBattery = !widgetCfg_.sysMonShowBattery; saveWdg = true; }
        break;
    case ControlId::WdgSysMonShowBg:
        if (!isDrag) { widgetCfg_.sysMonShowBg = !widgetCfg_.sysMonShowBg; saveWdg = true; }
        break;
    case ControlId::WdgSysMonResetPos:
        if (!isDrag) {
            widgetCfg_.sysMonPosXPct = 0.88f;
            widgetCfg_.sysMonPosYPct = 0.14f;
            WidgetConfig::SaveSysMonPositionToRegistry(widgetCfg_.sysMonPosXPct, widgetCfg_.sysMonPosYPct);
            ServiceManager::SignalLiveConfigReload(false);
            ShowToast(L"Reset system monitor position.");
            Render();
        }
        return;
    case ControlId::WdgReset:
        if (!isDrag) {
            widgetCfg_ = WidgetConfig::Defaults();
            barCfg_ = AppBarConfig::Defaults(selectedBarIdx_);
            AppBarConfig::ClearDetachedPositions(selectedBarIdx_);
            saveWdg = true;
            saveBar = true;
            savePositions = true;
            ShowToast(L"Reset Widget defaults.");
        }
        break;

    // Window Corners (dwm.exe) Controls
    case ControlId::CorEnabled:
        if (!isDrag) {
            cornersCfg_.enabled = !cornersCfg_.enabled;
            cornersCfg_.SaveToRegistry();
            StartAnimTimer();
            if (cornersCfg_.enabled) {
                if (DwmCornerManager::IsDwmHookActive()) {
                    DwmCornerManager::SyncConfigAndNotify(cornersCfg_);
                    ShowToast(L"Window corner radius enabled.");
                } else {
                    StartDwmAction(true);
                }
            } else {
                DwmCornerManager::SyncConfigAndNotify(cornersCfg_);
                if (DwmCornerManager::IsDwmHookActive()) {
                    StartDwmAction(false);
                } else {
                    ShowToast(L"Window corner radius disabled.");
                }
            }
            Render();
        }
        return;
    case ControlId::CorPreset:
        if (!isDrag) {
            if (ctrl.subIdx == 0) { cornersCfg_.radiusPx = 0; cornersCfg_.smallRadiusPx = 0; }
            else if (ctrl.subIdx == 1) { cornersCfg_.radiusPx = 6; cornersCfg_.smallRadiusPx = 4; }
            else if (ctrl.subIdx == 2) { cornersCfg_.radiusPx = 12; cornersCfg_.smallRadiusPx = 6; }
            else if (ctrl.subIdx == 3) { cornersCfg_.radiusPx = 20; cornersCfg_.smallRadiusPx = 10; }
            saveCorners = true;
            ShowToast(L"Applied window corner preset.");
        }
        break;
    case ControlId::CorRadius:
        cornersCfg_.radiusPx = static_cast<int>(std::lround(ValFromNorm(sliderNorm, 0.0f, 32.0f)));
        saveCorners = true;
        break;
    case ControlId::CorSmallRadius:
        cornersCfg_.smallRadiusPx = static_cast<int>(std::lround(ValFromNorm(sliderNorm, -1.0f, 20.0f)));
        saveCorners = true;
        break;
    case ControlId::CorTooltipRadius:
        cornersCfg_.tooltipRadiusPx = static_cast<int>(std::lround(ValFromNorm(sliderNorm, -1.0f, 16.0f)));
        saveCorners = true;
        break;
    case ControlId::CorMaxMode:
        if (!isDrag) {
            cornersCfg_.roundMaximized = static_cast<MaximizedCornerMode>(std::clamp(ctrl.subIdx, 0, 2));
            saveCorners = true;
        }
        break;
    case ControlId::CorAttach:
        if (!isDrag) {
            cornersCfg_.enabled = true;
            cornersCfg_.SaveToRegistry();
            StartDwmAction(true);
        }
        return;
    case ControlId::CorUnload:
        if (!isDrag) {
            cornersCfg_.enabled = false;
            cornersCfg_.SaveToRegistry();
            DwmCornerManager::SyncConfigAndNotify(cornersCfg_);
            StartDwmAction(false);
        }
        return;
    case ControlId::CorReset:
        if (!isDrag) {
            const bool wasEnabled = cornersCfg_.enabled;
            cornersCfg_ = WindowCornersConfig::Defaults();
            cornersCfg_.enabled = wasEnabled;
            saveCorners = true;
            ShowToast(L"Reset Window Corners defaults.");
        }
        break;

    // System Controls
    case ControlId::SvcAppAcrylicBg:
        if (!isDrag) {
            appAcrylicBg_ = !appAcrylicBg_;
            SaveAppPrefs();
            ApplyWindowAttributes();
            StartAnimTimer();
            Render();
        }
        return;
    case ControlId::SvcCheckUpdate:
        if (!isDrag) {
            if (updateAvailable_) {
                StartUpdateDownload();
            } else {
                StartUpdateCheck(true);
            }
        }
        return;
    case ControlId::SvcExport:
        if (!isDrag) ExportSettingsToIni();
        return;
    case ControlId::SvcImport:
        if (!isDrag) ImportSettingsFromIni();
        return;
    case ControlId::SvcInstall:
        if (!isDrag) {
            std::wstring msg;
            ServiceManager::InstallApp(&msg);
            ShowToast(msg);
            RefreshLiveStatus(true);
            Render();
        }
        return;
    case ControlId::SvcRestartApp:
        if (!isDrag) {
            if (ServiceManager::RestartWholeApp(activeTab_)) {
                PostMessageW(hwnd_, WM_CLOSE, 0, 0);
            } else {
                ShowToast(L"Failed to restart ModernStart.");
                RefreshLiveStatus();
                Render();
            }
        }
        return;
    case ControlId::SvcRestartExplorer:
        if (!isDrag) {
            std::wstring msg;
            ServiceManager::RestartExplorer(&msg);
            ShowToast(msg);
            RefreshLiveStatus();
            Render();
        }
        return;
    case ControlId::SvcRestart:
        if (!isDrag) {
            ServiceManager::StopBackgroundService();
            ShowToast(ServiceManager::StartBackgroundService()
                          ? L"Restarted background service."
                          : L"Failed to start background service.");
            RefreshLiveStatus();
            Render();
        }
        return;
    case ControlId::SvcReloadHook:
        if (!isDrag) {
            ShowToast(ServiceManager::ReloadShellDll()
                          ? L"Reloaded Explorer hook."
                          : L"Failed to reload Explorer hook.");
            RefreshLiveStatus();
            Render();
        }
        return;
    case ControlId::SvcOpenFolder:
        if (!isDrag) {
            const std::wstring dir = ServiceManager::IsInstalled() ? ServiceManager::GetInstallDir() : ServiceManager::GetExeDir();
            ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    case ControlId::SvcUninstall:
        if (!isDrag) {
            std::wstring msg;
            ServiceManager::UninstallApp(&msg);
            ShowToast(msg);
            RefreshLiveStatus(true);
            Render();
        }
        return;
    default:
        return;
    }

    if (saveMenu || saveTb || saveCtx || saveWdg || saveBar || saveCorners) {
        CommitChanges(saveMenu, saveTb, saveCtx, applyOs, !isDrag || isRelease, saveWdg, saveBar, savePositions, saveCorners);
        Render();
    }
}

LRESULT CALLBACK AppWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<AppWindow*>(cs->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->HandleMessage(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT AppWindow::HandleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
            if (IsZoomed(hwnd)) {
                auto* ncp = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
                const int frameX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, static_cast<UINT>(dpi_)) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, static_cast<UINT>(dpi_));
                const int frameY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, static_cast<UINT>(dpi_)) +
                                   GetSystemMetricsForDpi(SM_CXPADDEDBORDER, static_cast<UINT>(dpi_));
                ncp->rgrc[0].left += frameX;
                ncp->rgrc[0].right -= frameX;
                ncp->rgrc[0].top += frameY;
                ncp->rgrc[0].bottom -= frameY;
            }
            return 0;
        }
        break;

    case WM_GETMINMAXINFO: {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
        mmi->ptMinTrackSize.x = ToPx(kMinWinWidthDip);
        mmi->ptMinTrackSize.y = ToPx(kMinWinHeightDip);
        return 0;
    }

    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &pt);
        const float dipX = ToDip(pt.x);
        const float dipY = ToDip(pt.y);

        if (!IsZoomed(hwnd)) {
            const bool left = (dipX < kResizeBorderDip);
            const bool right = (dipX > winWidthDip_ - kResizeBorderDip);
            const bool top = (dipY < kResizeBorderDip);
            const bool bottom = (dipY > winHeightDip_ - kResizeBorderDip);
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
        }

        if (dipY <= kTitleDragHDip) {
            HitControl hit{};
            if (HitTest(dipX, dipY, hit)) {
                return HTCLIENT;
            }
            return HTCAPTION;
        }
        return HTCLIENT;
    }

    case WM_NCMOUSEMOVE:
        if (hoveredId_ != ControlId::None) {
            hoveredId_ = ControlId::None;
            hoveredSubIdx_ = -1;
            Render();
        }
        break;

    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            const int wPx = LOWORD(lParam);
            const int hPx = HIWORD(lParam);
            if (wPx > 0 && hPx > 0) {
                navIndInitialized_ = false;
                ResizeSurface(wPx, hPx);
                Render();
            }
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        Render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_APP_SWITCH_TAB:
        SwitchTab(static_cast<int>(wParam));
        return 0;

    case WM_APP_UPDATE_CHECK_DONE: {
        ServiceManager::UpdateCheckResult res;
        {
            std::lock_guard<std::mutex> lock(updateMutex_);
            res = std::move(pendingUpdateResult_);
        }
        updateChecking_ = false;
        if (res.success) {
            updateAvailable_ = res.updateAvailable;
            updateLatestVer_ = res.latestVersion;
            updateDownloadUrl_ = res.downloadUrl;
            if (res.updateAvailable) {
                updateStatusText_ = L"Update available: " + res.latestVersion + L" (installed " + kVersionLabelWstr + L")";
                ShowToast(L"Update available: " + res.latestVersion);
            } else {
                updateStatusText_ = L"Up to date (" + std::wstring(kVersionLabelWstr) + L")";
                if (updateUserInitiated_) {
                    ShowToast(L"ModernStart is up to date.");
                }
            }
        } else {
            updateAvailable_ = false;
            updateStatusText_ = res.errorMessage.empty() ? L"Could not check GitHub releases." : res.errorMessage;
            if (updateUserInitiated_) {
                ShowToast(updateStatusText_);
            }
        }
        Render();
        return 0;
    }

    case WM_APP_UPDATE_DL_DONE: {
        bool ok = false;
        std::wstring err;
        {
            std::lock_guard<std::mutex> lock(updateMutex_);
            ok = pendingDownloadOk_;
            err = std::move(pendingDownloadErr_);
        }
        updateDownloading_ = false;
        if (ok) {
            updateStatusText_ = L"Launching installer for " + updateLatestVer_ + L"...";
            Render();
            PostMessageW(hwnd_, WM_CLOSE, 0, 0);
        } else {
            updateStatusText_ = err.empty() ? L"Failed to download update." : err;
            ShowToast(updateStatusText_);
            Render();
        }
        return 0;
    }

    case WM_APP_DWM_ACTION_DONE: {
        bool ok = false;
        bool wasInject = false;
        std::wstring dwmMsg;
        {
            std::lock_guard<std::mutex> lock(dwmMutex_);
            ok = pendingDwmOk_;
            wasInject = pendingDwmInject_;
            dwmMsg = std::move(pendingDwmMsg_);
        }
        dwmBusy_ = false;
        dwmStatusMsg_.clear();
        if (wasInject && !ok) {
            cornersCfg_.enabled = false;
            cornersCfg_.SaveToRegistry();
            StartAnimTimer();
        }
        RefreshLiveStatus();
        ShowToast(dwmMsg);
        Render();
        return 0;
    }

    case WM_TIMER:
        if (wParam == kAnimTimerId) {
            StepAnimations();
        } else if (wParam == kStatusTimerId) {
            if (!statusBanner_.empty() && GetTickCount64() >= toastExpireTick_) {
                statusBanner_.clear();
            }
            RefreshLiveStatus();
            Render();
        }
        return 0;

    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        if (dpi_ <= 0) dpi_ = 96;
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InitSurface();
        ApplyWindowAttributes();
        Render();
        return 0;
    }

    case WM_CHAR:
        if ((activeTab_ == 1 || activeTab_ == 3) && appFilterFocused_) {
            const wchar_t ch = static_cast<wchar_t>(wParam);
            if (ch == L'\b') {
                if (!appFilterQuery_.empty()) {
                    appFilterQuery_.pop_back();
                    Render();
                }
            } else if (ch >= 32 && ch != 127 && appFilterQuery_.size() < 48) {
                appFilterQuery_.push_back(ch);
                Render();
            }
            return 0;
        }
        break;

    case WM_KEYDOWN: {
        const bool ctrlDown = ((GetKeyState(VK_CONTROL) & 0x8000) != 0);
        if ((activeTab_ == 1 || activeTab_ == 3) && appFilterFocused_) {
            if (wParam == VK_ESCAPE) {
                appFilterQuery_.clear();
                appFilterFocused_ = false;
                Render();
                return 0;
            }
            if (wParam == VK_DELETE) {
                if (!appFilterQuery_.empty()) {
                    appFilterQuery_.pop_back();
                    Render();
                }
                return 0;
            }
        }
        if (ctrlDown && wParam >= '1' && wParam <= '6') {
            SwitchTab(static_cast<int>(wParam - '1'));
            return 0;
        }
        if (wParam == VK_F5) {
            RefreshLiveStatus(true);
            tbCfg_.SyncSystemSettingsFromOS();
            if (activeTab_ == 1 || activeTab_ == 3) LoadInstalledApps(true);
            ShowToast(L"Refreshed shell status.");
            Render();
            return 0;
        }
        if (wParam == VK_NEXT || wParam == VK_PRIOR || wParam == VK_HOME || wParam == VK_END) {
            float nextScroll = scrollYDip_;
            if (wParam == VK_NEXT) nextScroll += 220.0f;
            else if (wParam == VK_PRIOR) nextScroll -= 220.0f;
            else if (wParam == VK_HOME) nextScroll = 0.0f;
            else if (wParam == VK_END) nextScroll = maxScrollYDip_;
            nextScroll = std::clamp(nextScroll, 0.0f, maxScrollYDip_);
            if (std::abs(nextScroll - scrollYDip_) > 0.1f) {
                scrollYDip_ = nextScroll;
                Render();
            }
            return 0;
        }
        break;
    }

    case WM_MOUSEWHEEL: {
        const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
        const float nextScroll = std::clamp(scrollYDip_ - (static_cast<float>(delta) / 120.0f) * 48.0f, 0.0f, maxScrollYDip_);
        if (std::abs(nextScroll - scrollYDip_) > 0.1f) {
            scrollYDip_ = nextScroll;
            Render();
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        const float dipX = ToDip(GET_X_LPARAM(lParam));
        const float dipY = ToDip(GET_Y_LPARAM(lParam));
        if (draggingSlider_ != ControlId::None) {
            HitControl c{};
            c.id = draggingSlider_;
            c.kind = ControlKind::Slider;
            c.trackRect = draggingTrack_;
            HandleControlAction(c, dipX, true, false);
            return 0;
        }
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);

        HitControl hit{};
        ControlId nextId = ControlId::None;
        int nextSub = -1;
        if (HitTest(dipX, dipY, hit)) {
            nextId = hit.id;
            nextSub = hit.subIdx;
        }
        if (nextId != hoveredId_ || nextSub != hoveredSubIdx_) {
            hoveredId_ = nextId;
            hoveredSubIdx_ = nextSub;
            Render();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        if (hoveredId_ != ControlId::None) {
            hoveredId_ = ControlId::None;
            hoveredSubIdx_ = -1;
            Render();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        const float dipX = ToDip(GET_X_LPARAM(lParam));
        const float dipY = ToDip(GET_Y_LPARAM(lParam));
        HitControl hit{};
        if (HitTest(dipX, dipY, hit)) {
            if (hit.id != ControlId::SmAppFilter && hit.id != ControlId::SmAppFilterClear &&
                hit.id != ControlId::WdgAppFilter && hit.id != ControlId::WdgAppFilterClear && appFilterFocused_) {
                appFilterFocused_ = false;
            }
            if (hit.kind == ControlKind::Slider) {
                draggingSlider_ = hit.id;
                draggingTrack_ = hit.trackRect;
                SetCapture(hwnd);
                HandleControlAction(hit, dipX, true, false);
            } else {
                HandleControlAction(hit, dipX, false, true);
            }
            return 0;
        }
        if (appFilterFocused_) {
            appFilterFocused_ = false;
            Render();
        }
        return 0;
    }

    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
        if (draggingSlider_ != ControlId::None) {
            const bool isMenu = (draggingSlider_ >= ControlId::SmOpacity && draggingSlider_ <= ControlId::SmPinnedCount);
            const bool isCtx = (draggingSlider_ == ControlId::CtxOpacity || draggingSlider_ == ControlId::CtxHoverRadius);
            const bool isWdgGlobal = (draggingSlider_ == ControlId::WdgGridSize ||
                                      draggingSlider_ == ControlId::WdgClockScale ||
                                      draggingSlider_ == ControlId::WdgSysMonScale);
            const bool isWdgBar = (!isWdgGlobal && draggingSlider_ >= ControlId::WdgEnabled && draggingSlider_ <= ControlId::WdgReset);
            const bool isCorners = (draggingSlider_ >= ControlId::CorEnabled && draggingSlider_ <= ControlId::CorReset);
            const bool isTb = (!isMenu && !isCtx && !isWdgGlobal && !isWdgBar && !isCorners);
            draggingSlider_ = ControlId::None;
            if (msg == WM_LBUTTONUP) ReleaseCapture();
            CommitChanges(isMenu, isTb, isCtx, false, true, isWdgGlobal, isWdgBar, false, isCorners);
            Render();
        }
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace nsm
