#pragma once

#include <windows.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "core/IndicatorConfig.h"
#include "util/Utils.h"

constexpr UINT_PTR kTimerUpdatePoll       = 2;
constexpr UINT_PTR kDragDropDelay         = 4;

constexpr UINT WM_DESKTOP_SNAPSHOT_READY = WM_USER + 70;
constexpr UINT WM_ACTIVATE_MONITOR       = WM_USER + 71;

struct DesktopSnapshot {
    int                            desktopCount     = -1;
    int                            currentDesktop   = -1;
    std::wstring                   currentName;
    std::array<bool, kMaxDesktops> emptyMask{};

    bool operator==(const DesktopSnapshot &other) const {
        return desktopCount == other.desktopCount && currentDesktop == other.currentDesktop
               && currentName == other.currentName && emptyMask == other.emptyMask;
    }
};

class DesktopIndicator;
class MouseFocus;
class TrayIcon;
class VirtualDesktopHelper;
class VirtualDesktopSwitcher;
class WindowDragHandler;

namespace SettingsDialog {
struct Result;
} // namespace SettingsDialog

class Application {
public:
    Application(const Application &)            = delete;
    Application &operator=(const Application &) = delete;
    Application(Application &&)                 = delete;
    Application &operator=(Application &&)      = delete;

    Application();
    ~Application();

    bool Initialize();

    static int Run();

private:
    // --- Static Callbacks ---
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
    static void CALLBACK    TimerPollUpdateProc(HWND hwnd, UINT uMsg, UINT_PTR id, DWORD dwTime);

    // --- Message Handlers ---
    void OnDestroy(HWND hwnd);
    void OnSystemResume();
    void OnDisplayChange();
    void OnTrayMessage(UINT uMsg, WPARAM wParam, LPARAM lParam, HWND hwnd);
    void OnMenuSelect(WPARAM wParam, LPARAM lParam);
    void OnDesktopSwitch(WPARAM wParam);
    void OnSwitchPreviousDesktop();
    void OnDesktopSnapshotReady();

    // --- Internal Operations ---
    void RequestDesktopSnapshot(bool refreshCom = false);
    void ApplySettingsPreview(const SettingsDialog::Result &r);
    void PollUpdateProcess();
    void SpawnUpdateCheckProcess();

    // --- Desktop snapshot worker (COM calls kept off the UI thread) ---
    bool StartSnapshotWorker();
    void StopSnapshotWorker();
    static DWORD WINAPI SnapshotThreadProc(LPVOID param);
    void RunSnapshotWorker();

    // --- Non-blocking top-window activation on thread pool ---
    void ScheduleTopWindowActivation(HMONITOR hMon, UINT delayMs);
    static void CALLBACK ActivateWorkerProc(PTP_CALLBACK_INSTANCE instance, PVOID context);

    // --- Initialization Sub-steps ---
    bool CreateHiddenWindow();
    void LoadConfiguration();
    void InitializeOverlay();
    bool InitializeTrayIcon();
    void SetupTrayCallbacks();

    // --- Member Variables ---
    HWND                                    m_hwnd = nullptr;
    std::unique_ptr<DesktopIndicator>       m_pOverlay;
    std::unique_ptr<MouseFocus>             m_mouseFocus;
    std::unique_ptr<TrayIcon>               m_pTrayIcon;
    std::unique_ptr<VirtualDesktopSwitcher> m_switcher;
    std::unique_ptr<WindowDragHandler>      m_dragHandler;
    IndicatorConfig                         m_indicatorCfg;
    int                                     m_lastDesktopIndex = -1;
    int                                     m_lastDesktopCount = 0;
    bool                                    m_hasAppliedSnapshot = false;
    uint8_t                                 m_modMask          = 1;
    bool                                    m_pinByApp         = false;
    bool                                    m_autoCheckUpdates = true;
    HANDLE                                  m_hUpdateProcess   = nullptr;
    int                                     m_dragPendingSym   = -1;
    HWND                                    m_dragPendingHwnd  = nullptr;

    // --- Snapshot worker state ---
    HANDLE                                  m_snapshotThread     = nullptr;
    HANDLE                                  m_snapshotStopEvent  = nullptr;
    HANDLE                                  m_snapshotWakeEvent  = nullptr;
    HANDLE                                  m_snapshotFirstEvent = nullptr;
    VirtualDesktopHelper                   *m_snapshotHelper     = nullptr; // worker thread only
    std::atomic<bool>                       m_snapshotResumeFlag{false};
    CRITICAL_SECTION                        m_snapshotCs{};
    bool                                    m_snapshotCsInit     = false;
    DesktopSnapshot                         m_latestSnapshot;
    bool                                    m_hasLatestSnapshot  = false;

    // --- Async activation state (thread pool; UI thread never blocks) ---
    std::atomic<uint32_t>                   m_activateSeq{0};
    std::atomic<int>                        m_activatePending{0};
    std::atomic<bool>                       m_destroying{false};
};