<p align="center">
  <img src="./assets/modernstart_icon.png" width="96" height="96" alt="ModernStart logo" />
</p>

<h1 align="center">ModernStart</h1>

<p align="center">
  A native C++20 Start menu, floating taskbar, and glass context menu shell enhancement for Windows 11.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Windows-11-0078D4?style=flat-square" alt="Windows 11" />
  <img src="https://img.shields.io/badge/License-MIT-green?style=flat-square" alt="MIT License" />
</p>

## Preview

![ModernStart Hero Banner](./assets/hero-banner.jpg)

| Custom Start Menu | Instant Search |
| :---: | :---: |
| ![Custom Start Menu](./assets/feature-startmenu.jpg) | ![Instant Search](./assets/feature-search.jpg) |

| Floating Taskbar | Presets & Controls |
| :---: | :---: |
| ![Floating Taskbar](./assets/feature-taskbar.jpg) | ![Presets and Controls](./assets/feature-presets.jpg) |

## Key Features

- **Custom Start Menu**: Fast search across installed apps, Windows Settings, and local folders with customizable pinned apps, custom icons, and bottom/top/center placement.
- **Custom Taskbar**: Floating pill or full-width taskbar styling with live height and icon scaling, GPU-accelerated maximize transitions, and scroll-wheel volume control.
- **Glass Context Menus**: Applies Acrylic, Mica, or solid styling with configurable borders, density, and corner radius to classic Windows right-click menus.
- **Native Win32 + DirectComposition**: Built in C++20 with Direct2D, DirectWrite, and static CRT (`/MT`) with zero external runtime dependencies.
- **Built-in Settings & Presets**: Standalone settings app with `Floating` and `Professional` presets, `.ini` export/import, and hot-reloadable Explorer integration.

## Quick Start

Requires Windows 11 (x64), CMake 3.24+, and Visual Studio 2022 Build Tools (MSVC C++20).

```powershell
# 1. Clone the repository
git clone https://github.com/fafaidot/ModernStart.git
cd ModernStart

# 2. Configure and build (Release)
cmake -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release

# 3. Run the installer or launch directly
.\build\Release\ModernStartSetup.exe
```

## Usage

Control the Explorer shell hook, inspect diagnostics, or test in standalone mode using `ModernStartLoader.exe`:

```powershell
# Attach ModernStartShell.dll to explorer.exe
.\build\Release\ModernStartLoader.exe --inject

# Check live hook, taskbar height, and XAML TAP diagnostics
.\build\Release\ModernStartLoader.exe --status

# Hot-reload after rebuilding without restarting Explorer
.\build\Release\ModernStartLoader.exe --reload

# Unload cleanly and restore native Windows 11 behavior
.\build\Release\ModernStartLoader.exe --unload
```

## License

Released under the [MIT License](./LICENSE).
