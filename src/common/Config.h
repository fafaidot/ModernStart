#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace nsm {

enum class BackdropStyle : uint32_t {
    Acrylic = 0,
    Mica = 1,
    Tabbed = 2,
    Solid = 3,
    Clear = 4,
};

enum class BorderStyle : uint32_t {
    Subtle = 0,
    Crisp = 1,
    Accent = 2,
    None = 3,
};

enum class ThemePreset : uint32_t {
    Charcoal = 0,
    Obsidian = 1,
    Slate = 2,
    Midnight = 3,
    Light = 4,
};

enum class TaskbarCombine : uint32_t {
    Always = 0,
    WhenFull = 1,
    Never = 2,
};

enum class TaskbarMaxMode : uint32_t {
    Keep = 0,
    Restyle = 1,
    Flatten = 2,
};

enum class MenuPosition : uint32_t {
    Bottom = 0,
    Top = 1,
    Center = 2,
};

struct MenuConfig {
    bool enabled = true;
    BackdropStyle backdrop = BackdropStyle::Acrylic;
    ThemePreset theme = ThemePreset::Charcoal;
    BorderStyle border = BorderStyle::Subtle;
    MenuPosition position = MenuPosition::Bottom;

    float tintOpacity = 0.44f;     // 0.05f .. 0.92f
    float menuWidthDip = 468.0f;   // 380.0f .. 640.0f
    float pillHeightDip = 48.0f;   // 40.0f .. 60.0f
    float windowRadiusDip = 10.0f; // 0.0f .. 24.0f (inner cards derive concentric radii)
    float bottomGapDip = 12.0f;    // 0.0f .. 32.0f
    int maxResults = 7;            // 4 .. 10
    int pinnedCount = 6;           // 3 .. 8 apps in pinned strip
    bool showPinnedStrip = true;   // Show Pinned / Frequent apps strip when query is empty
    bool showPinnedLabels = true;  // Show app names underneath icons in the pinned strip
    bool showPinnedHoverBg = true; // Show hover highlight box behind hovered app in the strip
    bool searchFiles = true;       // Include Desktop/Downloads/Documents/Pictures/Music files & folders
    bool autoTheme = false;        // Automatically switch Light/Dark theme based on Windows personalization

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry() const;

    static bool IsWindowsLightTheme();
    static ThemePreset ResolveAutoTheme(ThemePreset darkTheme, bool autoTheme);
    static MenuConfig Defaults() { return MenuConfig{}; }
};

struct TaskbarConfig {
    bool enabled = false;
    bool syncWithMenu = false;

    BackdropStyle backdrop = BackdropStyle::Acrylic;
    ThemePreset theme = ThemePreset::Charcoal;
    BorderStyle border = BorderStyle::Subtle;

    float tintOpacity = 0.40f;     // 0.00f .. 0.96f
    float cornerRadiusDip = 10.0f; // 0.0f .. 24.0f
    float heightDip = 48.0f;       // 32.0f .. 64.0f
    float iconScale = 1.00f;       // 0.65f .. 1.35f
    float widthPct = 100.0f;       // 30.0f .. 100.0f
    float sideMarginDip = 8.0f;    // 0.0f .. 48.0f
    float bottomMarginDip = 6.0f;  // 0.0f .. 20.0f

    TaskbarMaxMode maxMode = TaskbarMaxMode::Flatten;
    BackdropStyle maxBackdrop = BackdropStyle::Acrylic;
    float maxOpacity = 0.72f;      // 0.00f .. 0.96f
    bool scrollVolume = true;      // Scroll wheel over taskbar adjusts system volume

    // Windows 11 system taskbar behavior settings (synced from/to Explorer)
    bool centerAlign = true;
    bool compactIcons = false;
    int searchMode = 1;            // 0 = Hide, 1 = Icon, 2 = Search box
    bool showTaskView = true;
    bool showWidgets = false;
    bool showClockSeconds = false;
    TaskbarCombine combineMode = TaskbarCombine::Always;
    bool autoHide = false;

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry() const;
    void SyncSystemSettingsFromOS();
    void ApplySystemSettingsToOS() const;
    static TaskbarConfig Defaults() { return TaskbarConfig{}; }
};

struct ContextMenuConfig {
    bool enabled = true;
    bool syncWithMenu = true;

    BackdropStyle backdrop = BackdropStyle::Acrylic;
    ThemePreset theme = ThemePreset::Charcoal;
    BorderStyle border = BorderStyle::Subtle;

    float tintOpacity = 0.48f;     // 0.05f .. 0.92f
    float cornerRadiusDip = 10.0f; // 0 = Sharp, 4 = Small, 10 = Rounded
    bool boldText = true;
    bool showAccentBar = true;
    float hoverRadiusDip = 6.0f;   // 0.0f .. 12.0f
    int density = 1;               // 0 = Compact, 1 = Normal, 2 = Spacious

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry() const;
    static ContextMenuConfig Defaults() { return ContextMenuConfig{}; }
};

enum class WidgetLayout : uint32_t {
    Horizontal = 0,
    Vertical = 1,
    Grid = 2,
};

enum class WidgetBackdropStyle : uint32_t {
    None = 0,
    Pill = 1,
    Tiles = 2,
};

enum class WidgetShadowStyle : uint32_t {
    None = 0,
    Ground = 1,
    Ambient = 2,
    Both = 3,
};

struct AppBarConfig {
    bool enabled = true;            // Show this App Bar on the desktop
    WidgetLayout layout = WidgetLayout::Horizontal;
    int gridColumns = 3;            // 2 .. 6
    bool separateMode = false;      // Detached per-icon draggable windows
    float iconSizeDip = 56.0f;      // 32.0f .. 96.0f
    float iconSpacingDip = 28.0f;   // 8.0f .. 72.0f
    float iconOpacity = 1.00f;      // 0.30f .. 1.00f
    float hoverScale = 1.12f;       // 1.00f .. 1.30f
    WidgetBackdropStyle backdropStyle = WidgetBackdropStyle::None;
    float backdropOpacity = 0.58f;  // 0.15f .. 0.90f
    float cornerRadiusDip = 20.0f;  // 0.0f .. 32.0f
    bool showDividers = false;      // Subtle hairline dividers in Pill mode (Horizontal/Vertical)
    WidgetShadowStyle shadowStyle = WidgetShadowStyle::Ground;
    float shadowOpacity = 0.34f;    // 0.00f .. 0.85f
    float shadowSoftness = 0.68f;   // 0.00f .. 1.00f
    float shadowOffsetY = 4.0f;     // 0.0f .. 24.0f
    float shadowWidth = 0.78f;      // 0.40f .. 1.40f
    bool showLabels = false;        // Optional app name labels beneath icons
    float labelSizeDip = 12.0f;     // 10.0f .. 16.0f
    bool lockPosition = false;      // Lock bar position (drag to move when unlocked)
    float posXPct = 0.50f;          // 0.05f .. 0.95f of work area width
    float posYPct = 0.14f;          // 0.04f .. 0.92f of work area height

    void Clamp();
    bool LoadFromRegistry(int barIdx = 0);
    bool SaveToRegistry(int barIdx = 0, bool savePosition = false) const;
    static void SavePositionToRegistry(int barIdx, float xPct, float yPct);
    static std::wstring AppsSubkeyName(int barIdx);
    static std::wstring DetachedPosSubkeyPath(int barIdx);
    static void ClearDetachedPositions(int barIdx = 0);
    static void RemoveBarAndShift(int barIdx, int& inOutBarCount);
    static AppBarConfig Defaults(int barIdx = 0);
};

struct WidgetConfig {
    bool enabled = false;           // Master toggle: Desktop widgets
    int appBarCount = 1;            // 1 .. 8 independent App Bars
    bool lockPosition = false;      // Lock Clock & System Monitor positions
    bool snapToGrid = true;         // Snap moving widgets to desktop grid
    float gridSizeDip = 16.0f;      // 8.0f .. 64.0f grid step when dragging
    bool squircle = false;          // Continuous squircle corners on widget cards/tiles/pills

    // Clock & Greeting Widget
    bool clockWidgetEnabled = false;
    bool clock24Hour = false;
    bool clockShowSeconds = false;
    bool clockShowGreeting = true;
    bool clockShowDate = true;
    int clockFontStyle = 1;         // 0=Modern Sans, 1=Editorial Serif, 2=Mono
    float clockScale = 1.0f;        // 0.60f .. 1.60f
    bool clockShowBg = false;
    float clockPosXPct = 0.50f;     // 0.05f .. 0.95f
    float clockPosYPct = 0.48f;     // 0.04f .. 0.92f

    // System Monitor Widget
    bool sysMonEnabled = false;
    bool sysMonShowCpu = true;
    bool sysMonShowRam = true;
    bool sysMonShowBattery = true;
    float sysMonScale = 1.0f;       // 0.70f .. 1.50f
    bool sysMonShowBg = true;
    float sysMonPosXPct = 0.88f;    // 0.05f .. 0.95f
    float sysMonPosYPct = 0.14f;    // 0.04f .. 0.92f

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry(bool savePositions = false) const;
    static void SaveClockPositionToRegistry(float xPct, float yPct);
    static void SaveSysMonPositionToRegistry(float xPct, float yPct);
    static POINT SnapDragPosition(int rawX, int rawY, int wPx, int hPx, int dpi, bool snapEnabled, float gridSizeDip);
    static WidgetConfig Defaults() { return WidgetConfig{}; }
};

enum class MaximizedCornerMode : uint32_t {
    None = 0,
    Snapped = 1,
    SnappedAndMaximized = 2,
};

struct WindowCornersConfig {
    bool enabled = false;           // Master toggle: inject into dwm.exe & override window corner radius
    int radiusPx = 12;              // 0 .. 32 px (Windows 11 default is 8 px)
    int smallRadiusPx = 6;          // -1 (OS default 4 px) or 0 .. 20 px
    int tooltipRadiusPx = -1;       // -1 (OS default) or 0 .. 16 px
    MaximizedCornerMode roundMaximized = MaximizedCornerMode::None;

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry() const;
    static WindowCornersConfig Defaults() { return WindowCornersConfig{}; }
};

} // namespace nsm
