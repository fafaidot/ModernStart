#include "shell/AppIndexer.h"
#include "shell/MenuWindow.h"

#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

#define REQUIRE(cond)                                                                     \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            fprintf(stderr, "FAILED REQUIRE(%s) at %s:%d\n", #cond, __FILE__, __LINE__); \
            return 1;                                                                     \
        }                                                                                 \
    } while (0)

namespace {

std::shared_ptr<nsm::AppEntry> MakeEntry(
    uint32_t id, nsm::EntryKind kind, const wchar_t* title, const wchar_t* keywords = L"") {
    auto e = std::make_shared<nsm::AppEntry>();
    e->id = id;
    e->kind = kind;
    e->title = title;
    e->titleLower = title;
    for (wchar_t& c : e->titleLower) {
        c = static_cast<wchar_t>(towlower(c));
    }
    e->categoryLabel = (kind == nsm::EntryKind::App) ? L"App" : L"Settings";
    e->keywordsLower = keywords;
    return e;
}

} // namespace

int main() {
    // 1. Deterministic scoring, inline autocomplete, and bold span tests
    {
        std::vector<std::shared_ptr<nsm::AppEntry>> entries = {
            MakeEntry(1, nsm::EntryKind::App, L"PS App"),
            MakeEntry(2, nsm::EntryKind::App, L"Prism Soundboard"),
            MakeEntry(3, nsm::EntryKind::Settings, L"Installed apps", L"apps programs"),
            MakeEntry(4, nsm::EntryKind::Settings, L"Default apps", L"browser default"),
            MakeEntry(5, nsm::EntryKind::Settings, L"Startup apps", L"boot autostart"),
            MakeEntry(6, nsm::EntryKind::App, L"Sample UWP Apps"),
        };

        const auto resp = nsm::AppIndexer::ScoreEntries(entries, L"ps", 7);
        REQUIRE(!resp.hits.empty());
        REQUIRE(resp.hits[0].title == L"PS App");
        REQUIRE(resp.hits[0].isTitlePrefix);
        REQUIRE(resp.autocompleteSuffix == L" App");

        bool foundPrism = false;
        bool foundInstalled = false;
        for (const auto& h : resp.hits) {
            if (h.title == L"Prism Soundboard") {
                foundPrism = true;
                REQUIRE(h.boldSpans.size() == 2);
                REQUIRE(h.boldSpans[0].start == 0 && h.boldSpans[0].length == 1);
                REQUIRE(h.boldSpans[1].start == 6 && h.boldSpans[1].length == 1);
            }
            if (h.title == L"Installed apps") {
                foundInstalled = true;
                REQUIRE(h.boldSpans.size() == 1);
                REQUIRE(h.boldSpans[0].start == 12 && h.boldSpans[0].length == 2);
            }
        }
        REQUIRE(foundPrism);
        REQUIRE(foundInstalled);

        const auto emptyResp = nsm::AppIndexer::ScoreEntries(entries, L"   ", 7);
        REQUIRE(emptyResp.hits.empty());
        REQUIRE(emptyResp.autocompleteSuffix.empty());

        const auto resResp = nsm::AppIndexer::ScoreEntries(
            {MakeEntry(10, nsm::EntryKind::Settings, L"Display", L"monitor resolution scale")},
            L"resolution", 7);
        REQUIRE(resResp.hits.size() == 1);
        REQUIRE(resResp.hits[0].title == L"Display");
    }

    // 2. Live Windows AppsFolder + Settings enumeration + icon extraction + UI smoke test
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        nsm::AppIndexer indexer;
        indexer.Start(nullptr);

        for (int i = 0; i < 40 && indexer.GetEntryCount() == 0; ++i) {
            Sleep(50);
        }
        const size_t total = indexer.GetEntryCount();
        printf("Indexed %zu total entries (AppsFolder + Windows Settings).\n", total);
        REQUIRE(total >= 50);

        const auto appHits = indexer.Search(L"notepad", 7);
        if (!appHits.hits.empty()) {
            nsm::IconBitmapData icon;
            for (int i = 0; i < 40; ++i) {
                if (indexer.GetOrRequestIcon(appHits.hits[0].entryId, icon)) {
                    break;
                }
                Sleep(25);
            }
            if (icon.valid) {
                printf("Extracted icon for '%ls': %dx%d (%zu bytes BGRA)\n",
                       appHits.hits[0].title.c_str(), icon.width, icon.height, icon.bgraPremul.size());
                REQUIRE(icon.width > 0 && icon.height > 0);
                REQUIRE(icon.bgraPremul.size() == static_cast<size_t>(icon.width) * icon.height * 4);
            }
        }

        // 3. Direct2D + DirectComposition + DWM Acrylic window + ease-in-out animation smoke test
        {
            auto pumpMessagesMs = [](int ms) {
                const ULONGLONG start = GetTickCount64();
                while (GetTickCount64() - start < static_cast<ULONGLONG>(ms)) {
                    MSG msg{};
                    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                    Sleep(6);
                }
            };

            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            nsm::MenuWindow menu;
            const bool created = menu.Create(GetModuleHandleW(nullptr), true);
            REQUIRE(created);
            REQUIRE(menu.Hwnd() != nullptr);
            REQUIRE(menu.PowerHwnd() != nullptr);
            REQUIRE(menu.ContextHwnd() != nullptr);
            REQUIRE(menu.PropertiesHwnd() != nullptr);

            menu.ShowAtPoint(POINT{500, 500});
            REQUIRE(menu.IsVisible());
            printf("Composition backdrop active: %s\n", menu.IsCompositionActive() ? "YES" : "NO (fallback)");
            REQUIRE(menu.IsCompositionActive());

            // Verify fast opening completes within ~140ms without HWND resize thrashing
            RECT openStartRect{};
            GetWindowRect(menu.Hwnd(), &openStartRect);
            const int openStartH = openStartRect.bottom - openStartRect.top;
            pumpMessagesMs(140);

            RECT pillRect{};
            GetWindowRect(menu.Hwnd(), &pillRect);
            const int pillH = pillRect.bottom - pillRect.top;
            REQUIRE(pillH == openStartH); // Preallocated zero-resize open animation!

            // Live Properties window + config resize/corner/theme test (do not clobber user HKCU config)
            const nsm::MenuConfig savedConfig = menu.Config();
            menu.ShowProperties();
            pumpMessagesMs(130);
            REQUIRE(IsWindowVisible(menu.PropertiesHwnd()) != FALSE);

            nsm::MenuConfig clampCfg = savedConfig;
            clampCfg.windowRadiusDip = 99.0f;
            clampCfg.Clamp();
            REQUIRE(clampCfg.windowRadiusDip == 24.0f);
            clampCfg.windowRadiusDip = -5.0f;
            clampCfg.Clamp();
            REQUIRE(clampCfg.windowRadiusDip == 0.0f);

            nsm::MenuConfig testCfg = savedConfig;
            testCfg.menuWidthDip = 580.0f;
            testCfg.pillHeightDip = 56.0f;
            testCfg.windowRadiusDip = 22.0f;
            testCfg.backdrop = nsm::BackdropStyle::Mica;
            testCfg.theme = nsm::ThemePreset::Light;
            menu.ApplyConfig(testCfg, false);
            REQUIRE(menu.Config().windowRadiusDip == 22.0f);

            RECT customRect{};
            GetWindowRect(menu.Hwnd(), &customRect);
            REQUIRE((customRect.right - customRect.left) > (pillRect.right - pillRect.left));
            REQUIRE((customRect.bottom - customRect.top) > pillH);

            nsm::TaskbarConfig tbClamp = nsm::TaskbarConfig::Defaults();
            tbClamp.cornerRadiusDip = 99.0f;
            tbClamp.heightDip = 120.0f;
            tbClamp.iconScale = 3.0f;
            tbClamp.widthPct = 200.0f;
            tbClamp.sideMarginDip = 99.0f;
            tbClamp.bottomMarginDip = 99.0f;
            tbClamp.tintOpacity = 5.0f;
            tbClamp.Clamp();
            REQUIRE(tbClamp.cornerRadiusDip == 24.0f);
            REQUIRE(tbClamp.heightDip == 64.0f);
            REQUIRE(tbClamp.iconScale == 1.35f);
            REQUIRE(tbClamp.widthPct == 100.0f);
            REQUIRE(tbClamp.sideMarginDip == 48.0f);
            REQUIRE(tbClamp.bottomMarginDip == 20.0f);
            REQUIRE(tbClamp.tintOpacity == 0.96f);
            tbClamp.cornerRadiusDip = -2.0f;
            tbClamp.heightDip = 10.0f;
            tbClamp.iconScale = 0.1f;
            tbClamp.widthPct = 5.0f;
            tbClamp.sideMarginDip = -1.0f;
            tbClamp.bottomMarginDip = -1.0f;
            tbClamp.tintOpacity = -1.0f;
            tbClamp.Clamp();
            REQUIRE(tbClamp.cornerRadiusDip == 0.0f);
            REQUIRE(tbClamp.heightDip == 32.0f);
            REQUIRE(tbClamp.iconScale == 0.65f);
            REQUIRE(tbClamp.widthPct == 30.0f);
            REQUIRE(tbClamp.sideMarginDip == 0.0f);
            REQUIRE(tbClamp.bottomMarginDip == 0.0f);
            REQUIRE(tbClamp.tintOpacity == 0.0f);

            // Verify TaskbarConfig::heightDip persists cleanly across Save/Load
            nsm::TaskbarConfig origTb;
            const bool hadOrigTb = origTb.LoadFromRegistry();
            nsm::TaskbarConfig roundTripTb = origTb;
            roundTripTb.heightDip = 37.0f;
            REQUIRE(roundTripTb.SaveToRegistry());
            nsm::TaskbarConfig reloadedTb;
            REQUIRE(reloadedTb.LoadFromRegistry());
            REQUIRE(reloadedTb.heightDip == 37.0f);
            roundTripTb.heightDip = 58.0f;
            REQUIRE(roundTripTb.SaveToRegistry());
            REQUIRE(reloadedTb.LoadFromRegistry());
            REQUIRE(reloadedTb.heightDip == 58.0f);
            if (hadOrigTb) {
                REQUIRE(origTb.SaveToRegistry());
            } else {
                roundTripTb = nsm::TaskbarConfig::Defaults();
                roundTripTb.SaveToRegistry();
            }

            // Restore previous config before Taskbar tab & search tests
            menu.ApplyConfig(savedConfig, false);
            SendMessageW(menu.Hwnd(), WM_APP + 110, 0, 0); // WM_APP_OPEN_TASKBAR -> switches to Taskbar tab
            pumpMessagesMs(60);
            REQUIRE(menu.PropertiesTab() == 1);
            REQUIRE(IsWindowVisible(menu.PropertiesHwnd()) != FALSE);

            // Switch back to Start Menu tab by clicking TabStartMenu header control
            const UINT testDpi = GetDpiForWindow(menu.PropertiesHwnd());
            const int tabX = MulDiv(95, testDpi > 0 ? static_cast<int>(testDpi) : 96, 96);
            const int tabY = MulDiv(52, testDpi > 0 ? static_cast<int>(testDpi) : 96, 96);
            SendMessageW(menu.PropertiesHwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(tabX, tabY));
            SendMessageW(menu.PropertiesHwnd(), WM_LBUTTONUP, 0, MAKELPARAM(tabX, tabY));
            pumpMessagesMs(40);
            REQUIRE(menu.PropertiesTab() == 0);

            menu.HideProperties();
            pumpMessagesMs(110);
            REQUIRE(IsWindowVisible(menu.PropertiesHwnd()) == FALSE);

            SendMessageW(menu.Hwnd(), WM_CHAR, L'a', 0);
            SendMessageW(menu.Hwnd(), WM_CHAR, L'p', 0);
            SendMessageW(menu.Hwnd(), WM_CHAR, L'p', 0);

            pumpMessagesMs(55);
            RECT midRect{};
            GetWindowRect(menu.Hwnd(), &midRect);
            const int midH = midRect.bottom - midRect.top;

            pumpMessagesMs(140);
            RECT expandedRect{};
            GetWindowRect(menu.Hwnd(), &expandedRect);
            const int expandedH = expandedRect.bottom - expandedRect.top;
            printf("Animated height pill=%dpx mid=%dpx expanded=%dpx (bottom delta=%ldpx)\n",
                   pillH, midH, expandedH, expandedRect.bottom - pillRect.bottom);
            REQUIRE(midH > pillH);
            REQUIRE(expandedH >= midH);
            if (menu.Config().position == nsm::MenuPosition::Top) {
                REQUIRE(expandedRect.top == pillRect.top); // Anchored downward from top!
            } else {
                REQUIRE(expandedRect.bottom == pillRect.bottom); // Anchored upward from bottom!
            }

            // Open & close context menu via Shift+F10 on selected item
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_APPS, 0);
            pumpMessagesMs(130);
            REQUIRE(IsWindowVisible(menu.ContextHwnd()) != FALSE);
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
            pumpMessagesMs(110);
            REQUIRE(IsWindowVisible(menu.ContextHwnd()) == FALSE);
            REQUIRE(menu.IsVisible()); // Esc closes context menu without closing Start Menu

            // Navigate selection with Down arrow so selector glide animates
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_DOWN, 0);
            pumpMessagesMs(130);

            // Backspace all 3 characters -> shrinks cleanly back to pill height
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_BACK, 0);
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_BACK, 0);
            SendMessageW(menu.Hwnd(), WM_KEYDOWN, VK_BACK, 0);
            pumpMessagesMs(180);

            RECT shrunkRect{};
            GetWindowRect(menu.Hwnd(), &shrunkRect);
            REQUIRE((shrunkRect.bottom - shrunkRect.top) == pillH);

            menu.Hide();
            REQUIRE(!menu.IsVisible());
            pumpMessagesMs(120);
            REQUIRE(IsWindowVisible(menu.Hwnd()) == FALSE);

            // Standalone custom taskbar context menu open & dismiss
            SendMessageW(menu.Hwnd(), WM_APP + 111, 0, MAKELPARAM(400, 700)); // WM_APP_TASKBAR_CONTEXT
            pumpMessagesMs(130);
            REQUIRE(!menu.IsVisible());
            REQUIRE(IsWindowVisible(menu.ContextHwnd()) != FALSE);
            SendMessageW(menu.Hwnd(), WM_APP + 112, 0, 0); // WM_APP_DISMISS_POPUPS
            pumpMessagesMs(120);
            REQUIRE(IsWindowVisible(menu.ContextHwnd()) == FALSE);

            menu.Destroy();
        }

        indexer.Stop();
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }

    printf("All ModernStartTests passed.\n");
    return 0;
}
