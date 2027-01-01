#define GL_GLEXT_PROTOTYPES
#include <X11/Xlib-xcb.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/cursorfont.h>
#include <X11/extensions/shape.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/sync.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <xcb/xcb.h>
#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/xfixes.h>
#include <X11/extensions/Xrandr.h>

#include <iostream>
#include <fstream>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <unistd.h>
#include <sys/inotify.h>
#include <csignal>
#ifdef __GLIBC__
#include <execinfo.h>
#endif
#include <poll.h>
#include <chrono>
#include <pango/pangocairo.h>
static volatile sig_atomic_t g_running = 1;
static xcb_connection_t* g_crash_conn = nullptr;
static xcb_window_t g_crash_root = XCB_NONE;

PFNGLXBINDTEXIMAGEEXTPROC glXBindTexImageEXT = nullptr;
PFNGLXRELEASETEXIMAGEEXTPROC glXReleaseTexImageEXT = nullptr;
PFNGLXSWAPINTERVALEXTPROC glXSwapIntervalEXT = nullptr;
PFNGLXCOPYSUBBUFFERMESAPROC glXCopySubBufferMESA = nullptr;
typedef int (*PFNGLXGETVIDEOSYNCSGIPROC)(unsigned int* count);
typedef int (*PFNGLXWAITVIDEOSYNCSGIPROC)(int divisor, int remainder, unsigned int* count);
PFNGLXGETVIDEOSYNCSGIPROC glXGetVideoSyncSGI = nullptr;
PFNGLXWAITVIDEOSYNCSGIPROC glXWaitVideoSyncSGI = nullptr;

struct Config {
    float corner_radius = 10.0f;
    float shadow_size = 16.0f;
    float wobble_strength = 0.0f;
    float magic_lamp_speed = 0.13f;
    float fade_speed = 0.15f;
    float osd_fade_speed = 0.018f;
    float inactive_dim = 0.12f;
    float active_border_width = 1.5f;
    float dpi_scale = 1.0f;
    float border_r = 0.45f, border_g = 0.72f, border_b = 1.0f;
    std::string ui_font = "Sans 10";
    bool dark_theme = true;
    int unredirect_fullscreen = 1;
    int hot_corner = 1;
    int vsync = 1;
    int fade_minimize = 1;
    int ws_slide = 1;
    int desktop_cube = 0;
    int window_glow = 1;
    std::string terminal_cmd = "auto";
    std::vector<std::string> autostart_cmds;
};

const char* vertex_shader_src = R"(
#version 330 core
layout (location = 0) in vec2 aPos;
layout (location = 1) in vec2 aTexCoord;
out vec2 TexCoord;
out vec2 FragPos;
out vec2 ScreenUV;
uniform vec2 uScreenSize;
uniform vec4 uWinRect;
uniform float uScale;
uniform vec2 uWobbleOffset;
uniform float uMinimizeProgress;
uniform vec2 uDockTarget;
uniform float uCubeAngle;

void main() {
    vec2 center = uWinRect.xy + uWinRect.zw * 0.5;
    vec2 scaledSize = uWinRect.zw * uScale;
    vec2 topLeft = center - scaledSize * 0.5;
    vec2 wobble = vec2(uWobbleOffset.x * (aPos.y * aPos.y) * 1.35, uWobbleOffset.y * sin(aPos.x * 3.1415926) * aPos.y * 0.85);
    vec2 pixelPos = topLeft + aPos * scaledSize + wobble;

    if (uMinimizeProgress > 0.001) {
        bool dockTop = (uDockTarget.y < uScreenSize.y * 0.5);
        float yNorm = dockTop ? (1.0 - aPos.y) : aPos.y;
        float yFactor = clamp((yNorm + uMinimizeProgress * 1.35) - 0.35, 0.0, 1.0);
        float curve = smoothstep(0.0, 1.0, yFactor) * uMinimizeProgress;
        float funnelWidth = mix(scaledSize.x, 36.0, curve);
        float targetX = mix(center.x, uDockTarget.x, curve);
        float localX = (aPos.x - 0.5) * funnelWidth;
        float wave = sin(aPos.y * 3.1415926) * 16.0 * curve * sign(uDockTarget.x - center.x);
        pixelPos.x = targetX + localX + wave;
        pixelPos.y = mix(pixelPos.y, uDockTarget.y, pow(uMinimizeProgress, 1.35) * (0.35 + 0.65 * yNorm));
    }

    FragPos = aPos * uWinRect.zw;
    TexCoord = aTexCoord;
    ScreenUV = vec2(pixelPos.x / uScreenSize.x, 1.0 - (pixelPos.y / uScreenSize.y));
    vec2 ndc = (pixelPos / uScreenSize) * 2.0 - 1.0;
    if (abs(uCubeAngle) > 0.001) {
        float c = cos(uCubeAngle), s = sin(uCubeAngle);
        float z = (1.0 - c) + ndc.x * s;
        float w = max(0.35, 1.0 + z * 0.45);
        gl_Position = vec4(ndc.x * c / w, -ndc.y / w, 0.0, 1.0);
    } else {
        gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
    }
}
)";

const char* fragment_shader_src = R"(
#version 330 core
in vec2 TexCoord;
in vec2 FragPos;
in vec2 ScreenUV;
out vec4 FragColor;
uniform sampler2D uWindowTex;
uniform sampler2D uBlurTex;
uniform vec2 uWinSize;
uniform float uOpacity;
uniform float uRadius;
uniform float uShadowSize;
uniform float uDimAmount;
uniform bool uNoDecor;
uniform bool uHasAlpha;
uniform bool uUseBlur;
uniform bool uIsFocused;
uniform float uBorderWidth;
uniform vec3 uBorderColor;
uniform float uTitleH;
uniform float uDpiScale;
uniform int uHoverBtn;
uniform sampler2D uTitleTex;
uniform sampler2D uIconTex;
uniform bool uHasTitle;
uniform bool uHasIcon;
uniform bool uDarkTheme;
uniform bool uOsdMode;
uniform bool uHideBtns;

float roundedBoxSDF(vec2 centerPos, vec2 size, float radius) {
    vec2 q = abs(centerPos) - size + radius;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - radius;
}

void main() {
    vec2 halfSize = uWinSize * 0.5;
    vec2 centerPos = FragPos - halfSize;
    float radius = uNoDecor ? 0.0 : uRadius;
    float shadowPad = uNoDecor ? 0.0 : uShadowSize;
    vec2 innerSize = halfSize - vec2(shadowPad);
    vec2 innerUV = (FragPos - vec2(shadowPad)) / (uWinSize - vec2(shadowPad * 2.0));
    float dist = roundedBoxSDF(centerPos, innerSize, radius);
    float winAlpha = 1.0 - smoothstep(-1.0, 1.0, dist);
    float shadowAlpha = uNoDecor ? 0.0 : (1.0 - smoothstep(0.0, shadowPad, dist)) * 0.45;
    if (innerUV.x >= 0.0 && innerUV.x <= 1.0 && innerUV.y >= 0.0 && innerUV.y <= 1.0 && winAlpha > 0.01) {
        if (uNoDecor) {
            vec4 texColor = texture(uWindowTex, innerUV);
            float a = (uHasAlpha && (uUseBlur || uOpacity < 0.99)) ? texColor.a : (uHasAlpha ? max(texColor.a, step(0.01, dot(texColor.rgb, vec3(1.0)))) : 1.0);
            FragColor = vec4(texColor.rgb * uOpacity, a * uOpacity);
            return;
        }
        vec2 boxSize = uWinSize - vec2(shadowPad * 2.0);
        vec2 boxPos = FragPos - vec2(shadowPad);
        vec3 baseRGB;
        if (boxPos.y < uTitleH) {
            float ty = boxPos.y / max(uTitleH, 1.0);
            float radGlow = exp(-pow((boxPos.x - boxSize.x * 0.5) / max(boxSize.x * 0.42, 1.0), 2.0)) * (1.0 - ty);
            vec3 topCol = uDarkTheme ? (uIsFocused ? vec3(0.18, 0.19, 0.21) : vec3(0.12, 0.12, 0.14)) : (uIsFocused ? vec3(0.93, 0.94, 0.96) : vec3(0.84, 0.85, 0.88));
            vec3 botCol = uDarkTheme ? (uIsFocused ? vec3(0.09, 0.10, 0.11) : vec3(0.07, 0.07, 0.08)) : (uIsFocused ? vec3(0.83, 0.85, 0.89) : vec3(0.76, 0.78, 0.81));
            baseRGB = mix(topCol, botCol, smoothstep(0.0, 1.0, ty)) + vec3(radGlow * (uIsFocused ? 0.12 : 0.03));
            if (boxPos.y < 1.2) baseRGB += vec3(uDarkTheme ? 0.16 : 0.08);
            if (boxPos.y > uTitleH - 1.2) baseRGB = uDarkTheme ? vec3(0.02) : vec3(0.62);
            float s = max(uDpiScale, 0.75);
            vec3 txtCol = uDarkTheme ? (uIsFocused ? vec3(0.96) : vec3(0.62)) : (uIsFocused ? vec3(0.10) : vec3(0.38));
            if (uOsdMode && uHasTitle) {
                vec2 gSize = vec2(12.0 * s, 16.0 * s);
                vec2 gUV = (boxPos - (boxSize - gSize) * 0.5) / gSize;
                if (gUV.x >= 0.0 && gUV.x <= 1.0 && gUV.y >= 0.0 && gUV.y <= 1.0) {
                    float glyph = texture(uTitleTex, gUV).r;
                    baseRGB = mix(baseRGB, txtCol, glyph);
                }
            }
            float icoOff = 10.0 * s;
            if (uHasIcon && !uOsdMode) {
                float isz = 16.0 * s;
                vec2 iUV = (boxPos - vec2(8.0 * s, (uTitleH - isz) * 0.5)) / isz;
                if (iUV.x >= 0.0 && iUV.x <= 1.0 && iUV.y >= 0.0 && iUV.y <= 1.0) {
                    vec4 ic = texture(uIconTex, iUV);
                    baseRGB = mix(baseRGB, ic.rgb, ic.a * (uIsFocused ? 1.0 : 0.75));
                }
                icoOff = 29.0 * s;
            }
            float btnAreaW = uHideBtns ? (6.0 * s) : (84.0 * s);
            float maxTitleW = boxSize.x - btnAreaW - icoOff - 8.0 * s;
            if (uHasTitle && !uOsdMode && boxPos.x > icoOff && boxPos.x < icoOff + maxTitleW) {
                vec2 tSz = vec2(textureSize(uTitleTex, 0));
                vec2 tUV = vec2((boxPos.x - icoOff) / max(tSz.x, 1.0), (boxPos.y - (uTitleH - tSz.y) * 0.5) / max(tSz.y, 1.0));
                if (tUV.x >= 0.0 && tUV.x <= 1.0 && tUV.y >= 0.0 && tUV.y <= 1.0) {
                    float glyph = texture(uTitleTex, tUV).a;
                    baseRGB = mix(baseRGB, txtCol, glyph);
                }
            }
            if (!uHideBtns) for (int b = 0; b < 3; ++b) {
                vec2 bc = vec2(boxSize.x - (16.0 + float(b) * 24.0) * s, uTitleH * 0.5);
                vec2 d = boxPos - bc / 1.0;
                float r = length(d) / s;
                if (r < 8.5) {
                    bool hov = (uHoverBtn == b + 1);
                    vec3 idleBg = uDarkTheme ? (uIsFocused ? vec3(0.23, 0.25, 0.28) : vec3(0.15)) : (uIsFocused ? vec3(0.75, 0.78, 0.83) : vec3(0.72));
                    vec3 hoverBg = (b == 0) ? vec3(0.88, 0.22, 0.24) : (uDarkTheme ? vec3(0.36, 0.40, 0.46) : vec3(0.62, 0.67, 0.74));
                    vec3 btnBg = hov ? hoverBg : idleBg;
                    baseRGB = mix(baseRGB, btnBg, smoothstep(8.5, 7.0, r));
                    vec3 idleFg = uDarkTheme ? (uIsFocused ? vec3(0.92) : vec3(0.55)) : (uIsFocused ? vec3(0.16) : vec3(0.42));
                    vec3 fg = hov ? ((b == 0 || uDarkTheme) ? vec3(1.0) : vec3(0.06)) : idleFg;
                    float ink = 0.0;
                    if (b == 0) ink = smoothstep(1.3, 0.5, min(abs(d.x - d.y), abs(d.x + d.y))) * step(max(abs(d.x), abs(d.y)), 3.6);
                    else if (b == 1) ink = smoothstep(1.1, 0.4, abs(max(abs(d.x), abs(d.y)) - 3.3));
                    else ink = smoothstep(1.1, 0.4, abs(d.y + 1.5)) * step(abs(d.x), 3.6);
                    baseRGB = mix(baseRGB, fg, ink);
                }
            }
        } else {
            vec2 clientUV = vec2(boxPos.x / boxSize.x, (boxPos.y - uTitleH) / max(boxSize.y - uTitleH, 1.0));
            vec4 texColor = texture(uWindowTex, clientUV);
            if (!uHasAlpha || (!uUseBlur && uOpacity >= 0.99)) texColor.a = 1.0;
            baseRGB = texColor.rgb;
            if (texColor.a < 0.99) {
                vec3 blurredBg = uUseBlur ? texture(uBlurTex, ScreenUV).rgb : vec3(0.10, 0.10, 0.11);
                baseRGB = blurredBg * (1.0 - texColor.a) + texColor.rgb;
            }
        }
        float luma = dot(baseRGB, vec3(0.299, 0.587, 0.114));
        baseRGB = mix(baseRGB, vec3(luma), clamp(uDimAmount * 2.2, 0.0, 0.45));
        baseRGB = mix(baseRGB, vec3(0.05, 0.06, 0.09), uDimAmount);
        float bw = uIsFocused ? max(1.2, uBorderWidth) : 1.0;
        float borderBand = smoothstep(-bw - 0.8, -bw * 0.4, dist) * (1.0 - smoothstep(-0.6, 0.3, dist));
        vec3 bCol = uIsFocused ? uBorderColor : vec3(0.85, 0.90, 0.98);
        float borderAlpha = uIsFocused ? (uBorderWidth > 0.01 ? 0.75 : 0.16) : 0.07;
        baseRGB = mix(baseRGB, bCol, borderBand * borderAlpha);
        float glow = (uIsFocused && uBorderWidth > 0.01 && dist > 0.0) ? exp(-dist * 0.24) * 0.28 : 0.0;
        vec4 shadowCol = vec4(uBorderColor * glow, max(shadowAlpha, glow));
        float effWinAlpha = (!uHasAlpha && dist < -1.0) ? 1.0 : winAlpha;
        vec4 finalCol = mix(shadowCol, vec4(baseRGB, 1.0), effWinAlpha);
        FragColor = vec4(finalCol.rgb * uOpacity, finalCol.a * uOpacity);
    } else {
        FragColor = vec4(0.0, 0.0, 0.0, shadowAlpha * uOpacity);
    }
}
)";

const char* simple_quad_vs = R"(
#version 330 core
layout (location = 0) in vec2 aPos;
layout (location = 1) in vec2 aTexCoord;
out vec2 TexCoord;
void main() {
    TexCoord = vec2(aTexCoord.x, 1.0 - aTexCoord.y);
    gl_Position = vec4(aPos * 2.0 - 1.0, 0.0, 1.0);
}
)";

const char* wallpaper_fs = R"(
#version 330 core
in vec2 TexCoord;
out vec4 FragColor;
uniform sampler2D uTex;
uniform float uDim;
void main() { FragColor = vec4(texture(uTex, TexCoord).rgb * (1.0 - uDim), 1.0); }
)";

const char* kawase_down_fs = R"(
#version 330 core
in vec2 TexCoord;
out vec4 FragColor;
uniform sampler2D uTex;
uniform vec2 uHalfPixel;
void main() {
    vec4 sum = texture(uTex, TexCoord) * 4.0;
    sum += texture(uTex, TexCoord - uHalfPixel * 2.0);
    sum += texture(uTex, TexCoord + uHalfPixel * 2.0);
    sum += texture(uTex, TexCoord + vec2(uHalfPixel.x, -uHalfPixel.y) * 2.0);
    sum += texture(uTex, TexCoord - vec2(uHalfPixel.x, -uHalfPixel.y) * 2.0);
    FragColor = sum / 8.0;
}
)";

const char* kawase_up_fs = R"(
#version 330 core
in vec2 TexCoord;
out vec4 FragColor;
uniform sampler2D uTex;
uniform vec2 uHalfPixel;
void main() {
    vec4 sum = texture(uTex, TexCoord + vec2(-uHalfPixel.x * 4.0, 0.0));
    sum += texture(uTex, TexCoord + vec2(-uHalfPixel.x * 2.0, uHalfPixel.y * 2.0)) * 2.0;
    sum += texture(uTex, TexCoord + vec2(0.0, uHalfPixel.y * 4.0));
    sum += texture(uTex, TexCoord + vec2(uHalfPixel.x * 2.0, uHalfPixel.y * 2.0)) * 2.0;
    sum += texture(uTex, TexCoord + vec2(uHalfPixel.x * 4.0, 0.0));
    sum += texture(uTex, TexCoord + vec2(uHalfPixel.x * 2.0, -uHalfPixel.y * 2.0)) * 2.0;
    sum += texture(uTex, TexCoord + vec2(0.0, -uHalfPixel.y * 4.0));
    sum += texture(uTex, TexCoord + vec2(-uHalfPixel.x * 2.0, -uHalfPixel.y * 2.0)) * 2.0;
    FragColor = sum / 12.0;
}
)";

struct OverviewSlot {
    xcb_window_t id;
    float x, y, w, h;
};

struct MonitorRect {
    int16_t x = 0, y = 0;
    uint16_t w = 1920, h = 1080;
};

struct ManagedWindow {
    xcb_window_t id;
    xcb_window_t client_id = XCB_NONE;
    xcb_window_t decor_win = XCB_NONE;
    int decor_fx = -99999, decor_fy = -99999, decor_fw = -1, decor_fh = -1, decor_pad = -1;
    XSyncCounter sync_counter = 0;
    XSyncCounter ext_sync_counter = 0;
    XSyncValue sync_val{};
    uint64_t pending_frame_num = 0;
    bool needs_frame_drawn = false;
    int16_t x = 0, y = 0;
    uint16_t width = 1, height = 1;
    uint16_t tex_w = 0, tex_h = 0;
    bool is_maximized = false;
    bool override_redirect = false;
    xcb_pixmap_t pixmap = XCB_NONE;
    GLXPixmap glx_pixmap = 0;
    GLuint texture = 0;
    xcb_damage_damage_t damage = XCB_NONE;
    xcb_damage_damage_t child_damage = XCB_NONE;
    bool closing = false;
    bool minimizing = false;
    bool minimized_hidden = false;
    bool no_decor = false;
    bool has_csd = false;
    bool has_alpha = false;
    bool use_ximage_fallback = false;
    bool is_fullscreen = false;
    bool keep_above = false;
    bool shaded = false;
    bool sticky = false;
    bool urgent = false;
    bool is_special_type = false;
    bool is_passive_overlay = false;
    bool is_popup_menu = false;
    bool is_non_fs_type = false;
    std::string cached_role;
    int cached_layer = 1; // 0=desk, 1=normal, 2=dock, 3=overlay
    uint32_t pid = 0;
    int workspace = 0;
    float hover_scale = 1.0f;
    float opacity = 1.0f;
    float rule_opacity = 1.0f;
    int rule_blur = -1;
    float rule_radius = -1.0f;
    float scale = 1.0f;
    float dim = 0.0f;
    float minimize_progress = 0.0f;
    float icon_x = -1.0f, icon_y = -1.0f;
    float wobble_x = 0.0f, wobble_y = 0.0f;
    float vel_x = 0.0f, vel_y = 0.0f;
    float cur_x = 0.0f, cur_y = 0.0f, cur_w = 1.0f, cur_h = 1.0f;
    int16_t saved_x = 100, saved_y = 100;
    uint16_t saved_w = 800, saved_h = 600;
    GLuint title_tex = 0;
    GLuint icon_tex = 0;
    std::string title_text;
    int hover_btn = 0;
};

static std::string get_xdg_config_dir() {
    if (const char* xdg = getenv("XDG_CONFIG_HOME"); xdg && *xdg) return xdg;
    if (const char* home = getenv("HOME"); home && *home) return std::string(home) + "/.config";
    return "/tmp";
}

class Compositor {
private:
    Display* dpy = nullptr;
    xcb_connection_t* conn = nullptr;
    xcb_screen_t* screen = nullptr;
    xcb_window_t overlay_win = XCB_NONE;
    xcb_window_t gl_child_win = XCB_NONE;
    GLXWindow glx_overlay_win = 0;
    GLXContext gl_ctx = nullptr;
    GLXFBConfig fb_config = nullptr;
    GLXFBConfig fb_config_rgb = nullptr;
    GLXFBConfig ov_fb_config = nullptr;
    Config cfg;

    GLuint shader_prog = 0, kawase_down_prog = 0, kawase_up_prog = 0, wp_prog = 0;
    GLint u_screen_size = -1, u_win_rect = -1, u_win_size = -1, u_scale = -1, u_opacity = -1, u_radius = -1, u_shadow_size = -1;
    GLint u_dim_amount = -1, u_no_decor = -1, u_has_alpha = -1, u_use_blur = -1, u_is_focused = -1, u_border_width = -1, u_border_color = -1;
    GLint u_wobble = -1, u_min_prog = -1, u_dock_target = -1, u_cube_angle = -1, u_win_tex = -1, u_blur_tex = -1, u_title_h = -1, u_dpi_scale = -1, u_hover_btn = -1, u_title_tex = -1, u_has_title = -1;
    GLint u_down_half = -1, u_up_half = -1, u_osd_mode = -1, u_hide_btns = -1, u_icon_tex = -1, u_has_icon = -1, u_dark_theme = -1, u_wp_dim = -1;
    GLuint mesh_vao = 0, mesh_vbo = 0, quad_vao = 0, quad_vbo = 0;
    int mesh_vertex_count = 0;

    GLuint scene_fbo = 0, scene_tex = 0;
    GLuint blur_fbo[2] = {0, 0}, blur_tex[2] = {0, 0};
    GLXPixmap wp_glx_pixmap = 0;
    GLuint wp_texture = 0;

    std::unordered_map<xcb_window_t, ManagedWindow> windows;
    std::unordered_map<xcb_damage_damage_t, xcb_window_t> damage_to_win;
    std::unordered_map<xcb_window_t, xcb_window_t> client_to_frame;
    std::vector<xcb_window_t> dirty_windows;
    std::vector<xcb_window_t> stacking_order;
    std::vector<OverviewSlot> last_overview_slots;
    std::unordered_map<std::string, float> opacity_rules;
    std::unordered_map<std::string, int> blur_rules;
    std::unordered_map<std::string, float> radius_rules;
    std::unordered_map<std::string, int> workspace_rules;
    std::vector<std::pair<xcb_keycode_t, std::string>> custom_binds;
    std::vector<std::pair<std::string, std::string>> raw_binds;
    struct EffectsDialog {
        bool active = false;
        float x = 0.0f, y = 0.0f, w = 300.0f, h = 268.0f;
        int hover_row = -1;
        GLuint tex[7] = {0};
    } fx_dlg;

    void save_effect_prefs() {
        const char* home = getenv("HOME");
        if (!home) return;
        std::string cfg_path = get_xdg_config_dir() + "/my_compositor.conf";
        std::ifstream in(cfg_path);
        std::vector<std::string> lines;
        std::string ln;
        bool has_w = false, has_m = false, has_d = false, has_s = false, has_g = false, has_c = false;
        while (std::getline(in, ln)) {
            if (ln.rfind("wobble_strength=", 0) == 0) { lines.push_back("wobble_strength=" + std::to_string(cfg.wobble_strength)); has_w = true; }
            else if (ln.rfind("fade_minimize=", 0) == 0) { lines.push_back("fade_minimize=" + std::to_string(cfg.fade_minimize)); has_m = true; }
            else if (ln.rfind("inactive_dim=", 0) == 0) { lines.push_back("inactive_dim=" + std::to_string(cfg.inactive_dim)); has_d = true; }
            else if (ln.rfind("ws_slide=", 0) == 0) { lines.push_back("ws_slide=" + std::to_string(cfg.ws_slide)); has_s = true; }
            else if (ln.rfind("desktop_cube=", 0) == 0) { lines.push_back("desktop_cube=" + std::to_string(cfg.desktop_cube)); has_c = true; }
            else if (ln.rfind("window_glow=", 0) == 0) { lines.push_back("window_glow=" + std::to_string(cfg.window_glow)); has_g = true; }
            else lines.push_back(ln);
        }
        in.close();
        if (!has_w) lines.push_back("wobble_strength=" + std::to_string(cfg.wobble_strength));
        if (!has_m) lines.push_back("fade_minimize=" + std::to_string(cfg.fade_minimize));
        if (!has_d) lines.push_back("inactive_dim=" + std::to_string(cfg.inactive_dim));
        if (!has_s) lines.push_back("ws_slide=" + std::to_string(cfg.ws_slide));
        if (!has_c) lines.push_back("desktop_cube=" + std::to_string(cfg.desktop_cube));
        if (!has_g) lines.push_back("window_glow=" + std::to_string(cfg.window_glow));
        std::ofstream out(cfg_path);
        for (const auto& l : lines) out << l << "\n";
    }

    void refresh_fx_textures() {
        if (!fx_dlg.tex[0]) glGenTextures(7, fx_dlg.tex);
        int tw = (int)(fx_dlg.w - 24.0f), th = (int)(30.0f * cfg.dpi_scale);
        render_pango_label(fx_dlg.tex[0], "Desktop Effects", tw, th, true);
        render_pango_label(fx_dlg.tex[1], std::string(cfg.wobble_strength > 0.01f ? "☑  " : "☐  ") + "Wobbly Windows", tw, th, false);
        render_pango_label(fx_dlg.tex[2], std::string(cfg.fade_minimize == 0 ? "☑  " : "☐  ") + "Magic Lamp Minimize", tw, th, false);
        render_pango_label(fx_dlg.tex[3], std::string(cfg.desktop_cube ? "☑  " : (cfg.ws_slide ? "☑  " : "☐  ")) + (cfg.desktop_cube ? "Desktop Cube (3D)" : "Workspace Slide"), tw, th, false);
        render_pango_label(fx_dlg.tex[4], std::string(cfg.window_glow ? "☑  " : "☐  ") + "Active Window Glow", tw, th, false);
        render_pango_label(fx_dlg.tex[5], std::string(cfg.inactive_dim > 0.01f ? "☑  " : "☐  ") + "Dim & Desaturate Inactive", tw, th, false);
        render_pango_label(fx_dlg.tex[6], "Close", 80, th, true);
    }

    void open_fx_dialog() {
        fx_dlg.active = true;
        fx_dlg.w = 300.0f * cfg.dpi_scale;
        fx_dlg.h = 268.0f * cfg.dpi_scale;
        fx_dlg.x = ((float)screen->width_in_pixels - fx_dlg.w) * 0.5f;
        fx_dlg.y = ((float)screen->height_in_pixels - fx_dlg.h) * 0.5f;
        fx_dlg.hover_row = -1;
        refresh_fx_textures();
        auto* mgr = xcb_grab_keyboard_reply(conn, xcb_grab_keyboard(conn, 1, screen->root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC), nullptr);
        free(mgr);
        set_overlay_passthrough(false);
        redraw_frames = 2;
    }

    void close_fx_dialog() {
        if (!fx_dlg.active) return;
        xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
        fx_dlg.active = false;
        fx_dlg.hover_row = -1;
        save_effect_prefs();
        set_overlay_passthrough(!expose_overview);
        redraw_frames = 2;
    }

    struct WindowMenu {
        bool active = false;
        xcb_window_t target = XCB_NONE;
        float x = 0.0f, y = 0.0f, w = 196.0f, item_h = 26.0f;
        int hover_idx = -1;
        GLuint tex[11] = {0};
    } win_menu;

    void init_menu_textures(bool force_refresh = false) {
        if (win_menu.tex[0] && !force_refresh) return;
        const ManagedWindow* mw = (win_menu.target != XCB_NONE && windows.count(win_menu.target)) ? &windows[win_menu.target] : nullptr;
        bool chk[11] = {false, mw && mw->is_maximized, mw && mw->shaded, mw && mw->keep_above, mw && mw->is_fullscreen, mw && mw->sticky, false, false, false, false, false};
        const char* labels[11] = {
            "Minimize", "Maximize", "Shade Window", "Keep Above", "Fullscreen",
            "All Desktops", "To Desktop 1", "To Desktop 2", "To Desktop 3",
            "Effects...", "Close"
        };
        if (!win_menu.tex[0]) glGenTextures(11, win_menu.tex);
        for (int i = 0; i < 11; ++i) {
            std::string lbl = std::string(chk[i] ? "✓  " : "     ") + labels[i];
            render_pango_label(win_menu.tex[i], lbl, (int)(win_menu.w - 12.0f), (int)(win_menu.item_h - 4.0f), false);
        }
    }

    void open_win_menu(xcb_window_t target, float px, float py, int default_hover = -1) {
        win_menu.active = true;
        win_menu.target = target;
        win_menu.w = 196.0f * cfg.dpi_scale;
        win_menu.item_h = 26.0f * cfg.dpi_scale;
        float mh = win_menu.item_h * 11.0f;
        win_menu.x = std::clamp(px, 4.0f, std::max(4.0f, (float)screen->width_in_pixels - win_menu.w - 4.0f));
        win_menu.y = std::clamp(py, 4.0f, std::max(4.0f, (float)screen->height_in_pixels - mh - 4.0f));
        win_menu.hover_idx = default_hover;
        init_menu_textures(true);
        auto* mgr = xcb_grab_keyboard_reply(conn, xcb_grab_keyboard(conn, 1, screen->root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC), nullptr);
        free(mgr);
        set_overlay_passthrough(false);
        redraw_frames = 2;
    }

    void close_win_menu() {
        if (!win_menu.active) return;
        xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
        win_menu.active = false;
        win_menu.target = XCB_NONE;
        win_menu.hover_idx = -1;
        set_overlay_passthrough(!expose_overview);
        redraw_frames = 2;
    }

    void exec_win_menu(int idx) {
        xcb_window_t win = win_menu.target;
        close_win_menu();
        if (win == XCB_NONE || !windows.count(win)) return;
        ManagedWindow& mw = windows[win];
        if (idx == 0) wm_minimize_window(mw);
        else if (idx == 1) wm_toggle_maximize(mw);
        else if (idx == 2) { mw.shaded = !mw.shaded; mw.cur_h = mw.shaded ? titlebar_h() : mw.height; redraw_frames = 2; }
        else if (idx == 3) { mw.keep_above = !mw.keep_above; enforce_stacking_layers(); redraw_frames = 2; }
        else if (idx == 4) wm_toggle_fullscreen(mw, 2);
        else if (idx == 5) { mw.sticky = !mw.sticky; uint32_t ws = mw.sticky ? 0xFFFFFFFFu : (uint32_t)mw.workspace; xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_wm_desktop, XCB_ATOM_CARDINAL, 32, 1, &ws); xcb_flush(conn); }
        else if (idx >= 6 && idx <= 8) { mw.sticky = false; move_window_to_workspace(win, idx - 6); }
        else if (idx == 9) { open_fx_dialog(); }
        else if (idx == 10) wm_close_window(win);
    }

    float ws_osd_alpha = 0.0f;
    float ws_slide_offset = 0.0f;
    GLuint ws_osd_tex[4] = {0, 0, 0, 0};
    std::vector<MonitorRect> monitors;
    struct StrutRect {
        int l = 0, r = 0, t = 0, b = 0;
        int l_s = 0, l_e = 0, r_s = 0, r_e = 0, t_s = 0, t_e = 0, b_s = 0, b_e = 0;
    };
    std::vector<StrutRect> active_struts;
    int strut_l = 0, strut_r = 0, strut_t = 0, strut_b = 0;
    bool struts_dirty = true;
    void update_workarea() {
        if (struts_dirty) refresh_struts();
        uint32_t wa[NUM_WORKSPACES * 4];
        int x = strut_l, y = strut_t;
        int w = std::max(200, (int)screen->width_in_pixels - strut_l - strut_r);
        int h = std::max(150, (int)screen->height_in_pixels - strut_t - strut_b);
        for (int i = 0; i < NUM_WORKSPACES; ++i) {
            wa[i * 4 + 0] = (uint32_t)x; wa[i * 4 + 1] = (uint32_t)y;
            wa[i * 4 + 2] = (uint32_t)w; wa[i * 4 + 3] = (uint32_t)h;
        }
        xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_workarea, XCB_ATOM_CARDINAL, 32, NUM_WORKSPACES * 4, wa);
    }

    void refresh_struts() {
        strut_l = strut_r = strut_t = strut_b = 0;
        active_struts.clear();
        int sw = (int)screen->width_in_pixels, sh = (int)screen->height_in_pixels;
        for (const auto& kv : windows) {
            if (!kv.second.no_decor || kv.second.minimized_hidden) continue;
            auto* rep = xcb_get_property_reply(conn, xcb_get_property(conn, 0, kv.first, atom_strut_partial, XCB_ATOM_CARDINAL, 0, 12), nullptr);
            bool partial = (rep && rep->format == 32 && xcb_get_property_value_length(rep) >= 48);
            if (!rep || xcb_get_property_value_length(rep) < 16) { free(rep); rep = xcb_get_property_reply(conn, xcb_get_property(conn, 0, kv.first, atom_strut, XCB_ATOM_CARDINAL, 0, 4), nullptr); }
            if (rep && rep->format == 32 && xcb_get_property_value_length(rep) >= 16) {
                uint32_t* s = (uint32_t*)xcb_get_property_value(rep);
                StrutRect sr{(int)s[0], (int)s[1], (int)s[2], (int)s[3],
                             0, sh - 1, 0, sh - 1, 0, sw - 1, 0, sw - 1};
                if (partial) {
                    sr.l_s = (int)s[4];  sr.l_e = (int)s[5];
                    sr.r_s = (int)s[6];  sr.r_e = (int)s[7];
                    sr.t_s = (int)s[8];  sr.t_e = (int)s[9];
                    sr.b_s = (int)s[10]; sr.b_e = (int)s[11];
                }
                if (sr.l > 0 || sr.r > 0 || sr.t > 0 || sr.b > 0) {
                    active_struts.push_back(sr);
                    strut_l = std::max(strut_l, sr.l); strut_r = std::max(strut_r, sr.r);
                    strut_t = std::max(strut_t, sr.t); strut_b = std::max(strut_b, sr.b);
                }
            }
            free(rep);
        }
        struts_dirty = false;
        update_workarea();
        for (auto& kv : windows) {
            ManagedWindow& mw = kv.second;
            if (!mw.is_maximized || mw.is_fullscreen || mw.is_special_type || mw.minimized_hidden) continue;
            MonitorRect m = get_window_monitor(mw, true);
            int th = mw.no_decor ? 0 : (int)titlebar_h();
            mw.x = m.x; mw.y = m.y; mw.width = m.w; mw.height = m.h;
            uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
            xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
            bind_window_texture(mw);
        }
        blur_dirty = true; decor_dirty = true; redraw_frames = 2;
    }
    xcb_window_t unredirected_win = XCB_NONE;
    PangoFontDescription* cached_font_desc = nullptr;
    std::string cached_font_str;
    int randr_event_base = 0;
    float max_refresh_hz = 60.0f;

    xcb_window_t active_client = XCB_NONE;
    bool expose_overview = false;
    float expose_progress = 0.0f;
    bool blur_dirty = true;
    bool decor_dirty = true;
    bool full_redraw = true;
    int dirty_x0 = 0, dirty_y0 = 0, dirty_x1 = 0, dirty_y1 = 0;

    void mark_dirty_rect(float x, float y, float w, float h) {
        if (full_redraw) return;
        int x0 = std::max(0, (int)std::floor(x) - 2);
        int y0 = std::max(0, (int)std::floor(y) - 2);
        int x1 = std::min((int)screen->width_in_pixels, (int)std::ceil(x + w) + 2);
        int y1 = std::min((int)screen->height_in_pixels, (int)std::ceil(y + h) + 2);
        if (x1 <= x0 || y1 <= y0) return;
        if (dirty_x1 <= dirty_x0 || dirty_y1 <= dirty_y0) {
            dirty_x0 = x0; dirty_y0 = y0; dirty_x1 = x1; dirty_y1 = y1;
        } else {
            dirty_x0 = std::min(dirty_x0, x0); dirty_y0 = std::min(dirty_y0, y0);
            dirty_x1 = std::max(dirty_x1, x1); dirty_y1 = std::max(dirty_y1, y1);
        }
    }
    bool is_software_gl = false;
    bool was_idle = true;
    int redraw_frames = 1;
    int damage_event_base = 0;
    int inotify_fd = -1;
    uint16_t super_mask = XCB_MOD_MASK_4, alt_mask = XCB_MOD_MASK_1;
    xcb_keycode_t cached_f9 = 0, cached_esc = 0, cached_tab = 0, cached_alt_l = 0, cached_alt_r = 0, cached_shift_l = 0, cached_shift_r = 0, cached_f4 = 0, cached_ret = 0, cached_left = 0, cached_right = 0, cached_up = 0, cached_down = 0, cached_q = 0, cached_d = 0, cached_f = 0;
    xcb_keycode_t cached_n = 0, cached_x = 0, cached_m = 0, cached_r = 0, cached_s = 0, cached_a = 0, cached_e = 0, cached_c = 0, cached_f3 = 0, cached_space = 0;
    void apply_size_hints(ManagedWindow& mw, int& w, int& h) {
        XSizeHints sh{}; long sup = 0;
        int th = mw.no_decor ? 0 : (int)titlebar_h();
        if (!XGetWMNormalHints(dpy, mw.id, &sh, &sup)) return;
        int cw = w, ch = std::max(1, h - th);
        if ((sh.flags & PResizeInc) && sh.width_inc > 1) {
            int bw = (sh.flags & PBaseSize) ? sh.base_width : ((sh.flags & PMinSize) ? sh.min_width : 0);
            if (cw > bw) cw = bw + ((cw - bw) / sh.width_inc) * sh.width_inc;
        }
        if ((sh.flags & PResizeInc) && sh.height_inc > 1) {
            int bh = (sh.flags & PBaseSize) ? sh.base_height : ((sh.flags & PMinSize) ? sh.min_height : 0);
            if (ch > bh) ch = bh + ((ch - bh) / sh.height_inc) * sh.height_inc;
        }
        w = std::max(120, cw); h = std::max(80, ch + th);
    }
    void cancel_all_grabs() {
        if (!conn) return;
        if (alt_tab_active || win_menu.active || fx_dlg.active) xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
        if (drag_mode != DRAG_NONE) xcb_ungrab_pointer(conn, XCB_CURRENT_TIME);
        alt_tab_active = false; alt_tab_list.clear();
        win_menu.active = false; win_menu.target = XCB_NONE; win_menu.hover_idx = -1;
        fx_dlg.active = false; fx_dlg.hover_row = -1;
        drag_mode = DRAG_NONE; drag_win = XCB_NONE; snap_preview = 0;
    }
    std::vector<xcb_window_t> show_desktop_wins;
    int current_workspace = 0;
    static constexpr int NUM_WORKSPACES = 4;
    xcb_keycode_t cached_ws[4] = {0, 0, 0, 0};
    xcb_atom_t atom_num_desktops = XCB_ATOM_NONE, atom_cur_desktop = XCB_ATOM_NONE, atom_wm_desktop = XCB_ATOM_NONE, atom_workarea = XCB_ATOM_NONE;
    xcb_timestamp_t last_key_time = 0;

    xcb_atom_t atom_win_type, atom_dock, atom_desktop, atom_notification, atom_popup,
               atom_toolbar, atom_menu, atom_dropdown, atom_tooltip, atom_splash, atom_utility, atom_moveresize_win;
    xcb_atom_t atom_wm_state, atom_state_hidden, atom_state_fullscreen, atom_max_h, atom_max_v, atom_root_pmap, atom_active_win, atom_icccm_state, atom_icon_geom;
    xcb_atom_t atom_wm_icon = XCB_ATOM_NONE, atom_wm_protocols, atom_wm_delete, atom_sync_req, atom_sync_counter, atom_net_wm_name, atom_utf8, atom_client_list, atom_client_list_stacking, atom_supporting_wm, atom_supported, atom_close_win, atom_wm_change_state, atom_strut, atom_strut_partial, atom_moveresize, atom_motif_hints, atom_gtk_ext = XCB_ATOM_NONE, atom_skip_tb = XCB_ATOM_NONE, atom_above = XCB_ATOM_NONE, atom_sticky = XCB_ATOM_NONE, atom_demands_att = XCB_ATOM_NONE, atom_wm_pid = XCB_ATOM_NONE, atom_allowed_actions = XCB_ATOM_NONE, atom_frame_drawn = XCB_ATOM_NONE, atom_frame_timings = XCB_ATOM_NONE, atom_take_focus = XCB_ATOM_NONE, atom_desktop_geom = XCB_ATOM_NONE, atom_win_role = XCB_ATOM_NONE;
    std::vector<xcb_window_t> configured_desks;
    std::vector<xcb_window_t> last_top_layers;
    float titlebar_h() const { return std::round(28.0f * cfg.dpi_scale); }
    enum DragMode { DRAG_NONE = 0, DRAG_MOVE, DRAG_RESIZE_BR, DRAG_RESIZE_R, DRAG_RESIZE_B, DRAG_RESIZE_L, DRAG_RESIZE_T, DRAG_RESIZE_TL, DRAG_RESIZE_TR };
    int snap_preview = 0;
    Cursor cur_arrow = 0, cur_move = 0, cur_se = 0, cur_sw = 0, cur_h = 0, cur_v = 0;
    bool replace_wm = false;
    bool compositor_only = false;
    bool subwindows_redirected = false;
    bool alt_tab_active = false;
    size_t alt_tab_idx = 0;
    float alt_tab_smooth_idx = 0.0f;
    std::vector<xcb_window_t> alt_tab_list;
    xcb_atom_t atom_wm_sn = XCB_ATOM_NONE, atom_cm_sn = XCB_ATOM_NONE, atom_manager = XCB_ATOM_NONE;
    DragMode drag_mode = DRAG_NONE;
    xcb_window_t drag_win = XCB_NONE;
    int drag_start_x = 0, drag_start_y = 0;
    int16_t drag_orig_x = 0, drag_orig_y = 0;
    uint16_t drag_orig_w = 0, drag_orig_h = 0;
    int drag_min_w = 180, drag_min_h = 110, drag_inc_w = 1, drag_inc_h = 1, drag_base_w = 0, drag_base_h = 0;
    xcb_timestamp_t last_click_time = 0;
    xcb_window_t last_click_win = XCB_NONE;
    int last_click_x = -100, last_click_y = -100;
    xcb_window_t owner_win = XCB_NONE;
    xcb_window_t hot_corner_win = XCB_NONE;
    int hover_x = -1, hover_y = -1;

    void load_config(bool initial = false) {
        opacity_rules.clear();
        blur_rules.clear();
        radius_rules.clear();
        workspace_rules.clear();
        raw_binds.clear();
        if (initial) cfg.autostart_cmds.clear();
        const char* home = getenv("HOME");
        if (!home) return;
        std::string cfg_path = get_xdg_config_dir() + "/my_compositor.conf";
        std::ifstream file(cfg_path);
        if (home) {
            bool explicit_dark = false;
            std::ifstream gkin(get_xdg_config_dir() + "/gtk-3.0/settings.ini");
            std::string gln;
            while (std::getline(gkin, gln)) {
                while (!gln.empty() && (gln.back() == '\r' || gln.back() == '\n')) gln.pop_back();
                if (gln.rfind("gtk-font-name=", 0) == 0 && gln.size() > 14) cfg.ui_font = gln.substr(14);
                else if (gln.rfind("gtk-application-prefer-dark-theme=", 0) == 0) {
                    cfg.dark_theme = (gln.substr(34) == "1" || gln.substr(34) == "true");
                    explicit_dark = true;
                } else if (gln.rfind("gtk-theme-name=", 0) == 0 && !explicit_dark) {
                    std::string tl = gln.substr(15); for (char& c : tl) c = std::tolower(c);
                    if (tl.find("dark") != std::string::npos) cfg.dark_theme = true;
                }
            }
            std::ifstream tdin(get_xdg_config_dir() + "/thunar-cpp/desktop.ini");
            while (std::getline(tdin, gln)) {
                while (!gln.empty() && (gln.back() == '\r' || gln.back() == '\n')) gln.pop_back();
                if (gln == "theme=win7_dark" || gln == "prefer_dark=1") cfg.dark_theme = true;
                else if (gln == "theme=win7" || gln == "prefer_dark=0") cfg.dark_theme = false;
            }
            if (const char* gt = std::getenv("GTK_THEME")) {
                std::string gts(gt); for (char& c : gts) c = std::tolower(c);
                if (gts.find("dark") != std::string::npos) cfg.dark_theme = true;
            }
        }
        if (!file.good()) {
            std::ofstream out(cfg_path);
            out << "# Custom X11/OpenGL Compositor Config (live-reloaded on save)\n"
                << "corner_radius=10.0\n"
                << "shadow_size=16.0\n"
                << "wobble_strength=0.0\n"
                << "fade_speed=0.16\n"
                << "fade_minimize=1\n"
                << "magic_lamp_speed=0.14\n"
                << "inactive_dim=0.12\n"
                << "active_border_width=1.5\n"
                << "active_border_color=0.45,0.72,1.0\n"
                << "dpi_scale=1.0\n"
                << "unredirect_fullscreen=1\n"
                << "hot_corner=1\n"
                << "vsync=1\n"
                << "terminal_cmd=auto\n"
                << "# Per-app rules: opacity_rule=alacritty:0.92 | blur_rule=alacritty:1 | radius_rule=kitty:0.0\n"
                << "# autostart=feh --bg-fill ~/wallpaper.jpg\n";
            out.close();
            file.open(cfg_path);
        }
        std::string line;
        auto trim = [](std::string s) {
            size_t a = s.find_first_not_of(" \t\r\n");
            if (a == std::string::npos) return std::string();
            size_t b = s.find_last_not_of(" \t\r\n");
            return s.substr(a, b - a + 1);
        };
        while (std::getline(file, line)) {
            auto hash = line.find('#');
            if (hash != std::string::npos) line.erase(hash);
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim(line.substr(0, eq)), val = trim(line.substr(eq + 1));
            if (k == "bind") {
                auto colon = val.find(':');
                if (colon != std::string::npos && colon > 0)
                    raw_binds.push_back({val.substr(0, colon), val.substr(colon + 1)});
                continue;
            }
            if (k == "opacity_rule" || k == "blur_rule" || k == "radius_rule" || k == "workspace_rule") {
                auto colon = val.find(':');
                if (colon != std::string::npos) {
                    std::string cls = val.substr(0, colon), arg = val.substr(colon + 1);
                    for (char& c : cls) c = std::tolower(c);
                    try {
                        if (k == "opacity_rule") opacity_rules[cls] = std::clamp(std::stof(arg), 0.1f, 1.0f);
                        else if (k == "blur_rule") blur_rules[cls] = (std::stoi(arg) != 0) ? 1 : 0;
                        else if (k == "radius_rule") radius_rules[cls] = std::max(0.0f, std::stof(arg));
                        else if (k == "workspace_rule") workspace_rules[cls] = std::clamp(std::stoi(arg) - 1, 0, NUM_WORKSPACES - 1);
                    } catch (...) {}
                }
                continue;
            }
            if (k == "autostart") {
                if (initial && !val.empty()) cfg.autostart_cmds.push_back(val);
                continue;
            }
            if (k == "terminal_cmd") {
                if (!val.empty()) cfg.terminal_cmd = val;
                continue;
            }
            if (k == "active_border_color") {
                float r = 0.45f, g = 0.72f, b = 1.0f;
                if (sscanf(val.c_str(), "%f,%f,%f", &r, &g, &b) == 3) { cfg.border_r = r; cfg.border_g = g; cfg.border_b = b; }
                continue;
            }
            float v = 0.0f; try { v = std::stof(val); } catch (...) { continue; }
            if (k == "corner_radius") cfg.corner_radius = v;
            else if (k == "shadow_size") cfg.shadow_size = v;
            else if (k == "wobble_strength") cfg.wobble_strength = v;
            else if (k == "magic_lamp_speed") cfg.magic_lamp_speed = v;
            else if (k == "fade_speed") cfg.fade_speed = std::clamp(v, 0.03f, 0.5f);
            else if (k == "osd_fade_speed") cfg.osd_fade_speed = std::clamp(v, 0.005f, 0.15f);
            else if (k == "inactive_dim") cfg.inactive_dim = v;
            else if (k == "dpi_scale") cfg.dpi_scale = std::clamp(v, 0.75f, 3.0f);
            else if (k == "active_border_width") cfg.active_border_width = std::max(0.0f, v);
            else if (k == "unredirect_fullscreen") cfg.unredirect_fullscreen = (int)v;
            else if (k == "hot_corner") cfg.hot_corner = (int)v;
            else if (k == "vsync") cfg.vsync = (int)v;
            else if (k == "fade_minimize") cfg.fade_minimize = (int)v;
            else if (k == "ws_slide") cfg.ws_slide = (int)v;
            else if (k == "desktop_cube") cfg.desktop_cube = (int)v;
            else if (k == "window_glow") { cfg.window_glow = (int)v; cfg.active_border_width = cfg.window_glow ? 1.5f : 0.0f; }
        }
    }

    xcb_atom_t get_atom(const char* name) {
        auto* reply = xcb_intern_atom_reply(conn, xcb_intern_atom(conn, 0, strlen(name), name), nullptr);
        xcb_atom_t atom = reply ? reply->atom : (xcb_atom_t)XCB_ATOM_NONE;
        free(reply);
        return atom;
    }

    bool is_client_decorated(xcb_window_t w) {
        if (atom_gtk_ext == XCB_ATOM_NONE) atom_gtk_ext = get_atom("_GTK_FRAME_EXTENTS");
        if (atom_gtk_ext != XCB_ATOM_NONE) {
            auto* gr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, atom_gtk_ext, XCB_ATOM_CARDINAL, 0, 4), nullptr);
            bool has_ext = (gr && gr->format == 32 && xcb_get_property_value_length(gr) >= 16);
            free(gr);
            if (has_ext) return true;
        }
        if (atom_motif_hints != XCB_ATOM_NONE) {
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, atom_motif_hints, atom_motif_hints, 0, 5), nullptr);
            if (r && r->format == 32 && xcb_get_property_value_length(r) >= 12) {
                uint32_t* v = (uint32_t*)xcb_get_property_value(r);
                if ((v[0] & 2) && v[2] == 0) { free(r); return true; }
            }
            free(r);
        }
        return false;
    }

    bool has_atom_prop(xcb_window_t w, xcb_atom_t prop, const std::vector<xcb_atom_t>& targets) {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, prop, XCB_ATOM_ATOM, 0, 16), nullptr);
        bool match = false;
        if (reply && reply->type == XCB_ATOM_ATOM && reply->format == 32) {
            xcb_atom_t* atoms = (xcb_atom_t*)xcb_get_property_value(reply);
            int len = xcb_get_property_value_length(reply) / 4;
            for (int i = 0; i < len && !match; ++i)
                for (xcb_atom_t t : targets) if (atoms[i] == t) { match = true; break; }
        }
        free(reply);
        return match;
    }

    bool check_wm_tree_prop(xcb_window_t win, xcb_atom_t prop, const std::vector<xcb_atom_t>& targets) {
        if (has_atom_prop(win, prop, targets)) return true;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, win), nullptr);
        bool found = false;
        if (tree) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i)
                if (has_atom_prop(children[i], prop, targets)) { found = true; break; }
            free(tree);
        }
        return found;
    }

    void update_icon_geometry(ManagedWindow& mw) {
        auto check_geom = [&](xcb_window_t w) -> bool {
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, atom_icon_geom, XCB_ATOM_CARDINAL, 0, 4), nullptr);
            bool ok = false;
            if (r && r->format == 32 && xcb_get_property_value_length(r) >= 16) {
                uint32_t* v = (uint32_t*)xcb_get_property_value(r);
                if (v[2] > 0 && v[3] > 0) { mw.icon_x = v[0] + v[2] * 0.5f; mw.icon_y = v[1] + v[3] * 0.5f; ok = true; }
            }
            free(r);
            return ok;
        };
        if (!check_geom(mw.id) && mw.client_id != XCB_NONE) check_geom(mw.client_id);
    }

    bool is_window_minimized(xcb_window_t win) {
        if (windows.count(win) && windows[win].client_id != XCB_NONE && windows[win].client_id != win) {
            if (has_atom_prop(windows[win].client_id, atom_wm_state, {atom_state_hidden})) return true;
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, windows[win].client_id, atom_icccm_state, atom_icccm_state, 0, 2), nullptr);
            bool iconic = (r && xcb_get_property_value_length(r) >= 4 && (*(uint32_t*)xcb_get_property_value(r) == 3));
            free(r);
            if (iconic) return true;
        }
        if (check_wm_tree_prop(win, atom_wm_state, {atom_state_hidden})) return true;
        auto check_iconic = [&](xcb_window_t w) -> bool {
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, atom_icccm_state, atom_icccm_state, 0, 2), nullptr);
            bool iconic = (r && xcb_get_property_value_length(r) >= 4 && (*(uint32_t*)xcb_get_property_value(r) == 3));
            free(r);
            return iconic;
        };
        if (check_iconic(win)) return true;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, win), nullptr);
        bool found = false;
        if (tree) {
            xcb_window_t* ch = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) if (check_iconic(ch[i])) { found = true; break; }
            free(tree);
        }
        return found;
    }

    std::string get_window_role(xcb_window_t win) {
        if (atom_win_role == XCB_ATOM_NONE) atom_win_role = get_atom("WM_WINDOW_ROLE");
        if (atom_win_role == XCB_ATOM_NONE) return "";
        xcb_window_t targets[2] = {win, windows.count(win) ? windows[win].client_id : (xcb_window_t)XCB_NONE};
        for (xcb_window_t t : targets) {
            if (t == XCB_NONE) continue;
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, t, atom_win_role, XCB_ATOM_STRING, 0, 32), nullptr);
            if (r && xcb_get_property_value_length(r) > 0) {
                std::string role((const char*)xcb_get_property_value(r), xcb_get_property_value_length(r));
                free(r);
                return role;
            }
            free(r);
        }
        return "";
    }

    int compute_window_layer(xcb_window_t w, const ManagedWindow& mw) {
        std::string role = get_window_role(w);
        if (role == "thunarcpp-desktop" || check_wm_tree_prop(w, atom_win_type, {atom_desktop})) return 0;
        if (check_wm_tree_prop(w, atom_win_type, {atom_dock})) return 2;
        if (mw.override_redirect || mw.keep_above || check_wm_tree_prop(w, atom_win_type, {atom_popup, atom_menu, atom_dropdown, atom_tooltip, atom_notification, atom_splash})) return 3;
        return 1;
    }
    std::string get_window_class_lower(xcb_window_t win) {
        auto read_cls = [&](xcb_window_t w) -> std::string {
            auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 64), nullptr);
            std::string out;
            if (reply && reply->type == XCB_ATOM_STRING) {
                out.assign((const char*)xcb_get_property_value(reply), xcb_get_property_value_length(reply));
                for (char& c : out) c = (c == '\0') ? ' ' : std::tolower(c);
            }
            free(reply);
            return out;
        };
        std::string res = read_cls(win);
        if (res.empty() && windows.count(win) && windows[win].client_id != XCB_NONE && windows[win].client_id != win)
            res = read_cls(windows[win].client_id);
        return res;
    }

    void apply_window_rules(ManagedWindow& mw) {
        if (mw.no_decor) { mw.rule_opacity = 1.0f; mw.rule_blur = -1; mw.rule_radius = -1.0f; return; }
        std::string cls = get_window_class_lower(mw.id);
        mw.rule_opacity = 1.0f; mw.rule_blur = -1; mw.rule_radius = -1.0f;
        for (const auto& kv : opacity_rules) if (cls.find(kv.first) != std::string::npos) { mw.rule_opacity = kv.second; break; }
        for (const auto& kv : blur_rules) if (cls.find(kv.first) != std::string::npos) { mw.rule_blur = kv.second; break; }
        for (const auto& kv : radius_rules) if (cls.find(kv.first) != std::string::npos) { mw.rule_radius = kv.second; break; }
    }

    void sync_decor_input_window(ManagedWindow& mw) {
        bool want = (!mw.no_decor && !mw.is_special_type && !mw.minimized_hidden && !mw.closing &&
                     (mw.workspace == current_workspace || mw.sticky));
        if (!want) {
            if (mw.decor_win != XCB_NONE) {
                xcb_destroy_window(conn, mw.decor_win);
                mw.decor_win = XCB_NONE;
            }
            return;
        }
        int th = (int)titlebar_h();
        int pad = mw.is_maximized ? 0 : 5;
        int fx = mw.x - pad, fy = mw.y - pad;
        int fw = mw.width + pad * 2;
        int fh = (mw.shaded ? th : (int)mw.height) + pad * 2;
        bool created = false;
        if (mw.decor_win == XCB_NONE) {
            mw.decor_win = xcb_generate_id(conn);
            uint32_t evm = XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_ENTER_WINDOW | XCB_EVENT_MASK_LEAVE_WINDOW;
            xcb_create_window(conn, XCB_COPY_FROM_PARENT, mw.decor_win, screen->root,
                              fx, fy, std::max(1, fw), std::max(1, fh), 0,
                              XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, XCB_CW_EVENT_MASK, &evm);
            XDefineCursor(dpy, mw.decor_win, cur_arrow);
            xcb_map_window(conn, mw.decor_win);
            created = true;
        }
        if (created || mw.decor_fx != fx || mw.decor_fy != fy || mw.decor_fw != fw || mw.decor_fh != fh || mw.decor_pad != pad) {
            mw.decor_fx = fx; mw.decor_fy = fy; mw.decor_fw = fw; mw.decor_fh = fh; mw.decor_pad = pad;
            if (!created) {
                uint32_t g[4] = {(uint32_t)fx, (uint32_t)fy, (uint32_t)std::max(1, fw), (uint32_t)std::max(1, fh)};
                xcb_configure_window(conn, mw.decor_win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, g);
            }
            XRectangle rects[4] = {
                {0, 0, (unsigned short)fw, (unsigned short)(th + pad)},
                {0, (short)(th + pad), (unsigned short)pad, (unsigned short)std::max(0, fh - th - pad)},
                {(short)(fw - pad), (short)(th + pad), (unsigned short)pad, (unsigned short)std::max(0, fh - th - pad)},
                {0, (short)(fh - pad), (unsigned short)fw, (unsigned short)pad}
            };
            XShapeCombineRectangles(dpy, mw.decor_win, ShapeBounding, 0, 0, rects, pad > 0 ? 4 : 1, ShapeSet, Unsorted);
            XShapeCombineRectangles(dpy, mw.decor_win, ShapeInput, 0, 0, rects, pad > 0 ? 4 : 1, ShapeSet, Unsorted);
            uint32_t stk[2] = {mw.id, XCB_STACK_MODE_BELOW};
            xcb_configure_window(conn, mw.decor_win, XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, stk);
        }
    }

    uint16_t last_fb_w = 0, last_fb_h = 0;
    void handle_screen_resize(uint16_t nw, uint16_t nh) {
        if (nw == 0 || nh == 0) return;
        bool dim_changed = (last_fb_w != nw || last_fb_h != nh || screen->width_in_pixels != nw || screen->height_in_pixels != nh);
        last_fb_w = nw; last_fb_h = nh;
        screen->width_in_pixels = nw;
        screen->height_in_pixels = nh;
        Screen* xscr = DefaultScreenOfDisplay(dpy);
        if (xscr) { xscr->width = nw; xscr->height = nh; }
        update_monitors();
        uint32_t wh[2] = {(uint32_t)nw, (uint32_t)nh};
        if (overlay_win != XCB_NONE) xcb_configure_window(conn, overlay_win, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, wh);
        if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) xcb_configure_window(conn, gl_child_win, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, wh);
        xcb_flush(conn); XSync(dpy, False);
        if (dim_changed && unredirected_win == XCB_NONE && gl_ctx && gl_child_win != XCB_NONE && ov_fb_config) {
            glXMakeCurrent(dpy, None, nullptr);
            if (glx_overlay_win) glXDestroyWindow(dpy, glx_overlay_win);
            glx_overlay_win = glXCreateWindow(dpy, ov_fb_config, gl_child_win, nullptr);
            glXMakeCurrent(dpy, glx_overlay_win, gl_ctx);
            if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);
            recreate_fbos(nw, nh);
        }
        set_overlay_passthrough(!expose_overview);
        if (atom_desktop_geom == XCB_ATOM_NONE) atom_desktop_geom = get_atom("_NET_DESKTOP_GEOMETRY");
        if (atom_desktop_geom != XCB_ATOM_NONE) xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_desktop_geom, XCB_ATOM_CARDINAL, 32, 2, wh);
        struts_dirty = true;
        update_workarea();
        for (auto& kv : windows) {
            ManagedWindow& mw = kv.second;
            if (mw.is_special_type || mw.minimized_hidden) continue;
            MonitorRect m = get_window_monitor(mw, !mw.is_fullscreen);
            int th = mw.no_decor ? 0 : (int)titlebar_h();
            if (mw.is_fullscreen) {
                mw.x = m.x; mw.y = m.y; mw.width = m.w; mw.height = m.h;
                mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
                continue;
            }
            if (mw.is_maximized) {
                mw.x = m.x; mw.y = m.y; mw.width = m.w; mw.height = m.h;
            } else {
                mw.width = std::min<uint16_t>(mw.width, std::max<int>(200, m.w - 16));
                mw.height = std::min<uint16_t>(mw.height, std::max<int>(140, m.h - 16));
                mw.x = (int16_t)std::clamp<int>(mw.x, m.x, std::max<int>(m.x, m.x + m.w - mw.width));
                mw.y = (int16_t)std::clamp<int>(mw.y, m.y, std::max<int>(m.y, m.y + m.h - mw.height));
            }
            mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
            uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
            xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
            bind_window_texture(mw);
            if (!mw.no_decor) { mw.title_text.clear(); update_window_title(mw); }
        }
        update_wallpaper();
        full_redraw = true; blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 4);
    }

    void update_monitors() {
        monitors.clear();
        max_refresh_hz = 0.0f;
        int err_base = 0;
        if (XRRQueryExtension(dpy, &randr_event_base, &err_base)) {
            if (!rr_inited) {
                rr_inited = true;
                XRRSelectInput(dpy, screen->root, RRScreenChangeNotifyMask);
            }
            XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, screen->root);
            if (res) {
                for (int i = 0; i < res->ncrtc; ++i) {
                    XRRCrtcInfo* ci = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
                    if (ci && ci->width > 0 && ci->height > 0 && ci->noutput > 0) {
                        monitors.push_back({(int16_t)ci->x, (int16_t)ci->y, (uint16_t)ci->width, (uint16_t)ci->height});
                        for (int m = 0; m < res->nmode; ++m) {
                            if (res->modes[m].id == ci->mode && res->modes[m].hTotal && res->modes[m].vTotal) {
                                float hz = (float)res->modes[m].dotClock / (res->modes[m].hTotal * res->modes[m].vTotal);
                                if (hz > 20.0f && hz < 500.0f) max_refresh_hz = std::max(max_refresh_hz, hz);
                            }
                        }
                    }
                    if (ci) XRRFreeCrtcInfo(ci);
                }
                XRRFreeScreenResources(res);
            }
        }
        if (monitors.empty()) monitors.push_back({0, 0, screen->width_in_pixels, screen->height_in_pixels});
        if (hot_corner_win != XCB_NONE) {
            uint32_t hc_pos[2] = {(uint32_t)monitors[0].x, (uint32_t)monitors[0].y};
            xcb_configure_window(conn, hot_corner_win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, hc_pos);
        }
        if (max_refresh_hz <= 0.0f) max_refresh_hz = 60.0f;
    }

    MonitorRect monitor_workarea(MonitorRect m, bool workarea) {
        if (!workarea) return m;
        if (struts_dirty) refresh_struts();
        int x0 = m.x, y0 = m.y, x1 = m.x + m.w, y1 = m.y + m.h;
        int sw = (int)screen->width_in_pixels, sh = (int)screen->height_in_pixels;
        for (const auto& s : active_struts) {
            if (s.l > 0 && s.l_e >= y0 && s.l_s < y1 && s.l > x0 && s.l < x1) x0 = s.l;
            if (s.r > 0 && s.r_e >= y0 && s.r_s < y1 && (sw - s.r) < x1 && (sw - s.r) > x0) x1 = sw - s.r;
            if (s.t > 0 && s.t_e >= x0 && s.t_s < x1 && s.t > y0 && s.t < y1) y0 = s.t;
            if (s.b > 0 && s.b_e >= x0 && s.b_s < x1 && (sh - s.b) < y1 && (sh - s.b) > y0) y1 = sh - s.b;
        }
        return {(int16_t)x0, (int16_t)y0, (uint16_t)std::max(200, x1 - x0), (uint16_t)std::max(150, y1 - y0)};
    }
    MonitorRect get_point_monitor(int px, int py, bool workarea = false) {
        MonitorRect m = monitors[0];
        for (const auto& mon : monitors)
            if (px >= mon.x && px < mon.x + mon.w && py >= mon.y && py < mon.y + mon.h) { m = mon; break; }
        return monitor_workarea(m, workarea);
    }
    MonitorRect get_window_monitor(const ManagedWindow& mw, bool workarea = false) {
        return get_point_monitor((int)(mw.x + mw.width * 0.5f), (int)(mw.y + mw.height * 0.5f), workarea);
    }
    bool check_window_urgent(xcb_window_t win) {
        if (atom_demands_att != XCB_ATOM_NONE && check_wm_tree_prop(win, atom_wm_state, {atom_demands_att})) return true;
        auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, win, XCB_ATOM_WM_HINTS, XCB_ATOM_WM_HINTS, 0, 9), nullptr);
        bool urg = (r && r->format == 32 && xcb_get_property_value_length(r) >= 4 && ((*(uint32_t*)xcb_get_property_value(r)) & 256u));
        free(r);
        return urg;
    }
    void move_window_to_adjacent_monitor(ManagedWindow& mw, int dir) {
        if (monitors.size() <= 1 || mw.is_special_type) return;
        float cx = mw.x + mw.width * 0.5f, cy = mw.y + mw.height * 0.5f;
        size_t cur_i = 0;
        for (size_t i = 0; i < monitors.size(); ++i)
            if (cx >= monitors[i].x && cx < monitors[i].x + monitors[i].w && cy >= monitors[i].y && cy < monitors[i].y + monitors[i].h) { cur_i = i; break; }
        size_t nxt_i = (cur_i + monitors.size() + (dir < 0 ? -1 : 1)) % monitors.size();
        MonitorRect src_m = monitor_workarea(monitors[cur_i], !mw.is_fullscreen);
        MonitorRect dst_m = monitor_workarea(monitors[nxt_i], !mw.is_fullscreen);
        int th = mw.no_decor ? 0 : (int)titlebar_h();
        if (mw.is_maximized || mw.is_fullscreen) {
            mw.x = dst_m.x; mw.y = dst_m.y; mw.width = dst_m.w; mw.height = dst_m.h;
        } else {
            float rx = (float)(mw.x - src_m.x) / std::max(1, (int)src_m.w);
            float ry = (float)(mw.y - src_m.y) / std::max(1, (int)src_m.h);
            mw.width = std::min<uint16_t>(mw.width, std::max<int>(200, dst_m.w - 16));
            mw.height = std::min<uint16_t>(mw.height, std::max<int>(140, dst_m.h - 16));
            mw.x = (int16_t)std::clamp<int>(dst_m.x + (int)(rx * dst_m.w), dst_m.x, std::max<int>(dst_m.x, dst_m.x + dst_m.w - mw.width));
            mw.y = (int16_t)std::clamp<int>(dst_m.y + (int)(ry * dst_m.h), dst_m.y, std::max<int>(dst_m.y, dst_m.y + dst_m.h - mw.height));
        }
        uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
        xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
        bind_window_texture(mw); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
    }

        void upload_window_ximage(ManagedWindow& mw) {
            uint16_t w = mw.tex_w, h = mw.tex_h;
            if (w == 0 || h == 0) {
                auto* g = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, mw.id), nullptr);
                if (!g || g->width == 0 || g->height == 0) { free(g); return; }
                w = g->width; h = g->height;
                free(g);
            }
            xcb_get_image_reply_t* img = nullptr;
            if (mw.pixmap != XCB_NONE)
                img = xcb_get_image_reply(conn, xcb_get_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, mw.pixmap, 0, 0, w, h, ~0), nullptr);
            if (!img)
                img = xcb_get_image_reply(conn, xcb_get_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, mw.id, 0, 0, w, h, ~0), nullptr);
            if (!mw.texture) glGenTextures(1, &mw.texture);
            glBindTexture(GL_TEXTURE_2D, mw.texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
            bool uploaded = false;
            if (img) {
                uint8_t* data = xcb_get_image_data(img);
                int len = xcb_get_image_data_length(img);
                if (data && len >= (int)(w * h * 4)) {
                    if (!mw.has_alpha) { for (int i = 3; i < w * h * 4; i += 4) data[i] = 255; }
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, data);
                    uploaded = true;
                }
                free(img);
            }
            if (!uploaded) {
                uint32_t fallback_px = 0xFF1E242E;
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, &fallback_px);
            }
        }

        void bind_window_texture(ManagedWindow& mw) {
            release_window_texture(mw);
            auto* wa = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, mw.id), nullptr);
            bool viewable = (wa && wa->map_state == XCB_MAP_STATE_VIEWABLE && wa->_class != XCB_WINDOW_CLASS_INPUT_ONLY); free(wa);
            if (!viewable) return;
            auto* gchk = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, mw.id), nullptr);
            if (!gchk || gchk->width == 0 || gchk->height == 0) { free(gchk); return; }
            free(gchk);
            mw.pixmap = xcb_generate_id(conn);
            xcb_generic_error_t* nerr = xcb_request_check(conn, xcb_composite_name_window_pixmap_checked(conn, mw.id, mw.pixmap));
            if (nerr) { free(nerr); mw.pixmap = XCB_NONE; return; }
            auto* pgeom = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, mw.pixmap), nullptr);
            if (!pgeom || pgeom->width == 0 || pgeom->height == 0) { free(pgeom); xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; return; }
            int pdepth = pgeom->depth;
            mw.tex_w = pgeom->width - pgeom->border_width * 2; mw.tex_h = pgeom->height - pgeom->border_width * 2;
            mw.has_alpha = (pdepth == 32); free(pgeom);
            xcb_flush(conn);
            glXWaitX();
            GLXFBConfig chosen_cfg = nullptr;
            int ncfg = 0;
            int d_attr[] = { GLX_DRAWABLE_TYPE, GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT,
                             GLX_DOUBLEBUFFER, False, GLX_SAMPLE_BUFFERS, 0,
                             mw.has_alpha ? GLX_BIND_TO_TEXTURE_RGBA_EXT : GLX_BIND_TO_TEXTURE_RGB_EXT, True,
                             GLX_BIND_TO_TEXTURE_TARGETS_EXT, GLX_TEXTURE_2D_BIT_EXT, None };
            GLXFBConfig* cfgs = glXChooseFBConfig(dpy, DefaultScreen(dpy), d_attr, &ncfg);
            if (cfgs) {
                for (int i = 0; i < ncfg; ++i) {
                    int bsz = 0, asz = 0;
                    glXGetFBConfigAttrib(dpy, cfgs[i], GLX_BUFFER_SIZE, &bsz);
                    glXGetFBConfigAttrib(dpy, cfgs[i], GLX_ALPHA_SIZE, &asz);
                    if (pdepth == 32 && bsz == 32 && asz == 8) { chosen_cfg = cfgs[i]; break; }
                    if (pdepth == 24 && (bsz == 24 || bsz == 32) && asz == 0) { chosen_cfg = cfgs[i]; break; }
                }
                if (!chosen_cfg && ncfg > 0) chosen_cfg = cfgs[0];
                XFree(cfgs);
            }
            if (is_software_gl || mw.use_ximage_fallback) {
                if (mw.pixmap != XCB_NONE) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; }
                upload_window_ximage(mw);
                return;
            }
            if (!chosen_cfg) chosen_cfg = mw.has_alpha ? fb_config : fb_config_rgb;
            const int attribs[] = { GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT,
                                    GLX_TEXTURE_FORMAT_EXT, mw.has_alpha ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None };
            if (!chosen_cfg) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; return; }
            mw.glx_pixmap = glXCreatePixmap(dpy, chosen_cfg, mw.pixmap, attribs);
            if (!mw.glx_pixmap) {
                mw.use_ximage_fallback = true;
                xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE;
                upload_window_ximage(mw);
                return;
            }
            glGenTextures(1, &mw.texture); glBindTexture(GL_TEXTURE_2D, mw.texture);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            while (glGetError() != GL_NO_ERROR) {}
            glXBindTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
            bool force_ximg = (std::getenv("LIBGL_ALWAYS_SOFTWARE") != nullptr);
            if (force_ximg || glGetError() != GL_NO_ERROR) {
                mw.use_ximage_fallback = true;
                glXDestroyPixmap(dpy, mw.glx_pixmap); mw.glx_pixmap = 0;
                xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE;
                upload_window_ximage(mw);
            }
        }

        void release_window_texture(ManagedWindow& mw) {
            if (mw.glx_pixmap) { glXReleaseTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, mw.glx_pixmap); mw.glx_pixmap = 0; }
            if (mw.texture) { glDeleteTextures(1, &mw.texture); mw.texture = 0; }
            if (mw.pixmap != XCB_NONE) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; }
        }


    void update_fullscreen_unredirect() {
        xcb_window_t target = XCB_NONE;
        if (cfg.unredirect_fullscreen && !expose_overview && !win_menu.active && !fx_dlg.active && !alt_tab_active) {
            for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
                if (!windows.count(*it)) continue;
                const ManagedWindow& mw = windows[*it];
                if (mw.minimized_hidden || mw.closing || mw.minimizing || (mw.workspace != current_workspace && !mw.sticky)) continue;
                if (is_effective_fullscreen(mw)) { target = mw.id; break; }
                if (!mw.is_special_type && !mw.override_redirect) break;
            }
        }
        if (target == unredirected_win) return;
        if (target != XCB_NONE && unredirected_win == XCB_NONE) {
            unredirected_win = target;
            for (auto& kv : windows) {
                if (kv.second.decor_win != XCB_NONE) { xcb_destroy_window(conn, kv.second.decor_win); kv.second.decor_win = XCB_NONE; }
                release_window_texture(kv.second);
            }
            if (gl_ctx) glXMakeCurrent(dpy, None, nullptr);
            if (glx_overlay_win) { glXDestroyWindow(dpy, glx_overlay_win); glx_overlay_win = 0; }
            if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) { xcb_destroy_window(conn, gl_child_win); gl_child_win = XCB_NONE; }
            if (overlay_win != XCB_NONE) { xcb_unmap_window(conn, overlay_win); overlay_win = XCB_NONE; }
            if (subwindows_redirected) {
                xcb_composite_unredirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
                xcb_composite_release_overlay_window(conn, screen->root);
                subwindows_redirected = false;
            }
            uint32_t top = XCB_STACK_MODE_ABOVE;
            xcb_configure_window(conn, target, XCB_CONFIG_WINDOW_STACK_MODE, &top);
            xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, target, XCB_CURRENT_TIME);
            xcb_flush(conn); XSync(dpy, False);
        } else if (target == XCB_NONE && unredirected_win != XCB_NONE) {
            unredirected_win = XCB_NONE;
            xcb_composite_redirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
            subwindows_redirected = true;
            auto* ov = xcb_composite_get_overlay_window_reply(conn, xcb_composite_get_overlay_window(conn, screen->root), nullptr);
            if (ov) {
                overlay_win = ov->overlay_win; free(ov);
                uint32_t ov_or = 1;
                xcb_change_window_attributes(conn, overlay_win, XCB_CW_OVERRIDE_REDIRECT, &ov_or);
                xcb_composite_unredirect_window(conn, overlay_win, XCB_COMPOSITE_REDIRECT_MANUAL);
                xcb_map_window(conn, overlay_win);
                gl_child_win = overlay_win;
                glx_overlay_win = glXCreateWindow(dpy, ov_fb_config, gl_child_win, nullptr);
                if (glx_overlay_win && gl_ctx && glXMakeCurrent(dpy, glx_overlay_win, gl_ctx)) {
                    glEnable(GL_BLEND); glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
                    if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);
                    recreate_fbos(screen->width_in_pixels, screen->height_in_pixels);
                }
                set_overlay_passthrough(!expose_overview);
            }
            for (auto& kv : windows) if (!kv.second.minimized_hidden) bind_window_texture(kv.second);
            decor_dirty = true; blur_dirty = true; full_redraw = true; redraw_frames = 3;
            xcb_flush(conn); XSync(dpy, False);
        } else {
            unredirected_win = target;
        }
    }

    xcb_window_t resolve_client_window(xcb_window_t frame) {
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, frame), nullptr);
        xcb_window_t client = frame;
        if (tree && xcb_query_tree_children_length(tree) > 0) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            client = children[xcb_query_tree_children_length(tree) - 1];
        }
        free(tree);
        return client;
    }

    bool is_effective_fullscreen(const ManagedWindow& mw) const {
        if (mw.minimized_hidden || mw.closing || mw.minimizing) return false;
        if (mw.is_fullscreen) return true;
        if (mw.is_special_type || mw.override_redirect) {
            if (mw.cached_role.rfind("thunarcpp-", 0) == 0 || mw.is_non_fs_type) return false;
            if (mw.is_special_type && !mw.override_redirect) return false;
        }
        MonitorRect wm_mon = const_cast<Compositor*>(this)->get_window_monitor(mw, false);
        bool covers_mon = (mw.x <= wm_mon.x && mw.y <= wm_mon.y && mw.width >= wm_mon.w && mw.height >= wm_mon.h);
        bool covers_root = (mw.x <= 0 && mw.y <= 0 && mw.width >= screen->width_in_pixels && mw.height >= screen->height_in_pixels);
        return (mw.no_decor && (covers_mon || covers_root));
    }

    bool is_frame_focused(const ManagedWindow& mw) {
        if (active_client == XCB_NONE) return true;
        return (mw.id == active_client || mw.client_id == active_client);
    }

    Cursor last_cur = 0;
    xcb_window_t last_cur_win = XCB_NONE;
    bool rr_inited = false;
    int drag_blur_skip = 0;

    std::chrono::steady_clock::time_point last_frame{};
    std::chrono::steady_clock::time_point last_resize_sync{};
    std::chrono::steady_clock::time_point last_fs_key_poll{};
    void apply_border_cursor(xcb_window_t target, Cursor c) {
        if (target == last_cur_win && c == last_cur) return;
        if (last_cur_win != XCB_NONE && last_cur_win != target && windows.count(last_cur_win)) {
            if (windows[last_cur_win].decor_win != XCB_NONE)
                XDefineCursor(dpy, windows[last_cur_win].decor_win, cur_arrow);
        }
        last_cur_win = target; last_cur = c;
        if (target != XCB_NONE && windows.count(target) && windows[target].decor_win != XCB_NONE) {
            XDefineCursor(dpy, windows[target].decor_win, c ? c : cur_arrow);
        }
        XDefineCursor(dpy, screen->root, c ? c : cur_arrow);
        XFlush(dpy);
    }
    void update_titlebar_hover_at(int rx, int ry) {
        if (expose_overview || win_menu.active || drag_mode != DRAG_NONE) return;
        xcb_window_t hov_win = XCB_NONE, cur_win = XCB_NONE;
        Cursor want_cur = 0;
        for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
            if (!windows.count(*it) || windows[*it].minimized_hidden) continue;
            auto& w = windows[*it];
            int hit_h = w.shaded ? (int)titlebar_h() : (int)w.height;
            int top_pad = (!w.no_decor && !w.is_maximized) ? 5 : 0;
            if (rx >= w.x - 4 && rx <= w.x + w.width + 4 && ry >= w.y - top_pad && ry <= w.y + hit_h + 4) {
                hov_win = *it;
                int lx = rx - w.x, ly = ry - w.y;
                if (!w.no_decor && !w.is_maximized) {
                    bool on_r = (lx >= w.width - 7), on_b = (ly >= hit_h - 7), on_l = (lx <= 6), on_t = (ly <= 5);
                    if ((on_r && on_b) || (on_l && on_t)) { want_cur = cur_se; cur_win = *it; }
                    else if ((on_r && on_t) || (on_l && on_b)) { want_cur = cur_sw; cur_win = *it; }
                    else if (on_r || on_l) { want_cur = cur_h; cur_win = *it; }
                    else if (on_b || on_t) { want_cur = cur_v; cur_win = *it; }
                }
                int btn_pad = (int)(4.0f * cfg.dpi_scale), btn_step = std::max(1, (int)(24.0f * cfg.dpi_scale));
                int btn_zone = btn_pad + btn_step * 3;
                int new_btn = 0;
                if (!w.no_decor && ly >= 0 && ly < (int)titlebar_h() && lx >= w.width - btn_zone && lx <= w.width - btn_pad)
                    new_btn = std::clamp((w.width - lx - btn_pad) / btn_step + 1, 1, 3);
                if (w.hover_btn != new_btn) { w.hover_btn = new_btn; redraw_frames = std::max(redraw_frames, 1); }
                break;
            }
        }
        apply_border_cursor(cur_win, want_cur);
        for (auto& kv : windows) if (kv.first != hov_win && kv.second.hover_btn != 0) { kv.second.hover_btn = 0; redraw_frames = std::max(redraw_frames, 1); }
    }

    void raise_hot_corner() {
        if (hot_corner_win != XCB_NONE) {
            uint32_t top = XCB_STACK_MODE_ABOVE;
            xcb_configure_window(conn, hot_corner_win, XCB_CONFIG_WINDOW_STACK_MODE, &top);
        }
    }

    void update_active_window() {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_active_win, XCB_ATOM_WINDOW, 0, 1), nullptr);
        if (reply && reply->type == XCB_ATOM_WINDOW && reply->format == 32 && xcb_get_property_value_length(reply) >= 4) {
            xcb_window_t w = *(xcb_window_t*)xcb_get_property_value(reply);
            if (!windows.count(w) && client_to_frame.count(w)) w = client_to_frame[w];
            active_client = w;
        }
        free(reply);
        sync_client_click_grab();
        blur_dirty = true; decor_dirty = true;
    }

    void update_wallpaper() {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_root_pmap, XCB_ATOM_PIXMAP, 0, 1), nullptr);
        if (reply && reply->type == XCB_ATOM_PIXMAP && reply->format == 32) {
            xcb_pixmap_t pm = *(xcb_pixmap_t*)xcb_get_property_value(reply);
            auto* pm_geom = (pm != XCB_NONE) ? xcb_get_geometry_reply(conn, xcb_get_geometry(conn, pm), nullptr) : nullptr;
            if (pm != XCB_NONE && pm_geom && pm_geom->width > 0 && pm_geom->height > 0) {
                if (wp_glx_pixmap) { glXReleaseTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, wp_glx_pixmap); wp_glx_pixmap = 0; }
                if (wp_texture) { glDeleteTextures(1, &wp_texture); wp_texture = 0; }
                bool wp_alpha = (pm_geom->depth == 32);
                const int attribs[] = { GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT, wp_alpha ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None };
                wp_glx_pixmap = glXCreatePixmap(dpy, wp_alpha ? fb_config : fb_config_rgb, pm, attribs);
                if (wp_glx_pixmap) {
                    glGenTextures(1, &wp_texture); glBindTexture(GL_TEXTURE_2D, wp_texture);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glXBindTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
                }
            }
            free(pm_geom);
        }
        free(reply);
    }

    GLuint compile_shader(GLenum type, const char* src) {
            GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, nullptr); glCompileShader(s);
            GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
            if (!ok) { char log[512]; glGetShaderInfoLog(s, sizeof(log), nullptr, log); std::cerr << "Shader error: " << log << "\n"; }
            return s;
        }

        static std::string adapt_glsl(const char* src, bool is_fs, bool legacy_120) {
            std::string code(src);
            if (!legacy_120) return code;
            auto rep_all = [&](const std::string& a, const std::string& b) {
                size_t p = 0;
                while ((p = code.find(a, p)) != std::string::npos) { code.replace(p, a.size(), b); p += b.size(); }
            };
            rep_all("#version 330 core", "#version 120");
            rep_all("layout (location = 0) in ", "attribute ");
            rep_all("layout (location = 1) in ", "attribute ");
            if (is_fs) {
                rep_all("\nin ", "\nvarying ");
                rep_all("out vec4 FragColor;", "");
                rep_all("FragColor", "gl_FragColor");
                rep_all("texture(", "texture2D(");
            } else {
                rep_all("\nout ", "\nvarying ");
            }
            return code;
        }

        GLuint link_program(const char* vs_code, const char* fs_code) {
            const char* ver = (const char*)glGetString(GL_VERSION);
            bool legacy_120 = (!ver || (ver[0] < '3'));
            std::string vs_s = adapt_glsl(vs_code, false, legacy_120);
            std::string fs_s = adapt_glsl(fs_code, true, legacy_120);
            GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_s.c_str()), fs = compile_shader(GL_FRAGMENT_SHADER, fs_s.c_str());
            GLuint prog = glCreateProgram(); glAttachShader(prog, vs); glAttachShader(prog, fs);
            glBindAttribLocation(prog, 0, "aPos");
            glBindAttribLocation(prog, 1, "aTexCoord");
            glLinkProgram(prog);
            GLint ok = 0; glGetProgramiv(prog, GL_LINK_STATUS, &ok);
            if (!ok) { char log[512]; glGetProgramInfoLog(prog, sizeof(log), nullptr, log); std::cerr << "Link error: " << log << "\n"; }
            glDeleteShader(vs); glDeleteShader(fs); return prog;
        }

        void setup_fbo(GLuint& fbo, GLuint& tex, int w, int h) {
            if (fbo) { glDeleteFramebuffers(1, &fbo); fbo = 0; }
            if (tex) { glDeleteTextures(1, &tex); tex = 0; }
            glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, std::max(1, w), std::max(1, h), 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                std::cerr << "Incomplete FBO (" << w << "x" << h << ")\n";
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glDeleteFramebuffers(1, &fbo); fbo = 0;
                glDeleteTextures(1, &tex); tex = 0;
                return;
            }
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }

        void recreate_fbos(int sw, int sh) {
            setup_fbo(scene_fbo, scene_tex, sw, sh);
            setup_fbo(blur_fbo[0], blur_tex[0], sw / 2, sh / 2);
            setup_fbo(blur_fbo[1], blur_tex[1], sw / 4, sh / 4);
            blur_dirty = true; decor_dirty = true; redraw_frames = 2;
        }

        void setup_gl_resources() {
            const char* rnd = (const char*)glGetString(GL_RENDERER);
            if (std::getenv("LIBGL_ALWAYS_SOFTWARE") || (rnd && (std::strstr(rnd, "llvmpipe") || std::strstr(rnd, "softpipe") || std::strstr(rnd, "swrast")))) {
                is_software_gl = true;
            }
            shader_prog = link_program(vertex_shader_src, fragment_shader_src);
            kawase_down_prog = link_program(simple_quad_vs, kawase_down_fs);
            kawase_up_prog = link_program(simple_quad_vs, kawase_up_fs);
            wp_prog = link_program(simple_quad_vs, wallpaper_fs);
            glUseProgram(wp_prog);
            glUniform1i(glGetUniformLocation(wp_prog, "uTex"), 0);
            u_wp_dim = glGetUniformLocation(wp_prog, "uDim");

            u_screen_size = glGetUniformLocation(shader_prog, "uScreenSize");
            u_win_rect = glGetUniformLocation(shader_prog, "uWinRect");
            u_win_size = glGetUniformLocation(shader_prog, "uWinSize");
            u_scale = glGetUniformLocation(shader_prog, "uScale");
            u_opacity = glGetUniformLocation(shader_prog, "uOpacity");
            u_radius = glGetUniformLocation(shader_prog, "uRadius");
            u_shadow_size = glGetUniformLocation(shader_prog, "uShadowSize");
            u_dim_amount = glGetUniformLocation(shader_prog, "uDimAmount");
            u_no_decor = glGetUniformLocation(shader_prog, "uNoDecor");
            u_has_alpha = glGetUniformLocation(shader_prog, "uHasAlpha");
            u_use_blur = glGetUniformLocation(shader_prog, "uUseBlur");
            u_is_focused = glGetUniformLocation(shader_prog, "uIsFocused");
            u_border_width = glGetUniformLocation(shader_prog, "uBorderWidth");
            u_border_color = glGetUniformLocation(shader_prog, "uBorderColor");
            u_title_h = glGetUniformLocation(shader_prog, "uTitleH");
            u_dpi_scale = glGetUniformLocation(shader_prog, "uDpiScale");
            u_hover_btn = glGetUniformLocation(shader_prog, "uHoverBtn");
            u_title_tex = glGetUniformLocation(shader_prog, "uTitleTex");
            u_has_title = glGetUniformLocation(shader_prog, "uHasTitle"); u_icon_tex = glGetUniformLocation(shader_prog, "uIconTex"); u_has_icon = glGetUniformLocation(shader_prog, "uHasIcon"); u_dark_theme = glGetUniformLocation(shader_prog, "uDarkTheme");
            u_osd_mode = glGetUniformLocation(shader_prog, "uOsdMode");
            u_hide_btns = glGetUniformLocation(shader_prog, "uHideBtns");
            u_wobble = glGetUniformLocation(shader_prog, "uWobbleOffset");
            u_min_prog = glGetUniformLocation(shader_prog, "uMinimizeProgress");
            u_dock_target = glGetUniformLocation(shader_prog, "uDockTarget");
            u_cube_angle = glGetUniformLocation(shader_prog, "uCubeAngle");
            u_win_tex = glGetUniformLocation(shader_prog, "uWindowTex");
            u_blur_tex = glGetUniformLocation(shader_prog, "uBlurTex");
            glUseProgram(shader_prog);
            glUniform1i(u_win_tex, 0); glUniform1i(u_blur_tex, 1); glUniform1i(u_title_tex, 2); glUniform1i(u_icon_tex, 3);
            u_down_half = glGetUniformLocation(kawase_down_prog, "uHalfPixel");
            u_up_half = glGetUniformLocation(kawase_up_prog, "uHalfPixel");

            recreate_fbos(screen->width_in_pixels, screen->height_in_pixels);

            const int GRID = 20;
            std::vector<float> mesh;
            for (int y = 0; y < GRID; ++y) {
                for (int x = 0; x < GRID; ++x) {
                    float u0 = (float)x / GRID, v0 = (float)y / GRID, u1 = (float)(x + 1) / GRID, v1 = (float)(y + 1) / GRID;
                    float tri[24] = { u0,v0,u0,v0, u1,v0,u1,v0, u1,v1,u1,v1, u0,v0,u0,v0, u1,v1,u1,v1, u0,v1,u0,v1 };
                    mesh.insert(mesh.end(), std::begin(tri), std::end(tri));
                }
            }
            mesh_vertex_count = mesh.size() / 4;
            glGenVertexArrays(1, &mesh_vao); glGenBuffers(1, &mesh_vbo);
            glBindVertexArray(mesh_vao); glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo);
            glBufferData(GL_ARRAY_BUFFER, mesh.size() * sizeof(float), mesh.data(), GL_STATIC_DRAW);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0); glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float))); glEnableVertexAttribArray(1);

            float qverts[24] = { 0,0,0,0, 1,0,1,0, 1,1,1,1, 0,0,0,0, 1,1,1,1, 0,1,0,1 };
            glGenVertexArrays(1, &quad_vao); glGenBuffers(1, &quad_vbo);
            glBindVertexArray(quad_vao); glBindBuffer(GL_ARRAY_BUFFER, quad_vbo);
            glBufferData(GL_ARRAY_BUFFER, sizeof(qverts), qverts, GL_STATIC_DRAW);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0); glEnableVertexAttribArray(0);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float))); glEnableVertexAttribArray(1);
        }

        void refresh_window_texture(ManagedWindow& mw) {
            int expected_h = std::max(1, (int)mw.height - (mw.no_decor ? 0 : (int)titlebar_h()));
            if (mw.tex_w != mw.width || (int)mw.tex_h != expected_h) {
                bind_window_texture(mw);
                return;
            }
            if (is_software_gl || mw.use_ximage_fallback) {
                upload_window_ximage(mw);
                return;
            }
            if (mw.glx_pixmap && mw.texture) {
                glXWaitX();
                glBindTexture(GL_TEXTURE_2D, mw.texture);
                if (mw.override_redirect) {
                    glXReleaseTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT);
                    glXBindTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
                }
            } else {
                bind_window_texture(mw);
            }
        }
        void set_overlay_passthrough(bool passthrough) {
            if (cached_esc) {
                if (!passthrough) xcb_grab_key(conn, 1, screen->root, XCB_MOD_MASK_ANY, cached_esc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                else xcb_ungrab_key(conn, cached_esc, screen->root, XCB_MOD_MASK_ANY);
            }
            uint32_t mask = passthrough ? 0 : (XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_POINTER_MOTION);
            xcb_change_window_attributes(conn, overlay_win, XCB_CW_EVENT_MASK, &mask);
            if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) xcb_change_window_attributes(conn, gl_child_win, XCB_CW_EVENT_MASK, &mask);
            if (passthrough) {
                XserverRegion empty_reg = XFixesCreateRegion(dpy, nullptr, 0);
                XFixesSetWindowShapeRegion(dpy, overlay_win, ShapeInput, 0, 0, empty_reg);
                if (gl_child_win != XCB_NONE && gl_child_win != overlay_win)
                    XFixesSetWindowShapeRegion(dpy, gl_child_win, ShapeInput, 0, 0, empty_reg);
                XFixesDestroyRegion(dpy, empty_reg);
            } else {
                XRectangle rect = {0, 0, (unsigned short)screen->width_in_pixels, (unsigned short)screen->height_in_pixels};
                XShapeCombineRectangles(dpy, overlay_win, ShapeInput, 0, 0, &rect, 1, ShapeSet, Unsorted);
                if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) XShapeCombineRectangles(dpy, gl_child_win, ShapeInput, 0, 0, &rect, 1, ShapeSet, Unsorted);
            }
            XFlush(dpy);
            xcb_flush(conn);
        }

        void init_config_watcher() {
            const char* home = getenv("HOME");
            if (!home) return;
            if (inotify_fd >= 0) close(inotify_fd);
            inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
            if (inotify_fd >= 0) {
                std::string dir = get_xdg_config_dir();
                inotify_add_watch(inotify_fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
                inotify_add_watch(inotify_fd, (dir + "/gtk-3.0").c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
                inotify_add_watch(inotify_fd, (dir + "/thunar-cpp").c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
            }
        }

        void check_config_reload() {
            if (inotify_fd < 0) return;
            alignas(struct inotify_event) char buf[1024];
            ssize_t len = read(inotify_fd, buf, sizeof(buf));
            if (len <= 0) return;
            bool reload = false;
            for (char* ptr = buf; ptr < buf + len; ) {
                auto* ev = reinterpret_cast<struct inotify_event*>(ptr);
                if (ev->len > 0 && (std::string(ev->name) == "my_compositor.conf" || std::string(ev->name) == "settings.ini" || std::string(ev->name) == "desktop.ini")) reload = true;
                ptr += sizeof(struct inotify_event) + ev->len;
            }
            if (reload) {
                int prev_vsync = cfg.vsync;
                load_config();

                sync_custom_binds();
                for (auto& kv : windows) {
                    apply_window_rules(kv.second);
                    if (!kv.second.no_decor) { kv.second.title_text.clear(); update_window_title(kv.second); }
                }
                if (win_menu.tex[0]) init_menu_textures(true);
                if (glXSwapIntervalEXT && cfg.vsync != prev_vsync) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);
                if (hot_corner_win != XCB_NONE) { if (cfg.hot_corner) { xcb_map_window(conn, hot_corner_win); raise_hot_corner(); } else xcb_unmap_window(conn, hot_corner_win); }
                blur_dirty = true; decor_dirty = true;
                redraw_frames = std::max(redraw_frames, 1);
            }
        }

        static uint8_t glyph_row(char c, int r) {
            static const uint8_t G[4][7] = {
                {4,12,4,4,4,4,14}, {14,17,1,6,8,16,31}, {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}
            };
            int idx = c - '1';
            return (idx >= 0 && idx < 4 && r >= 0 && r < 7) ? G[idx][r] : 0;
        }

        void render_pango_label(GLuint& tex, const std::string& text, int max_w, int h_px, bool bold = false) {
        int w = std::max(32, max_w), h = std::max(14, h_px);
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        cairo_t* cr = cairo_create(surf);
        PangoLayout* lay = pango_cairo_create_layout(cr);
        if (!cached_font_desc || cached_font_str != cfg.ui_font) {
            if (cached_font_desc) pango_font_description_free(cached_font_desc);
            cached_font_desc = pango_font_description_from_string(cfg.ui_font.c_str());
            cached_font_str = cfg.ui_font;
        }
        PangoFontDescription* desc = pango_font_description_copy(cached_font_desc);
        if (bold) pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
        pango_layout_set_font_description(lay, desc);
        pango_layout_set_ellipsize(lay, PANGO_ELLIPSIZE_END);
        pango_layout_set_width(lay, (w - 4) * PANGO_SCALE);
        pango_layout_set_text(lay, text.c_str(), -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(lay, &tw, &th);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
        cairo_move_to(cr, 2.0, std::max(0.0, (h - th) * 0.5));
        pango_cairo_show_layout(cr, lay);
        cairo_surface_flush(surf);
        if (!tex) glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, cairo_image_surface_get_data(surf));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        pango_font_description_free(desc); g_object_unref(lay); cairo_destroy(cr); cairo_surface_destroy(surf);
    }

    void update_window_icon(ManagedWindow& mw) {
        if (atom_wm_icon == XCB_ATOM_NONE) return;
        xcb_window_t targets[2] = {mw.id, mw.client_id};
        for (xcb_window_t w : targets) {
            if (w == XCB_NONE) continue;
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, atom_wm_icon, XCB_ATOM_CARDINAL, 0, 65536), nullptr);
            if (r && r->format == 32 && xcb_get_property_value_length(r) >= 16) {
                uint32_t* d = (uint32_t*)xcb_get_property_value(r);
                size_t n = xcb_get_property_value_length(r) / 4, pos = 0, best_p = 0;
                uint32_t best_w = 0, best_h = 0;
                while (pos + 2 <= n) {
                    uint32_t iw = d[pos], ih = d[pos + 1];
                    if (iw == 0 || ih == 0 || iw > 512 || ih > 512 || pos + 2 + (size_t)iw * ih > n) break;
                    if (best_w == 0 || std::abs((int)iw - 24) < std::abs((int)best_w - 24)) { best_w = iw; best_h = ih; best_p = pos + 2; }
                    pos += 2 + (size_t)iw * ih;
                }
                if (best_w > 0 && best_h > 0) {
                    if (!mw.icon_tex) glGenTextures(1, &mw.icon_tex);
                    glBindTexture(GL_TEXTURE_2D, mw.icon_tex);
                    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, best_w, best_h, 0, GL_BGRA, GL_UNSIGNED_BYTE, &d[best_p]);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    free(r); return;
                }
            }
            free(r);
        }
    }

    void update_window_title(ManagedWindow& mw) {
            std::string name;
            auto read_prop = [&](xcb_atom_t prop, xcb_atom_t type) {
                auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, mw.id, prop, type, 0, 64), nullptr);
                if (r && xcb_get_property_value_length(r) > 0)
                    name.assign((const char*)xcb_get_property_value(r), xcb_get_property_value_length(r));
                free(r);
            };
            read_prop(atom_net_wm_name, atom_utf8);
            if (name.empty()) read_prop(XCB_ATOM_WM_NAME, XCB_ATOM_STRING);
            if (name.empty()) name = "Window";
            if (name == mw.title_text && mw.title_tex) return;
            mw.title_text = name;
            render_pango_label(mw.title_tex, name, std::max(120, (int)mw.width - 110), std::max(18, (int)titlebar_h() - 4), false);
        }

        void wm_close_window(xcb_window_t win) {
            bool supports_del = false;
            auto* r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, win, atom_wm_protocols, XCB_ATOM_ATOM, 0, 16), nullptr);
            if (r && r->format == 32) {
                xcb_atom_t* p = (xcb_atom_t*)xcb_get_property_value(r);
                for (int i = 0; i < xcb_get_property_value_length(r) / 4; ++i) if (p[i] == atom_wm_delete) supports_del = true;
            }
            free(r);
            if (supports_del) {
                xcb_client_message_event_t ev{};
                ev.response_type = XCB_CLIENT_MESSAGE; ev.format = 32; ev.window = win; ev.type = atom_wm_protocols;
                ev.data.data32[0] = atom_wm_delete; ev.data.data32[1] = XCB_CURRENT_TIME;
                xcb_send_event(conn, 0, win, XCB_EVENT_MASK_NO_EVENT, (const char*)&ev);
            } else xcb_kill_client(conn, win);
            xcb_flush(conn);
        }

        void wm_toggle_maximize(ManagedWindow& mw) {
            MonitorRect m = get_window_monitor(mw, true);
            mw.is_maximized = !mw.is_maximized;
            if (mw.is_maximized) {
                mw.saved_x = mw.x; mw.saved_y = mw.y; mw.saved_w = mw.width; mw.saved_h = mw.height;
                int nw = m.w, nh = m.h;
                apply_size_hints(mw, nw, nh);
                mw.x = m.x + (m.w - nw) / 2; mw.y = m.y; mw.width = (uint16_t)nw; mw.height = (uint16_t)nh;
            } else {
                mw.x = mw.saved_x; mw.y = mw.saved_y; mw.width = mw.saved_w; mw.height = mw.saved_h;
            }
            if (mw.is_maximized) { mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height; }
            mw.opacity = 1.0f; mw.scale = 1.0f;
            int th = mw.no_decor ? 0 : (int)titlebar_h();
            uint32_t vals[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(1, (int)mw.height - th)};
            xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, vals);
            xcb_atom_t st[2] = {atom_max_h, atom_max_v};
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, mw.id, atom_wm_state, XCB_ATOM_ATOM, 32, mw.is_maximized ? 2 : 0, st);
            bind_window_texture(mw);
            if (!mw.no_decor) { mw.title_text.clear(); update_window_title(mw); }
            sync_decor_input_window(mw);
            xcb_flush(conn); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
        }

        void sync_custom_binds() {
            if (!dpy || !conn) return;
            for (const auto& b : custom_binds)
                for (uint16_t m : std::initializer_list<uint16_t>{0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK})
                    xcb_ungrab_key(conn, b.first, screen->root, super_mask | m);
            custom_binds.clear();
            for (const auto& rb : raw_binds) {
                KeySym ks = XStringToKeysym(rb.first.c_str());
                if (ks == NoSymbol && rb.first.size() == 1) ks = (KeySym)std::tolower(rb.first[0]);
                xcb_keycode_t kc = (ks != NoSymbol) ? XKeysymToKeycode(dpy, ks) : 0;
                if (kc) {
                    custom_binds.push_back({kc, rb.second});
                    for (uint16_t m : std::initializer_list<uint16_t>{0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK})
                        xcb_grab_key(conn, 1, screen->root, super_mask | m, kc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                }
            }
            xcb_flush(conn);
        }

        void switch_workspace(int target) {
            if (target < 0 || target >= NUM_WORKSPACES || target == current_workspace) return;
            int dir = (target > current_workspace) ? 1 : -1;
            ws_slide_offset = (cfg.ws_slide || cfg.desktop_cube) ? (dir * (float)screen->width_in_pixels * 0.42f) : 0.0f;
            current_workspace = target;
            uint32_t cur = (uint32_t)current_workspace;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_cur_desktop, XCB_ATOM_CARDINAL, 32, 1, &cur);
            xcb_window_t top_win = XCB_NONE;
            for (xcb_window_t id : stacking_order) {
                if (!windows.count(id)) continue;
                ManagedWindow& mw = windows[id];
                if (mw.is_special_type) continue;
                bool on_ws = (mw.workspace == current_workspace || mw.sticky);
                if (!on_ws && !mw.minimized_hidden) {
                    mw.minimized_hidden = true;
                    mw.minimizing = false;
                    mw.opacity = 0.0f;
                    release_window_texture(mw);
                    uint32_t ico_st[2] = {3, XCB_NONE};
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, id, atom_icccm_state, atom_icccm_state, 32, 2, ico_st);
                    xcb_unmap_window(conn, id);
                } else if (on_ws && mw.minimized_hidden && !has_atom_prop(id, atom_wm_state, {atom_state_hidden})) {
                    mw.minimized_hidden = false;
                    mw.minimizing = false;
                    mw.minimize_progress = 0.0f;
                    mw.opacity = 0.0f;
                    mw.scale = 1.0f;
                    uint32_t norm_st[2] = {1, XCB_NONE};
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, id, atom_icccm_state, atom_icccm_state, 32, 2, norm_st);
                    xcb_map_window(conn, id);
                    bind_window_texture(mw);
                    top_win = id;
                } else if (on_ws && !mw.minimized_hidden) {
                    top_win = id;
                }
            }
            if (top_win != XCB_NONE) focus_window(top_win);
            else { active_client = XCB_NONE; xcb_delete_property(conn, screen->root, atom_active_win); }
            enforce_stacking_layers();
            update_fullscreen_unredirect();
            ws_osd_alpha = 1.0f; blur_dirty = true; decor_dirty = true; redraw_frames = 2; xcb_flush(conn);
        }

        void move_window_to_workspace(xcb_window_t win, int target, bool follow = false) {
            if (!windows.count(win) || target < 0 || target >= NUM_WORKSPACES) return;
            ManagedWindow& mw = windows[win];
            if (mw.is_special_type) return;
            mw.sticky = false;
            mw.workspace = target;
            uint32_t ws = (uint32_t)target;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_wm_desktop, XCB_ATOM_CARDINAL, 32, 1, &ws);
            if (follow && target != current_workspace) {
                switch_workspace(target);
            } else if (target != current_workspace && !mw.minimized_hidden) {
                mw.minimized_hidden = true;
                mw.minimizing = false;
                mw.opacity = 0.0f;
                release_window_texture(mw);
                uint32_t ico_st[2] = {3, XCB_NONE};
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_icccm_state, atom_icccm_state, 32, 2, ico_st);
                xcb_unmap_window(conn, win);
                if (active_client == win) { active_client = XCB_NONE; xcb_delete_property(conn, screen->root, atom_active_win); }
                blur_dirty = true; decor_dirty = true; redraw_frames = 2; xcb_flush(conn);
            } else if (target == current_workspace && mw.minimized_hidden) {
                focus_window(win);
            }
        }

        void wm_minimize_window(ManagedWindow& mw) {
            update_icon_geometry(mw);
            mw.minimizing = true;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, mw.id, atom_wm_state, XCB_ATOM_ATOM, 32, 1, &atom_state_hidden);
            uint32_t icccm[2] = {3, XCB_NONE};
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, mw.id, atom_icccm_state, atom_icccm_state, 32, 2, icccm);
            xcb_unmap_window(conn, mw.id);
            blur_dirty = true; decor_dirty = true; redraw_frames = 2;
        }

        void wm_toggle_fullscreen(ManagedWindow& mw, int mode = 2) {
            mw.is_fullscreen = (mode == 2) ? !mw.is_fullscreen : (mode == 1);
            if (mw.is_fullscreen) mw.is_maximized = false;
            mw.has_csd = !mw.is_special_type && is_client_decorated(mw.id);
            mw.no_decor = mw.is_fullscreen || mw.is_special_type || mw.has_csd;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, mw.id, atom_wm_state, XCB_ATOM_ATOM, 32, mw.is_fullscreen ? 1 : 0, &atom_state_fullscreen);
            if (mw.is_fullscreen) {
                mw.saved_x = mw.x; mw.saved_y = mw.y; mw.saved_w = mw.width; mw.saved_h = mw.height;
                MonitorRect mon = get_window_monitor(mw, false);
                mw.x = mon.x; mw.y = mon.y; mw.width = mon.w; mw.height = mon.h;
                uint32_t v[4] = {(uint32_t)mon.x, (uint32_t)mon.y, (uint32_t)mon.w, (uint32_t)mon.h};
                xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
            } else {
                mw.x = mw.saved_x; mw.y = mw.saved_y; mw.width = mw.saved_w; mw.height = mw.saved_h;
                int th = mw.no_decor ? 0 : (int)titlebar_h();
                uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
            }
            int th_n = mw.no_decor ? 0 : (int)titlebar_h();
            xcb_configure_notify_event_t cn{};
            cn.response_type = XCB_CONFIGURE_NOTIFY; cn.event = mw.id; cn.window = mw.id;
            cn.x = mw.x; cn.y = mw.y + th_n; cn.width = mw.width; cn.height = std::max(1, (int)mw.height - th_n);
            xcb_send_event(conn, 0, mw.id, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&cn);
            xcb_flush(conn);
            bind_window_texture(mw);
            sync_decor_input_window(mw);
            enforce_stacking_layers();
            blur_dirty = true; decor_dirty = true; redraw_frames = 2;
        }

        void wm_update_client_list() {
            if (atom_skip_tb == XCB_ATOM_NONE) atom_skip_tb = get_atom("_NET_WM_STATE_SKIP_TASKBAR");
            std::vector<xcb_window_t> list;
            for (xcb_window_t id : stacking_order) {
                if (!windows.count(id) || windows[id].override_redirect || windows[id].is_special_type) continue;
                if (atom_skip_tb != XCB_ATOM_NONE && check_wm_tree_prop(id, atom_wm_state, {atom_skip_tb})) continue;
                list.push_back(id);
            }
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_client_list, XCB_ATOM_WINDOW, 32, list.size(), list.data());
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_client_list_stacking, XCB_ATOM_WINDOW, 32, list.size(), list.data());
        }

        void wm_cycle_windows(bool reverse = false) {
            if (!alt_tab_active) {
                alt_tab_list.clear();
                for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
                    if (!windows.count(*it)) continue;
                    const ManagedWindow& mw = windows[*it];
                    bool is_fs = is_effective_fullscreen(mw);
                    bool can_cycle = (!mw.is_special_type || is_fs);
                    bool has_tex_or_unredir = (mw.texture != 0 || *it == unredirected_win || is_fs);
                    if (can_cycle && !mw.closing && !mw.minimized_hidden &&
                        (mw.workspace == current_workspace || mw.sticky) && has_tex_or_unredir)
                        alt_tab_list.push_back(*it);
                }
                if (alt_tab_list.empty()) return;
                auto* gr = xcb_grab_keyboard_reply(conn, xcb_grab_keyboard(conn, 1, screen->root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC), nullptr);
                bool grabbed = (gr && gr->status == XCB_GRAB_STATUS_SUCCESS);
                free(gr);
                if (!grabbed) {
                    XUngrabKeyboard(dpy, CurrentTime);
                    XSync(dpy, False);
                    gr = xcb_grab_keyboard_reply(conn, xcb_grab_keyboard(conn, 1, screen->root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC), nullptr);
                    grabbed = (gr && gr->status == XCB_GRAB_STATUS_SUCCESS);
                    free(gr);
                }
                if (!grabbed) {
                    alt_tab_idx = (alt_tab_list.size() > 1) ? 1 : 0;
                    focus_window(alt_tab_list[alt_tab_idx]);
                    alt_tab_list.clear();
                    return;
                }
                alt_tab_active = true;
                update_fullscreen_unredirect();
                alt_tab_idx = (alt_tab_list.size() > 1) ? 1 : 0;
            } else if (!alt_tab_list.empty()) {
                alt_tab_idx = reverse ? ((alt_tab_idx + alt_tab_list.size() - 1) % alt_tab_list.size()) : ((alt_tab_idx + 1) % alt_tab_list.size());
            }
            redraw_frames = 2;
        }

        void sync_client_click_grab() {
            for (const auto& kv : windows) {
                xcb_window_t w = kv.first;
                const ManagedWindow& mw = kv.second;
                if (mw.is_special_type || mw.override_redirect || is_effective_fullscreen(mw)) {
                    xcb_ungrab_button(conn, 1, w, XCB_MOD_MASK_ANY);
                    continue;
                }
                bool is_act = (w == active_client || mw.client_id == active_client);
                if (is_act) {
                    xcb_ungrab_button(conn, 1, w, XCB_MOD_MASK_ANY);
                } else {
                    for (uint16_t m : std::initializer_list<uint16_t>{0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK})
                        xcb_grab_button(conn, 1, w, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, 1, m);
                }
            }
        }

        void focus_window(xcb_window_t frame) {
            if (!windows.count(frame)) return;
            if (windows[frame].minimized_hidden || windows[frame].minimizing) {
                windows[frame].minimized_hidden = false;
                windows[frame].minimizing = false;
                windows[frame].minimize_progress = 0.0f;
                windows[frame].opacity = 1.0f;
                windows[frame].scale = 1.0f;
                xcb_map_window(conn, frame);
                xcb_delete_property(conn, frame, atom_wm_state);
                uint32_t norm_st[2] = {1, XCB_NONE};
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, frame, atom_icccm_state, atom_icccm_state, 32, 2, norm_st);
                bind_window_texture(windows[frame]);
            }
            xcb_window_t lowest_dock = XCB_NONE;
            if (!windows[frame].keep_above && !is_effective_fullscreen(windows[frame])) {
                for (xcb_window_t w : stacking_order) {
                    if (w != frame && windows.count(w) && check_wm_tree_prop(w, atom_win_type, {atom_dock})) {
                        lowest_dock = w;
                        break;
                    }
                }
            }
            if (lowest_dock != XCB_NONE) {
                uint32_t vals[2] = {lowest_dock, XCB_STACK_MODE_BELOW};
                xcb_configure_window(conn, frame, XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, vals);
            } else {
                uint32_t values[] = {XCB_STACK_MODE_ABOVE};
                xcb_configure_window(conn, frame, XCB_CONFIG_WINDOW_STACK_MODE, values);
            }
            stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), frame), stacking_order.end());
            stacking_order.push_back(frame);

            windows[frame].urgent = false;
            active_client = frame;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_active_win, XCB_ATOM_WINDOW, 32, 1, &frame);
            xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, frame, XCB_CURRENT_TIME);
            if (atom_take_focus == XCB_ATOM_NONE) atom_take_focus = get_atom("WM_TAKE_FOCUS");
            if (atom_take_focus != XCB_ATOM_NONE) {
                xcb_client_message_event_t tf{};
                tf.response_type = XCB_CLIENT_MESSAGE; tf.format = 32;
                tf.window = frame; tf.type = atom_wm_protocols;
                tf.data.data32[0] = atom_take_focus;
                tf.data.data32[1] = last_click_time ? last_click_time : XCB_CURRENT_TIME;
                xcb_send_event(conn, 0, frame, XCB_EVENT_MASK_NO_EVENT, (const char*)&tf);
            }
            sync_client_click_grab(); enforce_stacking_layers(); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
            xcb_flush(conn);
        }

        void enforce_stacking_layers() {
        std::vector<xcb_window_t> desks, normals, docks, overlays;
        for (xcb_window_t w : stacking_order) {
            auto it = windows.find(w);
            if (it == windows.end()) continue;
            int lyr = (it->second.keep_above && it->second.cached_layer == 1) ? 3 : it->second.cached_layer;
            if (lyr == 0) desks.push_back(w);
            else if (lyr == 2) docks.push_back(w);
            else if (lyr == 3) overlays.push_back(w);
            else normals.push_back(w);
        }
        bool has_fs = false;
        xcb_window_t fs_win = XCB_NONE;
        for (xcb_window_t w : stacking_order) {
            auto it = windows.find(w);
            if (it == windows.end()) continue;
            const auto& mw = it->second;
            if (is_effective_fullscreen(mw) && (mw.workspace == current_workspace || mw.sticky)) {
                has_fs = true;
                fs_win = w;
            }
        }
        stacking_order.clear();
        stacking_order.insert(stacking_order.end(), desks.begin(), desks.end());
        if (has_fs) stacking_order.insert(stacking_order.end(), docks.begin(), docks.end());
        stacking_order.insert(stacking_order.end(), normals.begin(), normals.end());
        if (!has_fs) stacking_order.insert(stacking_order.end(), docks.begin(), docks.end());
        stacking_order.insert(stacking_order.end(), overlays.begin(), overlays.end());
        if (fs_win != XCB_NONE) {
            stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), fs_win), stacking_order.end());
            stacking_order.push_back(fs_win);
        }

        for (xcb_window_t w : desks) {
            if (std::find(configured_desks.begin(), configured_desks.end(), w) == configured_desks.end()) {
                configured_desks.push_back(w);
                uint32_t m = XCB_STACK_MODE_BELOW;
                xcb_configure_window(conn, w, XCB_CONFIG_WINDOW_STACK_MODE, &m);
            }
        }
        configured_desks.erase(std::remove_if(configured_desks.begin(), configured_desks.end(),
            [&](xcb_window_t w) { return !windows.count(w); }), configured_desks.end());

        std::vector<xcb_window_t> top_layers = has_fs ? std::vector<xcb_window_t>{} : docks;
        top_layers.insert(top_layers.end(), overlays.begin(), overlays.end());
        if (top_layers != last_top_layers) {
            last_top_layers = top_layers;
            for (xcb_window_t w : top_layers) { uint32_t m = XCB_STACK_MODE_ABOVE; xcb_configure_window(conn, w, XCB_CONFIG_WINDOW_STACK_MODE, &m); }
        } else {
            for (xcb_window_t w : overlays) { uint32_t m = XCB_STACK_MODE_ABOVE; xcb_configure_window(conn, w, XCB_CONFIG_WINDOW_STACK_MODE, &m); }
        }
        for (const auto& kv : windows) {
            if (kv.second.decor_win != XCB_NONE) {
                uint32_t stk[2] = {kv.first, XCB_STACK_MODE_BELOW};
                xcb_configure_window(conn, kv.second.decor_win, XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, stk);
            }
        }
        if (fs_win != XCB_NONE) {
            uint32_t m = XCB_STACK_MODE_ABOVE;
            xcb_configure_window(conn, fs_win, XCB_CONFIG_WINDOW_STACK_MODE, &m);
        }
        if (overlay_win != XCB_NONE) {
            uint32_t m = XCB_STACK_MODE_ABOVE;
            xcb_configure_window(conn, overlay_win, XCB_CONFIG_WINDOW_STACK_MODE, &m);
        }
        raise_hot_corner();
    }

    void run_kawase_blur() {
            full_redraw = true;
            update_fullscreen_unredirect();
            if (unredirected_win != XCB_NONE) return;
            int sw = std::max(4, (int)screen->width_in_pixels), sh = std::max(4, (int)screen->height_in_pixels);
            glBindVertexArray(quad_vao); glDisable(GL_BLEND); glUseProgram(kawase_down_prog);
            glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[0]); glViewport(0, 0, sw / 2, sh / 2);
            glUniform2f(u_down_half, 0.5f / (sw / 2), 0.5f / (sh / 2));
            glBindTexture(GL_TEXTURE_2D, scene_tex); glDrawArrays(GL_TRIANGLES, 0, 6);
            glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[1]); glViewport(0, 0, sw / 4, sh / 4);
            glUniform2f(u_down_half, 0.5f / (sw / 4), 0.5f / (sh / 4));
            glBindTexture(GL_TEXTURE_2D, blur_tex[0]); glDrawArrays(GL_TRIANGLES, 0, 6);
            glUseProgram(kawase_up_prog); glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[0]); glViewport(0, 0, sw / 2, sh / 2);
            glUniform2f(u_up_half, 0.5f / (sw / 2), 0.5f / (sh / 2));
            glBindTexture(GL_TEXTURE_2D, blur_tex[1]); glDrawArrays(GL_TRIANGLES, 0, 6);
            glEnable(GL_BLEND);
        }

        void draw_wallpaper() {
            if (wp_texture) {
                glUseProgram(wp_prog); glBindVertexArray(quad_vao);
                glUniform1f(u_wp_dim, expose_progress * 0.45f);
                glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, wp_texture); glDrawArrays(GL_TRIANGLES, 0, 6);
                glBindTexture(GL_TEXTURE_2D, 0);
            } else { glClearColor(0.11f, 0.14f, 0.19f, 1.0f); glClear(GL_COLOR_BUFFER_BIT); }
        }
    public:
        bool init(bool replace = false, bool comp_only = false) {
            replace_wm = replace;
            compositor_only = comp_only;
            load_config(true);
            dpy = XOpenDisplay(nullptr); if (!dpy) return false;
            XSetErrorHandler([](Display*, XErrorEvent*) -> int { return 0; });
            XKeysymToKeycode(dpy, XK_Return);
            XSync(dpy, False);
            conn = XGetXCBConnection(dpy);
            if (!conn || xcb_connection_has_error(conn)) return false;
            XSetEventQueueOwner(dpy, XCBOwnsEventQueue);
            init_config_watcher();
            screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
            g_crash_conn = conn; g_crash_root = screen->root;
            const auto* dmg_ext = xcb_get_extension_data(conn, &xcb_damage_id);
            if (dmg_ext && dmg_ext->present) { damage_event_base = dmg_ext->first_event; xcb_damage_query_version(conn, XCB_DAMAGE_MAJOR_VERSION, XCB_DAMAGE_MINOR_VERSION); }
            glXBindTexImageEXT = (PFNGLXBINDTEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXBindTexImageEXT");
            glXReleaseTexImageEXT = (PFNGLXRELEASETEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXReleaseTexImageEXT");
            glXSwapIntervalEXT = (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((const GLubyte*)"glXSwapIntervalEXT");
            glXCopySubBufferMESA = (PFNGLXCOPYSUBBUFFERMESAPROC)glXGetProcAddress((const GLubyte*)"glXCopySubBufferMESA");
            glXGetVideoSyncSGI = (PFNGLXGETVIDEOSYNCSGIPROC)glXGetProcAddress((const GLubyte*)"glXGetVideoSyncSGI");
            glXWaitVideoSyncSGI = (PFNGLXWAITVIDEOSYNCSGIPROC)glXGetProcAddress((const GLubyte*)"glXWaitVideoSyncSGI");
            if (!glXBindTexImageEXT || !glXReleaseTexImageEXT) return false;

            atom_win_type = get_atom("_NET_WM_WINDOW_TYPE"); atom_dock = get_atom("_NET_WM_WINDOW_TYPE_DOCK");
            atom_desktop = get_atom("_NET_WM_WINDOW_TYPE_DESKTOP"); atom_notification = get_atom("_NET_WM_WINDOW_TYPE_NOTIFICATION");
            atom_popup = get_atom("_NET_WM_WINDOW_TYPE_POPUP_MENU");
            atom_toolbar = get_atom("_NET_WM_WINDOW_TYPE_TOOLBAR");
            atom_menu = get_atom("_NET_WM_WINDOW_TYPE_MENU");
            atom_dropdown = get_atom("_NET_WM_WINDOW_TYPE_DROPDOWN_MENU");
            atom_tooltip = get_atom("_NET_WM_WINDOW_TYPE_TOOLTIP");
            atom_splash = get_atom("_NET_WM_WINDOW_TYPE_SPLASH");
            atom_utility = get_atom("_NET_WM_WINDOW_TYPE_UTILITY");
            atom_moveresize_win = get_atom("_NET_MOVERESIZE_WINDOW");
            atom_wm_state = get_atom("_NET_WM_STATE");
            atom_state_hidden = get_atom("_NET_WM_STATE_HIDDEN");
            atom_state_fullscreen = get_atom("_NET_WM_STATE_FULLSCREEN");
            atom_max_h = get_atom("_NET_WM_STATE_MAXIMIZED_HORZ");
            atom_max_v = get_atom("_NET_WM_STATE_MAXIMIZED_VERT"); atom_root_pmap = get_atom("_XROOTPMAP_ID");
            atom_active_win = get_atom("_NET_ACTIVE_WINDOW"); atom_icccm_state = get_atom("WM_STATE");
            atom_icon_geom = get_atom("_NET_WM_ICON_GEOMETRY"); atom_wm_protocols = get_atom("WM_PROTOCOLS");
            atom_wm_delete = get_atom("WM_DELETE_WINDOW"); atom_sync_req = get_atom("_NET_WM_SYNC_REQUEST"); atom_sync_counter = get_atom("_NET_WM_SYNC_REQUEST_COUNTER"); atom_frame_drawn = get_atom("_NET_WM_FRAME_DRAWN"); atom_frame_timings = get_atom("_NET_WM_FRAME_TIMINGS"); atom_wm_icon = get_atom("_NET_WM_ICON"); atom_net_wm_name = get_atom("_NET_WM_NAME");
            atom_utf8 = get_atom("UTF8_STRING"); atom_client_list = get_atom("_NET_CLIENT_LIST"); atom_client_list_stacking = get_atom("_NET_CLIENT_LIST_STACKING");
            atom_supporting_wm = get_atom("_NET_SUPPORTING_WM_CHECK"); atom_supported = get_atom("_NET_SUPPORTED");
            atom_close_win = get_atom("_NET_CLOSE_WINDOW"); atom_wm_change_state = get_atom("WM_CHANGE_STATE");
            atom_strut = get_atom("_NET_WM_STRUT"); atom_strut_partial = get_atom("_NET_WM_STRUT_PARTIAL"); atom_moveresize = get_atom("_NET_WM_MOVERESIZE"); atom_motif_hints = get_atom("_MOTIF_WM_HINTS");
            atom_num_desktops = get_atom("_NET_NUMBER_OF_DESKTOPS");
            atom_cur_desktop = get_atom("_NET_CURRENT_DESKTOP");
            atom_wm_desktop = get_atom("_NET_WM_DESKTOP"); atom_workarea = get_atom("_NET_WORKAREA");
            atom_demands_att = get_atom("_NET_WM_STATE_DEMANDS_ATTENTION");
            atom_wm_pid = get_atom("_NET_WM_PID");

            owner_win = xcb_generate_id(conn);
            xcb_create_window(conn, XCB_COPY_FROM_PARENT, owner_win, screen->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, 0, nullptr);
            int scr_num = DefaultScreen(dpy);
            atom_wm_sn = get_atom(("WM_S" + std::to_string(scr_num)).c_str());
            atom_cm_sn = get_atom(("_NET_WM_CM_S" + std::to_string(scr_num)).c_str());
            atom_manager = get_atom("MANAGER");
            // Fetch a real X11 server timestamp via PropertyNotify on owner_win
            uint32_t owner_ev_mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
            xcb_change_window_attributes(conn, owner_win, XCB_CW_EVENT_MASK, &owner_ev_mask);
            uint32_t self_pid = (uint32_t)getpid();
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, owner_win, atom_wm_pid, XCB_ATOM_CARDINAL, 32, 1, &self_pid);
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, owner_win, atom_net_wm_name, atom_utf8, 8, 9, "OxygenKWM");
            xcb_flush(conn);
            xcb_timestamp_t sel_time = XCB_CURRENT_TIME;
            for (int t = 0; t < 100 && sel_time == XCB_CURRENT_TIME; ++t) {
                xcb_generic_event_t* ev = xcb_poll_for_event(conn);
                if (ev) {
                    if ((ev->response_type & ~0x80) == XCB_PROPERTY_NOTIFY) {
                        sel_time = reinterpret_cast<xcb_property_notify_event_t*>(ev)->time;
                    }
                    free(ev);
                    if (sel_time != XCB_CURRENT_TIME) break;
                }
                usleep(2000);
            }
            auto claim_sel = [&](xcb_atom_t sel) -> bool {
                auto* r = xcb_get_selection_owner_reply(conn, xcb_get_selection_owner(conn, sel), nullptr);
                xcb_window_t prev = r ? r->owner : (xcb_window_t)XCB_NONE; free(r);
                if (prev != XCB_NONE && prev != owner_win && !replace_wm) return false;
                xcb_set_selection_owner(conn, owner_win, sel, sel_time);
                xcb_flush(conn);
                if (prev != XCB_NONE && prev != owner_win) {
                    xcb_client_message_event_t cm{}; cm.response_type = XCB_CLIENT_MESSAGE; cm.format = 32;
                    cm.window = screen->root; cm.type = atom_manager;
                    cm.data.data32[0] = sel_time; cm.data.data32[1] = sel; cm.data.data32[2] = owner_win;
                    xcb_send_event(conn, 0, screen->root, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&cm);
                    xcb_flush(conn);
                    uint32_t prev_pid = 0;
                    if (atom_wm_pid != XCB_ATOM_NONE) {
                        auto* pr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, prev, atom_wm_pid, XCB_ATOM_CARDINAL, 0, 1), nullptr);
                        if (pr && pr->format == 32 && xcb_get_property_value_length(pr) >= 4) prev_pid = *(uint32_t*)xcb_get_property_value(pr);
                        free(pr);
                    }
                    for (int i = 0; i < 40; ++i) {
                        auto* own = xcb_get_selection_owner_reply(conn, xcb_get_selection_owner(conn, sel), nullptr);
                        xcb_window_t cur_owner = own ? own->owner : (xcb_window_t)XCB_NONE;
                        free(own);
                        if (cur_owner == owner_win) {
                            auto* chk = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, prev), nullptr);
                            if (!chk) break;
                            free(chk);
                        } else {
                            xcb_set_selection_owner(conn, owner_win, sel, sel_time);
                            xcb_flush(conn);
                        }
                        if (prev_pid > 1 && prev_pid != (uint32_t)getpid()) {
                            if (i == 8) kill((pid_t)prev_pid, SIGTERM);
                            else if (i == 20) kill((pid_t)prev_pid, SIGKILL);
                        }
                        usleep(25000);
                    }
                }
                return true;
            };
            // Read existing current workspace before overwriting properties on --replace
            if (replace_wm) {
                auto* cur_r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_cur_desktop, XCB_ATOM_CARDINAL, 0, 1), nullptr);
                if (cur_r && cur_r->format == 32 && xcb_get_property_value_length(cur_r) >= 4) {
                    uint32_t cw = *(uint32_t*)xcb_get_property_value(cur_r);
                    if (cw < (uint32_t)NUM_WORKSPACES) current_workspace = (int)cw;
                }
                free(cur_r);
            }

            auto can_claim = [&](xcb_atom_t sel) -> bool {
                auto* r = xcb_get_selection_owner_reply(conn, xcb_get_selection_owner(conn, sel), nullptr);
                xcb_window_t prev = r ? r->owner : (xcb_window_t)XCB_NONE; free(r);
                return (prev == XCB_NONE || prev == owner_win || replace_wm);
            };
            if (!compositor_only && !can_claim(atom_wm_sn)) { std::cerr << "WM already running. Use --replace or --compositor-only.\n"; return false; }
            if (!can_claim(atom_cm_sn)) { std::cerr << "Compositor already running. Use --replace.\n"; return false; }
            {
                int probe_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, None };
                int pn = 0; GLXFBConfig* pf = glXChooseFBConfig(dpy, DefaultScreen(dpy), probe_a, &pn);
                if (!pf || pn <= 0) { std::cerr << "GLX FBConfig unavailable; aborting before replacing WM.\n"; return false; }
                XFree(pf);
            }
            if (!compositor_only && !claim_sel(atom_wm_sn)) { std::cerr << "Failed to claim WM selection.\n"; return false; }
            if (!claim_sel(atom_cm_sn)) { std::cerr << "Failed to claim Compositor selection.\n"; return false; }

            // Acquire SubstructureRedirect FIRST before touching composite overlay (unless --compositor-only)
            uint32_t mask = (compositor_only ? 0u : (uint32_t)XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT) | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
            xcb_generic_error_t* wm_err = nullptr;
            for (int attempt = 0; attempt < (replace_wm ? 60 : 1); ++attempt) {
                free(wm_err);
                wm_err = xcb_request_check(conn, xcb_change_window_attributes_checked(conn, screen->root, XCB_CW_EVENT_MASK, &mask));
                if (!wm_err) break;
                usleep(50000);
            }
            if (wm_err) { std::cerr << "Another window manager is already running!\n"; free(wm_err); return false; }

            // Wait for Openbox/IceWM/Fluxbox to reparent clients to root and map them
            if (replace_wm) {
                for (int w = 0; w < 30; ++w) {
                    xcb_generic_event_t* ev = nullptr;
                    bool got_wm_ev = false;
                    while ((ev = xcb_poll_for_event(conn))) {
                        uint8_t et = ev->response_type & ~0x80;
                        if (et == XCB_MAP_REQUEST) {
                            xcb_map_window(conn, reinterpret_cast<xcb_map_request_event_t*>(ev)->window);
                            got_wm_ev = true;
                        } else if (et == XCB_REPARENT_NOTIFY) {
                            auto* re = reinterpret_cast<xcb_reparent_notify_event_t*>(ev);
                            if (re->parent == screen->root) { xcb_map_window(conn, re->window); got_wm_ev = true; }
                        }
                        free(ev);
                    }
                    xcb_flush(conn);
                    if (!got_wm_ev && w >= 6) break;
                    usleep(20000);
                }
                XSync(dpy, False);
            }

            // Now safely redirect subwindows with retry in case old compositor just released
            xcb_generic_error_t* comp_err = nullptr;
            for (int attempt = 0; attempt < (replace_wm ? 40 : 1); ++attempt) {
                free(comp_err);
                comp_err = xcb_request_check(conn, xcb_composite_redirect_subwindows_checked(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL));
                if (!comp_err) break;
                usleep(50000);
            }
            if (comp_err) { std::cerr << "Another compositor still holds redirection!\n"; free(comp_err); return false; }
            subwindows_redirected = true;

            auto* ov = xcb_composite_get_overlay_window_reply(conn, xcb_composite_get_overlay_window(conn, screen->root), nullptr);
            if (!ov) return false;
            overlay_win = ov->overlay_win; free(ov);
            uint32_t ov_override = 1;
            xcb_change_window_attributes(conn, overlay_win, XCB_CW_OVERRIDE_REDIRECT, &ov_override);
            xcb_composite_unredirect_window(conn, overlay_win, XCB_COMPOSITE_REDIRECT_MANUAL);
            xcb_map_window(conn, overlay_win); xcb_flush(conn); XSync(dpy, False);

            hot_corner_win = xcb_generate_id(conn);
            uint32_t hc_mask = XCB_EVENT_MASK_ENTER_WINDOW;
            xcb_create_window(conn, XCB_COPY_FROM_PARENT, hot_corner_win, screen->root, 0, 0, 2, 2, 0,
                              XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, XCB_CW_EVENT_MASK, &hc_mask);
            if (cfg.hot_corner) { xcb_map_window(conn, hot_corner_win); raise_hot_corner(); }
            {
                XModifierKeymap* modmap = XGetModifierMapping(dpy);
                xcb_keycode_t sup_l = XKeysymToKeycode(dpy, XK_Super_L), sup_r = XKeysymToKeycode(dpy, XK_Super_R);
                xcb_keycode_t alt_l = XKeysymToKeycode(dpy, XK_Alt_L), alt_r = XKeysymToKeycode(dpy, XK_Alt_R);
                if (modmap) {
                    for (int m = 3; m < 8; ++m) {
                        for (int k = 0; k < modmap->max_keypermod; ++k) {
                            xcb_keycode_t kc = modmap->modifiermap[m * modmap->max_keypermod + k];
                            if (kc && (kc == sup_l || kc == sup_r)) super_mask = (uint16_t)(1 << m);
                            if (kc && (kc == alt_l || kc == alt_r)) alt_mask = (uint16_t)(1 << m);
                        }
                    }
                    XFreeModifiermap(modmap);
                }
            }
            cached_f9 = XKeysymToKeycode(dpy, XK_F9); cached_esc = XKeysymToKeycode(dpy, XK_Escape); cached_tab = XKeysymToKeycode(dpy, XK_Tab); cached_alt_l = XKeysymToKeycode(dpy, XK_Alt_L); cached_alt_r = XKeysymToKeycode(dpy, XK_Alt_R); cached_shift_l = XKeysymToKeycode(dpy, XK_Shift_L); cached_shift_r = XKeysymToKeycode(dpy, XK_Shift_R); cached_f4 = XKeysymToKeycode(dpy, XK_F4); cached_ret = XKeysymToKeycode(dpy, XK_Return); cached_left = XKeysymToKeycode(dpy, XK_Left); cached_right = XKeysymToKeycode(dpy, XK_Right); cached_up = XKeysymToKeycode(dpy, XK_Up); cached_down = XKeysymToKeycode(dpy, XK_Down); cached_q = XKeysymToKeycode(dpy, XK_q); cached_d = XKeysymToKeycode(dpy, XK_d); cached_f = XKeysymToKeycode(dpy, XK_f);
            cached_n = XKeysymToKeycode(dpy, XK_n); cached_x = XKeysymToKeycode(dpy, XK_x); cached_m = XKeysymToKeycode(dpy, XK_m); cached_r = XKeysymToKeycode(dpy, XK_r); cached_s = XKeysymToKeycode(dpy, XK_s); cached_a = XKeysymToKeycode(dpy, XK_a); cached_e = XKeysymToKeycode(dpy, XK_e); cached_c = XKeysymToKeycode(dpy, XK_c); cached_f3 = XKeysymToKeycode(dpy, XK_F3); cached_space = XKeysymToKeycode(dpy, XK_space);
            for (int w = 0; w < 4; ++w) cached_ws[w] = XKeysymToKeycode(dpy, XK_1 + w);
            xcb_atom_t a_above = get_atom("_NET_WM_STATE_ABOVE"), a_sticky = get_atom("_NET_WM_STATE_STICKY");
            xcb_atom_t a_skip_tb = get_atom("_NET_WM_STATE_SKIP_TASKBAR"), a_skip_pg = get_atom("_NET_WM_STATE_SKIP_PAGER");
            xcb_atom_t a_dgeom = get_atom("_NET_DESKTOP_GEOMETRY"), a_dview = get_atom("_NET_DESKTOP_VIEWPORT");
            xcb_atom_t a_allow = get_atom("_NET_WM_ALLOWED_ACTIONS");
            xcb_atom_t sup[] = {atom_supported, atom_supporting_wm, atom_active_win, atom_client_list, atom_client_list_stacking, atom_wm_state, atom_max_h, atom_max_v, atom_state_fullscreen, atom_state_hidden, a_above, a_sticky, atom_demands_att, a_skip_tb, a_skip_pg, atom_close_win, atom_net_wm_name, atom_num_desktops, atom_cur_desktop, atom_wm_desktop, atom_moveresize, atom_moveresize_win, atom_workarea, a_dgeom, a_dview, a_allow, atom_sync_req, atom_frame_drawn, atom_frame_timings};
            uint32_t ndesk = NUM_WORKSPACES, cdesk = (uint32_t)current_workspace;
            uint32_t dgeom[2] = {screen->width_in_pixels, screen->height_in_pixels}, dview[2] = {0, 0};
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_num_desktops, XCB_ATOM_CARDINAL, 32, 1, &ndesk);
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_cur_desktop, XCB_ATOM_CARDINAL, 32, 1, &cdesk);
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, a_dgeom, XCB_ATOM_CARDINAL, 32, 2, dgeom);
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, a_dview, XCB_ATOM_CARDINAL, 32, 2, dview);
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_supported, XCB_ATOM_ATOM, 32, 28, sup);
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, screen->root, atom_supporting_wm, XCB_ATOM_WINDOW, 32, 1, &owner_win);
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, owner_win, atom_supporting_wm, XCB_ATOM_WINDOW, 32, 1, &owner_win);
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, owner_win, atom_net_wm_name, atom_utf8, 8, 9, "OxygenKWM");
                                for (uint16_t m : std::initializer_list<uint16_t>{0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK}) {
                    if (cached_f9) xcb_grab_key(conn, 1, screen->root, super_mask | m, cached_f9, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                                        if (cached_q) xcb_grab_key(conn, 1, screen->root, super_mask | XCB_MOD_MASK_SHIFT | m, cached_q, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                                        if (cached_f) xcb_grab_key(conn, 1, screen->root, super_mask | m, cached_f, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    for (int w = 0; w < 4; ++w) if (cached_ws[w]) {
                        xcb_grab_key(conn, 1, screen->root, super_mask | m, cached_ws[w], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                        xcb_grab_key(conn, 1, screen->root, super_mask | XCB_MOD_MASK_SHIFT | m, cached_ws[w], XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    }
                    for (xcb_keycode_t dir_kc : {cached_left, cached_right, cached_up, cached_down})
                        if (dir_kc) {
                            xcb_grab_key(conn, 1, screen->root, super_mask | m, dir_kc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                            xcb_grab_key(conn, 1, screen->root, super_mask | XCB_MOD_MASK_CONTROL | m, dir_kc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                            xcb_grab_key(conn, 1, screen->root, super_mask | XCB_MOD_MASK_SHIFT | m, dir_kc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                        }
                    if (cached_tab) xcb_grab_key(conn, 1, screen->root, alt_mask | m, cached_tab, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    if (cached_f4) xcb_grab_key(conn, 1, screen->root, alt_mask | m, cached_f4, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    if (cached_ret) xcb_grab_key(conn, 1, screen->root, alt_mask | m, cached_ret, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    if (cached_f3) xcb_grab_key(conn, 1, screen->root, alt_mask | m, cached_f3, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    if (cached_space) xcb_grab_key(conn, 1, screen->root, alt_mask | m, cached_space, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
                    xcb_grab_button(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, 1, alt_mask | m);
                    xcb_grab_button(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, 3, alt_mask | m);
                    xcb_grab_button(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, 4, super_mask | m);
                    xcb_grab_button(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, 5, super_mask | m);
                }
            cur_arrow = XCreateFontCursor(dpy, XC_left_ptr);
            cur_move = XCreateFontCursor(dpy, XC_fleur);
            cur_se = XCreateFontCursor(dpy, XC_bottom_right_corner);
            cur_sw = XCreateFontCursor(dpy, XC_top_right_corner);
            cur_h = XCreateFontCursor(dpy, XC_sb_h_double_arrow);
            cur_v = XCreateFontCursor(dpy, XC_sb_v_double_arrow);
            XDefineCursor(dpy, screen->root, cur_arrow);
            uint32_t root_ev = mask | XCB_EVENT_MASK_KEY_RELEASE | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_FOCUS_CHANGE;
            xcb_change_window_attributes(conn, screen->root, XCB_CW_EVENT_MASK, &root_ev);

            int rgba_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGBA_EXT, True, GLX_BUFFER_SIZE, 32, GLX_ALPHA_SIZE, 8, None };
            int rgb_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_BUFFER_SIZE, 24, GLX_ALPHA_SIZE, 0, None };
            int win_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_ALPHA_SIZE, 0, GLX_DOUBLEBUFFER, True, None };
            int c1 = 0, c2 = 0, c3 = 0;
            GLXFBConfig *f1 = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgba_a, &c1), *f2 = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgb_a, &c2), *f3 = glXChooseFBConfig(dpy, DefaultScreen(dpy), win_a, &c3);
            if (!f1 || !c1) { if (f1) XFree(f1); if (f2) XFree(f2); if (f3) XFree(f3); return false; }
            fb_config = f1[0]; fb_config_rgb = (f2 && c2) ? f2[0] : fb_config;
            GLXFBConfig ov_cfg = nullptr;
            if (f3) {
                for (int i = 0; i < c3; ++i) {
                    int v = 0; glXGetFBConfigAttrib(dpy, f3[i], GLX_VISUAL_ID, &v);
                    if ((xcb_visualid_t)v == screen->root_visual) { ov_cfg = f3[i]; break; }
                }
                if (!ov_cfg && c3 > 0) ov_cfg = f3[0];
                XFree(f3);
            }
            if (!ov_cfg) ov_cfg = fb_config_rgb;
            ov_fb_config = ov_cfg;
            if (f2) XFree(f2);
            gl_ctx = glXCreateNewContext(dpy, ov_cfg, GLX_RGBA_TYPE, nullptr, True); XFree(f1);
            if (!gl_ctx) return false;
            int ov_vis_id = 0;
            glXGetFBConfigAttrib(dpy, ov_cfg, GLX_VISUAL_ID, &ov_vis_id);
            if (ov_vis_id && (xcb_visualid_t)ov_vis_id != screen->root_visual) {
                xcb_colormap_t cmap = xcb_generate_id(conn);
                xcb_create_colormap(conn, XCB_COLORMAP_ALLOC_NONE, cmap, screen->root, (xcb_visualid_t)ov_vis_id);
                gl_child_win = xcb_generate_id(conn);
                uint32_t cw_mask = XCB_CW_OVERRIDE_REDIRECT | XCB_CW_COLORMAP;
                uint32_t cw_vals[2] = { 1, cmap };
                xcb_create_window(conn, XCB_COPY_FROM_PARENT, gl_child_win, overlay_win, 0, 0,
                                  screen->width_in_pixels, screen->height_in_pixels, 0,
                                  XCB_WINDOW_CLASS_INPUT_OUTPUT, (xcb_visualid_t)ov_vis_id, cw_mask, cw_vals);
                xcb_map_window(conn, gl_child_win);
                xcb_flush(conn);
            } else {
                gl_child_win = overlay_win;
            }
            glx_overlay_win = glXCreateWindow(dpy, ov_cfg, gl_child_win, nullptr);
            if (!glx_overlay_win) return false;
            xcb_atom_t skip_tb = get_atom("_NET_WM_STATE_SKIP_TASKBAR");
            xcb_atom_t skip_pg = get_atom("_NET_WM_STATE_SKIP_PAGER");
            xcb_atom_t skip_states[2] = { skip_tb, skip_pg };
            for (xcb_window_t w : {overlay_win, (xcb_window_t)glx_overlay_win, owner_win}) {
                if (w != XCB_NONE) {
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, w, atom_win_type, XCB_ATOM_ATOM, 32, 1, &atom_desktop);
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, w, atom_wm_state, XCB_ATOM_ATOM, 32, 2, skip_states);
                }
            }
            if (!glXMakeCurrent(dpy, glx_overlay_win, gl_ctx)) return false;
            set_overlay_passthrough(true);
            if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);

            glEnable(GL_BLEND); glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
            dirty_windows.reserve(16); stacking_order.reserve(32); last_overview_slots.reserve(16);
            setup_gl_resources(); update_monitors(); update_workarea(); update_wallpaper(); update_active_window();
            auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, screen->root), nullptr);
            if (tree) {
                xcb_window_t* ch = xcb_query_tree_children(tree);
                for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) {
                    if (ch[i] == overlay_win || ch[i] == gl_child_win || ch[i] == glx_overlay_win || ch[i] == owner_win || ch[i] == hot_corner_win) continue;
                    auto* a = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, ch[i]), nullptr);
                    auto* g0 = a ? xcb_get_geometry_reply(conn, xcb_get_geometry(conn, ch[i]), nullptr) : nullptr;
                    if (a && g0 && g0->width > 1 && g0->height > 1 && a->_class != XCB_WINDOW_CLASS_INPUT_ONLY) {
                        bool is_desk_or_dock = check_wm_tree_prop(ch[i], atom_win_type, {atom_desktop, atom_dock});
                        uint32_t wm_st = 0;
                        auto* sr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, ch[i], atom_icccm_state, atom_icccm_state, 0, 2), nullptr);
                        if (sr && xcb_get_property_value_length(sr) >= 4) wm_st = *(uint32_t*)xcb_get_property_value(sr);
                        free(sr);
                        bool has_ewmh_ws = false;
                        int saved_ws = current_workspace;
                        auto* wr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, ch[i], atom_wm_desktop, XCB_ATOM_CARDINAL, 0, 1), nullptr);
                        if (wr && wr->format == 32 && xcb_get_property_value_length(wr) >= 4) {
                            uint32_t d = *(uint32_t*)xcb_get_property_value(wr);
                            if (d < (uint32_t)NUM_WORKSPACES) { saved_ws = (int)d; has_ewmh_ws = true; }
                        }
                        free(wr);
                        bool is_iconic = (wm_st == 3) || check_wm_tree_prop(ch[i], atom_wm_state, {atom_state_hidden});
                        auto* cls_r = xcb_get_property_reply(conn, xcb_get_property(conn, 0, ch[i], XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 16), nullptr);
                        bool has_client_props = (cls_r && xcb_get_property_value_length(cls_r) > 0) || (wm_st != 0) || has_ewmh_ws;
                        free(cls_r);
                        if (replace_wm && !is_desk_or_dock && !a->override_redirect && !has_client_props) {
                            // Check if this is an unmapped Openbox/IceWM/Fluxbox frame still holding a real client
                            auto* sub = xcb_query_tree_reply(conn, xcb_query_tree(conn, ch[i]), nullptr);
                            if (sub) {
                                xcb_window_t* sch = xcb_query_tree_children(sub);
                                for (int s = 0; s < xcb_query_tree_children_length(sub); ++s) {
                                    auto* sc = xcb_get_property_reply(conn, xcb_get_property(conn, 0, sch[s], XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 16), nullptr);
                                    if (sc && xcb_get_property_value_length(sc) > 0) {
                                        xcb_reparent_window(conn, sch[s], screen->root, 40, 40);
                                        xcb_map_window(conn, sch[s]);
                                        add_window(sch[s], true);
                                    }
                                    free(sc);
                                }
                                free(sub);
                            }
                            free(g0); free(a); continue;
                        }
                        if (a->map_state == XCB_MAP_STATE_VIEWABLE || is_desk_or_dock || (!a->override_redirect && (wm_st == 1 || is_iconic || has_ewmh_ws || replace_wm))) {
                            bool should_show = !is_iconic && (is_desk_or_dock || a->override_redirect || saved_ws == current_workspace);
                            if (should_show && a->map_state != XCB_MAP_STATE_VIEWABLE) xcb_map_window(conn, ch[i]);
                            add_window(ch[i], true);
                            if (windows.count(ch[i])) {
                                ManagedWindow& mw = windows[ch[i]];
                                if (has_ewmh_ws && !mw.is_special_type) mw.workspace = saved_ws;
                                if (!should_show && !mw.is_special_type) {
                                    mw.minimized_hidden = true;
                                    mw.opacity = 0.0f;
                                    release_window_texture(mw);
                                    if (a->map_state == XCB_MAP_STATE_VIEWABLE) xcb_unmap_window(conn, ch[i]);
                                }
                            }
                        }
                    }
                    free(g0);
                    free(a);
                }
                free(tree);
            }
            sync_custom_binds();
            wm_update_client_list();
            if (!std::getenv("TPP_XSESSION")) for (const auto& cmd : cfg.autostart_cmds) {
                pid_t pid = fork();
                if (pid == 0) {
                    std::signal(SIGCHLD, SIG_DFL);
                    setsid();
                    int xfd = ConnectionNumber(dpy);
                    if (xfd >= 0) close(xfd);
                    if (inotify_fd >= 0) close(inotify_fd);
                    execlp("sh", "sh", "-c", cmd.c_str(), nullptr);
                    _exit(1);
                }
            }
            struts_dirty = true; refresh_struts(); last_top_layers.clear(); enforce_stacking_layers(); std::cerr << "[OxygenKWM] Started successfully!\n"; xcb_flush(conn); return true;
        }

        void add_window(xcb_window_t win, bool from_map_event = false) {
            if (win == overlay_win || win == gl_child_win || win == glx_overlay_win || win == owner_win || win == screen->root || win == hot_corner_win) return;
            for (const auto& kv : windows) if (kv.second.decor_win == win) return;
            if (windows.count(win)) {
                ManagedWindow& mw = windows[win];
                bool was_minimized = (mw.minimizing || mw.minimized_hidden);
                mw.closing = false; mw.minimizing = false; mw.minimized_hidden = false;
                if (was_minimized) {
                    update_icon_geometry(mw);
                    xcb_delete_property(conn, win, atom_wm_state);
                    uint32_t norm_st[2] = {1, XCB_NONE};
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_icccm_state, atom_icccm_state, 32, 2, norm_st);
                    mw.minimize_progress = std::max(mw.minimize_progress, 0.98f);
                    mw.opacity = mw.is_special_type ? 1.0f : 0.0f;
                    mw.scale = (mw.is_special_type || !cfg.fade_minimize) ? 1.0f : 0.94f;
                } else {
                    mw.minimize_progress = 0.0f;
                    mw.opacity = mw.is_special_type ? 1.0f : 0.0f;
            mw.scale = mw.is_special_type ? 1.0f : 0.93f;
                }
                bind_window_texture(mw); blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 1); return;
            }
            auto* attr = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, win), nullptr);
            auto* geom = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, win), nullptr);
            if (!attr || !geom || (!from_map_event && attr->map_state != XCB_MAP_STATE_VIEWABLE) || attr->_class == XCB_WINDOW_CLASS_INPUT_ONLY ||
                (attr->override_redirect && (geom->width <= 1 || geom->height <= 1 || geom->x <= -1000 || geom->y <= -1000))) {
                free(attr); free(geom); return;
            }
            uint32_t wm = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_FOCUS_CHANGE;
            xcb_change_window_attributes(conn, win, XCB_CW_EVENT_MASK, &wm);
            ManagedWindow mw; mw.id = win; mw.client_id = resolve_client_window(win);
            mw.workspace = current_workspace;
            auto* existing_ws = xcb_get_property_reply(conn, xcb_get_property(conn, 0, win, atom_wm_desktop, XCB_ATOM_CARDINAL, 0, 1), nullptr);
            if (existing_ws && existing_ws->format == 32 && xcb_get_property_value_length(existing_ws) >= 4) {
                uint32_t d = *(uint32_t*)xcb_get_property_value(existing_ws);
                if (d < (uint32_t)NUM_WORKSPACES) mw.workspace = (int)d;
            }
            free(existing_ws);
            std::string wcls = get_window_class_lower(win);
            for (const auto& kv : workspace_rules)
                if (wcls.find(kv.first) != std::string::npos) { mw.workspace = kv.second; break; }
            uint32_t init_ws = (uint32_t)mw.workspace;
            xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_wm_desktop, XCB_ATOM_CARDINAL, 32, 1, &init_ws);
            mw.override_redirect = attr->override_redirect;
            if (atom_above == XCB_ATOM_NONE) atom_above = get_atom("_NET_WM_STATE_ABOVE");
            if (atom_sticky == XCB_ATOM_NONE) atom_sticky = get_atom("_NET_WM_STATE_STICKY");
            mw.is_maximized = check_wm_tree_prop(win, atom_wm_state, {atom_max_h, atom_max_v});
            mw.is_fullscreen = check_wm_tree_prop(win, atom_wm_state, {atom_state_fullscreen});
            mw.keep_above = (atom_above != XCB_ATOM_NONE) && check_wm_tree_prop(win, atom_wm_state, {atom_above});
            mw.sticky = (atom_sticky != XCB_ATOM_NONE) && check_wm_tree_prop(win, atom_wm_state, {atom_sticky});
            mw.urgent = check_window_urgent(win);
            if (atom_wm_pid != XCB_ATOM_NONE) {
                auto* pr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, mw.client_id != XCB_NONE ? mw.client_id : win, atom_wm_pid, XCB_ATOM_CARDINAL, 0, 1), nullptr);
                if (pr && pr->format == 32 && xcb_get_property_value_length(pr) >= 4) mw.pid = *(uint32_t*)xcb_get_property_value(pr);
                free(pr);
            }
            mw.cached_role = get_window_role(win);
            mw.is_non_fs_type = check_wm_tree_prop(win, atom_win_type, {atom_desktop, atom_dock, atom_popup, atom_menu, atom_dropdown, atom_tooltip, atom_notification, atom_toolbar, atom_utility, atom_splash});
            mw.is_special_type = (mw.cached_role.rfind("thunarcpp-", 0) == 0) || mw.override_redirect || mw.is_non_fs_type;
            mw.is_passive_overlay = (mw.cached_role == "thunarcpp-osd") || check_wm_tree_prop(win, atom_win_type, {atom_tooltip, atom_notification, atom_splash});
            mw.is_popup_menu = !mw.is_passive_overlay && !is_effective_fullscreen(mw) && check_wm_tree_prop(win, atom_win_type, {atom_popup, atom_menu, atom_dropdown});
            if (mw.is_special_type) mw.sticky = true;

            mw.has_csd = !mw.is_special_type && is_client_decorated(win);
            mw.no_decor = mw.is_fullscreen || mw.is_special_type || mw.has_csd;
            int th = mw.no_decor ? 0 : (int)titlebar_h();
            mw.width = geom->width; mw.height = geom->height + th;
            if (!mw.no_decor && geom->x == 0 && geom->y == 0 && !monitors.empty()) {
                MonitorRect m = get_window_monitor(mw, true);
                if (monitors.size() > 1) {
                    auto* qp = xcb_query_pointer_reply(conn, xcb_query_pointer(conn, screen->root), nullptr);
                    if (qp) { m = get_point_monitor(qp->root_x, qp->root_y, true); free(qp); }
                }
                if (mw.height > m.h - 16) {
                    mw.height = std::max(160, (int)m.h - 24);
                    uint32_t ch = (uint32_t)std::max(120, (int)mw.height - th);
                    xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_HEIGHT, &ch);
                }
                int off = (int)(windows.size() % 6) * 24;
                mw.x = m.x + std::max(16, (m.w - mw.width) / 2 + off);
                mw.y = m.y + std::max(8, (m.h - mw.height) / 2 + off);
            } else if (check_wm_tree_prop(win, atom_win_type, {atom_desktop}) && !monitors.empty()) {
                MonitorRect dm = get_point_monitor(geom->x + geom->width / 2, geom->y + geom->height / 2, false);
                mw.x = dm.x; mw.y = dm.y;
                uint32_t dpos[2] = {(uint32_t)mw.x, (uint32_t)mw.y};
                xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, dpos);
            } else {
                mw.x = geom->x; mw.y = mw.no_decor ? (int)geom->y : std::max(0, (int)geom->y - th);
            }
            mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
            if (!mw.no_decor) {
                if (mw.y < 0) mw.y = 0;
                mw.cur_y = mw.y;
                uint32_t pos[2] = {(uint32_t)mw.x, (uint32_t)(mw.y + th)};
                xcb_configure_window(conn, win, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, pos);
                xcb_configure_notify_event_t syn{};
                syn.response_type = XCB_CONFIGURE_NOTIFY; syn.event = win; syn.window = win;
                syn.x = mw.x; syn.y = mw.y + th; syn.width = mw.width; syn.height = geom->height;
                xcb_send_event(conn, 0, win, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&syn);
                mw.title_text.clear();
                update_window_title(mw);
                update_window_icon(mw);
            }
            mw.opacity = mw.is_special_type ? 1.0f : 0.0f;
            mw.scale = mw.is_special_type ? 1.0f : 0.965f;
            apply_window_rules(mw);
            mw.damage = xcb_generate_id(conn);
            xcb_damage_create(conn, mw.damage, win, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
            xcb_damage_subtract(conn, mw.damage, XCB_NONE, XCB_NONE);
            damage_to_win[mw.damage] = win;
            if (mw.client_id != XCB_NONE && mw.client_id != win) {
                mw.child_damage = xcb_generate_id(conn);
                xcb_damage_create(conn, mw.child_damage, mw.client_id, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
                damage_to_win[mw.child_damage] = win;
            }
            {
                uint32_t norm_st[2] = {1, XCB_NONE};
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, atom_icccm_state, atom_icccm_state, 32, 2, norm_st);
                if (!mw.is_special_type) {
                    xcb_atom_t acts[8] = {
                        get_atom("_NET_WM_ACTION_MOVE"), get_atom("_NET_WM_ACTION_RESIZE"),
                        get_atom("_NET_WM_ACTION_MINIMIZE"), get_atom("_NET_WM_ACTION_SHADE"),
                        get_atom("_NET_WM_ACTION_STICK"), get_atom("_NET_WM_ACTION_MAXIMIZE_HORZ"),
                        get_atom("_NET_WM_ACTION_MAXIMIZE_VERT"), get_atom("_NET_WM_ACTION_CLOSE")
                    };
                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, win, get_atom("_NET_WM_ALLOWED_ACTIONS"), XCB_ATOM_ATOM, 32, 8, acts);
                }
            }
                        {
                auto* sr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, win, atom_sync_counter, XCB_ATOM_CARDINAL, 0, 2), nullptr);
                if (sr && sr->format == 32) {
                    int len = xcb_get_property_value_length(sr);
                    uint32_t* vals = (uint32_t*)xcb_get_property_value(sr);
                    if (len >= 4) mw.sync_counter = (XSyncCounter)vals[0];
                    if (len >= 8) mw.ext_sync_counter = (XSyncCounter)vals[1];
                }
                free(sr);
            }
            auto* alive_chk = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, win), nullptr);
            if (!alive_chk) {
                if (mw.damage != XCB_NONE) { damage_to_win.erase(mw.damage); xcb_damage_destroy(conn, mw.damage); }
                if (mw.child_damage != XCB_NONE) { damage_to_win.erase(mw.child_damage); xcb_damage_destroy(conn, mw.child_damage); }
                if (mw.title_tex) { glDeleteTextures(1, &mw.title_tex); mw.title_tex = 0; }
                if (mw.icon_tex) { glDeleteTextures(1, &mw.icon_tex); mw.icon_tex = 0; }
                free(attr); free(geom); return;
            }
            free(alive_chk);
            mw.cached_layer = compute_window_layer(win, mw);
            bind_window_texture(mw); windows[win] = mw;
            bool is_dock = check_wm_tree_prop(win, atom_win_type, {atom_dock});
            if (is_dock && cur_arrow) XDefineCursor(dpy, win, cur_arrow);
            bool is_bg_win = !is_dock && (get_window_role(win) == "thunarcpp-desktop" || check_wm_tree_prop(win, atom_win_type, {atom_desktop}) ||
                             (!mw.is_fullscreen && mw.x <= 0 && mw.y <= 0 && mw.width >= screen->width_in_pixels && mw.height >= screen->height_in_pixels));
            if (is_bg_win) {
                stacking_order.insert(stacking_order.begin(), win);
                // Allow desktop window to handle its own Ctrl+Scroll zoom and wheel events
            } else {
                stacking_order.push_back(win);

            }
            if (mw.client_id != XCB_NONE) client_to_frame[mw.client_id] = win;
            sync_client_click_grab();
            enforce_stacking_layers();
            struts_dirty = true; blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 1); free(attr); free(geom);
        }

        void remove_window(xcb_window_t win) {
            if (last_cur_win == win) { last_cur_win = XCB_NONE; last_cur = 0; }
            if (win_menu.active && win_menu.target == win) close_win_menu();
            if (unredirected_win == win) unredirected_win = XCB_NONE;
            if (drag_win == win && drag_mode != DRAG_NONE) {
                xcb_ungrab_pointer(conn, XCB_CURRENT_TIME);
                drag_mode = DRAG_NONE; drag_win = XCB_NONE; snap_preview = 0;
            }
            if (!windows.count(win)) return;
            if (windows[win].damage != XCB_NONE) { damage_to_win.erase(windows[win].damage); xcb_damage_destroy(conn, windows[win].damage); }
            if (windows[win].child_damage != XCB_NONE) { damage_to_win.erase(windows[win].child_damage); xcb_damage_destroy(conn, windows[win].child_damage); }
            if (windows[win].decor_win != XCB_NONE) { xcb_destroy_window(conn, windows[win].decor_win); windows[win].decor_win = XCB_NONE; }
            if (windows[win].client_id != XCB_NONE) client_to_frame.erase(windows[win].client_id);
            if (windows[win].title_tex) { glDeleteTextures(1, &windows[win].title_tex); windows[win].title_tex = 0; }
            if (windows[win].icon_tex) { glDeleteTextures(1, &windows[win].icon_tex); windows[win].icon_tex = 0; }
            bool was_special = windows[win].is_special_type;
            bool was_fs = is_effective_fullscreen(windows[win]);
            release_window_texture(windows[win]); windows.erase(win);
            if (was_special) struts_dirty = true;
            if (was_fs) {
                restore_preferred_randr_modes();
                auto* rg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, screen->root), nullptr);
                if (rg && rg->width > 0 && rg->height > 0) handle_screen_resize(rg->width, rg->height);
                free(rg);
                XUngrabKeyboard(dpy, CurrentTime);
                XUngrabPointer(dpy, CurrentTime);
                xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, screen->root, XCB_CURRENT_TIME);
            }
            stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), win), stacking_order.end());
            wm_update_client_list();
            redraw_frames = 2;
            if (active_client == win) {
                active_client = XCB_NONE;
                xcb_window_t next_f = XCB_NONE;
                for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it)
                    if (windows.count(*it) && !windows[*it].no_decor && !windows[*it].minimized_hidden && !windows[*it].closing) { next_f = *it; break; }
                if (next_f != XCB_NONE) focus_window(next_f);
                else xcb_delete_property(conn, screen->root, atom_active_win);
            }
            blur_dirty = true; decor_dirty = true;
        }
        void draw_window_pass(ManagedWindow& mw, bool with_blur, float ox = -99999.0f, float oy = -99999.0f, float osc = -1.0f, int force_focus = -1) {
            bool eff_no_decor = mw.no_decor;
            float eff_h = mw.shaded ? titlebar_h() : mw.cur_h;
            float pad = (eff_no_decor || mw.is_maximized || mw.has_csd) ? 0.0f : cfg.shadow_size, tw = mw.cur_w + pad * 2.0f, th = eff_h + pad * 2.0f;
            glUniform4f(u_win_rect, (ox > -90000.0f) ? ox : (mw.cur_x - pad), (oy > -90000.0f) ? oy : (mw.cur_y - pad), tw, th);
            glUniform1f(u_title_h, mw.no_decor ? 0.0f : titlebar_h());
            glUniform1i(u_hover_btn, mw.hover_btn);
            glUniform1i(u_has_title, (!mw.no_decor && mw.title_tex != 0) ? 1 : 0);
            glUniform1i(u_has_icon, (!mw.no_decor && mw.icon_tex != 0) ? 1 : 0);
            if (!mw.no_decor) {
                if (mw.icon_tex) { glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, mw.icon_tex); }
                if (mw.title_tex) { glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, mw.title_tex); }
            }
            glUniform2f(u_win_size, tw, th); glUniform1f(u_scale, (osc > 0.0f) ? osc : (mw.no_decor ? 1.0f : mw.scale));
            float rad = mw.is_maximized ? 0.0f : ((mw.rule_radius >= 0.0f) ? mw.rule_radius : cfg.corner_radius);
            bool use_b = (mw.rule_blur >= 0) ? (mw.rule_blur == 1) : (with_blur && (mw.rule_opacity < 0.99f));
            float cube_ang = (!mw.is_special_type && !mw.sticky && cfg.desktop_cube) ? (ws_slide_offset / std::max(1.0f, (float)screen->width_in_pixels)) * 1.15f : 0.0f;
            if (u_cube_angle >= 0) glUniform1f(u_cube_angle, cube_ang);
            MonitorRect mon = get_window_monitor(mw);
            glUniform1f(u_opacity, mw.opacity * mw.rule_opacity); glUniform1f(u_radius, rad);
            glUniform1f(u_shadow_size, pad); glUniform1f(u_dim_amount, mw.dim);
            glUniform1i(u_no_decor, eff_no_decor);
            glUniform1i(u_has_alpha, mw.has_alpha ? 1 : 0); glUniform1i(u_use_blur, use_b);
            bool is_foc = ((force_focus >= 0) ? force_focus : is_frame_focused(mw)) != 0;
            bool show_urg = (mw.urgent && !is_foc);
            glUniform1i(u_is_focused, (is_foc || show_urg) ? 1 : 0);
            glUniform1f(u_border_width, show_urg ? std::max(2.2f, cfg.active_border_width) : cfg.active_border_width);
            if (show_urg) glUniform3f(u_border_color, 0.98f, 0.68f, 0.14f);
            else glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
            glUniform2f(u_wobble, mw.is_special_type ? 0.0f : mw.wobble_x, mw.is_special_type ? 0.0f : mw.wobble_y);
            glUniform1f(u_min_prog, cfg.fade_minimize ? 0.0f : mw.minimize_progress);
            float tx = (mw.icon_x >= 0.0f) ? mw.icon_x : (mon.x + mon.w * 0.5f);
            float ty = (mw.icon_y >= 0.0f) ? mw.icon_y : (float)(mon.y + mon.h);
            glUniform2f(u_dock_target, tx, ty);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, mw.texture);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, blur_tex[0]);
            bool needs_grid = (!mw.is_special_type && (std::abs(mw.wobble_x) > 0.05f || std::abs(mw.wobble_y) > 0.05f || (!cfg.fade_minimize && mw.minimize_progress > 0.001f)));
            glBindVertexArray(needs_grid ? mesh_vao : quad_vao);
            glDrawArrays(GL_TRIANGLES, 0, needs_grid ? mesh_vertex_count : 6);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, 0);
        }

        void flush_frame_drawn_events() {
            int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            int64_t r_us = (int64_t)(1000000.0f / std::max(60.0f, max_refresh_hz));
            for (auto& kv : windows) {
                ManagedWindow& mw = kv.second;
                if (!mw.needs_frame_drawn || !mw.ext_sync_counter) continue;
                mw.needs_frame_drawn = false;
                uint32_t lo = (uint32_t)(mw.pending_frame_num & 0xFFFFFFFFULL), hi = (uint32_t)(mw.pending_frame_num >> 32);
                xcb_client_message_event_t fd{}; fd.response_type = XCB_CLIENT_MESSAGE; fd.format = 32; fd.window = mw.id; fd.type = atom_frame_drawn;
                fd.data.data32[0] = lo; fd.data.data32[1] = hi; fd.data.data32[2] = (uint32_t)(now_us & 0xFFFFFFFFULL); fd.data.data32[3] = (uint32_t)((uint64_t)now_us >> 32);
                xcb_send_event(conn, 0, mw.id, XCB_EVENT_MASK_NO_EVENT, (const char*)&fd);
                xcb_client_message_event_t ft{}; ft.response_type = XCB_CLIENT_MESSAGE; ft.format = 32; ft.window = mw.id; ft.type = atom_frame_timings;
                ft.data.data32[0] = lo; ft.data.data32[1] = hi; ft.data.data32[3] = (uint32_t)r_us; ft.data.data32[4] = (uint32_t)(r_us / 2);
                xcb_send_event(conn, 0, mw.id, XCB_EVENT_MASK_NO_EVENT, (const char*)&ft);
            }
        }

        void render() {
            auto now = std::chrono::steady_clock::now();
            if (last_frame.time_since_epoch().count() == 0) last_frame = now;
            float dt = was_idle ? 1.0f : std::clamp(std::chrono::duration<float>(now - last_frame).count() * 60.0f, 0.25f, 2.0f);
            was_idle = false;
            last_frame = now;
            int sw = std::max(4, (int)screen->width_in_pixels), sh = std::max(4, (int)screen->height_in_pixels);
            std::vector<xcb_window_t> to_delete;
            std::vector<xcb_window_t> overview_ids;
            last_overview_slots.clear();
            bool needs_blur = false;

            for (xcb_window_t id : stacking_order) {
                if (!windows.count(id)) continue;
                ManagedWindow& mw = windows[id];
                bool is_ov_win = !mw.override_redirect && !mw.is_special_type;
                if (is_ov_win && !mw.closing && !mw.minimizing && !mw.minimized_hidden) overview_ids.push_back(id);
                if (!mw.minimized_hidden && (mw.workspace == current_workspace || mw.sticky) && (mw.rule_opacity < 0.99f || mw.rule_blur == 1)) needs_blur = true;

                float prev_cx = mw.cur_x, prev_cy = mw.cur_y, prev_cw = mw.cur_w, prev_ch = mw.cur_h;
                if (drag_mode == DRAG_MOVE && drag_win == id) {
                    float kstep = 1.0f - std::exp(-0.55f * dt);
                    mw.cur_x = (std::abs(mw.x - mw.cur_x) < 0.1f) ? (float)mw.x : mw.cur_x + (mw.x - mw.cur_x) * kstep;
                    mw.cur_y = (std::abs(mw.y - mw.cur_y) < 0.1f) ? (float)mw.y : mw.cur_y + (mw.y - mw.cur_y) * kstep;
                    mw.cur_w = (float)mw.width; mw.cur_h = (float)mw.height;
                } else if (drag_mode != DRAG_NONE && drag_win == id) {
                    mw.cur_x = (float)mw.x; mw.cur_y = (float)mw.y;
                    mw.cur_w = (float)mw.width; mw.cur_h = (float)mw.height;

                } else {
                    float gstep = 1.0f - std::pow(0.62f, dt);
                    mw.cur_x = (std::abs(mw.x - mw.cur_x) < 0.35f) ? mw.x : mw.cur_x + (mw.x - mw.cur_x) * gstep;
                    mw.cur_y = (std::abs(mw.y - mw.cur_y) < 0.35f) ? mw.y : mw.cur_y + (mw.y - mw.cur_y) * gstep;
                    mw.cur_w = (std::abs(mw.width - mw.cur_w) < 0.35f) ? mw.width : mw.cur_w + (mw.width - mw.cur_w) * gstep;
                    mw.cur_h = (std::abs(mw.height - mw.cur_h) < 0.35f) ? mw.height : mw.cur_h + (mw.height - mw.cur_h) * gstep;
                }
                if (std::abs(mw.cur_x - prev_cx) > 0.01f || std::abs(mw.cur_y - prev_cy) > 0.01f ||
                    std::abs(mw.cur_w - prev_cw) > 0.01f || std::abs(mw.cur_h - prev_ch) > 0.01f ||
                    std::abs(mw.wobble_x) > 0.05f || std::abs(mw.wobble_y) > 0.05f || mw.closing || mw.minimizing) {
                    float pad = (mw.no_decor ? 0.0f : cfg.shadow_size) + 32.0f;
                    mark_dirty_rect(std::min(prev_cx, mw.cur_x) - pad, std::min(prev_cy, mw.cur_y) - pad,
                                   std::max(prev_cx + prev_cw, mw.cur_x + mw.cur_w) - std::min(prev_cx, mw.cur_x) + pad * 2.0f,
                                   std::max(prev_cy + prev_ch, mw.cur_y + mw.cur_h) - std::min(prev_cy, mw.cur_y) + pad * 2.0f);
                }
                float target_dim = (mw.is_special_type || mw.is_fullscreen || mw.no_decor || is_frame_focused(mw) || expose_progress > 0.01f) ? 0.0f : cfg.inactive_dim;
                float step = 1.0f - std::pow(0.78f, dt);
                mw.dim = (std::abs(target_dim - mw.dim) < 0.005f) ? target_dim : mw.dim + (target_dim - mw.dim) * step;

                if (mw.minimized_hidden) continue;
                float min_speed = cfg.fade_minimize ? (cfg.fade_speed * 1.1f) : cfg.magic_lamp_speed;
                if (mw.minimizing) {
                    mw.minimize_progress += min_speed * dt;
                    float t = std::min(1.0f, mw.minimize_progress);
                    float lamp_fade = (t <= 0.78f) ? 1.0f : std::max(0.0f, 1.0f - (t - 0.78f) / 0.22f);
                    mw.opacity = cfg.fade_minimize ? (1.0f - t) : lamp_fade;
                    mw.scale = cfg.fade_minimize ? (1.0f - 0.05f * t) : 1.0f;
                    if (mw.minimize_progress >= 1.0f) {
                        mw.minimize_progress = 1.0f; mw.minimizing = false; mw.minimized_hidden = true;
                        mw.opacity = 0.0f; mw.scale = 1.0f;
                        release_window_texture(mw); continue;
                    }
                } else if (!mw.closing) {
                    if (mw.minimize_progress > 0.001f) {
                        mw.minimize_progress = std::max(0.0f, mw.minimize_progress - min_speed * dt);
                        float t = mw.minimize_progress;
                        float lamp_fade = (t <= 0.78f) ? 1.0f : std::max(0.0f, 1.0f - (t - 0.78f) / 0.22f);
                        mw.opacity = cfg.fade_minimize ? (1.0f - t) : lamp_fade;
                        mw.scale = cfg.fade_minimize ? (1.0f - 0.05f * t) : 1.0f;
                        if (mw.minimize_progress <= 0.001f) { mw.minimize_progress = 0.0f; mw.opacity = 1.0f; mw.scale = 1.0f; }
                    } else {
                        bool is_moving = (drag_mode == DRAG_MOVE && drag_win == id);
                        float target_op = is_moving ? 0.86f : 1.0f;
                        float target_sc = is_moving ? 1.008f : 1.0f;
                        float fstep = 1.0f - std::pow(1.0f - std::max(cfg.fade_speed, 0.22f), dt);
                        mw.opacity = (std::abs(target_op - mw.opacity) < 0.002f) ? target_op : mw.opacity + (target_op - mw.opacity) * fstep;
                        mw.scale = (std::abs(target_sc - mw.scale) < 0.001f) ? target_sc : mw.scale + (target_sc - mw.scale) * fstep;
                    }
                } else {
                    mw.opacity -= cfg.fade_speed * 1.25f * dt;
                    if (!mw.is_special_type) mw.scale = std::max(0.955f, mw.scale - 0.008f * dt);
                    if (mw.opacity <= 0.01f) { to_delete.push_back(id); continue; }
                }
                float damp = std::pow(0.74f, dt);
                mw.vel_x = (mw.vel_x - mw.wobble_x * 0.26f * dt) * damp;
                mw.vel_y = (mw.vel_y - mw.wobble_y * 0.26f * dt) * damp;
                mw.wobble_x += mw.vel_x * dt; mw.wobble_y += mw.vel_y * dt;
                if (std::abs(mw.wobble_x) < 0.02f && std::abs(mw.vel_x) < 0.02f) { mw.wobble_x = 0.0f; mw.vel_x = 0.0f; }
                if (std::abs(mw.wobble_y) < 0.02f && std::abs(mw.vel_y) < 0.02f) { mw.wobble_y = 0.0f; mw.vel_y = 0.0f; }
                if ((mw.has_alpha || mw.rule_opacity < 0.99f) && (std::abs(mw.wobble_x) > 0.1f || std::abs(mw.wobble_y) > 0.1f || mw.closing || mw.minimizing)) { blur_dirty = true; decor_dirty = true; }
            }

            if (needs_blur && blur_dirty && (drag_mode == DRAG_NONE || (++drag_blur_skip & 3) == 0)) { blur_dirty = false;
                glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo); glViewport(0, 0, sw, sh); draw_wallpaper();
                glUseProgram(shader_prog); glBindVertexArray(quad_vao);
                glUniform2f(u_screen_size, (float)sw, (float)sh);
                for (xcb_window_t id : stacking_order) if (windows.count(id) && windows[id].texture && !windows[id].minimized_hidden && !windows[id].closing && !windows[id].minimizing) draw_window_pass(windows[id], false);
                run_kawase_blur();
            }

            glBindFramebuffer(GL_FRAMEBUFFER, 0); glViewport(0, 0, sw, sh); draw_wallpaper();
            glUseProgram(shader_prog); glBindVertexArray(quad_vao);
            glUniform2f(u_screen_size, (float)sw, (float)sh);
            glUniform1f(u_dpi_scale, cfg.dpi_scale);
            glUniform1i(u_dark_theme, cfg.dark_theme ? 1 : 0);
            glUniform1i(u_osd_mode, 0);
            glUniform1i(u_hide_btns, 0);
            float target_expo = expose_overview ? 1.0f : 0.0f;
            expose_progress = (std::abs(target_expo - expose_progress) < 0.005f) ? target_expo : expose_progress + (target_expo - expose_progress) * (1.0f - std::pow(0.75f, dt));
            if (expose_progress > 0.001f && !overview_ids.empty()) {
                for (size_t m = 0; m < monitors.size(); ++m) {
                    std::vector<xcb_window_t> m_ids;
                    for (xcb_window_t id : overview_ids) {
                        MonitorRect wm = get_window_monitor(windows[id]);
                        if (wm.x == monitors[m].x && wm.y == monitors[m].y) m_ids.push_back(id);
                    }
                    if (m_ids.empty()) continue;
                    int cols = std::ceil(std::sqrt((float)m_ids.size())), rows = std::ceil((float)m_ids.size() / cols);
                    float cw = (float)monitors[m].w / cols, ch = (float)monitors[m].h / rows;
                    for (size_t i = 0; i < m_ids.size(); ++i) {
                        ManagedWindow& mw = windows[m_ids[i]];
                        float base_sc = std::min((cw * 0.8f) / mw.width, (ch * 0.8f) / mw.height);
                        float vis_w = mw.width * base_sc, vis_h = mw.height * base_sc;
                        float vis_x = monitors[m].x + (i % cols) * cw + (cw - vis_w) * 0.5f;
                        float vis_y = monitors[m].y + (i / cols) * ch + (ch - vis_h) * 0.5f;
                        bool hovered = (hover_x >= vis_x && hover_x <= vis_x + vis_w && hover_y >= vis_y && hover_y <= vis_y + vis_h);
                        mw.hover_scale += ((hovered ? 1.05f : 1.0f) - mw.hover_scale) * (1.0f - std::pow(0.75f, dt));
                        float pad = mw.no_decor ? 0.0f : cfg.shadow_size;
                        auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
                        float ox = lerp(mw.x - pad, monitors[m].x + (i % cols) * cw + (cw - mw.width) * 0.5f, expose_progress);
                        float oy = lerp(mw.y - pad, monitors[m].y + (i / cols) * ch + (ch - mw.height) * 0.5f, expose_progress);
                        last_overview_slots.push_back({m_ids[i], vis_x, vis_y, vis_w, vis_h});
                        draw_window_pass(mw, needs_blur, ox, oy, lerp(mw.scale, base_sc * mw.hover_scale, expose_progress), hovered ? 1 : 0);
                        if (mw.title_tex == 0) update_window_title(mw);
                        if (mw.title_tex != 0 && expose_progress > 0.25f) {
                            float bw = std::min(vis_w, 220.0f * cfg.dpi_scale), bh = 22.0f * cfg.dpi_scale;
                            float bx = vis_x + (vis_w - bw) * 0.5f, by = std::min((float)sh - bh - 6.0f, vis_y + vis_h + 6.0f);
                            glUniform4f(u_win_rect, bx, by, bw, bh);
                            glUniform2f(u_win_size, bw, bh);
                            glUniform1f(u_scale, 1.0f);
                            glUniform1f(u_opacity, expose_progress * (hovered ? 0.96f : 0.78f));
                            glUniform1f(u_radius, 7.0f);
                            glUniform1f(u_shadow_size, 0.0f);
                            glUniform1f(u_dim_amount, 0.0f);
                            glUniform1i(u_no_decor, 0);
                            glUniform1i(u_has_alpha, 0);
                            glUniform1i(u_use_blur, 0);
                            glUniform1i(u_is_focused, hovered ? 1 : 0);
                            glUniform1f(u_border_width, hovered ? 1.5f : 0.8f);
                            glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                            glUniform2f(u_wobble, 0.0f, 0.0f);
                            glUniform1f(u_min_prog, 0.0f);
                            glUniform1f(u_title_h, bh);
                            glUniform1i(u_hover_btn, 0);
                            glUniform1i(u_has_title, 1);
                            glUniform1i(u_osd_mode, 0);
                            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, mw.title_tex);
                            glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                        }
                    }
                }
            } else {
                if (std::abs(ws_slide_offset) > 0.5f) {
                    ws_slide_offset *= std::pow(0.68f, dt);
                    if (std::abs(ws_slide_offset) <= 0.5f) ws_slide_offset = 0.0f;
                }
                xcb_window_t tab_peek = (alt_tab_active && !alt_tab_list.empty()) ? alt_tab_list[std::min(alt_tab_idx, alt_tab_list.size() - 1)] : XCB_NONE;
                for (xcb_window_t id : stacking_order) {
                    if (!windows.count(id)) continue;
                    if (!windows[id].texture || windows[id].minimized_hidden) continue;
                    windows[id].hover_scale = 1.0f;
                    float saved_op = windows[id].opacity;
                    if (tab_peek != XCB_NONE && !windows[id].is_special_type && id != tab_peek) windows[id].opacity *= 0.35f;
                    if (!windows[id].is_special_type && !windows[id].sticky && std::abs(ws_slide_offset) > 0.5f) {
                        float pad = windows[id].no_decor ? 0.0f : cfg.shadow_size;
                        draw_window_pass(windows[id], needs_blur, windows[id].cur_x - pad + ws_slide_offset);
                    } else {
                        draw_window_pass(windows[id], needs_blur);
                    }
                    windows[id].opacity = saved_op;
                }
                if (tab_peek != XCB_NONE && windows.count(tab_peek) && windows[tab_peek].texture && !windows[tab_peek].minimized_hidden) {
                    draw_window_pass(windows[tab_peek], needs_blur, -99999.0f, -99999.0f, -1.0f, 1);
                }
            }
            if (drag_mode == DRAG_MOVE && snap_preview != 0 && windows.count(drag_win)) {
                MonitorRect m = get_window_monitor(windows[drag_win], true);
                bool right = (snap_preview == 2 || snap_preview == 6 || snap_preview == 7);
                bool q_top = (snap_preview == 4 || snap_preview == 6);
                bool q_bot = (snap_preview == 5 || snap_preview == 7);
                float gx = right ? (m.x + m.w * 0.5f + 6.0f) : (m.x + 6.0f);
                float gy = q_bot ? (m.y + m.h * 0.5f + 6.0f) : (m.y + 6.0f);
                float gw = (snap_preview == 3) ? (m.w - 12.0f) : (m.w * 0.5f - 12.0f);
                float gh = (q_top || q_bot) ? (m.h * 0.5f - 12.0f) : (m.h - 12.0f);
                glUniform4f(u_win_rect, gx, gy, gw, gh);
                glUniform2f(u_win_size, gw, gh);
                glUniform1f(u_scale, 1.0f);
                glUniform1f(u_opacity, 0.22f);
                glUniform1f(u_radius, cfg.corner_radius);
                glUniform1f(u_shadow_size, 0.0f);
                glUniform1f(u_dim_amount, 0.0f);
                glUniform1i(u_no_decor, 0);
                glUniform1i(u_has_alpha, 0);
                glUniform1i(u_use_blur, 0);
                glUniform1i(u_is_focused, 1);
                glUniform1f(u_border_width, 2.5f);
                glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                glUniform2f(u_wobble, 0.0f, 0.0f);
                glUniform1f(u_min_prog, 0.0f);
                glUniform1f(u_title_h, gh);
                glUniform1i(u_hover_btn, 0);
                glUniform1i(u_has_title, 0);
                glUniform1i(u_osd_mode, 0);
                glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
            }
            if (alt_tab_active && !alt_tab_list.empty()) {
                alt_tab_smooth_idx += ((float)alt_tab_idx - alt_tab_smooth_idx) * (1.0f - std::pow(0.65f, dt));
                if (std::abs((float)alt_tab_idx - alt_tab_smooth_idx) < 0.01f) alt_tab_smooth_idx = (float)alt_tab_idx;
                int n = (int)alt_tab_list.size();
                float card_w = std::min(240.0f * cfg.dpi_scale, (sw * 0.82f) / std::max(1, n)), card_h = 160.0f * cfg.dpi_scale;
                float total_w = n * card_w + (n - 1) * 16.0f;
                float sx = (sw - total_w) * 0.5f, sy = (sh - card_h) * 0.5f;
                glUniform4f(u_win_rect, sx - 18.0f, sy - 16.0f, total_w + 36.0f, card_h + 56.0f);
                glUniform2f(u_win_size, total_w + 36.0f, card_h + 56.0f);
                glUniform1f(u_scale, 1.0f); glUniform1f(u_opacity, 0.90f); glUniform1f(u_radius, 12.0f);
                glUniform1f(u_shadow_size, 14.0f); glUniform1f(u_dim_amount, 0.0f);
                glUniform1i(u_no_decor, 0); glUniform1i(u_has_alpha, 0); glUniform1i(u_use_blur, 0);
                glUniform1i(u_is_focused, 1); glUniform1f(u_border_width, 1.5f);
                glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                glUniform2f(u_wobble, 0.0f, 0.0f); glUniform1f(u_min_prog, 0.0f);
                glUniform1f(u_title_h, card_h + 56.0f); glUniform1i(u_hover_btn, 0);
                glUniform1i(u_has_title, 0); glUniform1i(u_has_icon, 0); glUniform1i(u_osd_mode, 0);
                glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                for (int i = 0; i < n; ++i) {
                    xcb_window_t wid = alt_tab_list[i];
                    if (!windows.count(wid)) continue;
                    ManagedWindow& mw = windows[wid];
                    if (!mw.texture && !is_effective_fullscreen(mw)) bind_window_texture(mw);
                    if (!mw.texture) {
                        float cx = sx + i * (card_w + 16.0f);
                        glUniform4f(u_win_rect, cx, sy, card_w, card_h);
                        glUniform2f(u_win_size, card_w, card_h);
                        glUniform1f(u_scale, 1.0f); glUniform1f(u_opacity, 0.92f); glUniform1f(u_radius, 8.0f);
                        glUniform1f(u_shadow_size, 0.0f); glUniform1f(u_dim_amount, 0.0f);
                        glUniform1i(u_no_decor, 0); glUniform1i(u_has_alpha, 0); glUniform1i(u_use_blur, 0);
                        glUniform1i(u_is_focused, ((size_t)i == alt_tab_idx) ? 1 : 0);
                        glUniform1f(u_border_width, ((size_t)i == alt_tab_idx) ? 2.0f : 1.0f);
                        glUniform1f(u_title_h, card_h); glUniform1i(u_hide_btns, 1); glUniform1i(u_has_title, 0); glUniform1i(u_has_icon, 0);
                        glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                        glUniform1i(u_hide_btns, 0);
                        continue;
                    }
                    float cx = sx + i * (card_w + 16.0f);
                    float focus_w = std::max(0.0f, 1.0f - std::abs((float)i - alt_tab_smooth_idx));
                    float sc = std::min((card_w - 16.0f) / std::max(1.0f, (float)mw.width), (card_h - 16.0f) / std::max(1.0f, (float)mw.height));
                    float cpad = (mw.no_decor || mw.is_maximized || mw.has_csd) ? 0.0f : cfg.shadow_size;
                    draw_window_pass(mw, false, cx + (card_w - mw.width) * 0.5f - cpad, sy + (card_h - mw.height) * 0.5f - cpad, sc * (0.94f + 0.08f * focus_w), ((size_t)i == alt_tab_idx) ? 1 : 0);
                }
                xcb_window_t sel_w = alt_tab_list[std::min(alt_tab_idx, alt_tab_list.size() - 1)];
                if (windows.count(sel_w)) {
                    ManagedWindow& smw = windows[sel_w];
                    if (!smw.title_tex) update_window_title(smw);
                    float lw = std::min(total_w, 360.0f * cfg.dpi_scale), lh = 26.0f * cfg.dpi_scale;
                    glUniform4f(u_win_rect, (sw - lw) * 0.5f, sy + card_h + 8.0f, lw, lh);
                    glUniform2f(u_win_size, lw, lh); glUniform1f(u_scale, 1.0f); glUniform1f(u_opacity, 0.96f);
                    glUniform1f(u_radius, 7.0f); glUniform1f(u_shadow_size, 0.0f); glUniform1f(u_dim_amount, 0.0f);
                    glUniform1i(u_no_decor, 0); glUniform1i(u_has_alpha, 0); glUniform1i(u_use_blur, 0);
                    glUniform1i(u_is_focused, 1); glUniform1f(u_border_width, 1.2f);
                    glUniform1f(u_title_h, lh); glUniform1i(u_hide_btns, 1); glUniform1i(u_has_title, smw.title_tex != 0);
                    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, smw.title_tex);
                    glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                    glUniform1i(u_hide_btns, 0);
                }
            }
            if (ws_osd_alpha > 0.01f) {
                ws_osd_alpha = std::max(0.0f, ws_osd_alpha - cfg.osd_fade_speed * dt);
                float ease = ws_osd_alpha * ws_osd_alpha * (3.0f - 2.0f * ws_osd_alpha);
                if (!ws_osd_tex[0]) {
                    glGenTextures(4, ws_osd_tex);
                    for (int w = 0; w < 4; ++w) {
                        std::vector<uint8_t> buf(7 * 9, 0);
                        char ch = (char)('1' + w);
                        for (int r = 0; r < 7; ++r) {
                            uint8_t bits = glyph_row(ch, r);
                            for (int c = 0; c < 5; ++c)
                                if (bits & (1 << (4 - c))) buf[(r + 1) * 7 + (c + 1)] = 255;
                        }
                        glBindTexture(GL_TEXTURE_2D, ws_osd_tex[w]);
                        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 7, 9, 0, GL_RED, GL_UNSIGNED_BYTE, buf.data());
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
                    }
                }
                float pill_w = 42.0f * cfg.dpi_scale, pill_h = 34.0f * cfg.dpi_scale, gap = 8.0f * cfg.dpi_scale;
                float total_w = NUM_WORKSPACES * pill_w + (NUM_WORKSPACES - 1) * gap;
                float start_x = (sw - total_w) * 0.5f, by = 28.0f * cfg.dpi_scale;
                glUniform1f(u_scale, 1.0f);
                glUniform1f(u_radius, 9.0f);
                glUniform1f(u_shadow_size, 0.0f);
                glUniform1f(u_dim_amount, 0.0f);
                glUniform1i(u_no_decor, 0);
                glUniform1i(u_has_alpha, 0);
                glUniform1i(u_use_blur, 0);
                glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                glUniform2f(u_wobble, 0.0f, 0.0f);
                glUniform1f(u_min_prog, 0.0f);
                glUniform1f(u_title_h, pill_h);
                glUniform1i(u_hover_btn, 0);
                glUniform1i(u_hide_btns, 1);
                glUniform1i(u_has_title, 1);
                glUniform1i(u_osd_mode, 1);
                glActiveTexture(GL_TEXTURE2);
                for (int w = 0; w < NUM_WORKSPACES; ++w) {
                    bool active = (w == current_workspace);
                    float px = start_x + w * (pill_w + gap);
                    glBindTexture(GL_TEXTURE_2D, ws_osd_tex[w]);
                    glUniform4f(u_win_rect, px, by, pill_w, pill_h);
                    glUniform2f(u_win_size, pill_w, pill_h);
                    glUniform1f(u_opacity, ease * (active ? 0.96f : 0.65f));
                    glUniform1i(u_is_focused, active ? 1 : 0);
                    glUniform1f(u_border_width, active ? 2.0f : 1.0f);
                    glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                }
                glUniform1i(u_osd_mode, 0);
            }
            if (win_menu.active) {
                init_menu_textures();
                float mh = win_menu.item_h * 11.0f;
                glUniform1f(u_scale, 1.0f);
                glUniform1f(u_radius, 8.0f);
                glUniform1f(u_shadow_size, 12.0f);
                glUniform1f(u_dim_amount, 0.0f);
                glUniform1i(u_no_decor, 0);
                glUniform1i(u_has_alpha, 0);
                glUniform1i(u_use_blur, 0);
                glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                glUniform2f(u_wobble, 0.0f, 0.0f);
                glUniform1f(u_min_prog, 0.0f);
                glUniform1i(u_hover_btn, 0);
                glUniform1i(u_osd_mode, 0);
                glUniform1i(u_hide_btns, 1);
                // Menu backdrop card
                glUniform4f(u_win_rect, win_menu.x - 12.0f, win_menu.y - 12.0f, win_menu.w + 24.0f, mh + 24.0f);
                glUniform2f(u_win_size, win_menu.w + 24.0f, mh + 24.0f);
                glUniform1f(u_title_h, mh);
                glUniform1f(u_opacity, 0.96f);
                glUniform1i(u_is_focused, 1);
                glUniform1f(u_border_width, 1.5f);
                glUniform1i(u_has_title, 0);
                glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                // Menu rows
                glUniform1f(u_shadow_size, 0.0f);
                glUniform1f(u_radius, 5.0f);
                glUniform1f(u_title_h, win_menu.item_h);
                glUniform1i(u_has_title, 1);
                glActiveTexture(GL_TEXTURE2);
                for (int i = 0; i < 11; ++i) {
                    bool hov = (win_menu.hover_idx == i);
                    float iy = win_menu.y + i * win_menu.item_h;
                    glBindTexture(GL_TEXTURE_2D, win_menu.tex[i]);
                    glUniform4f(u_win_rect, win_menu.x + 3.0f, iy + 1.0f, win_menu.w - 6.0f, win_menu.item_h - 2.0f);
                    glUniform2f(u_win_size, win_menu.w - 6.0f, win_menu.item_h - 2.0f);
                    glUniform3f(u_border_color, (hov && i == 10) ? 0.88f : cfg.border_r, (hov && i == 10) ? 0.22f : cfg.border_g, (hov && i == 10) ? 0.24f : cfg.border_b);
                    glUniform1f(u_opacity, hov ? 0.95f : 0.88f);
                    glUniform1i(u_is_focused, hov ? 1 : 0);
                    glUniform1f(u_border_width, hov ? 1.2f : 0.0f);
                    glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                }
            }
            if (fx_dlg.active) {
                float rh = 32.0f * cfg.dpi_scale;
                glUniform1f(u_scale, 1.0f); glUniform1f(u_radius, 10.0f); glUniform1f(u_shadow_size, 16.0f);
                glUniform1f(u_dim_amount, 0.0f); glUniform1i(u_no_decor, 0); glUniform1i(u_has_alpha, 0);
                glUniform1i(u_use_blur, 0); glUniform3f(u_border_color, cfg.border_r, cfg.border_g, cfg.border_b);
                glUniform2f(u_wobble, 0.0f, 0.0f); glUniform1f(u_min_prog, 0.0f);
                glUniform1i(u_hover_btn, 0); glUniform1i(u_osd_mode, 0); glUniform1i(u_hide_btns, 1);
                glUniform4f(u_win_rect, fx_dlg.x - 16.0f, fx_dlg.y - 16.0f, fx_dlg.w + 32.0f, fx_dlg.h + 32.0f);
                glUniform2f(u_win_size, fx_dlg.w + 32.0f, fx_dlg.h + 32.0f);
                glUniform1f(u_title_h, rh + 4.0f); glUniform1f(u_opacity, 0.98f);
                glUniform1i(u_is_focused, 1); glUniform1f(u_border_width, 1.6f); glUniform1i(u_has_title, 1);
                glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, fx_dlg.tex[0]);
                glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                glUniform1f(u_shadow_size, 0.0f); glUniform1f(u_radius, 6.0f); glUniform1f(u_title_h, rh);
                for (int r = 1; r <= 6; ++r) {
                    bool hov = (fx_dlg.hover_row == r);
                    float ry = fx_dlg.y + 8.0f + r * (rh + 4.0f);
                    float rw = (r == 6) ? (96.0f * cfg.dpi_scale) : (fx_dlg.w - 24.0f);
                    float rx = (r == 6) ? (fx_dlg.x + fx_dlg.w - rw - 12.0f) : (fx_dlg.x + 12.0f);
                    glBindTexture(GL_TEXTURE_2D, fx_dlg.tex[r]);
                    glUniform4f(u_win_rect, rx, ry, rw, rh); glUniform2f(u_win_size, rw, rh);
                    glUniform1f(u_opacity, hov ? 0.96f : 0.85f); glUniform1i(u_is_focused, hov ? 1 : 0);
                    glUniform1f(u_border_width, hov ? 1.4f : 0.8f);
                    glBindVertexArray(quad_vao); glDrawArrays(GL_TRIANGLES, 0, 6);
                }
            }
            if (decor_dirty) {
                decor_dirty = false;
                for (auto& kv : windows) sync_decor_input_window(kv.second);
            }
            for (xcb_window_t id : to_delete) remove_window(id);
            update_fullscreen_unredirect();
            if (unredirected_win != XCB_NONE) { glFlush(); flush_frame_drawn_events(); xcb_flush(conn); XFlush(dpy); return; }
            if (cfg.vsync && glXGetVideoSyncSGI && glXWaitVideoSyncSGI && !is_software_gl) {
                unsigned int vblank_cnt = 0;
                if (glXGetVideoSyncSGI(&vblank_cnt) == 0) glXWaitVideoSyncSGI(1, 0, &vblank_cnt);
            }
            if (redraw_frames > 0 || expose_progress > 0.001f || alt_tab_active || ws_osd_alpha > 0.01f || win_menu.active || fx_dlg.active || snap_preview != 0) full_redraw = true;
            if (glXCopySubBufferMESA) {
                if (full_redraw || dirty_x1 <= dirty_x0 || dirty_y1 <= dirty_y0) {
                    glXCopySubBufferMESA(dpy, glx_overlay_win, 0, 0, sw, sh);
                } else {
                    int bw = dirty_x1 - dirty_x0, bh = dirty_y1 - dirty_y0;
                    glXCopySubBufferMESA(dpy, glx_overlay_win, dirty_x0, sh - dirty_y1, bw, bh);
                }
            } else glXSwapBuffers(dpy, glx_overlay_win);
            full_redraw = false; dirty_x0 = dirty_y0 = dirty_x1 = dirty_y1 = 0;
            flush_frame_drawn_events();
            xcb_flush(conn); XFlush(dpy);
        }
        void run() {
            while (g_running && !xcb_connection_has_error(conn)) {
                check_config_reload(); xcb_generic_event_t* event; bool pending_drag_sync = false;
                while ((event = xcb_poll_for_event(conn)) || (event = xcb_poll_for_queued_event(conn))) {
                    uint8_t type = event->response_type & ~0x80;
                    if (damage_event_base && type == damage_event_base + XCB_DAMAGE_NOTIFY) {
                        auto* e = reinterpret_cast<xcb_damage_notify_event_t*>(event);
                        if (damage_to_win.count(e->damage)) {
                            xcb_window_t wid = damage_to_win[e->damage];
                            if (wid == overlay_win || wid == gl_child_win || wid == unredirected_win) {
                                xcb_damage_subtract(conn, e->damage, XCB_NONE, XCB_NONE);
                                free(event); continue;
                            }
                            if (windows.count(wid) && !windows[wid].minimized_hidden && !windows[wid].minimizing && !windows[wid].closing) {
                                bool covered = false;
                                for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
                                    if (*it == wid) break;
                                    if (windows.count(*it) && windows[*it].is_fullscreen && !windows[*it].minimized_hidden && windows[*it].workspace == current_workspace) { covered = true; break; }
                                }
                                xcb_damage_subtract(conn, e->damage, XCB_NONE, XCB_NONE);
                                if (windows[wid].ext_sync_counter) {
                                    windows[wid].needs_frame_drawn = true;
                                }
                                if (!windows[wid].texture) bind_window_texture(windows[wid]); else if (windows[wid].override_redirect) refresh_window_texture(windows[wid]);
                                if (!covered) {
                                    dirty_windows.push_back(wid);
                                    if (windows[wid].is_special_type) full_redraw = true;
                                    float pad = windows[wid].no_decor ? 0.0f : cfg.shadow_size;
                                    mark_dirty_rect(windows[wid].cur_x - pad, windows[wid].cur_y - pad, windows[wid].cur_w + pad * 2.0f, windows[wid].cur_h + pad * 2.0f);
                                    redraw_frames = std::max(redraw_frames, 1);
                                } else if (windows[wid].needs_frame_drawn) {
                                    redraw_frames = std::max(redraw_frames, 1);
                                }
                            }
                        }
                    } else if (randr_event_base && type == randr_event_base + RRScreenChangeNotify) {
                        auto* rg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, screen->root), nullptr);
                        if (rg && rg->width > 0 && rg->height > 0) {
                            XRRScreenChangeNotifyEvent xev{};
                            xev.type = randr_event_base + RRScreenChangeNotify;
                            xev.display = dpy; xev.window = screen->root; xev.root = screen->root;
                            xev.width = rg->width; xev.height = rg->height;
                            XRRUpdateConfiguration(reinterpret_cast<XEvent*>(&xev));
                            handle_screen_resize(rg->width, rg->height);
                        }
                        free(rg);
                    } else if (type == XCB_FOCUS_IN) {
                        auto* fe = reinterpret_cast<xcb_focus_in_event_t*>(event);
                        if (fe->mode == XCB_NOTIFY_MODE_NORMAL && windows.count(fe->event) && !windows[fe->event].is_special_type && active_client != fe->event) {
                            focus_window(fe->event);
                        }
                    } else if (type == XCB_LEAVE_NOTIFY) {
                        for (auto& kv : windows) {
                            if (kv.second.hover_btn != 0) { kv.second.hover_btn = 0; redraw_frames = std::max(redraw_frames, 1); }
                        }
                    } else if (type == XCB_ENTER_NOTIFY) {
                        auto* e = reinterpret_cast<xcb_enter_notify_event_t*>(event);
                        if (cfg.hot_corner && e->event == hot_corner_win) {
                            expose_overview = !expose_overview;
                            redraw_frames = 4;
                            set_overlay_passthrough(!expose_overview);
                        }
                    } else if (type == XCB_MOTION_NOTIFY && fx_dlg.active) {
                        auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                        float rh = 32.0f * cfg.dpi_scale; int nh = -1;
                        for (int r = 1; r <= 6; ++r) {
                            float ry = fx_dlg.y + 8.0f + r * (rh + 4.0f);
                            if (e->root_x >= fx_dlg.x + 12.0f && e->root_x <= fx_dlg.x + fx_dlg.w - 12.0f && e->root_y >= ry && e->root_y <= ry + rh) { nh = r; break; }
                        }
                        if (nh != fx_dlg.hover_row) { fx_dlg.hover_row = nh; redraw_frames = 2; }
                    } else if (type == XCB_MOTION_NOTIFY && win_menu.active) {
                        auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                        int nh = -1;
                        if (e->root_x >= win_menu.x && e->root_x <= win_menu.x + win_menu.w &&
                            e->root_y >= win_menu.y && e->root_y <= win_menu.y + win_menu.item_h * 11.0f) {
                            nh = std::clamp((int)((e->root_y - win_menu.y) / win_menu.item_h), 0, 10);
                        }
                        if (nh != win_menu.hover_idx) { win_menu.hover_idx = nh; redraw_frames = std::max(redraw_frames, 1); }
                    } else if (type == XCB_MOTION_NOTIFY && expose_overview) {
                        auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                        hover_x = e->root_x; hover_y = e->root_y;
                        redraw_frames = 12;
                    } else if (type == XCB_SELECTION_CLEAR) {
                        auto* se = reinterpret_cast<xcb_selection_clear_event_t*>(event);
                        if (se->selection == atom_wm_sn || se->selection == atom_cm_sn) {
                            std::cerr << "[OxygenKWM] SelectionClear received, handing over WM...\n";
                            g_running = 0;
                            free(event);
                            break;
                        }
                    } else if (type == XCB_KEY_RELEASE && alt_tab_active) {
                        auto* ke = reinterpret_cast<xcb_key_release_event_t*>(event);
                        bool is_alt_key = (ke->detail == cached_alt_l || ke->detail == cached_alt_r);
                        bool alt_still_held = ((ke->state & alt_mask) != 0) && !is_alt_key;
                        if (!alt_still_held) {
                            xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
                            alt_tab_active = false;
                            if (alt_tab_idx < alt_tab_list.size()) {
                                xcb_window_t target_w = alt_tab_list[alt_tab_idx];
                                bool hid_fs = false;
                                for (auto& kv : windows) {
                                    if (kv.first != target_w && is_effective_fullscreen(kv.second)) {
                                        wm_minimize_window(kv.second);
                                        hid_fs = true;
                                    }
                                }
                                if (hid_fs) {
                                    restore_preferred_randr_modes();
                                    auto* rg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, screen->root), nullptr);
                                    if (rg && rg->width > 0 && rg->height > 0) handle_screen_resize(rg->width, rg->height);
                                    free(rg);
                                }
                                focus_window(target_w);
                            }
                            alt_tab_list.clear(); redraw_frames = 2; xcb_flush(conn);
                        }
                    } else if (type == XCB_KEY_PRESS) {
                        auto* ke = reinterpret_cast<xcb_key_press_event_t*>(event);
                        if (fx_dlg.active) {
                            if (ke->detail == cached_esc) close_fx_dialog();
                            else if (ke->detail == cached_down) { fx_dlg.hover_row = (fx_dlg.hover_row < 1 || fx_dlg.hover_row >= 6) ? 1 : (fx_dlg.hover_row + 1); redraw_frames = 2; }
                            else if (ke->detail == cached_up) { fx_dlg.hover_row = (fx_dlg.hover_row <= 1) ? 6 : (fx_dlg.hover_row - 1); redraw_frames = 2; }
                            else if (ke->detail == cached_ret && fx_dlg.hover_row >= 1) {
                                int r = fx_dlg.hover_row;
                                if (r == 1) { cfg.wobble_strength = (cfg.wobble_strength > 0.01f) ? 0.0f : 0.28f; refresh_fx_textures(); redraw_frames = 2; }
                                else if (r == 2) { cfg.fade_minimize = (cfg.fade_minimize == 0) ? 1 : 0; refresh_fx_textures(); redraw_frames = 2; }
                                else if (r == 3) { cfg.ws_slide = cfg.ws_slide ? 0 : 1; refresh_fx_textures(); redraw_frames = 2; }
                                else if (r == 4) { cfg.window_glow = cfg.window_glow ? 0 : 1; cfg.active_border_width = cfg.window_glow ? 1.5f : 0.0f; refresh_fx_textures(); redraw_frames = 2; }
                                else if (r == 5) { cfg.inactive_dim = (cfg.inactive_dim > 0.01f) ? 0.0f : 0.12f; refresh_fx_textures(); redraw_frames = 2; }
                                else if (r == 6) close_fx_dialog();
                            }
                            free(event); continue;
                        }
                        if (win_menu.active) {
                            if (ke->detail == cached_esc) { close_win_menu(); }
                            else if (ke->detail == cached_down) { win_menu.hover_idx = (win_menu.hover_idx + 1) % 11; redraw_frames = 2; }
                            else if (ke->detail == cached_up) { win_menu.hover_idx = (win_menu.hover_idx + 10) % 11; redraw_frames = 2; }
                            else if (ke->detail == cached_ret && win_menu.hover_idx >= 0) { exec_win_menu(win_menu.hover_idx); }
                            else if (ke->detail == cached_n) { exec_win_menu(0); }
                            else if (ke->detail == cached_x || ke->detail == cached_m || ke->detail == cached_r) { exec_win_menu(1); }
                            else if (ke->detail == cached_s) { exec_win_menu(2); }
                            else if (ke->detail == cached_a) { exec_win_menu(3); }
                            else if (ke->detail == cached_f) { exec_win_menu(4); }
                            else if (ke->detail == cached_e) { exec_win_menu(9); }
                            else if (ke->detail == cached_c) { exec_win_menu(10); }
                            free(event); continue;
                        }
                        if (alt_tab_active && ke->detail == cached_esc) {
                            xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
                            alt_tab_active = false; alt_tab_list.clear(); redraw_frames = 2; xcb_flush(conn);
                            free(event); continue;
                        }
                        if (ke->detail == cached_tab && (ke->state & alt_mask)) {
                            if (expose_overview) { expose_overview = false; set_overlay_passthrough(true); }
                            if (ke->time - last_key_time > 80) { last_key_time = ke->time; wm_cycle_windows((ke->state & XCB_MOD_MASK_SHIFT) != 0); }
                        } else if (((ke->detail == cached_f && (ke->state & super_mask)) || (ke->detail == cached_ret && (ke->state & alt_mask) && !(ke->state & XCB_MOD_MASK_CONTROL))) && active_client != XCB_NONE && windows.count(active_client) && (ke->time - last_key_time > 180)) {
                            last_key_time = ke->time;
                            wm_toggle_fullscreen(windows[active_client], 2);
                        } else if (ke->detail == cached_d && (ke->state & super_mask) && (ke->time - last_key_time > 180)) {
                            last_key_time = ke->time;
                            bool any_visible = false;
                            for (xcb_window_t id : stacking_order)
                                if (windows.count(id) && !windows[id].is_special_type && !windows[id].minimized_hidden && !windows[id].minimizing && !windows[id].closing)
                                    { any_visible = true; break; }
                            if (any_visible) {
                                show_desktop_wins.clear();
                                for (xcb_window_t id : stacking_order)
                                    if (windows.count(id) && !windows[id].is_special_type && !windows[id].minimized_hidden && !windows[id].minimizing && !windows[id].closing)
                                        { show_desktop_wins.push_back(id); wm_minimize_window(windows[id]); }
                            } else {
                                for (xcb_window_t id : show_desktop_wins)
                                    if (windows.count(id)) focus_window(id);
                                show_desktop_wins.clear();
                            }
                        } else if ((ke->state & super_mask) && (ke->detail == cached_ws[0] || ke->detail == cached_ws[1] || ke->detail == cached_ws[2] || ke->detail == cached_ws[3])) {
                            int target = (ke->detail == cached_ws[0]) ? 0 : (ke->detail == cached_ws[1]) ? 1 : (ke->detail == cached_ws[2]) ? 2 : 3;
                            if (ke->state & XCB_MOD_MASK_SHIFT) {
                                if (active_client != XCB_NONE) move_window_to_workspace(active_client, target);
                            } else {
                                switch_workspace(target);
                            }
                        } else if ((ke->state & super_mask) && !(ke->state & XCB_MOD_MASK_SHIFT) && (ke->time - last_key_time > 200)) {
                            for (const auto& b : custom_binds) {
                                if (ke->detail == b.first) {
                                    last_key_time = ke->time;
                                    pid_t pid = fork();
                                    if (pid == 0) {
                                        std::signal(SIGCHLD, SIG_DFL);
                                        setsid();
                                        int xfd = ConnectionNumber(dpy);
                                        if (xfd >= 0) close(xfd);
                                        execlp("sh", "sh", "-c", b.second.c_str(), nullptr);
                                        _exit(1);
                                    }
                                    break;
                                }
                            }
                        } else if (ke->detail == cached_q && (ke->state & super_mask) && (ke->state & XCB_MOD_MASK_SHIFT)) {
                            g_running = 0;
                        } else if ((ke->detail == cached_f3 || ke->detail == cached_space) && (ke->state & alt_mask) && !(ke->state & XCB_MOD_MASK_CONTROL) && active_client != XCB_NONE && windows.count(active_client) && !windows[active_client].is_special_type) {
                            ManagedWindow& mw = windows[active_client];
                            open_win_menu(active_client, (float)mw.x + 12.0f, (float)mw.y + titlebar_h(), 0);
                        } else if (ke->detail == cached_f4 && (ke->state & alt_mask) && !(ke->state & XCB_MOD_MASK_CONTROL) && active_client != XCB_NONE && windows.count(active_client) && !windows[active_client].is_special_type) {
                            wm_close_window(active_client);
                        } else if ((ke->state & super_mask) && active_client != XCB_NONE && windows.count(active_client) && (ke->detail == cached_left || ke->detail == cached_right || ke->detail == cached_up || ke->detail == cached_down)) {
                            ManagedWindow& mw = windows[active_client];
                            bool shift_m = (ke->state & XCB_MOD_MASK_SHIFT) != 0;
                            bool ctrl_q = (ke->state & XCB_MOD_MASK_CONTROL) != 0;
                            if (shift_m && (ke->detail == cached_left || ke->detail == cached_right)) {
                                move_window_to_adjacent_monitor(mw, (ke->detail == cached_left) ? -1 : 1);
                            } else
                            if (!ctrl_q && ke->detail == cached_up) { if (!mw.is_maximized) wm_toggle_maximize(mw); }
                            else if (!ctrl_q && ke->detail == cached_down) { if (mw.is_maximized) wm_toggle_maximize(mw); else wm_minimize_window(mw); }
                            else {
                                MonitorRect mon = get_window_monitor(mw, true);
                                int th = mw.no_decor ? 0 : (int)titlebar_h();
                                if (mw.is_maximized) {
                                    mw.is_maximized = false;
                                    xcb_change_property(conn, XCB_PROP_MODE_REPLACE, mw.id, atom_wm_state, XCB_ATOM_ATOM, 32, 0, nullptr);
                                }
                                if (ctrl_q && (ke->detail == cached_up || ke->detail == cached_down)) {
                                    bool right_half = (mw.x >= mon.x + mon.w / 3);
                                    mw.x = right_half ? (mon.x + mon.w / 2) : mon.x;
                                    mw.y = (ke->detail == cached_up) ? mon.y : (mon.y + mon.h / 2);
                                    mw.width = mon.w / 2; mw.height = mon.h / 2;
                                } else {
                                    mw.x = (ke->detail == cached_left) ? mon.x : (mon.x + mon.w / 2);
                                    mw.y = ctrl_q ? (mon.y + mon.h / 2) : mon.y;
                                    mw.width = mon.w / 2; mw.height = ctrl_q ? (mon.h / 2) : mon.h;
                                }
                                uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                                xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
                                bind_window_texture(mw); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
                            }
                        } else if (ke->detail == cached_ret && (ke->state & super_mask) && (ke->time - last_key_time > 250)) {
                            last_key_time = ke->time;
                            pid_t pid = fork();
                            if (pid == 0) {
                                std::signal(SIGCHLD, SIG_DFL);
                                setsid();
                                int xfd = ConnectionNumber(dpy);
                                if (xfd >= 0) close(xfd);
                                std::string tcmd = cfg.terminal_cmd;
                                if (tcmd == "auto" || tcmd.empty()) {
                                    tcmd = "if command -v xfce4-terminal >/dev/null 2>&1; then "
                                           "case \"${XDG_CURRENT_DESKTOP:-}:${DESKTOP_SESSION:-}\" in "
                                           "*XFCE*|*xfce*) if [ -z \"$TPP_XSESSION\" ] && [ -n \"$DBUS_SESSION_BUS_ADDRESS\" ]; then exec xfce4-terminal; fi ;; "
                                           "esac; "
                                           "if xfce4-terminal --help 2>/dev/null | grep -q -- '--disable-server'; then exec xfce4-terminal --disable-server; "
                                           "else exec xfce4-terminal; fi; "
                                           "fi; for t in alacritty kitty konsole gnome-terminal ptyxis lxterminal xterm; do "
                                           "command -v \"$t\" >/dev/null 2>&1 && exec \"$t\"; done";
                                }
                                unsetenv("TPP_XSESSION");
                                execlp("sh", "sh", "-c", tcmd.c_str(), nullptr);
                                _exit(1);
                            }
                        } else if (!alt_tab_active && (ke->detail == cached_f9 || (expose_overview && ke->detail == cached_esc)) && (ke->time - last_key_time > 180)) {
                            last_key_time = ke->time; expose_overview = (expose_overview && ke->detail == cached_esc) ? false : !expose_overview;
                            redraw_frames = std::max(redraw_frames, 1); set_overlay_passthrough(!expose_overview);
                        }
                    } else if (type == XCB_BUTTON_RELEASE) {
                        if (drag_mode != DRAG_NONE) {
                            if (drag_mode == DRAG_MOVE && snap_preview != 0 && windows.count(drag_win)) {
                                ManagedWindow& mw = windows[drag_win];
                                MonitorRect mon = get_window_monitor(mw, true);
                                int th = mw.no_decor ? 0 : (int)titlebar_h();
                                if (snap_preview == 3) wm_toggle_maximize(mw);
                                else {
                                    bool right = (snap_preview == 2 || snap_preview == 6 || snap_preview == 7);
                                    bool q_top = (snap_preview == 4 || snap_preview == 6);
                                    bool q_bot = (snap_preview == 5 || snap_preview == 7);
                                    mw.saved_x = drag_orig_x; mw.saved_y = drag_orig_y; mw.saved_w = drag_orig_w; mw.saved_h = drag_orig_h;
                                    int sw_t = mon.w / 2, sh_t = (q_top || q_bot) ? (mon.h / 2) : mon.h;
                                    apply_size_hints(mw, sw_t, sh_t);
                                    mw.x = right ? (mon.x + mon.w - sw_t) : mon.x;
                                    mw.y = q_bot ? (mon.y + mon.h - sh_t) : mon.y;
                                    mw.width = (uint16_t)sw_t; mw.height = (uint16_t)sh_t;
                                    uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                                    xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
                                    bind_window_texture(mw);
                                }
                                snap_preview = 0; blur_dirty = true; decor_dirty = true; redraw_frames = 2;
                            }
                            if (drag_mode != DRAG_MOVE && windows.count(drag_win)) {
                                bind_window_texture(windows[drag_win]);
                                if (!windows[drag_win].no_decor) { windows[drag_win].title_text.clear(); update_window_title(windows[drag_win]); }
                                blur_dirty = true; decor_dirty = true; redraw_frames = 2;
                            }
                            if (windows.count(drag_win)) {
                                ManagedWindow& mw = windows[drag_win];
                                int th = mw.no_decor ? 0 : (int)titlebar_h();
                                uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                                xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
                            }
                            if (drag_win != XCB_NONE && windows.count(drag_win) && !windows[drag_win].closing && !windows[drag_win].minimizing) {
                                windows[drag_win].opacity = 1.0f;
                                windows[drag_win].scale = 1.0f;
                            }
                            xcb_ungrab_pointer(conn, XCB_CURRENT_TIME);
                            drag_mode = DRAG_NONE; drag_win = XCB_NONE;
                            xcb_flush(conn);
                        }
                    } else if (type == XCB_MOTION_NOTIFY && !expose_overview) {
                        auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                        if (drag_mode != DRAG_NONE && windows.count(drag_win)) {
                            ManagedWindow& mw = windows[drag_win];
                            int prev_x = mw.x, prev_y = mw.y;
                            int dx = e->root_x - drag_start_x, dy = e->root_y - drag_start_y;
                            int th = mw.no_decor ? 0 : (int)titlebar_h();
                            if (drag_mode == DRAG_MOVE) {
                                if (mw.is_maximized && (std::abs(dx) > 12 || std::abs(dy) > 12)) {
                                    mw.is_maximized = false; mw.width = mw.saved_w; mw.height = mw.saved_h;
                                    drag_start_x = e->root_x; drag_start_y = e->root_y;
                                    drag_orig_x = e->root_x - mw.width / 2; drag_orig_y = e->root_y - th / 2;
                                    dx = 0; dy = 0;
                                }
                                int nx = drag_orig_x + dx, ny = drag_orig_y + dy;
                                MonitorRect wa = get_window_monitor(mw, true);
                                const int mag = 10;
                                if (std::abs(nx - wa.x) <= mag) nx = wa.x;
                                else if (std::abs((nx + mw.width) - (wa.x + wa.w)) <= mag) nx = wa.x + wa.w - mw.width;
                                if (std::abs(ny - wa.y) <= mag) ny = wa.y;
                                else if (std::abs((ny + mw.height) - (wa.y + wa.h)) <= mag) ny = wa.y + wa.h - mw.height;
                                mw.x = (int16_t)nx; mw.y = (int16_t)ny;
                                if (cfg.wobble_strength > 0.001f) {
                                    float imp_x = -(mw.x - prev_x) * cfg.wobble_strength;
                                    float imp_y = -(mw.y - prev_y) * cfg.wobble_strength;
                                    mw.wobble_x = std::clamp(mw.wobble_x + imp_x * 0.65f, -28.0f, 28.0f);
                                    mw.wobble_y = std::clamp(mw.wobble_y + imp_y * 0.65f, -28.0f, 28.0f);
                                    mw.vel_x = std::clamp(mw.vel_x + imp_x * 0.35f, -18.0f, 18.0f);
                                    mw.vel_y = std::clamp(mw.vel_y + imp_y * 0.35f, -18.0f, 18.0f);
                                }
                                MonitorRect mon = get_window_monitor(mw);
                                int c_zone = std::max(48, mon.h / 6);
                                if (e->root_x <= mon.x + 8)
                                    snap_preview = (e->root_y <= mon.y + c_zone) ? 4 : (e->root_y >= mon.y + mon.h - c_zone ? 5 : 1);
                                else if (e->root_x >= mon.x + mon.w - 8)
                                    snap_preview = (e->root_y <= mon.y + c_zone) ? 6 : (e->root_y >= mon.y + mon.h - c_zone ? 7 : 2);
                                else if (e->root_y <= mon.y + 6) snap_preview = 3;
                                else snap_preview = 0;
                                if (mw.has_alpha || mw.rule_opacity < 0.99f || mw.rule_blur == 1) { blur_dirty = true; decor_dirty = true; }
                            } else {
                                int min_w = drag_min_w, min_h = drag_min_h, inc_w = drag_inc_w, inc_h = drag_inc_h, base_w = drag_base_w, base_h = drag_base_h;
                                auto snap_dim = [](int v, int base, int inc, int mn) {
                                    v = std::max(mn, v);
                                    return (inc > 1) ? (base + ((v - base) / inc) * inc) : v;
                                };
                                int eff_bw = (base_w > 0) ? base_w : min_w;
                                int eff_bh = (base_h > 0) ? base_h : std::max(1, min_h - th);
                                if (drag_mode == DRAG_RESIZE_BR || drag_mode == DRAG_RESIZE_TR || drag_mode == DRAG_RESIZE_R) mw.width = snap_dim((int)drag_orig_w + dx, eff_bw, inc_w, min_w);
                                if (drag_mode == DRAG_RESIZE_BR || drag_mode == DRAG_RESIZE_B) mw.height = snap_dim((int)drag_orig_h + dy - th, eff_bh, inc_h, std::max(1, min_h - th)) + th;
                                if (drag_mode == DRAG_RESIZE_L || drag_mode == DRAG_RESIZE_TL) {
                                    int nw = snap_dim((int)drag_orig_w - dx, eff_bw, inc_w, min_w);
                                    mw.x = drag_orig_x + (drag_orig_w - nw); mw.width = nw;
                                }
                                if (drag_mode == DRAG_RESIZE_T || drag_mode == DRAG_RESIZE_TL || drag_mode == DRAG_RESIZE_TR) {
                                    int nh = snap_dim((int)drag_orig_h - dy - th, eff_bh, inc_h, std::max(1, min_h - th)) + th;
                                    mw.y = drag_orig_y + (drag_orig_h - nh); mw.height = nh;
                                }
                                mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;

                            }
                            pending_drag_sync = (drag_mode != DRAG_MOVE);
                            if (drag_mode != DRAG_MOVE) { blur_dirty = true; decor_dirty = true; }
                            redraw_frames = std::max(redraw_frames, 1);
                        } else {
                            update_titlebar_hover_at(e->root_x, e->root_y);
                        }
                    } else if (type == XCB_BUTTON_PRESS && fx_dlg.active) {
                        auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                        xcb_allow_events(conn, XCB_ALLOW_ASYNC_POINTER, e->time);
                        float rh = 32.0f * cfg.dpi_scale;
                        if (e->root_x < fx_dlg.x || e->root_x > fx_dlg.x + fx_dlg.w || e->root_y < fx_dlg.y || e->root_y > fx_dlg.y + fx_dlg.h) {
                            close_fx_dialog();
                        } else {
                            for (int r = 1; r <= 6; ++r) {
                                float ry = fx_dlg.y + 8.0f + r * (rh + 4.0f);
                                float rw = (r == 6) ? (96.0f * cfg.dpi_scale) : (fx_dlg.w - 24.0f);
                                float rx = (r == 6) ? (fx_dlg.x + fx_dlg.w - rw - 12.0f) : (fx_dlg.x + 12.0f);
                                if (e->root_x >= rx && e->root_x <= rx + rw && e->root_y >= ry && e->root_y <= ry + rh) {
                                    if (r == 1) { cfg.wobble_strength = (cfg.wobble_strength > 0.01f) ? 0.0f : 0.28f; refresh_fx_textures(); redraw_frames = 2; }
                                    else if (r == 2) { cfg.fade_minimize = (cfg.fade_minimize == 0) ? 1 : 0; refresh_fx_textures(); redraw_frames = 2; }
                                    else if (r == 3) { if (!cfg.ws_slide && !cfg.desktop_cube) cfg.ws_slide = 1; else if (cfg.ws_slide && !cfg.desktop_cube) cfg.desktop_cube = 1; else { cfg.ws_slide = 0; cfg.desktop_cube = 0; } refresh_fx_textures(); redraw_frames = 2; }
                                    else if (r == 4) { cfg.window_glow = cfg.window_glow ? 0 : 1; cfg.active_border_width = cfg.window_glow ? 1.5f : 0.0f; refresh_fx_textures(); redraw_frames = 2; }
                                    else if (r == 5) { cfg.inactive_dim = (cfg.inactive_dim > 0.01f) ? 0.0f : 0.12f; refresh_fx_textures(); redraw_frames = 2; }
                                    else if (r == 6) { close_fx_dialog(); }
                                    break;
                                }
                            }
                        }
                        xcb_flush(conn);
                    } else if (type == XCB_BUTTON_PRESS && win_menu.active) {
                        auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                        xcb_allow_events(conn, XCB_ALLOW_ASYNC_POINTER, e->time);
                        if (e->root_x >= win_menu.x && e->root_x <= win_menu.x + win_menu.w &&
                            e->root_y >= win_menu.y && e->root_y <= win_menu.y + win_menu.item_h * 11.0f) {
                            int idx = std::clamp((int)((e->root_y - win_menu.y) / win_menu.item_h), 0, 10);
                            exec_win_menu(idx);
                        } else {
                            close_win_menu();
                        }
                        xcb_flush(conn);
                    } else if (type == XCB_BUTTON_PRESS && !expose_overview) {
                        auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                        if (e->event != screen->root && windows.count(e->event) && !windows[e->event].is_special_type) {
                            focus_window(e->event);
                            xcb_flush(conn); free(event); continue;
                        }
                        if (drag_mode != DRAG_NONE) { free(event); continue; }
                        if (alt_tab_active) {
                            xcb_ungrab_keyboard(conn, XCB_CURRENT_TIME);
                            alt_tab_active = false; alt_tab_list.clear();
                            redraw_frames = 2; xcb_flush(conn); free(event); continue;
                        }
                        if ((e->detail == 4 || e->detail == 5) && (e->state & super_mask)) {
                            if (e->time - last_key_time > 120) {
                                last_key_time = e->time;
                                switch_workspace((current_workspace + NUM_WORKSPACES + ((e->detail == 4) ? -1 : 1)) % NUM_WORKSPACES);
                            }
                            free(event); continue;
                        }
                        xcb_window_t hit = XCB_NONE;
                        for (const auto& kv : windows) if (kv.second.decor_win == e->event) { hit = kv.first; break; }
                        if (hit == XCB_NONE) {
                            for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
                                if (!windows.count(*it) || windows[*it].minimized_hidden) continue;
                                auto& w = windows[*it];
                                int hit_h = w.shaded ? (int)titlebar_h() : (int)w.height;
                                int top_pad = (!w.no_decor && !w.is_maximized) ? 5 : 0;
                                if (e->root_x >= w.x - 4 && e->root_x <= w.x + w.width + 4 && e->root_y >= w.y - top_pad && e->root_y <= w.y + hit_h + 4) { hit = *it; break; }
                            }
                        }
                        if (hit != XCB_NONE && windows.count(hit)) {
                            ManagedWindow& mw = windows[hit];
                            int lx = e->root_x - mw.x, ly = e->root_y - mw.y;
                            bool in_title = (!mw.no_decor && ly >= -4 && ly <= (int)titlebar_h() + 2);
                            bool alt_held = (e->state & alt_mask);
                            DragMode edge = DRAG_NONE;
                            if (!mw.no_decor && !mw.is_maximized) {
                                bool on_r = (lx >= mw.width - 7), on_b = (ly >= mw.height - 7), on_l = (lx <= 6), on_t = (ly <= 5);
                                if (on_r && on_b) edge = DRAG_RESIZE_BR;
                                else if (on_r && on_t) edge = DRAG_RESIZE_TR;
                                else if (on_l && on_t) edge = DRAG_RESIZE_TL;
                                else if (on_r) edge = DRAG_RESIZE_R;
                                else if (on_b) edge = DRAG_RESIZE_B;
                                else if (on_l) edge = DRAG_RESIZE_L;
                                else if (on_t) edge = DRAG_RESIZE_T;
                            }
                            if (!mw.is_special_type) focus_window(hit);
                            if (in_title && e->detail == 2 && !alt_held && !mw.is_special_type) {
                                uint32_t low = XCB_STACK_MODE_BELOW;
                                xcb_configure_window(conn, hit, XCB_CONFIG_WINDOW_STACK_MODE, &low);
                                stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), hit), stacking_order.end());
                                stacking_order.insert(stacking_order.begin(), hit);
                                enforce_stacking_layers(); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
                            } else if (in_title && e->detail == 3 && !alt_held) {
                                open_win_menu(hit, (float)e->root_x, (float)e->root_y, -1);
                            } else if (alt_held || ((in_title || edge != DRAG_NONE) && e->detail == 1)) {
                                int btn_pad = (int)(4.0f * cfg.dpi_scale), btn_step = std::max(1, (int)(24.0f * cfg.dpi_scale)), btn_zone = btn_pad + btn_step * 3;
                                int icon_zone = (int)(26.0f * cfg.dpi_scale);
                                if (!alt_held && in_title && mw.icon_tex != 0 && lx >= 4 && lx <= icon_zone) {
                                    if (last_click_win == hit && (e->time - last_click_time < 300) && std::abs(e->root_x - last_click_x) <= 6 && std::abs(e->root_y - last_click_y) <= 6) {
                                        last_click_win = XCB_NONE; wm_close_window(hit);
                                    } else {
                                        last_click_win = hit; last_click_time = e->time; last_click_x = e->root_x; last_click_y = e->root_y;
                                        open_win_menu(hit, (float)mw.x + 4.0f, (float)mw.y + titlebar_h(), -1);
                                    }
                                } else if (!alt_held && in_title && lx >= mw.width - btn_zone && lx <= mw.width - btn_pad) {
                                    int btn = std::clamp((mw.width - lx - btn_pad) / btn_step, 0, 2);
                                    last_click_win = XCB_NONE; snap_preview = 0;
                                    if (btn == 0) wm_close_window(hit);
                                    else if (btn == 1) wm_toggle_maximize(mw);
                                    else if (btn == 2) wm_minimize_window(mw);
                                } else if (!alt_held && in_title && last_click_win == hit && (e->time - last_click_time < 300) && std::abs(e->root_x - last_click_x) <= 6 && std::abs(e->root_y - last_click_y) <= 6) {
                                    wm_toggle_maximize(mw); last_click_win = XCB_NONE;
                                } else {
                                    last_click_win = hit; last_click_time = e->time; last_click_x = e->root_x; last_click_y = e->root_y;
                                    drag_win = hit; drag_start_x = e->root_x; drag_start_y = e->root_y;
                                    drag_orig_x = mw.x; drag_orig_y = mw.y; drag_orig_w = mw.width; drag_orig_h = mw.height;
                                    drag_mode = (alt_held && e->detail == 3) ? DRAG_RESIZE_BR : (edge != DRAG_NONE ? edge : DRAG_MOVE);
                                    int th_d = mw.no_decor ? 0 : (int)titlebar_h();
                                    drag_min_w = 180; drag_min_h = 110; drag_inc_w = 1; drag_inc_h = 1; drag_base_w = 0; drag_base_h = 0;
                                    XSizeHints sh{}; long supplied = 0;
                                    if (drag_mode != DRAG_MOVE && XGetWMNormalHints(dpy, mw.id, &sh, &supplied)) {
                                        if (sh.flags & PMinSize) { drag_min_w = std::max(180, sh.min_width); drag_min_h = std::max(110, sh.min_height + th_d); }
                                        if (sh.flags & PResizeInc) { drag_inc_w = std::max(1, sh.width_inc); drag_inc_h = std::max(1, sh.height_inc); }
                                        if (sh.flags & PBaseSize) { drag_base_w = sh.base_width; drag_base_h = sh.base_height; }
                                    }
                                    Cursor gcur = (drag_mode == DRAG_MOVE) ? cur_move : ((drag_mode == DRAG_RESIZE_BR || drag_mode == DRAG_RESIZE_TL) ? cur_se : (drag_mode == DRAG_RESIZE_TR ? cur_sw : ((drag_mode == DRAG_RESIZE_B || drag_mode == DRAG_RESIZE_T) ? cur_v : cur_h)));
                                    xcb_grab_pointer(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, gcur, XCB_CURRENT_TIME);
                                }
                            }
                        }
                        xcb_flush(conn);
                    } else if (type == XCB_BUTTON_PRESS && expose_overview) {
                        auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                        xcb_allow_events(conn, XCB_ALLOW_ASYNC_POINTER, e->time);
                        for (const auto& slot : last_overview_slots) {
                            if (e->root_x >= slot.x && e->root_x <= slot.x + slot.w &&
                                e->root_y >= slot.y && e->root_y <= slot.y + slot.h) {
                                if (e->detail == 2) wm_close_window(slot.id);
                                else focus_window(slot.id);
                                break;
                            }
                        }
                        expose_overview = false;
                        hover_x = -1; hover_y = -1;
                        redraw_frames = std::max(redraw_frames, 1);
                        set_overlay_passthrough(true);
                    } else if (type == XCB_MAP_REQUEST) {
                        xcb_window_t w = reinterpret_cast<xcb_map_request_event_t*>(event)->window;
                        xcb_map_window(conn, w);
                        xcb_flush(conn);
                    } else if (type == XCB_CONFIGURE_REQUEST) {
                        auto* e = reinterpret_cast<xcb_configure_request_event_t*>(event);
                        uint32_t vals[7]; int idx = 0;
                        bool tracked = windows.count(e->window) > 0;
                        if (tracked && (windows[e->window].is_fullscreen || windows[e->window].is_maximized)) {
                            ManagedWindow& mw = windows[e->window];
                            if (mw.is_fullscreen) {
                                if (e->value_mask & XCB_CONFIG_WINDOW_X) mw.x = e->x;
                                if (e->value_mask & XCB_CONFIG_WINDOW_Y) mw.y = e->y;
                                if (e->value_mask & XCB_CONFIG_WINDOW_WIDTH) mw.width = std::max<uint16_t>(1, e->width);
                                if (e->value_mask & XCB_CONFIG_WINDOW_HEIGHT) mw.height = std::max<uint16_t>(1, e->height);
                                mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
                                uint32_t fv[4] = {(uint32_t)mw.x, (uint32_t)mw.y, (uint32_t)mw.width, (uint32_t)mw.height};
                                xcb_configure_window(conn, e->window, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, fv);
                                update_fullscreen_unredirect();
                            }
                            int th_m = mw.no_decor ? 0 : (int)titlebar_h();
                            xcb_configure_notify_event_t cn{};
                            cn.response_type = XCB_CONFIGURE_NOTIFY; cn.event = e->window; cn.window = e->window;
                            cn.x = mw.x; cn.y = mw.y + th_m; cn.width = mw.width; cn.height = std::max(1, (int)mw.height - th_m);
                            xcb_send_event(conn, 0, e->window, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&cn);
                            xcb_flush(conn); free(event); continue;
                        }
                        int th = (tracked && !windows[e->window].no_decor) ? (int)titlebar_h() : 0;
                        if (e->value_mask & XCB_CONFIG_WINDOW_X) {
                            vals[idx++] = e->x;
                            if (tracked) windows[e->window].x = e->x;
                        }
                        if (e->value_mask & XCB_CONFIG_WINDOW_Y) {
                            bool is_sp = (tracked && windows[e->window].is_special_type) || check_wm_tree_prop(e->window, atom_win_type, {atom_dock, atom_desktop, atom_popup, atom_menu, atom_dropdown, atom_tooltip, atom_notification, atom_utility});
                            int ny = is_sp ? (int)e->y : std::max(0, (int)e->y);
                            if (is_sp) th = 0;
                            if (tracked && th > 0 && ny == windows[e->window].y + th) ny = windows[e->window].y;
                            vals[idx++] = ny + th;
                            if (tracked) windows[e->window].y = ny;
                        }
                        if (e->value_mask & XCB_CONFIG_WINDOW_WIDTH) {
                            vals[idx++] = e->width;
                            if (tracked) windows[e->window].width = e->width;
                        }
                        if (e->value_mask & XCB_CONFIG_WINDOW_HEIGHT) {
                            vals[idx++] = e->height;
                            if (tracked) windows[e->window].height = e->height + th;
                        }
                        if (e->value_mask & XCB_CONFIG_WINDOW_BORDER_WIDTH) vals[idx++] = 0;
                        if (e->value_mask & XCB_CONFIG_WINDOW_SIBLING) vals[idx++] = e->sibling;
                        if (e->value_mask & XCB_CONFIG_WINDOW_STACK_MODE) vals[idx++] = e->stack_mode;
                        xcb_configure_window(conn, e->window, e->value_mask, vals);
                        if (tracked) {
                            const ManagedWindow& mw = windows[e->window];
                            xcb_configure_notify_event_t cn{};
                            cn.response_type = XCB_CONFIGURE_NOTIFY; cn.event = e->window; cn.window = e->window;
                            cn.x = mw.x; cn.y = mw.y + th; cn.width = mw.width; cn.height = std::max(1, (int)mw.height - th);
                            xcb_send_event(conn, 0, e->window, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&cn);
                        } else {
                            xcb_configure_notify_event_t cn{};
                            cn.response_type = XCB_CONFIGURE_NOTIFY; cn.event = e->window; cn.window = e->window;
                            cn.x = e->x; cn.y = e->y; cn.width = std::max<uint16_t>(1, e->width); cn.height = std::max<uint16_t>(1, e->height);
                            xcb_send_event(conn, 0, e->window, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char*)&cn);
                        }
                        if (tracked) { blur_dirty = true; decor_dirty = true; redraw_frames = 2; }
                    } else if (type == XCB_CLIENT_MESSAGE) {
                        auto* cm = reinterpret_cast<xcb_client_message_event_t*>(event);
                        if (cm->type == atom_manager && (cm->data.data32[1] == atom_wm_sn || cm->data.data32[1] == atom_cm_sn) && cm->data.data32[2] != owner_win) {
                            g_running = 0; free(event); break;
                        }
                        if (cm->type == atom_sync_req) {
                            XSyncCounter sc = windows.count(cm->window) ? windows[cm->window].sync_counter : 0;
                            if (!sc) {
                                auto* sr = xcb_get_property_reply(conn, xcb_get_property(conn, 0, cm->window, atom_sync_counter, XCB_ATOM_CARDINAL, 0, 2), nullptr);
                                if (sr && sr->format == 32 && xcb_get_property_value_length(sr) >= 4) {
                                    sc = *(XSyncCounter*)xcb_get_property_value(sr);
                                    if (windows.count(cm->window)) windows[cm->window].sync_counter = sc;
                                }
                                free(sr);
                            }
                            if (sc) {
                                XSyncValue sv{};
                                XSyncIntsToValue(&sv, cm->data.data32[2], cm->data.data32[3]);
                                if (windows.count(cm->window)) {
                                    windows[cm->window].sync_val = sv;
                                    if (windows[cm->window].ext_sync_counter) {
                                        windows[cm->window].needs_frame_drawn = true;
                                        redraw_frames = std::max(redraw_frames, 1);
                                    }
                                }
                                XSyncSetCounter(dpy, sc, sv);
                                XFlush(dpy);
                            }
                        } else if (cm->type == atom_active_win) { if (windows.count(cm->window) && windows[cm->window].workspace != current_workspace) switch_workspace(windows[cm->window].workspace); focus_window(cm->window); }
                        else if (cm->type == atom_cur_desktop) switch_workspace((int)cm->data.data32[0]);
                        else if (cm->type == atom_wm_desktop && windows.count(cm->window)) {
                            uint32_t target_d = cm->data.data32[0];
                            ManagedWindow& mw = windows[cm->window];
                            if (target_d == 0xFFFFFFFFu) {
                                mw.sticky = true;
                                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, cm->window, atom_wm_desktop, XCB_ATOM_CARDINAL, 32, 1, &target_d);
                                if (mw.minimized_hidden) focus_window(cm->window);
                                redraw_frames = 2; xcb_flush(conn);
                            } else if ((int)target_d >= 0 && (int)target_d < NUM_WORKSPACES) {
                                move_window_to_workspace(cm->window, (int)target_d, false);
                            }
                        }
                        else if (cm->type == atom_close_win) wm_close_window(cm->window);
                        else if (cm->type == atom_moveresize_win && windows.count(cm->window) && !windows[cm->window].is_special_type) {
                            ManagedWindow& mw = windows[cm->window];
                            uint32_t fl = cm->data.data32[0];
                            int th = mw.no_decor ? 0 : (int)titlebar_h();
                            if (fl & (1 << 8)) mw.x = (int16_t)cm->data.data32[1];
                            if (fl & (1 << 9)) mw.y = (int16_t)std::max(0, (int)cm->data.data32[2] - th);
                            if (fl & (1 << 10)) mw.width = (uint16_t)std::max(120, (int)cm->data.data32[3]);
                            if (fl & (1 << 11)) mw.height = (uint16_t)(std::max(80, (int)cm->data.data32[4]) + th);
                            mw.is_maximized = false;
                            uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                            xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
                            bind_window_texture(mw); blur_dirty = true; decor_dirty = true; redraw_frames = 2;
                        }
                        else if (cm->type == atom_moveresize && windows.count(cm->window) && !windows[cm->window].is_special_type && !windows[cm->window].is_fullscreen) {
                            ManagedWindow& mw = windows[cm->window];
                            uint32_t dir = cm->data.data32[2];
                            if (dir <= 8) {
                                focus_window(cm->window);
                                drag_win = cm->window;
                                drag_start_x = (int)cm->data.data32[0]; drag_start_y = (int)cm->data.data32[1];
                                drag_orig_x = mw.x; drag_orig_y = mw.y; drag_orig_w = mw.width; drag_orig_h = mw.height;
                                drag_mode = (dir == 8) ? DRAG_MOVE : (dir == 4 ? DRAG_RESIZE_BR : (dir == 3 ? DRAG_RESIZE_R : (dir == 5 ? DRAG_RESIZE_B : DRAG_RESIZE_L)));
                                int th_d = mw.no_decor ? 0 : (int)titlebar_h();
                                drag_min_w = 180; drag_min_h = 110; drag_inc_w = 1; drag_inc_h = 1; drag_base_w = 0; drag_base_h = 0;
                                XSizeHints sh{}; long supplied = 0;
                                if (drag_mode != DRAG_MOVE && XGetWMNormalHints(dpy, mw.id, &sh, &supplied)) {
                                    if (sh.flags & PMinSize) { drag_min_w = std::max(180, sh.min_width); drag_min_h = std::max(110, sh.min_height + th_d); }
                                    if (sh.flags & PResizeInc) { drag_inc_w = std::max(1, sh.width_inc); drag_inc_h = std::max(1, sh.height_inc); }
                                    if (sh.flags & PBaseSize) { drag_base_w = sh.base_width; drag_base_h = sh.base_height; }
                                }
                                Cursor gcur = (drag_mode == DRAG_MOVE) ? cur_move : (drag_mode == DRAG_RESIZE_BR ? cur_se : (drag_mode == DRAG_RESIZE_B ? cur_v : cur_h));
                                xcb_grab_pointer(conn, 1, screen->root, XCB_EVENT_MASK_BUTTON_RELEASE | XCB_EVENT_MASK_POINTER_MOTION, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, gcur, XCB_CURRENT_TIME);
                                xcb_flush(conn);
                            }
                        } else if (cm->type == atom_wm_change_state && windows.count(cm->window)) {
                            if (cm->data.data32[0] == 3) wm_minimize_window(windows[cm->window]);
                            else if (cm->data.data32[0] == 1) focus_window(cm->window);
                        } else if (cm->type == atom_wm_state && windows.count(cm->window)) {
                            xcb_atom_t a1 = cm->data.data32[1], a2 = cm->data.data32[2];
                            xcb_atom_t a_above = get_atom("_NET_WM_STATE_ABOVE"), a_sticky = get_atom("_NET_WM_STATE_STICKY");
                            uint32_t act = cm->data.data32[0];
                            if (a1 == atom_state_hidden || a2 == atom_state_hidden) {
                                if (act == 1) wm_minimize_window(windows[cm->window]);
                                else if (act == 0) focus_window(cm->window);
                            } else if (a1 == a_above || a2 == a_above) {
                                ManagedWindow& mw = windows[cm->window];
                                mw.keep_above = (act == 2) ? !mw.keep_above : (act == 1);
                                enforce_stacking_layers(); redraw_frames = 2;
                            } else if (a1 == a_sticky || a2 == a_sticky) {
                                ManagedWindow& mw = windows[cm->window];
                                mw.sticky = (act == 2) ? !mw.sticky : (act == 1);
                                uint32_t ws = mw.sticky ? 0xFFFFFFFFu : (uint32_t)mw.workspace;
                                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, cm->window, atom_wm_desktop, XCB_ATOM_CARDINAL, 32, 1, &ws);
                                redraw_frames = 2;
                            } else if (a1 == atom_max_h || a1 == atom_max_v || a2 == atom_max_h || a2 == atom_max_v)
                                wm_toggle_maximize(windows[cm->window]);
                            else if (a1 == atom_state_fullscreen || a2 == atom_state_fullscreen)
                                wm_toggle_fullscreen(windows[cm->window], (int)cm->data.data32[0]);
                            else if (atom_demands_att != XCB_ATOM_NONE && (a1 == atom_demands_att || a2 == atom_demands_att)) {
                                ManagedWindow& mw = windows[cm->window];
                                mw.urgent = (act == 2) ? !mw.urgent : (act == 1 && !is_frame_focused(mw));
                                redraw_frames = 2;
                            }
                        }
                    } else if (type == XCB_MAP_NOTIFY) {
                        auto* me = reinterpret_cast<xcb_map_notify_event_t*>(event);
                        if (me->event != screen->root && me->event != me->window) { free(event); continue; }
                        xcb_window_t w = me->window;
                        add_window(w, true);
                        if (windows.count(w)) {
                            enforce_stacking_layers();
                            if (windows[w].override_redirect && windows[w].width >= screen->width_in_pixels / 2 && windows[w].height >= screen->height_in_pixels / 2) {
                                xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, w, XCB_CURRENT_TIME);
                            }
                            if (is_effective_fullscreen(windows[w])) {
                                focus_window(w);
                            } else if (!windows[w].is_special_type) {
                                if (windows[w].workspace != current_workspace && !windows[w].sticky) {
                                    windows[w].minimized_hidden = true;
                                    windows[w].opacity = 0.0f;
                                    release_window_texture(windows[w]);
                                    xcb_unmap_window(conn, w);
                                } else {
                                    focus_window(w);
                                }
                            }
                        }
                        wm_update_client_list(); raise_hot_corner();
                    }
                    else if (type == XCB_UNMAP_NOTIFY) {
                        auto* e = reinterpret_cast<xcb_unmap_notify_event_t*>(event);
                        if (e->event != screen->root && e->event != e->window) { free(event); continue; }
                        if (unredirected_win == e->window) {
                            update_fullscreen_unredirect();
                        }
                        if (windows.count(e->window) && !windows[e->window].minimized_hidden && !windows[e->window].minimizing) {
                            if (windows[e->window].is_special_type || windows[e->window].override_redirect) {
                                bool was_dock = check_wm_tree_prop(e->window, atom_win_type, {atom_dock});
                                bool was_active_popup = (active_client == e->window);
                                remove_window(e->window);
                                if (was_dock) { struts_dirty = true; refresh_struts(); }
                                if (was_active_popup) {
                                    xcb_window_t next_f = XCB_NONE;
                                    for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it)
                                        if (windows.count(*it) && !windows[*it].is_special_type && !windows[*it].minimized_hidden && !windows[*it].closing) { next_f = *it; break; }
                                    if (next_f != XCB_NONE) focus_window(next_f);
                                }
                            } else {
                                update_icon_geometry(windows[e->window]);
                                free(xcb_get_input_focus_reply(conn, xcb_get_input_focus(conn), nullptr));
                                if (windows[e->window].decor_win != XCB_NONE) {
                                    xcb_destroy_window(conn, windows[e->window].decor_win);
                                    windows[e->window].decor_win = XCB_NONE;
                                }
                                if (is_window_minimized(e->window)) windows[e->window].minimizing = true;
                                else windows[e->window].closing = true;
                            }
                            blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 1);
                        }
                    } else if (type == XCB_DESTROY_NOTIFY) {
                        xcb_window_t dw = reinterpret_cast<xcb_destroy_notify_event_t*>(event)->window;
                        xcb_window_t target_frame = windows.count(dw) ? dw : (client_to_frame.count(dw) ? client_to_frame[dw] : XCB_NONE);
                        client_to_frame.erase(dw);
                        if (target_frame != XCB_NONE) {
                            remove_window(target_frame);
                        }
                    }
                    else if (type == XCB_REPARENT_NOTIFY) {
                        auto* re = reinterpret_cast<xcb_reparent_notify_event_t*>(event);
                        if (re->parent == screen->root) {
                            if (client_to_frame.count(re->window)) {
                                xcb_window_t old_frame = client_to_frame[re->window];
                                client_to_frame.erase(re->window);
                                if (windows.count(old_frame) && windows[old_frame].client_id == re->window)
                                    windows[old_frame].client_id = XCB_NONE;
                            }
                            if (!windows.count(re->window)) {
                                auto* ra = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, re->window), nullptr);
                                bool is_mapped = (ra && ra->map_state != XCB_MAP_STATE_UNMAPPED);
                                free(ra);
                                add_window(re->window, is_mapped);
                                wm_update_client_list();
                            }
                        } else if (windows.count(re->window) && !windows[re->window].closing) {
                            remove_window(re->window);
                        }
                    }
                    else if (type == XCB_PROPERTY_NOTIFY) {
                        auto* pe = reinterpret_cast<xcb_property_notify_event_t*>(event);
                        xcb_atom_t a = pe->atom;
                        if (a == atom_wm_icon && windows.count(pe->window)) { update_window_icon(windows[pe->window]); redraw_frames = std::max(redraw_frames, 1); free(event); continue; }
                        if ((a == atom_net_wm_name || a == XCB_ATOM_WM_NAME) && windows.count(pe->window) && !windows[pe->window].no_decor) {
                            update_window_title(windows[pe->window]); redraw_frames = std::max(redraw_frames, 1); free(event); continue;
                        }
                        if (a == atom_strut || a == atom_strut_partial) { struts_dirty = true; refresh_struts(); free(event); continue; }
                        if (a == XCB_ATOM_WM_HINTS) {
                            xcb_window_t uw = windows.count(pe->window) ? pe->window : (client_to_frame.count(pe->window) ? client_to_frame[pe->window] : XCB_NONE);
                            if (uw != XCB_NONE && !is_frame_focused(windows[uw])) {
                                windows[uw].urgent = check_window_urgent(uw);
                                redraw_frames = std::max(redraw_frames, 1);
                            }
                            free(event); continue;
                        }
                        if (a != atom_wm_state && a != atom_icccm_state && a != atom_root_pmap && a != atom_active_win && a != atom_win_type && a != atom_gtk_ext && a != atom_motif_hints && a != atom_win_role) { free(event); continue; }
                        if ((a == atom_wm_state || a == atom_icccm_state) && windows.count(pe->window)) {
                            if (windows[pe->window].closing && is_window_minimized(pe->window)) {
                                windows[pe->window].closing = false;
                                windows[pe->window].minimizing = true;
                                windows[pe->window].minimize_progress = 0.0f;
                                windows[pe->window].scale = 1.0f;
                            }
                        }
                        xcb_window_t gwin = windows.count(pe->window) ? pe->window : (client_to_frame.count(pe->window) ? client_to_frame[pe->window] : XCB_NONE);
                        if ((a == atom_wm_state || a == atom_win_type || a == atom_gtk_ext || a == atom_motif_hints || a == atom_win_role) && gwin != XCB_NONE) {
                            ManagedWindow& mw = windows[gwin];
                            bool prev_no_decor = mw.no_decor;
                            mw.is_fullscreen = check_wm_tree_prop(gwin, atom_wm_state, {atom_state_fullscreen});
                            if (!is_frame_focused(mw)) mw.urgent = check_window_urgent(gwin);
                            mw.cached_role = get_window_role(gwin);
                            mw.is_non_fs_type = check_wm_tree_prop(gwin, atom_win_type, {atom_desktop, atom_dock, atom_popup, atom_menu, atom_dropdown, atom_tooltip, atom_notification, atom_toolbar, atom_utility, atom_splash});
                            mw.is_special_type = (mw.cached_role.rfind("thunarcpp-", 0) == 0) || mw.override_redirect || mw.is_non_fs_type;
                            mw.is_passive_overlay = (mw.cached_role == "thunarcpp-osd") || check_wm_tree_prop(gwin, atom_win_type, {atom_tooltip, atom_notification, atom_splash});
                            mw.is_popup_menu = !mw.is_passive_overlay && !is_effective_fullscreen(mw) && check_wm_tree_prop(gwin, atom_win_type, {atom_popup, atom_menu, atom_dropdown});
                            mw.has_csd = !mw.is_special_type && is_client_decorated(gwin);
                            bool now_max = check_wm_tree_prop(gwin, atom_wm_state, {atom_max_h, atom_max_v});
                            if (now_max != mw.is_maximized && !mw.no_decor) {
                                mw.is_maximized = now_max;
                                mw.wobble_x = 0.0f; mw.wobble_y = 0.0f; mw.vel_x = 0.0f; mw.vel_y = 0.0f;
                                mw.opacity = 1.0f;
                                mw.scale = 1.0f;
                            }
                            mw.no_decor = mw.is_fullscreen || mw.is_special_type || mw.has_csd;
                            mw.cached_layer = compute_window_layer(gwin, mw);
                            if (!prev_no_decor && mw.no_decor) {
                                if (mw.is_special_type) mw.sticky = true;
                                if (mw.is_fullscreen) {
                                    auto* cg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, gwin), nullptr);
                                    if (cg && cg->width > 1 && cg->height > 1) {
                                        mw.x = cg->x; mw.y = cg->y; mw.width = cg->width; mw.height = cg->height;
                                    } else {
                                        MonitorRect fm = get_window_monitor(mw, false);
                                        mw.x = fm.x; mw.y = fm.y; mw.width = fm.w; mw.height = fm.h;
                                    }
                                    free(cg);
                                } else {
                                    auto* cg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, gwin), nullptr);
                                    if (cg) { mw.x = cg->x; mw.y = cg->y; mw.width = cg->width; mw.height = cg->height; free(cg); }
                                }
                                mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
                                bind_window_texture(mw);
                                sync_decor_input_window(mw);
                                mw.opacity = 1.0f; mw.scale = 1.0f;
                                enforce_stacking_layers();
                            } else if (prev_no_decor && !mw.no_decor) {
                                int th = (int)titlebar_h();
                                auto* cg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, gwin), nullptr);
                                if (cg) {
                                    mw.x = cg->x; mw.y = std::max(0, (int)cg->y - th);
                                    mw.width = cg->width; mw.height = cg->height + th;
                                    mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
                                    free(cg);
                                }
                                mw.title_text.clear();
                                update_window_title(mw);
                                update_window_icon(mw);
                                bind_window_texture(mw);
                                sync_decor_input_window(mw);
                                enforce_stacking_layers();
                            }
                            if (mw.is_special_type) struts_dirty = true;
                            blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 1);
                        } else if (a == atom_root_pmap) { update_wallpaper(); redraw_frames = std::max(redraw_frames, 1); } else if (a == atom_active_win) { update_active_window(); redraw_frames = std::max(redraw_frames, 1); }
                    } else if (type == XCB_CONFIGURE_NOTIFY) {
                        auto* e = reinterpret_cast<xcb_configure_notify_event_t*>(event);
                        if (e->window == screen->root && e->width > 0 && e->height > 0) {
                            handle_screen_resize(e->width, e->height);
                        } else if (windows.count(e->window) && !windows[e->window].closing) {
                            ManagedWindow& mw = windows[e->window];
                            int th = mw.no_decor ? 0 : (int)titlebar_h();
                            bool resized = (mw.tex_w != e->width || mw.tex_h != e->height || !mw.texture);
                            float dx = (float)(e->x - mw.x), dy = (float)((e->y - th) - mw.y);
                            if (!resized && !mw.is_maximized && (std::abs(dx) > 0.1f || std::abs(dy) > 0.1f)) {
                                mw.wobble_x = std::clamp(mw.wobble_x - dx * cfg.wobble_strength, -28.0f, 28.0f);
                                mw.wobble_y = std::clamp(mw.wobble_y - dy * cfg.wobble_strength, -28.0f, 28.0f);
                            }
                            if (!(drag_mode != DRAG_NONE && drag_win == e->window)) {
                                if (mw.no_decor) struts_dirty = true;
                                int new_y = mw.no_decor ? (int)e->y : std::max(0, (int)e->y - th);
                                if (mw.x != e->x || mw.y != new_y) { blur_dirty = true; decor_dirty = true; }
                                mw.x = e->x; mw.y = new_y; mw.width = e->width; mw.height = e->height + th;
                                if (mw.is_special_type) { mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height; }
                            }
                            if (check_wm_tree_prop(e->window, atom_win_type, {atom_desktop, atom_dock})) {
                                mw.is_special_type = true;
                                mw.no_decor = true;
                            }
                            if (resized && e->width > 1 && e->height > 1) {
                                if (is_effective_fullscreen(mw)) {
                                    enforce_stacking_layers();
                                    update_fullscreen_unredirect();
                                    xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, e->window, XCB_CURRENT_TIME);
                                } else {
                                    bind_window_texture(mw);
                                    if (!mw.no_decor) { mw.title_text.clear(); update_window_title(mw); }
                                }
                                blur_dirty = true; decor_dirty = true; redraw_frames = std::max(redraw_frames, 1);
                            }
                            if (e->above_sibling != XCB_NONE && !mw.is_special_type) {
                                stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), e->window), stacking_order.end());
                                auto it = std::find(stacking_order.begin(), stacking_order.end(), e->above_sibling);
                                if (it != stacking_order.end()) stacking_order.insert(it + 1, e->window); else stacking_order.push_back(e->window);
                                enforce_stacking_layers();
                            }
                        }
                    }
                    free(event);
                }
                if (!g_running) break;
                if (pending_drag_sync && drag_mode != DRAG_NONE && drag_mode != DRAG_MOVE && windows.count(drag_win)) {
                    auto now_sync = std::chrono::steady_clock::now();
                    if (std::chrono::duration_cast<std::chrono::milliseconds>(now_sync - last_resize_sync).count() >= 33) {
                        last_resize_sync = now_sync;
                        ManagedWindow& mw = windows[drag_win];
                        int th = mw.no_decor ? 0 : (int)titlebar_h();
                        uint32_t v[4] = {(uint32_t)mw.x, (uint32_t)(mw.y + th), (uint32_t)mw.width, (uint32_t)std::max(40, (int)mw.height - th)};
                        xcb_configure_window(conn, mw.id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
                        xcb_flush(conn);
                    }
                }
                bool animating = (drag_mode != DRAG_NONE) || (ws_osd_alpha > 0.01f) || (std::abs(ws_slide_offset) > 0.5f) || (std::abs((expose_overview ? 1.0f : 0.0f) - expose_progress) > 0.005f) || (alt_tab_active && std::abs((float)alt_tab_idx - alt_tab_smooth_idx) > 0.01f);
                for (const auto& kv : windows) {
                    const auto& w = kv.second;
                    float tdim = (w.is_special_type || w.is_fullscreen || w.no_decor || is_frame_focused(w) || expose_progress > 0.01f) ? 0.0f : cfg.inactive_dim;
                    if (!w.minimized_hidden && (w.closing || w.minimizing || w.minimize_progress > 0.001f || (drag_mode != DRAG_MOVE && w.opacity < 0.999f) || std::abs(w.dim - tdim) > 0.005f || std::abs(w.wobble_x) > 0.05f || std::abs(w.wobble_y) > 0.05f || std::abs(w.x - w.cur_x) > 0.4f || std::abs(w.y - w.cur_y) > 0.4f || std::abs(w.width - w.cur_w) > 0.4f || std::abs(w.height - w.cur_h) > 0.4f || (!expose_overview && w.hover_scale > 1.002f))) { animating = true; break; }
                }
                auto frame_t0 = std::chrono::steady_clock::now();
                if (!dirty_windows.empty()) {
                    std::sort(dirty_windows.begin(), dirty_windows.end());
                    dirty_windows.erase(std::unique(dirty_windows.begin(), dirty_windows.end()), dirty_windows.end());
                    xcb_flush(conn);
                    glXWaitX();
                    for (xcb_window_t wid : dirty_windows) {
                        if (windows.count(wid) && !windows[wid].minimizing && !windows[wid].closing) {
                            ManagedWindow& mw = windows[wid];
                            if (mw.ext_sync_counter && mw.needs_frame_drawn) {
                                XSyncValue fv{};
                                if (XSyncQueryCounter(dpy, mw.ext_sync_counter, &fv)) {
                                    uint64_t fnum = ((uint64_t)(uint32_t)XSyncValueHigh32(fv) << 32) | (uint32_t)XSyncValueLow32(fv);
                                    if ((fnum & 1ULL) == 0ULL && fnum > mw.pending_frame_num) mw.pending_frame_num = fnum;
                                    else mw.needs_frame_drawn = false;
                                }
                            }
                            refresh_window_texture(mw);
                        }
                    }
                    bool affects_blur = false;
                    for (size_t i = 0; i < stacking_order.size(); ++i) {
                        xcb_window_t id = stacking_order[i];
                        if (!windows.count(id)) continue;
                        if (std::binary_search(dirty_windows.begin(), dirty_windows.end(), id)) affects_blur = true;
                        else if (affects_blur && (windows[id].has_alpha || windows[id].rule_opacity < 0.99f || windows[id].rule_blur == 1)) { blur_dirty = true; decor_dirty = true; break; }
                    }
                    dirty_windows.clear();
                }
                if (unredirected_win != XCB_NONE && !alt_tab_active && cached_tab && (cached_alt_l || cached_alt_r)) {
                    auto now_kp = std::chrono::steady_clock::now();
                    if (std::chrono::duration_cast<std::chrono::milliseconds>(now_kp - last_fs_key_poll).count() >= 30) {
                        last_fs_key_poll = now_kp;
                        auto* kmr = xcb_query_keymap_reply(conn, xcb_query_keymap(conn), nullptr);
                        if (kmr) {
                            auto key_down = [&](xcb_keycode_t kc) { return kc > 0 && ((kmr->keys[kc >> 3] >> (kc & 7)) & 1); };
                            if ((key_down(cached_alt_l) || key_down(cached_alt_r)) && key_down(cached_tab)) {
                                for (auto& kv : windows) {
                                    if (is_effective_fullscreen(kv.second)) {
                                        wm_minimize_window(kv.second);
                                        kv.second.minimized_hidden = true;
                                        release_window_texture(kv.second);
                                    }
                                }
                                restore_preferred_randr_modes();
                                update_fullscreen_unredirect();
                                XUngrabKeyboard(dpy, CurrentTime);
                                XUngrabPointer(dpy, CurrentTime);
                                xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, screen->root, XCB_CURRENT_TIME);
                                wm_cycle_windows(key_down(cached_shift_l) || key_down(cached_shift_r));
                                redraw_frames = 2;
                                xcb_flush(conn); XFlush(dpy);
                            }
                            free(kmr);
                        }
                    }
                }
                if (unredirected_win != XCB_NONE && !animating && !alt_tab_active && !win_menu.active && !fx_dlg.active && !expose_overview) {
                    dirty_windows.clear();
                    redraw_frames = 0;
                }
                if (redraw_frames > 0 || animating) {
                    render();
                    if (redraw_frames > 0) redraw_frames--;
                    bool hw_vblank = (cfg.vsync && glXGetVideoSyncSGI && glXWaitVideoSyncSGI && !is_software_gl);
                    if (!hw_vblank && (!cfg.vsync || !glXSwapIntervalEXT || glXCopySubBufferMESA || is_software_gl)) {
                        auto elapsed_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - frame_t0).count();
                        long target_us = (long)(1000000.0f / std::max(60.0f, max_refresh_hz));
                        if (elapsed_us < target_us) usleep(target_us - elapsed_us);
                    }
                } else {
                    XFlush(dpy);
                    xcb_flush(conn);

                    was_idle = true;
                    struct pollfd fds[2] = {
                        { xcb_get_file_descriptor(conn), POLLIN, 0 },
                        { inotify_fd, POLLIN, 0 }
                    };
                    xcb_window_t active_fs = unredirected_win;
                    if (active_fs == XCB_NONE) {
                        for (const auto& kv : windows)
                            if (is_effective_fullscreen(kv.second)) { active_fs = kv.first; break; }
                    }
                    int wait_ms = (active_fs != XCB_NONE && !alt_tab_active) ? 25 : 100;
                    if (g_running) poll(fds, (inotify_fd >= 0) ? 2 : 1, wait_ms);
                    if (active_fs != XCB_NONE && !alt_tab_active && cached_tab && (cached_alt_l || cached_alt_r)) {
                        auto* kmr = xcb_query_keymap_reply(conn, xcb_query_keymap(conn), nullptr);
                        if (kmr) {
                            auto key_down = [&](xcb_keycode_t kc) { return kc > 0 && ((kmr->keys[kc >> 3] >> (kc & 7)) & 1); };
                            if ((key_down(cached_alt_l) || key_down(cached_alt_r)) && key_down(cached_tab)) {
                                for (auto& kv : windows) {
                                    if (is_effective_fullscreen(kv.second)) {
                                        wm_minimize_window(kv.second);
                                        kv.second.minimized_hidden = true;
                                        xcb_unmap_window(conn, kv.first);
                                    }
                                }
                                xcb_flush(conn); XSync(dpy, False);
                                restore_preferred_randr_modes();
                                auto* rg = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, screen->root), nullptr);
                                if (rg && rg->width > 0 && rg->height > 0) handle_screen_resize(rg->width, rg->height);
                                free(rg);
                                update_fullscreen_unredirect();
                                xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, screen->root, XCB_CURRENT_TIME);
                                wm_cycle_windows(key_down(cached_shift_l) || key_down(cached_shift_r));
                                redraw_frames = 2;
                                xcb_flush(conn); XFlush(dpy);
                            }
                            free(kmr);
                        }
                    }
                }
            }
        }
    public:
        void restore_preferred_randr_modes() {
            if (!dpy || !screen) return;
            XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, screen->root);
            if (!res) return;
            for (int i = 0; i < res->ncrtc; ++i) {
                XRRCrtcInfo* ci = XRRGetCrtcInfo(dpy, res, res->crtcs[i]);
                if (ci && ci->noutput > 0 && ci->mode != None) {
                    XRROutputInfo* oi = XRRGetOutputInfo(dpy, res, ci->outputs[0]);
                    if (oi && oi->npreferred > 0 && oi->nmode > 0 && ci->mode != oi->modes[0]) {
                        XRRSetCrtcConfig(dpy, res, res->crtcs[i], CurrentTime, ci->x, ci->y, oi->modes[0], ci->rotation, ci->outputs, ci->noutput);
                    }
                    if (oi) XRRFreeOutputInfo(oi);
                }
                if (ci) XRRFreeCrtcInfo(ci);
            }
            XRRFreeScreenResources(res);
            XSync(dpy, False);
        }

        void cleanup() {
            if (!conn) {
                if (dpy) { XCloseDisplay(dpy); dpy = nullptr; }
                return;
            }
            cancel_all_grabs();
            unredirected_win = XCB_NONE;
            if (inotify_fd >= 0) { close(inotify_fd); inotify_fd = -1; }
            restore_preferred_randr_modes();
            // Unredirect & hide composite overlay first so X11 renders mapped windows immediately during handover
            if (gl_ctx) { glXMakeCurrent(dpy, None, nullptr); }
            if (glx_overlay_win) { glXDestroyWindow(dpy, glx_overlay_win); glx_overlay_win = 0; }
            if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) { xcb_destroy_window(conn, gl_child_win); gl_child_win = XCB_NONE; }
            if (overlay_win != XCB_NONE) {
                XShapeCombineMask(dpy, overlay_win, ShapeBounding, 0, 0, None, ShapeSet);
                XShapeCombineMask(dpy, overlay_win, ShapeInput, 0, 0, None, ShapeSet);
                xcb_unmap_window(conn, overlay_win);
                overlay_win = XCB_NONE;
            }
            if (subwindows_redirected) {
                xcb_composite_unredirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
                xcb_composite_release_overlay_window(conn, screen->root);
                subwindows_redirected = false;
            }
            g_crash_conn = nullptr; g_crash_root = XCB_NONE;
            // Restore ALL windows (including minimized & other workspaces) to NormalState and map them before releasing WM_S0
            for (auto& kv : windows) {
                xcb_window_t id = kv.first;
                ManagedWindow& mw = kv.second;
                if (mw.closing || mw.is_special_type) continue;
                uint32_t norm_st[2] = {1, XCB_NONE};
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, id, atom_icccm_state, atom_icccm_state, 32, 2, norm_st);
                xcb_delete_property(conn, id, atom_wm_state);
                mw.minimized_hidden = false;
                mw.minimizing = false;
                uint32_t or_off = 0;
                xcb_change_window_attributes(conn, id, XCB_CW_OVERRIDE_REDIRECT, &or_off);
                int nx = std::max(0, (int)mw.x), ny = std::max(0, (int)mw.y);
                int th = mw.no_decor ? 0 : (int)titlebar_h();
                uint32_t geom[4] = {(uint32_t)nx, (uint32_t)ny, (uint32_t)std::max<int>(1, mw.width), (uint32_t)std::max<int>(1, (int)mw.height - th)};
                xcb_configure_window(conn, id, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y | XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, geom);
                xcb_map_window(conn, id);
            }
            xcb_flush(conn);
            XSync(dpy, False);
            // Now release SubstructureRedirect and WM_Sn so incoming Openbox/IceWM/Fluxbox adopts all mapped clients cleanly
            uint32_t early_zero = 0;
            xcb_change_window_attributes(conn, screen->root, XCB_CW_EVENT_MASK, &early_zero);
            if (!compositor_only && atom_wm_sn != XCB_ATOM_NONE) xcb_set_selection_owner(conn, XCB_NONE, atom_wm_sn, XCB_CURRENT_TIME);
            xcb_ungrab_key(conn, XCB_GRAB_ANY, screen->root, XCB_MOD_MASK_ANY);
            xcb_ungrab_button(conn, XCB_BUTTON_INDEX_ANY, screen->root, XCB_MOD_MASK_ANY);
            if (atom_cm_sn != XCB_ATOM_NONE) xcb_set_selection_owner(conn, XCB_NONE, atom_cm_sn, XCB_CURRENT_TIME);
            xcb_flush(conn);
            XSync(dpy, False);
            for (auto& kv : windows) {
                if (kv.second.decor_win != XCB_NONE) { xcb_destroy_window(conn, kv.second.decor_win); kv.second.decor_win = XCB_NONE; }
                if (!kv.second.no_decor && !kv.second.minimized_hidden) {
                    uint32_t pos[2] = {(uint32_t)std::max(0, (int)kv.second.x), (uint32_t)std::max(0, (int)kv.second.y)};
                    xcb_configure_window(conn, kv.first, XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y, pos);
                }
                if (kv.second.damage != XCB_NONE) xcb_damage_destroy(conn, kv.second.damage);
                if (kv.second.child_damage != XCB_NONE) xcb_damage_destroy(conn, kv.second.child_damage);
                if (kv.second.title_tex) glDeleteTextures(1, &kv.second.title_tex);
                if (kv.second.icon_tex) glDeleteTextures(1, &kv.second.icon_tex);
                release_window_texture(kv.second);
            }
            XDefineCursor(dpy, screen->root, None);
            last_cur = 0; last_cur_win = XCB_NONE;
            for (Cursor c : {cur_arrow, cur_move, cur_se, cur_sw, cur_h, cur_v}) if (c) XFreeCursor(dpy, c);
        if (gl_ctx) {
            if (wp_glx_pixmap) { glXReleaseTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, wp_glx_pixmap); }
            if (wp_texture) glDeleteTextures(1, &wp_texture);
            for (int w = 0; w < 4; ++w) if (ws_osd_tex[w]) glDeleteTextures(1, &ws_osd_tex[w]);
            if (win_menu.tex[0]) glDeleteTextures(11, win_menu.tex);
            if (fx_dlg.tex[0]) glDeleteTextures(7, fx_dlg.tex);
            if (scene_fbo) glDeleteFramebuffers(1, &scene_fbo);
            if (scene_tex) glDeleteTextures(1, &scene_tex);
            glDeleteFramebuffers(2, blur_fbo);
            glDeleteTextures(2, blur_tex);
            if (mesh_vao) glDeleteVertexArrays(1, &mesh_vao);
            if (mesh_vbo) glDeleteBuffers(1, &mesh_vbo);
            if (quad_vao) glDeleteVertexArrays(1, &quad_vao);
            if (quad_vbo) glDeleteBuffers(1, &quad_vbo);
            if (shader_prog) glDeleteProgram(shader_prog);
            if (kawase_down_prog) glDeleteProgram(kawase_down_prog);
            if (kawase_up_prog) glDeleteProgram(kawase_up_prog);
            if (wp_prog) glDeleteProgram(wp_prog);
            glXMakeCurrent(dpy, None, nullptr);
            glXDestroyContext(dpy, gl_ctx);
        }
        if (glx_overlay_win) glXDestroyWindow(dpy, glx_overlay_win);
        if (gl_child_win != XCB_NONE && gl_child_win != overlay_win) { xcb_destroy_window(conn, gl_child_win); gl_child_win = XCB_NONE; }
        xcb_flush(conn);
        if (hot_corner_win != XCB_NONE) { xcb_unmap_window(conn, hot_corner_win); xcb_destroy_window(conn, hot_corner_win); hot_corner_win = XCB_NONE; }
        if (owner_win != XCB_NONE) {
            if (atom_wm_sn != XCB_ATOM_NONE) xcb_set_selection_owner(conn, XCB_NONE, atom_wm_sn, XCB_CURRENT_TIME);
            if (atom_cm_sn != XCB_ATOM_NONE) xcb_set_selection_owner(conn, XCB_NONE, atom_cm_sn, XCB_CURRENT_TIME);
            xcb_destroy_window(conn, owner_win);
            owner_win = XCB_NONE;
        }
        windows.clear(); damage_to_win.clear(); client_to_frame.clear(); stacking_order.clear(); configured_desks.clear(); last_top_layers.clear();
        xcb_flush(conn);
        XSync(dpy, False);
        if (cached_font_desc) { pango_font_description_free(cached_font_desc); cached_font_desc = nullptr; }
        if (dpy) { XCloseDisplay(dpy); dpy = nullptr; conn = nullptr; }
    }
};
void handle_sig(int sig) {
    if (sig == SIGSEGV || sig == SIGABRT) {
        if (g_crash_conn && g_crash_root != XCB_NONE) {
            xcb_composite_unredirect_subwindows(g_crash_conn, g_crash_root, XCB_COMPOSITE_REDIRECT_MANUAL);
            xcb_composite_release_overlay_window(g_crash_conn, g_crash_root);
            xcb_flush(g_crash_conn);
        }
#ifdef __GLIBC__
        void* frames[32];
        int n = backtrace(frames, 32);
        const char* msg = "\n[OxygenKWM CRASH BACKTRACE]\n";
        if (write(2, msg, strlen(msg)) < 0) {}
        backtrace_symbols_fd(frames, n, 2);
#endif
        _exit(128 + sig);
    }
    g_running = 0;
}
int main(int argc, char** argv) {
    bool replace = false, comp_only = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--replace") replace = true;
        else if (a == "--compositor-only" || a == "--no-wm") comp_only = true;
    }
    std::signal(SIGINT, handle_sig); std::signal(SIGTERM, handle_sig);
    std::signal(SIGSEGV, handle_sig); std::signal(SIGABRT, handle_sig); std::signal(SIGCHLD, SIG_IGN);
    Compositor comp; if (!comp.init(replace, comp_only)) { comp.cleanup(); return 1; }
    comp.run(); comp.cleanup(); return 0;
}
