# Project Context & Architecture: OxygenKWM (`compositor.cpp` v1.0.0)

## Overview
**OxygenKWM** (`oxygenkwm`) is a standalone, single-file **C++17 / XCB / OpenGL 3.3 + GLX** compositing window manager for X11. It provides KDE KWin-inspired desktop effects, server-side Pango/Cairo titlebars, Dual-Kawase blur, hardware fullscreen unredirection, and zero-idle-CPU event scheduling in a single lightweight binary (`compositor.cpp`) built for **Thunar++** (`thunarcpp -d`) and multi-distro X11 sessions (Ubuntu, Debian, Arch, Fedora, Void, Alpine).

---

## Core Architecture & Pipeline

### 1. X11 / XCB Window Management & Event Loop
* **Selection, Multi-Distro Paths & Handover (`init` / `cleanup`)**:
  * Claims `WM_S<screen>` and `_NET_WM_CM_S<screen>` with server timestamps (`PropertyNotify` on `owner_win`) and supports `--replace` handover from Openbox, IceWM, Fluxbox, Xfwm4, or a stalled `oxygenkwm` instance (`_NET_WM_PID` `SIGTERM`/`SIGKILL` escalation), restoring preferred `XRandR` display modes (`restore_preferred_randr_modes()`) and mapping all workspace/minimized windows in `NormalState` before releasing `SubstructureRedirect`.
  * Resolves `$XDG_CONFIG_HOME` (falling back to `~/.config`), guards `<execinfo.h>` under `#ifdef __GLIBC__` for `musl` distros, and launches terminals via `"auto"` detection (`xfce4-terminal` with D-Bus vs. `--disable-server` isolation and `unsetenv("TPP_XSESSION")`, plus `alacritty`, `kitty`, `konsole`, `gnome-terminal`, `ptyxis`, `lxterminal`, `xterm`).
* **Zero-Idle-CPU Event Loop & GTK3 Frame Sync (`run` / `flush_frame_drawn_events`)**:
  * Drains both `xcb_poll_for_event()` and `xcb_poll_for_queued_event()` before sleeping in `poll()` (`0.0%` idle CPU), batches `XSyncQueryCounter` once per dirty window frame, and emits `_NET_WM_FRAME_DRAWN` + `_NET_WM_FRAME_TIMINGS` across redirected, covered, and unredirected paths so GTK3 (`thunarcpp`) never stalls on tab/pane transitions.
* **Thunar++ Desktop, Panel & Popup Integration (`sync_client_click_grab` / `get_window_role`)**:
  * Uses per-inactive-window `Button 1` grabs (`sync_client_click_grab()`) with **zero passive button grabs on `screen->root`**, keeping panel hover, Start Menu / Calendar / Power / Volume / Wi-Fi popover grabs, and desktop rubberband selection 100% native while raising unfocused windows on click.
  * Identifies `WM_WINDOW_ROLE` `thunarcpp-*` windows (`thunarcpp-desktop`, `thunarcpp-osd`, `thunarcpp-logout-backdrop`) and EWMH docks/popups as borderless special layers, grants X11 input focus to fullscreen `override_redirect` Lock Screen shields, and destroys `InputOnly` `decor_win` proxies immediately on `UnmapNotify`.

### 2. OpenGL 3.3 / GLX Rendering & Shaders
* **Zero-Copy Texture Binding (`bind_window_texture` / `refresh_window_texture`)**:
  * Binds 24-bit RGB and 32-bit ARGB window pixmaps via `GLX_EXT_texture_from_pixmap` (reusing pixmaps across `override_redirect` damage updates) with automatic `xcb_get_image` fallback on `llvmpipe`/`softpipe`/`swrast` and GLSL 1.20 down-conversion (`adapt_glsl`).
* **SDF Decorations, Theme-Adaptive Controls & Smooth Animations (`fragment_shader_src` / `render`)**:
  * Renders anti-aliased rounded corners (`roundedBoxSDF`), active glow, inactive dimming/desaturation, Pango titles, `_NET_WM_ICON` icons, and light/dark theme-adaptive window buttons while bypassing duplicate drop shadows on GTK3 CSD (`_GTK_FRAME_EXTENTS`) windows and restoring titlebars cleanly when exiting fullscreen.
  * Uses a `20×20` vertex deformation grid for **Wobbly Windows** (velocity-coupled spring physics), **Magic Lamp** minimize/restore (staying solid until the final `22%` dock entry), and **Desktop Cube (3D)** / **Workspace Slide**, plus smooth `Alt+Tab` cards and **Exposé Overview** (`Super+F9` / top-left hot corner).
* **Dual-Kawase Blur & Fullscreen Game Unredirection (`run_kawase_blur` / `update_fullscreen_unredirect`)**:
  * Detects both EWMH `_NET_WM_STATE_FULLSCREEN` and monitor-covering borderless/OR games (`is_effective_fullscreen`), raising them above docks/normal windows, including them in `Alt+Tab` without blocking GLX pixmap binds mid-flip, and fully releasing `overlay_win` + `XCompositeRedirectSubwindows` (`unredirect_fullscreen=1`) for zero-overhead native OpenGL/Vulkan scanout, automatically restoring `XRandR` modes and re-acquiring compositing on exit or `Alt+Tab`.

### 3. Multi-Monitor, Workspaces & Configuration (`~/.config/my_compositor.conf`)
* Tracks `XRandR` CRTCs/refresh rates, per-monitor `_NET_WM_STRUT_PARTIAL` workareas, 4 EWMH workspaces with sticky support, urgency border highlights, and `inotify` live reload of `~/.config/my_compositor.conf` (`corner_radius`, `shadow_size`, `wobble_strength`, `fade_speed`, `fade_minimize`, `magic_lamp_speed`, `inactive_dim`, `active_border_width`, `active_border_color`, `dpi_scale`, `ws_slide`, `desktop_cube`, `window_glow`, `unredirect_fullscreen`, `hot_corner`, `vsync`, `terminal_cmd`, `opacity_rule`, `blur_rule`, `radius_rule`, `workspace_rule`, `bind`, `autostart`).
