#include "common/Config.h"

#include <shellapi.h>

#include <algorithm>
#include <cmath>

namespace nsm {

namespace {

constexpr wchar_t kConfigSubkey[] = L"Software\\ModernStart\\Config";
constexpr wchar_t kLegacyConfigSubkey[] = L"Software\\NewStartMenu\\Config";
constexpr wchar_t kTaskbarConfigSubkey[] = L"Software\\ModernStart\\TaskbarConfig";
constexpr wchar_t kLegacyTaskbarConfigSubkey[] = L"Software\\NewStartMenu\\TaskbarConfig";
constexpr wchar_t kContextMenuConfigSubkey[] = L"Software\\ModernStart\\ContextMenuConfig";
constexpr wchar_t kWidgetConfigSubkey[] = L"Software\\ModernStart\\Widgets";
constexpr wchar_t kWidgetItemPosSubkey[] = L"Software\\ModernStart\\Widgets\\ItemPositions";
constexpr wchar_t kWindowCornersConfigSubkey[] = L"Software\\ModernStart\\WindowCornersConfig";
constexpr wchar_t kExplorerAdvSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
constexpr wchar_t kSearchSubkey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Search";

DWORD QueryDwordOr(HKEY hKey, const wchar_t* name, DWORD fallback, bool* found = nullptr) {
    DWORD val = 0;
    DWORD size = sizeof(val);
    if (RegQueryValueExW(hKey, name, nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &size) == ERROR_SUCCESS) {
        if (found) *found = true;
        return val;
    }
    if (found) *found = false;
    return fallback;
}

void WriteDword(HKEY hKey, const wchar_t* name, DWORD val) {
    RegSetValueExW(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
}

BackdropStyle ClampTaskbarBackdrop(BackdropStyle style) {
    if (static_cast<uint32_t>(style) > static_cast<uint32_t>(BackdropStyle::Clear)) {
        return BackdropStyle::Acrylic;
    }
    return style;
}

} // namespace

void MenuConfig::Clamp() {
    if (static_cast<uint32_t>(backdrop) > static_cast<uint32_t>(BackdropStyle::Solid)) {
        backdrop = BackdropStyle::Acrylic;
    }
    if (static_cast<uint32_t>(theme) > static_cast<uint32_t>(ThemePreset::Light)) {
        theme = ThemePreset::Charcoal;
    }
    if (static_cast<uint32_t>(border) > static_cast<uint32_t>(BorderStyle::None)) {
        border = BorderStyle::Subtle;
    }
    if (static_cast<uint32_t>(position) > static_cast<uint32_t>(MenuPosition::Center)) {
        position = MenuPosition::Bottom;
    }

    tintOpacity = std::clamp(tintOpacity, 0.05f, 0.92f);
    menuWidthDip = std::clamp(menuWidthDip, 380.0f, 640.0f);
    pillHeightDip = std::clamp(pillHeightDip, 40.0f, 60.0f);
    windowRadiusDip = std::clamp(windowRadiusDip, 0.0f, 24.0f);
    bottomGapDip = std::clamp(bottomGapDip, 0.0f, 32.0f);
    maxResults = std::clamp(maxResults, 4, 10);
    pinnedCount = std::clamp(pinnedCount, 3, 8);
}

bool MenuConfig::LoadFromRegistry() {
    HKEY hKey = nullptr;
    bool migratedFromLegacy = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
            Clamp();
            return false;
        }
        migratedFromLegacy = true;
    }

    enabled = (QueryDwordOr(hKey, L"Enabled", enabled ? 1 : 0) != 0);
    backdrop = static_cast<BackdropStyle>(QueryDwordOr(hKey, L"Backdrop", static_cast<DWORD>(backdrop)));
    theme = static_cast<ThemePreset>(QueryDwordOr(hKey, L"Theme", static_cast<DWORD>(theme)));
    border = static_cast<BorderStyle>(QueryDwordOr(hKey, L"Border", static_cast<DWORD>(border)));
    position = static_cast<MenuPosition>(QueryDwordOr(hKey, L"Position", static_cast<DWORD>(position)));

    bool hasWinRadius = false;
    DWORD radiusVal = QueryDwordOr(hKey, L"WindowRadiusDip", 10, &hasWinRadius);
    if (!hasWinRadius) {
        bool hasLegacyCorner = false;
        const DWORD legacyCorner = QueryDwordOr(hKey, L"WindowCorners", 0, &hasLegacyCorner);
        if (hasLegacyCorner) {
            radiusVal = (legacyCorner == 2) ? 0 : (legacyCorner == 1 ? 4 : 10);
        }
    }
    windowRadiusDip = static_cast<float>(radiusVal);

    tintOpacity = static_cast<float>(QueryDwordOr(hKey, L"TintOpacityPct", 44)) / 100.0f;
    menuWidthDip = static_cast<float>(QueryDwordOr(hKey, L"MenuWidthDip", 468));
    pillHeightDip = static_cast<float>(QueryDwordOr(hKey, L"PillHeightDip", 48));
    bottomGapDip = static_cast<float>(QueryDwordOr(hKey, L"BottomGapDip", 12));
    maxResults = static_cast<int>(QueryDwordOr(hKey, L"MaxResults", 7));
    pinnedCount = static_cast<int>(QueryDwordOr(hKey, L"PinnedCount", 6));
    showPinnedStrip = (QueryDwordOr(hKey, L"ShowPinnedStrip", showPinnedStrip ? 1 : 0) != 0);
    showPinnedLabels = (QueryDwordOr(hKey, L"ShowPinnedLabels", showPinnedLabels ? 1 : 0) != 0);
    showPinnedHoverBg = (QueryDwordOr(hKey, L"ShowPinnedHoverBg", showPinnedHoverBg ? 1 : 0) != 0);
    searchFiles = (QueryDwordOr(hKey, L"SearchFiles", searchFiles ? 1 : 0) != 0);
    autoTheme = (QueryDwordOr(hKey, L"AutoTheme", autoTheme ? 1 : 0) != 0);

    RegCloseKey(hKey);
    Clamp();
    if (migratedFromLegacy) {
        SaveToRegistry();
    }
    return true;
}

bool MenuConfig::SaveToRegistry() const {
    MenuConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"Enabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"Backdrop", static_cast<DWORD>(copy.backdrop));
    WriteDword(hKey, L"Theme", static_cast<DWORD>(copy.theme));
    WriteDword(hKey, L"Border", static_cast<DWORD>(copy.border));
    WriteDword(hKey, L"Position", static_cast<DWORD>(copy.position));

    WriteDword(hKey, L"TintOpacityPct", static_cast<DWORD>(std::lround(copy.tintOpacity * 100.0f)));
    WriteDword(hKey, L"MenuWidthDip", static_cast<DWORD>(std::lround(copy.menuWidthDip)));
    WriteDword(hKey, L"PillHeightDip", static_cast<DWORD>(std::lround(copy.pillHeightDip)));
    WriteDword(hKey, L"WindowRadiusDip", static_cast<DWORD>(std::lround(copy.windowRadiusDip)));
    WriteDword(hKey, L"BottomGapDip", static_cast<DWORD>(std::lround(copy.bottomGapDip)));
    WriteDword(hKey, L"MaxResults", static_cast<DWORD>(copy.maxResults));
    WriteDword(hKey, L"PinnedCount", static_cast<DWORD>(copy.pinnedCount));
    WriteDword(hKey, L"ShowPinnedStrip", copy.showPinnedStrip ? 1UL : 0UL);
    WriteDword(hKey, L"ShowPinnedLabels", copy.showPinnedLabels ? 1UL : 0UL);
    WriteDword(hKey, L"ShowPinnedHoverBg", copy.showPinnedHoverBg ? 1UL : 0UL);
    WriteDword(hKey, L"SearchFiles", copy.searchFiles ? 1UL : 0UL);
    WriteDword(hKey, L"AutoTheme", copy.autoTheme ? 1UL : 0UL);

    RegCloseKey(hKey);
    return true;
}

bool MenuConfig::IsWindowsLightTheme() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    bool isLight = false;
    bool hasSys = false;
    const DWORD sysVal = QueryDwordOr(hKey, L"SystemUsesLightTheme", 0, &hasSys);
    if (hasSys) {
        isLight = (sysVal != 0);
    } else {
        const DWORD appVal = QueryDwordOr(hKey, L"AppsUseLightTheme", 0, nullptr);
        isLight = (appVal != 0);
    }
    RegCloseKey(hKey);
    return isLight;
}

ThemePreset MenuConfig::ResolveAutoTheme(ThemePreset darkTheme, bool autoTheme) {
    if (!autoTheme) return darkTheme;
    if (IsWindowsLightTheme()) return ThemePreset::Light;
    return (darkTheme == ThemePreset::Light) ? ThemePreset::Obsidian : darkTheme;
}

void TaskbarConfig::Clamp() {
    backdrop = ClampTaskbarBackdrop(backdrop);
    maxBackdrop = ClampTaskbarBackdrop(maxBackdrop);

    if (static_cast<uint32_t>(theme) > static_cast<uint32_t>(ThemePreset::Light)) {
        theme = ThemePreset::Charcoal;
    }
    if (static_cast<uint32_t>(border) > static_cast<uint32_t>(BorderStyle::None)) {
        border = BorderStyle::Subtle;
    }
    if (static_cast<uint32_t>(maxMode) > static_cast<uint32_t>(TaskbarMaxMode::Flatten)) {
        maxMode = TaskbarMaxMode::Flatten;
    }
    if (static_cast<uint32_t>(combineMode) > static_cast<uint32_t>(TaskbarCombine::Never)) {
        combineMode = TaskbarCombine::Always;
    }

    tintOpacity = std::clamp(tintOpacity, 0.0f, 0.96f);
    maxOpacity = std::clamp(maxOpacity, 0.0f, 0.96f);
    cornerRadiusDip = std::clamp(cornerRadiusDip, 0.0f, 24.0f);
    heightDip = std::clamp(heightDip, 32.0f, 64.0f);
    iconScale = std::clamp(iconScale, 0.65f, 1.35f);
    widthPct = std::clamp(widthPct, 30.0f, 100.0f);
    sideMarginDip = std::clamp(sideMarginDip, 0.0f, 48.0f);
    bottomMarginDip = std::clamp(bottomMarginDip, 0.0f, 20.0f);
    searchMode = std::clamp(searchMode, 0, 2);
}

void TaskbarConfig::SyncSystemSettingsFromOS() {
    HKEY hAdv = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kExplorerAdvSubkey, 0, KEY_READ, &hAdv) == ERROR_SUCCESS) {
        centerAlign = (QueryDwordOr(hAdv, L"TaskbarAl", centerAlign ? 1 : 0) != 0);

        bool hasSmall = false;
        const DWORD smallIcons = QueryDwordOr(hAdv, L"TaskbarSmallIcons", 0, &hasSmall);
        if (hasSmall) {
            compactIcons = (smallIcons != 0);
        } else {
            const DWORD si = QueryDwordOr(hAdv, L"TaskbarSi", 1);
            compactIcons = (si == 0);
        }

        showTaskView = (QueryDwordOr(hAdv, L"ShowTaskViewButton", showTaskView ? 1 : 0) != 0);
        showWidgets = (QueryDwordOr(hAdv, L"TaskbarDa", showWidgets ? 1 : 0) != 0);
        showClockSeconds = (QueryDwordOr(hAdv, L"ShowSecondsInSystemClock", showClockSeconds ? 1 : 0) != 0);
        combineMode = static_cast<TaskbarCombine>(QueryDwordOr(hAdv, L"TaskbarGlomLevel", static_cast<DWORD>(combineMode)));
        RegCloseKey(hAdv);
    }

    HKEY hSearch = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSearchSubkey, 0, KEY_READ, &hSearch) == ERROR_SUCCESS) {
        searchMode = static_cast<int>(QueryDwordOr(hSearch, L"SearchboxTaskbarMode", static_cast<DWORD>(searchMode)));
        RegCloseKey(hSearch);
    }

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    const UINT_PTR state = SHAppBarMessage(ABM_GETSTATE, &abd);
    autoHide = ((state & ABS_AUTOHIDE) != 0);

    Clamp();
}

void TaskbarConfig::ApplySystemSettingsToOS() const {
    TaskbarConfig copy = *this;
    copy.Clamp();

    HKEY hAdv = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kExplorerAdvSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hAdv, nullptr) == ERROR_SUCCESS) {
        WriteDword(hAdv, L"TaskbarAl", copy.centerAlign ? 1UL : 0UL);
        WriteDword(hAdv, L"TaskbarSmallIcons", copy.compactIcons ? 1UL : 0UL);
        WriteDword(hAdv, L"TaskbarSi", copy.compactIcons ? 0UL : 1UL);
        WriteDword(hAdv, L"ShowTaskViewButton", copy.showTaskView ? 1UL : 0UL);
        WriteDword(hAdv, L"TaskbarDa", copy.showWidgets ? 1UL : 0UL);
        WriteDword(hAdv, L"ShowSecondsInSystemClock", copy.showClockSeconds ? 1UL : 0UL);
        WriteDword(hAdv, L"TaskbarGlomLevel", static_cast<DWORD>(copy.combineMode));
        WriteDword(hAdv, L"MMTaskbarGlomLevel", static_cast<DWORD>(copy.combineMode));
        RegCloseKey(hAdv);
    }

    HKEY hSearch = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kSearchSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hSearch, nullptr) == ERROR_SUCCESS) {
        WriteDword(hSearch, L"SearchboxTaskbarMode", static_cast<DWORD>(copy.searchMode));
        RegCloseKey(hSearch);
    }

    APPBARDATA abd{};
    abd.cbSize = sizeof(abd);
    const bool curAutoHide = ((SHAppBarMessage(ABM_GETSTATE, &abd) & ABS_AUTOHIDE) != 0);
    if (curAutoHide != copy.autoHide) {
        APPBARDATA setAbd{};
        setAbd.cbSize = sizeof(setAbd);
        setAbd.lParam = copy.autoHide ? ABS_AUTOHIDE : 0;
        SHAppBarMessage(ABM_SETSTATE, &setAbd);
    }

    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"TraySettings"));
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"SearchboxTaskbarMode"));
    SendNotifyMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced"));
}

bool TaskbarConfig::LoadFromRegistry() {
    SyncSystemSettingsFromOS();
    heightDip = compactIcons ? 40.0f : 48.0f;

    HKEY hKey = nullptr;
    bool migratedFromLegacy = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kTaskbarConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyTaskbarConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
            Clamp();
            return false;
        }
        migratedFromLegacy = true;
    }

    enabled = (QueryDwordOr(hKey, L"Enabled", enabled ? 1 : 0) != 0);
    syncWithMenu = (QueryDwordOr(hKey, L"SyncWithMenu", syncWithMenu ? 1 : 0) != 0);
    backdrop = static_cast<BackdropStyle>(QueryDwordOr(hKey, L"Backdrop", static_cast<DWORD>(backdrop)));
    theme = static_cast<ThemePreset>(QueryDwordOr(hKey, L"Theme", static_cast<DWORD>(theme)));
    border = static_cast<BorderStyle>(QueryDwordOr(hKey, L"Border", static_cast<DWORD>(border)));
    tintOpacity = static_cast<float>(QueryDwordOr(hKey, L"TintOpacityPct", 40)) / 100.0f;
    cornerRadiusDip = static_cast<float>(QueryDwordOr(hKey, L"CornerRadiusDip", 10));
    heightDip = static_cast<float>(QueryDwordOr(hKey, L"HeightDip", compactIcons ? 40UL : 48UL));
    iconScale = static_cast<float>(QueryDwordOr(hKey, L"IconScalePct", 100)) / 100.0f;
    widthPct = static_cast<float>(QueryDwordOr(hKey, L"WidthPct", 100));
    sideMarginDip = static_cast<float>(QueryDwordOr(hKey, L"SideMarginDip", 8));
    bottomMarginDip = static_cast<float>(QueryDwordOr(hKey, L"BottomMarginDip", 6));

    maxMode = static_cast<TaskbarMaxMode>(QueryDwordOr(hKey, L"MaxMode", static_cast<DWORD>(maxMode)));
    maxBackdrop = static_cast<BackdropStyle>(QueryDwordOr(hKey, L"MaxBackdrop", static_cast<DWORD>(maxBackdrop)));
    maxOpacity = static_cast<float>(QueryDwordOr(hKey, L"MaxOpacityPct", 72)) / 100.0f;
    scrollVolume = (QueryDwordOr(hKey, L"ScrollVolume", scrollVolume ? 1 : 0) != 0);

    RegCloseKey(hKey);
    Clamp();
    if (migratedFromLegacy) {
        SaveToRegistry();
    }
    return true;
}

bool TaskbarConfig::SaveToRegistry() const {
    TaskbarConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kTaskbarConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"Enabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"SyncWithMenu", copy.syncWithMenu ? 1UL : 0UL);
    WriteDword(hKey, L"Backdrop", static_cast<DWORD>(copy.backdrop));
    WriteDword(hKey, L"Theme", static_cast<DWORD>(copy.theme));
    WriteDword(hKey, L"Border", static_cast<DWORD>(copy.border));
    WriteDword(hKey, L"TintOpacityPct", static_cast<DWORD>(std::lround(copy.tintOpacity * 100.0f)));
    WriteDword(hKey, L"CornerRadiusDip", static_cast<DWORD>(std::lround(copy.cornerRadiusDip)));
    WriteDword(hKey, L"HeightDip", static_cast<DWORD>(std::lround(copy.heightDip)));
    WriteDword(hKey, L"IconScalePct", static_cast<DWORD>(std::lround(copy.iconScale * 100.0f)));
    WriteDword(hKey, L"WidthPct", static_cast<DWORD>(std::lround(copy.widthPct)));
    WriteDword(hKey, L"SideMarginDip", static_cast<DWORD>(std::lround(copy.sideMarginDip)));
    WriteDword(hKey, L"BottomMarginDip", static_cast<DWORD>(std::lround(copy.bottomMarginDip)));
    WriteDword(hKey, L"MaxMode", static_cast<DWORD>(copy.maxMode));
    WriteDword(hKey, L"MaxBackdrop", static_cast<DWORD>(copy.maxBackdrop));
    WriteDword(hKey, L"MaxOpacityPct", static_cast<DWORD>(std::lround(copy.maxOpacity * 100.0f)));
    WriteDword(hKey, L"ScrollVolume", copy.scrollVolume ? 1UL : 0UL);

    RegCloseKey(hKey);
    return true;
}

void ContextMenuConfig::Clamp() {
    backdrop = ClampTaskbarBackdrop(backdrop);
    if (static_cast<uint32_t>(theme) > static_cast<uint32_t>(ThemePreset::Light)) {
        theme = ThemePreset::Charcoal;
    }
    if (static_cast<uint32_t>(border) > static_cast<uint32_t>(BorderStyle::None)) {
        border = BorderStyle::Subtle;
    }
    tintOpacity = std::clamp(tintOpacity, 0.05f, 0.92f);
    cornerRadiusDip = std::clamp(cornerRadiusDip, 0.0f, 16.0f);
    hoverRadiusDip = std::clamp(hoverRadiusDip, 0.0f, 12.0f);
    density = std::clamp(density, 0, 2);
}

bool ContextMenuConfig::LoadFromRegistry() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kContextMenuConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        Clamp();
        return false;
    }

    enabled = (QueryDwordOr(hKey, L"Enabled", enabled ? 1 : 0) != 0);
    syncWithMenu = (QueryDwordOr(hKey, L"SyncWithMenu", syncWithMenu ? 1 : 0) != 0);
    backdrop = static_cast<BackdropStyle>(QueryDwordOr(hKey, L"Backdrop", static_cast<DWORD>(backdrop)));
    theme = static_cast<ThemePreset>(QueryDwordOr(hKey, L"Theme", static_cast<DWORD>(theme)));
    border = static_cast<BorderStyle>(QueryDwordOr(hKey, L"Border", static_cast<DWORD>(border)));
    tintOpacity = static_cast<float>(QueryDwordOr(hKey, L"TintOpacityPct", 48)) / 100.0f;
    cornerRadiusDip = static_cast<float>(QueryDwordOr(hKey, L"CornerRadiusDip", 10));
    boldText = (QueryDwordOr(hKey, L"BoldText", boldText ? 1 : 0) != 0);
    showAccentBar = (QueryDwordOr(hKey, L"ShowAccentBar", showAccentBar ? 1 : 0) != 0);
    hoverRadiusDip = static_cast<float>(QueryDwordOr(hKey, L"HoverRadiusDip", 6));
    density = static_cast<int>(QueryDwordOr(hKey, L"Density", 1));

    RegCloseKey(hKey);
    Clamp();
    return true;
}

bool ContextMenuConfig::SaveToRegistry() const {
    ContextMenuConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kContextMenuConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"Enabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"SyncWithMenu", copy.syncWithMenu ? 1UL : 0UL);
    WriteDword(hKey, L"Backdrop", static_cast<DWORD>(copy.backdrop));
    WriteDword(hKey, L"Theme", static_cast<DWORD>(copy.theme));
    WriteDword(hKey, L"Border", static_cast<DWORD>(copy.border));
    WriteDword(hKey, L"TintOpacityPct", static_cast<DWORD>(std::lround(copy.tintOpacity * 100.0f)));
    WriteDword(hKey, L"CornerRadiusDip", static_cast<DWORD>(std::lround(copy.cornerRadiusDip)));
    WriteDword(hKey, L"BoldText", copy.boldText ? 1UL : 0UL);
    WriteDword(hKey, L"ShowAccentBar", copy.showAccentBar ? 1UL : 0UL);
    WriteDword(hKey, L"HoverRadiusDip", static_cast<DWORD>(std::lround(copy.hoverRadiusDip)));
    WriteDword(hKey, L"Density", static_cast<DWORD>(copy.density));

    RegCloseKey(hKey);
    return true;
}

namespace {

std::wstring BarConfigSubkeyPath(int barIdx) {
    if (barIdx <= 0) return kWidgetConfigSubkey;
    return std::wstring(kWidgetConfigSubkey) + L"\\Bar_" + std::to_wstring(barIdx);
}

void CopyRegistryValueTree(HKEY hSrc, HKEY hDst) {
    DWORD idx = 0;
    wchar_t name[512]{};
    DWORD nameLen = 512;
    DWORD type = 0;
    BYTE data[1024]{};
    DWORD dataLen = sizeof(data);
    while (RegEnumValueW(hSrc, idx++, name, &nameLen, nullptr, &type, data, &dataLen) == ERROR_SUCCESS) {
        RegSetValueExW(hDst, name, 0, type, data, dataLen);
        nameLen = 512;
        dataLen = sizeof(data);
    }
}

void MoveRegistryKey(const std::wstring& srcSubkey, const std::wstring& dstSubkey) {
    RegDeleteTreeW(HKEY_CURRENT_USER, dstSubkey.c_str());
    HKEY hSrc = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, srcSubkey.c_str(), 0, KEY_READ, &hSrc) != ERROR_SUCCESS) {
        return;
    }
    HKEY hDst = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, dstSubkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hDst, nullptr) == ERROR_SUCCESS) {
        CopyRegistryValueTree(hSrc, hDst);
        RegCloseKey(hDst);
    }
    RegCloseKey(hSrc);
    RegDeleteTreeW(HKEY_CURRENT_USER, srcSubkey.c_str());
}

} // namespace

AppBarConfig AppBarConfig::Defaults(int barIdx) {
    AppBarConfig cfg{};
    if (barIdx > 0) {
        cfg.posYPct = std::clamp(0.14f + static_cast<float>(barIdx % 4) * 0.14f, 0.04f, 0.85f);
    }
    return cfg;
}

std::wstring AppBarConfig::AppsSubkeyName(int barIdx) {
    if (barIdx <= 0) return L"WidgetApps";
    return L"WidgetApps_" + std::to_wstring(barIdx);
}

std::wstring AppBarConfig::DetachedPosSubkeyPath(int barIdx) {
    if (barIdx <= 0) return kWidgetItemPosSubkey;
    return std::wstring(kWidgetConfigSubkey) + L"\\ItemPositions_" + std::to_wstring(barIdx);
}

void AppBarConfig::Clamp() {
    if (static_cast<uint32_t>(layout) > static_cast<uint32_t>(WidgetLayout::Grid)) {
        layout = WidgetLayout::Horizontal;
    }
    gridColumns = std::clamp(gridColumns, 2, 6);
    iconSizeDip = std::clamp(iconSizeDip, 32.0f, 96.0f);
    iconSpacingDip = std::clamp(iconSpacingDip, 8.0f, 72.0f);
    iconOpacity = std::clamp(iconOpacity, 0.30f, 1.00f);
    hoverScale = std::clamp(hoverScale, 1.00f, 1.30f);
    if (static_cast<uint32_t>(backdropStyle) > static_cast<uint32_t>(WidgetBackdropStyle::Tiles)) {
        backdropStyle = WidgetBackdropStyle::None;
    }
    backdropOpacity = std::clamp(backdropOpacity, 0.15f, 0.90f);
    cornerRadiusDip = std::clamp(cornerRadiusDip, 0.0f, 32.0f);
    if (static_cast<uint32_t>(shadowStyle) > static_cast<uint32_t>(WidgetShadowStyle::Both)) {
        shadowStyle = WidgetShadowStyle::Ground;
    }
    shadowOpacity = std::clamp(shadowOpacity, 0.00f, 0.85f);
    shadowSoftness = std::clamp(shadowSoftness, 0.00f, 1.00f);
    shadowOffsetY = std::clamp(shadowOffsetY, 0.0f, 24.0f);
    shadowWidth = std::clamp(shadowWidth, 0.40f, 1.40f);
    labelSizeDip = std::clamp(labelSizeDip, 10.0f, 16.0f);
    posXPct = std::clamp(posXPct, 0.05f, 0.95f);
    posYPct = std::clamp(posYPct, 0.04f, 0.92f);
}

bool AppBarConfig::LoadFromRegistry(int barIdx) {
    if (barIdx > 0) {
        posYPct = Defaults(barIdx).posYPct;
    }
    HKEY hKey = nullptr;
    const std::wstring subkey = BarConfigSubkeyPath(barIdx);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        Clamp();
        return false;
    }

    enabled = (QueryDwordOr(hKey, L"AppsEnabled", enabled ? 1 : 0) != 0);
    layout = static_cast<WidgetLayout>(QueryDwordOr(hKey, L"Layout", static_cast<DWORD>(layout)));
    gridColumns = static_cast<int>(QueryDwordOr(hKey, L"GridColumns", static_cast<DWORD>(gridColumns)));
    separateMode = (QueryDwordOr(hKey, L"SeparateMode", separateMode ? 1 : 0) != 0);
    iconSizeDip = static_cast<float>(QueryDwordOr(hKey, L"IconSizeDip", 56));
    iconSpacingDip = static_cast<float>(QueryDwordOr(hKey, L"IconSpacingDip", 28));
    iconOpacity = static_cast<float>(QueryDwordOr(hKey, L"IconOpacityPct", 100)) / 100.0f;
    hoverScale = static_cast<float>(QueryDwordOr(hKey, L"HoverScalePct", 112)) / 100.0f;

    bool hasBackdrop = false;
    const DWORD rawBackdrop = QueryDwordOr(hKey, L"BackdropStyle", static_cast<DWORD>(backdropStyle), &hasBackdrop);
    if (hasBackdrop) {
        backdropStyle = static_cast<WidgetBackdropStyle>(rawBackdrop);
    } else {
        const DWORD legacyShowBg = QueryDwordOr(hKey, L"ShowBackground", 0);
        backdropStyle = (legacyShowBg != 0) ? WidgetBackdropStyle::Pill : WidgetBackdropStyle::None;
    }

    backdropOpacity = static_cast<float>(QueryDwordOr(hKey, L"BackdropOpacityPct", 58)) / 100.0f;
    cornerRadiusDip = static_cast<float>(QueryDwordOr(hKey, L"CornerRadiusDip", 20));
    showDividers = (QueryDwordOr(hKey, L"ShowDividers", showDividers ? 1 : 0) != 0);
    shadowStyle = static_cast<WidgetShadowStyle>(QueryDwordOr(hKey, L"ShadowStyle", static_cast<DWORD>(shadowStyle)));
    shadowOpacity = static_cast<float>(QueryDwordOr(hKey, L"ShadowOpacityPct", 34)) / 100.0f;
    shadowSoftness = static_cast<float>(QueryDwordOr(hKey, L"ShadowSoftnessPct", 68)) / 100.0f;
    shadowOffsetY = static_cast<float>(QueryDwordOr(hKey, L"ShadowOffsetYDip", 4));
    shadowWidth = static_cast<float>(QueryDwordOr(hKey, L"ShadowWidthPct", 78)) / 100.0f;
    showLabels = (QueryDwordOr(hKey, L"ShowLabels", showLabels ? 1 : 0) != 0);
    labelSizeDip = static_cast<float>(QueryDwordOr(hKey, L"LabelSizeDip", 12));
    lockPosition = (QueryDwordOr(hKey, L"LockPosition", lockPosition ? 1 : 0) != 0);
    posXPct = static_cast<float>(QueryDwordOr(hKey, L"PosXPct1000", static_cast<DWORD>(std::lround(posXPct * 1000.0f)))) / 1000.0f;
    posYPct = static_cast<float>(QueryDwordOr(hKey, L"PosYPct1000", static_cast<DWORD>(std::lround(posYPct * 1000.0f)))) / 1000.0f;

    RegCloseKey(hKey);
    Clamp();
    return true;
}

bool AppBarConfig::SaveToRegistry(int barIdx, bool savePosition) const {
    AppBarConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    const std::wstring subkey = BarConfigSubkeyPath(barIdx);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"AppsEnabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"Layout", static_cast<DWORD>(copy.layout));
    WriteDword(hKey, L"GridColumns", static_cast<DWORD>(copy.gridColumns));
    WriteDword(hKey, L"SeparateMode", copy.separateMode ? 1UL : 0UL);
    WriteDword(hKey, L"IconSizeDip", static_cast<DWORD>(std::lround(copy.iconSizeDip)));
    WriteDword(hKey, L"IconSpacingDip", static_cast<DWORD>(std::lround(copy.iconSpacingDip)));
    WriteDword(hKey, L"IconOpacityPct", static_cast<DWORD>(std::lround(copy.iconOpacity * 100.0f)));
    WriteDword(hKey, L"HoverScalePct", static_cast<DWORD>(std::lround(copy.hoverScale * 100.0f)));
    WriteDword(hKey, L"BackdropStyle", static_cast<DWORD>(copy.backdropStyle));
    WriteDword(hKey, L"ShowBackground", (copy.backdropStyle != WidgetBackdropStyle::None) ? 1UL : 0UL);
    WriteDword(hKey, L"BackdropOpacityPct", static_cast<DWORD>(std::lround(copy.backdropOpacity * 100.0f)));
    WriteDword(hKey, L"CornerRadiusDip", static_cast<DWORD>(std::lround(copy.cornerRadiusDip)));
    WriteDword(hKey, L"ShowDividers", copy.showDividers ? 1UL : 0UL);
    WriteDword(hKey, L"ShadowStyle", static_cast<DWORD>(copy.shadowStyle));
    WriteDword(hKey, L"ShadowOpacityPct", static_cast<DWORD>(std::lround(copy.shadowOpacity * 100.0f)));
    WriteDword(hKey, L"ShadowSoftnessPct", static_cast<DWORD>(std::lround(copy.shadowSoftness * 100.0f)));
    WriteDword(hKey, L"ShadowOffsetYDip", static_cast<DWORD>(std::lround(copy.shadowOffsetY)));
    WriteDword(hKey, L"ShadowWidthPct", static_cast<DWORD>(std::lround(copy.shadowWidth * 100.0f)));
    WriteDword(hKey, L"ShowLabels", copy.showLabels ? 1UL : 0UL);
    WriteDword(hKey, L"LabelSizeDip", static_cast<DWORD>(std::lround(copy.labelSizeDip)));
    WriteDword(hKey, L"LockPosition", copy.lockPosition ? 1UL : 0UL);

    bool hasX = false, hasY = false;
    if (!savePosition) {
        QueryDwordOr(hKey, L"PosXPct1000", 500, &hasX);
        QueryDwordOr(hKey, L"PosYPct1000", 140, &hasY);
    }
    if (savePosition || !hasX) {
        WriteDword(hKey, L"PosXPct1000", static_cast<DWORD>(std::lround(copy.posXPct * 1000.0f)));
    }
    if (savePosition || !hasY) {
        WriteDword(hKey, L"PosYPct1000", static_cast<DWORD>(std::lround(copy.posYPct * 1000.0f)));
    }

    RegCloseKey(hKey);
    return true;
}

void AppBarConfig::SavePositionToRegistry(int barIdx, float xPct, float yPct) {
    HKEY hKey = nullptr;
    const std::wstring subkey = BarConfigSubkeyPath(barIdx);
    if (RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        WriteDword(hKey, L"PosXPct1000", static_cast<DWORD>(std::lround(std::clamp(xPct, 0.05f, 0.95f) * 1000.0f)));
        WriteDword(hKey, L"PosYPct1000", static_cast<DWORD>(std::lround(std::clamp(yPct, 0.04f, 0.92f) * 1000.0f)));
        RegCloseKey(hKey);
    }
}

void AppBarConfig::ClearDetachedPositions(int barIdx) {
    RegDeleteTreeW(HKEY_CURRENT_USER, DetachedPosSubkeyPath(barIdx).c_str());
}

void AppBarConfig::RemoveBarAndShift(int barIdx, int& inOutBarCount) {
    if (inOutBarCount <= 1 || barIdx < 1 || barIdx >= inOutBarCount) return;

    const std::wstring baseApps = L"Software\\ModernStart\\";
    RegDeleteTreeW(HKEY_CURRENT_USER, BarConfigSubkeyPath(barIdx).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, (baseApps + AppsSubkeyName(barIdx)).c_str());
    RegDeleteTreeW(HKEY_CURRENT_USER, DetachedPosSubkeyPath(barIdx).c_str());

    for (int j = barIdx + 1; j < inOutBarCount; ++j) {
        MoveRegistryKey(BarConfigSubkeyPath(j), BarConfigSubkeyPath(j - 1));
        MoveRegistryKey(baseApps + AppsSubkeyName(j), baseApps + AppsSubkeyName(j - 1));
        MoveRegistryKey(DetachedPosSubkeyPath(j), DetachedPosSubkeyPath(j - 1));
    }
    inOutBarCount = std::max(1, inOutBarCount - 1);
}

void WidgetConfig::Clamp() {
    appBarCount = std::clamp(appBarCount, 1, 8);
    gridSizeDip = std::clamp(gridSizeDip, 8.0f, 64.0f);
    clockFontStyle = std::clamp(clockFontStyle, 0, 2);
    clockScale = std::clamp(clockScale, 0.60f, 1.60f);
    clockPosXPct = std::clamp(clockPosXPct, 0.05f, 0.95f);
    clockPosYPct = std::clamp(clockPosYPct, 0.04f, 0.92f);

    sysMonScale = std::clamp(sysMonScale, 0.70f, 1.50f);
    sysMonPosXPct = std::clamp(sysMonPosXPct, 0.05f, 0.95f);
    sysMonPosYPct = std::clamp(sysMonPosYPct, 0.04f, 0.92f);
}

bool WidgetConfig::LoadFromRegistry() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kWidgetConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        Clamp();
        return false;
    }

    enabled = (QueryDwordOr(hKey, L"Enabled", enabled ? 1 : 0) != 0);
    appBarCount = static_cast<int>(QueryDwordOr(hKey, L"BarCount", static_cast<DWORD>(appBarCount)));
    lockPosition = (QueryDwordOr(hKey, L"LockPosition", lockPosition ? 1 : 0) != 0);
    snapToGrid = (QueryDwordOr(hKey, L"SnapToGrid", snapToGrid ? 1 : 0) != 0);
    gridSizeDip = static_cast<float>(QueryDwordOr(hKey, L"GridSizeDip", 16));
    squircle = (QueryDwordOr(hKey, L"Squircle", squircle ? 1 : 0) != 0);

    clockWidgetEnabled = (QueryDwordOr(hKey, L"ClockEnabled", clockWidgetEnabled ? 1 : 0) != 0);
    clock24Hour = (QueryDwordOr(hKey, L"Clock24Hour", clock24Hour ? 1 : 0) != 0);
    clockShowSeconds = (QueryDwordOr(hKey, L"ClockShowSeconds", clockShowSeconds ? 1 : 0) != 0);
    clockShowGreeting = (QueryDwordOr(hKey, L"ClockShowGreeting", clockShowGreeting ? 1 : 0) != 0);
    clockShowDate = (QueryDwordOr(hKey, L"ClockShowDate", clockShowDate ? 1 : 0) != 0);
    clockFontStyle = static_cast<int>(QueryDwordOr(hKey, L"ClockFontStyle", static_cast<DWORD>(clockFontStyle)));
    clockScale = static_cast<float>(QueryDwordOr(hKey, L"ClockScalePct", 100)) / 100.0f;
    clockShowBg = (QueryDwordOr(hKey, L"ClockShowBg", clockShowBg ? 1 : 0) != 0);
    clockPosXPct = static_cast<float>(QueryDwordOr(hKey, L"ClockPosXPct1000", 500)) / 1000.0f;
    clockPosYPct = static_cast<float>(QueryDwordOr(hKey, L"ClockPosYPct1000", 480)) / 1000.0f;

    sysMonEnabled = (QueryDwordOr(hKey, L"SysMonEnabled", sysMonEnabled ? 1 : 0) != 0);
    sysMonShowCpu = (QueryDwordOr(hKey, L"SysMonShowCpu", sysMonShowCpu ? 1 : 0) != 0);
    sysMonShowRam = (QueryDwordOr(hKey, L"SysMonShowRam", sysMonShowRam ? 1 : 0) != 0);
    sysMonShowBattery = (QueryDwordOr(hKey, L"SysMonShowBattery", sysMonShowBattery ? 1 : 0) != 0);
    sysMonScale = static_cast<float>(QueryDwordOr(hKey, L"SysMonScalePct", 100)) / 100.0f;
    sysMonShowBg = (QueryDwordOr(hKey, L"SysMonShowBg", sysMonShowBg ? 1 : 0) != 0);
    sysMonPosXPct = static_cast<float>(QueryDwordOr(hKey, L"SysMonPosXPct1000", 880)) / 1000.0f;
    sysMonPosYPct = static_cast<float>(QueryDwordOr(hKey, L"SysMonPosYPct1000", 140)) / 1000.0f;

    RegCloseKey(hKey);
    Clamp();
    return true;
}

bool WidgetConfig::SaveToRegistry(bool savePositions) const {
    WidgetConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kWidgetConfigSubkey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"Enabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"BarCount", static_cast<DWORD>(copy.appBarCount));
    WriteDword(hKey, L"SnapToGrid", copy.snapToGrid ? 1UL : 0UL);
    WriteDword(hKey, L"GridSizeDip", static_cast<DWORD>(std::lround(copy.gridSizeDip)));
    WriteDword(hKey, L"Squircle", copy.squircle ? 1UL : 0UL);

    WriteDword(hKey, L"ClockEnabled", copy.clockWidgetEnabled ? 1UL : 0UL);
    WriteDword(hKey, L"Clock24Hour", copy.clock24Hour ? 1UL : 0UL);
    WriteDword(hKey, L"ClockShowSeconds", copy.clockShowSeconds ? 1UL : 0UL);
    WriteDword(hKey, L"ClockShowGreeting", copy.clockShowGreeting ? 1UL : 0UL);
    WriteDword(hKey, L"ClockShowDate", copy.clockShowDate ? 1UL : 0UL);
    WriteDword(hKey, L"ClockFontStyle", static_cast<DWORD>(copy.clockFontStyle));
    WriteDword(hKey, L"ClockScalePct", static_cast<DWORD>(std::lround(copy.clockScale * 100.0f)));
    WriteDword(hKey, L"ClockShowBg", copy.clockShowBg ? 1UL : 0UL);

    WriteDword(hKey, L"SysMonEnabled", copy.sysMonEnabled ? 1UL : 0UL);
    WriteDword(hKey, L"SysMonShowCpu", copy.sysMonShowCpu ? 1UL : 0UL);
    WriteDword(hKey, L"SysMonShowRam", copy.sysMonShowRam ? 1UL : 0UL);
    WriteDword(hKey, L"SysMonShowBattery", copy.sysMonShowBattery ? 1UL : 0UL);
    WriteDword(hKey, L"SysMonScalePct", static_cast<DWORD>(std::lround(copy.sysMonScale * 100.0f)));
    WriteDword(hKey, L"SysMonShowBg", copy.sysMonShowBg ? 1UL : 0UL);

    bool hasClkX = false, hasClkY = false, hasSysX = false, hasSysY = false;
    if (!savePositions) {
        QueryDwordOr(hKey, L"ClockPosXPct1000", 500, &hasClkX);
        QueryDwordOr(hKey, L"ClockPosYPct1000", 480, &hasClkY);
        QueryDwordOr(hKey, L"SysMonPosXPct1000", 880, &hasSysX);
        QueryDwordOr(hKey, L"SysMonPosYPct1000", 140, &hasSysY);
    }
    if (savePositions || !hasClkX) {
        WriteDword(hKey, L"ClockPosXPct1000", static_cast<DWORD>(std::lround(copy.clockPosXPct * 1000.0f)));
    }
    if (savePositions || !hasClkY) {
        WriteDword(hKey, L"ClockPosYPct1000", static_cast<DWORD>(std::lround(copy.clockPosYPct * 1000.0f)));
    }
    if (savePositions || !hasSysX) {
        WriteDword(hKey, L"SysMonPosXPct1000", static_cast<DWORD>(std::lround(copy.sysMonPosXPct * 1000.0f)));
    }
    if (savePositions || !hasSysY) {
        WriteDword(hKey, L"SysMonPosYPct1000", static_cast<DWORD>(std::lround(copy.sysMonPosYPct * 1000.0f)));
    }

    RegCloseKey(hKey);
    return true;
}

void WidgetConfig::SaveClockPositionToRegistry(float xPct, float yPct) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kWidgetConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        WriteDword(hKey, L"ClockPosXPct1000", static_cast<DWORD>(std::lround(std::clamp(xPct, 0.05f, 0.95f) * 1000.0f)));
        WriteDword(hKey, L"ClockPosYPct1000", static_cast<DWORD>(std::lround(std::clamp(yPct, 0.04f, 0.92f) * 1000.0f)));
        RegCloseKey(hKey);
    }
}

void WidgetConfig::SaveSysMonPositionToRegistry(float xPct, float yPct) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kWidgetConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        WriteDword(hKey, L"SysMonPosXPct1000", static_cast<DWORD>(std::lround(std::clamp(xPct, 0.05f, 0.95f) * 1000.0f)));
        WriteDword(hKey, L"SysMonPosYPct1000", static_cast<DWORD>(std::lround(std::clamp(yPct, 0.04f, 0.92f) * 1000.0f)));
        RegCloseKey(hKey);
    }
}

POINT WidgetConfig::SnapDragPosition(int rawX, int rawY, int wPx, int hPx, int dpi, bool snapEnabled, float gridSizeDip) {
    const bool altBypass = ((GetKeyState(VK_MENU) & 0x8000) != 0);
    if (!snapEnabled || altBypass) {
        return POINT{rawX, rawY};
    }

    const int cx = rawX + wPx / 2;
    const int cy = rawY + hPx / 2;
    HMONITOR mon = MonitorFromPoint(POINT{cx, cy}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return POINT{rawX, rawY};
    }

    const int gridPx = std::max(4, static_cast<int>(std::lround(std::clamp(gridSizeDip, 8.0f, 64.0f) * static_cast<float>(std::max(96, dpi)) / 96.0f)));
    const int workCenterX = (mi.rcWork.left + mi.rcWork.right) / 2;
    const int workCenterY = (mi.rcWork.top + mi.rcWork.bottom) / 2;

    int snappedCx = mi.rcWork.left + static_cast<int>(std::lround(static_cast<double>(cx - mi.rcWork.left) / gridPx)) * gridPx;
    int snappedCy = mi.rcWork.top + static_cast<int>(std::lround(static_cast<double>(cy - mi.rcWork.top) / gridPx)) * gridPx;

    // Gentle magnetic snap to exact screen centerlines when within one grid step
    const int centerSnapDist = std::max(10, gridPx / 2 + 4);
    if (std::abs(cx - workCenterX) <= centerSnapDist) snappedCx = workCenterX;
    if (std::abs(cy - workCenterY) <= centerSnapDist) snappedCy = workCenterY;

    const int minX = static_cast<int>(mi.rcWork.left);
    const int maxX = std::max(minX, static_cast<int>(mi.rcWork.right) - wPx);
    const int minY = static_cast<int>(mi.rcWork.top);
    const int maxY = std::max(minY, static_cast<int>(mi.rcWork.bottom) - hPx);

    return POINT{
        std::clamp(snappedCx - wPx / 2, minX, maxX),
        std::clamp(snappedCy - hPx / 2, minY, maxY)};
}

void WindowCornersConfig::Clamp() {
    radiusPx = std::clamp(radiusPx, 0, 32);
    smallRadiusPx = std::clamp(smallRadiusPx, -1, 20);
    tooltipRadiusPx = std::clamp(tooltipRadiusPx, -1, 16);
    if (static_cast<uint32_t>(roundMaximized) > static_cast<uint32_t>(MaximizedCornerMode::SnappedAndMaximized)) {
        roundMaximized = MaximizedCornerMode::None;
    }
}

bool WindowCornersConfig::LoadFromRegistry() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kWindowCornersConfigSubkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        Clamp();
        return false;
    }

    enabled = (QueryDwordOr(hKey, L"Enabled", enabled ? 1 : 0) != 0);
    radiusPx = static_cast<int>(static_cast<int32_t>(QueryDwordOr(hKey, L"RadiusPx", static_cast<DWORD>(radiusPx))));
    smallRadiusPx = static_cast<int>(static_cast<int32_t>(QueryDwordOr(hKey, L"SmallRadiusPx", static_cast<DWORD>(smallRadiusPx))));
    tooltipRadiusPx = static_cast<int>(static_cast<int32_t>(QueryDwordOr(hKey, L"TooltipRadiusPx", static_cast<DWORD>(tooltipRadiusPx))));
    roundMaximized = static_cast<MaximizedCornerMode>(
        QueryDwordOr(hKey, L"RoundMaximized", static_cast<DWORD>(roundMaximized)));

    RegCloseKey(hKey);
    Clamp();
    return true;
}

bool WindowCornersConfig::SaveToRegistry() const {
    WindowCornersConfig copy = *this;
    copy.Clamp();

    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kWindowCornersConfigSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &hKey, nullptr) != ERROR_SUCCESS) {
        return false;
    }

    WriteDword(hKey, L"Enabled", copy.enabled ? 1UL : 0UL);
    WriteDword(hKey, L"RadiusPx", static_cast<DWORD>(static_cast<int32_t>(copy.radiusPx)));
    WriteDword(hKey, L"SmallRadiusPx", static_cast<DWORD>(static_cast<int32_t>(copy.smallRadiusPx)));
    WriteDword(hKey, L"TooltipRadiusPx", static_cast<DWORD>(static_cast<int32_t>(copy.tooltipRadiusPx)));
    WriteDword(hKey, L"RoundMaximized", static_cast<DWORD>(copy.roundMaximized));

    RegCloseKey(hKey);
    return true;
}

} // namespace nsm
