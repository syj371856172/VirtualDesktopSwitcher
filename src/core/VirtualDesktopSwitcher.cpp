#include "VirtualDesktopSwitcher.h"

#include <dwmapi.h>

#include <cwchar>
#include <string>

#include "core/VirtualDesktopHelper.h"
#include "util/Log.h"
#include "util/Utils.h"

namespace {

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

} // namespace

VirtualDesktopSwitcher           *VirtualDesktopSwitcher::s_active            = nullptr;
ModMask                           VirtualDesktopSwitcher::s_modMask           = ModMask::Alt;
uint8_t                           VirtualDesktopSwitcher::s_prevDesktopKey    = VK_OEM_3;
uint8_t                           VirtualDesktopSwitcher::s_pinAllDesktopsKey = 'D';
std::array<uint8_t, kMaxDesktops> VirtualDesktopSwitcher::s_desktopKeys       = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};

VirtualDesktopSwitcher::VirtualDesktopSwitcher()
    : m_pVDeskHelper(std::make_unique<VirtualDesktopHelper>()) {
    s_active = this;
}

VirtualDesktopSwitcher::~VirtualDesktopSwitcher() {
    s_active = nullptr;
    UninstallHook();
}

LRESULT CALLBACK VirtualDesktopSwitcher::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode != HC_ACTION || s_active == nullptr) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    if (wParam != WM_KEYDOWN && wParam != WM_SYSKEYDOWN) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    const auto *pKeyboard = LParamToPtr<const KBDLLHOOKSTRUCT>(lParam);

    // 某些情况下（例如 RDP 客户端钩子排到前面时）系统会以 vkCode=0xFF 提示低级键盘钩子被占用，
    // 这时尽快把本程序的钩子重新挂到钩子链最前面。
    if (pKeyboard->vkCode == 0xFF) {
        if (!s_active->m_rdpHintPending) {
            s_active->m_rdpHintPending = true;
            if (s_active->m_hwnd != nullptr) {
                PostMessageW(s_active->m_hwnd, WM_RDP_HOOK_HINT, 0, 0);
            }
        }
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    const bool alt   = (pKeyboard->flags & LLKHF_ALTDOWN) != 0 || (static_cast<UINT>(GetAsyncKeyState(VK_MENU)) & 0x8000u) != 0;
    const bool ctrl  = (static_cast<UINT>(GetAsyncKeyState(VK_CONTROL)) & 0x8000u) != 0;
    const bool shift = (static_cast<UINT>(GetAsyncKeyState(VK_SHIFT)) & 0x8000u) != 0;
    const bool win   = (static_cast<UINT>(GetAsyncKeyState(VK_LWIN)) & 0x8000u) != 0 || (static_cast<UINT>(GetAsyncKeyState(VK_RWIN)) & 0x8000u) != 0;

    ModMask held = ModMask::None;
    if (alt) { held |= ModMask::Alt; }
    if (ctrl) { held |= ModMask::Ctrl; }
    if (shift) { held |= ModMask::Shift; }
    if (win) { held |= ModMask::Win; }
    bool match = held != ModMask::None && held == s_modMask;

    if (match) {
        for (int i = 0; i < kMaxDesktops; ++i) {
            if (pKeyboard->vkCode == s_desktopKeys.at(i)) {
                PostMessage(s_active->m_hwnd, WM_SWITCH_DESKTOP, i, 0);
                return 1;
            }
        }
    }

    if (match && pKeyboard->vkCode == s_prevDesktopKey && s_active->m_previousDesktop >= 0) {
        PostMessage(s_active->m_hwnd, WM_SWITCH_DESKTOP, s_active->m_previousDesktop, 0);
        return 1;
    }

    if (match && pKeyboard->vkCode == s_pinAllDesktopsKey) {
        PostMessage(s_active->m_hwnd, WM_TOGGLE_PIN_ALL_DESKTOPS, 0, 0);
        return 1;
    }

    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

bool VirtualDesktopSwitcher::InstallKeyboardHook() {
    if (m_hHook == nullptr) {
        m_hHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandle(nullptr), 0);
    }
    return m_hHook != nullptr;
}

void VirtualDesktopSwitcher::UninstallKeyboardHook() {
    if (m_hHook != nullptr) {
        UnhookWindowsHookEx(m_hHook);
        m_hHook = nullptr;
    }
}

bool VirtualDesktopSwitcher::InstallHook(HWND hwnd) {
    m_hwnd = hwnd;
    const bool ok = InstallKeyboardHook();
    if (m_hForegroundHook == nullptr) {
        m_hForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
                                            ForegroundEventProc, 0, 0,
                                            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (m_hForegroundHook == nullptr) {
            Log(L"[WARN] Failed to install foreground WinEvent hook");
        }
    }
    return ok;
}

void VirtualDesktopSwitcher::UninstallHook() {
    UninstallKeyboardHook();
    if (m_hForegroundHook != nullptr) {
        UnhookWinEvent(m_hForegroundHook);
        m_hForegroundHook = nullptr;
    }
}

bool VirtualDesktopSwitcher::ReinstallHook() {
    // 只重排键盘钩子，保留前台事件钩子，避免重复注册和丢失 RDP 激活事件。
    UninstallKeyboardHook();
    return InstallKeyboardHook();
}

bool VirtualDesktopSwitcher::IsRdpClientWindow(HWND hwnd) {
    if (hwnd == nullptr || IsWindow(hwnd) == 0) { return false; }
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, static_cast<int>(std::size(cls))) == 0) { return false; }
    return std::wcscmp(cls, L"TscShellContainerClass") == 0;
}

void CALLBACK VirtualDesktopSwitcher::ForegroundEventProc(HWINEVENTHOOK /*hWinEventHook*/, DWORD event,
                                                          HWND hwnd, LONG /*idObject*/, LONG /*idChild*/,
                                                          DWORD /*dwEventThread*/, DWORD /*dwmsEventTime*/) {
    if (event == EVENT_SYSTEM_FOREGROUND && s_active != nullptr) {
        s_active->OnForegroundChanged(hwnd);
    }
}

void VirtualDesktopSwitcher::OnForegroundChanged(HWND hwnd) {
    if (!IsRdpClientWindow(hwnd)) { return; }

    // 远程桌面客户端（mstsc）激活时可能已经在钩子链最前面安装了自己的 WH_KEYBOARD_LL 钩子。
    // Windows 低级钩子链是“后安装先调用”，必须重新安装本程序的钩子才能继续收到 Alt+1~9 / Alt+` / Alt+D。
    Log(L"[INFO] RDP client activated, reinstalling WH_KEYBOARD_LL hook");
    ReinstallHook();

    // mstsc 进入全屏时还可能再次调整钩子，350ms 后再补挂一次。
    if (m_hwnd != nullptr) {
        SetTimer(m_hwnd, kTimerRdpRehook, 350, nullptr);
    }
}

void VirtualDesktopSwitcher::OnRdpDelayedRehook() {
    if (IsRdpClientWindow(GetForegroundWindow())) {
        ReinstallHook();
        Log(L"[INFO] WH_KEYBOARD_LL hook reinstalled (RDP delayed guard)");
    }
}

void VirtualDesktopSwitcher::OnRdpPeriodicGuard() {
    // RDP 前台期间每秒静默兜底重排一次，覆盖激活事件丢失或 mstsc 后续再次安装钩子的情况。
    if (IsRdpClientWindow(GetForegroundWindow())) {
        ReinstallHook();
    }
}

void VirtualDesktopSwitcher::OnRdpHookHint() {
    m_rdpHintPending = false;
    Log(L"[INFO] vkFF hook hint received, reinstalling WH_KEYBOARD_LL hook");
    ReinstallHook();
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

    const int currentIndex = GetCurrentDesktopIndex();
    if (index == currentIndex) { return; }
    m_previousDesktop = currentIndex;

    m_pVDeskHelper->SwitchToDesktop(index);
    for (int retry = 0; retry < 20; ++retry) {
        if (GetCurrentDesktopIndex() == index) { break; }
        Sleep(10);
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
    for (int retry = 0; retry < 3; ++retry) {
        ActivateWindow(hwnd);
        if (GetForegroundWindow() == hwnd) {
            SendInput(1, &input, sizeof(input));
            Log(L"[DEBUG] ActivateTopWindowOnMonitor: " + GetWindowTitle(hwnd));
            return true;
        }
        Sleep(30);
    }
    Log(L"[DEBUG] ActivateTopWindowOnMonitor: failed for " + GetWindowTitle(hwnd));
    return false;
}
