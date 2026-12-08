// SPDX-License-Identifier: MIT
//
// SDL functions that MonoGame gets wrapped (mg_native.c hands these out from dlsym instead of
// SDL's own):
//
//   SDL_CreateWindow, SDL_GL_CreateContext
//       MonoGame DesktopGL needs a desktop OpenGL context: it reads glGetString(GL_EXTENSIONS)
//       and requires GL_ARB/EXT_framebuffer_object there. devkitPro's SDL for Switch defaults
//       to OpenGL ES, and MonoGame does not set the profile, so ask for a 2.1 compatibility
//       context (OunceVK's Zink then gives 4.6 compatibility). SDL picks the EGL config when the
//       window is made, so the window wrapper asks too.
//
//   SDL_Init, SDL_PollEvent
//       Controllers. MonoGame 3.8.0 adds a pad only on SDL_JOYDEVICEADDED (Joystick.AddDevice,
//       which also opens it as a GamePad when SDL calls it a game controller); devkitPro's SDL
//       sends only SDL_CONTROLLERDEVICEADDED for its pads. It also lists all 8 pad slots
//       whether or not a controller is there. So we announce pads ourselves, only the ones
//       libounce's pad API says are connected (as the STS2 port's Godot joypad code checks),
//       send SDL_JOYDEVICEREMOVED when one goes away, and drop SDL's own device events.
//       SDL's pad i reads npad No1+Handheld for i == 0 and No(i+1) otherwise.
//
// Button layout: by label (Switch A is MonoGame/XNA A, B is B, X is X, Y is Y), set through an
// SDL mapping for the Switch controller. A file "buttons.txt" in the app folder containing
// "position" picks SDL's own positional layout instead (Switch B is A, as on an Xbox pad).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <EGL/egl.h>
#include "mg_native.h"

// splash.c
void splash_stop(void);
#ifdef HOST_APP_STARDEW
#include "splash_sound.h"
#endif
void splash_gl_frame(void *window, int screen_w, int screen_h);
void splash_window_frame(void *window, int screen_w, int screen_h);
void splash_before_context(void);
int splash_swap_hook(void);
void splash_window_gone(void *window);

// mg_input.c
void mg_input_init(void);
void mg_input_poll(void);
void mg_input_frame(void);
int mg_input_next_event(void *event);
int mg_input_drops(unsigned int type);
unsigned int mg_SDL_GetGlobalMouseState(int *x, int *y);
unsigned int mg_SDL_GetMouseState(int *x, int *y);
unsigned int mg_SDL_GetWindowFlags(void *window);
void mg_SDL_WarpMouseInWindow(void *window, int x, int y);
unsigned int mg_SDL_GetModState(void);

static char g_app_dir[256] = ".";

void mg_set_app_dir(const char *directory)
{
    snprintf(g_app_dir, sizeof(g_app_dir), "%s", directory);
}

// ---- GL context ----

enum {
    MG_SDL_GL_CONTEXT_MAJOR_VERSION = 17,
    MG_SDL_GL_CONTEXT_MINOR_VERSION = 18,
    MG_SDL_GL_CONTEXT_PROFILE_MASK = 21,
    MG_SDL_GL_CONTEXT_PROFILE_COMPATIBILITY = 2,
};
enum { MG_GL_RENDERER = 0x1F01, MG_GL_VERSION = 0x1F02 };

extern int SDL_GL_SetAttribute(int attribute, int value);
extern void *SDL_GL_CreateContext(void *window);
extern void *SDL_GL_GetProcAddress(const char *name);
void *mg_SDL_GL_GetProcAddress(const char *name); // hires.c
extern void *SDL_CreateWindow(const char *title, int x, int y, int w, int h, unsigned int flags);
extern const char *SDL_GetError(void);

static void ask_for_compatibility_profile(void)
{
    SDL_GL_SetAttribute(MG_SDL_GL_CONTEXT_PROFILE_MASK, MG_SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(MG_SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(MG_SDL_GL_CONTEXT_MINOR_VERSION, 1);
}

// Window size and scaling.
//
// The screen is 1920x1080 and so is SDL's window surface, but SDL reports whatever size it was
// asked for (MonoGame's default 800x480, then the game's preferred size: 1280x720 for Stardew in
// windowed mode), and MonoGame draws its back buffer at that size into the lower left of the
// surface. Giving the native window the game's size (nwindowSetModeDimensions) made the EGL
// surface 1280x720 but the system did not scale it to the screen.
//
// So: the native window and EGL surface stay at the screen's size; SDL reports the game's size
// (window and drawable agree with MonoGame's back buffer); and before each swap the game's
// picture, at the lower left of the default framebuffer, is scaled up to the whole screen with
// two framebuffer blits through an offscreen renderbuffer (GL state touched is saved and
// restored). At the screen's own size nothing extra happens.
extern void SDL_SetWindowSize(void *window, int w, int h);
extern void SDL_GetWindowSize(void *window, int *w, int *h);
extern void SDL_GL_GetDrawableSize(void *window, int *w, int *h);
extern void SDL_GL_SwapWindow(void *window);

typedef struct {
    unsigned int format;
    int w, h, refresh_rate;
    void *driverdata;
} MgDisplayMode;
extern int SDL_GetDesktopDisplayMode(int display, MgDisplayMode *mode);

static int g_screen_w = 1920, g_screen_h = 1080; // the surface, from SDL's display mode
static int g_game_w, g_game_h;                   // what the game asked for
static int g_desktop_fullscreen;           // borderless fullscreen: the game gets the whole screen
static int g_windowed_w, g_windowed_h;     // the size asked for while windowed

void mg_game_size(int *w, int *h)
{
    *w = g_game_w > 0 ? g_game_w : g_screen_w;
    *h = g_game_h > 0 ? g_game_h : g_screen_h;
}

// ---- Display modes (opt-in switch files in sdmc:/switch/stardew/) ----
//
// 4k.txt: docked, render at the TV's own resolution (3840x2160 on a 4K TV, as set in the
//   console's TV settings) instead of 1920x1080. The game's back buffer follows the screen, and
//   SwitchTweaks doubles the zoom and UI scale so everything keeps its size. Docking and
//   undocking while playing resizes the screen. Needs SMAPI with SwitchTweaks (ignored with
//   vanilla.txt or without the mod), since the game itself doesn't follow the resize. The
//   Resolution option in the game's menu makes and deletes the file, and switches right away.
// hz120.txt: in handheld mode, run the screen at 120 Hz. The game still makes 60 frames a
//   second (its logic is fixed at 60), but each one shows up to 8 ms sooner.
// novrr.txt: decline variable refresh rate. VRR is requested by default; the system uses it
//   on the handheld screen, so a late frame shows when ready instead of waiting a refresh.
#include <sys/stat.h>
static int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static int g_opt_4k = -1, g_opt_120hz, g_opt_novrr;

static void read_display_options(void)
{
    if (g_opt_4k >= 0)
        return;
    g_opt_4k = file_exists("sdmc:/switch/stardew/4k.txt") && !file_exists("sdmc:/switch/stardew/vanilla.txt") &&
               file_exists("sdmc:/switch/stardew/Mods/SwitchTweaks/SwitchTweaks.dll");
    g_opt_120hz = file_exists("sdmc:/switch/stardew/hz120.txt");
    g_opt_novrr = file_exists("sdmc:/switch/stardew/novrr.txt");
    if (file_exists("sdmc:/switch/stardew/4k.txt") && !g_opt_4k)
        fprintf(stderr, "mg: 4k.txt ignored: it needs SMAPI with the SwitchTweaks mod (and no vanilla.txt)\n");
    fprintf(stderr, "mg: display options: 4K docked %s, 120 Hz %s, VRR %s\n", g_opt_4k ? "on" : "off",
            g_opt_120hz ? "on" : "off", g_opt_novrr ? "declined" : "allowed");
}

static int g_desktop_w = 1920, g_desktop_h = 1080; // SDL's display mode
static int g_size_checks;                         // frames left in which to look often for a new screen size

// The screen size for the current operation mode.
static void screen_size_for_mode(int *w, int *h)
{
    *w = g_desktop_w;
    *h = g_desktop_h;
    if (g_opt_4k > 0 && appletGetOperationMode() == AppletOperationMode_Console) {
        s32 dw = 0, dh = 0;
        Result rc = appletGetDefaultDisplayResolution(&dw, &dh);
        static s32 logged_w = -1, logged_h = -1;
        if (dw != logged_w || dh != logged_h) {
            fprintf(stderr, "mg: 4K is on and the console is docked: its TV output is %dx%d (result 0x%x)\n", (int)dw, (int)dh, rc);
            logged_w = dw;
            logged_h = dh;
        }
        if (R_SUCCEEDED(rc) && dw > *w && dh > *h) {
            *w = dw;
            *h = dh;
        }
    }
}

// The Resolution option in the game's menu (SwitchTweaks, main thread). The screen is resized at the next swap.
void switch2host_set_4k(int on)
{
    g_opt_4k = on != 0;
    g_size_checks = 6 * 60;
    fprintf(stderr, "mg: 4K docked turned %s in the menu (%s)\n", on ? "on" : "off",
            appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
}

static void read_screen_size(void)
{
    read_display_options();
    MgDisplayMode mode;
    if (SDL_GetDesktopDisplayMode(0, &mode) == 0 && mode.w > 0 && mode.h > 0) {
        g_desktop_w = mode.w;
        g_desktop_h = mode.h;
    }
    screen_size_for_mode(&g_screen_w, &g_screen_h);
}

// MonoGame reads the display mode for its fullscreen size: report the screen's.
extern int SDL_GetCurrentDisplayMode(int display, MgDisplayMode *mode);

static int mg_SDL_GetDesktopDisplayMode(int display, MgDisplayMode *mode)
{
    int result = SDL_GetDesktopDisplayMode(display, mode);
    if (result == 0 && mode && g_screen_w > 0) {
        mode->w = g_screen_w;
        mode->h = g_screen_h;
    }
    return result;
}

static int mg_SDL_GetCurrentDisplayMode(int display, MgDisplayMode *mode)
{
    int result = SDL_GetCurrentDisplayMode(display, mode);
    if (result == 0 && mode && g_screen_w > 0) {
        mode->w = g_screen_w;
        mode->h = g_screen_h;
    }
    return result;
}

// In borderless mode MonoGame takes the window's size from the display's bounds whenever it applies a
// change, so with SDL's own (1920x1080) the game went back to that right after a switch to 4K.
typedef struct {
    int x, y, w, h;
} MgRect;
extern int SDL_GetDisplayBounds(int display, MgRect *rect);

static int mg_SDL_GetDisplayBounds(int display, MgRect *rect)
{
    int result = SDL_GetDisplayBounds(display, rect);
    if (result == 0 && rect && g_screen_w > 0) {
        rect->w = g_screen_w;
        rect->h = g_screen_h;
    }
    return result;
}

static void native_window_to_screen_size(void)
{
    Result rc = nwindowSetModeDimensions(nwindowGetDefault(), (u32)g_screen_w, (u32)g_screen_h, (u32)g_screen_w, (u32)g_screen_h);
    if (R_FAILED(rc))
        fprintf(stderr, "mg: nwindowSetModeDimensions(%dx%d) failed: 0x%x\n", g_screen_w, g_screen_h, rc);
}

static void log_sizes(void *window, const char *when)
{
    int ww = 0, wh = 0, dw = 0, dh = 0;
    SDL_GetWindowSize(window, &ww, &wh);
    SDL_GL_GetDrawableSize(window, &dw, &dh);
    EGLint sw = -1, sh = -1;
    EGLDisplay display = eglGetCurrentDisplay();
    EGLSurface surface = eglGetCurrentSurface(EGL_DRAW);
    if (display != EGL_NO_DISPLAY && surface != EGL_NO_SURFACE) {
        eglQuerySurface(display, surface, EGL_WIDTH, &sw);
        eglQuerySurface(display, surface, EGL_HEIGHT, &sh);
    }
    fprintf(stderr, "mg: %s: game %dx%d; SDL window %dx%d, drawable %dx%d, EGL surface %dx%d, screen %dx%d\n", when, g_game_w,
            g_game_h, ww, wh, dw, dh, sw, sh, g_screen_w, g_screen_h);
}

static void *mg_SDL_CreateWindow(const char *title, int x, int y, int w, int h, unsigned int flags)
{
    splash_stop(); // the boot splash gives the native window back
    ask_for_compatibility_profile();
    read_screen_size();
    // SDL's Switch window gives the native window (and EGL surface) the size it is created at,
    // so create it at the screen's size and only report the game's size.
    void *window = SDL_CreateWindow(title, x, y, g_screen_w, g_screen_h, flags);
    native_window_to_screen_size();
    g_game_w = g_windowed_w = w;
    g_game_h = g_windowed_h = h;
    if (!window)
        fprintf(stderr, "mg: SDL_CreateWindow failed: %s\n", SDL_GetError());
    else {
        log_sizes(window, "window created");
        splash_window_frame(window, g_screen_w, g_screen_h);
    }
    return window;
}

// SDL's Switch SetWindowSize destroys the EGL surface and recreates it at the new size, which the
// system then shows cropped and zoomed. The surface stays at the screen's size; the game's size is
// only remembered, reported back by SDL_GetWindowSize and scaled up at each swap.

static void mg_SDL_SetWindowSize(void *window, int w, int h)
{
    g_windowed_w = w;
    g_windowed_h = h;
    if (!g_desktop_fullscreen) {
        g_game_w = w;
        g_game_h = h;
    }
    log_sizes(window, "window resized");
}

// MonoGame's borderless mode (Stardew's "windowed borderless", its default) is SDL's desktop
// fullscreen: MonoGame then reads the window size back for its back buffer, so report the
// screen's size; leaving it, report the windowed size again. If SDL resized the native window
// on the way (its Switch SetWindowSize rebuilds the surface), put it back at the screen's size.
extern int SDL_SetWindowFullscreen(void *window, unsigned int flags);
#define MG_SDL_WINDOW_FULLSCREEN_DESKTOP 0x1001u

static void mg_keep_surface_screen_sized(void *window)
{
    int w = 0, h = 0;
    SDL_GetWindowSize(window, &w, &h);
    if (w != g_screen_w || h != g_screen_h) {
        SDL_SetWindowSize(window, g_screen_w, g_screen_h);
        native_window_to_screen_size();
    }
}

static int mg_SDL_SetWindowFullscreen(void *window, unsigned int flags)
{
    int result = SDL_SetWindowFullscreen(window, flags);
    g_desktop_fullscreen = (flags & MG_SDL_WINDOW_FULLSCREEN_DESKTOP) == MG_SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (g_desktop_fullscreen) {
        g_game_w = g_screen_w;
        g_game_h = g_screen_h;
    } else if (g_windowed_w > 0 && g_windowed_h > 0) {
        g_game_w = g_windowed_w;
        g_game_h = g_windowed_h;
    }
    mg_keep_surface_screen_sized(window);
    log_sizes(window, flags ? "fullscreen" : "windowed");
    return result;
}

static void mg_SDL_GetWindowSize(void *window, int *w, int *h)
{
    if (g_game_w > 0 && g_game_h > 0) {
        if (w) *w = g_game_w;
        if (h) *h = g_game_h;
        return;
    }
    SDL_GetWindowSize(window, w, h);
}

// Refresh rate and VRR for the window (libounce's per-refresh-rate frame rates). The game's
// vsync setting (SDL_GL_SetSwapInterval -> eglSwapInterval) sets a plain swap interval, which
// withdraws them, so this runs again after it.
static void apply_refresh_policy(void)
{
    NWindow *nw = nwindowGetDefault();
    Result rc = 0;
    if (g_opt_120hz)
        rc = nwindowSetFrameRates(nw, 120, 60, !g_opt_novrr);
    else if (g_opt_novrr)
        rc = nwindowSetVrr(nw, false);
    if (R_FAILED(rc))
        fprintf(stderr, "mg: refresh-rate request failed: 0x%x\n", rc);
}

extern int SDL_GL_SetSwapInterval(int interval);

static int mg_SDL_GL_SetSwapInterval(int interval)
{
    int result = SDL_GL_SetSwapInterval(interval);
    apply_refresh_policy();
    return result;
}

// Logs the display's refresh rate and VRR state when they change (checked every 2 s).
static void watch_refresh_rate(void)
{
    static u64 last_check;
    static u32 logged_hz;
    static int logged_vrr = -1;
    u64 now = armGetSystemTick();
    if (last_check && armTicksToNs(now - last_check) < 2000000000ULL)
        return;
    last_check = now;
    Vi2Display *display = NULL;
    u32 hz = 0;
    bool vrr = false;
    if (R_FAILED(nwindowGetVi2Display(nwindowGetDefault(), &display)) || !display ||
        R_FAILED(vi2QueryDisplayRefreshRate(display, &hz, &vrr)))
        return;
    if (hz != logged_hz || (int)vrr != logged_vrr) {
        fprintf(stderr, "mg: display now %u Hz, VRR %s (%s)\n", hz, vrr ? "active" : "inactive",
                appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
        logged_hz = hz;
        logged_vrr = vrr;
    }
}

extern int SDL_PushEvent(void *event);
extern unsigned int SDL_GetWindowID(void *window);
extern unsigned int SDL_GetTicks(void);

// 4K mode: when the console is docked or undocked, move the screen to the new mode's size and
// tell the game (a window-size event; SwitchTweaks then has the game apply it). The new default
// resolution can become readable a little after the operation-mode change, so it's rechecked
// often for a few seconds, and then every few seconds (the TV output setting can change too).
// This starts when the loading screen ends; the console may have been docked since the window was made.
static void follow_operation_mode(void *window)
{
    static int last_mode = -1;
    static unsigned int frame;
    int mode = (int)appletGetOperationMode();
    if (mode != last_mode) {
        g_size_checks = 6 * 60;
        last_mode = mode;
    }
    if (g_size_checks > 0) {
        if (g_size_checks-- % 30)
            return;
    } else if (++frame % 180)
        return;
    int w, h;
    screen_size_for_mode(&w, &h);
    if (w == g_screen_w && h == g_screen_h)
        return;
    fprintf(stderr, "mg: %s: screen %dx%d -> %dx%d\n", mode == AppletOperationMode_Console ? "docked" : "undocked",
            g_screen_w, g_screen_h, w, h);
    g_screen_w = w;
    g_screen_h = h;
    SDL_SetWindowSize(window, w, h);
    native_window_to_screen_size();
    if (g_desktop_fullscreen) {
        g_game_w = w;
        g_game_h = h;
    }
    unsigned int words[16] = {0};
    words[0] = 0x200;            // SDL_WINDOWEVENT
    words[1] = SDL_GetTicks();
    words[2] = SDL_GetWindowID(window);
    ((unsigned char *)words)[12] = 6; // SDL_WINDOWEVENT_SIZE_CHANGED
    words[4] = (unsigned int)g_game_w;
    words[5] = (unsigned int)g_game_h;
    SDL_PushEvent(words);
    log_sizes(window, "screen resized");
}

// GL, loaded once a context exists.
typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
#define MG_GL_READ_FRAMEBUFFER 0x8CA8
#define MG_GL_DRAW_FRAMEBUFFER 0x8CA9
#define MG_GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define MG_GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#define MG_GL_RENDERBUFFER 0x8D41
#define MG_GL_RENDERBUFFER_BINDING 0x8CA7
#define MG_GL_COLOR_ATTACHMENT0 0x8CE0
#define MG_GL_RGBA8 0x8058
#define MG_GL_COLOR_BUFFER_BIT 0x4000
#define MG_GL_NEAREST 0x2600
#define MG_GL_LINEAR 0x2601
#define MG_GL_SCISSOR_TEST 0x0C11
#define MG_GL_FRAMEBUFFER_SRGB 0x8DB9
#define MG_GL_COLOR_WRITEMASK 0x0C23
#define MG_GL_READ_BUFFER 0x0C02
#define MG_GL_DRAW_BUFFER 0x0C01
#define MG_GL_BACK 0x0405

static struct {
    int ready, failed;
    void (*GetIntegerv)(GLenum, GLint *);
    GLboolean (*IsEnabled)(GLenum);
    void (*Enable)(GLenum);
    void (*Disable)(GLenum);
    void (*ColorMask)(GLboolean, GLboolean, GLboolean, GLboolean);
    void (*GenFramebuffers)(GLsizei, GLuint *);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    void (*GenRenderbuffers)(GLsizei, GLuint *);
    void (*BindRenderbuffer)(GLenum, GLuint);
    void (*RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
    void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned int, GLenum);
    void (*ReadBuffer)(GLenum);
    void (*DrawBuffer)(GLenum);
    GLuint fbo, rbo;
    int rbo_w, rbo_h;
} gl;

static int load_gl(void)
{
    if (gl.ready || gl.failed)
        return gl.ready;
#define LOAD(name) (*(void **)&gl.name = SDL_GL_GetProcAddress("gl" #name))
    LOAD(GetIntegerv); LOAD(IsEnabled); LOAD(Enable); LOAD(Disable); LOAD(ColorMask);
    LOAD(GenFramebuffers); LOAD(BindFramebuffer); LOAD(FramebufferRenderbuffer);
    LOAD(GenRenderbuffers); LOAD(BindRenderbuffer); LOAD(RenderbufferStorage); LOAD(BlitFramebuffer);
    LOAD(ReadBuffer); LOAD(DrawBuffer);
#undef LOAD
    if (!gl.GetIntegerv || !gl.IsEnabled || !gl.Enable || !gl.Disable || !gl.ColorMask || !gl.GenFramebuffers ||
        !gl.BindFramebuffer || !gl.FramebufferRenderbuffer || !gl.GenRenderbuffers || !gl.BindRenderbuffer ||
        !gl.RenderbufferStorage || !gl.BlitFramebuffer || !gl.ReadBuffer || !gl.DrawBuffer) {
        fprintf(stderr, "mg: GL functions for scaling missing; not scaling\n");
        gl.failed = 1;
        return 0;
    }
    gl.GenFramebuffers(1, &gl.fbo);
    gl.GenRenderbuffers(1, &gl.rbo);
    gl.ready = 1;
    return 1;
}

// hires.c
int hires_back_buffer(int *w, int *h);

static void scale_to_screen(void)
{
    int w, h;
    // (a viewport of another shape is only a part of the picture)
    if (!hires_back_buffer(&w, &h) || w > g_screen_w || h > g_screen_h || w < 1280 || w * g_screen_h != h * g_screen_w) {
        w = g_game_w;
        h = g_game_h;
    } else if (w != g_game_w || h != g_game_h) {
        // What MonoGame really draws counts: going by our own idea of its size, the picture would
        // fill only a part of the screen.
        static int logged_w, logged_h;
        if (w != logged_w || h != logged_h)
            fprintf(stderr, "mg: the game draws at %dx%d, not %dx%d (screen %dx%d)\n", w, h, g_game_w, g_game_h, g_screen_w, g_screen_h);
        logged_w = w;
        logged_h = h;
    }
    if (w <= 0 || h <= 0 || (w == g_screen_w && h == g_screen_h) || w > g_screen_w || h > g_screen_h)
        return;
    if (!load_gl())
        return;

    GLint read_fbo, draw_fbo, rbo, read_buffer, draw_buffer, mask[4];
    gl.GetIntegerv(MG_GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    gl.GetIntegerv(MG_GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    gl.GetIntegerv(MG_GL_RENDERBUFFER_BINDING, &rbo);
    gl.GetIntegerv(MG_GL_COLOR_WRITEMASK, mask);
    GLboolean scissor = gl.IsEnabled(MG_GL_SCISSOR_TEST);
    GLboolean srgb = gl.IsEnabled(MG_GL_FRAMEBUFFER_SRGB);

    gl.BindRenderbuffer(MG_GL_RENDERBUFFER, gl.rbo);
    if (gl.rbo_w != w || gl.rbo_h != h) {
        gl.RenderbufferStorage(MG_GL_RENDERBUFFER, MG_GL_RGBA8, w, h);
        gl.rbo_w = w;
        gl.rbo_h = h;
    }
    if (scissor) gl.Disable(MG_GL_SCISSOR_TEST);
    if (srgb) gl.Disable(MG_GL_FRAMEBUFFER_SRGB);
    gl.ColorMask(1, 1, 1, 1);

    // Default framebuffer (lower left, game size) -> renderbuffer.
    gl.BindFramebuffer(MG_GL_DRAW_FRAMEBUFFER, gl.fbo);
    gl.FramebufferRenderbuffer(MG_GL_DRAW_FRAMEBUFFER, MG_GL_COLOR_ATTACHMENT0, MG_GL_RENDERBUFFER, gl.rbo);
    gl.BindFramebuffer(MG_GL_READ_FRAMEBUFFER, 0);
    gl.GetIntegerv(MG_GL_READ_BUFFER, &read_buffer);
    gl.ReadBuffer(MG_GL_BACK);
    gl.BlitFramebuffer(0, 0, w, h, 0, 0, w, h, MG_GL_COLOR_BUFFER_BIT, MG_GL_NEAREST);
    // Renderbuffer -> the whole default framebuffer, filtered.
    gl.BindFramebuffer(MG_GL_READ_FRAMEBUFFER, gl.fbo);
    gl.BindFramebuffer(MG_GL_DRAW_FRAMEBUFFER, 0);
    gl.GetIntegerv(MG_GL_DRAW_BUFFER, &draw_buffer);
    gl.DrawBuffer(MG_GL_BACK);
    gl.BlitFramebuffer(0, 0, w, h, 0, 0, g_screen_w, g_screen_h, MG_GL_COLOR_BUFFER_BIT, MG_GL_LINEAR);

    gl.DrawBuffer((GLenum)draw_buffer);
    gl.BindFramebuffer(MG_GL_READ_FRAMEBUFFER, 0);
    gl.ReadBuffer((GLenum)read_buffer);
    gl.BindFramebuffer(MG_GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
    gl.BindFramebuffer(MG_GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    gl.BindRenderbuffer(MG_GL_RENDERBUFFER, (GLuint)rbo);
    gl.ColorMask((GLboolean)mask[0], (GLboolean)mask[1], (GLboolean)mask[2], (GLboolean)mask[3]);
    if (srgb) gl.Enable(MG_GL_FRAMEBUFFER_SRGB);
    if (scissor) gl.Enable(MG_GL_SCISSOR_TEST);
}

// How fast this core runs now, in MHz: each add waits for the one before, so it's one a cycle. The best of
// three, about 0.2 ms each, in case another thread gets in between.
static int cpu_mhz(void)
{
    u64 best = ~0ull;
    for (int i = 0; i < 3; i++) {
        u64 n = 25000, x = 0, start = armGetSystemTick();
        __asm__ volatile("1: add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
                         "add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n add %1, %1, #1\n"
                         "subs %0, %0, #1\n b.ne 1b\n" : "+r"(n), "+r"(x) : : "cc");
        u64 ticks = armGetSystemTick() - start;
        if (ticks < best)
            best = ticks;
    }
    u64 ns = armTicksToNs(best);
    return ns ? (int)(25000ull * 8 * 1000 / ns) : 0;
}

// With debug_logs.txt: how long the graphics chip works on a picture, every 10 s. From its first to its
// last command, so waiting in between counts too. If that's near the time between two pictures, it's the
// graphics chip that limits the frame rate; if not, it's the CPU.
static void time_pictures(int begin)
{
    enum { PICTURES = 8 };
    static void (*gen)(GLsizei, GLuint *);
    static void (*counter)(GLuint, GLenum);
    static void (*get_int)(GLuint, GLenum, GLint *);
    static void (*get_u64)(GLuint, GLenum, uint64_t *);
    static GLuint queries[PICTURES][2];
    static int on = -1, started, next, oldest; // next and oldest only count up
    static uint64_t total, longest, last_log;
    static int count;
    if (on < 0) {
        on = file_exists("sdmc:/switch/stardew/debug_logs.txt");
        if (on) {
            *(void **)&gen = SDL_GL_GetProcAddress("glGenQueries");
            *(void **)&counter = SDL_GL_GetProcAddress("glQueryCounter");
            *(void **)&get_int = SDL_GL_GetProcAddress("glGetQueryObjectiv");
            *(void **)&get_u64 = SDL_GL_GetProcAddress("glGetQueryObjectui64v");
            on = gen && counter && get_int && get_u64;
            if (on)
                gen(PICTURES * 2, &queries[0][0]);
        }
    }
    if (!on)
        return;
    if (begin) {
        started = next - oldest < PICTURES;
        if (started)
            counter(queries[next % PICTURES][0], 0x8E28); // GL_TIMESTAMP
        return;
    }
    if (started) {
        counter(queries[next % PICTURES][1], 0x8E28);
        next++;
        started = 0;
    }
    while (oldest < next) {
        GLint ready = 0;
        get_int(queries[oldest % PICTURES][1], 0x8867, &ready); // GL_QUERY_RESULT_AVAILABLE
        if (!ready)
            break;
        uint64_t from = 0, to = 0;
        get_u64(queries[oldest % PICTURES][0], 0x8866, &from); // GL_QUERY_RESULT
        get_u64(queries[oldest % PICTURES][1], 0x8866, &to);
        oldest++;
        if (to <= from)
            continue;
        total += to - from;
        if (to - from > longest)
            longest = to - from;
        count++;
    }
    uint64_t now = armTicksToNs(armGetSystemTick());
    if (!last_log)
        last_log = now;
    if (now - last_log >= 10000000000ull && count) {
        fprintf(stderr, "mg: graphics: %.1f ms a picture, %.1f at most (%d pictures in %.1f s, screen %dx%d, %s, CPU at %d MHz)\n", total / 1e6 / count,
                longest / 1e6, count, (now - last_log) / 1e9, g_screen_w, g_screen_h,
                appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld", cpu_mhz());
        last_log = now;
        total = longest = 0;
        count = 0;
    }
}

static void mg_SDL_GL_SwapWindow(void *window)
{
    static int logged;
    if (!logged && g_game_w && (g_game_w != g_screen_w || g_game_h != g_screen_h)) {
        fprintf(stderr, "mg: scaling the game's %dx%d picture to the %dx%d screen\n", g_game_w, g_game_h, g_screen_w, g_screen_h);
        logged = 1;
    }
    if (splash_swap_hook()) { // the loading animation still has the screen
        mg_input_frame();
        return;
    }
    follow_operation_mode(window);
    scale_to_screen();
    time_pictures(0);
    SDL_GL_SwapWindow(window);
    time_pictures(1);
    static int policy_applied;
    if (!policy_applied) { // the window's layer is open by now
        apply_refresh_policy();
        policy_applied = 1;
    }
    watch_refresh_rate();
    mg_input_frame();
}

static void *mg_SDL_GL_CreateContext(void *window)
{
#ifdef HOST_APP_STARDEW
    splash_sound_yield(); // MonoGame opens its sound soon after this
#endif
    ask_for_compatibility_profile();
    splash_before_context(); // the loading animation lets go of the window for a moment
    void *context = SDL_GL_CreateContext(window);
    if (!context) {
        fprintf(stderr, "mg: SDL_GL_CreateContext failed: %s\n", SDL_GetError());
        return NULL;
    }
    typedef const unsigned char *(*GetString)(unsigned int);
    GetString get_string = (GetString)SDL_GL_GetProcAddress("glGetString");
    if (get_string) {
        const unsigned char *renderer = get_string(MG_GL_RENDERER), *version = get_string(MG_GL_VERSION);
        fprintf(stderr, "mg: GL %s, %s\n", version ? (const char *)version : "?", renderer ? (const char *)renderer : "?");
    }
    log_sizes(window, "GL context created");
    splash_gl_frame(window, g_screen_w, g_screen_h);
    return context;
}

// ---- Controllers ----

enum {
    MG_SDL_INIT_JOYSTICK = 0x200,
    MG_SDL_QUIT = 0x100,
    MG_SDL_JOYDEVICEADDED = 0x605,
    MG_SDL_JOYDEVICEREMOVED = 0x606,
    MG_SDL_CONTROLLERDEVICEADDED = 0x653,
    MG_SDL_CONTROLLERDEVICEREMOVED = 0x654,
};
#define MG_PADS 8

typedef union {
    unsigned int type;
    int words[16]; // words[2]: "which" of a device event
    unsigned char bytes[64];
} MgEvent;

extern int SDL_Init(unsigned int flags);
extern int SDL_NumJoysticks(void);
extern int SDL_JoystickGetDeviceInstanceID(int index);
extern int SDL_PollEvent(void *event);
extern int SDL_PushEvent(void *event);
extern int SDL_GameControllerAddMapping(const char *mapping);

// devkitPro SDL's GUID for its Switch pads, with SDL's button numbers (HidNpadButton bit
// order: A B X Y StickL StickR L R ZL ZR Plus Minus Left Up Right Down).
#define SWITCH_PAD_GUID "000038f853776974636820436f6e7400"
static const char *const label_mapping =
    SWITCH_PAD_GUID ",Switch Controller,a:b0,b:b1,x:b2,y:b3,back:b11,start:b10,"
    "leftstick:b4,rightstick:b5,leftshoulder:b6,rightshoulder:b7,lefttrigger:b8,righttrigger:b9,"
    "dpleft:b12,dpup:b13,dpright:b14,dpdown:b15,leftx:a0,lefty:a1,rightx:a2,righty:a3,";

static PadState g_pads[MG_PADS];

static int g_pad_instance[MG_PADS]; // SDL instance id while announced, else -1
static int g_pad_count;
// Our own device events carry this in bytes SDL's device events do not use (SDL_Event is
// copied whole into the queue), so SDL_PollEvent can tell them from SDL's.
#define MG_EVENT_MAGIC0 0x4d47504e
#define MG_EVENT_MAGIC1 0x7e3a19c5
static u64 g_last_check;


static int pad_connected(int index)
{
    padUpdate(&g_pads[index]);
    return padIsConnected(&g_pads[index]) ? 1 : 0;
}

static void push_device_event(unsigned int type, int which)
{
    MgEvent event;
    memset(&event, 0, sizeof(event));
    event.type = type;
    event.words[2] = which;
    event.words[4] = MG_EVENT_MAGIC0;
    event.words[5] = MG_EVENT_MAGIC1;
    SDL_PushEvent(&event);
}

static void check_pads(void)
{
    for (int i = 0; i < g_pad_count; i++) {
        int connected = pad_connected(i);
        if (connected && g_pad_instance[i] < 0) {
            g_pad_instance[i] = SDL_JoystickGetDeviceInstanceID(i);
            fprintf(stderr, "mg: pad %d connected (style 0x%x)\n", i, (unsigned)padGetStyleSet(&g_pads[i]));
            push_device_event(MG_SDL_JOYDEVICEADDED, i); // added: device index
        } else if (!connected && g_pad_instance[i] >= 0) {
            fprintf(stderr, "mg: pad %d disconnected\n", i);
            push_device_event(MG_SDL_JOYDEVICEREMOVED, g_pad_instance[i]); // removed: instance id
            g_pad_instance[i] = -1;
        }
    }
}

static int positional_layout_wanted(void)
{
    char path[300];
    snprintf(path, sizeof(path), "%s/buttons.txt", g_app_dir);
    FILE *file = fopen(path, "r");
    if (!file)
        return 0;
    char text[32] = {0};
    fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    return strstr(text, "position") != NULL;
}

static int mg_SDL_Init(unsigned int flags)
{
    int result = SDL_Init(flags);
    if (result != 0) {
        fprintf(stderr, "mg: SDL_Init(0x%x) failed: %s\n", flags, SDL_GetError());
        return result;
    }
    if (flags & 0x20 /* SDL_INIT_VIDEO */)
        mg_input_init();
    if (!(flags & MG_SDL_INIT_JOYSTICK))
        return result;

    if (positional_layout_wanted())
        fprintf(stderr, "mg: buttons by position (buttons.txt): Switch B is A, A is B, Y is X, X is Y\n");
    else if (SDL_GameControllerAddMapping(label_mapping) < 0)
        fprintf(stderr, "mg: button mapping failed: %s\n", SDL_GetError());
    else
        fprintf(stderr, "mg: buttons by label: Switch A is A, B is B, X is X, Y is Y\n");

    g_pad_count = SDL_NumJoysticks();
    if (g_pad_count > MG_PADS)
        g_pad_count = MG_PADS;
    for (int i = 0; i < g_pad_count; i++) {
        if (i == 0)
            padInitializeWithMask(&g_pads[i], (1ULL << HidNpadIdType_No1) | (1ULL << HidNpadIdType_Handheld));
        else
            padInitializeWithMask(&g_pads[i], 1ULL << (HidNpadIdType_No1 + i));
        g_pad_instance[i] = -1;
    }
    check_pads();
    g_last_check = armGetSystemTick();
    return result;
}

static int mg_SDL_PollEvent(void *event)
{
    // Connection changes, four times a second.
    u64 now = armGetSystemTick();
    if (g_pad_count && armTicksToNs(now - g_last_check) > 250000000ULL) {
        g_last_check = now;
        check_pads();
    }
    mg_input_poll();
    if (mg_input_next_event(event))
        return 1;
    for (;;) {
        int result = SDL_PollEvent(event);
        if (result != 1 || !event)
            return result;
        unsigned int type = *(unsigned int *)event;
        if (mg_input_drops(type))
            continue; // touch, mouse and keyboard come from mg_input.c
        if (type == 0x200 /* SDL_WINDOWEVENT */) {
            // Size events carry the real (screen-sized) window; MonoGame resizes its back buffer
            // to them, so report the game's size as SDL_GetWindowSize does.
            unsigned char what = ((unsigned char *)event)[12];
            int *data = (int *)((char *)event + 16);
            if ((what == 5 || what == 6) && g_game_w > 0 && g_game_h > 0) {
                data[0] = g_game_w;
                data[1] = g_game_h;
            }
            return result;
        }
        int device_event = type == MG_SDL_JOYDEVICEADDED || type == MG_SDL_JOYDEVICEREMOVED ||
                           type == MG_SDL_CONTROLLERDEVICEADDED || type == MG_SDL_CONTROLLERDEVICEREMOVED;
        if (!device_event)
            return result;
        const int *words = (const int *)event;
        if (words[4] == MG_EVENT_MAGIC0 && words[5] == MG_EVENT_MAGIC1)
            return result; // one of ours
        // SDL's own device events: we announce pads ourselves.
    }
}

// ---- Rumble ----
//
// MonoGame calls SDL_GameControllerRumble (and RumbleTriggers); devkitPro's SDL does not drive
// the Switch 2 controllers' motors, so send the values through HID vibration ourselves: low
// motor -> low band (160 Hz), high motor -> high band (320 Hz), both sides of the controller.
extern void *SDL_GameControllerGetJoystick(void *controller);
extern int SDL_JoystickInstanceID(void *joystick);

typedef struct {
    u32 style;      // the style the handles were made for (0: none yet)
    int count;
    HidVibrationDeviceHandle handles[2];
} MgRumble;
static MgRumble g_rumble[MG_PADS];

static int rumble_handles(int pad)
{
    u32 style = (u32)padGetStyleSet(&g_pads[pad]);
    MgRumble *r = &g_rumble[pad];
    if (r->style == style && r->count)
        return r->count;
    r->style = style;
    r->count = 0;
    HidNpadIdType id = pad == 0 ? ((style & HidNpadStyleTag_NpadHandheld) ? HidNpadIdType_Handheld : HidNpadIdType_No1)
                                : (HidNpadIdType)(HidNpadIdType_No1 + pad);
    u32 tag;
    int count = 2;
    if (style & HidNpadStyleTag_NpadHandheld) tag = HidNpadStyleTag_NpadHandheld;
    else if (style & HidNpadStyleTag_NpadFullKey) tag = HidNpadStyleTag_NpadFullKey;
    else if (style & HidNpadStyleTag_NpadJoyDual) tag = HidNpadStyleTag_NpadJoyDual;
    else if (style & HidNpadStyleTag_NpadJoyLeft) { tag = HidNpadStyleTag_NpadJoyLeft; count = 1; }
    else if (style & HidNpadStyleTag_NpadJoyRight) { tag = HidNpadStyleTag_NpadJoyRight; count = 1; }
    else return 0;
    Result rc = hidInitializeVibrationDevices(r->handles, count, id, (HidNpadStyleTag)tag);
    if (R_FAILED(rc)) {
        fprintf(stderr, "mg: rumble: hidInitializeVibrationDevices(pad %d, style 0x%x) failed: 0x%x\n", pad, style, rc);
        return 0;
    }
    fprintf(stderr, "mg: rumble ready on pad %d (style 0x%x, %d motors)\n", pad, style, count);
    r->count = count;
    return count;
}

static int mg_SDL_GameControllerRumble(void *controller, unsigned short low, unsigned short high, unsigned int duration_ms)
{
    (void)duration_ms; // MonoGame asks for "until changed" and stops with zeros
    int instance = controller ? SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(controller)) : -1;
    int pad = -1;
    for (int i = 0; i < g_pad_count; i++)
        if (g_pad_instance[i] == instance)
            pad = i;
    if (pad < 0)
        return -1;
    int count = rumble_handles(pad);
    if (!count)
        return -1;
    HidVibrationValue values[2];
    for (int i = 0; i < 2; i++) {
        values[i].amp_low = low / 65535.0f;
        values[i].freq_low = 160.0f;
        values[i].amp_high = high / 65535.0f;
        values[i].freq_high = 320.0f;
    }
    Result rc = hidSendVibrationValues(g_rumble[pad].handles, values, count);
    if (R_FAILED(rc)) {
        static int logged;
        if (!logged++)
            fprintf(stderr, "mg: rumble: hidSendVibrationValues failed: 0x%x\n", rc);
        g_rumble[pad].count = 0; // make the handles again next time
        return -1;
    }
    return 0;
}

static int mg_SDL_GameControllerRumbleTriggers(void *controller, unsigned short l, unsigned short r, unsigned int ms)
{
    (void)controller; (void)l; (void)r; (void)ms;
    return 0; // no trigger motors; succeed so MonoGame reports the rumble as done
}

static int mg_SDL_GameControllerHasRumble(void *controller)
{
    (void)controller;
    return 1;
}

extern void SDL_DestroyWindow(void *window);
extern void SDL_Quit(void);

// The loading animation stops before its window goes.
static void mg_SDL_DestroyWindow(void *window)
{
    splash_window_gone(window);
    SDL_DestroyWindow(window);
}

static void mg_SDL_Quit(void)
{
    splash_window_gone(NULL);
    SDL_Quit();
}

const MgSymbol mg_sdl_wrappers[] = {
    {"SDL_DestroyWindow", (void *)mg_SDL_DestroyWindow},
    {"SDL_Quit", (void *)mg_SDL_Quit},
    {"SDL_GameControllerRumble", (void *)mg_SDL_GameControllerRumble},
    {"SDL_GameControllerRumbleTriggers", (void *)mg_SDL_GameControllerRumbleTriggers},
    {"SDL_GameControllerHasRumble", (void *)mg_SDL_GameControllerHasRumble},
    {"SDL_SetWindowFullscreen", (void *)mg_SDL_SetWindowFullscreen},
    {"SDL_CreateWindow", (void *)mg_SDL_CreateWindow},
    {"SDL_SetWindowSize", (void *)mg_SDL_SetWindowSize},
    {"SDL_GL_SwapWindow", (void *)mg_SDL_GL_SwapWindow},
    {"SDL_GetWindowSize", (void *)mg_SDL_GetWindowSize},
    {"SDL_GL_CreateContext", (void *)mg_SDL_GL_CreateContext},
    {"SDL_Init", (void *)mg_SDL_Init},
    {"SDL_PollEvent", (void *)mg_SDL_PollEvent},
    {"SDL_GetGlobalMouseState", (void *)mg_SDL_GetGlobalMouseState},
    {"SDL_GetMouseState", (void *)mg_SDL_GetMouseState},
    {"SDL_GetWindowFlags", (void *)mg_SDL_GetWindowFlags},
    {"SDL_WarpMouseInWindow", (void *)mg_SDL_WarpMouseInWindow},
    {"SDL_GetModState", (void *)mg_SDL_GetModState},
    {"SDL_GL_SetSwapInterval", (void *)mg_SDL_GL_SetSwapInterval},
    {"SDL_GetDesktopDisplayMode", (void *)mg_SDL_GetDesktopDisplayMode},
    {"SDL_GetCurrentDisplayMode", (void *)mg_SDL_GetCurrentDisplayMode},
    {"SDL_GetDisplayBounds", (void *)mg_SDL_GetDisplayBounds},
    {"SDL_GL_GetProcAddress", (void *)mg_SDL_GL_GetProcAddress},
    {0, 0},
};
