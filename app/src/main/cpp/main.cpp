#include "native_crash_log.h"
#include <android/log.h>
#include <android/native_activity.h>
#include <android_native_app_glue.h>
#include <aaudio/AAudio.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <string>
#include <vector>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "SHAR_Native", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SHAR_Native", __VA_ARGS__)

// --- Subset ABI libretro ---
#define RETRO_DEVICE_JOYPAD 1
#define RETRO_DEVICE_ANALOG 5
#define RETRO_DEVICE_INDEX_ANALOG_LEFT 0
#define RETRO_DEVICE_INDEX_ANALOG_RIGHT 1
#define RETRO_DEVICE_ID_ANALOG_X 0
#define RETRO_DEVICE_ID_ANALOG_Y 1

#define RETRO_DEVICE_ID_JOYPAD_B      0
#define RETRO_DEVICE_ID_JOYPAD_Y      1
#define RETRO_DEVICE_ID_JOYPAD_SELECT 2
#define RETRO_DEVICE_ID_JOYPAD_START  3
#define RETRO_DEVICE_ID_JOYPAD_UP     4
#define RETRO_DEVICE_ID_JOYPAD_DOWN   5
#define RETRO_DEVICE_ID_JOYPAD_LEFT   6
#define RETRO_DEVICE_ID_JOYPAD_RIGHT  7
#define RETRO_DEVICE_ID_JOYPAD_A      8
#define RETRO_DEVICE_ID_JOYPAD_X      9
#define RETRO_DEVICE_ID_JOYPAD_L      10
#define RETRO_DEVICE_ID_JOYPAD_R      11
#define RETRO_DEVICE_ID_JOYPAD_L2     12
#define RETRO_DEVICE_ID_JOYPAD_R2     13
#define RETRO_DEVICE_ID_JOYPAD_L3     14
#define RETRO_DEVICE_ID_JOYPAD_R3     15

#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY 9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT     10
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE    27
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY   31

#define RETRO_PIXEL_FORMAT_0RGB1555 0
#define RETRO_PIXEL_FORMAT_XRGB8888 1
#define RETRO_PIXEL_FORMAT_RGB565   2

enum retro_log_level { RETRO_LOG_DEBUG = 0, RETRO_LOG_INFO = 1, RETRO_LOG_WARN = 2, RETRO_LOG_ERROR = 3 };
typedef void (*retro_log_printf_t)(enum retro_log_level level, const char* fmt, ...);
struct retro_log_callback { retro_log_printf_t log; };

struct retro_game_info { const char* path; const void* data; size_t size; const char* meta; };
struct retro_game_geometry { unsigned base_width, base_height, max_width, max_height; float aspect_ratio; };
struct retro_system_timing { double fps, sample_rate; };
struct retro_system_av_info { struct retro_game_geometry geometry; struct retro_system_timing timing; };

typedef bool (*retro_env_t)(unsigned cmd, void* data);
typedef void (*retro_video_refresh_t)(const void* data, unsigned width, unsigned height, size_t pitch);
typedef void (*retro_audio_sample_t)(int16_t left, int16_t right);
typedef size_t (*retro_audio_sample_batch_t)(const int16_t* data, size_t frames);
typedef void (*retro_input_poll_t)(void);
typedef int16_t (*retro_input_state_t)(unsigned port, unsigned device, unsigned index, unsigned id);

// --- Signal crash handler ---
static char g_crash_log_path[512] = {0};
static void crash_signal_handler(int sig) {
    if (g_crash_log_path[0]) {
        FILE* f = fopen(g_crash_log_path, "a");
        if (f) {
            fprintf(f, "[NATIVE_CRASH] signal=%d\n", sig);
            fclose(f);
        }
    }
    _exit(128 + sig);
}

static bool ensure_dir_safe(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        cur.push_back(c);
        if (c == '/' && cur.size() > 1) {
            if (mkdir(cur.c_str(), 0770) != 0) {
                if (errno != EEXIST && errno != EACCES && errno != EPERM && errno != EROFS) return false;
            }
        }
    }
    if (mkdir(path.c_str(), 0770) != 0 && errno != EEXIST) {
        if (errno != EACCES && errno != EPERM && errno != EROFS) return false;
    }
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static void cb_log(enum retro_log_level level, const char* fmt, ...) {
    int prio = ANDROID_LOG_INFO;
    if (level == RETRO_LOG_DEBUG) prio = ANDROID_LOG_DEBUG;
    else if (level == RETRO_LOG_WARN) prio = ANDROID_LOG_WARN;
    else if (level == RETRO_LOG_ERROR) prio = ANDROID_LOG_ERROR;
    va_list ap;
    va_start(ap, fmt);
    __android_log_vprint(prio, "PlayCore", fmt, ap);
    va_end(ap);
}

struct StickState {
    int pointer_id = -1;
    float anchor_x = 0.0f, anchor_y = 0.0f;
    float knob_dx = 0.0f, knob_dy = 0.0f;
    uint8_t ax_u8 = 0x80; // 0..255 center 0x80
    uint8_t ay_u8 = 0x80;
};

struct AppState {
    android_app* app = nullptr;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    int width = 1280, height = 720;

    bool paused = false;
    bool core_loaded = false;
    bool game_loaded = false;
    bool gl_ready = false;
    bool is_error = false;
    int sample_rate = 48000;
    float core_aspect = 4.0f / 3.0f;
    std::string status_banner = "LOADING CORE...";
    std::string sys_dir;
    std::string save_dir;
    std::string rom_path;

    void* core_handle = nullptr;
    void (*fn_init)(void) = nullptr;
    void (*fn_deinit)(void) = nullptr;
    void (*fn_run)(void) = nullptr;
    bool (*fn_load_game)(const retro_game_info*) = nullptr;
    void (*fn_unload_game)(void) = nullptr;
    void (*fn_get_av)(retro_system_av_info*) = nullptr;
    void (*fn_set_env)(retro_env_t) = nullptr;
    void (*fn_set_video)(retro_video_refresh_t) = nullptr;
    void (*fn_set_audio)(retro_audio_sample_t) = nullptr;
    void (*fn_set_audio_batch)(retro_audio_sample_batch_t) = nullptr;
    void (*fn_set_input_poll)(retro_input_poll_t) = nullptr;
    void (*fn_set_input_state)(retro_input_state_t) = nullptr;

    AAudioStream* audio_stream = nullptr;
    unsigned pixel_format = RETRO_PIXEL_FORMAT_RGB565;

    GLuint quad_prog = 0;
    GLuint hud_prog = 0;
    GLuint video_tex = 0;
    int tex_w = 0, tex_h = 0;
    int alloc_tex_w = 0, alloc_tex_h = 0;
    std::vector<uint8_t> frame_rgba;

    uint16_t joy_buttons = 0;
    StickState left_stick;
    StickState right_stick;
};

static AppState* g_state = nullptr;

// --- Compact 5x7 ASCII Font untuk status & watermark di layar GLES3 ---
static const uint8_t* glyph_5x7(char raw) {
    char c = (char)toupper((unsigned char)raw);
    static const uint8_t blank[5] = {0,0,0,0,0};
    switch (c) {
        case 'A': { static const uint8_t g[5]={0x7E,0x11,0x11,0x11,0x7E}; return g; }
        case 'B': { static const uint8_t g[5]={0x7F,0x49,0x49,0x49,0x36}; return g; }
        case 'C': { static const uint8_t g[5]={0x3E,0x41,0x41,0x41,0x22}; return g; }
        case 'D': { static const uint8_t g[5]={0x7F,0x41,0x41,0x22,0x1C}; return g; }
        case 'E': { static const uint8_t g[5]={0x7F,0x49,0x49,0x49,0x41}; return g; }
        case 'F': { static const uint8_t g[5]={0x7F,0x09,0x09,0x09,0x01}; return g; }
        case 'G': { static const uint8_t g[5]={0x3E,0x41,0x49,0x49,0x7A}; return g; }
        case 'H': { static const uint8_t g[5]={0x7F,0x08,0x08,0x08,0x7F}; return g; }
        case 'I': { static const uint8_t g[5]={0x00,0x41,0x7F,0x41,0x00}; return g; }
        case 'J': { static const uint8_t g[5]={0x20,0x40,0x41,0x3F,0x01}; return g; }
        case 'K': { static const uint8_t g[5]={0x7F,0x08,0x14,0x22,0x41}; return g; }
        case 'L': { static const uint8_t g[5]={0x7F,0x40,0x40,0x40,0x40}; return g; }
        case 'M': { static const uint8_t g[5]={0x7F,0x02,0x0C,0x02,0x7F}; return g; }
        case 'N': { static const uint8_t g[5]={0x7F,0x04,0x08,0x10,0x7F}; return g; }
        case 'O': { static const uint8_t g[5]={0x3E,0x41,0x41,0x41,0x3E}; return g; }
        case 'P': { static const uint8_t g[5]={0x7F,0x09,0x09,0x09,0x06}; return g; }
        case 'Q': { static const uint8_t g[5]={0x3E,0x41,0x51,0x21,0x5E}; return g; }
        case 'R': { static const uint8_t g[5]={0x7F,0x09,0x19,0x29,0x46}; return g; }
        case 'S': { static const uint8_t g[5]={0x46,0x49,0x49,0x49,0x31}; return g; }
        case 'T': { static const uint8_t g[5]={0x01,0x01,0x7F,0x01,0x01}; return g; }
        case 'U': { static const uint8_t g[5]={0x3F,0x40,0x40,0x40,0x3F}; return g; }
        case 'V': { static const uint8_t g[5]={0x1F,0x20,0x40,0x20,0x1F}; return g; }
        case 'W': { static const uint8_t g[5]={0x3F,0x40,0x38,0x40,0x3F}; return g; }
        case 'X': { static const uint8_t g[5]={0x63,0x14,0x08,0x14,0x63}; return g; }
        case 'Y': { static const uint8_t g[5]={0x07,0x08,0x70,0x08,0x07}; return g; }
        case 'Z': { static const uint8_t g[5]={0x61,0x51,0x49,0x45,0x43}; return g; }
        case '0': { static const uint8_t g[5]={0x3E,0x51,0x49,0x45,0x3E}; return g; }
        case '1': { static const uint8_t g[5]={0x00,0x42,0x7F,0x40,0x00}; return g; }
        case '2': { static const uint8_t g[5]={0x42,0x61,0x51,0x49,0x46}; return g; }
        case '3': { static const uint8_t g[5]={0x21,0x41,0x45,0x4B,0x31}; return g; }
        case '4': { static const uint8_t g[5]={0x18,0x14,0x12,0x7F,0x10}; return g; }
        case '5': { static const uint8_t g[5]={0x27,0x45,0x45,0x45,0x39}; return g; }
        case '6': { static const uint8_t g[5]={0x3C,0x4A,0x49,0x49,0x30}; return g; }
        case '7': { static const uint8_t g[5]={0x01,0x71,0x09,0x05,0x03}; return g; }
        case '8': { static const uint8_t g[5]={0x36,0x49,0x49,0x49,0x36}; return g; }
        case '9': { static const uint8_t g[5]={0x06,0x49,0x49,0x29,0x1E}; return g; }
        case ':': { static const uint8_t g[5]={0x00,0x36,0x36,0x00,0x00}; return g; }
        case '.': { static const uint8_t g[5]={0x00,0x60,0x60,0x00,0x00}; return g; }
        case '-': { static const uint8_t g[5]={0x08,0x08,0x08,0x08,0x08}; return g; }
        case '/': { static const uint8_t g[5]={0x20,0x10,0x08,0x04,0x02}; return g; }
        case '!': { static const uint8_t g[5]={0x00,0x00,0x5F,0x00,0x00}; return g; }
        case '_': { static const uint8_t g[5]={0x40,0x40,0x40,0x40,0x40}; return g; }
        case '&': { static const uint8_t g[5]={0x36,0x49,0x55,0x22,0x50}; return g; }
        default: return blank;
    }
}

static bool cb_env(unsigned cmd, void* data) {
    if (!g_state) return false;
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *reinterpret_cast<const char**>(data) = g_state->sys_dir.c_str();
            return true;
        case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
            *reinterpret_cast<const char**>(data) = g_state->save_dir.c_str();
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            g_state->pixel_format = *reinterpret_cast<const unsigned*>(data);
            return true;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
            auto* cb = reinterpret_cast<retro_log_callback*>(data);
            if (cb) cb->log = cb_log;
            return true;
        }
        default:
            return false;
    }
}

static void cb_video(const void* data, unsigned width, unsigned height, size_t pitch) {
    if (!data || !g_state || width == 0 || height == 0) return;
    g_state->tex_w = (int)width;
    g_state->tex_h = (int)height;
    g_state->frame_rgba.resize(width * height * 4);
    const uint8_t* src = reinterpret_cast<const uint8_t*>(data);
    for (unsigned y = 0; y < height; ++y) {
        uint8_t* dst = g_state->frame_rgba.data() + y * width * 4;
        if (g_state->pixel_format == RETRO_PIXEL_FORMAT_XRGB8888) {
            const uint32_t* row = reinterpret_cast<const uint32_t*>(src + y * pitch);
            for (unsigned x = 0; x < width; ++x) {
                uint32_t p = row[x];
                dst[x*4+0] = (p >> 16) & 0xFF;
                dst[x*4+1] = (p >> 8) & 0xFF;
                dst[x*4+2] = p & 0xFF;
                dst[x*4+3] = 255;
            }
        } else if (g_state->pixel_format == RETRO_PIXEL_FORMAT_0RGB1555) {
            const uint16_t* row = reinterpret_cast<const uint16_t*>(src + y * pitch);
            for (unsigned x = 0; x < width; ++x) {
                uint16_t p = row[x];
                dst[x*4+0] = ((p >> 10) & 0x1F) * 255 / 31;
                dst[x*4+1] = ((p >> 5) & 0x1F) * 255 / 31;
                dst[x*4+2] = (p & 0x1F) * 255 / 31;
                dst[x*4+3] = 255;
            }
        } else {
            const uint16_t* row = reinterpret_cast<const uint16_t*>(src + y * pitch);
            for (unsigned x = 0; x < width; ++x) {
                uint16_t p = row[x];
                dst[x*4+0] = ((p >> 11) & 0x1F) * 255 / 31;
                dst[x*4+1] = ((p >> 5) & 0x3F) * 255 / 63;
                dst[x*4+2] = (p & 0x1F) * 255 / 31;
                dst[x*4+3] = 255;
            }
        }
    }
}

static size_t cb_audio_batch(const int16_t* data, size_t frames) {
    if (g_state && g_state->audio_stream && !g_state->paused && data && frames > 0) {
        AAudioStream_write(g_state->audio_stream, data, (int32_t)frames, 0);
    }
    return frames;
}

static void cb_audio(int16_t l, int16_t r) {
    int16_t pair[2] = {l, r};
    cb_audio_batch(pair, 1);
}

static void cb_input_poll(void) {}

static int16_t u8_to_retro_axis(uint8_t v) {
    return (int16_t)(((int)v - 128) * 256);
}

static int16_t cb_input_state(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (!g_state || port != 0) return 0;
    if (device == RETRO_DEVICE_JOYPAD) {
        return (g_state->joy_buttons & (1u << id)) ? 1 : 0;
    }
    if (device == RETRO_DEVICE_ANALOG) {
        if (index == RETRO_DEVICE_INDEX_ANALOG_LEFT) {
            return (id == RETRO_DEVICE_ID_ANALOG_X) ? u8_to_retro_axis(g_state->left_stick.ax_u8)
                                                    : u8_to_retro_axis(g_state->left_stick.ay_u8);
        }
        if (index == RETRO_DEVICE_INDEX_ANALOG_RIGHT) {
            return (id == RETRO_DEVICE_ID_ANALOG_X) ? u8_to_retro_axis(g_state->right_stick.ax_u8)
                                                    : u8_to_retro_axis(g_state->right_stick.ay_u8);
        }
    }
    return 0;
}

static void init_audio(AppState* s) {
    if (s->audio_stream) return;
    AAudioStreamBuilder* b = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK || !b) return;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setSampleRate(b, s->sample_rate > 0 ? s->sample_rate : 48000);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    if (AAudioStreamBuilder_openStream(b, &s->audio_stream) == AAUDIO_OK) {
        AAudioStream_requestStart(s->audio_stream);
    }
    AAudioStreamBuilder_delete(b);
}

static void term_audio(AppState* s) {
    if (s->audio_stream) {
        AAudioStream_requestStop(s->audio_stream);
        AAudioStream_close(s->audio_stream);
        s->audio_stream = nullptr;
    }
}

static GLuint compile_shader(GLenum type, const char* src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, nullptr);
    glCompileShader(sh);
    return sh;
}

static void init_gl_resources(AppState* s) {
    const char* vs_vid =
        "#version 300 es\n"
        "layout(location=0) in vec2 aPos;\n"
        "layout(location=1) in vec2 aUv;\n"
        "out vec2 vUv;\n"
        "void main(){ vUv=aUv; gl_Position=vec4(aPos,0.0,1.0); }\n";
    const char* fs_vid =
        "#version 300 es\n"
        "precision mediump float;\n"
        "in vec2 vUv; out vec4 oCol; uniform sampler2D uTex;\n"
        "void main(){ oCol = texture(uTex, vUv); }\n";

    s->quad_prog = glCreateProgram();
    glAttachShader(s->quad_prog, compile_shader(GL_VERTEX_SHADER, vs_vid));
    glAttachShader(s->quad_prog, compile_shader(GL_FRAGMENT_SHADER, fs_vid));
    glLinkProgram(s->quad_prog);

    const char* vs_hud =
        "#version 300 es\n"
        "layout(location=0) in vec2 aPos;\n"
        "void main(){ gl_Position=vec4(aPos,0.0,1.0); }\n";
    const char* fs_hud =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform vec4 uColor; out vec4 oCol;\n"
        "void main(){ oCol = uColor; }\n";

    s->hud_prog = glCreateProgram();
    glAttachShader(s->hud_prog, compile_shader(GL_VERTEX_SHADER, vs_hud));
    glAttachShader(s->hud_prog, compile_shader(GL_FRAGMENT_SHADER, fs_hud));
    glLinkProgram(s->hud_prog);

    glGenTextures(1, &s->video_tex);
    glBindTexture(GL_TEXTURE_2D, s->video_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    s->alloc_tex_w = 0;
    s->alloc_tex_h = 0;
    s->gl_ready = true;
}

static bool init_egl(AppState* s) {
    if (!s->app || !s->app->window) return false;
    s->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(s->display, nullptr, nullptr);
    const EGLint attribs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_NONE
    };
    EGLConfig cfg; EGLint numCfg = 0;
    eglChooseConfig(s->display, attribs, &cfg, 1, &numCfg);
    s->surface = eglCreateWindowSurface(s->display, cfg, s->app->window, nullptr);
    const EGLint ctxAttr[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    s->context = eglCreateContext(s->display, cfg, EGL_NO_CONTEXT, ctxAttr);
    eglMakeCurrent(s->display, s->surface, s->surface, s->context);
    eglQuerySurface(s->display, s->surface, EGL_WIDTH, &s->width);
    eglQuerySurface(s->display, s->surface, EGL_HEIGHT, &s->height);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    init_gl_resources(s);
    return true;
}

// Preserve PS2 state in RAM saat minimize: hancurkan EGL surface saja!
static void term_egl(AppState* s) {
    if (s->display != EGL_NO_DISPLAY) {
        eglMakeCurrent(s->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (s->surface != EGL_NO_SURFACE) eglDestroySurface(s->display, s->surface);
        if (s->context != EGL_NO_CONTEXT) eglDestroyContext(s->display, s->context);
        eglTerminate(s->display);
    }
    s->display = EGL_NO_DISPLAY;
    s->surface = EGL_NO_SURFACE;
    s->context = EGL_NO_CONTEXT;
    s->gl_ready = false;
}

static void draw_rect_px(AppState* s, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
    float sw = (float)(s->width > 0 ? s->width : 1);
    float sh = (float)(s->height > 0 ? s->height : 1);
    float nx0 = (x0 / sw) * 2.0f - 1.0f, nx1 = (x1 / sw) * 2.0f - 1.0f;
    float ny0 = 1.0f - (y0 / sh) * 2.0f, ny1 = 1.0f - (y1 / sh) * 2.0f;
    float verts[] = { nx0, ny0, nx1, ny0, nx0, ny1, nx1, ny1 };
    glUseProgram(s->hud_prog);
    glUniform4f(glGetUniformLocation(s->hud_prog, "uColor"), r, g, b, a);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void draw_circle_px(AppState* s, float cx, float cy, float rad, float r, float g, float b, float a) {
    const int SEG = 24;
    float sw = (float)(s->width > 0 ? s->width : 1);
    float sh = (float)(s->height > 0 ? s->height : 1);
    float verts[(SEG + 2) * 2];
    verts[0] = (cx / sw) * 2.0f - 1.0f;
    verts[1] = 1.0f - (cy / sh) * 2.0f;
    for (int i = 0; i <= SEG; ++i) {
        float ang = (float)i * 6.2831853f / (float)SEG;
        float px = cx + cosf(ang) * rad;
        float py = cy + sinf(ang) * rad;
        verts[(i + 1) * 2 + 0] = (px / sw) * 2.0f - 1.0f;
        verts[(i + 1) * 2 + 1] = 1.0f - (py / sh) * 2.0f;
    }
    glUseProgram(s->hud_prog);
    glUniform4f(glGetUniformLocation(s->hud_prog, "uColor"), r, g, b, a);
    glEnableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, verts);
    glDrawArrays(GL_TRIANGLE_FAN, 0, SEG + 2);
}

static void draw_comic_circle(AppState* s, float cx, float cy, float rad, float r, float g, float b, float a) {
    // Outline hitam kartun (ink) + isi tombol berwarna Springfield
    draw_circle_px(s, cx, cy, rad + std::max(2.5f, rad * 0.11f), 0.02f, 0.03f, 0.08f, a * 0.95f);
    draw_circle_px(s, cx, cy, rad, r, g, b, a);
}

static void draw_text_px(AppState* s, float x, float y, float scale, const std::string& text,
                         float r, float g, float b, float a) {
    float curX = x;
    for (char ch : text) {
        const uint8_t* cols = glyph_5x7(ch);
        for (int cx = 0; cx < 5; ++cx) {
            uint8_t bits = cols[cx];
            for (int ry = 0; ry < 7; ++ry) {
                if (bits & (1u << ry)) {
                    draw_rect_px(s,
                        curX + cx * scale, y + ry * scale,
                        curX + (cx + 1) * scale, y + (ry + 1) * scale,
                        r, g, b, a);
                }
            }
        }
        curX += 6.0f * scale;
    }
}

// Koordinat DualShock 2 berbasis tinggi layar (H) agar tombol selalu bulat sempurna di semua rasio
struct Ds2Layout {
    float w, h;
    float ls_x, ls_y, ls_r;
    float rs_x, rs_y, rs_r;
    float dp_x, dp_y, dp_r;
    float btn_x, btn_y, btn_off, btn_r;
    float l1_x, l1_y, l2_x, l2_y, r1_x, r1_y, r2_x, r2_y, sh_w, sh_h;
    float sel_x, sel_y, sta_x, sta_y, sm_w, sm_h;
    float l3_x, l3_y, r3_x, r3_y, l3_r;
};

static Ds2Layout calc_ds2(AppState* s) {
    Ds2Layout L{};
    L.w = (float)(s->width > 0 ? s->width : 1280);
    L.h = (float)(s->height > 0 ? s->height : 720);
    float H = L.h;
    L.ls_r = H * 0.135f; L.ls_x = H * 0.25f; L.ls_y = H * 0.77f;
    L.rs_r = H * 0.115f; L.rs_x = L.w - H * 0.43f; L.rs_y = H * 0.80f;
    L.dp_r = H * 0.068f; L.dp_x = H * 0.19f; L.dp_y = H * 0.44f;
    L.btn_r = H * 0.068f; L.btn_off = H * 0.125f; L.btn_x = L.w - H * 0.22f; L.btn_y = H * 0.61f;
    L.sh_w = H * 0.21f; L.sh_h = H * 0.085f;
    L.l2_x = H * 0.05f; L.l2_y = H * 0.06f;
    L.l1_x = H * 0.05f; L.l1_y = H * 0.165f;
    L.r2_x = L.w - H * 0.26f; L.r2_y = H * 0.06f;
    L.r1_x = L.w - H * 0.26f; L.r1_y = H * 0.165f;
    L.sm_w = H * 0.145f; L.sm_h = H * 0.062f;
    L.sel_x = L.w * 0.5f - H * 0.17f; L.sel_y = H * 0.89f;
    L.sta_x = L.w * 0.5f + H * 0.025f; L.sta_y = H * 0.89f;
    L.l3_r = H * 0.045f; L.l3_x = H * 0.46f; L.l3_y = H * 0.72f;
    L.r3_x = L.w - H * 0.62f; L.r3_y = H * 0.72f;
    return L;
}

static bool hit_circle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    return (dx * dx + dy * dy) <= (r * r);
}

static bool hit_rect(float px, float py, float x, float y, float w, float h) {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
}

static void draw_ds2_springfield(AppState* s) {
    Ds2Layout L = calc_ds2(s);
    float op = 0.68f;
    float p_op = 0.94f;
    auto pressed = [&](int id) { return (s->joy_buttons & (1u << id)) != 0; };

    // Left Analog (floating base + yellow thumbstick knob)
    float lbx = (s->left_stick.pointer_id >= 0) ? s->left_stick.anchor_x : L.ls_x;
    float lby = (s->left_stick.pointer_id >= 0) ? s->left_stick.anchor_y : L.ls_y;
    draw_comic_circle(s, lbx, lby, L.ls_r, 0.12f, 0.16f, 0.24f, op * 0.65f);
    draw_comic_circle(s, lbx + s->left_stick.knob_dx, lby + s->left_stick.knob_dy,
                      L.ls_r * 0.46f, 0.996f, 0.831f, 0.114f, op * 1.15f);

    // Right Analog (camera)
    float rbx = (s->right_stick.pointer_id >= 0) ? s->right_stick.anchor_x : L.rs_x;
    float rby = (s->right_stick.pointer_id >= 0) ? s->right_stick.anchor_y : L.rs_y;
    draw_comic_circle(s, rbx, rby, L.rs_r, 0.12f, 0.16f, 0.24f, op * 0.60f);
    draw_comic_circle(s, rbx + s->right_stick.knob_dx, rby + s->right_stick.knob_dy,
                      L.rs_r * 0.46f, 0.22f, 0.74f, 0.97f, op * 1.1f);

    // D-Pad (4 arah)
    float doff = L.dp_r * 1.38f;
    draw_comic_circle(s, L.dp_x, L.dp_y - doff, L.dp_r * 0.68f, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_UP) ? p_op : op);
    draw_comic_circle(s, L.dp_x, L.dp_y + doff, L.dp_r * 0.68f, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_DOWN) ? p_op : op);
    draw_comic_circle(s, L.dp_x - doff, L.dp_y, L.dp_r * 0.68f, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_LEFT) ? p_op : op);
    draw_comic_circle(s, L.dp_x + doff, L.dp_y, L.dp_r * 0.68f, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_RIGHT) ? p_op : op);

    // Face Buttons gaya Springfield: X (Gas/Biru), Square (Rem/Pink), Triangle (Mobil/Hijau), Circle (Aksi/Merah)
    draw_comic_circle(s, L.btn_x, L.btn_y - L.btn_off, L.btn_r, 0.13f, 0.77f, 0.37f, pressed(RETRO_DEVICE_ID_JOYPAD_X) ? p_op : op);
    draw_comic_circle(s, L.btn_x, L.btn_y + L.btn_off, L.btn_r, 0.23f, 0.51f, 0.96f, pressed(RETRO_DEVICE_ID_JOYPAD_B) ? p_op : op);
    draw_comic_circle(s, L.btn_x - L.btn_off, L.btn_y, L.btn_r, 0.93f, 0.28f, 0.60f, pressed(RETRO_DEVICE_ID_JOYPAD_Y) ? p_op : op);
    draw_comic_circle(s, L.btn_x + L.btn_off, L.btn_y, L.btn_r, 0.94f, 0.27f, 0.27f, pressed(RETRO_DEVICE_ID_JOYPAD_A) ? p_op : op);

    float fs = std::max(2.0f, L.h * 0.0042f);
    draw_text_px(s, L.btn_x - fs * 2.5f, L.btn_y - L.btn_off - fs * 3.5f, fs, "T", 0.02f, 0.03f, 0.08f, 0.95f);
    draw_text_px(s, L.btn_x - fs * 2.5f, L.btn_y + L.btn_off - fs * 3.5f, fs, "X", 0.98f, 0.98f, 0.98f, 0.95f);
    draw_text_px(s, L.btn_x - L.btn_off - fs * 2.5f, L.btn_y - fs * 3.5f, fs, "S", 0.98f, 0.98f, 0.98f, 0.95f);
    draw_text_px(s, L.btn_x + L.btn_off - fs * 2.5f, L.btn_y - fs * 3.5f, fs, "O", 0.98f, 0.98f, 0.98f, 0.95f);

    // Shoulder triggers L2/L1 & R2/R1
    draw_rect_px(s, L.l2_x, L.l2_y, L.l2_x + L.sh_w, L.l2_y + L.sh_h, 0.996f, 0.831f, 0.114f, pressed(RETRO_DEVICE_ID_JOYPAD_L2) ? 0.92f : 0.48f);
    draw_rect_px(s, L.l1_x, L.l1_y, L.l1_x + L.sh_w, L.l1_y + L.sh_h, 0.22f, 0.74f, 0.97f, pressed(RETRO_DEVICE_ID_JOYPAD_L) ? 0.92f : 0.48f);
    draw_rect_px(s, L.r2_x, L.r2_y, L.r2_x + L.sh_w, L.r2_y + L.sh_h, 0.996f, 0.831f, 0.114f, pressed(RETRO_DEVICE_ID_JOYPAD_R2) ? 0.92f : 0.48f);
    draw_rect_px(s, L.r1_x, L.r1_y, L.r1_x + L.sh_w, L.r1_y + L.sh_h, 0.22f, 0.74f, 0.97f, pressed(RETRO_DEVICE_ID_JOYPAD_R) ? 0.92f : 0.48f);
    float sfs = std::max(1.8f, L.h * 0.0038f);
    draw_text_px(s, L.l2_x + L.sh_w * 0.34f, L.l2_y + L.sh_h * 0.28f, sfs, "L2", 0.02f, 0.03f, 0.08f, 0.95f);
    draw_text_px(s, L.l1_x + L.sh_w * 0.34f, L.l1_y + L.sh_h * 0.28f, sfs, "L1", 0.02f, 0.03f, 0.08f, 0.95f);
    draw_text_px(s, L.r2_x + L.sh_w * 0.34f, L.r2_y + L.sh_h * 0.28f, sfs, "R2", 0.02f, 0.03f, 0.08f, 0.95f);
    draw_text_px(s, L.r1_x + L.sh_w * 0.34f, L.r1_y + L.sh_h * 0.28f, sfs, "R1", 0.02f, 0.03f, 0.08f, 0.95f);

    // L3 / R3
    draw_comic_circle(s, L.l3_x, L.l3_y, L.l3_r, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_L3) ? p_op : 0.45f);
    draw_comic_circle(s, L.r3_x, L.r3_y, L.l3_r, 0.20f, 0.25f, 0.33f, pressed(RETRO_DEVICE_ID_JOYPAD_R3) ? p_op : 0.45f);

    // Select & Start
    draw_rect_px(s, L.sel_x, L.sel_y, L.sel_x + L.sm_w, L.sel_y + L.sm_h, 0.996f, 0.831f, 0.114f, pressed(RETRO_DEVICE_ID_JOYPAD_SELECT) ? 0.92f : 0.52f);
    draw_rect_px(s, L.sta_x, L.sta_y, L.sta_x + L.sm_w, L.sta_y + L.sm_h, 0.996f, 0.831f, 0.114f, pressed(RETRO_DEVICE_ID_JOYPAD_START) ? 0.92f : 0.52f);
    float smf = std::max(1.6f, L.h * 0.0029f);
    draw_text_px(s, L.sel_x + L.sm_w * 0.16f, L.sel_y + L.sm_h * 0.26f, smf, "SEL", 0.02f, 0.03f, 0.08f, 0.95f);
    draw_text_px(s, L.sta_x + L.sm_w * 0.14f, L.sta_y + L.sm_h * 0.26f, smf, "START", 0.02f, 0.03f, 0.08f, 0.95f);

    // Watermark ringkas di tengah atas
    float wf = std::max(1.4f, L.h * 0.0025f);
    draw_text_px(s, L.w * 0.5f - wf * 66.0f, L.h * 0.025f, wf, "PORTED BY ONESHOT PORT", 0.996f, 0.831f, 0.114f, 0.42f);
}

static bool load_libretro_core(AppState* s) {
    if (s->core_loaded) return true;
    s->core_handle = dlopen("libretro.so", RTLD_LAZY);
    if (!s->core_handle) {
        s->is_error = true;
        s->status_banner = "ERROR: LIBRETRO.SO MISSING";
        LOGE("dlopen libretro.so gagal: %s", dlerror());
        return false;
    }
    s->fn_init = (decltype(s->fn_init))dlsym(s->core_handle, "retro_init");
    s->fn_deinit = (decltype(s->fn_deinit))dlsym(s->core_handle, "retro_deinit");
    s->fn_run = (decltype(s->fn_run))dlsym(s->core_handle, "retro_run");
    s->fn_load_game = (decltype(s->fn_load_game))dlsym(s->core_handle, "retro_load_game");
    s->fn_unload_game = (decltype(s->fn_unload_game))dlsym(s->core_handle, "retro_unload_game");
    s->fn_get_av = (decltype(s->fn_get_av))dlsym(s->core_handle, "retro_get_system_av_info");
    s->fn_set_env = (decltype(s->fn_set_env))dlsym(s->core_handle, "retro_set_environment");
    s->fn_set_video = (decltype(s->fn_set_video))dlsym(s->core_handle, "retro_set_video_refresh");
    s->fn_set_audio = (decltype(s->fn_set_audio))dlsym(s->core_handle, "retro_set_audio_sample");
    s->fn_set_audio_batch = (decltype(s->fn_set_audio_batch))dlsym(s->core_handle, "retro_set_audio_sample_batch");
    s->fn_set_input_poll = (decltype(s->fn_set_input_poll))dlsym(s->core_handle, "retro_set_input_poll");
    s->fn_set_input_state = (decltype(s->fn_set_input_state))dlsym(s->core_handle, "retro_set_input_state");

    if (!s->fn_init || !s->fn_run || !s->fn_load_game) {
        s->is_error = true;
        s->status_banner = "ERROR: BAD LIBRETRO SYMBOLS";
        return false;
    }
    if (s->fn_set_env) s->fn_set_env(cb_env);
    if (s->fn_set_video) s->fn_set_video(cb_video);
    if (s->fn_set_audio) s->fn_set_audio(cb_audio);
    if (s->fn_set_audio_batch) s->fn_set_audio_batch(cb_audio_batch);
    if (s->fn_set_input_poll) s->fn_set_input_poll(cb_input_poll);
    if (s->fn_set_input_state) s->fn_set_input_state(cb_input_state);
    s->fn_init();
    s->core_loaded = true;
    return true;
}

static void read_selected_rom(AppState* s) {
    if (!s->app->activity->internalDataPath) return;
    std::string marker = std::string(s->app->activity->internalDataPath) + "/selected_rom.txt";
    FILE* f = fopen(marker.c_str(), "r");
    if (f) {
        char buf[1024] = {0};
        if (fgets(buf, sizeof(buf) - 1, f)) {
            s->rom_path = buf;
            while (!s->rom_path.empty() && (s->rom_path.back() == '\n' || s->rom_path.back() == '\r')) {
                s->rom_path.pop_back();
            }
        }
        fclose(f);
    }
}

static void try_load_game(AppState* s) {
    if (s->game_loaded) return;
    if (!load_libretro_core(s)) return;
    read_selected_rom(s);
    if (s->rom_path.empty()) {
        s->is_error = true;
        s->status_banner = "ISO NOT FOUND. RETURN TO LAUNCHER";
        return;
    }
    s->status_banner = "BOOTING HIT & RUN...";
    retro_game_info info{};
    info.path = s->rom_path.c_str();
    if (s->fn_load_game(&info)) {
        s->game_loaded = true;
        s->is_error = false;
        retro_system_av_info av{};
        if (s->fn_get_av) {
            s->fn_get_av(&av);
            if (av.timing.sample_rate > 8000.0) s->sample_rate = (int)av.timing.sample_rate;
            if (av.geometry.aspect_ratio > 0.5f) s->core_aspect = av.geometry.aspect_ratio;
        }
        init_audio(s);
        s->status_banner = "RUNNING";
        LOGI("Berhasil memuat ISO: %s (sr=%d)", s->rom_path.c_str(), s->sample_rate);
    } else {
        s->is_error = true;
        s->status_banner = "ERROR: RETRO_LOAD_GAME FAILED";
        LOGE("retro_load_game gagal untuk path: %s", s->rom_path.c_str());
    }
}

static void unload_core_final(AppState* s) {
    term_audio(s);
    if (s->game_loaded && s->fn_unload_game) s->fn_unload_game();
    if (s->core_loaded && s->fn_deinit) s->fn_deinit();
    if (s->core_handle) dlclose(s->core_handle);
    s->game_loaded = false;
    s->core_loaded = false;
    s->core_handle = nullptr;
}

static void update_stick_axes(StickState& st, float px, float py, float maxR, bool mapDpad, uint16_t& btns) {
    float dx = px - st.anchor_x;
    float dy = py - st.anchor_y;
    float dist = sqrtf(dx * dx + dy * dy);
    if (dist > maxR && dist > 0.001f) {
        dx = dx * (maxR / dist);
        dy = dy * (maxR / dist);
        dist = maxR;
    }
    st.knob_dx = dx;
    st.knob_dy = dy;
    float nx = dx / maxR;
    float ny = dy / maxR;
    st.ax_u8 = (uint8_t)std::clamp(128.0f + nx * 127.0f, 0.0f, 255.0f);
    st.ay_u8 = (uint8_t)std::clamp(128.0f + ny * 127.0f, 0.0f, 255.0f);

    if (mapDpad && (dist / maxR) > 0.20f) {
        if (ny < -0.35f) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_UP);
        if (ny >  0.35f) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_DOWN);
        if (nx < -0.35f) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_LEFT);
        if (nx >  0.35f) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT);
    }
}

static int32_t on_input(android_app* app, AInputEvent* ev) {
    AppState* s = reinterpret_cast<AppState*>(app->userData);
    if (AInputEvent_getType(ev) != AINPUT_EVENT_TYPE_MOTION) return 0;

    Ds2Layout L = calc_ds2(s);
    int action = AMotionEvent_getAction(ev);
    int masked = action & AMOTION_EVENT_ACTION_MASK;
    int actionIdx = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    int actionPid = (actionIdx >= 0 && actionIdx < (int)AMotionEvent_getPointerCount(ev))
                    ? AMotionEvent_getPointerId(ev, actionIdx) : -1;

    if (masked == AMOTION_EVENT_ACTION_DOWN || masked == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        float px = AMotionEvent_getX(ev, actionIdx);
        float py = AMotionEvent_getY(ev, actionIdx);
        // Zone floating Left Analog (sudut kiri bawah)
        if (s->left_stick.pointer_id < 0 && px < L.w * 0.40f && py > L.h * 0.56f) {
            s->left_stick.pointer_id = actionPid;
            s->left_stick.anchor_x = px;
            s->left_stick.anchor_y = py;
        } else if (s->right_stick.pointer_id < 0 && px > L.w * 0.46f && px < L.w * 0.72f && py > L.h * 0.56f) {
            s->right_stick.pointer_id = actionPid;
            s->right_stick.anchor_x = px;
            s->right_stick.anchor_y = py;
        }
    } else if (masked == AMOTION_EVENT_ACTION_CANCEL) {
        s->left_stick = StickState{};
        s->right_stick = StickState{};
        s->joy_buttons = 0;
        return 1;
    } else if (masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP) {
        if (actionPid == s->left_stick.pointer_id) s->left_stick = StickState{};
        if (actionPid == s->right_stick.pointer_id) s->right_stick = StickState{};
    }

    uint16_t btns = 0;
    size_t cnt = AMotionEvent_getPointerCount(ev);
    float doff = L.dp_r * 1.38f;
    for (size_t i = 0; i < cnt; ++i) {
        int pid = AMotionEvent_getPointerId(ev, i);
        if ((masked == AMOTION_EVENT_ACTION_UP || masked == AMOTION_EVENT_ACTION_POINTER_UP) && pid == actionPid) {
            continue;
        }
        float px = AMotionEvent_getX(ev, i);
        float py = AMotionEvent_getY(ev, i);

        if (pid == s->left_stick.pointer_id) {
            update_stick_axes(s->left_stick, px, py, L.ls_r, true, btns);
            continue;
        }
        if (pid == s->right_stick.pointer_id) {
            update_stick_axes(s->right_stick, px, py, L.rs_r, false, btns);
            continue;
        }

        // D-Pad
        if (hit_circle(px, py, L.dp_x, L.dp_y - doff, L.dp_r * 0.95f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_UP);
        else if (hit_circle(px, py, L.dp_x, L.dp_y + doff, L.dp_r * 0.95f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_DOWN);
        else if (hit_circle(px, py, L.dp_x - doff, L.dp_y, L.dp_r * 0.95f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_LEFT);
        else if (hit_circle(px, py, L.dp_x + doff, L.dp_y, L.dp_r * 0.95f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT);
        // Face Buttons
        else if (hit_circle(px, py, L.btn_x, L.btn_y - L.btn_off, L.btn_r * 1.25f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_X);
        else if (hit_circle(px, py, L.btn_x, L.btn_y + L.btn_off, L.btn_r * 1.25f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_B);
        else if (hit_circle(px, py, L.btn_x - L.btn_off, L.btn_y, L.btn_r * 1.25f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_Y);
        else if (hit_circle(px, py, L.btn_x + L.btn_off, L.btn_y, L.btn_r * 1.25f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_A);
        // Shoulders
        else if (hit_rect(px, py, L.l2_x, L.l2_y, L.sh_w, L.sh_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_L2);
        else if (hit_rect(px, py, L.l1_x, L.l1_y, L.sh_w, L.sh_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_L);
        else if (hit_rect(px, py, L.r2_x, L.r2_y, L.sh_w, L.sh_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_R2);
        else if (hit_rect(px, py, L.r1_x, L.r1_y, L.sh_w, L.sh_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_R);
        // L3 / R3
        else if (hit_circle(px, py, L.l3_x, L.l3_y, L.l3_r * 1.35f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_L3);
        else if (hit_circle(px, py, L.r3_x, L.r3_y, L.l3_r * 1.35f)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_R3);
        // Select / Start
        else if (hit_rect(px, py, L.sel_x, L.sel_y, L.sm_w, L.sm_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_SELECT);
        else if (hit_rect(px, py, L.sta_x, L.sta_y, L.sm_w, L.sm_h)) btns |= (1u << RETRO_DEVICE_ID_JOYPAD_START);
    }

    s->joy_buttons = btns;
    return 1;
}

static void on_cmd(android_app* app, int32_t cmd) {
    AppState* s = reinterpret_cast<AppState*>(app->userData);
    switch (cmd) {
        case APP_CMD_INIT_WINDOW:
            if (init_egl(s)) {
                s->paused = false;
                try_load_game(s);
                if (s->game_loaded) init_audio(s);
            }
            break;
        case APP_CMD_TERM_WINDOW:
            // Jangan stop/unload core PS2 saat minimize!
            s->paused = true;
            term_audio(s);
            term_egl(s);
            break;
        case APP_CMD_PAUSE:
        case APP_CMD_STOP:
            s->paused = true;
            term_audio(s);
            break;
        case APP_CMD_RESUME:
            s->paused = false;
            if (s->gl_ready && s->game_loaded) init_audio(s);
            break;
        default:
            break;
    }
}

void android_main(android_app* app) {
    nc_init((app && app->activity) ? app->activity->externalDataPath : nullptr);
    nc_log("[STEP] android_main entered");

    AppState state;
    state.app = app;
    g_state = &state;
    app->userData = &state;
    app->onAppCmd = on_cmd;
    app->onInputEvent = on_input;

    std::string internal = app->activity->internalDataPath ? app->activity->internalDataPath : "/data/local/tmp";
    state.sys_dir = internal + "/system";
    state.save_dir = internal + "/saves";
    ensure_dir_safe(state.sys_dir);
    ensure_dir_safe(state.save_dir);
    ensure_dir_safe(internal + "/logs");
    snprintf(g_crash_log_path, sizeof(g_crash_log_path), "%s", g_nc_log_path);

    // signal(SIGSEGV, crash_signal_handler); (keep nc_signal_handler)
    // signal(SIGABRT, crash_signal_handler); (keep nc_signal_handler)

    nc_log("[STEP] entering main loop");
    static bool s_logged_run = false;
    while (true) {
        int events = 0;
        android_poll_source* src = nullptr;
        while (ALooper_pollOnce(state.paused ? 50 : 0, nullptr, &events, (void**)&src) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested != 0) {
                unload_core_final(&state);
                term_egl(&state);
                return;
            }
        }

        if (state.gl_ready && !state.paused) {
            if (state.game_loaded && state.fn_run) {
                if (!s_logged_run) { s_logged_run = true; nc_log("[STEP] calling state.fn_run()"); }
                state.fn_run();
            }
            glViewport(0, 0, state.width, state.height);
            glClearColor(0.058f, 0.090f, 0.165f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);

            if (!state.frame_rgba.empty() && state.tex_w > 0 && state.tex_h > 0) {
                glBindTexture(GL_TEXTURE_2D, state.video_tex);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
                if (state.tex_w != state.alloc_tex_w || state.tex_h != state.alloc_tex_h) {
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, state.tex_w, state.tex_h, 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, state.frame_rgba.data());
                    state.alloc_tex_w = state.tex_w;
                    state.alloc_tex_h = state.tex_h;
                } else {
                    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, state.tex_w, state.tex_h,
                                    GL_RGBA, GL_UNSIGNED_BYTE, state.frame_rgba.data());
                }
                float screenAspect = (float)state.width / (float)(state.height > 0 ? state.height : 1);
                float sx = 1.0f, sy = 1.0f;
                if (screenAspect > state.core_aspect) sx = state.core_aspect / screenAspect;
                else sy = screenAspect / state.core_aspect;

                float qv[] = {
                    -sx, -sy, 0.0f, 1.0f,
                     sx, -sy, 1.0f, 1.0f,
                    -sx,  sy, 0.0f, 0.0f,
                     sx,  sy, 1.0f, 0.0f
                };
                glUseProgram(state.quad_prog);
                glEnableVertexAttribArray(0);
                glEnableVertexAttribArray(1);
                glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), qv);
                glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), qv + 2);
                glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            } else {
                // Tampilkan banner status dengan teks nyata agar tidak pernah hang di layar polos
                float bx0 = state.width * 0.14f, bx1 = state.width * 0.86f;
                float by0 = state.height * 0.40f, by1 = state.height * 0.60f;
                if (state.is_error) {
                    draw_rect_px(&state, bx0, by0, bx1, by1, 0.72f, 0.11f, 0.11f, 0.90f);
                } else {
                    draw_rect_px(&state, bx0, by0, bx1, by1, 0.996f, 0.831f, 0.114f, 0.90f);
                }
                float tf = std::max(2.0f, state.height * 0.0050f);
                float tw = (float)state.status_banner.size() * 6.0f * tf;
                float tx = (state.width - tw) * 0.5f;
                float ty = state.height * 0.48f;
                if (state.is_error) {
                    draw_text_px(&state, tx, ty, tf, state.status_banner, 1.0f, 1.0f, 1.0f, 1.0f);
                } else {
                    draw_text_px(&state, tx, ty, tf, state.status_banner, 0.02f, 0.03f, 0.08f, 1.0f);
                }
            }

            draw_ds2_springfield(&state);
            eglSwapBuffers(state.display, state.surface);
        }
    }
}
