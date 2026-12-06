#include "shell/ExplorerHook.h"

#include "common/Protocol.h"

#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <cwctype>

namespace nsm {

namespace {

constexpr UINT_PTR kTraySubclassId = 0x4E534D53ULL; // "NSMS"

void SendWinKeyMaskAndRelease(DWORD winVk) {
    INPUT inputs[3]{};

    // Unassigned virtual key 0xE8 prevents win32k from opening stock Start Menu
    // on Win key-up while keeping all Win+* chords functional.
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = 0xE8;
    inputs[0].ki.dwExtraInfo = kInjectedInputTag;

    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 0xE8;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[1].ki.dwExtraInfo = kInjectedInputTag;

    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = static_cast<WORD>(winVk);
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[2].ki.dwExtraInfo = kInjectedInputTag;

    SendInput(3, inputs, sizeof(INPUT));
}

bool FindStartButtonRectForTray(
    IUIAutomation* uia,
    IUIAutomationCondition* startIdCond,
    IUIAutomationCondition* startNameCond,
    HWND trayHwnd,
    RECT& outRect) {
    if (!uia || !trayHwnd || !IsWindow(trayHwnd)) return false;

    Microsoft::WRL::ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(trayHwnd, root.GetAddressOf())) || !root) {
        return false;
    }

    Microsoft::WRL::ComPtr<IUIAutomationElement> startBtn;
    if (startIdCond) {
        root->FindFirst(TreeScope_Descendants, startIdCond, startBtn.GetAddressOf());
    }
    if (!startBtn && startNameCond) {
        root->FindFirst(TreeScope_Descendants, startNameCond, startBtn.GetAddressOf());
    }
    if (!startBtn) return false;

    RECT r{};
    if (FAILED(startBtn->get_CurrentBoundingRectangle(&r))) {
        return false;
    }
    if (r.right <= r.left || r.bottom <= r.top) {
        return false;
    }
    outRect = r;
    return true;
}

void CollectInteractiveRectsForTray(
    IUIAutomation* uia,
    IUIAutomationCondition* interactiveOrCond,
    IUIAutomationCondition* trayFrameCond,
    HWND trayHwnd,
    std::vector<RECT>& outRects) {
    outRects.clear();
    if (!uia || !trayHwnd || !IsWindow(trayHwnd)) return;

    Microsoft::WRL::ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(trayHwnd, root.GetAddressOf())) || !root) {
        return;
    }

    if (interactiveOrCond) {
        Microsoft::WRL::ComPtr<IUIAutomationElementArray> arr;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, interactiveOrCond, arr.GetAddressOf())) && arr) {
            int len = 0;
            arr->get_Length(&len);
            outRects.reserve(static_cast<size_t>(len) + 2);
            for (int i = 0; i < len; ++i) {
                Microsoft::WRL::ComPtr<IUIAutomationElement> el;
                if (SUCCEEDED(arr->GetElement(i, el.GetAddressOf())) && el) {
                    RECT r{};
                    if (SUCCEEDED(el->get_CurrentBoundingRectangle(&r))) {
                        const int w = r.right - r.left;
                        const int h = r.bottom - r.top;
                        if (w > 0 && w < 380 && h > 0 && h < 140) {
                            outRects.push_back(r);
                        }
                    }
                }
            }
        }
    }

    // Include SystemTrayFrame container so small gaps between tray icons keep native tray/clock behavior.
    if (trayFrameCond) {
        Microsoft::WRL::ComPtr<IUIAutomationElement> trayEl;
        if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, trayFrameCond, trayEl.GetAddressOf())) && trayEl) {
            RECT tr{};
            if (SUCCEEDED(trayEl->get_CurrentBoundingRectangle(&tr))) {
                const int w = tr.right - tr.left;
                const int h = tr.bottom - tr.top;
                if (w > 0 && w < 520 && h > 0 && h < 140) {
                    outRects.push_back(tr);
                }
            }
        }
    }
}

RECT OffsetRectVerticallyToLiveTray(const RECT& capturedRect, const RECT& capturedTrayRect, HWND trayHwnd) {
    RECT out = capturedRect;
    RECT liveTray{};
    if (trayHwnd && GetWindowRect(trayHwnd, &liveTray)) {
        const int dy = liveTray.top - capturedTrayRect.top;
        OffsetRect(&out, 0, dy);
    }
    return out;
}

} // namespace

ExplorerHook* ExplorerHook::s_instance = nullptr;

ExplorerHook::ExplorerHook() {
    msgInstallSubclass_ = RegisterWindowMessageW(L"ModernStart_InstallTraySubclass_v1");
    msgRemoveSubclass_ = RegisterWindowMessageW(L"ModernStart_RemoveTraySubclass_v1");
    subclassAckEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    cacheWakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

ExplorerHook::~ExplorerHook() {
    Uninstall();
    if (subclassAckEvent_) {
        CloseHandle(subclassAckEvent_);
        subclassAckEvent_ = nullptr;
    }
    if (cacheWakeEvent_) {
        CloseHandle(cacheWakeEvent_);
        cacheWakeEvent_ = nullptr;
    }
}

bool ExplorerHook::Install(HWND menuHwnd, HWND contextHwnd, bool inExplorerProcess) {
    Uninstall();

    s_instance = this;
    menuHwnd_ = menuHwnd;
    contextHwnd_ = contextHwnd;
    inExplorerProcess_ = inExplorerProcess;
    suppressNextLButtonUp_ = false;
    suppressNextRButtonUp_ = false;

    cacheStop_.store(false);
    cacheThread_ = std::thread(&ExplorerHook::CacheWorkerProc, this);
    RefreshStartButtonCache();

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ExplorerHook::LowLevelKeyboardProc),
        &hMod);

    kbHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &ExplorerHook::LowLevelKeyboardProc, hMod, 0);
    mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, &ExplorerHook::LowLevelMouseProc, hMod, 0);

    if (inExplorerProcess_) {
        InstallTraySubclassSafe();
    }

    return kbHook_ != nullptr || mouseHook_ != nullptr;
}

void ExplorerHook::Uninstall() {
    cacheStop_.store(true);
    if (cacheWakeEvent_) {
        SetEvent(cacheWakeEvent_);
    }
    if (cacheThread_.joinable()) {
        cacheThread_.join();
    }
    if (inExplorerProcess_) {
        RemoveTraySubclassSafe();
    }
    if (kbHook_) {
        UnhookWindowsHookEx(kbHook_);
        kbHook_ = nullptr;
    }
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
    if (trampolineHook_) {
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
    if (s_instance == this) {
        s_instance = nullptr;
    }
}

void ExplorerHook::RefreshStartButtonCache() {
    if (cacheWakeEvent_ && !cacheStop_.load()) {
        SetEvent(cacheWakeEvent_);
    }
}

void ExplorerHook::CacheWorkerProc() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    Microsoft::WRL::ComPtr<IUIAutomation> uia;
    Microsoft::WRL::ComPtr<IUIAutomationCondition> startIdCond;
    Microsoft::WRL::ComPtr<IUIAutomationCondition> startNameCond;
    Microsoft::WRL::ComPtr<IUIAutomationCondition> interactiveOrCond;
    Microsoft::WRL::ComPtr<IUIAutomationCondition> trayFrameCond;

    if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia))) && uia) {
        VARIANT v{};
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(L"StartButton");
        uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, startIdCond.GetAddressOf());
        VariantClear(&v);

        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(L"Start");
        uia->CreatePropertyCondition(UIA_NamePropertyId, v, startNameCond.GetAddressOf());
        VariantClear(&v);

        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(L"SystemTrayFrame");
        uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, trayFrameCond.GetAddressOf());
        VariantClear(&v);

        const CONTROLTYPEID types[] = {
            UIA_ButtonControlTypeId,
            UIA_SplitButtonControlTypeId,
            UIA_MenuItemControlTypeId,
            UIA_EditControlTypeId,
            UIA_CheckBoxControlTypeId,
        };
        Microsoft::WRL::ComPtr<IUIAutomationCondition> conds[std::size(types)];
        IUIAutomationCondition* rawConds[std::size(types)]{};
        int condCount = 0;
        for (CONTROLTYPEID ct : types) {
            VARIANT vt{};
            VariantInit(&vt);
            vt.vt = VT_I4;
            vt.lVal = ct;
            if (SUCCEEDED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, vt, conds[condCount].GetAddressOf())) &&
                conds[condCount]) {
                rawConds[condCount] = conds[condCount].Get();
                ++condCount;
            }
            VariantClear(&vt);
        }
        if (condCount > 0) {
            uia->CreateOrConditionFromNativeArray(rawConds, condCount, interactiveOrCond.GetAddressOf());
        }
    }

    bool firstPass = true;
    while (!cacheStop_.load()) {
        if (!firstPass) {
            const DWORD waitRes = WaitForSingleObject(cacheWakeEvent_, 10000);
            if (cacheStop_.load()) break;
            if (waitRes == WAIT_OBJECT_0) {
                // Coalesce bursts of taskbar layout/icon changes off the UI thread.
                for (int i = 0; i < 4 && !cacheStop_.load(); ++i) {
                    Sleep(20);
                }
                if (cacheStop_.load()) break;
                ResetEvent(cacheWakeEvent_);
            } else {
                // On passive fallback ticks, skip UIA probing if a fullscreen game/app is active.
                QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
                if (SUCCEEDED(SHQueryUserNotificationState(&quns)) &&
                    (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_BUSY)) {
                    continue;
                }
            }
        }
        firstPass = false;
        if (!uia) continue;

        std::vector<HWND> trayHwnds;
        if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
            trayHwnds.push_back(primary);
        }
        HWND sec = nullptr;
        while ((sec = FindWindowExW(nullptr, sec, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
            trayHwnds.push_back(sec);
        }
        if (trayHwnds.empty()) continue;

        std::vector<CachedStartButton> fresh;
        fresh.reserve(trayHwnds.size());
        for (HWND tray : trayHwnds) {
            if (cacheStop_.load()) break;
            RECT trayRc{};
            GetWindowRect(tray, &trayRc);
            RECT startRc{};
            if (FindStartButtonRectForTray(uia.Get(), startIdCond.Get(), startNameCond.Get(), tray, startRc)) {
                CachedStartButton entry;
                entry.trayHwnd = tray;
                entry.trayRectAtCapture = trayRc;
                entry.buttonRect = RECT{
                    startRc.left - 1,
                    std::min(startRc.top, trayRc.top),
                    startRc.right + 1,
                    std::max(startRc.bottom, trayRc.bottom)
                };
                CollectInteractiveRectsForTray(
                    uia.Get(), interactiveOrCond.Get(), trayFrameCond.Get(), tray, entry.interactiveRects);
                entry.interactiveRects.push_back(entry.buttonRect);
                fresh.push_back(std::move(entry));
            }
        }

        if (!fresh.empty() && !cacheStop_.load()) {
            std::lock_guard<std::mutex> lock(cacheMutex_);
            startButtons_ = std::move(fresh);
        }
    }

    trayFrameCond.Reset();
    interactiveOrCond.Reset();
    startNameCond.Reset();
    startIdCond.Reset();
    uia.Reset();
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

POINT ExplorerHook::GetPrimaryTaskbarAnchorPoint() const {
    {
        std::lock_guard<std::mutex> lock(cacheMutex_);
        if (!startButtons_.empty()) {
            const RECT& r = startButtons_[0].buttonRect;
            return POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        }
    }
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        RECT r{};
        if (GetWindowRect(primary, &r)) {
            return POINT{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        }
    }
    POINT pt{};
    GetCursorPos(&pt);
    return pt;
}

void ExplorerHook::InstallTraySubclassSafe() {
    HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!primary) return;

    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(primary, &pid);
    if (tid == 0 || pid != GetCurrentProcessId()) return;

    subclassedTray_ = primary;
    trayThreadId_ = tid;

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ExplorerHook::TrampolineGetMsgProc),
        &hMod);

    ResetEvent(subclassAckEvent_);
    trampolineHook_ = SetWindowsHookExW(WH_GETMESSAGE, &ExplorerHook::TrampolineGetMsgProc, hMod, tid);
    if (trampolineHook_) {
        PostMessageW(primary, msgInstallSubclass_, 0, 0);
        WaitForSingleObject(subclassAckEvent_, 1500);
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
    }
}

void ExplorerHook::RemoveTraySubclassSafe() {
    if (!subclassInstalled_ || !subclassedTray_ || !IsWindow(subclassedTray_)) {
        subclassInstalled_ = false;
        return;
    }

    HMODULE hMod = nullptr;
    GetModuleHandleExW(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&ExplorerHook::TrampolineGetMsgProc),
        &hMod);

    ResetEvent(subclassAckEvent_);
    trampolineHook_ = SetWindowsHookExW(WH_GETMESSAGE, &ExplorerHook::TrampolineGetMsgProc, hMod, trayThreadId_);
    if (trampolineHook_) {
        PostMessageW(subclassedTray_, msgRemoveSubclass_, 0, 0);
        WaitForSingleObject(subclassAckEvent_, 1500);
        UnhookWindowsHookEx(trampolineHook_);
        trampolineHook_ = nullptr;
        Sleep(25);
    }
    subclassedTray_ = nullptr;
}

LRESULT CALLBACK ExplorerHook::TrampolineGetMsgProc(int nCode, WPARAM wParam, LPARAM lParam) {
    ExplorerHook* self = s_instance;
    if (nCode >= 0 && self && lParam) {
        MSG* msg = reinterpret_cast<MSG*>(lParam);
        if (msg->hwnd == self->subclassedTray_) {
            if (msg->message == self->msgInstallSubclass_) {
                if (!self->subclassInstalled_) {
                    if (SetWindowSubclass(self->subclassedTray_, &ExplorerHook::TraySubclassProc,
                                          kTraySubclassId, reinterpret_cast<DWORD_PTR>(self))) {
                        self->subclassInstalled_ = true;
                    }
                }
                SetEvent(self->subclassAckEvent_);
            } else if (msg->message == self->msgRemoveSubclass_) {
                if (self->subclassInstalled_) {
                    RemoveWindowSubclass(self->subclassedTray_, &ExplorerHook::TraySubclassProc, kTraySubclassId);
                    self->subclassInstalled_ = false;
                }
                SetEvent(self->subclassAckEvent_);
            }
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK ExplorerHook::TraySubclassProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {

    auto* self = reinterpret_cast<ExplorerHook*>(dwRefData);
    if (self && self->menuHwnd_) {
        if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_TASKLIST && self->startMenuEnabled_.load()) {
            const POINT anchor = self->GetPrimaryTaskbarAnchorPoint();
            PostMessageW(self->menuHwnd_, WM_APP_TOGGLE_START, 0, MAKELPARAM(anchor.x, anchor.y));
            return 0;
        }
        if (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE) {
            // Schedule lazy refresh by clearing or letting timer refresh
        }
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(hwnd, &ExplorerHook::TraySubclassProc, uIdSubclass);
            self->subclassInstalled_ = false;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK ExplorerHook::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    ExplorerHook* self = s_instance;
    if (nCode == HC_ACTION && self && self->menuHwnd_) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);

        // Ignore our own synthetic input events
        if (kb->dwExtraInfo == kInjectedInputTag || kb->vkCode == 0xE8) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }

        const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        const bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

        // Dismiss standalone taskbar context popup on Escape
        if (kb->vkCode == VK_ESCAPE && isKeyDown &&
            self->contextHwnd_ && IsWindowVisible(self->contextHwnd_) && !IsWindowVisible(self->menuHwnd_)) {
            PostMessageW(self->menuHwnd_, WM_APP_DISMISS_POPUPS, 0, 0);
            return 1;
        }

        // Intercept Ctrl+Esc
        if (kb->vkCode == VK_ESCAPE && self->startMenuEnabled_.load()) {
            if (isKeyDown &&
                (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
                !(GetAsyncKeyState(VK_SHIFT) & 0x8000) &&
                !(GetAsyncKeyState(VK_MENU) & 0x8000)) {
                self->suppressCtrlEscUp_ = true;
                const POINT anchor = self->GetPrimaryTaskbarAnchorPoint();
                PostMessageW(self->menuHwnd_, WM_APP_TOGGLE_START, 0, MAKELPARAM(anchor.x, anchor.y));
                return 1;
            }
            if (isKeyUp && self->suppressCtrlEscUp_) {
                self->suppressCtrlEscUp_ = false;
                return 1;
            }
        }

        const bool isWinKey = (kb->vkCode == VK_LWIN || kb->vkCode == VK_RWIN);
        if (isWinKey && self->startMenuEnabled_.load()) {
            if (isKeyDown) {
                if (!self->winKeyDown_) {
                    self->winKeyDown_ = true;
                    self->winKeyCode_ = kb->vkCode;
                    // If Shift/Ctrl/Alt is already held, treat as a combo rather than solo tap
                    const bool modHeld =
                        (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 ||
                        (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 ||
                        (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                    self->winComboUsed_ = modHeld;
                }
                return CallNextHookEx(nullptr, nCode, wParam, lParam);
            }
            if (isKeyUp && self->winKeyDown_ && kb->vkCode == self->winKeyCode_) {
                const bool soloTap = !self->winComboUsed_;
                const DWORD vk = self->winKeyCode_;
                self->winKeyDown_ = false;
                self->winComboUsed_ = false;
                self->winKeyCode_ = 0;

                if (soloTap) {
                    SendWinKeyMaskAndRelease(vk);
                    const POINT anchor = self->GetPrimaryTaskbarAnchorPoint();
                    PostMessageW(self->menuHwnd_, WM_APP_TOGGLE_START, 0, MAKELPARAM(anchor.x, anchor.y));
                    return 1;
                }
            }
        } else if (isKeyDown && self->winKeyDown_) {
            self->winComboUsed_ = true;
        }
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

LRESULT CALLBACK ExplorerHook::LowLevelMouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    ExplorerHook* self = s_instance;
    if (nCode == HC_ACTION && self && self->menuHwnd_) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        if ((ms->flags & LLMHF_INJECTED) != 0) {
            return CallNextHookEx(nullptr, nCode, wParam, lParam);
        }

        if (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN) {
            if (self->contextHwnd_ && IsWindowVisible(self->contextHwnd_)) {
                RECT ctxRc{};
                if (GetWindowRect(self->contextHwnd_, &ctxRc) && !PtInRect(&ctxRc, ms->pt)) {
                    PostMessageW(self->menuHwnd_, WM_APP_DISMISS_POPUPS, 0, 0);
                }
            }
        }

        if (wParam == WM_LBUTTONDOWN && self->startMenuEnabled_.load()) {
            HWND matchedTray = nullptr;
            {
                std::lock_guard<std::mutex> lock(self->cacheMutex_);
                for (const auto& entry : self->startButtons_) {
                    const RECT adjBtn = OffsetRectVerticallyToLiveTray(
                        entry.buttonRect, entry.trayRectAtCapture, entry.trayHwnd);
                    if (PtInRect(&adjBtn, ms->pt)) {
                        matchedTray = entry.trayHwnd;
                        break;
                    }
                }
            }

            if (matchedTray) {
                HWND under = WindowFromPoint(ms->pt);
                if (under && GetAncestor(under, GA_ROOT) == matchedTray) {
                    self->suppressNextLButtonUp_ = true;
                    // wParam = 1 signals taskbar Start button click -> always open bottom-anchored above taskbar
                    PostMessageW(self->menuHwnd_, WM_APP_TOGGLE_START, 1, MAKELPARAM(ms->pt.x, ms->pt.y));
                    return 1;
                }
            }
        } else if (wParam == WM_LBUTTONUP && self->suppressNextLButtonUp_) {
            self->suppressNextLButtonUp_ = false;
            return 1;
        } else if (wParam == WM_RBUTTONDOWN) {
            HWND under = WindowFromPoint(ms->pt);
            HWND rootUnder = under ? GetAncestor(under, GA_ROOT) : nullptr;
            if (rootUnder && (!self->visibleBarHitFn_ || self->visibleBarHitFn_(rootUnder, ms->pt))) {
                bool isEmptyTrayArea = false;
                {
                    std::lock_guard<std::mutex> lock(self->cacheMutex_);
                    for (const auto& entry : self->startButtons_) {
                        if (entry.trayHwnd == rootUnder && !entry.interactiveRects.empty()) {
                            bool hitInteractive = false;
                            for (const RECT& ir : entry.interactiveRects) {
                                const RECT adjIr = OffsetRectVerticallyToLiveTray(
                                    ir, entry.trayRectAtCapture, entry.trayHwnd);
                                if (PtInRect(&adjIr, ms->pt)) {
                                    hitInteractive = true;
                                    break;
                                }
                            }
                            if (!hitInteractive) {
                                isEmptyTrayArea = true;
                            }
                            break;
                        }
                    }
                }
                if (isEmptyTrayArea) {
                    self->suppressNextRButtonUp_ = true;
                    return 1;
                }
            }
        } else if (wParam == WM_RBUTTONUP && self->suppressNextRButtonUp_) {
            self->suppressNextRButtonUp_ = false;
            PostMessageW(self->menuHwnd_, WM_APP_TASKBAR_CONTEXT, 0, MAKELPARAM(ms->pt.x, ms->pt.y));
            return 1;
        } else if (wParam == WM_MOUSEWHEEL && self->scrollVolumeEnabled_.load()) {
            const bool popupOpen =
                (self->menuHwnd_ && IsWindowVisible(self->menuHwnd_)) ||
                (self->contextHwnd_ && IsWindowVisible(self->contextHwnd_));
            if (!popupOpen) {
                HWND under = WindowFromPoint(ms->pt);
                HWND rootUnder = under ? GetAncestor(under, GA_ROOT) : nullptr;
                if (rootUnder) {
                    wchar_t cls[64]{};
                    if (GetClassNameW(rootUnder, cls, static_cast<int>(std::size(cls))) > 0 &&
                        (wcscmp(cls, L"Shell_TrayWnd") == 0 ||
                         wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                         wcscmp(cls, kTaskbarBackdropWindowClass) == 0)) {
                        if (self->visibleBarHitFn_ && !self->visibleBarHitFn_(rootUnder, ms->pt)) {
                            return CallNextHookEx(nullptr, nCode, wParam, lParam);
                        }
                        const short delta = static_cast<short>(HIWORD(ms->mouseData));
                        if (delta != 0) {
                            PostMessageW(self->menuHwnd_, WM_APP_VOLUME_STEP,
                                         static_cast<WPARAM>(delta > 0 ? 1 : -1), 0);
                            return 1;
                        }
                    }
                }
            }
        }
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

} // namespace nsm
