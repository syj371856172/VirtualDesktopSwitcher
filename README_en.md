<p align="center">
  <img src="res/icon.png" alt="icon" width="80">
</p>

<h1 align="center">Windows 10/11 Virtual Desktop Switcher & Indicator (RDP / 22H2 Enhanced Fork)</h1>

<p align="center">
  <b>English</b> | <a href="README.md">中文</a>
</p>

> A lightweight virtual desktop quick-switching tool for Windows 10/11. Jump to any desktop instantly with `Alt + 1~9`, with a customizable on-screen desktop status indicator. This fork continues development from [choyy/VirtualDesktopSwitcher](https://github.com/choyy/VirtualDesktopSwitcher) and adds **Windows 11 22H2 compatibility** plus **hotkeys that keep working while an RDP session is fullscreen**.

![Preview](assets/demo.gif)
![Preview](assets/demo2.gif)

## 🆕 What's new in this fork

- **Windows 11 22H2 / 23H2 support**: Uses the newer virtual desktop COM interface `B2F925B9-5A0F-4D2E-9F4D-2B1507593C10` introduced in Build 22621–22631 (extra vtable slots and reserved parameters), with the matching modern `IVirtualDesktop` IID; retains the Windows 10 and Win11 24H2 classic fallback paths.
- **RDP fullscreen hotkeys**: When `mstsc` is fullscreen, `TscShellContainerClass` takes over the low-level keyboard hook. This fork watches foreground window changes and performs debounced, on-demand hook reordering when the RDP client becomes active, and re-orders again immediately after window activation puts an RDP window in the foreground to cover the case where `mstsc` re-installs its own hook during activation. The low-level keyboard hook runs on a dedicated input thread with explicit modifier tracking and paired keydown/keyup suppression; modifier state transitions clear any stale per-key suppression left by a lost keyup, so a later hotkey press is not mistaken for auto-repeat. Multi-round live stress tests confirm `Alt + 1~9`, ``Alt + ` `` and `Alt + D` reliably control the **local** virtual desktops.
- **Decoupled input and desktop state**: Cross-process COM work for desktop enumeration and empty-desktop detection runs on a dedicated worker thread, and window activation is dispatched asynchronously via the thread pool instead of blocking on synchronous `Sleep` polling. Logs include millisecond timestamps, thread IDs, hook/Raw Input heartbeats and slow-message warnings for diagnosing intermittent issues.

## ✨ Features

- **Hotkey switching**: `Alt + 1` ~ `Alt + 9` to jump directly to the corresponding virtual desktop (keys and modifier keys are customizable)
- **Return to previous desktop**: ``Alt + ` `` to switch back to the previously active virtual desktop
- **Pin window to all desktops**: `Alt + D` to pin (or unpin) the current window to all virtual desktops, keeping it visible across desktop switches.
- **Desktop indicator**: Three display modes — **Symbol indicator** (**◉** current, **○** non-empty, **◌** empty desktops), **Desktop name** (shows the current desktop's name), or **Show both** (name + symbols on two rows). Fully customizable position, size, style, and font.
- **Scroll to switch**: Scroll the mouse wheel while hovering over the indicator to quickly switch to the previous/next virtual desktop.
- **Drag to move**: Drag any window onto an indicator symbol to move it to that virtual desktop and automatically switch to it. Can be configured to require holding **Alt** or **Ctrl** (or disabled entirely).
- **Tray icon shows desktop number**: The tray icon displays the current desktop number — switchable back to the default icon, with customizable number color.
- **Cursor focus**: On multi-monitor setups, moving the mouse cursor between monitors automatically focuses the top window on the target monitor.
- **Extremely lightweight**: single x86 executable ~460 KB (static MinGW build), memory footprint ~2MB, zero external dependencies, runs silently in the background.

## 📦 Installation

- **GitHub Release**
  Download the latest [VirtualDesktopSwitcher.exe](https://github.com/syj371856172/VirtualDesktopSwitcher/releases/latest/download/VirtualDesktopSwitcher.exe) from the [Releases](https://github.com/syj371856172/VirtualDesktopSwitcher/releases) page, place it anywhere, and double-click to run.

To build from source, see [Building from Source](#building-from-source) below.

## 🚀 Usage

- Launch `VirtualDesktopSwitcher.exe`
- The desktop indicator appears on screen, and the program icon shows in the system tray
- Use `Alt + 1` ~ `Alt + 9` to switch between virtual desktops
- Use ``Alt + ` `` to return to the previous virtual desktop
- Use `Alt + D` to pin (or unpin) the current window to all desktops
- **Scroll** the mouse wheel while hovering over the indicator to switch desktops
- **Drag a window** onto an indicator symbol to move it to that desktop and switch to it automatically
- Right-click the tray icon to configure:
  - Adjust indicator **position**, **size**, **style**, **hotkeys**, and **display content** (symbol indicator / desktop name / both)
  - Set the **drag-to-switch** trigger (always / hold Alt / hold Ctrl / disabled)
  - Configure **tray icon** mode (default icon / desktop number) and number **color**
  - Toggle **cross-monitor focus**, auto-start, and run as administrator
- Double-click the tray icon to quickly **show/hide the indicator**
- Hold **Ctrl** and left-click an indicator symbol to switch to that virtual desktop; the indicator does not pass clicks through while Ctrl is held, and clicks pass through when it is not held
- hold down Ctrl and mouse wheel to adjust the indicator symbol size. Hold **Ctrl** and left-drag the indicator to move it 
- **While using RDP fullscreen**: hotkeys still control the local virtual desktops first; exit fullscreen (e.g. `Ctrl + Alt + Break`) if you need to send those keys to the remote session. 

## 📝 INI Configuration

Configuration file is saved to `%LOCALAPPDATA%\VirtualDesktopSwitcher\settings.ini`. You can customize the keys for switching and pinning virtual desktops in this file.

| Key                               | Description                                                   | Default Value                      |
| --------------------------------- | ------------------------------------------------------------- | ---------------------------------- |
| `DesktopKey1` ~ `DesktopKey9` | Virtual key codes for desktops 1~9                            | `49`\~`57` (keys `1`\~`9`) |
| `PrevDesktopKey`                | Virtual key code for returning to previous desktop            | `192` (key `` ` ``)              |
| `PinAllDesktopsKey`             | Virtual key code for pinning/unpinning window to all desktops | `68` (key `D`)                 |

For virtual key codes, refer to [Virtual-Key Codes](https://learn.microsoft.com/en-us/windows/win32/inputdev/virtual-key-codes). For example, numpad 1\~9 correspond to `97`\~`105`.

To customize the keys for switching desktops, modify the configuration file according to the table above. For example, use `Alt + qweasdzxc` to switch to desktops `1~9`:

```ini
[General]
DesktopKey1=81    ; Q
DesktopKey2=87    ; W
DesktopKey3=69    ; E
DesktopKey4=65    ; A
DesktopKey5=83    ; S
DesktopKey6=68    ; D
DesktopKey7=90    ; Z
DesktopKey8=88    ; X
DesktopKey9=67    ; C
```

## 🔧 Building from Source

### Prerequisites

- MSVC C++ toolchain (C++20 support required)
- [xmake](https://xmake.io/) build system

### Build Steps

```bash
# Build directly
xmake

# Generate Visual Studio project files (optional)
xmake project -k vsxmake
```

Build output is located in the `build` directory.

## ⚙️ Run as Administrator & Auto-start

Some applications (e.g., Task Manager) ignore keyboard shortcuts when the switcher runs with normal privileges. Running as administrator resolves this.

- **Run as admin**: Right-click tray icon → `Run as admin`. This setting is persisted — the app will auto-elevate on next launch (UAC prompt will appear).
- **Auto-start (normal privileges)**: Writes to registry `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.
- **Auto-start (admin privileges)**: When auto-start is enabled under admin mode, the app automatically creates a **Task Scheduler** login task (`/rl highest`), so startup has no UAC prompts.
- **Clean uninstall**: Tray icon right-click → `Exit` automatically removes both registry keys and scheduled tasks. The program can then be safely deleted without leaving traces.

## 💡 FAQ

<details>
<summary><b>Taskbar icons flash when switching desktops (occasionally)</b></summary>

Disable taskbar flashing in Windows Settings:
**Settings → Personalization → Taskbar → Taskbar behaviors → Uncheck "Show flashing on taskbar apps"**

> ⚠️ Note: This also disables flashing alerts from all other applications.

</details>

<details>
<summary><b>Set individual wallpapers for each virtual desktop</b></summary>

In Task View, right-click on the target desktop thumbnail and select "Choose background" to set a separate wallpaper for that desktop.

</details>

<details>
<summary><b>Rename virtual desktops</b></summary>

In Task View, right-click on a desktop thumbnail and select "Rename" to give each virtual desktop a custom name.

</details>

<details>
<summary><b>Show window icons from all desktops on the taskbar</b></summary>

**Settings → System → Multitasking → Desktops → On the taskbar, show all open windows**
Change the dropdown to **"On all desktops"** to see window icons from other virtual desktops on the taskbar.

</details>

<details>
<summary><b>Windows virtual desktop keyboard shortcuts</b></summary>

- Open virtual desktop view: `Win + Tab`
- Create a new virtual desktop: `Win + Ctrl + D`
- Switch to previous/next virtual desktop: `Win + Ctrl + ← / →`
- Close current virtual desktop: `Win + Ctrl + F4`

</details>

<details>
<summary><b>Disable the snap layout popup at the top when dragging windows in Windows 11</b></summary>

**Settings → System → Multitasking → Snap windows**, turn it off to disable.

</details>

## 🤝 Acknowledgments

This fork is based on [choyy/VirtualDesktopSwitcher](https://github.com/choyy/VirtualDesktopSwitcher) (MIT License). Thanks to the original author [choyy](https://github.com/choyy) for the excellent work. This fork adds Windows 11 22H2/23H2 compatibility and RDP fullscreen hotkey support while preserving the original copyright and MIT license.

The desktop indicator component is ported from [vladelaina](https://github.com/vladelaina)'s open-source project [Catime](https://github.com/vladelaina/Catime). Thanks to the original author for the excellent work!
