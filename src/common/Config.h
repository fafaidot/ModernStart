#pragma once

#include <windows.h>

#include <cstdint>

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

    void Clamp();
    bool LoadFromRegistry();
    bool SaveToRegistry() const;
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

} // namespace nsm
