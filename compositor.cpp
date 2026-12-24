#define GL_GLEXT_PROTOTYPES
#include <X11/Xlib-xcb.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <X11/extensions/shape.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <xcb/xcb.h>
#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/xfixes.h>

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
#include <poll.h>
#include <chrono>
static volatile sig_atomic_t g_running = 1;

PFNGLXBINDTEXIMAGEEXTPROC glXBindTexImageEXT = nullptr;
PFNGLXRELEASETEXIMAGEEXTPROC glXReleaseTexImageEXT = nullptr;
PFNGLXSWAPINTERVALEXTPROC glXSwapIntervalEXT = nullptr;
PFNGLXCOPYSUBBUFFERMESAPROC glXCopySubBufferMESA = nullptr;

struct Config {
    float corner_radius = 10.0f;
    float shadow_size = 16.0f;
    float wobble_strength = 0.0f;
    float magic_lamp_speed = 0.14f;
    float fade_speed = 0.14f;
    float inactive_dim = 0.12f;
    int vsync = 1;
    int fade_minimize = 1;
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

void main() {
    vec2 center = uWinRect.xy + uWinRect.zw * 0.5;
    vec2 scaledSize = uWinRect.zw * uScale;
    vec2 topLeft = center - scaledSize * 0.5;
    vec2 wobble = uWobbleOffset * (aPos.y * aPos.y) * 1.25;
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
    gl_Position = vec4(ndc.x, -ndc.y, 0.0, 1.0);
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
uniform bool uUseBlur;

float roundedBoxSDF(vec2 centerPos, vec2 size, float radius) {
    return length(max(abs(centerPos) - size + radius, 0.0)) - radius;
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
        vec4 texColor = texture(uWindowTex, innerUV);
        if (uNoDecor) {
            FragColor = vec4(texColor.rgb, texColor.a * uOpacity);
            return;
        }
        vec3 baseRGB = texColor.rgb;
        if (texColor.a < 0.99) {
            vec3 blurredBg = uUseBlur ? texture(uBlurTex, ScreenUV).rgb : vec3(0.14, 0.17, 0.22);
            baseRGB = blurredBg * (1.0 - texColor.a) + texColor.rgb;
        }
        baseRGB = mix(baseRGB, vec3(0.05, 0.06, 0.09), uDimAmount);
        float borderBand = smoothstep(-1.8, -0.8, dist) * (1.0 - smoothstep(-0.8, 0.2, dist));
        float borderAlpha = (uDimAmount < 0.01) ? 0.16 : 0.07;
        baseRGB = mix(baseRGB, vec3(0.85, 0.90, 0.98), borderBand * borderAlpha);
        vec4 shadowCol = vec4(0.0, 0.0, 0.0, shadowAlpha);
        vec4 finalCol = mix(shadowCol, vec4(baseRGB, 1.0), winAlpha);
        FragColor = vec4(finalCol.rgb, finalCol.a * uOpacity);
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

struct ManagedWindow {
    xcb_window_t id;
    xcb_window_t client_id = XCB_NONE;
    int16_t x = 0, y = 0;
    uint16_t width = 1, height = 1;
    float cur_x = 0.0f, cur_y = 0.0f, cur_w = 1.0f, cur_h = 1.0f;
    bool is_maximized = false;
    xcb_pixmap_t pixmap = XCB_NONE;
    GLXPixmap glx_pixmap = 0;
    GLuint texture = 0;
    xcb_damage_damage_t damage = XCB_NONE;
    xcb_damage_damage_t child_damage = XCB_NONE;
    bool closing = false;
    bool minimizing = false;
    bool minimized_hidden = false;
    bool no_decor = false;
    bool has_alpha = false;
    bool is_fullscreen = false;
    float hover_scale = 1.0f;
    float opacity = 0.0f;
    float rule_opacity = 1.0f;
    float scale = 0.94f;
    float dim = 0.0f;
    float minimize_progress = 0.0f;
    float icon_x = -1.0f, icon_y = -1.0f;
    float wobble_x = 0.0f, wobble_y = 0.0f;
    float vel_x = 0.0f, vel_y = 0.0f;
};

class Compositor {
private:
    Display* dpy = nullptr;
    xcb_connection_t* conn = nullptr;
    xcb_screen_t* screen = nullptr;
    xcb_window_t overlay_win = XCB_NONE;
    GLXWindow glx_overlay_win = 0;
    GLXContext gl_ctx = nullptr;
    GLXFBConfig fb_config = nullptr;
    GLXFBConfig fb_config_rgb = nullptr;
    Config cfg;

    GLuint shader_prog = 0, kawase_down_prog = 0, kawase_up_prog = 0, wp_prog = 0;
    GLint u_screen_size, u_win_rect, u_win_size, u_scale, u_opacity, u_radius, u_shadow_size;
    GLint u_dim_amount, u_no_decor, u_use_blur, u_wobble, u_min_prog, u_dock_target, u_win_tex, u_blur_tex;
    GLint u_down_half = -1, u_up_half = -1;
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

    xcb_window_t active_client = XCB_NONE;
    xcb_window_t cached_focused_frame = XCB_NONE;
    bool expose_overview = false;
    float expose_progress = 0.0f;
    bool blur_dirty = true;
    bool was_idle = false;
    int redraw_frames = 1;
    int damage_event_base = 0;
    int inotify_fd = -1;
    xcb_keycode_t cached_f9 = 0, cached_esc = 0;
    xcb_timestamp_t last_key_time = 0;

    xcb_atom_t atom_win_type, atom_dock, atom_desktop, atom_notification, atom_popup;
    xcb_atom_t atom_wm_state, atom_state_hidden, atom_state_fullscreen, atom_max_h, atom_max_v, atom_root_pmap, atom_active_win, atom_icccm_state, atom_icon_geom;
    xcb_window_t owner_win = XCB_NONE;
    xcb_window_t hot_corner_win = XCB_NONE;
    int hover_x = -1, hover_y = -1;

    void load_config() {
        opacity_rules.clear();
        const char* home = getenv("HOME");
        if (!home) return;
        std::string cfg_path = std::string(home) + "/.config/my_compositor.conf";
        std::ifstream file(cfg_path);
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
                << "vsync=1\n"
                << "# Per-app opacity example: opacity_rule=alacritty:0.92\n";
            out.close();
            file.open(cfg_path);
        }
        std::string line;
        while (std::getline(file, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), val = line.substr(eq + 1);
            if (k == "opacity_rule") {
                auto colon = val.find(':');
                if (colon != std::string::npos) {
                    std::string cls = val.substr(0, colon);
                    for (char& c : cls) c = std::tolower(c);
                    try { opacity_rules[cls] = std::clamp(std::stof(val.substr(colon + 1)), 0.1f, 1.0f); } catch (...) {}
                }
                continue;
            }
            float v = 0.0f; try { v = std::stof(val); } catch (...) { continue; }
            if (k == "corner_radius") cfg.corner_radius = v;
            else if (k == "shadow_size") cfg.shadow_size = v;
            else if (k == "wobble_strength") cfg.wobble_strength = v;
            else if (k == "magic_lamp_speed") cfg.magic_lamp_speed = v;
            else if (k == "fade_speed") cfg.fade_speed = std::clamp(v, 0.03f, 0.5f);
            else if (k == "inactive_dim") cfg.inactive_dim = v;
            else if (k == "vsync") cfg.vsync = (int)v;
            else if (k == "fade_minimize") cfg.fade_minimize = (int)v;
        }
    }

    xcb_atom_t get_atom(const char* name) {
        auto* reply = xcb_intern_atom_reply(conn, xcb_intern_atom(conn, 0, strlen(name), name), nullptr);
        xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
        free(reply);
        return atom;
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

    float get_window_rule_opacity(xcb_window_t win) {
        auto check_class = [&](xcb_window_t w) -> float {
            auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 64), nullptr);
            float matched = 1.0f;
            if (reply && reply->type == XCB_ATOM_STRING) {
                std::string raw((const char*)xcb_get_property_value(reply), xcb_get_property_value_length(reply));
                for (char& c : raw) c = (c == '\0') ? ' ' : std::tolower(c);
                for (const auto& kv : opacity_rules) if (raw.find(kv.first) != std::string::npos) { matched = kv.second; break; }
            }
            free(reply);
            return matched;
        };
        float op = check_class(win);
        if (op < 0.99f) return op;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, win), nullptr);
        if (tree) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) { op = check_class(children[i]); if (op < 0.99f) break; }
            free(tree);
        }
        return op;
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

    bool is_frame_focused(const ManagedWindow& mw) {
        if (active_client == XCB_NONE) return true;
        return (mw.id == active_client || mw.client_id == active_client);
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
            active_client = *(xcb_window_t*)xcb_get_property_value(reply);
            cached_focused_frame = client_to_frame.count(active_client) ? client_to_frame[active_client] : active_client;
        }
        free(reply);
        blur_dirty = true;
    }

    void update_wallpaper() {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_root_pmap, XCB_ATOM_PIXMAP, 0, 1), nullptr);
        if (reply && reply->type == XCB_ATOM_PIXMAP && reply->format == 32) {
            xcb_pixmap_t pm = *(xcb_pixmap_t*)xcb_get_property_value(reply);
            if (pm != XCB_NONE) {
                if (wp_glx_pixmap) { glXReleaseTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, wp_glx_pixmap); wp_glx_pixmap = 0; }
                if (wp_texture) { glDeleteTextures(1, &wp_texture); wp_texture = 0; }
                const int attribs[] = { GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT, GLX_TEXTURE_FORMAT_RGB_EXT, None };
                wp_glx_pixmap = glXCreatePixmap(dpy, fb_config_rgb, pm, attribs);
                if (wp_glx_pixmap) {
                    glGenTextures(1, &wp_texture); glBindTexture(GL_TEXTURE_2D, wp_texture);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                    glXBindTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
                }
            }
        }
        free(reply);
    }

    GLuint compile_shader(GLenum type, const char* src) {
        GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, nullptr); glCompileShader(s); return s;
    }

    GLuint link_program(const char* vs_code, const char* fs_code) {
        GLuint vs = compile_shader(GL_VERTEX_SHADER, vs_code), fs = compile_shader(GL_FRAGMENT_SHADER, fs_code);
        GLuint prog = glCreateProgram(); glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
        glDeleteShader(vs); glDeleteShader(fs); return prog;
    }

    void setup_fbo(GLuint& fbo, GLuint& tex, int w, int h) {
        glGenFramebuffers(1, &fbo); glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    void setup_gl_resources() {
        shader_prog = link_program(vertex_shader_src, fragment_shader_src);
        kawase_down_prog = link_program(simple_quad_vs, kawase_down_fs);
        kawase_up_prog = link_program(simple_quad_vs, kawase_up_fs);
        wp_prog = link_program(simple_quad_vs, wallpaper_fs);
        glUseProgram(wp_prog);
        glUniform1i(glGetUniformLocation(wp_prog, "uTex"), 0);

        u_screen_size = glGetUniformLocation(shader_prog, "uScreenSize");
        u_win_rect = glGetUniformLocation(shader_prog, "uWinRect");
        u_win_size = glGetUniformLocation(shader_prog, "uWinSize");
        u_scale = glGetUniformLocation(shader_prog, "uScale");
        u_opacity = glGetUniformLocation(shader_prog, "uOpacity");
        u_radius = glGetUniformLocation(shader_prog, "uRadius");
        u_shadow_size = glGetUniformLocation(shader_prog, "uShadowSize");
        u_dim_amount = glGetUniformLocation(shader_prog, "uDimAmount");
        u_no_decor = glGetUniformLocation(shader_prog, "uNoDecor");
        u_use_blur = glGetUniformLocation(shader_prog, "uUseBlur");
        u_wobble = glGetUniformLocation(shader_prog, "uWobbleOffset");
        u_min_prog = glGetUniformLocation(shader_prog, "uMinimizeProgress");
        u_dock_target = glGetUniformLocation(shader_prog, "uDockTarget");
        u_win_tex = glGetUniformLocation(shader_prog, "uWindowTex");
        u_blur_tex = glGetUniformLocation(shader_prog, "uBlurTex");
        glUseProgram(shader_prog); glUniform1i(u_win_tex, 0); glUniform1i(u_blur_tex, 1);
        u_down_half = glGetUniformLocation(kawase_down_prog, "uHalfPixel");
        u_up_half = glGetUniformLocation(kawase_up_prog, "uHalfPixel");

        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
        setup_fbo(scene_fbo, scene_tex, sw, sh);
        setup_fbo(blur_fbo[0], blur_tex[0], sw / 2, sh / 2);
        setup_fbo(blur_fbo[1], blur_tex[1], sw / 4, sh / 4);

        const int GRID = 6;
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

    void bind_window_texture(ManagedWindow& mw) {
        release_window_texture(mw);
        mw.pixmap = xcb_generate_id(conn);
        xcb_composite_name_window_pixmap(conn, mw.id, mw.pixmap);
        auto* pgeom = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, mw.pixmap), nullptr);
        if (!pgeom) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; return; }
        mw.has_alpha = (pgeom->depth == 32); free(pgeom);
        const int attribs[] = { GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT, mw.has_alpha ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None };
        xcb_flush(conn);
        mw.glx_pixmap = glXCreatePixmap(dpy, mw.has_alpha ? fb_config : fb_config_rgb, mw.pixmap, attribs);
        xcb_flush(conn);
        if (!mw.glx_pixmap) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; return; }
        glGenTextures(1, &mw.texture); glBindTexture(GL_TEXTURE_2D, mw.texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glXBindTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
    }

    void release_window_texture(ManagedWindow& mw) {
        if (mw.glx_pixmap) { glXReleaseTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, mw.glx_pixmap); mw.glx_pixmap = 0; }
        if (mw.texture) { glDeleteTextures(1, &mw.texture); mw.texture = 0; }
        if (mw.pixmap != XCB_NONE) { xcb_free_pixmap(conn, mw.pixmap); mw.pixmap = XCB_NONE; }
    }

    void refresh_window_texture(ManagedWindow& mw) {
        if (mw.damage != XCB_NONE) xcb_damage_subtract(conn, mw.damage, XCB_NONE, XCB_NONE);
        if (mw.child_damage != XCB_NONE) xcb_damage_subtract(conn, mw.child_damage, XCB_NONE, XCB_NONE);
        if (mw.glx_pixmap && mw.texture) {
            glBindTexture(GL_TEXTURE_2D, mw.texture);
            glXReleaseTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT);
            glXBindTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
        }
    }
    void set_overlay_passthrough(bool passthrough) {
        if (cached_esc) {
            if (!passthrough) xcb_grab_key(conn, 1, screen->root, XCB_MOD_MASK_ANY, cached_esc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
            else xcb_ungrab_key(conn, cached_esc, screen->root, XCB_MOD_MASK_ANY);
        }
        uint32_t mask = passthrough ? 0 : (XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_POINTER_MOTION);
        xcb_change_window_attributes(conn, overlay_win, XCB_CW_EVENT_MASK, &mask);
        if (glx_overlay_win) xcb_change_window_attributes(conn, glx_overlay_win, XCB_CW_EVENT_MASK, &mask);
        if (passthrough) {
            XShapeCombineRectangles(dpy, overlay_win, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);
            if (glx_overlay_win) XShapeCombineRectangles(dpy, glx_overlay_win, ShapeInput, 0, 0, nullptr, 0, ShapeSet, Unsorted);
        } else {
            XRectangle rect = {0, 0, (unsigned short)screen->width_in_pixels, (unsigned short)screen->height_in_pixels};
            XShapeCombineRectangles(dpy, overlay_win, ShapeInput, 0, 0, &rect, 1, ShapeSet, Unsorted);
            if (glx_overlay_win) XShapeCombineRectangles(dpy, glx_overlay_win, ShapeInput, 0, 0, &rect, 1, ShapeSet, Unsorted);
        }
        XSync(dpy, False);
    }

    void init_config_watcher() {
        const char* home = getenv("HOME");
        if (!home) return;
        if (inotify_fd >= 0) close(inotify_fd);
        inotify_fd = inotify_init1(IN_NONBLOCK);
        if (inotify_fd >= 0) {
            std::string dir = std::string(home) + "/.config";
            inotify_add_watch(inotify_fd, dir.c_str(), IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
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
            if (ev->len > 0 && std::string(ev->name) == "my_compositor.conf") reload = true;
            ptr += sizeof(struct inotify_event) + ev->len;
        }
        if (reload) {
            int prev_vsync = cfg.vsync;
            load_config();
            
            for (auto& kv : windows) kv.second.rule_opacity = kv.second.no_decor ? 1.0f : get_window_rule_opacity(kv.first);
            if (glXSwapIntervalEXT && cfg.vsync != prev_vsync) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);
            blur_dirty = true;
            redraw_frames = 1;
        }
    }

    void focus_window(xcb_window_t frame) {
        xcb_window_t target = frame;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, frame), nullptr);
        if (tree && xcb_query_tree_children_length(tree) > 0) target = xcb_query_tree_children(tree)[xcb_query_tree_children_length(tree) - 1];
        free(tree);
        uint32_t values[] = {XCB_STACK_MODE_ABOVE};
        xcb_configure_window(conn, frame, XCB_CONFIG_WINDOW_STACK_MODE, values);
        xcb_client_message_event_t ev = {XCB_CLIENT_MESSAGE, 32, 0, target, atom_active_win};
        ev.data.data32[0] = 2; ev.data.data32[1] = XCB_CURRENT_TIME;
        xcb_send_event(conn, 0, screen->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char*)&ev);
        xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, target, XCB_CURRENT_TIME);
        xcb_flush(conn);
    }

    void run_kawase_blur() {
        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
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
            glUniform1f(glGetUniformLocation(wp_prog, "uDim"), expose_progress * 0.45f);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, wp_texture); glDrawArrays(GL_TRIANGLES, 0, 6);
        } else { glClearColor(0.11f, 0.14f, 0.19f, 1.0f); glClear(GL_COLOR_BUFFER_BIT); }
    }
public:
    bool init() {
        load_config();  init_config_watcher();
        dpy = XOpenDisplay(nullptr); if (!dpy) return false;
        XSetErrorHandler([](Display*, XErrorEvent*) -> int { return 0; });
        conn = XGetXCBConnection(dpy); XSetEventQueueOwner(dpy, XCBOwnsEventQueue);
        screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;
        const auto* dmg_ext = xcb_get_extension_data(conn, &xcb_damage_id);
        if (dmg_ext && dmg_ext->present) { damage_event_base = dmg_ext->first_event; xcb_damage_query_version(conn, XCB_DAMAGE_MAJOR_VERSION, XCB_DAMAGE_MINOR_VERSION); }
        glXBindTexImageEXT = (PFNGLXBINDTEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXBindTexImageEXT");
        glXReleaseTexImageEXT = (PFNGLXRELEASETEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXReleaseTexImageEXT");
        glXSwapIntervalEXT = (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((const GLubyte*)"glXSwapIntervalEXT");
        glXCopySubBufferMESA = (PFNGLXCOPYSUBBUFFERMESAPROC)glXGetProcAddress((const GLubyte*)"glXCopySubBufferMESA");
        if (!glXBindTexImageEXT || !glXReleaseTexImageEXT) return false;

        atom_win_type = get_atom("_NET_WM_WINDOW_TYPE"); atom_dock = get_atom("_NET_WM_WINDOW_TYPE_DOCK");
        atom_desktop = get_atom("_NET_WM_WINDOW_TYPE_DESKTOP"); atom_notification = get_atom("_NET_WM_WINDOW_TYPE_NOTIFICATION");
        atom_popup = get_atom("_NET_WM_WINDOW_TYPE_POPUP_MENU"); atom_wm_state = get_atom("_NET_WM_STATE");
        atom_state_hidden = get_atom("_NET_WM_STATE_HIDDEN");
        atom_state_fullscreen = get_atom("_NET_WM_STATE_FULLSCREEN");
        atom_max_h = get_atom("_NET_WM_STATE_MAXIMIZED_HORZ");
        atom_max_v = get_atom("_NET_WM_STATE_MAXIMIZED_VERT"); atom_root_pmap = get_atom("_XROOTPMAP_ID");
        atom_active_win = get_atom("_NET_ACTIVE_WINDOW"); atom_icccm_state = get_atom("WM_STATE");
        atom_icon_geom = get_atom("_NET_WM_ICON_GEOMETRY");

        owner_win = xcb_generate_id(conn);
        xcb_create_window(conn, XCB_COPY_FROM_PARENT, owner_win, screen->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, 0, nullptr);
        xcb_set_selection_owner(conn, owner_win, get_atom("_NET_WM_CM_S0"), XCB_CURRENT_TIME);
        xcb_composite_redirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
        auto* ov = xcb_composite_get_overlay_window_reply(conn, xcb_composite_get_overlay_window(conn, screen->root), nullptr);
        if (!ov) return false;
        overlay_win = ov->overlay_win; free(ov);
        uint32_t ov_override = 1;
        xcb_change_window_attributes(conn, overlay_win, XCB_CW_OVERRIDE_REDIRECT, &ov_override);
        xcb_composite_unredirect_window(conn, overlay_win, XCB_COMPOSITE_REDIRECT_MANUAL);
        hot_corner_win = xcb_generate_id(conn);
        uint32_t hc_mask = XCB_EVENT_MASK_ENTER_WINDOW;
        xcb_create_window(conn, XCB_COPY_FROM_PARENT, hot_corner_win, screen->root, 0, 0, 2, 2, 0,
                          XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, XCB_CW_EVENT_MASK, &hc_mask);
        xcb_map_window(conn, hot_corner_win);
        raise_hot_corner();

        uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(conn, screen->root, XCB_CW_EVENT_MASK, &mask);
        cached_f9 = XKeysymToKeycode(dpy, XK_F9); cached_esc = XKeysymToKeycode(dpy, XK_Escape);
        for (uint16_t m : std::initializer_list<uint16_t>{0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK})
            if (cached_f9) xcb_grab_key(conn, 1, screen->root, XCB_MOD_MASK_4 | m, cached_f9, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);

        int rgba_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGBA_EXT, True, GLX_ALPHA_SIZE, 8, None };
        int rgb_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_ALPHA_SIZE, 0, None };
        int win_a[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_DOUBLEBUFFER, True, GLX_SWAP_METHOD_OML, GLX_SWAP_COPY_OML, None };
        int c1 = 0, c2 = 0, c3 = 0;
        GLXFBConfig *f1 = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgba_a, &c1), *f2 = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgb_a, &c2), *f3 = glXChooseFBConfig(dpy, DefaultScreen(dpy), win_a, &c3);
        if (!f1 || !c1) return false;
        fb_config = f1[0]; fb_config_rgb = (f2 && c2) ? f2[0] : fb_config;
        GLXFBConfig ov_cfg = fb_config;
        if (f3) { for (int i = 0; i < c3; ++i) { int v = 0; glXGetFBConfigAttrib(dpy, f3[i], GLX_VISUAL_ID, &v); if ((xcb_visualid_t)v == screen->root_visual) { ov_cfg = f3[i]; break; } } XFree(f3); }
        if (f2) XFree(f2);
        gl_ctx = glXCreateNewContext(dpy, ov_cfg, GLX_RGBA_TYPE, nullptr, True); XFree(f1);
        glx_overlay_win = glXCreateWindow(dpy, ov_cfg, overlay_win, nullptr);
        uint32_t glx_ov_override = 1;
        xcb_change_window_attributes(conn, glx_overlay_win, XCB_CW_OVERRIDE_REDIRECT, &glx_ov_override);
        xcb_atom_t skip_tb = get_atom("_NET_WM_STATE_SKIP_TASKBAR");
        xcb_atom_t skip_pg = get_atom("_NET_WM_STATE_SKIP_PAGER");
        xcb_atom_t skip_states[2] = { skip_tb, skip_pg };
        for (xcb_window_t w : {overlay_win, (xcb_window_t)glx_overlay_win, owner_win}) {
            if (w != XCB_NONE) {
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, w, atom_win_type, XCB_ATOM_ATOM, 32, 1, &atom_desktop);
                xcb_change_property(conn, XCB_PROP_MODE_REPLACE, w, atom_wm_state, XCB_ATOM_ATOM, 32, 2, skip_states);
            }
        }
        set_overlay_passthrough(true);
        glXMakeCurrent(dpy, glx_overlay_win, gl_ctx);
        if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, glx_overlay_win, cfg.vsync);

        glEnable(GL_BLEND); glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        dirty_windows.reserve(16); stacking_order.reserve(32); last_overview_slots.reserve(16);
        setup_gl_resources(); update_wallpaper(); update_active_window();
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, screen->root), nullptr);
        if (tree) { xcb_window_t* ch = xcb_query_tree_children(tree); for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) add_window(ch[i]); free(tree); }
        xcb_flush(conn); return true;
    }

    void add_window(xcb_window_t win, bool from_map_event = false) {
        if (win == overlay_win || win == glx_overlay_win || win == owner_win || win == screen->root || win == hot_corner_win) return;
        if (windows.count(win)) {
            ManagedWindow& mw = windows[win];
            bool was_minimized = (mw.minimizing || mw.minimized_hidden);
            mw.closing = false; mw.minimizing = false; mw.minimized_hidden = false;
            if (was_minimized) {
                update_icon_geometry(mw);
                mw.minimize_progress = std::max(mw.minimize_progress, 0.95f);
                mw.opacity = 1.0f; mw.scale = 1.0f;
            } else {
                mw.minimize_progress = 0.0f;
                mw.opacity = mw.no_decor ? 1.0f : 0.0f; mw.scale = mw.no_decor ? 1.0f : 0.94f;
            }
            bind_window_texture(mw); blur_dirty = true; redraw_frames = 1; return;
        }
        auto* attr = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, win), nullptr);
        auto* geom = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, win), nullptr);
        if (!attr || !geom || (!from_map_event && attr->map_state != XCB_MAP_STATE_VIEWABLE) || attr->_class == XCB_WINDOW_CLASS_INPUT_ONLY) { free(attr); free(geom); return; }
        ManagedWindow mw; mw.id = win; mw.client_id = resolve_client_window(win);
        mw.x = geom->x; mw.y = geom->y; mw.width = geom->width; mw.height = geom->height;
        mw.cur_x = mw.x; mw.cur_y = mw.y; mw.cur_w = mw.width; mw.cur_h = mw.height;
        mw.is_maximized = check_wm_tree_prop(win, atom_wm_state, {atom_max_h, atom_max_v});
        mw.is_fullscreen = check_wm_tree_prop(win, atom_wm_state, {atom_state_fullscreen});
        mw.no_decor = mw.is_fullscreen || attr->override_redirect || check_wm_tree_prop(win, atom_win_type, {atom_dock, atom_desktop, atom_notification, atom_popup});
        if (mw.no_decor) { mw.opacity = 1.0f; mw.scale = 1.0f; }
        mw.rule_opacity = mw.no_decor ? 1.0f : get_window_rule_opacity(win);
        mw.damage = xcb_generate_id(conn);
        xcb_damage_create(conn, mw.damage, win, XCB_DAMAGE_REPORT_LEVEL_BOUNDING_BOX);
        xcb_damage_subtract(conn, mw.damage, XCB_NONE, XCB_NONE);
        damage_to_win[mw.damage] = win;
        if (mw.client_id != XCB_NONE && mw.client_id != win) {
            mw.child_damage = xcb_generate_id(conn);
            xcb_damage_create(conn, mw.child_damage, mw.client_id, XCB_DAMAGE_REPORT_LEVEL_BOUNDING_BOX);
            damage_to_win[mw.child_damage] = win;
        }
        uint32_t wm = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(conn, win, XCB_CW_EVENT_MASK, &wm);
        bind_window_texture(mw); windows[win] = mw; stacking_order.push_back(win);
        if (mw.client_id != XCB_NONE) client_to_frame[mw.client_id] = win;
        blur_dirty = true; redraw_frames = 1; free(attr); free(geom);
    }

    void remove_window(xcb_window_t win) {
        if (!windows.count(win)) return;
        if (windows[win].damage != XCB_NONE) { damage_to_win.erase(windows[win].damage); xcb_damage_destroy(conn, windows[win].damage); }
        if (windows[win].child_damage != XCB_NONE) { damage_to_win.erase(windows[win].child_damage); xcb_damage_destroy(conn, windows[win].child_damage); }
        if (windows[win].client_id != XCB_NONE) client_to_frame.erase(windows[win].client_id);
        release_window_texture(windows[win]); windows.erase(win);
        stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), win), stacking_order.end());
        blur_dirty = true;
    }
    void draw_window_pass(ManagedWindow& mw, bool with_blur, float ox = -99999.0f, float oy = -99999.0f, float osc = -1.0f) {
        float pad = mw.no_decor ? 0.0f : cfg.shadow_size, tw = mw.width + pad * 2.0f, th = mw.height + pad * 2.0f;
        glUniform4f(u_win_rect, (ox > -90000.0f) ? ox : (mw.x - pad), (oy > -90000.0f) ? oy : (mw.y - pad), tw, th);
        glUniform2f(u_win_size, tw, th); glUniform1f(u_scale, (osc > 0.0f) ? osc : (mw.no_decor ? 1.0f : mw.scale));
        glUniform1f(u_opacity, mw.opacity * mw.rule_opacity); glUniform1f(u_radius, cfg.corner_radius);
        glUniform1f(u_shadow_size, cfg.shadow_size); glUniform1f(u_dim_amount, mw.dim);
        glUniform1i(u_no_decor, mw.no_decor); glUniform1i(u_use_blur, with_blur || (mw.rule_opacity < 0.99f));
        glUniform2f(u_wobble, mw.no_decor ? 0.0f : mw.wobble_x, mw.no_decor ? 0.0f : mw.wobble_y);
        glUniform1f(u_min_prog, cfg.fade_minimize ? 0.0f : mw.minimize_progress);
        float tx = (mw.icon_x >= 0.0f) ? mw.icon_x : (screen->width_in_pixels * 0.5f);
        float ty = (mw.icon_y >= 0.0f) ? mw.icon_y : (float)screen->height_in_pixels;
        glUniform2f(u_dock_target, tx, ty);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, mw.texture);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, blur_tex[0]);
        glDrawArrays(GL_TRIANGLES, 0, mesh_vertex_count);
    }

    void render() {
        static auto last_frame = std::chrono::steady_clock::now();
        auto now = std::chrono::steady_clock::now();
        float dt = was_idle ? 1.0f : std::clamp(std::chrono::duration<float>(now - last_frame).count() * 60.0f, 0.25f, 2.0f);
        was_idle = false;
        last_frame = now;
        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
        std::vector<xcb_window_t> to_delete;
        std::vector<xcb_window_t> overview_ids;
        last_overview_slots.clear();
        bool needs_blur = false;

        for (xcb_window_t id : stacking_order) {
            if (!windows.count(id)) continue;
            ManagedWindow& mw = windows[id];
            if (!mw.no_decor && !mw.closing && !mw.minimizing && !mw.minimized_hidden) overview_ids.push_back(id);
            if (mw.has_alpha || mw.rule_opacity < 0.99f) needs_blur = true;

            float target_dim = (mw.no_decor || is_frame_focused(mw) || expose_progress > 0.01f) ? 0.0f : cfg.inactive_dim;
            float step = 1.0f - std::pow(0.78f, dt);
            mw.dim = (std::abs(target_dim - mw.dim) < 0.005f) ? target_dim : mw.dim + (target_dim - mw.dim) * step;

            if (mw.minimized_hidden) continue;
            if (mw.minimizing) {
                mw.minimize_progress += cfg.fade_speed * 1.1f * dt;
                float t = std::min(1.0f, mw.minimize_progress);
                mw.opacity = cfg.fade_minimize ? (1.0f - t) : (1.0f - std::pow(t, 3.0f));
                mw.scale = cfg.fade_minimize ? (1.0f - 0.05f * t) : 1.0f;
                if (mw.minimize_progress >= 1.0f) {
                    mw.minimize_progress = 1.0f; mw.minimizing = false; mw.minimized_hidden = true;
                    mw.opacity = 0.0f; mw.scale = 1.0f;
                    release_window_texture(mw); continue;
                }
            } else if (!mw.closing) {
                if (mw.minimize_progress > 0.001f) {
                    mw.minimize_progress = std::max(0.0f, mw.minimize_progress - cfg.fade_speed * 1.1f * dt);
                    float t = mw.minimize_progress;
                    mw.opacity = cfg.fade_minimize ? (1.0f - t) : (1.0f - std::pow(t, 3.0f));
                    mw.scale = cfg.fade_minimize ? (1.0f - 0.05f * t) : 1.0f;
                    if (mw.minimize_progress <= 0.001f) { mw.minimize_progress = 0.0f; mw.opacity = 1.0f; mw.scale = 1.0f; }
                } else {
                    float fstep = 1.0f - std::pow(1.0f - cfg.fade_speed, dt);
                    mw.opacity = (std::abs(1.0f - mw.opacity) < 0.01f) ? 1.0f : mw.opacity + (1.0f - mw.opacity) * fstep;
                    mw.scale = (std::abs(1.0f - mw.scale) < 0.002f) ? 1.0f : mw.scale + (1.0f - mw.scale) * fstep;
                }
            } else {
                mw.opacity -= cfg.fade_speed * 1.1f * dt;
                mw.scale -= 0.012f * dt;
                if (mw.opacity <= 0.01f) { to_delete.push_back(id); continue; }
            }
            float damp = std::pow(0.74f, dt);
            mw.vel_x = (mw.vel_x - mw.wobble_x * 0.26f * dt) * damp;
            mw.vel_y = (mw.vel_y - mw.wobble_y * 0.26f * dt) * damp;
            mw.wobble_x += mw.vel_x * dt; mw.wobble_y += mw.vel_y * dt;
            if ((mw.has_alpha || mw.rule_opacity < 0.99f) && (std::abs(mw.wobble_x) > 0.1f || std::abs(mw.wobble_y) > 0.1f || mw.closing || mw.minimizing)) blur_dirty = true;
        }

        if (needs_blur && blur_dirty) { blur_dirty = false;
            glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo); glViewport(0, 0, sw, sh); draw_wallpaper();
            glUseProgram(shader_prog); glBindVertexArray(mesh_vao);
            glUniform2f(u_screen_size, (float)sw, (float)sh);
            for (xcb_window_t id : stacking_order) if (windows.count(id) && windows[id].texture && !windows[id].closing && !windows[id].minimizing) draw_window_pass(windows[id], false);
            run_kawase_blur();
        }

        glBindFramebuffer(GL_FRAMEBUFFER, 0); glViewport(0, 0, sw, sh); draw_wallpaper();
        glUseProgram(shader_prog); glBindVertexArray(mesh_vao);
        glUniform2f(u_screen_size, (float)sw, (float)sh);
        float target_expo = expose_overview ? 1.0f : 0.0f;
        expose_progress = (std::abs(target_expo - expose_progress) < 0.005f) ? target_expo : expose_progress + (target_expo - expose_progress) * (1.0f - std::pow(0.75f, dt));
        if (expose_progress > 0.001f && !overview_ids.empty()) {
            int cols = std::ceil(std::sqrt((float)overview_ids.size()));
            int rows = std::ceil((float)overview_ids.size() / cols);
            float cw = (float)sw / cols, ch = (float)sh / rows;
            for (size_t i = 0; i < overview_ids.size(); ++i) {
                ManagedWindow& mw = windows[overview_ids[i]];
                float base_sc = std::min((cw * 0.8f) / mw.width, (ch * 0.8f) / mw.height);
                float vis_w = mw.width * base_sc, vis_h = mw.height * base_sc;
                float vis_x = (i % cols) * cw + (cw - vis_w) * 0.5f;
                float vis_y = (i / cols) * ch + (ch - vis_h) * 0.5f;
                bool hovered = (hover_x >= vis_x && hover_x <= vis_x + vis_w && hover_y >= vis_y && hover_y <= vis_y + vis_h);
                mw.hover_scale += ((hovered ? 1.05f : 1.0f) - mw.hover_scale) * 0.25f;
                float pad = mw.no_decor ? 0.0f : cfg.shadow_size;
                auto lerp = [](float a, float b, float t) { return a + (b - a) * t; };
                float ox = lerp(mw.x - pad, (i % cols) * cw + (cw - mw.width) * 0.5f, expose_progress);
                float oy = lerp(mw.y - pad, (i / cols) * ch + (ch - mw.height) * 0.5f, expose_progress);
                float cur_sc = lerp(mw.scale, base_sc * mw.hover_scale, expose_progress);
                last_overview_slots.push_back({overview_ids[i], vis_x, vis_y, vis_w, vis_h});
                draw_window_pass(mw, needs_blur, ox, oy, cur_sc);
            }
        } else {
            for (xcb_window_t id : stacking_order) if (windows.count(id) && windows[id].texture) {
                windows[id].hover_scale = 1.0f;
                draw_window_pass(windows[id], needs_blur);
            }
        }
        for (xcb_window_t id : to_delete) remove_window(id);
        if (!cfg.vsync && glXCopySubBufferMESA) glXCopySubBufferMESA(dpy, glx_overlay_win, 0, 0, sw, sh); else glXSwapBuffers(dpy, glx_overlay_win);
        glFlush();
    }
    void run() {
        while (g_running) {
            check_config_reload(); xcb_generic_event_t* event;
            while ((event = xcb_poll_for_event(conn))) {
                uint8_t type = event->response_type & ~0x80;
                if (damage_event_base && type == damage_event_base + XCB_DAMAGE_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_damage_notify_event_t*>(event);
                    if (damage_to_win.count(e->damage)) {
                        xcb_window_t wid = damage_to_win[e->damage];
                        if (windows.count(wid) && !windows[wid].minimized_hidden) {
                            bool covered = false;
                            for (auto it = stacking_order.rbegin(); it != stacking_order.rend(); ++it) {
                                if (*it == wid) break;
                                if (windows.count(*it) && windows[*it].is_fullscreen && !windows[*it].minimized_hidden) { covered = true; break; }
                            }
                            xcb_damage_subtract(conn, e->damage, XCB_NONE, XCB_NONE);
                            if (!covered) { dirty_windows.push_back(wid); redraw_frames = 1; }
                        }
                    }
                } else if (type == XCB_ENTER_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_enter_notify_event_t*>(event);
                    if (e->event == hot_corner_win) {
                        expose_overview = !expose_overview;
                        redraw_frames = 4;
                        set_overlay_passthrough(!expose_overview);
                    }
                } else if (type == XCB_MOTION_NOTIFY && expose_overview) {
                    auto* e = reinterpret_cast<xcb_motion_notify_event_t*>(event);
                    hover_x = e->event_x; hover_y = e->event_y;
                    redraw_frames = 12;
                } else if (type == XCB_KEY_PRESS) {
                    auto* ke = reinterpret_cast<xcb_key_press_event_t*>(event);
                    if ((ke->detail == cached_f9 || (expose_overview && ke->detail == cached_esc)) && (ke->time - last_key_time > 180)) {
                        last_key_time = ke->time; expose_overview = (expose_overview && ke->detail == cached_esc) ? false : !expose_overview;
                        redraw_frames = 1; set_overlay_passthrough(!expose_overview);
                    }
                } else if (type == XCB_BUTTON_PRESS && expose_overview) {
                    auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                    for (const auto& slot : last_overview_slots) {
                        if (e->event_x >= slot.x && e->event_x <= slot.x + slot.w &&
                            e->event_y >= slot.y && e->event_y <= slot.y + slot.h) {
                            focus_window(slot.id);
                            break;
                        }
                    }
                    expose_overview = false;
                    hover_x = -1; hover_y = -1;
                    redraw_frames = 1;
                    set_overlay_passthrough(true);
                } else if (type == XCB_MAP_NOTIFY) {
                    add_window(reinterpret_cast<xcb_map_notify_event_t*>(event)->window, true);
                    raise_hot_corner();
                }
                else if (type == XCB_UNMAP_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_unmap_notify_event_t*>(event);
                    if (windows.count(e->window) && !windows[e->window].minimized_hidden) {
                        update_icon_geometry(windows[e->window]);
                        if (is_window_minimized(e->window)) windows[e->window].minimizing = true;
                        else windows[e->window].closing = true;
                        blur_dirty = true; redraw_frames = 1;
                    }
                } else if (type == XCB_DESTROY_NOTIFY) {
                    xcb_window_t dw = reinterpret_cast<xcb_destroy_notify_event_t*>(event)->window;
                    xcb_window_t target_frame = windows.count(dw) ? dw : (client_to_frame.count(dw) ? client_to_frame[dw] : XCB_NONE);
                    if (target_frame != XCB_NONE) {
                        if (windows[target_frame].no_decor || windows[target_frame].minimized_hidden) remove_window(target_frame);
                        else { windows[target_frame].closing = true; windows[target_frame].minimizing = false; blur_dirty = true; redraw_frames = 1; }
                    }
                }
                else if (type == XCB_REPARENT_NOTIFY) {
                    auto* re = reinterpret_cast<xcb_reparent_notify_event_t*>(event);
                    if (re->parent != screen->root && windows.count(re->window) && !windows[re->window].closing) remove_window(re->window);
                }
                else if (type == XCB_PROPERTY_NOTIFY) {
                    auto* pe = reinterpret_cast<xcb_property_notify_event_t*>(event);
                    xcb_atom_t a = pe->atom;
                    if (a != atom_wm_state && a != atom_icccm_state && a != atom_root_pmap && a != atom_active_win) { free(event); continue; }
                    if ((a == atom_wm_state || a == atom_icccm_state) && windows.count(pe->window)) {
                        if (windows[pe->window].closing && is_window_minimized(pe->window)) {
                            windows[pe->window].closing = false;
                            windows[pe->window].minimizing = true;
                            windows[pe->window].minimize_progress = 0.0f;
                            windows[pe->window].scale = 1.0f;
                        }
                    }
                    if (a == atom_wm_state && windows.count(pe->window)) {
                        ManagedWindow& mw = windows[pe->window];
                        mw.is_fullscreen = check_wm_tree_prop(pe->window, atom_wm_state, {atom_state_fullscreen});
                        bool now_max = check_wm_tree_prop(pe->window, atom_wm_state, {atom_max_h, atom_max_v});
                        if (now_max != mw.is_maximized && !mw.no_decor) {
                            mw.is_maximized = now_max;
                            mw.wobble_x = 0.0f; mw.wobble_y = 0.0f; mw.vel_x = 0.0f; mw.vel_y = 0.0f;
                            mw.opacity = 0.35f;
                            mw.scale = now_max ? 0.97f : 1.02f;
                        }
                        mw.no_decor = mw.is_fullscreen || check_wm_tree_prop(pe->window, atom_win_type, {atom_dock, atom_desktop, atom_notification, atom_popup});
                        redraw_frames = 1;
                    } else if (a == atom_root_pmap) { update_wallpaper(); redraw_frames = 1; } else if (a == atom_active_win) { update_active_window(); redraw_frames = 1; }
                } else if (type == XCB_CONFIGURE_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_configure_notify_event_t*>(event);
                    if (windows.count(e->window)) {
                        redraw_frames = 1; ManagedWindow& mw = windows[e->window];
                        bool resized = (mw.width != e->width || mw.height != e->height);
                        float dx = (float)(e->x - mw.x), dy = (float)(e->y - mw.y);
                        if (!resized && !mw.is_maximized && (std::abs(dx) > 0.1f || std::abs(dy) > 0.1f)) {
                            mw.wobble_x = std::clamp(mw.wobble_x - dx * cfg.wobble_strength, -28.0f, 28.0f);
                            mw.wobble_y = std::clamp(mw.wobble_y - dy * cfg.wobble_strength, -28.0f, 28.0f);
                        }
                        if (mw.x != e->x || mw.y != e->y) blur_dirty = true;
                        mw.x = e->x; mw.y = e->y; mw.width = e->width; mw.height = e->height;
                        if (resized) { bind_window_texture(mw); blur_dirty = true; }
                        if (e->above_sibling != XCB_NONE) {
                            stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), e->window), stacking_order.end());
                            auto it = std::find(stacking_order.begin(), stacking_order.end(), e->above_sibling);
                            if (it != stacking_order.end()) stacking_order.insert(it + 1, e->window); else stacking_order.push_back(e->window);
                            raise_hot_corner();
                        }
                    }
                }
                free(event);
            }
            bool animating = (std::abs((expose_overview ? 1.0f : 0.0f) - expose_progress) > 0.005f);
            for (const auto& kv : windows) {
                const auto& w = kv.second;
                float tdim = (w.no_decor || is_frame_focused(w) || expose_overview) ? 0.0f : cfg.inactive_dim;
                if (!w.minimized_hidden && (w.closing || w.minimizing || w.minimize_progress > 0.001f || w.opacity < 0.99f || std::abs(w.dim - tdim) > 0.005f || std::abs(w.wobble_x) > 0.05f || std::abs(w.wobble_y) > 0.05f || (!expose_overview && w.hover_scale > 1.002f))) { animating = true; break; }
            }
            if (!dirty_windows.empty()) {
                std::sort(dirty_windows.begin(), dirty_windows.end());
                dirty_windows.erase(std::unique(dirty_windows.begin(), dirty_windows.end()), dirty_windows.end());
                for (xcb_window_t wid : dirty_windows) {
                    if (windows.count(wid)) {
                        if (windows[wid].damage != XCB_NONE) xcb_damage_subtract(conn, windows[wid].damage, XCB_NONE, XCB_NONE);
                        if (windows[wid].child_damage != XCB_NONE) xcb_damage_subtract(conn, windows[wid].child_damage, XCB_NONE, XCB_NONE);
                    }
                }
                xcb_flush(conn);
                for (xcb_window_t wid : dirty_windows) {
                    if (windows.count(wid) && !windows[wid].minimizing && !windows[wid].closing) {
                        auto& mw = windows[wid];
                        if (mw.glx_pixmap && mw.texture) {
                            glBindTexture(GL_TEXTURE_2D, mw.texture);
                            glXReleaseTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT);
                            glXBindTexImageEXT(dpy, mw.glx_pixmap, GLX_FRONT_LEFT_EXT, nullptr);
                        }
                    }
                }
                dirty_windows.clear();
            }
            if (redraw_frames > 0 || animating) {
                render();
                if (redraw_frames > 0) redraw_frames--;
            } else {
                was_idle = true;
                struct pollfd fds[2] = {
                    { xcb_get_file_descriptor(conn), POLLIN, 0 },
                    { inotify_fd, POLLIN, 0 }
                };
                poll(fds, (inotify_fd >= 0) ? 2 : 1, -1);
            }
        }
    }
public:
    void cleanup() {
        if (!conn) return;
        for (auto& kv : windows) release_window_texture(kv.second);
        if (wp_glx_pixmap) { glXReleaseTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, wp_glx_pixmap); }
        if (wp_texture) glDeleteTextures(1, &wp_texture);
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
        if (gl_ctx) { glXMakeCurrent(dpy, None, nullptr); glXDestroyContext(dpy, gl_ctx); }
        if (glx_overlay_win) glXDestroyWindow(dpy, glx_overlay_win);
        if (hot_corner_win != XCB_NONE) xcb_destroy_window(conn, hot_corner_win);
        if (owner_win != XCB_NONE) xcb_destroy_window(conn, owner_win);
        xcb_composite_unredirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
        xcb_composite_release_overlay_window(conn, screen->root);
        xcb_flush(conn);
    }
};
void handle_sig(int) { g_running = 0; }
int main() { std::signal(SIGINT, handle_sig); std::signal(SIGTERM, handle_sig); Compositor comp; if (!comp.init()) return 1; comp.run(); comp.cleanup(); return 0; }
