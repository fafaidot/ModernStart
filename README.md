<p align="center">
  <img src="./assets/modernstart_icon.png" width="84" height="84" alt="ModernStart icon" />
</p>

<h1 align="center">ModernStart</h1>

ModernStart is a native Windows 11 shell enhancement that adds a frosted-glass Start menu, a customizable floating taskbar, and styled context menus.

Replace the stock Start menu with an instant launcher, turn the taskbar into a compact floating pill that smoothly expands when you maximize a window, and configure everything live from a built-in obsidian settings app with zero background bloat.

![ModernStart Hero Banner](./assets/hero-banner.jpg)

## Features

- Custom Start menu with instant search across installed apps, Windows Settings, and local folders
- Pinned apps strip with drag-free reordering, custom per-app icons, and toggleable labels
- Floating or full-width taskbar with live height, icon scaling, and GPU-accelerated maximize transitions
- Taskbar scroll-wheel volume control and native Windows 11 taskbar behavior toggles
- Acrylic, Mica, Solid, and Clear glass styling for classic right-click context menus
- Built-in Settings app with `Floating` and `Professional` presets and `.ini` config export/import

## Custom Start Menu & Instant Search

Press the `Win` key or click the Start button to open a floating Acrylic launcher anchored to the bottom, top, or center of your screen.

| Custom Start Menu | Instant Search |
| :---: | :---: |
| ![Custom Start Menu](./assets/feature-startmenu.jpg) | ![Instant Search](./assets/feature-search.jpg) |

- **Pinned apps strip:** Choose how many apps to display (`3–8`), pick and reorder installed apps from the App Picker, hide labels or hover outlines for a minimal look, or assign any `.png`, `.ico`, or `.exe` as a custom icon.
- **Instant search & autocomplete:** Indexes Win32/UWP apps (`shell:AppsFolder`), Windows Settings (`ms-settings:`), and user folders (Desktop, Downloads, Documents, Pictures, Music) with real-time folder watchers so newly installed apps appear automatically. Press `Tab` or `Right` to accept inline autocomplete suggestions.
- **Native fallback:** Turn off **Custom start menu** at the top of the Start Menu tab anytime to immediately restore the stock Windows 11 Start menu while keeping your taskbar or context menu customizations active.

## Floating Taskbar

Turn the Windows 11 taskbar into a compact, rounded glass pill or a slim full-width bar without flickering or restarting Explorer.

![Floating Taskbar](./assets/feature-taskbar.jpg)

- **Smooth maximize transitions:** Choose `Keep pill`, `Restyle`, or `Full width` when a window is maximized. The taskbar and system tray clock transition smoothly via DirectComposition and XAML transforms without triggering a taskbar refresh animation.
- **Height & icon scaling:** Adjust taskbar height (`32–64 px`) and icon scale (`65–135%`) independently — even when **Custom taskbar** styling is turned off.
- **Quick controls:** Scroll the mouse wheel anywhere over the taskbar to adjust system volume, and toggle icon alignment, combine mode, Search, Task View, Widgets, clock seconds, and auto-hide directly from ModernStart.

## Glass Context Menus

ModernStart styles classic Win32 right-click context menus with Windows 11 Acrylic, Mica, or solid surfaces, configurable borders, row density (`Compact`, `Default`, `Spacious`), bold labels, and rounded hover highlights. You can sync its look automatically with your Start menu theme or customize it independently.

## Presets, Controls & Safety

![Presets and Controls](./assets/feature-presets.jpg)

- **One-click presets:** Switch between **Floating** (74% floating pill taskbar, 40px height, 24px corners, 520px obsidian Start menu) and **Professional** (100% edge-to-edge 38px charcoal taskbar, 640px Start menu) from Overview.
- **Backup & restore:** Export your entire configuration to an `.ini` file or import it on another PC from the **System** tab.
- **Safe by design:** Hold `Esc` while ModernStart attaches to bypass loading and fall back to stock Windows. A built-in CrashGuard also detects unclean starts and skips loading automatically if Explorer crashes twice within 15 seconds.

## Quick Start

**Requirements:** Windows 11 (64-bit). No external runtimes (.NET, VC++ Redistributable, or Electron) are required.

1. Download the latest installer (`ModernStartSetup.exe`) from the [Releases page](https://github.com/fafaidot/ModernStart/releases/latest).
2. Run `ModernStartSetup.exe` — it installs to `%LocalAppData%\Programs\ModernStart`, registers the logon background service, and attaches automatically.
3. Open **ModernStart** from your Start menu (or right-click the taskbar / Start button → **Properties**) to pick a preset or customize your layout.

## Default Shortcuts

| Shortcut | Action |
| --- | --- |
| `Win` / `Ctrl+Esc` | Open or close ModernStart |
| `Tab` / `Right` | Accept inline autocomplete suggestion |
| `Up` / `Down` | Navigate search results |
| `Enter` | Launch selected app, setting, or folder |
| `Ctrl+Shift+Enter` | Run selected item as administrator |
| `Right-click` / `Shift+F10` | Open item context menu (`Open`, `Run as admin`, `Open file location`, `Properties`) |
| `Ctrl+,` | Open ModernStart Settings |
| `Mouse wheel` on taskbar | Adjust system volume (when enabled) |
| `Esc` (hold at startup) | Bypass Explorer hook and use stock Windows Start |

## FAQ & Known Limitations

- **Does ModernStart run on Windows 10, macOS, or Linux?** No. ModernStart is built specifically for Windows 11's XAML taskbar, DirectComposition, and DWM Acrylic/Mica APIs.
- **Does it modify Windows system files?** No. ModernStart attaches in-memory to `explorer.exe` via `ModernStartShell.dll` and `ModernStartTap.dll` and never patches system binaries on disk.
- **How do I restore the default Windows 11 taskbar and Start menu?** Toggle **Custom start menu** or **Custom taskbar** off in Settings, unload the hook from **System → Reload/Uninstall**, or run `ModernStartLoader.exe --unload`.
- **Do I need administrator privileges?** No. ModernStart installs per-user into `%LocalAppData%\Programs\ModernStart` and runs under your user account.

## Tech & License

Built with native C++20, Win32, Direct2D, DirectWrite, DirectComposition, COM `shell:AppsFolder`, and a lightweight XAML Visual Tree TAP proxy (statically linked `/MT`, zero non-OS DLL dependencies).

- [Report a bug or request a feature (Issues)](https://github.com/fafaidot/ModernStart/issues)
- [Contributing & Development](https://github.com/fafaidot/ModernStart/pulls) — build from source with Visual Studio 2022 and CMake 3.24+:
  ```powershell
  cmake -B build -G "Visual Studio 17 2022" -A x64
  cmake --build build --config Release
  ```
- **License:** Released under the [MIT License](./LICENSE).
