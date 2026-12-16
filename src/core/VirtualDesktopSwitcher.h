#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

#include "util/Utils.h"

constexpr UINT WM_SWITCH_DESKTOP          = WM_USER + 1;
constexpr UINT WM_TOGGLE_PIN_ALL_DESKTOPS = WM_USER + 20;
constexpr UINT WM_VDS_RAW_CTRL_STATE      = WM_USER + 22;
constexpr UINT WM_SWITCH_PREV_DESKTOP     = WM_USER + 24;

enum class ModMask : uint8_t {
    None  = 0,
    Alt   = 1,
    Ctrl  = 2,
    Shift = 4,
    Win   = 8,
};

[[nodiscard]] constexpr bool HasMod(ModMask value, ModMask flag) {
    return (static_cast<uint8_t>(value) & static_cast<uint8_t>(flag)) != 0;
}

constexpr ModMask operator|(ModMask a, ModMask b) {
    return static_cast<ModMask>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

constexpr ModMask &operator|=(ModMask &a, ModMask b) { return a = a | b; }

class VirtualDesktopSwitcher {
public:
    VirtualDesktopSwitcher(const VirtualDesktopSwitcher &)            = delete;
    VirtualDesktopSwitcher &operator=(const VirtualDesktopSwitcher &) = delete;
    VirtualDesktopSwitcher(VirtualDesktopSwitcher &&)                 = delete;
    VirtualDesktopSwitcher &operator=(VirtualDesktopSwitcher &&)      = delete;

    VirtualDesktopSwitcher();
    ~VirtualDesktopSwitcher();

    bool InstallHook(HWND hwnd);
    void UninstallHook();
    bool ReinstallHook();
    void SwitchToDesktop(int index);
    void SwitchToPreviousDesktop();
    void SetCurrentDesktopHint(int index) { m_hintCurrentDesktop = index; }
    void MoveWindowToDesktop(HWND hwnd, int targetIndex);
    void PinWindow(HWND hwnd) const;
    void UnpinWindow(HWND hwnd) const;
    bool IsWindowPinned(HWND hwnd) const;
    void SetPinByApp(bool use);
    void RefreshCOM();
    // Thread-safe: called after the top-window activation worker brings a window
    // to foreground. If that window is an RDP client, mstsc may have re-installed
    // its low-level keyboard hook during activation, so re-hook our keyboard hook
    // above it immediately.
    void OnTopWindowActivated();

    static bool ActivateTopWindowOnMonitor(HMONITOR hMon);
    static void SetModMask(uint8_t mask) { s_modMask.store(mask, std::memory_order_relaxed); }
    static void SetPrevDesktopKey(uint8_t vk) { s_prevDesktopKey = vk; }
    static void SetPinAllDesktopsKey(uint8_t vk) { s_pinAllDesktopsKey = vk; }
    static void SetDesktopKey(int index, uint8_t vk) {
        if (index >= 0 && index < kMaxDesktops) { s_desktopKeys.at(index) = vk; }
    }

    [[nodiscard]] int                            GetDesktopCount() const;
    [[nodiscard]] int                            GetCurrentDesktopIndex() const;
    [[nodiscard]] std::wstring                   GetCurrentDesktopName() const;
    [[nodiscard]] std::array<bool, kMaxDesktops> GetDesktopEmptyMask() const;

private:
    enum class ReorderReason : uint32_t {
        Manual          = 1,
        RdpForeground   = 2,
        RdpDelayed      = 3,
        VkFFHint        = 4,
        Liveness        = 5,
        RetryAfterError = 6,
        RdpAfterActivation = 7,
    };

    enum class InputMessage : UINT {
        Reorder    = WM_APP + 101,
        ResetState = WM_APP + 102,
        Quit       = WM_APP + 103,
    };

    static constexpr UINT_PTR kInputGuardTimerId = 1;
    static constexpr UINT     kInputGuardIntervalMs = 150;
    static constexpr UINT     kReorderCooldownMs    = 450;

    std::unique_ptr<class VirtualDesktopHelper> m_pVDeskHelper;
    HWINEVENTHOOK                               m_hForegroundHook = nullptr;
    HWND                                        m_hwnd            = nullptr;
    int                                         m_previousDesktop = -1;
    int                                         m_hintCurrentDesktop = -1;

    // --- Dedicated keyboard input thread state ---
    HHOOK                                       m_hHook            = nullptr;
    HANDLE                                      m_inputThread      = nullptr;
    HANDLE                                      m_inputReadyEvent  = nullptr;
    bool                                        m_inputStartOk     = false;
    std::atomic<HWND>                           m_inputHwnd{nullptr};

    // Owned exclusively by the input thread (except counters read only by it).
    uint64_t                                    m_hookSeen         = 0;
    uint64_t                                    m_rawSeen          = 0;
    uint64_t                                    m_vkffCount        = 0;
    uint64_t                                    m_reorderCount     = 0;
    uint64_t                                    m_reorderMerged    = 0;
    uint64_t                                    m_suppressedCount  = 0;
    uint64_t                                    m_autoRepeatCount  = 0;
    uint64_t                                    m_lastGuardRaw     = 0;
    uint64_t                                    m_lastGuardHook    = 0;
    uint64_t                                    m_rawWhileStalled  = 0;
    uint64_t                                    m_statsRaw         = 0;
    uint64_t                                    m_statsHook        = 0;
    uint64_t                                    m_statsVkff        = 0;
    uint64_t                                    m_statsReorder     = 0;
    ULONGLONG                                   m_lastReorderTick  = 0;
    ULONGLONG                                   m_pendingReorderDue = 0;
    ULONGLONG                                   m_lastStatsLogTick = 0;
    ReorderReason                               m_pendingReason    = ReorderReason::Manual;
    bool                                        m_vkffHintQueued   = false;

    // Explicit modifier state maintained from hook keydown/keyup events.
    bool m_lShift = false, m_rShift = false, m_genericShift = false;
    bool m_lCtrl  = false, m_rCtrl  = false, m_genericCtrl  = false;
    bool m_lAlt   = false, m_rAlt   = false, m_genericAlt   = false;
    bool m_lWin   = false, m_rWin   = false;
    std::array<uint8_t, 256> m_suppressedVk{};
    std::array<DWORD, 256>   m_suppressedTick{};

    // Raw Input Ctrl forwarding state (input thread only).
    bool m_rawLCtrl = false, m_rawRCtrl = false, m_rawGenericCtrl = false;
    bool m_rawCtrlReported = false;

    void OnForegroundChanged(HWND hwnd);
    void RequestHookReorder(ReorderReason reason, UINT delayMs);
    void RequestInputReset();

    static DWORD WINAPI InputThreadProc(LPVOID param);
    static LRESULT CALLBACK InputWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void RunInputThread();
    void OnInputTimer();
    void OnInputRaw(HRAWINPUT hRaw);
    void HandleInputReorderMessage(WPARAM reason, LPARAM delayMs);
    void ProcessPendingReorder();
    void DoHookReorder(ReorderReason reason);
    void ResetInputState();
    void UpdateModifiersFromKey(uint8_t vk, bool down);
    ModMask CurrentModifiers(const KBDLLHOOKSTRUCT &key) const;
    bool DispatchHotkey(uint8_t vk, ModMask held);
    void ForwardRawCtrlState();
    static const wchar_t *ReorderReasonName(ReorderReason reason);

    static VirtualDesktopSwitcher           *s_active;
    static std::atomic<uint8_t>              s_modMask;
    static uint8_t                           s_prevDesktopKey;
    static uint8_t                           s_pinAllDesktopsKey;
    static std::array<uint8_t, kMaxDesktops> s_desktopKeys;

    static bool                 IsRdpClientWindow(HWND hwnd);
    static LRESULT CALLBACK     LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);
    static void CALLBACK        ForegroundEventProc(HWINEVENTHOOK hWinEventHook, DWORD event, HWND hwnd,
                                                    LONG idObject, LONG idChild, DWORD dwEventThread, DWORD dwmsEventTime);
};