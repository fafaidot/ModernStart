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

    RegCloseKey(hKey);
    return true;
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

} // namespace nsm
