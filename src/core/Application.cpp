#include "Application.h"

#include <cstdio>
#include <cwchar>
#include <string>

#include "core/MouseFocus.h"
#include "core/VirtualDesktopHelper.h"
#include "core/VirtualDesktopSwitcher.h"
#include "core/WindowDragHandler.h"
#include "ui/AboutDialog.h"
#include "ui/DesktopIndicator.h"
#include "ui/SettingsDialog.h"
#include "ui/TrayIcon.h"
#include "util/ConfigIni.h"
#include "util/Lang.h"
#include "util/Log.h"
#include "util/UpdateChecker.h"
#include "util/Utils.h"

namespace {

std::wstring BuildTooltipText(int desktopCount, int currentDesktop) {
    return std::wstring(Lang::Get(L"Tray.DefaultTip")) + L"\n" + Lang::Get(L"Tooltip.Desktops") + std::to_wstring(desktopCount) + L" | " + Lang::Get(L"Tooltip.Current") + std::to_wstring(currentDesktop + 1);
}

struct SlowMessageGuard {
    UINT      msg;
    ULONGLONG start;

    ~SlowMessageGuard() {
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed < 100) { return; }
        wchar_t code[16]{};
        std::swprintf(code, 16, L"0x%04X", static_cast<unsigned>(msg));
        Log(L"[WARN] Slow UI message " + std::wstring(code) + L" took " + std::to_wstring(elapsed) + L" ms");
    }
};

struct ActivateContext {
    Application *app;
    HMONITOR     mon;
    UINT         delayMs;
    uint32_t     seq;
};

} // namespace

Application::Application() {
    InitializeCriticalSection(&m_snapshotCs);
    m_snapshotCsInit = true;
}

Application::~Application() {
    if (m_hwnd != nullptr) {
        DestroyWindow(m_hwnd);
    }
    StopSnapshotWorker();
    if (m_snapshotCsInit) {
        DeleteCriticalSection(&m_snapshotCs);
        m_snapshotCsInit = false;
    }
}

LRESULT CALLBACK Application::WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    auto *pApp = GetWndUserData<Application>(hwnd);
    if (pApp == nullptr) {
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }

    SlowMessageGuard slowGuard{uMsg, GetTickCount64()};

    switch (uMsg) {
    case WM_MEASUREITEM:
    case WM_DRAWITEM:
    case WM_TRAYICON:
    case WM_COMMAND:
        pApp->OnTrayMessage(uMsg, wParam, lParam, hwnd);
        return (uMsg == WM_MEASUREITEM) ? TRUE : 0;

    case WM_MENUSELECT:
        pApp->OnMenuSelect(wParam, lParam);
        return 0;

    case WM_SWITCH_DESKTOP:
        pApp->OnDesktopSwitch(wParam);
        return 0;

    case WM_SWITCH_PREV_DESKTOP:
        pApp->OnSwitchPreviousDesktop();
        return 0;

    case WM_VDS_RAW_CTRL_STATE:
        if (pApp->m_pOverlay) {
            pApp->m_pOverlay->SetCtrlHeldFromRawInput(wParam != 0);
        }
        return 0;

    case WM_DESKTOP_SNAPSHOT_READY:
        pApp->OnDesktopSnapshotReady();
        return 0;

    case WM_ACTIVATE_MONITOR:
        pApp->ScheduleTopWindowActivation(reinterpret_cast<HMONITOR>(wParam), 0); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
        return 0;

    case WM_TOGGLE_PIN_ALL_DESKTOPS:
        if (HWND fore = GetForegroundWindow()) {
            if (pApp->m_switcher->IsWindowPinned(fore)) {
                pApp->m_switcher->UnpinWindow(fore);
            } else {
                pApp->m_switcher->PinWindow(fore);
            }
        }
        return 0;

    case WM_TIMER:
        if (wParam == kDragDropDelay) {
            DesktopIndicator *indicator = pApp->m_pOverlay.get();
            if (indicator != nullptr) {
                POINT pt;
                GetCursorPos(&pt);
                int symIdx = -1;
                if (indicator->GetSymbolIndexAt(pt, symIdx) && symIdx == pApp->m_dragPendingSym) {
                    pApp->m_switcher->MoveWindowToDesktop(pApp->m_dragPendingHwnd, symIdx);
                    pApp->m_switcher->SwitchToDesktop(symIdx);
                    pApp->RequestDesktopSnapshot(false);
                }
            }
            pApp->m_dragPendingSym  = -1;
            pApp->m_dragPendingHwnd = nullptr;
            KillTimer(hwnd, kDragDropDelay);
            return 0;
        }
        return 0;

    case WM_DISPLAYCHANGE:
        pApp->OnDisplayChange();
        return 0;

    case WM_SETTINGCHANGE:
        // 切换任务栏位置/自动隐藏时工作区变化会以此广播，需要重新读取 rcWork
        if (wParam == SPI_SETWORKAREA && pApp->m_pOverlay) {
            pApp->m_pOverlay->RefreshWorkAreas();
            return 0;
        }
        break;

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND) {
            pApp->OnSystemResume();
        }
        return TRUE;

    case WM_WINDOW_DRAG_DROP: {
        pApp->m_dragPendingSym  = static_cast<int>(wParam);
        pApp->m_dragPendingHwnd = reinterpret_cast<HWND>(lParam); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast, performance-no-int-to-ptr)
        SetTimer(hwnd, kDragDropDelay, 300, nullptr);
        return 0;
    }

    case WM_DESTROY:
        pApp->OnDestroy(hwnd);
        return 0;
    default:
        break;
    }

    static UINT uTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (uMsg == uTaskbarCreated) {
        pApp->OnSystemResume();
        return 0;
    }

    return DefWindowProc(hwnd, uMsg, wParam, lParam);
}

void Application::OnTrayMessage(UINT uMsg, WPARAM wParam, LPARAM lParam, HWND hwnd) {
    m_pTrayIcon->HandleMessage(hwnd, uMsg, wParam, lParam);
}

void Application::OnMenuSelect(WPARAM wParam, LPARAM /*lParam*/) {
    UINT item  = LOWORD(wParam);
    UINT flags = HIWORD(wParam);
    if (flags == 0xFFFF) {
        if (m_pOverlay) { m_pOverlay->CancelPreview(); }
    } else if ((flags & MF_POPUP) == 0u) {
        int colorIdx = static_cast<int>(item - CMD_COLOR_OPTIONS_BASE);
        if (colorIdx >= 0 && static_cast<size_t>(colorIdx) < kPredefinedColors.size()) {
            if (m_pOverlay) { m_pOverlay->SetColorPreview(kPredefinedColors.at(colorIdx)); }
        }
    }
}

void Application::OnDesktopSwitch(WPARAM wParam) {
    const ULONGLONG start = GetTickCount64();
    m_switcher->SwitchToDesktop(static_cast<int>(wParam));
    RequestDesktopSnapshot(false);
    ScheduleTopWindowActivation(nullptr, 60);
    const ULONGLONG elapsed = GetTickCount64() - start;
    if (elapsed >= 50) {
        Log(L"[WARN] OnDesktopSwitch took " + std::to_wstring(elapsed) + L" ms");
    }
}

void Application::OnSwitchPreviousDesktop() {
    const ULONGLONG start = GetTickCount64();
    m_switcher->SwitchToPreviousDesktop();
    RequestDesktopSnapshot(false);
    ScheduleTopWindowActivation(nullptr, 60);
    const ULONGLONG elapsed = GetTickCount64() - start;
    if (elapsed >= 50) {
        Log(L"[WARN] OnSwitchPreviousDesktop took " + std::to_wstring(elapsed) + L" ms");
    }
}

void Application::ScheduleTopWindowActivation(HMONITOR hMon, UINT delayMs) {
    if (m_destroying.load(std::memory_order_acquire)) { return; }

    // Invalidate any earlier pending activation, then run enumeration/focus work
    // on the Windows thread pool so the UI message loop stays responsive.
    const uint32_t seq = m_activateSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto          *ctx = new ActivateContext{this, hMon, delayMs, seq};
    m_activatePending.fetch_add(1, std::memory_order_acq_rel);
    if (TrySubmitThreadpoolCallback(ActivateWorkerProc, ctx, nullptr) == FALSE) {
        m_activatePending.fetch_sub(1, std::memory_order_acq_rel);
        delete ctx;
        Log(L"[WARN] Failed to queue top-window activation work");
    }
}

void CALLBACK Application::ActivateWorkerProc(PTP_CALLBACK_INSTANCE /*instance*/, PVOID param) {
    auto        *ctx = static_cast<ActivateContext *>(param);
    Application *app = ctx->app;

    if (ctx->delayMs > 0) { Sleep(ctx->delayMs); }

    bool activated = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (app->m_destroying.load(std::memory_order_acquire)
            || app->m_activateSeq.load(std::memory_order_acquire) != ctx->seq) {
            break;
        }
        if (VirtualDesktopSwitcher::ActivateTopWindowOnMonitor(ctx->mon)) {
            activated = true;
            break;
        }
        if (attempt < 2) { Sleep(60); }
    }
    if (activated
        && !app->m_destroying.load(std::memory_order_acquire)
        && app->m_activateSeq.load(std::memory_order_acquire) == ctx->seq
        && app->m_switcher) {
        // mstsc may re-install its low-level hook while its window is activated;
        // put our hook back at the head of the chain right after activation.
        app->m_switcher->OnTopWindowActivated();
    }

    app->m_activatePending.fetch_sub(1, std::memory_order_acq_rel);
    delete ctx;
}

void Application::RequestDesktopSnapshot(bool refreshCom) {
    if (refreshCom) { m_snapshotResumeFlag.store(true); }
    if (m_snapshotWakeEvent != nullptr) {
        SetEvent(m_snapshotWakeEvent);
    }
}

void Application::OnDesktopSnapshotReady() {
    DesktopSnapshot snap;
    bool            has = false;
    if (m_snapshotCsInit) {
        EnterCriticalSection(&m_snapshotCs);
        has  = m_hasLatestSnapshot;
        snap = m_latestSnapshot;
        LeaveCriticalSection(&m_snapshotCs);
    }
    if (!has || m_pTrayIcon == nullptr) { return; }

    if (m_switcher) { m_switcher->SetCurrentDesktopHint(snap.currentDesktop); }

    const bool changed = !m_hasAppliedSnapshot || snap.currentDesktop != m_lastDesktopIndex || snap.desktopCount != m_lastDesktopCount;
    m_hasAppliedSnapshot = true;
    m_lastDesktopIndex   = snap.currentDesktop;
    m_lastDesktopCount   = snap.desktopCount;

    if (changed) {
        m_pTrayIcon->UpdateTooltip(BuildTooltipText(snap.desktopCount, snap.currentDesktop));
        if (m_pOverlay) { m_pOverlay->ShowTemporarily(); }
    }

    m_pTrayIcon->UpdateTrayIcon(snap.currentDesktop + 1);

    if (m_pOverlay) {
        if (m_indicatorCfg.displayMode != IndicatorDisplayMode::Symbols) {
            std::wstring name = snap.currentName;
            if (name.empty() && snap.currentDesktop >= 0) {
                name = std::wstring(Lang::Get(L"Tray.DesktopName")) + std::to_wstring(snap.currentDesktop + 1);
            }
            m_pOverlay->SetCurrentDesktopName(name);
        }
        m_pOverlay->SetDesktopState(snap.desktopCount, snap.currentDesktop, snap.emptyMask);
    }
}

bool Application::StartSnapshotWorker() {
    if (m_snapshotThread != nullptr) { return true; }
    m_snapshotStopEvent  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_snapshotWakeEvent  = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_snapshotFirstEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_snapshotStopEvent == nullptr || m_snapshotWakeEvent == nullptr || m_snapshotFirstEvent == nullptr) {
        Log(L"[ERROR] Failed to create snapshot worker events");
        StopSnapshotWorker();
        return false;
    }
    m_snapshotThread = CreateThread(nullptr, 0, SnapshotThreadProc, this, 0, nullptr);
    if (m_snapshotThread == nullptr) {
        Log(L"[ERROR] Failed to create snapshot worker thread (err=" + std::to_wstring(GetLastError()) + L")");
        StopSnapshotWorker();
        return false;
    }
    return true;
}

void Application::StopSnapshotWorker() {
    if (m_snapshotStopEvent != nullptr) { SetEvent(m_snapshotStopEvent); }
    if (m_snapshotWakeEvent != nullptr) { SetEvent(m_snapshotWakeEvent); }
    if (m_snapshotThread != nullptr) {
        const DWORD wr = WaitForSingleObject(m_snapshotThread, 2500);
        if (wr != WAIT_OBJECT_0) {
            Log(L"[WARN] Snapshot worker exit timeout; terminating");
            TerminateThread(m_snapshotThread, 1);
        }
        CloseHandle(m_snapshotThread);
        m_snapshotThread = nullptr;
    }
    if (m_snapshotStopEvent != nullptr) { CloseHandle(m_snapshotStopEvent); m_snapshotStopEvent = nullptr; }
    if (m_snapshotWakeEvent != nullptr) { CloseHandle(m_snapshotWakeEvent); m_snapshotWakeEvent = nullptr; }
    if (m_snapshotFirstEvent != nullptr) { CloseHandle(m_snapshotFirstEvent); m_snapshotFirstEvent = nullptr; }
    m_snapshotHelper = nullptr;
}

DWORD WINAPI Application::SnapshotThreadProc(LPVOID param) {
    auto *self = static_cast<Application *>(param);
    if (self != nullptr) { self->RunSnapshotWorker(); }
    return 0;
}

void Application::RunSnapshotWorker() {
    // 该线程创建自己的 COM 代理，避免把主线程 STA 的 COM 指针跨线程使用。
    VirtualDesktopHelper helper;
    m_snapshotHelper = &helper;

    DesktopSnapshot lastSnapshot;
    bool            hasLast = false;

    auto publish = [this, &lastSnapshot, &hasLast](const DesktopSnapshot &snap, bool force) {
        if (!force && hasLast && snap == lastSnapshot) { return; }
        if (m_snapshotCsInit) {
            EnterCriticalSection(&m_snapshotCs);
            m_latestSnapshot    = snap;
            m_hasLatestSnapshot = true;
            LeaveCriticalSection(&m_snapshotCs);
        }
        if (m_hwnd != nullptr) {
            PostMessageW(m_hwnd, WM_DESKTOP_SNAPSHOT_READY, 0, 0);
        }
        lastSnapshot = snap;
        hasLast      = true;
    };

    auto capture = [this, &helper, &publish](bool force) {
        const ULONGLONG start = GetTickCount64();
        DesktopSnapshot snap;
        snap.desktopCount   = helper.GetDesktopCount();
        snap.currentDesktop = helper.GetCurrentDesktopIndex();
        snap.currentName    = helper.GetCurrentDesktopName();
        snap.emptyMask      = helper.GetDesktopEmptyMask();
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= 100) {
            Log(L"[WARN] Desktop snapshot COM capture took " + std::to_wstring(elapsed) + L" ms");
        }
        publish(snap, force);
    };

    const ULONGLONG start = GetTickCount64();
    capture(true);
    if (m_snapshotFirstEvent != nullptr) { SetEvent(m_snapshotFirstEvent); }
    Log(L"[INFO] Snapshot worker ready (first capture " + std::to_wstring(GetTickCount64() - start) + L" ms)");

    const HANDLE handles[2] = {m_snapshotStopEvent, m_snapshotWakeEvent};
    while (m_snapshotStopEvent != nullptr && m_snapshotWakeEvent != nullptr) {
        const DWORD wr = WaitForMultipleObjects(2, handles, FALSE, 1000);
        if (wr == WAIT_OBJECT_0) { break; }

        if (m_snapshotResumeFlag.exchange(false)) {
            helper.Refresh();
        }

        if (wr == WAIT_OBJECT_0 + 1) {
            capture(false);
            if (WaitForSingleObject(m_snapshotStopEvent, 100) == WAIT_OBJECT_0) { break; }
            capture(false);
            if (WaitForSingleObject(m_snapshotStopEvent, 100) == WAIT_OBJECT_0) { break; }
            capture(false);
        } else {
            capture(false);
        }
    }

    m_snapshotHelper = nullptr;
}

void Application::PollUpdateProcess() {
    if (m_hUpdateProcess == nullptr || WaitForSingleObject(m_hUpdateProcess, 0) != WAIT_OBJECT_0) {
        return;
    }

    KillTimer(m_hwnd, kTimerUpdatePoll);

    DWORD exitCode = 0;
    GetExitCodeProcess(m_hUpdateProcess, &exitCode);
    CloseHandle(m_hUpdateProcess);
    m_hUpdateProcess = nullptr;

    if (exitCode != 1) { return; }

    if (MessageBoxW(m_hwnd, Lang::Get(L"Update.FoundMsg"), Lang::Get(L"Update.FoundTitle"),
                    MB_YESNO | MB_ICONQUESTION)
        == IDYES) {
        UpdateChecker::DownloadUpdate(m_hwnd);
    }
}

void Application::SpawnUpdateCheckProcess() {
    std::wstring exePath = GetCurrentExePath();
    std::wstring cmdLine = L"\"" + exePath + L"\" --check-updates";

    PROCESS_INFORMATION pi{};
    STARTUPINFOW        si = {.cb = sizeof(si)};
    if (CreateProcessW(exePath.c_str(), cmdLine.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | IDLE_PRIORITY_CLASS, nullptr, nullptr, &si, &pi)
        != 0) {
        CloseHandle(pi.hThread);
        m_hUpdateProcess = pi.hProcess;
        SetTimer(m_hwnd, kTimerUpdatePoll, 3000, TimerPollUpdateProc);
    }
}

void CALLBACK Application::TimerPollUpdateProc(HWND hwnd, UINT /*uMsg*/, UINT_PTR /*idEvent*/, DWORD /*dwTime*/) {
    auto *pApp = GetWndUserData<Application>(hwnd);
    if (pApp != nullptr) {
        pApp->PollUpdateProcess();
    }
}

void Application::OnDestroy(HWND hwnd) {
    if (m_hUpdateProcess != nullptr) {
        WaitForSingleObject(m_hUpdateProcess, 500);
        CloseHandle(m_hUpdateProcess);
        m_hUpdateProcess = nullptr;
    }
    KillTimer(hwnd, kTimerUpdatePoll);
    KillTimer(hwnd, kDragDropDelay);
    m_destroying.store(true, std::memory_order_release);
    m_activateSeq.fetch_add(1, std::memory_order_acq_rel);
    for (int i = 0; i < 200 && m_activatePending.load(std::memory_order_acquire) > 0; ++i) {
        Sleep(10);
    }
    StopSnapshotWorker();
    if (m_switcher) { m_switcher->UninstallHook(); }
    PostQuitMessage(0);
}

void Application::ApplySettingsPreview(const SettingsDialog::Result &r) {
    if (m_pOverlay == nullptr) { return; }
    m_pOverlay->SetCurrentSymbol(r.currentSymbol);
    m_pOverlay->SetOtherSymbol(r.otherSymbol);
    m_pOverlay->SetEmptySymbol(r.emptySymbol);
    m_pOverlay->SetFontName(r.fontName);
    m_pOverlay->SetCharSpacing(r.charSpacing);
}

bool Application::CreateHiddenWindow() {
    HINSTANCE hInst = GetModuleHandle(nullptr);

    WNDCLASSW wc     = {};
    wc.lpfnWndProc   = WindowProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"VirtualDesktopSwitcherClass";

    if (RegisterClassW(&wc) == 0) {
        Log(L"[ERROR] Failed to register window class");
        return false;
    }

    m_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
                             L"VirtualDesktopSwitcherClass", L"VirtualDesktopSwitcher",
                             WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (m_hwnd == nullptr) {
        Log(L"[ERROR] Failed to create window");
        return false;
    }

    SetWndUserData(m_hwnd, this);
    return true;
}

void Application::LoadConfiguration() {
    m_autoCheckUpdates = ReadIniInt(L"General", L"AutoCheckUpdates", 1) != 0;
    m_modMask          = static_cast<uint8_t>(ReadIniInt(L"General", L"ModMask", 1));
    m_pinByApp         = ReadIniInt(L"General", L"PinByApp", 0) != 0;
    m_indicatorCfg.LoadFromIni();
    VirtualDesktopSwitcher::SetModMask(m_modMask);
    VirtualDesktopSwitcher::SetPrevDesktopKey(
        static_cast<uint8_t>(ReadIniInt(L"General", L"PrevDesktopKey", VK_OEM_3)));
    VirtualDesktopSwitcher::SetPinAllDesktopsKey(
        static_cast<uint8_t>(ReadIniInt(L"General", L"PinAllDesktopsKey", 'D')));
    for (int i = 0; i < kMaxDesktops; ++i) {
        std::wstring keyName = L"DesktopKey" + std::to_wstring(i + 1);
        VirtualDesktopSwitcher::SetDesktopKey(i,
                                              static_cast<uint8_t>(ReadIniInt(L"General", keyName, '1' + i)));
    }
}

void Application::InitializeOverlay() {
    m_pOverlay = std::make_unique<DesktopIndicator>();
    m_pOverlay->SetConfig(&m_indicatorCfg);
}

bool Application::InitializeTrayIcon() {
    m_pTrayIcon = std::make_unique<TrayIcon>();
    m_pTrayIcon->SetActivePositionPreset(m_indicatorCfg.positionPreset);
    if (!m_pTrayIcon->Initialize(m_hwnd, GetModuleHandle(nullptr))) {
        Log(L"[ERROR] Failed to initialize tray icon");
        return false;
    }
    return true;
}

void Application::SetupTrayCallbacks() {
    m_pTrayIcon->SetColorCallback([this](const std::wstring &hex) {
        if (m_pOverlay) {
            m_pOverlay->SetColor(hex);
            m_indicatorCfg.SaveToIni();
        }
    });
    m_pTrayIcon->SetEditModeCallback([this]() {
        if (m_pOverlay) {
            m_pOverlay->UnembedTaskbarIndicator();
            m_pOverlay->ToggleEditMode();
        }
    });
    m_pTrayIcon->SetPositionCallback([this](PositionPreset p) {
        if (m_pOverlay) {
            m_pOverlay->SetPositionPreset(p);
            if ((p == PositionPreset::EmbedTaskbarRight || p == PositionPreset::EmbedTaskbarLeft)
                && !m_pOverlay->IsEditMode()) {
                m_pOverlay->SetEditMode(true);
            }
            m_indicatorCfg.SaveToIni();
        }
    });
    m_pTrayIcon->SetSettingsCallback([this]() {
        if (m_pOverlay == nullptr) { return; }

        SettingsDialog::Result cur = {
            .currentSymbol = m_indicatorCfg.currentSymbol,
            .otherSymbol   = m_indicatorCfg.otherSymbol,
            .emptySymbol   = m_indicatorCfg.emptySymbol,
            .fontName      = m_indicatorCfg.fontName,
            .charSpacing   = m_indicatorCfg.charSpacing,
            .modMask       = m_modMask,
            .pinByApp      = m_pinByApp,
        };

        SettingsDialog::Result res = SettingsDialog::Show(m_hwnd, cur,
                                                          [this](const SettingsDialog::Result &preview) {
                                                              ApplySettingsPreview(preview);
                                                          });

        if (res.accepted) {
            m_indicatorCfg.SaveToIni();
            if (res.modMask != m_modMask) {
                m_modMask = res.modMask;
                WriteIniInt(L"General", L"ModMask", m_modMask);
                VirtualDesktopSwitcher::SetModMask(m_modMask);
            }
            if (res.pinByApp != m_pinByApp) {
                m_pinByApp = res.pinByApp;
                WriteIniInt(L"General", L"PinByApp", m_pinByApp ? 1 : 0);
                m_switcher->SetPinByApp(m_pinByApp);
            }
        } else {
            ApplySettingsPreview(cur);
        }
    });
    m_pTrayIcon->SetAboutCallback([this]() {
        if (m_pOverlay == nullptr) { return; }
        bool autoCheckUpdates = AboutDialog::Show(m_hwnd, m_autoCheckUpdates);
        if (autoCheckUpdates != m_autoCheckUpdates) {
            m_autoCheckUpdates = autoCheckUpdates;
            WriteIniInt(L"General", L"AutoCheckUpdates", m_autoCheckUpdates ? 1 : 0);
        }
    });
    m_pTrayIcon->SetShowModeCallback([this](int mode) {
        if (m_pOverlay) { m_pOverlay->SetShowMode(static_cast<ShowMode>(mode)); }
    });
    m_pTrayIcon->SetDragSwitchModeCallback([this](int mode) {
        auto dragMode = static_cast<DragSwitchMode>(mode);
        m_dragHandler->SetDragSwitchMode(dragMode);
        // 同步内存配置，避免后续 SaveToIni() 把托盘刚设置的模式覆盖回旧值。
        m_indicatorCfg.dragSwitchMode = dragMode;
    });
    m_pTrayIcon->SetAnimModeCallback([this](bool on) {
        if (m_pOverlay) { m_pOverlay->SetAnimMode(on); }
    });
    m_pTrayIcon->SetAutoContrastCallback([this](bool on) {
        if (m_pOverlay) { m_pOverlay->SetAutoContrast(on); }
    });
    m_pTrayIcon->SetAutoFocusCallback([this](bool on) {
        m_mouseFocus->SetEnabled(on);
    });
    m_pTrayIcon->SetDisplayModeCallback([this](int mode) {
        if (m_pOverlay) { m_pOverlay->SetDisplayMode(static_cast<IndicatorDisplayMode>(mode)); }
    });
}

bool Application::Initialize() {
    m_mouseFocus = std::make_unique<MouseFocus>();
    m_switcher   = std::make_unique<VirtualDesktopSwitcher>();
    Lang::Init();

    if (!CreateHiddenWindow()) { return false; }

    LoadConfiguration();
    m_switcher->SetPinByApp(m_pinByApp);

    InitializeOverlay();

    if (!InitializeTrayIcon()) { return false; }

    bool overlayOk = m_pOverlay->Initialize(GetModuleHandle(nullptr));
    if (!overlayOk) {
        Log(L"[ERROR] Failed to initialize desktop indicator");
    }

    if (StartSnapshotWorker()) {
        WaitForSingleObject(m_snapshotFirstEvent, 3000);
        OnDesktopSnapshotReady();
    } else {
        Log(L"[ERROR] Desktop snapshot worker unavailable; indicator will not refresh");
    }

    if (overlayOk) {
        if (m_indicatorCfg.animMode != 0) { m_pOverlay->SetAnimMode(true); }
        if (m_indicatorCfg.autoContrast) { m_pOverlay->SetAutoContrast(true); }
        m_pOverlay->SetSwitchDesktopCallback([this](int target) {
            OnDesktopSwitch(static_cast<WPARAM>(target));
        });
        m_dragHandler = std::make_unique<WindowDragHandler>(m_pOverlay.get());
        m_dragHandler->InstallHook(m_hwnd);
        m_dragHandler->SetDragSwitchMode(m_indicatorCfg.dragSwitchMode);
    }

    SetupTrayCallbacks();

    if (m_autoCheckUpdates) {
        SpawnUpdateCheckProcess();
    }

    if (!m_switcher->InstallHook(m_hwnd)) {
        Log(L"[ERROR] Failed to install keyboard hook");
        return false;
    }

    m_mouseFocus->SetActivateFn([this](HMONITOR hMon) {
        // 鼠标低级钩子回调只投递消息，不在钩子回调里做 EnumWindows/SetForegroundWindow 等重活。
        PostMessageW(m_hwnd, WM_ACTIVATE_MONITOR, reinterpret_cast<WPARAM>(hMon), 0); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
    });
    m_mouseFocus->SetEnabled(m_indicatorCfg.autoFocus);
    if (m_pOverlay) { m_pOverlay->SetDisplayMode(m_indicatorCfg.displayMode); }

    return true;
}

void Application::OnDisplayChange() {
    if (m_pOverlay) { m_pOverlay->Rebuild(); }
    if (m_mouseFocus) { m_mouseFocus->UpdateHook(); }
}

void Application::OnSystemResume() {
    m_switcher->ReinstallHook();
    m_switcher->RefreshCOM();
    m_pTrayIcon->Reinitialize();
    RequestDesktopSnapshot(true);
    if (m_mouseFocus) { m_mouseFocus->UpdateHook(); }
    if (m_pOverlay) {
        m_pOverlay->RefreshWorkAreas();
        m_pOverlay->SetPositionPreset(m_indicatorCfg.positionPreset);
    }
}

int Application::Run() {
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return 0;
}
