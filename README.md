# OxygenKWM — Standalone X11 / OpenGL Compositing Window Manager

**OxygenKWM** (`compositor.cpp`) is a lightweight, zero-framework, single-file **C++17 / XCB / OpenGL 3.3 + GLX** compositing window manager with server-side Pango/Cairo titlebars, Dual-Kawase blur, live configuration hot-reload (`inotify`), and hardware fullscreen unredirection.

---

### ✨ Features

* **OpenGL / GLX Compositing & Dual-Kawase Blur**:
  * Zero-copy `GLX_EXT_texture_from_pixmap` binding (with automatic `XGetImage` software fallback for `llvmpipe`/VMs).
  * Multi-pass Dual-Kawase background blur (`GL_FRAMEBUFFER` half/quarter downsampling + upsampling) for transparent windows and per-app rules.
  * Fullscreen unredirection (`unredirect_fullscreen=1`) with zero-GPU-pass compositor bypass during fullscreen games, dynamic `XRandR` / game resolution adaptation, automatic dock panel hiding behind active fullscreen windows, and automatic suspension when popups, menus, or `Alt+Tab` appear.
* **Multi-Monitor & EWMH Urgency Support**:
  * Spawns new windows on the monitor under the mouse pointer, moves active windows across monitors (`Super+Shift+Left/Right`), calculates per-monitor `_NET_WM_STRUT_PARTIAL` workareas so panels only reserve space on their own display, and highlights urgent windows (`_NET_WM_STATE_DEMANDS_ATTENTION` / `WM_HINTS`) with an amber border glow.
  * Sleeps at **0.0% idle CPU** (`poll(-1)` with zero timer wakeups and single-frame partial-damage redraws), supports `_NET_MOVERESIZE_WINDOW` Aero window snapping and `_NET_WM_WINDOW_TYPE_UTILITY` overlays, dynamically re-fits maximized windows when panel struts change, and cleanly replays desktop/panel input without intercepting desktop zoom or auto-hide panel geometry.
* **Server-Side Decorations & Interactive Window Menu**:
  * Anti-aliased SDF rounded corners, drop shadows, active window glow, inactive window dimming/desaturation, Pango window titles, `_NET_WM_ICON` icons, and minimize/maximize/close buttons (automatically bypassed for CSD/GTK3 apps).
  * Right-click any titlebar or press **`Alt+Space` / `Alt+F3`** to open the built-in OpenGL Window Menu (*Minimize*, *Maximize*, *Shade*, *Keep Above*, *Fullscreen*, *All Desktops*, *Move to Workspace*, *Desktop Effects...*, *Close*).
* **Animations & Multi-Workspace Effects**:
  * **Wobbly Windows** spring physics, **Magic Lamp** / **Fade** minimize, **Desktop Cube (3D)** / **Workspace Slide**, **Exposé Window Overview** (top-left hot corner or **`Super+F9`**), and live **`Alt+Tab`** window switcher with thumbnails.
* **Live Config Reload (`~/.config/my_compositor.conf`)**:
  * Auto-creates `~/.config/my_compositor.conf` on first launch and reloads live via `inotify` on save.
  * Supports per-app rules (`opacity_rule`, `blur_rule`, `radius_rule`, `workspace_rule`), custom `Super` keybindings (`bind=KeySym:command`), and `autostart=` commands.

---

### ⌨️ Default Shortcuts

| Shortcut | Action |
| :--- | :--- |
| **`Super + Return`** | Launch Terminal (`terminal_cmd`) |
| **`Super + F9`** / **Top-Left Hot Corner** | Toggle Exposé Window Overview |
| **`Alt + Tab`** / **`Alt + Shift + Tab`** | Cycle Windows on Current Workspace |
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
