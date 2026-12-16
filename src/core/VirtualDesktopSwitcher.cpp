#include "VirtualDesktopSwitcher.h"

#include <dwmapi.h>
#include <hidusage.h>

#include <cwchar>
#include <string>

#include "core/VirtualDesktopHelper.h"
#include "util/Log.h"
#include "util/Utils.h"

namespace {

constexpr wchar_t kInputWindowClass[] = L"VirtualDesktopSwitcherInputClass";

struct FindWindowCtx {
    HMONITOR hMonitor; // nullptr = 跳过
    HWND     foundWindow;
};

bool IsValidTopWindow(HWND hwnd) {
    if (IsWindowVisible(hwnd) == 0) { return false; }
    if ((GetWindowLong(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0) { return false; }

    std::array<wchar_t, 256> title{};
    if (GetWindowTextW(hwnd, title.data(), static_cast<int>(title.size())) == 0) { return false; }

    BOOL       cloaked   = FALSE;
    const bool isCloaked = SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) != FALSE
                           && cloaked != FALSE;
    return !isCloaked;
}

BOOL CALLBACK FindTopWndProc(HWND hwnd, LPARAM lParam) {
    auto *ctx = LParamToPtr<FindWindowCtx>(lParam);
    if (!IsValidTopWindow(hwnd)) { return TRUE; }
    if (IsIconic(hwnd) != 0) { return TRUE; }
    if (ctx->hMonitor != nullptr) {
        RECT wr;
        GetWindowRect(hwnd, &wr);
        if (MonitorFromRect(&wr, MONITOR_DEFAULTTONULL) != ctx->hMonitor) { return TRUE; }
    }
    if (ctx->foundWindow == nullptr) {
        ctx->foundWindow = hwnd;
    }
    return TRUE;
}

HWND FindTopWindowOnMonitor(HMONITOR hMon) {
    if (hMon == nullptr) { return nullptr; }
    FindWindowCtx ctx = {.hMonitor = hMon, .foundWindow = nullptr};
    EnumWindows(FindTopWndProc, PtrToLParam(&ctx));
    return ctx.foundWindow;
}

bool IsWindowClass(HWND hwnd, const wchar_t *className) {
    if (hwnd == nullptr || IsWindow(hwnd) == 0) { return false; }
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(sizeof(cls) / sizeof(cls[0]))) == 0) { return false; }
    return std::wcscmp(cls, className) == 0;
}

} // namespace

VirtualDesktopSwitcher           *VirtualDesktopSwitcher::s_active            = nullptr;
std::atomic<uint8_t>              VirtualDesktopSwitcher::s_modMask{static_cast<uint8_t>(ModMask::Alt)};
uint8_t                           VirtualDesktopSwitcher::s_prevDesktopKey    = VK_OEM_3;
uint8_t                           VirtualDesktopSwitcher::s_pinAllDesktopsKey = 'D';
std::array<uint8_t, kMaxDesktops> VirtualDesktopSwitcher::s_desktopKeys       = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

VirtualDesktopSwitcher::VirtualDesktopSwitcher()
    : m_pVDeskHelper(std::make_unique<VirtualDesktopHelper>()) {
    s_active = this;
}

VirtualDesktopSwitcher::~VirtualDesktopSwitcher() {
    UninstallHook();
    s_active = nullptr;
}

const wchar_t *VirtualDesktopSwitcher::ReorderReasonName(ReorderReason reason) {
    switch (reason) {
    case ReorderReason::Manual: return L"manual";
    case ReorderReason::RdpForeground: return L"rdp-foreground";
    case ReorderReason::RdpDelayed: return L"rdp-delayed";
    case ReorderReason::VkFFHint: return L"vkff-hint";
    case ReorderReason::Liveness: return L"liveness";
    case ReorderReason::RetryAfterError: return L"retry-after-error";
    case ReorderReason::RdpAfterActivation: return L"rdp-after-activation";
    }
    return L"unknown";
}

bool VirtualDesktopSwitcher::IsRdpClientWindow(HWND hwnd) {
    if (hwnd == nullptr || IsWindow(hwnd) == 0) { return false; }
    if (IsWindowClass(hwnd, L"TscShellContainerClass")) { return true; }

    const HWND root = GetAncestor(hwnd, GA_ROOT);
    if (root != nullptr && root != hwnd && IsWindowClass(root, L"TscShellContainerClass")) { return true; }

    const HWND rootOwner = GetAncestor(hwnd, GA_ROOTOWNER);
    return rootOwner != nullptr && rootOwner != root && IsWindowClass(rootOwner, L"TscShellContainerClass");
}

LRESULT CALLBACK VirtualDesktopSwitcher::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION || s_active == nullptr) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    VirtualDesktopSwitcher *self = s_active;
    self->m_hookSeen++;

    const auto *pKeyboard = LParamToPtr<const KBDLLHOOKSTRUCT>(lParam);
    const uint32_t vk     = pKeyboard->vkCode;

    // vkCode 0xFF 是 mstsc 安装钩子时发出的提示事件；只作为重排请求，不在回调里做任何重活。
    if (vk == 0xFF) {
        self->m_vkffCount++;
        if (!self->m_vkffHintQueued) {
            self->m_vkffHintQueued = true;
            HWND inputHwnd = self->m_inputHwnd.load(std::memory_order_relaxed);
            if (inputHwnd != nullptr) {
                PostMessageW(inputHwnd, static_cast<UINT>(InputMessage::Reorder),
                             static_cast<WPARAM>(ReorderReason::VkFFHint), 0);
            }
        }
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    const bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool isKeyUp   = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    if (!isKeyDown && !isKeyUp) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    if (vk < self->m_suppressedVk.size()) {
        if (isKeyDown) {
            self->UpdateModifiersFromKey(static_cast<uint8_t>(vk), true);

            // 已消费的热键自动重复：继续吞掉，避免重复触发切桌面。
            // 若 keyup 丢失（例如安全桌面/UAC 切换），超时后允许状态自愈。
            if (self->m_suppressedVk[vk] != 0) {
                if (pKeyboard->time - self->m_suppressedTick[vk] <= 5000) {
                    self->m_autoRepeatCount++;
                    return 1;
                }
                self->m_suppressedVk[vk]   = 0;
                self->m_suppressedTick[vk] = 0;
            }

            const ModMask expected = static_cast<ModMask>(s_modMask.load(std::memory_order_relaxed));
            const ModMask held     = self->CurrentModifiers(*pKeyboard);
            if (held != ModMask::None && held == expected && self->DispatchHotkey(static_cast<uint8_t>(vk), held)) {
                self->m_suppressedVk[vk]     = 1;
                self->m_suppressedTick[vk]   = pKeyboard->time;
                self->m_suppressedCount++;
                return 1;
            }
        } else {
            self->UpdateModifiersFromKey(static_cast<uint8_t>(vk), false);

            // 成对吞掉被消费热键的抬起事件，避免 mstsc 收到孤儿 keyup。
            if (self->m_suppressedVk[vk] != 0) {
                self->m_suppressedVk[vk]   = 0;
                self->m_suppressedTick[vk] = 0;
                return 1;
            }
        }
    } else if (isKeyDown) {
        self->UpdateModifiersFromKey(static_cast<uint8_t>(vk), true);
    } else {
        self->UpdateModifiersFromKey(static_cast<uint8_t>(vk), false);
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void VirtualDesktopSwitcher::UpdateModifiersFromKey(uint8_t vk, bool down) {
    bool *slot     = nullptr;
    bool  changed  = false;

    switch (vk) {
    case VK_LSHIFT: slot = &m_lShift; break;
    case VK_RSHIFT: slot = &m_rShift; break;
    case VK_SHIFT: slot = &m_genericShift; break;
    case VK_LCONTROL: slot = &m_lCtrl; break;
    case VK_RCONTROL: slot = &m_rCtrl; break;
    case VK_CONTROL: slot = &m_genericCtrl; break;
    case VK_LMENU: slot = &m_lAlt; break;
    case VK_RMENU: slot = &m_rAlt; break;
    case VK_MENU: slot = &m_genericAlt; break;
    case VK_LWIN: slot = &m_lWin; break;
    case VK_RWIN: slot = &m_rWin; break;
    default: break;
    }

    if (slot != nullptr) {
        changed = (*slot != down);
        *slot   = down;
        // A modifier state transition starts/ends a chord. Clear any stale
        // per-key suppression left behind by a lost keyup (for example when the
        // desktop switch or mstsc taking the hook briefly swallowed the keyup).
        // Without this, the next press of the same hotkey key is mistaken for
        // auto-repeat and swallowed without switching desktops.
        if (changed) {
            m_suppressedVk.fill(0);
            m_suppressedTick.fill(0);
        }
    }
}

ModMask VirtualDesktopSwitcher::CurrentModifiers(const KBDLLHOOKSTRUCT &key) const {
    ModMask held = ModMask::None;
    if (m_lAlt || m_rAlt || m_genericAlt || (key.flags & LLKHF_ALTDOWN) != 0) { held |= ModMask::Alt; }
    if (m_lCtrl || m_rCtrl || m_genericCtrl) { held |= ModMask::Ctrl; }
    if (m_lShift || m_rShift || m_genericShift) { held |= ModMask::Shift; }
    if (m_lWin || m_rWin) { held |= ModMask::Win; }
    return held;
}

bool VirtualDesktopSwitcher::DispatchHotkey(uint8_t vk, ModMask /*held*/) {
    if (m_hwnd == nullptr) { return false; }

    for (int i = 0; i < kMaxDesktops; ++i) {
        if (vk == s_desktopKeys.at(i)) {
            return PostMessageW(m_hwnd, WM_SWITCH_DESKTOP, static_cast<WPARAM>(i), 0) != 0;
        }
    }

    if (vk == s_prevDesktopKey) {
        return PostMessageW(m_hwnd, WM_SWITCH_PREV_DESKTOP, 0, 0) != 0;
    }

    if (vk == s_pinAllDesktopsKey) {
        return PostMessageW(m_hwnd, WM_TOGGLE_PIN_ALL_DESKTOPS, 0, 0) != 0;
    }

    return false;
}

void VirtualDesktopSwitcher::ResetInputState() {
    // Only used on system resume / reinstall, where no hotkey is being pressed.
    m_lShift = m_rShift = m_genericShift = false;
    m_lCtrl = m_rCtrl = m_genericCtrl = false;
    m_lAlt = m_rAlt = m_genericAlt = false;
    m_lWin = m_rWin = false;
    m_suppressedVk.fill(0);
    m_suppressedTick.fill(0);
}

void VirtualDesktopSwitcher::ForwardRawCtrlState() {
    const bool ctrl = m_rawLCtrl || m_rawRCtrl || m_rawGenericCtrl;
    if (ctrl == m_rawCtrlReported) { return; }
    m_rawCtrlReported = ctrl;
    if (m_hwnd != nullptr) {
        PostMessageW(m_hwnd, WM_VDS_RAW_CTRL_STATE, ctrl ? 1 : 0, 0);
    }
}

void VirtualDesktopSwitcher::OnInputRaw(HRAWINPUT hRaw) {
    RAWINPUT raw{};
    UINT     size = sizeof(raw);
    const UINT got = GetRawInputData(hRaw, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
    if (got == static_cast<UINT>(-1) || got == 0) { return; }
    if (raw.header.dwType != RIM_TYPEKEYBOARD) { return; }

    m_rawSeen++;

    const RAWKEYBOARD &kb   = raw.data.keyboard;
    const bool         down = (kb.Flags & RI_KEY_BREAK) == 0;
    bool               ctrlChanged = false;

    switch (kb.VKey) {
    case VK_LCONTROL:
        m_rawLCtrl = down;
        ctrlChanged = true;
        break;
    case VK_RCONTROL:
        m_rawRCtrl = down;
        ctrlChanged = true;
        break;
    case VK_CONTROL:
        m_rawGenericCtrl = down;
        ctrlChanged = true;
        break;
    default: break;
    }
    if (ctrlChanged) { ForwardRawCtrlState(); }
}

void VirtualDesktopSwitcher::HandleInputReorderMessage(WPARAM reason, LPARAM delayMs) {
    const auto r = static_cast<ReorderReason>(reason);
    if (r == ReorderReason::VkFFHint) { m_vkffHintQueued = false; }

    const ULONGLONG now = GetTickCount64();
    const ULONGLONG delay = (delayMs > 0) ? static_cast<ULONGLONG>(delayMs) : 0;
    const ULONGLONG due = now + delay;

    if (m_pendingReorderDue == 0 || due < m_pendingReorderDue) {
        if (m_pendingReorderDue != 0) { m_reorderMerged++; }
        m_pendingReorderDue = due;
        m_pendingReason     = r;
    } else {
        m_reorderMerged++;
    }

    ProcessPendingReorder();
}

void VirtualDesktopSwitcher::ProcessPendingReorder() {
    if (m_pendingReorderDue == 0) { return; }

    const ULONGLONG now = GetTickCount64();
    if (now < m_pendingReorderDue) { return; }

    // An RDP client re-installs its own low-level hook while being activated; the
    // post-activation reorder must take effect immediately rather than wait for the
    // normal cooldown, otherwise hotkeys pressed right after switching to the RDP
    // desktop are swallowed by mstsc's hook.
    if (m_pendingReason != ReorderReason::RdpAfterActivation
        && m_lastReorderTick != 0 && now - m_lastReorderTick < kReorderCooldownMs) {
        m_pendingReorderDue = m_lastReorderTick + kReorderCooldownMs;
        return;
    }

    DoHookReorder(m_pendingReason);
}

void VirtualDesktopSwitcher::DoHookReorder(ReorderReason reason) {
    // Install the new hook BEFORE removing the old one. Unhooking first leaves a
    // short window where no hook is active; input occurring there (especially a
    // hotkey keyup) would be missed and leave the suppression state stuck.
    HHOOK newHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    m_lastReorderTick = GetTickCount64();
    m_reorderCount++;
    m_pendingReorderDue = 0;

    if (newHook == nullptr) {
        const DWORD err = GetLastError();
        Log(L"[ERROR] WH_KEYBOARD_LL reorder failed (reason=" + std::wstring(ReorderReasonName(reason))
            + L", err=" + std::to_wstring(err) + L")");
        m_pendingReorderDue = m_lastReorderTick + 1000;
        m_pendingReason     = ReorderReason::RetryAfterError;
        return;
    }

    HHOOK oldHook = m_hHook;
    m_hHook       = newHook;
    if (oldHook != nullptr) { UnhookWindowsHookEx(oldHook); }

    Log(L"[INFO] WH_KEYBOARD_LL reordered on input thread (reason=" + std::wstring(ReorderReasonName(reason))
        + L", total=" + std::to_wstring(m_reorderCount)
        + L", merged=" + std::to_wstring(m_reorderMerged) + L")");
}

void VirtualDesktopSwitcher::OnInputTimer() {
    const ULONGLONG now = GetTickCount64();

    // 比较钩子回调计数与 Raw Input 计数：Raw Input 仍活跃但钩子完全没有收到事件，
    // 说明钩子已被系统静默摘除或被 mstsc 的钩子挡住，此时才请求一次受控重排。
    const uint64_t raw  = m_rawSeen;
    const uint64_t hook = m_hookSeen;
    const uint64_t dRaw  = raw - m_lastGuardRaw;
    const uint64_t dHook = hook - m_lastGuardHook;
    m_lastGuardRaw  = raw;
    m_lastGuardHook = hook;

    if (dHook > 0) {
        m_rawWhileStalled = 0;
    } else if (dRaw > 0) {
        m_rawWhileStalled += dRaw;
        if (m_rawWhileStalled >= 2 && m_hHook != nullptr && m_pendingReorderDue == 0) {
            m_rawWhileStalled = 0;
            Log(L"[WARN] Input hook liveness mismatch (raw=" + std::to_wstring(m_rawSeen)
                + L", hook=" + std::to_wstring(m_hookSeen) + L"), requesting reorder");
            HandleInputReorderMessage(static_cast<WPARAM>(ReorderReason::Liveness), 0);
        }
    }

    ProcessPendingReorder();

    if (now - m_lastStatsLogTick >= 10000) {
        const bool changed = (m_hookSeen != m_statsHook) || (m_rawSeen != m_statsRaw)
                             || (m_vkffCount != m_statsVkff) || (m_reorderCount != m_statsReorder);
        if (changed || now - m_lastStatsLogTick >= 60000) {
            Log(L"[DEBUG] Input heartbeat: hook=" + std::to_wstring(m_hookSeen)
                + L" raw=" + std::to_wstring(m_rawSeen)
                + L" vkff=" + std::to_wstring(m_vkffCount)
                + L" reorders=" + std::to_wstring(m_reorderCount)
                + L" merged=" + std::to_wstring(m_reorderMerged)
                + L" suppressed=" + std::to_wstring(m_suppressedCount)
                + L" autoRepeat=" + std::to_wstring(m_autoRepeatCount));
            m_statsHook    = m_hookSeen;
            m_statsRaw     = m_rawSeen;
            m_statsVkff    = m_vkffCount;
            m_statsReorder = m_reorderCount;
            m_lastStatsLogTick = now;
        }
    }
}

LRESULT CALLBACK VirtualDesktopSwitcher::InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        return TRUE;
    }

    auto *self = GetWndUserData<VirtualDesktopSwitcher>(hwnd);
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_INPUT:
        self->OnInputRaw(reinterpret_cast<HRAWINPUT>(lParam)); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
        break;

    case WM_TIMER:
        if (wParam == kInputGuardTimerId) {
            self->OnInputTimer();
            return 0;
        }
        break;

    case static_cast<UINT>(InputMessage::Reorder):
        self->HandleInputReorderMessage(wParam, lParam);
        return 0;

    case static_cast<UINT>(InputMessage::ResetState):
        self->ResetInputState();
        return 0;

    case static_cast<UINT>(InputMessage::Quit): {
        KillTimer(hwnd, kInputGuardTimerId);
        if (self->m_hHook != nullptr) {
            UnhookWindowsHookEx(self->m_hHook);
            self->m_hHook = nullptr;
            Log(L"[INFO] Input thread stopping; WH_KEYBOARD_LL unhooked");
        }
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = HID_USAGE_PAGE_GENERIC;
        rid.usUsage     = HID_USAGE_GENERIC_KEYBOARD;
        rid.dwFlags     = RIDEV_REMOVE;
        rid.hwndTarget  = nullptr;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        DestroyWindow(hwnd);
        PostQuitMessage(0);
        return 0;
    }

    case WM_DESTROY:
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void VirtualDesktopSwitcher::RunInputThread() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);

    WNDCLASSW existing{};
    if (GetClassInfoW(hInst, kInputWindowClass, &existing) == 0) {
        WNDCLASSW wc{};
        wc.lpfnWndProc   = InputWndProc;
        wc.hInstance     = hInst;
        wc.lpszClassName = kInputWindowClass;
        if (RegisterClassW(&wc) == 0) {
            Log(L"[ERROR] Failed to register input window class");
            m_inputStartOk = false;
            if (m_inputReadyEvent != nullptr) { SetEvent(m_inputReadyEvent); }
            return;
        }
    }

    HWND hwnd = CreateWindowExW(0, kInputWindowClass, L"VDS-Input", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, hInst, this);
    if (hwnd == nullptr) {
        Log(L"[ERROR] Failed to create input window (err=" + std::to_wstring(GetLastError()) + L")");
        m_inputStartOk = false;
        if (m_inputReadyEvent != nullptr) { SetEvent(m_inputReadyEvent); }
        return;
    }

    m_inputHwnd.store(hwnd, std::memory_order_release);

    m_rawLCtrl        = (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0;
    m_rawRCtrl        = (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0;
    m_rawGenericCtrl  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    m_rawCtrlReported = m_rawLCtrl || m_rawRCtrl || m_rawGenericCtrl;

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = HID_USAGE_PAGE_GENERIC;
    rid.usUsage     = HID_USAGE_GENERIC_KEYBOARD;
    rid.dwFlags     = RIDEV_INPUTSINK;
    rid.hwndTarget  = hwnd;
    const bool rawOk = RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE;
    if (!rawOk) {
        Log(L"[ERROR] RegisterRawInputDevices(keyboard) failed (err=" + std::to_wstring(GetLastError()) + L")");
    }

    m_hHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, hInst, 0);
    if (m_hHook == nullptr) {
        Log(L"[ERROR] SetWindowsHookEx(WH_KEYBOARD_LL) on input thread failed (err="
            + std::to_wstring(GetLastError()) + L")");
        if (rawOk) {
            rid.dwFlags    = RIDEV_REMOVE;
            rid.hwndTarget = nullptr;
            RegisterRawInputDevices(&rid, 1, sizeof(rid));
        }
        DestroyWindow(hwnd);
        m_inputHwnd.store(nullptr, std::memory_order_release);
        m_inputStartOk = false;
        if (m_inputReadyEvent != nullptr) { SetEvent(m_inputReadyEvent); }
        return;
    }

    m_lastGuardRaw     = m_rawSeen;
    m_lastGuardHook    = m_hookSeen;
    m_lastStatsLogTick = GetTickCount64();
    SetTimer(hwnd, kInputGuardTimerId, kInputGuardIntervalMs, nullptr);
    m_inputStartOk = true;

    Log(L"[INFO] Dedicated input thread started; WH_KEYBOARD_LL installed on input thread"
        + std::wstring(rawOk ? L" (keyboard Raw Input active)" : L" (keyboard Raw Input unavailable)"));

    if (m_inputReadyEvent != nullptr) { SetEvent(m_inputReadyEvent); }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (m_hHook != nullptr) {
        UnhookWindowsHookEx(m_hHook);
        m_hHook = nullptr;
    }
    m_inputHwnd.store(nullptr, std::memory_order_release);
}

DWORD WINAPI VirtualDesktopSwitcher::InputThreadProc(LPVOID param) {
    auto *self = static_cast<VirtualDesktopSwitcher *>(param);
    if (self != nullptr) { self->RunInputThread(); }
    return 0;
}

void VirtualDesktopSwitcher::RequestHookReorder(ReorderReason reason, UINT delayMs) {
    HWND inputHwnd = m_inputHwnd.load(std::memory_order_acquire);
    if (inputHwnd != nullptr) {
        PostMessageW(inputHwnd, static_cast<UINT>(InputMessage::Reorder),
                     static_cast<WPARAM>(reason), static_cast<LPARAM>(delayMs));
    }
}

void VirtualDesktopSwitcher::RequestInputReset() {
    HWND inputHwnd = m_inputHwnd.load(std::memory_order_acquire);
    if (inputHwnd != nullptr) {
        PostMessageW(inputHwnd, static_cast<UINT>(InputMessage::ResetState), 0, 0);
    }
}

bool VirtualDesktopSwitcher::InstallHook(HWND hwnd) {
    if (m_inputThread != nullptr) { return true; }

    m_hwnd             = hwnd;
    m_inputStartOk     = false;
    m_inputReadyEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_inputReadyEvent == nullptr) {
        Log(L"[ERROR] Failed to create input thread ready event");
        return false;
    }

    m_inputThread = CreateThread(nullptr, 0, InputThreadProc, this, 0, nullptr);
    if (m_inputThread == nullptr) {
        Log(L"[ERROR] Failed to create input thread (err=" + std::to_wstring(GetLastError()) + L")");
        CloseHandle(m_inputReadyEvent);
        m_inputReadyEvent = nullptr;
        return false;
    }

    const DWORD waitResult = WaitForSingleObject(m_inputReadyEvent, 3000);
    CloseHandle(m_inputReadyEvent);
    m_inputReadyEvent = nullptr;

    if (waitResult != WAIT_OBJECT_0 || !m_inputStartOk) {
        Log(L"[ERROR] Input thread startup failed");
        HWND inputHwnd = m_inputHwnd.load(std::memory_order_acquire);
        if (inputHwnd != nullptr && waitResult == WAIT_TIMEOUT) {
            PostMessageW(inputHwnd, static_cast<UINT>(InputMessage::Quit), 0, 0);
        }
        WaitForSingleObject(m_inputThread, 1000);
        CloseHandle(m_inputThread);
        m_inputThread = nullptr;
        m_hwnd        = nullptr;
        return false;
    }

    if (m_hForegroundHook == nullptr) {
        m_hForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                            ForegroundEventProc, 0, 0,
                                            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (m_hForegroundHook == nullptr) {
            Log(L"[WARN] Failed to install foreground WinEvent hook");
        }
    }

    return true;
}

void VirtualDesktopSwitcher::UninstallHook() {
    if (m_hForegroundHook != nullptr) {
        UnhookWinEvent(m_hForegroundHook);
        m_hForegroundHook = nullptr;
    }

    if (m_inputThread != nullptr) {
        HWND inputHwnd = m_inputHwnd.load(std::memory_order_acquire);
        if (inputHwnd != nullptr) {
            PostMessageW(inputHwnd, static_cast<UINT>(InputMessage::Quit), 0, 0);
        }
        const DWORD waitResult = WaitForSingleObject(m_inputThread, 2000);
        if (waitResult != WAIT_OBJECT_0) {
            Log(L"[WARN] Input thread exit timeout; terminating");
            TerminateThread(m_inputThread, 1);
        }
        CloseHandle(m_inputThread);
        m_inputThread = nullptr;
        m_hookSeen    = 0;
        m_rawSeen     = 0;
        m_hHook       = nullptr;
        m_inputHwnd.store(nullptr, std::memory_order_release);
    }

    m_hwnd = nullptr;
}

bool VirtualDesktopSwitcher::ReinstallHook() {
    if (m_inputThread == nullptr) { return false; }
    RequestInputReset();
    RequestHookReorder(ReorderReason::Manual, 0);
    return true;
}

void CALLBACK VirtualDesktopSwitcher::ForegroundEventProc(HWINEVENTHOOK /*hWinEventHook*/, DWORD event,
                                                          HWND hwnd, LONG /*idObject*/, LONG /*idChild*/,
                                                          DWORD /*dwEventThread*/, DWORD /*dwmsEventTime*/) {
    if (event == EVENT_SYSTEM_FOREGROUND && s_active != nullptr) {
        s_active->OnForegroundChanged(hwnd);
    }
}

void VirtualDesktopSwitcher::OnTopWindowActivated() {
    if (m_inputHwnd.load(std::memory_order_relaxed) == nullptr) { return; }
    if (!IsRdpClientWindow(GetForegroundWindow())) { return; }
    RequestHookReorder(ReorderReason::RdpAfterActivation, 0);
}

void VirtualDesktopSwitcher::OnForegroundChanged(HWND hwnd) {
    if (!IsRdpClientWindow(hwnd)) { return; }

    Log(L"[INFO] RDP foreground detected; scheduling controlled hook reorder");
    // Do not reset modifier state here: RDP activation commonly happens in the
    // middle of a hotkey still being held, and resetting would drop the next press.
    RequestHookReorder(ReorderReason::RdpForeground, 0);
    RequestHookReorder(ReorderReason::RdpDelayed, 450);
}

int VirtualDesktopSwitcher::GetDesktopCount() const {
    return m_pVDeskHelper ? m_pVDeskHelper->GetDesktopCount() : 0;
}

int VirtualDesktopSwitcher::GetCurrentDesktopIndex() const {
    return m_pVDeskHelper ? m_pVDeskHelper->GetCurrentDesktopIndex() : -1;
}

std::wstring VirtualDesktopSwitcher::GetCurrentDesktopName() const {
    return m_pVDeskHelper ? m_pVDeskHelper->GetCurrentDesktopName() : std::wstring{};
}

std::array<bool, kMaxDesktops> VirtualDesktopSwitcher::GetDesktopEmptyMask() const {
    return m_pVDeskHelper ? m_pVDeskHelper->GetDesktopEmptyMask() : std::array<bool, kMaxDesktops>{};
}

void VirtualDesktopSwitcher::RefreshCOM() {
    if (m_pVDeskHelper) { m_pVDeskHelper->Refresh(); }
}

void VirtualDesktopSwitcher::SwitchToDesktop(int index) {
    if (index < 0 || m_pVDeskHelper == nullptr) { return; }

    // 读取工作线程维护的当前桌面提示，避免在 UI 线程做同步 COM 查询；无提示时直接切换。
    if (m_hintCurrentDesktop >= 0 && m_hintCurrentDesktop != index) {
        m_previousDesktop = m_hintCurrentDesktop;
    }
    m_pVDeskHelper->SwitchToDesktop(index);
    m_hintCurrentDesktop = index;
}

void VirtualDesktopSwitcher::SwitchToPreviousDesktop() {
    if (m_previousDesktop >= 0) {
        SwitchToDesktop(m_previousDesktop);
    }
}

void VirtualDesktopSwitcher::MoveWindowToDesktop(HWND hwnd, int targetIndex) {
    if (hwnd == nullptr || m_pVDeskHelper == nullptr) { return; }
    m_pVDeskHelper->MoveWindowToDesktop(hwnd, targetIndex);
}

void VirtualDesktopSwitcher::PinWindow(HWND hwnd) const {
    if (hwnd == nullptr || m_pVDeskHelper == nullptr) { return; }
    m_pVDeskHelper->PinWindow(hwnd);
}

void VirtualDesktopSwitcher::UnpinWindow(HWND hwnd) const {
    if (hwnd == nullptr || m_pVDeskHelper == nullptr) { return; }
    m_pVDeskHelper->UnpinWindow(hwnd);
}

bool VirtualDesktopSwitcher::IsWindowPinned(HWND hwnd) const {
    if (hwnd == nullptr || m_pVDeskHelper == nullptr) { return false; }
    return m_pVDeskHelper->IsWindowPinned(hwnd);
}

void VirtualDesktopSwitcher::SetPinByApp(bool use) {
    if (m_pVDeskHelper) { m_pVDeskHelper->SetPinByApp(use); }
}

bool VirtualDesktopSwitcher::ActivateTopWindowOnMonitor(HMONITOR hMon) {
    if (hMon == nullptr) {
        POINT pt;
        GetCursorPos(&pt);
        hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
        if (hMon == nullptr) {
            Log(L"[DEBUG] ActivateTopWindowOnMonitor: no monitor");
            return false;
        }
    }

    INPUT input{
        .type = INPUT_MOUSE,
        .mi   = {.dwFlags = MOUSEEVENTF_MOVE},
    };
    SendInput(1, &input, sizeof(input));

    HWND hwnd = FindTopWindowOnMonitor(hMon);
    if (hwnd == nullptr || hwnd == GetShellWindow()) {
        Log(L"[DEBUG] ActivateTopWindowOnMonitor: no window");
        return false;
    }

    // 只做一次非阻塞尝试；调用方用异步定时器负责重试，避免 Sleep 阻塞 UI / 钩子线程。
    ActivateWindow(hwnd);
    if (GetForegroundWindow() == hwnd) {
        SendInput(1, &input, sizeof(input));
        Log(L"[DEBUG] ActivateTopWindowOnMonitor: " + GetWindowTitle(hwnd));
        return true;
    }
    Log(L"[DEBUG] ActivateTopWindowOnMonitor: not foreground for " + GetWindowTitle(hwnd));
    return false;
}