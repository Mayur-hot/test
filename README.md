# OxygenKWM — Standalone X11 / OpenGL Compositing Window Manager

**OxygenKWM** (`compositor.cpp`) is a lightweight, zero-framework, single-file **C++17 / XCB / OpenGL 3.3 + GLX** compositing window manager for X11 with KDE KWin-inspired effects, server-side Pango/Cairo titlebars, Dual-Kawase blur, live configuration hot-reload (`inotify`), and hardware fullscreen unredirection. Built for **Thunar++** (`thunarcpp -d`) and multi-distro X11 setups (Ubuntu, Debian, Arch, Fedora, Void, Alpine).

---

### ✨ Features

* **OpenGL / GLX Compositing & Dual-Kawase Blur**:
  * Zero-copy `GLX_EXT_texture_from_pixmap` binding (with automatic `XGetImage` software fallback for `llvmpipe`/VMs and GLSL 1.20 down-conversion for older GPUs).
  * Multi-pass Dual-Kawase background blur (`GL_FRAMEBUFFER` half/quarter downsampling + upsampling) for transparent windows and per-app rules.
  * Fullscreen game unredirection (`unredirect_fullscreen=1`) for both EWMH fullscreen and borderless/override-redirect games—raising active games above panels/windows, including them in **`Alt+Tab`**, restoring native `XRandR` resolutions on exit, and fully releasing the XComposite overlay window (`XCompositeRedirectSubwindows`) for zero-overhead native OpenGL/Vulkan scanout, and automatically restoring native `XRandR` modes on exit or `Alt+Tab`.
* **Thunar++ Desktop, Panel & Multi-Distro Session Support**:
  * Per-inactive-window click-to-focus with **zero root passive button grabs**, keeping panel hover, Start Menu / Calendar / Power / Volume / Wi-Fi popovers, and desktop icon interactions completely native.
  * Recognizes `WM_WINDOW_ROLE` `thunarcpp-*` windows (`thunarcpp-desktop`, `thunarcpp-osd`, `thunarcpp-logout-backdrop`) as borderless special layers, focuses Lock Screen shields cleanly, and hands over all windows cleanly on `--replace` with Openbox, IceWM, and Fluxbox.
  * Full GTK3 `_NET_WM_SYNC_REQUEST` / `_NET_WM_FRAME_DRAWN` frame pacing so `thunarcpp` tabs, split panes, and dialogs never stall, while sleeping at **0.0% idle CPU** (`poll()` + queued XCB event draining).
  * Respects `$XDG_CONFIG_HOME`, guards `<execinfo.h>` for `musl` distros, and launches terminals via smart `"auto"` detection (`xfce4-terminal` D-Bus / `--disable-server` safe launch, `alacritty`, `kitty`, `konsole`, `gnome-terminal`, `ptyxis`, `lxterminal`, `xterm`).
* **Multi-Monitor & EWMH Urgency Support**:
  * Spawns new windows on the monitor under the mouse pointer, moves active windows across monitors (`Super+Shift+Left/Right`), calculates per-monitor `_NET_WM_STRUT_PARTIAL` workareas so panels only reserve space on their own display, and highlights urgent windows (`_NET_WM_STATE_DEMANDS_ATTENTION` / `WM_HINTS`) with an amber border glow.
* **Server-Side Decorations & Interactive Window Menu**:
  * Anti-aliased SDF rounded corners, drop shadows (automatically skipped on GTK3 CSD windows to prevent double shadows), active window glow, inactive window dimming/desaturation, Pango window titles, `_NET_WM_ICON` icons, and light/dark theme-adaptive minimize/maximize/close buttons.
  * Right-click any titlebar or press **`Alt+Space` / `Alt+F3`** to open the built-in OpenGL Window Menu (*Minimize*, *Maximize*, *Shade*, *Keep Above*, *Fullscreen*, *All Desktops*, *Move to Workspace*, *Desktop Effects...*, *Close*).
* **Animations & Multi-Workspace Effects**:
  * Velocity-coupled **Wobbly Windows** spring physics, smooth `20×20` mesh **Magic Lamp** / **Fade** minimize, **Desktop Cube (3D)** / **Workspace Slide**, **Exposé Window Overview** (top-left hot corner or **`Super+F9`**), and live **`Alt+Tab`** window switcher with thumbnails.
* **Live Config Reload (`$XDG_CONFIG_HOME/my_compositor.conf`)**:
  * Auto-creates `~/.config/my_compositor.conf` on first launch and reloads live via `inotify` on save.
  * Supports per-app rules (`opacity_rule`, `blur_rule`, `radius_rule`, `workspace_rule`), custom `Super` keybindings (`bind=KeySym:command`), and `autostart=` commands.

---

### ⌨️ Default Shortcuts

| Shortcut | Action |
| :--- | :--- |
| **`Super + Return`** | Launch Terminal (`terminal_cmd=auto`) |
| **`Super + F9`** / **Top-Left Hot Corner** | Toggle Exposé Window Overview |
| **`Alt + Tab`** / **`Alt + Shift + Tab`** | Cycle Windows & Fullscreen Games on Current Workspace |
| **`Alt + F4`** | Close Active Window |
| **`Alt + Space`** / **`Alt + F3`** | Open Window Operations & Desktop Effects Menu |
| **`Super + 1..4`** / **`Super + Shift + 1..4`** | Switch Workspace 1–4 / Move Window to Workspace 1–4 |
| **`Super + Left / Right / Up / Down`** | Snap Left / Snap Right / Maximize / Restore-Minimize (`Ctrl` for quarter-tiling) |
| **`Super + Shift + Left / Right`** | Move Active Window to Adjacent Monitor (Multi-Monitor) |
| **`Super + F`** / **`Alt + Enter`** / **`Super + D`** | Toggle Fullscreen / Show Desktop |
| **`Alt + Left-Drag`** / **`Alt + Right-Drag`** | Move / Resize Any Window |
| **`Super + Shift + Q`** | Exit `OxygenKWM` cleanly |

---

### 🛠️ Build & Run

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j\$(nproc)
./build/oxygenkwm --replace
```
