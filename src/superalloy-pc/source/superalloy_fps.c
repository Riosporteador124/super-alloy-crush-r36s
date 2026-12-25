#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "framerate.h"
#include "../loader/so_loader.h"

void superalloy_input_snapshot(void *pads);
const so_shim *superalloy_fmod_table(void);

/* One small textured quad per rendered frame. Starts hidden on every launch
 * and toggles on R3, showing measured presentation FPS vs active frame cap. */
static void *(*proc)(const char *);
#define API(ret, name, args) static ret (*name)args
API(void, glGetIntegerv, (unsigned, int *));
API(unsigned char, glIsEnabled, (unsigned));
API(void, glEnable, (unsigned));
API(void, glDisable, (unsigned));
API(void, glBindFramebuffer, (unsigned, unsigned));
API(void, glViewport, (int, int, int, int));
API(void, glColorMask, (unsigned char, unsigned char, unsigned char, unsigned char));
API(unsigned, glCreateShader, (unsigned));
API(void, glShaderSource, (unsigned, int, const char *const *, const int *));
API(void, glCompileShader, (unsigned));
API(void, glGetShaderiv, (unsigned, unsigned, int *));
API(unsigned, glCreateProgram, (void));
API(void, glAttachShader, (unsigned, unsigned));
API(void, glLinkProgram, (unsigned));
API(void, glGetProgramiv, (unsigned, unsigned, int *));
API(void, glUseProgram, (unsigned));
API(int, glGetUniformLocation, (unsigned, const char *));
API(void, glUniform4f, (int, float, float, float, float));
API(void, glUniform1i, (int, int));
API(void, glGenTextures, (int, unsigned *));
API(void, glActiveTexture, (unsigned));
API(void, glBindTexture, (unsigned, unsigned));
API(void, glTexParameteri, (unsigned, unsigned, int));
API(void, glPixelStorei, (unsigned, int));
API(void, glTexImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
API(void, glTexSubImage2D, (unsigned, int, int, int, int, int, unsigned, unsigned, const void *));
API(void, glGenVertexArrays, (int, unsigned *));
API(void, glBindVertexArray, (unsigned));
API(void, glDrawArrays, (unsigned, int, int));
API(void, glBindBuffer, (unsigned, unsigned));
API(void, glBindSampler, (unsigned, unsigned));

enum { TEX_W = 156, TEX_H = 22 };
typedef struct {
    void *context;
    unsigned program, texture, vao;
    int bounds, picture, allocated, needs_update;
} Overlay;
static Overlay overlays[32];
static __thread Overlay *overlay;
#define program (overlay->program)
#define texture (overlay->texture)
#define vao (overlay->vao)
#define bounds (overlay->bounds)
#define picture_loc (overlay->picture)
#define dirty (overlay->needs_update)

static atomic_int visible; /* Always 0 on process startup (session-only). */
static double start, fps;
static unsigned frames;
static int valid;
static int keep_logs = -1;

static int fps_logs_enabled(void)
{
    if (keep_logs < 0) {
        const char *e = getenv("UA_KEEP_LOGS");
        keep_logs = (e && !strcmp(e, "1")) ? 1 : 0;
    }
    return keep_logs;
}

static int select_overlay(void)
{
    static void *(*current)(void);
    if (!current) current = dlsym(RTLD_DEFAULT, "SDL_GL_GetCurrentContext");
    void *context = current ? current() : NULL;
    if (!context) return 0;
    if (overlay && overlay->context == context) return 1;
    for (int i = 0; i < 32; i++)
        if (overlays[i].context == context) { overlay = overlays + i; return 1; }
    for (int i = 0; i < 32; i++)
        if (!overlays[i].context) { overlay = overlays + i; overlay->context = context; dirty = 1; return 1; }
    return 0;
}

static const unsigned char digits[10][7] = {
    {14, 17, 19, 21, 25, 17, 14}, {4, 12, 4, 4, 4, 4, 14},
    {14, 17, 1, 2, 4, 8, 31},    {30, 1, 1, 14, 1, 1, 30},
    {2, 6, 10, 18, 31, 2, 2},     {31, 16, 16, 30, 1, 1, 30},
    {14, 16, 16, 30, 17, 17, 14}, {31, 1, 2, 4, 8, 8, 8},
    {14, 17, 17, 14, 17, 17, 14}, {14, 17, 17, 15, 1, 1, 14}
};
static const unsigned char F[7] = {31, 16, 16, 30, 16, 16, 16};
static const unsigned char P[7] = {30, 17, 17, 30, 16, 16, 16};
static const unsigned char S[7] = {15, 16, 16, 14, 1, 1, 30};
static const unsigned char dot[7] = {0, 0, 0, 0, 0, 6, 6};
static const unsigned char slash[7] = {1, 2, 2, 4, 8, 8, 16};
static const unsigned char blank[7] = {0};

static const unsigned char *glyph(char c)
{
    if (c >= '0' && c <= '9') return digits[c - '0'];
    if (c == 'F') return F;
    if (c == 'P') return P;
    if (c == 'S') return S;
    if (c == '.') return dot;
    if (c == '/') return slash;
    return blank;
}

static unsigned shader(unsigned type, const char *src)
{
    unsigned s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    int ok = 0;
    glGetShaderiv(s, 0x8b81, &ok);
    return ok ? s : 0;
}

static int init(void)
{
    if (program) return 1;
    if (!proc) proc = dlsym(RTLD_DEFAULT, "SDL_GL_GetProcAddress");
    if (!proc) return 0;
#define LOAD(name) if (!name) name = proc(#name); if (!name) return 0
    LOAD(glGetIntegerv); LOAD(glIsEnabled); LOAD(glEnable); LOAD(glDisable);
    LOAD(glBindFramebuffer); LOAD(glViewport); LOAD(glColorMask);
    LOAD(glCreateShader); LOAD(glShaderSource); LOAD(glCompileShader); LOAD(glGetShaderiv);
    LOAD(glCreateProgram); LOAD(glAttachShader); LOAD(glLinkProgram); LOAD(glGetProgramiv);
    LOAD(glUseProgram); LOAD(glGetUniformLocation); LOAD(glUniform4f); LOAD(glUniform1i);
    LOAD(glGenTextures); LOAD(glActiveTexture); LOAD(glBindTexture); LOAD(glTexParameteri);
    LOAD(glPixelStorei); LOAD(glTexImage2D); LOAD(glTexSubImage2D);
    LOAD(glGenVertexArrays); LOAD(glBindVertexArray); LOAD(glDrawArrays); LOAD(glBindBuffer);
#undef LOAD
    if (!glBindSampler) glBindSampler = proc("glBindSampler");
    static const char vs_src[] =
        "#version 300 es\n"
        "uniform vec4 bounds;\n"
        "out vec2 uv;\n"
        "void main() {\n"
        "  const vec2 p[6] = vec2[6](vec2(0,0),vec2(1,0),vec2(0,1),vec2(1,0),vec2(1,1),vec2(0,1));\n"
        "  uv = p[gl_VertexID];\n"
        "  gl_Position = vec4(mix(bounds.xy, bounds.zw, uv), 0.0, 1.0);\n"
        "}\n";
    static const char fs_src[] =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform sampler2D picture;\n"
        "in vec2 uv;\n"
        "out vec4 color;\n"
        "void main() { color = texture(picture, uv); }\n";
    unsigned vs = shader(0x8b31, vs_src), fs = shader(0x8b30, fs_src);
    if (!vs || !fs) return 0;
    program = glCreateProgram();
    glAttachShader(program, vs);
    glAttachShader(program, fs);
    glLinkProgram(program);
    int ok = 0;
    glGetProgramiv(program, 0x8b82, &ok);
    if (!ok) { program = 0; return 0; }
    bounds = glGetUniformLocation(program, "bounds");
    picture_loc = glGetUniformLocation(program, "picture");
    glGenVertexArrays(1, &vao);
    glGenTextures(1, &texture);
    return 1;
}

void superalloy_fps_draw(int width, int height)
{
    if (!atomic_load_explicit(&visible, memory_order_relaxed) || width <= 0 || height <= 0) return;
    if (!select_overlay() || !init()) return;
    int old_program = 0, old_vao = 0, old_fbo = 0, old_active = 0, old_tex0 = 0, old_sampler0 = 0, old_unpack = 4, old_pbo = 0;
    int old_view[4] = {0}, pack[5] = {0}, mask[4] = {1, 1, 1, 1};
    static const unsigned states[7] = {0xb71, 0xb90, 0xc11, 0xb44, 0xbe2, 0x8db9, 0x8c89};
    static const unsigned pack_names[5] = {0xcf2, 0xcf3, 0xcf4, 0x806d, 0x806e};
    unsigned char saved[7];
    for (int i = 0; i < 7; i++) saved[i] = glIsEnabled(states[i]);
    glGetIntegerv(0x8b8d, &old_program);
    glGetIntegerv(0x85b5, &old_vao);
    glGetIntegerv(0x8ca6, &old_fbo);
    glGetIntegerv(0x84e0, &old_active);
    glGetIntegerv(0x0ba2, old_view);
    glGetIntegerv(0x0cf5, &old_unpack);
    glGetIntegerv(0x88ef, &old_pbo);
    for (int i = 0; i < 5; i++) glGetIntegerv(pack_names[i], pack + i);
    glGetIntegerv(0x0c23, mask);
    glActiveTexture(0x84c0);
    glGetIntegerv(0x8069, &old_tex0);
    if (glBindSampler) {
        glGetIntegerv(0x8919, &old_sampler0);
        glBindSampler(0, 0);
    }

    glBindFramebuffer(0x8ca9, 0);
    glViewport(0, 0, width, height);
    glColorMask(1, 1, 1, 1);
    for (int i = 0; i < 7; i++) glDisable(states[i]);
    glBindBuffer(0x88ec, 0);
    for (int i = 0; i < 5; i++) glPixelStorei(pack_names[i], 0);
    glUseProgram(program);
    glBindVertexArray(vao);
    glBindTexture(0xde1, texture);
    if (!overlay->allocated) {
        glTexParameteri(0xde1, 0x2801, 0x2600);
        glTexParameteri(0xde1, 0x2800, 0x2600);
        glTexParameteri(0xde1, 0x2802, 0x812f);
        glTexParameteri(0xde1, 0x2803, 0x812f);
        glPixelStorei(0xcf5, 4);
        glTexImage2D(0xde1, 0, 0x1908, TEX_W, TEX_H, 0, 0x1908, 0x1401, NULL);
        overlay->allocated = 1;
        dirty = 1;
    }
    if (dirty) {
        uint32_t pixels[TEX_W * TEX_H];
        for (int i = 0; i < TEX_W * TEX_H; i++) pixels[i] = 0xc8000000u;
        char text[24];
        int cap = framerate_active_cap();
        if (!valid) snprintf(text, sizeof(text), "FPS .. /%d", cap);
        else snprintf(text, sizeof(text), "FPS %.1f/%d", fps, cap);
        for (unsigned c = 0; c < strlen(text) && c < 12; c++) {
            for (int y = 0; y < 7; y++) {
                for (int x = 0; x < 5; x++) {
                    if (glyph(text[c])[y] & (1 << (4 - x))) {
                        for (int dy = 0; dy < 2; dy++) {
                            for (int dx = 0; dx < 2; dx++)
                                pixels[(4 + (6 - y) * 2 + dy) * TEX_W + 4 + c * 12 + x * 2 + dx] = 0xff8fff80;
                        }
                    }
                }
            }
        }
        glPixelStorei(0xcf5, 4);
        glTexSubImage2D(0xde1, 0, 0, 0, TEX_W, TEX_H, 0x1908, 0x1401, pixels);
        dirty = 0;
    }
    if (picture_loc >= 0) glUniform1i(picture_loc, 0);
    glUniform4f(bounds, 1.0f - (float)(TEX_W * 2 + 12) / width, 1.0f - (float)(TEX_H * 2 + 12) / height,
                1.0f - 12.0f / width, 1.0f - 12.0f / height);
    glDrawArrays(4, 0, 6);
    if (glBindSampler) glBindSampler(0, (unsigned)old_sampler0);
    glBindTexture(0xde1, old_tex0);
    glActiveTexture(old_active);
    glBindVertexArray(old_vao);
    glUseProgram(old_program);
    glBindFramebuffer(0x8ca9, old_fbo);
    glViewport(old_view[0], old_view[1], old_view[2], old_view[3]);
    glColorMask((unsigned char)mask[0], (unsigned char)mask[1], (unsigned char)mask[2], (unsigned char)mask[3]);
    glPixelStorei(0xcf5, old_unpack);
    for (int i = 0; i < 5; i++) glPixelStorei(pack_names[i], pack[i]);
    glBindBuffer(0x88ec, old_pbo);
    for (int i = 0; i < 7; i++) if (saved[i]) glEnable(states[i]);
}

void superalloy_fps_complete(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    double now = t.tv_sec + t.tv_nsec / 1e9;
    if (!start) { start = now; return; }
    frames++;
    if (now - start >= 1.0) {
        fps = frames / (now - start);
        if (fps_logs_enabled()) {
            fprintf(stderr, "[superalloy/fps] measured=%.2f cap=%d frames=%u interval=%.3f\n",
                    fps, framerate_active_cap(), frames, now - start);
        }
        frames = 0;
        start = now;
        valid = 1;
        for (int i = 0; i < 32; i++) overlays[i].needs_update = 1;
    }
}

void superalloy_fps_toggle(void)
{
    int was = atomic_load_explicit(&visible, memory_order_relaxed);
    atomic_store_explicit(&visible, !was, memory_order_relaxed);
    if (fps_logs_enabled())
        fprintf(stderr, "[superalloy/fps] overlay %s\n", was ? "hidden" : "visible");
}

static const so_shim sa_input_shims[] = {
    { "superalloy_input_snapshot", (void *)superalloy_input_snapshot },
    { NULL, NULL },
};

__attribute__((constructor))
static void sa_register_libs(void)
{
    so_register_fake_lib("libsuperalloy_input.so", sa_input_shims);
    so_register_fake_lib("superalloy_input", sa_input_shims);
    const so_shim *fmod = superalloy_fmod_table();
    so_register_fake_lib("libfmodstudio.so", fmod);
    so_register_fake_lib("fmodstudio", fmod);
    so_register_fake_lib("fmodstudio.dll", fmod);
    so_register_fake_lib("libfmodstudioL.so", fmod);
    so_register_fake_lib("fmodstudioL", fmod);
    so_register_fake_lib("libresonanceaudio.so", fmod);
    so_register_fake_lib("resonanceaudio", fmod);
}
