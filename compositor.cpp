#define GL_GLEXT_PROTOTYPES
#include <X11/Xlib-xcb.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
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
static volatile sig_atomic_t g_running = 1;

PFNGLXBINDTEXIMAGEEXTPROC glXBindTexImageEXT = nullptr;
PFNGLXRELEASETEXIMAGEEXTPROC glXReleaseTexImageEXT = nullptr;
PFNGLXSWAPINTERVALEXTPROC glXSwapIntervalEXT = nullptr;

struct Config {
    float corner_radius = 10.0f;
    float shadow_size = 18.0f;
    float wobble_strength = 0.45f;
    float magic_lamp_speed = 0.07f;
    float inactive_dim = 0.14f;
    int vsync = 1;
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
    vec2 wobble = uWobbleOffset * (aPos.y * aPos.y) * 1.4;
    vec2 pixelPos = topLeft + aPos * scaledSize + wobble;

    if (uMinimizeProgress > 0.001) {
        float yFactor = clamp((aPos.y + uMinimizeProgress * 1.35) - 0.35, 0.0, 1.0);
        float curve = smoothstep(0.0, 1.0, yFactor) * uMinimizeProgress;
        float funnelWidth = mix(scaledSize.x, 28.0, curve);
        float targetX = mix(center.x, uDockTarget.x, curve);
        float localX = (aPos.x - 0.5) * funnelWidth;
        pixelPos.x = targetX + localX + sin(aPos.y * 3.14159) * 18.0 * curve;
        pixelPos.y = mix(pixelPos.y, uDockTarget.y, pow(uMinimizeProgress, 1.4) * (0.4 + 0.6 * aPos.y));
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
        vec3 baseRGB = texColor.rgb;
        if (uUseBlur && texColor.a < 0.98) {
            vec3 blurredBg = texture(uBlurTex, ScreenUV).rgb;
            baseRGB = mix(blurredBg, texColor.rgb, texColor.a);
        }
        // Subtle KDE Breeze dim effect for unfocused windows
        baseRGB = mix(baseRGB, vec3(0.05, 0.06, 0.09), uDimAmount);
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
void main() { FragColor = vec4(texture(uTex, TexCoord).rgb, 1.0); }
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

struct ManagedWindow {
    xcb_window_t id;
    int16_t x = 0, y = 0;
    uint16_t width = 1, height = 1;
    xcb_pixmap_t pixmap = XCB_NONE;
    GLXPixmap glx_pixmap = 0;
    GLuint texture = 0;
    xcb_damage_damage_t damage = XCB_NONE;
    bool closing = false;
    bool minimizing = false;
    bool no_decor = false;
    float opacity = 0.0f;
    float rule_opacity = 1.0f;
    float scale = 0.92f;
    float dim = 0.0f;
    float minimize_progress = 0.0f;
    float wobble_x = 0.0f, wobble_y = 0.0f;
    float vel_x = 0.0f, vel_y = 0.0f;
};

class Compositor {
private:
    Display* dpy = nullptr;
    xcb_connection_t* conn = nullptr;
    xcb_screen_t* screen = nullptr;
    xcb_window_t overlay_win = XCB_NONE;
    GLXContext gl_ctx = nullptr;
    GLXFBConfig fb_config = nullptr;
    GLXFBConfig fb_config_rgb = nullptr;
    Config cfg;

    GLuint shader_prog = 0, kawase_down_prog = 0, kawase_up_prog = 0, wp_prog = 0;
    GLuint mesh_vao = 0, mesh_vbo = 0, quad_vao = 0, quad_vbo = 0;
    int mesh_vertex_count = 0;

    GLuint scene_fbo = 0, scene_tex = 0;
    GLuint blur_fbo[2] = {0, 0}, blur_tex[2] = {0, 0};
    GLXPixmap wp_glx_pixmap = 0;
    GLuint wp_texture = 0;

    std::unordered_map<xcb_window_t, ManagedWindow> windows;
    std::unordered_map<xcb_damage_damage_t, xcb_window_t> damage_to_win;
    std::vector<xcb_window_t> dirty_windows;
    int redraw_frames = 2;
    xcb_keycode_t cached_f9 = 0, cached_esc = 0;

    void refresh_window_texture(ManagedWindow& mw) {
        if (mw.damage != XCB_NONE) xcb_damage_subtract(conn, mw.damage, XCB_NONE, XCB_NONE);
    }
    std::vector<xcb_window_t> stacking_order;
    xcb_window_t active_client = XCB_NONE;
    bool expose_overview = false;

    xcb_atom_t atom_win_type, atom_dock, atom_desktop, atom_notification, atom_popup;
    xcb_atom_t atom_wm_state, atom_state_hidden, atom_root_pmap, atom_active_win;

    void load_config() {
        const char* home = getenv("HOME");
        if (!home) return;
        std::ifstream file(std::string(home) + "/.config/my_compositor.conf");
        std::string line;
        while (std::getline(file, line)) {
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            float v = 0.0f; try { v = std::stof(line.substr(eq + 1)); } catch (...) { continue; }
            if (k == "corner_radius") cfg.corner_radius = v;
            else if (k == "shadow_size") cfg.shadow_size = v;
            else if (k == "wobble_strength") cfg.wobble_strength = v;
            else if (k == "magic_lamp_speed") cfg.magic_lamp_speed = v;
            else if (k == "inactive_dim") cfg.inactive_dim = v;
            else if (k == "vsync") cfg.vsync = (int)v;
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

    bool is_frame_focused(xcb_window_t frame) {
        if (active_client == XCB_NONE) return true;
        if (frame == active_client) return true;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, frame), nullptr);
        bool focused = false;
        if (tree) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i)
                if (children[i] == active_client) { focused = true; break; }
            free(tree);
        }
        return focused;
    }

    void update_active_window() {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_active_win, XCB_ATOM_WINDOW, 0, 1), nullptr);
        if (reply && reply->type == XCB_ATOM_WINDOW && reply->format == 32 && xcb_get_property_value_length(reply) >= 4) {
            active_client = *(xcb_window_t*)xcb_get_property_value(reply);
        }
        free(reply);
    }

    void update_wallpaper() {
        auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, screen->root, atom_root_pmap, XCB_ATOM_PIXMAP, 0, 1), nullptr);
        if (reply && reply->type == XCB_ATOM_PIXMAP && reply->format == 32) {
            xcb_pixmap_t pm = *(xcb_pixmap_t*)xcb_get_property_value(reply);
            if (pm != XCB_NONE) {
                if (wp_glx_pixmap) { glXReleaseTexImageEXT(dpy, wp_glx_pixmap, GLX_FRONT_LEFT_EXT); glXDestroyPixmap(dpy, wp_glx_pixmap); }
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

        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
        setup_fbo(scene_fbo, scene_tex, sw, sh);
        setup_fbo(blur_fbo[0], blur_tex[0], sw / 2, sh / 2);
        setup_fbo(blur_fbo[1], blur_tex[1], sw / 4, sh / 4);

        const int GRID = 8;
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
        bool has_alpha = (pgeom->depth == 32);
        free(pgeom);

        const int attribs[] = {
            GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT,
            GLX_TEXTURE_FORMAT_EXT, has_alpha ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT,
            None
        };
        xcb_flush(conn);
        mw.glx_pixmap = glXCreatePixmap(dpy, has_alpha ? fb_config : fb_config_rgb, mw.pixmap, attribs);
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



    int inotify_fd = -1;
    std::vector<xcb_window_t> last_overview_wins;
    std::unordered_map<std::string, float> opacity_rules;
    int damage_event_base = 0;
    xcb_timestamp_t last_key_time = 0;

    void parse_opacity_rules() {
        opacity_rules.clear();
        const char* home = getenv("HOME");
        if (!home) return;
        std::ifstream file(std::string(home) + "/.config/my_compositor.conf");
        std::string line;
        while (std::getline(file, line)) {
            if (line.rfind("opacity_rule=", 0) == 0) {
                std::string rule = line.substr(13);
                auto colon = rule.find(':');
                if (colon != std::string::npos) {
                    std::string cls = rule.substr(0, colon);
                    for (char& c : cls) c = std::tolower(c);
                    try { opacity_rules[cls] = std::clamp(std::stof(rule.substr(colon + 1)), 0.1f, 1.0f); } catch (...) {}
                }
            }
        }
    }

    float get_window_rule_opacity(xcb_window_t win) {
        auto check_class = [&](xcb_window_t w) -> float {
            auto* reply = xcb_get_property_reply(conn, xcb_get_property(conn, 0, w, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING, 0, 64), nullptr);
            float matched = 1.0f;
            if (reply && reply->type == XCB_ATOM_STRING) {
                const char* val = (const char*)xcb_get_property_value(reply);
                int len = xcb_get_property_value_length(reply);
                std::string raw(val, len);
                for (char& c : raw) c = (c == '\0') ? ' ' : std::tolower(c);
                for (const auto& kv : opacity_rules) {
                    if (raw.find(kv.first) != std::string::npos) { matched = kv.second; break; }
                }
            }
            free(reply);
            return matched;
        };

        float op = check_class(win);
        if (op < 0.99f) return op;

        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, win), nullptr);
        if (tree) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) {
                op = check_class(children[i]);
                if (op < 0.99f) break;
            }
            free(tree);
        }
        return op;
    }

    void init_config_watcher() {
        const char* home = getenv("HOME");
        if (!home) return;
        if (inotify_fd >= 0) close(inotify_fd);
        inotify_fd = inotify_init1(IN_NONBLOCK);
        if (inotify_fd >= 0) {
            std::string path = std::string(home) + "/.config/my_compositor.conf";
            inotify_add_watch(inotify_fd, path.c_str(), IN_CLOSE_WRITE | IN_MODIFY);
        }
    }

    void check_config_reload() {
        if (inotify_fd < 0) return;
        char buf[512];
        if (read(inotify_fd, buf, sizeof(buf)) > 0) {
            load_config();
            parse_opacity_rules();
            for (auto& kv : windows) kv.second.rule_opacity = kv.second.no_decor ? 1.0f : get_window_rule_opacity(kv.first);
            if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, overlay_win, cfg.vsync);
            init_config_watcher();
        }
    }

    void set_overlay_passthrough(bool passthrough) {
        if (cached_esc) {
            if (!passthrough) xcb_grab_key(conn, 1, screen->root, XCB_MOD_MASK_ANY, cached_esc, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);
            else xcb_ungrab_key(conn, cached_esc, screen->root, XCB_MOD_MASK_ANY);
        }
        xcb_xfixes_region_t region = xcb_generate_id(conn);
        if (passthrough) {
            xcb_xfixes_create_region(conn, region, 0, nullptr);
        } else {
            xcb_rectangle_t rect = {0, 0, screen->width_in_pixels, screen->height_in_pixels};
            xcb_xfixes_create_region(conn, region, 1, &rect);
        }
        xcb_xfixes_set_window_shape_region(conn, overlay_win, XCB_SHAPE_SK_INPUT, 0, 0, region);
        xcb_xfixes_destroy_region(conn, region);
        xcb_flush(conn);
    }

    void focus_window(xcb_window_t frame) {
        xcb_window_t target = frame;
        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, frame), nullptr);
        if (tree && xcb_query_tree_children_length(tree) > 0) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            target = children[xcb_query_tree_children_length(tree) - 1];
        }
        free(tree);

        uint32_t values[] = {XCB_STACK_MODE_ABOVE};
        xcb_configure_window(conn, frame, XCB_CONFIG_WINDOW_STACK_MODE, values);

        xcb_client_message_event_t ev = {};
        ev.response_type = XCB_CLIENT_MESSAGE;
        ev.window = target;
        ev.type = atom_active_win;
        ev.format = 32;
        ev.data.data32[0] = 2;
        ev.data.data32[1] = XCB_CURRENT_TIME;
        xcb_send_event(conn, 0, screen->root, XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, (const char*)&ev);
        xcb_set_input_focus(conn, XCB_INPUT_FOCUS_POINTER_ROOT, target, XCB_CURRENT_TIME);
        xcb_flush(conn);
    }

    void run_kawase_blur() {
        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
        glBindVertexArray(quad_vao); glDisable(GL_BLEND);
        glUseProgram(kawase_down_prog);
        glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[0]); glViewport(0, 0, sw / 2, sh / 2);
        glUniform2f(glGetUniformLocation(kawase_down_prog, "uHalfPixel"), 0.5f / (sw / 2), 0.5f / (sh / 2));
        glBindTexture(GL_TEXTURE_2D, scene_tex); glDrawArrays(GL_TRIANGLES, 0, 6);

        glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[1]); glViewport(0, 0, sw / 4, sh / 4);
        glUniform2f(glGetUniformLocation(kawase_down_prog, "uHalfPixel"), 0.5f / (sw / 4), 0.5f / (sh / 4));
        glBindTexture(GL_TEXTURE_2D, blur_tex[0]); glDrawArrays(GL_TRIANGLES, 0, 6);

        glUseProgram(kawase_up_prog);
        glBindFramebuffer(GL_FRAMEBUFFER, blur_fbo[0]); glViewport(0, 0, sw / 2, sh / 2);
        glUniform2f(glGetUniformLocation(kawase_up_prog, "uHalfPixel"), 0.5f / (sw / 2), 0.5f / (sh / 2));
        glBindTexture(GL_TEXTURE_2D, blur_tex[1]); glDrawArrays(GL_TRIANGLES, 0, 6);
        glEnable(GL_BLEND);
    }

    void draw_wallpaper() {
        if (wp_texture) {
            glUseProgram(wp_prog); glBindVertexArray(quad_vao);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, wp_texture);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        } else {
            glClearColor(0.11f, 0.14f, 0.19f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
        }
    }

public:
    bool init() {
        load_config();
        parse_opacity_rules();
        init_config_watcher();
        dpy = XOpenDisplay(nullptr);
        if (!dpy) return false;
        XSetErrorHandler([](Display*, XErrorEvent*) -> int { return 0; });
        conn = XGetXCBConnection(dpy);
        XSetEventQueueOwner(dpy, XCBOwnsEventQueue);
        screen = xcb_setup_roots_iterator(xcb_get_setup(conn)).data;

        const xcb_query_extension_reply_t* dmg_ext = xcb_get_extension_data(conn, &xcb_damage_id);
        if (dmg_ext && dmg_ext->present) {
            damage_event_base = dmg_ext->first_event;
            xcb_damage_query_version(conn, XCB_DAMAGE_MAJOR_VERSION, XCB_DAMAGE_MINOR_VERSION);
        }

        glXBindTexImageEXT = (PFNGLXBINDTEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXBindTexImageEXT");
        glXReleaseTexImageEXT = (PFNGLXRELEASETEXIMAGEEXTPROC)glXGetProcAddress((const GLubyte*)"glXReleaseTexImageEXT");
        glXSwapIntervalEXT = (PFNGLXSWAPINTERVALEXTPROC)glXGetProcAddress((const GLubyte*)"glXSwapIntervalEXT");
        if (!glXBindTexImageEXT || !glXReleaseTexImageEXT) return false;

        atom_win_type = get_atom("_NET_WM_WINDOW_TYPE"); atom_dock = get_atom("_NET_WM_WINDOW_TYPE_DOCK");
        atom_desktop = get_atom("_NET_WM_WINDOW_TYPE_DESKTOP"); atom_notification = get_atom("_NET_WM_WINDOW_TYPE_NOTIFICATION");
        atom_popup = get_atom("_NET_WM_WINDOW_TYPE_POPUP_MENU"); atom_wm_state = get_atom("_NET_WM_STATE");
        atom_state_hidden = get_atom("_NET_WM_STATE_HIDDEN"); atom_root_pmap = get_atom("_XROOTPMAP_ID");
        atom_active_win = get_atom("_NET_ACTIVE_WINDOW");

        xcb_atom_t cm_atom = get_atom("_NET_WM_CM_S0");
        xcb_window_t owner_win = xcb_generate_id(conn);
        xcb_create_window(conn, XCB_COPY_FROM_PARENT, owner_win, screen->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY, screen->root_visual, 0, nullptr);
        xcb_set_selection_owner(conn, owner_win, cm_atom, XCB_CURRENT_TIME);

        xcb_composite_redirect_subwindows(conn, screen->root, XCB_COMPOSITE_REDIRECT_MANUAL);
        auto* overlay_reply = xcb_composite_get_overlay_window_reply(conn, xcb_composite_get_overlay_window(conn, screen->root), nullptr);
        if (!overlay_reply) return false;
        overlay_win = overlay_reply->overlay_win; free(overlay_reply);

        set_overlay_passthrough(true);
        uint32_t overlay_mask = XCB_EVENT_MASK_BUTTON_PRESS;
        xcb_change_window_attributes(conn, overlay_win, XCB_CW_EVENT_MASK, &overlay_mask);

        uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY | XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(conn, screen->root, XCB_CW_EVENT_MASK, &mask);

        cached_f9 = XKeysymToKeycode(dpy, XK_F9);
        cached_esc = XKeysymToKeycode(dpy, XK_Escape);
        uint16_t mods[] = {0, XCB_MOD_MASK_2, XCB_MOD_MASK_LOCK, XCB_MOD_MASK_2 | XCB_MOD_MASK_LOCK};
        if (cached_f9) for (uint16_t m : mods) xcb_grab_key(conn, 1, screen->root, XCB_MOD_MASK_4 | m, cached_f9, XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC);

        int rgba_attribs[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGBA_EXT, True, GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, True, None };
        int rgb_attribs[] = { GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT | GLX_PIXMAP_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_ALPHA_SIZE, 0, None };
        int fbcount = 0, rgbcount = 0;
        GLXFBConfig* fbc = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgba_attribs, &fbcount);
        GLXFBConfig* fbc_rgb = glXChooseFBConfig(dpy, DefaultScreen(dpy), rgb_attribs, &rgbcount);
        if (!fbc || fbcount == 0) return false;
        fb_config = fbc[0];
        fb_config_rgb = (fbc_rgb && rgbcount > 0) ? fbc_rgb[0] : fb_config;
        if (fbc_rgb) XFree(fbc_rgb);

        gl_ctx = glXCreateNewContext(dpy, fb_config, GLX_RGBA_TYPE, nullptr, True);
        XFree(fbc);
        glXMakeCurrent(dpy, overlay_win, gl_ctx);
        if (glXSwapIntervalEXT) glXSwapIntervalEXT(dpy, overlay_win, cfg.vsync);

        glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        setup_gl_resources(); update_wallpaper(); update_active_window();

        auto* tree = xcb_query_tree_reply(conn, xcb_query_tree(conn, screen->root), nullptr);
        if (tree) {
            xcb_window_t* children = xcb_query_tree_children(tree);
            for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) add_window(children[i]);
            free(tree);
        }
        xcb_flush(conn);
        return true;
    }

    void resize_fbos(int sw, int sh) {
        GLuint fbos[3] = {scene_fbo, blur_fbo[0], blur_fbo[1]};
        GLuint texs[3] = {scene_tex, blur_tex[0], blur_tex[1]};
        glDeleteFramebuffers(3, fbos);
        glDeleteTextures(3, texs);
        setup_fbo(scene_fbo, scene_tex, sw, sh);
        setup_fbo(blur_fbo[0], blur_tex[0], std::max(1, sw / 2), std::max(1, sh / 2));
        setup_fbo(blur_fbo[1], blur_tex[1], std::max(1, sw / 4), std::max(1, sh / 4));
    }

    void add_window(xcb_window_t win, bool from_map_event = false) {
        if (win == overlay_win) return;
        if (windows.count(win)) {
            windows[win].closing = false;
            windows[win].minimizing = false;
            windows[win].minimize_progress = 0.0f;
            bind_window_texture(windows[win]);
            redraw_frames = 2;
            return;
        }
        auto* attr = xcb_get_window_attributes_reply(conn, xcb_get_window_attributes(conn, win), nullptr);
        auto* geom = xcb_get_geometry_reply(conn, xcb_get_geometry(conn, win), nullptr);
        if (!attr || !geom || (!from_map_event && attr->map_state != XCB_MAP_STATE_VIEWABLE) || attr->_class == XCB_WINDOW_CLASS_INPUT_ONLY) { free(attr); free(geom); return; }

        ManagedWindow mw;
        mw.id = win; mw.x = geom->x; mw.y = geom->y; mw.width = geom->width; mw.height = geom->height;
        mw.no_decor = attr->override_redirect || check_wm_tree_prop(win, atom_win_type, {atom_dock, atom_desktop, atom_notification, atom_popup});
        mw.rule_opacity = mw.no_decor ? 1.0f : get_window_rule_opacity(win);
        mw.damage = xcb_generate_id(conn);
        xcb_damage_create(conn, mw.damage, win, XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
        uint32_t win_mask = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(conn, win, XCB_CW_EVENT_MASK, &win_mask);
        bind_window_texture(mw);
        damage_to_win[mw.damage] = win;
        windows[win] = mw; stacking_order.push_back(win);
        redraw_frames = 2;
        free(attr); free(geom);
    }

    void remove_window(xcb_window_t win) {
        if (!windows.count(win)) return;
        if (windows[win].damage != XCB_NONE) { damage_to_win.erase(windows[win].damage); xcb_damage_destroy(conn, windows[win].damage); }
        release_window_texture(windows[win]);
        windows.erase(win);
        stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), win), stacking_order.end());
    }

    void draw_window_pass(ManagedWindow& mw, bool with_blur, float ox = -99999.0f, float oy = -99999.0f, float osc = -1.0f) {
        float pad = mw.no_decor ? 0.0f : cfg.shadow_size;
        float total_w = mw.width + pad * 2.0f, total_h = mw.height + pad * 2.0f;
        float rule_alpha = mw.rule_opacity;

        glUniform4f(glGetUniformLocation(shader_prog, "uWinRect"), (ox > -90000.0f) ? ox : (mw.x - pad), (oy > -90000.0f) ? oy : (mw.y - pad), total_w, total_h);
        glUniform2f(glGetUniformLocation(shader_prog, "uWinSize"), total_w, total_h);
        glUniform1f(glGetUniformLocation(shader_prog, "uScale"), (osc > 0.0f) ? osc : (mw.no_decor ? 1.0f : mw.scale));
        glUniform1f(glGetUniformLocation(shader_prog, "uOpacity"), mw.opacity * rule_alpha);
        glUniform1f(glGetUniformLocation(shader_prog, "uRadius"), cfg.corner_radius);
        glUniform1f(glGetUniformLocation(shader_prog, "uShadowSize"), cfg.shadow_size);
        glUniform1f(glGetUniformLocation(shader_prog, "uDimAmount"), mw.dim);
        glUniform1i(glGetUniformLocation(shader_prog, "uNoDecor"), mw.no_decor);
        glUniform1i(glGetUniformLocation(shader_prog, "uUseBlur"), with_blur || (rule_alpha < 0.99f));
        glUniform2f(glGetUniformLocation(shader_prog, "uWobbleOffset"), mw.no_decor ? 0.0f : mw.wobble_x, mw.no_decor ? 0.0f : mw.wobble_y);
        glUniform1f(glGetUniformLocation(shader_prog, "uMinimizeProgress"), mw.minimize_progress);
        glUniform2f(glGetUniformLocation(shader_prog, "uDockTarget"), screen->width_in_pixels * 0.5f, (float)screen->height_in_pixels);

        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, mw.texture);
        glUniform1i(glGetUniformLocation(shader_prog, "uWindowTex"), 0);
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, blur_tex[0]);
        glUniform1i(glGetUniformLocation(shader_prog, "uBlurTex"), 1);
        glDrawArrays(GL_TRIANGLES, 0, mesh_vertex_count);
    }

    void render() {
        int sw = screen->width_in_pixels, sh = screen->height_in_pixels;
        std::vector<xcb_window_t> to_delete;
        last_overview_wins.clear();

        for (xcb_window_t id : stacking_order) {
            if (!windows.count(id)) continue;
            ManagedWindow& mw = windows[id];
            if (!mw.no_decor && !mw.closing && !mw.minimizing) last_overview_wins.push_back(id);
            float target_dim = (mw.no_decor || is_frame_focused(id) || expose_overview) ? 0.0f : cfg.inactive_dim;
            mw.dim = (std::abs(target_dim - mw.dim) < 0.005f) ? target_dim : mw.dim + (target_dim - mw.dim) * 0.15f;

            if (mw.minimizing) {
                mw.minimize_progress += cfg.magic_lamp_speed;
                mw.opacity = 1.0f - std::pow(mw.minimize_progress, 2.5f);
                if (mw.minimize_progress >= 1.0f) { to_delete.push_back(id); continue; }
            } else if (!mw.closing) {
                mw.opacity = (std::abs(1.0f - mw.opacity) < 0.015f) ? 1.0f : mw.opacity + (1.0f - mw.opacity) * 0.22f;
                mw.scale = (std::abs(1.0f - mw.scale) < 0.005f) ? 1.0f : mw.scale + (1.0f - mw.scale) * 0.22f;
            } else {
                mw.opacity -= 0.18f; mw.scale -= 0.03f;
                if (mw.opacity <= 0.01f) { to_delete.push_back(id); continue; }
            }
            mw.vel_x = (mw.vel_x - mw.wobble_x * 0.28f) * 0.72f;
            mw.vel_y = (mw.vel_y - mw.wobble_y * 0.28f) * 0.72f;
            mw.wobble_x += mw.vel_x; mw.wobble_y += mw.vel_y;
        }

        glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo); glViewport(0, 0, sw, sh); draw_wallpaper();
        glUseProgram(shader_prog); glBindVertexArray(mesh_vao);
        glUniform2f(glGetUniformLocation(shader_prog, "uScreenSize"), (float)sw, (float)sh);
        for (xcb_window_t id : stacking_order) if (windows.count(id) && windows[id].texture && !windows[id].closing && !windows[id].minimizing) draw_window_pass(windows[id], false);
        run_kawase_blur();

        glBindFramebuffer(GL_FRAMEBUFFER, 0); glViewport(0, 0, sw, sh); draw_wallpaper();
        glUseProgram(shader_prog); glBindVertexArray(mesh_vao);
        glUniform2f(glGetUniformLocation(shader_prog, "uScreenSize"), (float)sw, (float)sh);
        if (expose_overview && !last_overview_wins.empty()) {
            int cols = std::ceil(std::sqrt((float)last_overview_wins.size()));
            int rows = std::ceil((float)last_overview_wins.size() / cols);
            float cw = (float)sw / cols, ch = (float)sh / rows;
            for (size_t i = 0; i < last_overview_wins.size(); ++i) {
                ManagedWindow& mw = windows[last_overview_wins[i]];
                float sc = std::min((cw * 0.8f) / mw.width, (ch * 0.8f) / mw.height);
                draw_window_pass(mw, true, (i % cols) * cw + (cw - mw.width) * 0.5f, (i / cols) * ch + (ch - mw.height) * 0.5f, sc);
            }
        } else {
            for (xcb_window_t id : stacking_order) if (windows.count(id) && windows[id].texture) draw_window_pass(windows[id], true);
        }
        for (xcb_window_t id : to_delete) remove_window(id);
        glXSwapBuffers(dpy, overlay_win);
    }

    void run() {
        while (g_running) {
            check_config_reload();
            xcb_generic_event_t* event;
            while ((event = xcb_poll_for_event(conn))) {
                uint8_t type = event->response_type & ~0x80;
                if (damage_event_base && type == damage_event_base + XCB_DAMAGE_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_damage_notify_event_t*>(event);
                    if (damage_to_win.count(e->damage)) dirty_windows.push_back(damage_to_win[e->damage]);
                    redraw_frames = 2;
                } else if (type == XCB_KEY_PRESS) {
                    expose_overview = !expose_overview; redraw_frames = 2;
                    set_overlay_passthrough(!expose_overview);
                } else if (type == XCB_BUTTON_PRESS && expose_overview) {
                    auto* e = reinterpret_cast<xcb_button_press_event_t*>(event);
                    if (!last_overview_wins.empty()) {
                        int cols = std::ceil(std::sqrt((float)last_overview_wins.size()));
                        int rows = std::ceil((float)last_overview_wins.size() / cols);
                        int col = e->event_x / (screen->width_in_pixels / cols);
                        int row = e->event_y / (screen->height_in_pixels / rows);
                        size_t idx = row * cols + col;
                        if (idx < last_overview_wins.size()) focus_window(last_overview_wins[idx]);
                    }
                    expose_overview = false;
                    set_overlay_passthrough(true);
                } else if (type == XCB_MAP_NOTIFY) add_window(reinterpret_cast<xcb_map_notify_event_t*>(event)->window, true);
                else if (type == XCB_UNMAP_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_unmap_notify_event_t*>(event);
                    if (windows.count(e->window)) {
                        if (check_wm_tree_prop(e->window, atom_wm_state, {atom_state_hidden})) windows[e->window].minimizing = true;
                        else windows[e->window].closing = true;
                    }
                } else if (type == XCB_DESTROY_NOTIFY) { remove_window(reinterpret_cast<xcb_destroy_notify_event_t*>(event)->window); redraw_frames = 2; }
                else if (type == XCB_REPARENT_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_reparent_notify_event_t*>(event);
                    if (e->parent != screen->root) remove_window(e->window);
                }
                else if (type == XCB_PROPERTY_NOTIFY) {
                    xcb_atom_t a = reinterpret_cast<xcb_property_notify_event_t*>(event)->atom;
                    if (a == atom_root_pmap) { update_wallpaper(); redraw_frames = 2; } else if (a == atom_active_win) { update_active_window(); redraw_frames = 2; }
                } else if (type == XCB_CONFIGURE_NOTIFY) {
                    auto* e = reinterpret_cast<xcb_configure_notify_event_t*>(event);
                    if (e->window == screen->root && (e->width != screen->width_in_pixels || e->height != screen->height_in_pixels)) {
                        screen->width_in_pixels = e->width;
                        screen->height_in_pixels = e->height;
                        resize_fbos(e->width, e->height);
                        update_wallpaper();
                    } else if (windows.count(e->window)) {
                        redraw_frames = 2;
                        ManagedWindow& mw = windows[e->window];
                        bool resized = (mw.width != e->width || mw.height != e->height);
                        float dx = (float)(e->x - mw.x), dy = (float)(e->y - mw.y);
                        if (!resized && (std::abs(dx) > 0.1f || std::abs(dy) > 0.1f)) {
                            mw.wobble_x = std::clamp(mw.wobble_x - dx * cfg.wobble_strength, -35.0f, 35.0f);
                            mw.wobble_y = std::clamp(mw.wobble_y - dy * cfg.wobble_strength, -35.0f, 35.0f);
                        }
                        mw.x = e->x; mw.y = e->y; mw.width = e->width; mw.height = e->height;
                        if (resized) bind_window_texture(mw);
                        stacking_order.erase(std::remove(stacking_order.begin(), stacking_order.end(), e->window), stacking_order.end());
                        if (e->above_sibling == XCB_NONE) {
                            stacking_order.insert(stacking_order.begin(), e->window);
                        } else {
                            auto it = std::find(stacking_order.begin(), stacking_order.end(), e->above_sibling);
                            if (it != stacking_order.end()) stacking_order.insert(it + 1, e->window);
                            else stacking_order.push_back(e->window);
                        }
                    }
                }
                free(event);
            }
            bool animating = false;
            for (const auto& kv : windows) {
                const auto& w = kv.second;
                float target_dim = (w.no_decor || is_frame_focused(kv.first) || expose_overview) ? 0.0f : cfg.inactive_dim;
                if (w.closing || w.minimizing || w.opacity < 0.99f || std::abs(w.dim - target_dim) > 0.005f || std::abs(w.wobble_x) > 0.05f || std::abs(w.wobble_y) > 0.05f) {
                    animating = true; break;
                }
            }
            if (!dirty_windows.empty()) {
                std::sort(dirty_windows.begin(), dirty_windows.end());
                dirty_windows.erase(std::unique(dirty_windows.begin(), dirty_windows.end()), dirty_windows.end());
                for (xcb_window_t wid : dirty_windows) if (windows.count(wid)) refresh_window_texture(windows[wid]);
                dirty_windows.clear();
            }
            xcb_flush(conn);
            render();
            usleep(16000);
        }
    }
};

void handle_sig(int) { g_running = 0; }
int main() {
    std::signal(SIGINT, handle_sig);
    std::signal(SIGTERM, handle_sig);
    Compositor comp;
    if (!comp.init()) return 1;
    comp.run();
    return 0;
}
