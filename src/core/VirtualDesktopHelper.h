#pragma once

#include <ObjectArray.h>
#include <wrl/client.h>

#include <array>

#include "util/Utils.h"

// Explicit IIDs avoid compiler-specific __uuidof support for locally declared interfaces (MinGW/MSVC compatible).
inline const IID kVdsIID_IVirtualDesktop             = {0x3F07F4BE, 0xB107, 0x441A, {0xAF, 0x0F, 0x39, 0xD8, 0x25, 0x29, 0x07, 0x2C}};
inline const IID kVdsIID_IVirtualDesktopPinnedApps   = {0x4CE81583, 0x1E4C, 0x4632, {0xA6, 0x21, 0x07, 0xA5, 0x35, 0x43, 0x14, 0x8F}};

// IVirtualDesktop接口定义（桌面名从注册表读取，不依赖 GetName 的版本变体）
MIDL_INTERFACE("3F07F4BE-B107-441A-AF0F-39D82529072C")
IVirtualDesktop : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    virtual HRESULT STDMETHODCALLTYPE IsViewVisible(IUnknown * pView, BOOL * pfVisible) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetID(GUID * pGuid)                               = 0;
};

// IVirtualDesktopManagerInternal接口定义（Windows 11 24H2+ / classic）
MIDL_INTERFACE("53F5CA0B-158F-4124-900C-057158060B27")
IVirtualDesktopManagerInternal : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    virtual HRESULT STDMETHODCALLTYPE GetCount(UINT * pCount)                                                                             = 0;
    virtual HRESULT STDMETHODCALLTYPE MoveViewToDesktop(IUnknown * pView, IUnknown * pDesktop)                                            = 0;
    virtual HRESULT STDMETHODCALLTYPE CanViewMoveDesktops(IUnknown * pView, BOOL * pfCanViewMove)                                         = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentDesktop(IVirtualDesktop * *ppDesktop)                                                     = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDesktops(IObjectArray * *ppDesktops)                                                             = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAdjacentDesktop(IVirtualDesktop * pDesktopReference, int direction, IVirtualDesktop **ppDesktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE SwitchDesktop(IVirtualDesktop * pDesktop)                                                           = 0;
};

// IVirtualDesktopManagerInternal接口定义（Windows 11 22H2 / 23H2, build 22621-22631）
// 相对 classic 布局：GetCurrentDesktop 仍在 slot 6，但多一个保留参数；
// slot 7 新增了一个方法，导致 GetDesktops=8、GetAdjacentDesktop=9、SwitchDesktop=10；
// GetDesktops/SwitchDesktop 同样多一个保留参数（传 nullptr）。
MIDL_INTERFACE("B2F925B9-5A0F-4D2E-9F4D-2B1507593C10")
IVirtualDesktopManagerInternal22H2 : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    virtual HRESULT STDMETHODCALLTYPE ReservedSlot3()                                                                   = 0;
    virtual HRESULT STDMETHODCALLTYPE MoveViewToDesktop(IUnknown * pView, IUnknown * pDesktop)                           = 0;
    virtual HRESULT STDMETHODCALLTYPE ReservedSlot5()                                                                   = 0;
    virtual HRESULT STDMETHODCALLTYPE GetCurrentDesktop(void * reserved, IVirtualDesktop **ppDesktop)                    = 0;
    virtual HRESULT STDMETHODCALLTYPE ReservedSlot7()                                                                   = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDesktops(void * reserved, IObjectArray **ppDesktops)                           = 0;
    virtual HRESULT STDMETHODCALLTYPE ReservedSlot9()                                                                   = 0;
    virtual HRESULT STDMETHODCALLTYPE SwitchDesktop(void * reserved, IVirtualDesktop *pDesktop)                         = 0;
};

// IVirtualDesktopManager接口定义（标准Windows API）
MIDL_INTERFACE("a5cd92ff-29be-454c-9d8f-460b89c60332")
IVirtualDesktopManager : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    virtual HRESULT STDMETHODCALLTYPE IsWindowOnCurrentVirtualDesktop(HWND topLevelHwnd, BOOL * pfOnCurrentDesktop) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetWindowDesktopId(HWND topLevelHwnd, GUID * pDesktopId)                      = 0;
    virtual HRESULT STDMETHODCALLTYPE MoveWindowToDesktop(HWND topLevelHwnd, REFGUID desktopId)                     = 0;
};

// IApplicationView接口定义
MIDL_INTERFACE("372E1D3B-38D3-42E4-A15B-8AB2B178F513")
IApplicationView : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    // IInspectable methods (3)
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG *, IID **)     = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int *)         = 0;

    // IApplicationView methods before GetAppUserModelId (11)
    virtual HRESULT STDMETHODCALLTYPE SetFocus()                       = 0;
    virtual HRESULT STDMETHODCALLTYPE SwitchTo()                       = 0;
    virtual HRESULT STDMETHODCALLTYPE TryInvokeBack(void *)            = 0;
    virtual HRESULT STDMETHODCALLTYPE GetThumbnailWindow(HWND *)       = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMonitor(void **)              = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVisibility(int *)             = 0;
    virtual HRESULT STDMETHODCALLTYPE SetCloak(int, int)               = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPosition(REFIID, void **)     = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPosition(void *)              = 0;
    virtual HRESULT STDMETHODCALLTYPE InsertAfterWindow(HWND)          = 0;
    virtual HRESULT STDMETHODCALLTYPE GetExtendedFramePosition(RECT *) = 0;

    // slot 17 — the one we actually call
    virtual HRESULT STDMETHODCALLTYPE GetAppUserModelId(PWSTR *) = 0;
};

// IVirtualDesktopPinnedApps接口定义
MIDL_INTERFACE("4CE81583-1E4C-4632-A621-07A53543148F")
IVirtualDesktopPinnedApps : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    // AppId-based methods
    virtual HRESULT STDMETHODCALLTYPE IsAppIdPinned(PCWSTR appId, BOOL * pinned) = 0;
    virtual HRESULT STDMETHODCALLTYPE PinAppID(PCWSTR appId)                     = 0;
    virtual HRESULT STDMETHODCALLTYPE UnpinAppID(PCWSTR appId)                   = 0;

    // View-based methods
    virtual HRESULT STDMETHODCALLTYPE IsViewPinned(IApplicationView * view, BOOL * pinned) = 0;
    virtual HRESULT STDMETHODCALLTYPE PinView(IApplicationView * view)                     = 0;
    virtual HRESULT STDMETHODCALLTYPE UnpinView(IApplicationView * view)                   = 0;
};

// IApplicationViewCollection接口定义
MIDL_INTERFACE("1841C6D7-4F9D-42C0-AF41-8747538F10E5")
IApplicationViewCollection : public IUnknown { // NOLINT(cppcoreguidelines-virtual-class-destructor)
public:
    virtual HRESULT STDMETHODCALLTYPE GetViews(IObjectArray * *ppViews)                             = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByZOrder(IObjectArray * *ppViews)                     = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewsByAppUserModelId(LPCWSTR id, IObjectArray * *ppViews) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetViewForHwnd(HWND hwnd, IApplicationView * *ppView)         = 0;
};

class VirtualDesktopHelper {
public:
    VirtualDesktopHelper(const VirtualDesktopHelper &)            = delete;
    VirtualDesktopHelper &operator=(const VirtualDesktopHelper &) = delete;
    VirtualDesktopHelper(VirtualDesktopHelper &&)                 = delete;
    VirtualDesktopHelper &operator=(VirtualDesktopHelper &&)      = delete;

    VirtualDesktopHelper();
    ~VirtualDesktopHelper();

    void                                         Refresh();
    [[nodiscard]] int                            GetDesktopCount() const;
    [[nodiscard]] int                            GetCurrentDesktopIndex() const;
    [[nodiscard]] std::wstring                   GetCurrentDesktopName() const;
    [[nodiscard]] bool                           IsWindowOnCurrentDesktop(HWND hwnd) const;
    [[nodiscard]] std::array<bool, kMaxDesktops> GetDesktopEmptyMask() const;
    void                                         SwitchToDesktop(int index) const;
    void                                         MoveWindowToDesktop(HWND hwnd, int targetIndex) const;
    void                                         SetPinByApp(bool on) { m_pinByApp = on; }
    void                                         PinWindow(HWND hwnd) const;
    void                                         UnpinWindow(HWND hwnd) const;
    [[nodiscard]] bool                           IsWindowPinned(HWND hwnd) const;

private:
    enum class VdProfile {
        Classic,
        Win10,
        Win11_22H2,
    };

    bool InitCOMServices();
    [[nodiscard]] bool HasDesktopManager() const;

    [[nodiscard]] bool CheckViaViewCollection(HWND hwnd) const;
    [[nodiscard]] bool CheckViaDesktopManager(HWND hwnd) const;
    [[nodiscard]] bool GetDesktopArray(Microsoft::WRL::ComPtr<IObjectArray> &desktops, UINT &count) const;
    [[nodiscard]] bool GetCurrentDesktop(Microsoft::WRL::ComPtr<IVirtualDesktop> &desktop) const;
    [[nodiscard]] HRESULT SwitchDesktop(IVirtualDesktop *desktop) const;
    [[nodiscard]] HRESULT MoveViewToDesktop(IUnknown *view, IUnknown *desktop) const;

    static bool InitImmersiveShell(Microsoft::WRL::ComPtr<IUnknown> &shell);
    static bool InitServiceProvider(Microsoft::WRL::ComPtr<IUnknown> &shell, Microsoft::WRL::ComPtr<IServiceProvider> &sp);
    bool        InitDesktopManagerInternal(Microsoft::WRL::ComPtr<IServiceProvider> &sp, Microsoft::WRL::ComPtr<IUnknown> &shell);
    void        VerifyDesktopIID();
    void        InitViewCollection(Microsoft::WRL::ComPtr<IServiceProvider> &sp);
    void        InitDesktopManager();
    void        InitPinnedApps(Microsoft::WRL::ComPtr<IServiceProvider> &sp);

    // --- Member Variables ---
    HRESULT                                                         m_comInitResult = E_FAIL;
    VdProfile                                                       m_profile       = VdProfile::Classic;
    Microsoft::WRL::ComPtr<IVirtualDesktopManagerInternal>          m_virtualDesktopManagerInternal;
    Microsoft::WRL::ComPtr<IVirtualDesktopManagerInternal22H2>      m_virtualDesktopManagerInternal22H2;
    Microsoft::WRL::ComPtr<IVirtualDesktopManager>                  m_virtualDesktopManager;
    Microsoft::WRL::ComPtr<IApplicationViewCollection>              m_viewCollection;
    Microsoft::WRL::ComPtr<IVirtualDesktopPinnedApps>               m_pinnedApps;
    bool                                                            m_pinByApp          = false;
    IID                                                             m_iidVirtualDesktop = kVdsIID_IVirtualDesktop;
};
