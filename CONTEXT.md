# Project Context & Architecture: OxygenKWM (`compositor.cpp` v1.0.0)

## Overview
**OxygenKWM** (`oxygenkwm`) is a standalone, single-file **C++17 / XCB / OpenGL 3.3 + GLX** compositing window manager for X11. It combines an EWMH/ICCCM-compliant window manager, server-side Pango/Cairo titlebars, Dual-Kawase blur, hardware fullscreen unredirection, and zero-idle-CPU event scheduling into a single lightweight binary (`compositor.cpp`) with no external desktop-environment dependencies.

---

## Core Architecture & Pipeline

### 1. X11 / XCB Window Management & Event Loop
* **Selection & Handover (`init` / `cleanup`)**:
  * Claims `WM_S<screen>` and `_NET_WM_CM_S<screen>` with server timestamps (`PropertyNotify` on `owner_win`) and supports `--replace` handover from existing window managers (Openbox, IceWM, Fluxbox, Xfwm4, etc.) by reparenting and adopting active frames/clients cleanly.
  * Restores all mapped, maximized, and hidden workspace windows back into `NormalState` (clearing stale `_NET_WM_STATE` flags) and releases `SubstructureRedirect` on exit or `--replace`.
* **Zero-Idle-CPU Event Scheduling & Safe Pointer Replay (`run`)**:
  * Uses `poll()` on the XCB file descriptor and `inotify` config watcher with an infinite timeout (`-1`) whenever no animations or dirty frames are pending (`0.0%` idle CPU usage, single-frame damage redraws, and no-op `ConfigureNotify` filtering).
  * Releases synchronous passive root pointer grabs cleanly on desktop/panel interactions (`XCB_ALLOW_REPLAY_POINTER`), avoids intercepting desktop `Ctrl+Scroll` zoom or `Alt+Drag` on special windows, and preserves negative `Y` coordinates for top auto-hide panels.
* **Input-Only Decoration Windows (`sync_decor_input_window`)**:
  * Creates `XCB_WINDOW_CLASS_INPUT_ONLY` border/titlebar proxy windows shaped via `XShapeCombineRectangles` (`ShapeBounding` & `ShapeInput`) beneath each decorated frame to capture titlebar clicks, double-clicks, right-click menus, and 8-direction resize edge cursors (`decor_dirty` gated).
* **Layer Caching & Fullscreen Dock Hiding (`compute_window_layer` / `enforce_stacking_layers`)**:
  * Classifies windows into 4 cached stacking layers (`0 = Desktop`, `1 = Normal`, `2 = Dock`, `3 = Overlay/Keep-Above` including `_NET_WM_WINDOW_TYPE_UTILITY`) on map and property changes, and automatically stacks `Dock` panels beneath active-workspace fullscreen windows (`has_fs`) so panels stay hidden behind fullscreen games/apps.

### 2. OpenGL 3.3 / GLX Rendering & Shaders
* **Zero-Copy Texture Binding (`bind_window_texture` / `refresh_window_texture`)**:
  * Binds redirected X11 window pixmaps directly to OpenGL textures via `GLX_EXT_texture_from_pixmap` (handling both 24-bit RGB and 32-bit ARGB visuals) with automatic `xcb_get_image` fallback when running under software rasterizers (`llvmpipe` / `LIBGL_ALWAYS_SOFTWARE`).
  * Supports both 24-bit and 32-bit `_XROOTPMAP_ID` root wallpaper pixmaps (`update_wallpaper`).
* **SDF Decoration & Window Shader (`vertex_shader_src` / `fragment_shader_src`)**:
  * Renders anti-aliased rounded corners (`roundedBoxSDF`), drop shadows, active window border glow, inactive window dimming/desaturation, Pango/Cairo rendered titles (`cached_font_desc`), `_NET_WM_ICON` icons, and hover-reactive close/maximize/minimize buttons.
  * Automatically bypasses server-side titlebars, shadows, and rounded corners for client-side decorated (`_GTK_FRAME_EXTENTS` / Motif borderless) and fullscreen windows (`mw.no_decor`).
  * Implements vertex-grid (`6×6` mesh) **Wobbly Windows** spring physics, **Magic Lamp** funnel minimize, and **Desktop Cube (3D)** / **Workspace Slide** transitions.
* **Dual-Kawase Blur & Partial Damage (`run_kawase_blur` / `render`)**:
  * Renders visible windows into `scene_fbo` and runs half/quarter-resolution Kawase down/up passes only when a transparent or blurred window is visible on the active workspace.
  * Uses `GL_SCISSOR_TEST` + `glXCopySubBufferMESA` for partial screen updates when full-screen animations are inactive.
* **Hardware Fullscreen Unredirection, `Alt+Enter` Toggle & Game Resolution Adaptation (`wm_toggle_fullscreen` / `update_fullscreen_unredirect` / `handle_screen_resize`)**:
  * Supports `Super+F` and `Alt+Return` (`Alt+Enter`) fullscreen toggling with synthetic `ConfigureNotify` events, texture rebinding, and decoration proxy teardown so SDL2/OpenGL games resize immediately.
  * Unredirects fullscreen and monitor-covering borderless windows (including SDL2/Motif and ARGB game windows) on the active workspace and short-circuits all OpenGL rendering passes while unredirected (`0%` compositor GPU overhead), automatically re-redirecting when popups, menus, `Alt+Tab`, or Exposé overview open.
  * Adapts fullscreen game geometries and unredirect bounding shapes dynamically across `XRandR` resolution switches and fullscreen `ConfigureRequest` mode changes.

### 3. Multi-Monitor, Workspaces & EWMH Features
* **Multi-Monitor & Per-Monitor Struts (`XRandR` / `refresh_struts` / `monitor_workarea`)**:
  * Tracks active CRTC geometries and refresh rates (`update_monitors` / `handle_screen_resize`), spawns new windows on the monitor under the pointer (`get_point_monitor`), and moves active windows across monitors via `Super+Shift+Left/Right` (`move_window_to_adjacent_monitor`).
  * Parses full 12-cardinal `_NET_WM_STRUT_PARTIAL` span ranges (`StrutRect`), intersects them per-monitor in `monitor_workarea()`, dynamically re-fits maximized windows whenever panel struts change (`refresh_struts`), and handles `_NET_MOVERESIZE_WINDOW` for external Aero window snapping.
* **Virtual Workspaces & Overview**:
  * 4 EWMH workspaces (`_NET_NUMBER_OF_DESKTOPS`, `_NET_CURRENT_DESKTOP`, `_NET_WM_DESKTOP`) with sticky (`All Desktops`) support, OSD workspace pill indicator, interactive **Exposé Window Overview** (`Super+F9` or top-left hot corner), and thumbnail **`Alt+Tab`** switcher.
* **EWMH Urgency & Built-in OpenGL Menus**:
  * Monitors `_NET_WM_STATE_DEMANDS_ATTENTION` and ICCCM `WM_HINTS` urgency flags, highlighting unfocused urgent windows with an amber border glow until focused.
  * Built-in OpenGL **Window Operations Menu** (`Alt+Space` / `Alt+F3` / titlebar right-click) and live **Desktop Effects Dialog** that persists toggles back to `~/.config/my_compositor.conf`.

---

## Configuration (`~/.config/my_compositor.conf`)
Live-reloaded automatically via `inotify` whenever saved:
* **Visuals & Animations**: `corner_radius`, `shadow_size`, `wobble_strength`, `fade_speed`, `fade_minimize`, `magic_lamp_speed`, `inactive_dim`, `active_border_width`, `active_border_color=r,g,b`, `dpi_scale`, `ws_slide`, `desktop_cube`, `window_glow`.
* **Behavior & Performance**: `unredirect_fullscreen`, `hot_corner`, `vsync`, `terminal_cmd`.
* **Per-App Rules**: `opacity_rule=<class>:<0.1..1.0>`, `blur_rule=<class>:<0|1>`, `radius_rule=<class>:<px>`, `workspace_rule=<class>:<1..4>`.
* **Keybindings & Autostart**: `bind=<KeySym>:<shell_command>`, `autostart=<shell_command>`.
