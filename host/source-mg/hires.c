// SPDX-License-Identifier: MIT
//
// Real 4K: pictures that are bigger than the game thinks.
//
// The game draws the world and its menus into two render targets, 1920x1080 at 100% zoom, and then
// stretches those over the screen. On a 3840x2160 back buffer that would only be a blurred 1080p picture.
// So SwitchTweaks (DisplayModes.cs) asks for those two with a real size in screen pixels: the texture is
// made that big, and while it's drawn into, the viewport and scissor rectangle are scaled to match. The
// game's coordinates and texture coordinates stay as they were, so everything (sprites, text, effects,
// mods' big textures) is drawn with all the screen's pixels, and the final stretch is 1:1.
//
// MonoGame gets its GL functions from SDL_GL_GetProcAddress, which returns the ones here for the few that
// matter. Main thread only, as all of MonoGame's GL calls. With no such texture they just pass through.
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;

#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_BINDING_2D 0x8069
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_SCISSOR_TEST 0x0C11
#define GL_LINEAR 0x2601
#define GL_RGBA 0x1908
#define GL_RGBA8 0x8058
#define GL_UNSIGNED_BYTE 0x1401
#define GL_TEXTURE_MIN_FILTER 0x2801

extern void *SDL_GL_GetProcAddress(const char *name);

static struct {
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (*Scissor)(GLint, GLint, GLsizei, GLsizei);
    void (*BindFramebuffer)(GLenum, GLuint);
    void (*DeleteFramebuffers)(GLsizei, const GLuint *);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
    void (*TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    void (*GetTexImage)(GLenum, GLint, GLenum, GLenum, void *);
    void (*DeleteTextures)(GLsizei, const GLuint *);
} real;

typedef struct {
    GLuint texture;
    int w, h;           // what the game thinks
    int real_w, real_h; // what it is
} BigTexture;

typedef struct {
    GLuint framebuffer, texture;
} BigFramebuffer;

static BigTexture g_textures[32];
static int g_texture_count;
static BigFramebuffer g_framebuffers[64];
static int g_framebuffer_count;
static int g_next_w, g_next_h;       // the real size of the next texture
static GLuint g_bound;               // the framebuffer drawn into
static const BigTexture *g_drawing;  // its texture, if that's a big one

static BigTexture *find_texture(GLuint texture)
{
    for (int i = 0; i < g_texture_count; i++)
        if (g_textures[i].texture == texture)
            return &g_textures[i];
    return NULL;
}

static void find_drawing(void)
{
    g_drawing = NULL;
    for (int i = 0; i < g_framebuffer_count && g_bound; i++)
        if (g_framebuffers[i].framebuffer == g_bound)
            g_drawing = find_texture(g_framebuffers[i].texture);
}

static void forget_framebuffer(GLuint framebuffer)
{
    for (int i = 0; i < g_framebuffer_count; i++)
        if (g_framebuffers[i].framebuffer == framebuffer)
            g_framebuffers[i--] = g_framebuffers[--g_framebuffer_count];
}

static void forget_texture(GLuint texture)
{
    BigTexture *found = find_texture(texture);
    if (!found)
        return;
    *found = g_textures[--g_texture_count];
    for (int i = 0; i < g_framebuffer_count; i++)
        if (g_framebuffers[i].texture == texture)
            g_framebuffers[i--] = g_framebuffers[--g_framebuffer_count];
    find_drawing();
}

static GLuint bound_texture(void)
{
    static void (*get)(GLenum, GLint *);
    if (!get)
        *(void **)&get = SDL_GL_GetProcAddress("glGetIntegerv");
    GLint texture = 0;
    if (get)
        get(GL_TEXTURE_BINDING_2D, &texture);
    return (GLuint)texture;
}

// SwitchTweaks, around making a render target: the real size of the texture made next (0, 0: as asked).
void switch2host_next_texture_size(int w, int h)
{
    g_next_w = w;
    g_next_h = h;
}

static void big_TexImage2D(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void *data)
{
    if (target == GL_TEXTURE_2D && level == 0 && (g_next_w > 0 || g_texture_count > 0)) {
        GLuint texture = bound_texture();
        forget_texture(texture);
        if (g_next_w > 0 && g_next_h > 0 && !data && texture && g_texture_count < (int)(sizeof(g_textures) / sizeof(*g_textures))) {
            g_textures[g_texture_count++] = (BigTexture){texture, w, h, g_next_w, g_next_h};
            fprintf(stderr, "mg: a %dx%d picture of the game is drawn at %dx%d\n", w, h, g_next_w, g_next_h);
            w = g_next_w;
            h = g_next_h;
            g_next_w = g_next_h = 0;
        }
    }
    real.TexImage2D(target, level, internal, w, h, border, format, type, data);
}

static void big_DeleteTextures(GLsizei count, const GLuint *textures)
{
    for (int i = 0; i < count && g_texture_count > 0; i++)
        forget_texture(textures[i]);
    real.DeleteTextures(count, textures);
}

static void big_BindFramebuffer(GLenum target, GLuint framebuffer)
{
    real.BindFramebuffer(target, framebuffer);
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) {
        g_bound = framebuffer;
        find_drawing(); // MonoGame sets the viewport and scissor rectangle after this
    }
}

static void big_DeleteFramebuffers(GLsizei count, const GLuint *framebuffers)
{
    for (int i = 0; i < count; i++) {
        forget_framebuffer(framebuffers[i]);
        if (framebuffers[i] == g_bound)
            g_bound = 0;
    }
    find_drawing();
    real.DeleteFramebuffers(count, framebuffers);
}

static void big_FramebufferTexture2D(GLenum target, GLenum attachment, GLenum texture_target, GLuint texture, GLint level)
{
    real.FramebufferTexture2D(target, attachment, texture_target, texture, level);
    if (attachment != GL_COLOR_ATTACHMENT0 || target == GL_READ_FRAMEBUFFER || !g_bound)
        return;
    forget_framebuffer(g_bound);
    if (find_texture(texture) && g_framebuffer_count < (int)(sizeof(g_framebuffers) / sizeof(*g_framebuffers)))
        g_framebuffers[g_framebuffer_count++] = (BigFramebuffer){g_bound, texture};
    find_drawing();
}

// Both edges are scaled and rounded, so neighbouring rectangles still meet.
static int scale(int value, int size, int real_size)
{
    int64_t n = (int64_t)value * real_size * 2 + size;
    int64_t d = (int64_t)size * 2;
    return (int)(n >= 0 ? n / d : -((-n + d - 1) / d));
}

static void scale_rectangle(GLint *x, GLint *y, GLsizei *w, GLsizei *h)
{
    const BigTexture *t = g_drawing;
    int right = scale(*x + *w, t->w, t->real_w), top = scale(*y + *h, t->h, t->real_h);
    *x = scale(*x, t->w, t->real_w);
    *y = scale(*y, t->h, t->real_h);
    *w = right - *x;
    *h = top - *y;
}

// The size MonoGame draws the screen's own picture at: it sets a viewport that big whenever it turns to the
// screen. Gives 0 if it hasn't since the last time this was asked.
static int g_back_w, g_back_h;

int hires_back_buffer(int *w, int *h)
{
    int known = g_back_w > 0 && g_back_h > 0;
    *w = g_back_w;
    *h = g_back_h;
    g_back_w = g_back_h = 0;
    return known;
}

static void big_Viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (!g_bound) {
        if (x + w > g_back_w) g_back_w = x + w;
        if (y + h > g_back_h) g_back_h = y + h;
    }
    if (g_drawing)
        scale_rectangle(&x, &y, &w, &h);
    real.Viewport(x, y, w, h);
}

static void big_Scissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
    if (g_drawing)
        scale_rectangle(&x, &y, &w, &h);
    real.Scissor(x, y, w, h);
}

// Reading a big texture back (RenderTarget2D.GetData, a mod's screenshot): the caller's memory is for the
// size it knows, so it gets a copy scaled down to that.
static void big_GetTexImage(GLenum target, GLint level, GLenum format, GLenum type, void *out)
{
    GLuint texture = target == GL_TEXTURE_2D && g_texture_count > 0 ? bound_texture() : 0;
    const BigTexture *big = texture ? find_texture(texture) : NULL;
    if (!big) {
        real.GetTexImage(target, level, format, type, out);
        return;
    }
    static struct {
        void (*GetIntegerv)(GLenum, GLint *);
        unsigned char (*IsEnabled)(GLenum);
        void (*Enable)(GLenum);
        void (*Disable)(GLenum);
        void (*GenTextures)(GLsizei, GLuint *);
        void (*BindTexture)(GLenum, GLuint);
        void (*TexParameteri)(GLenum, GLenum, GLint);
        void (*GenFramebuffers)(GLsizei, GLuint *);
        void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, unsigned int, GLenum);
    } gl;
#define LOAD(name) (*(void **)&gl.name = SDL_GL_GetProcAddress("gl" #name))
    if (!LOAD(GetIntegerv) || !LOAD(IsEnabled) || !LOAD(Enable) || !LOAD(Disable) || !LOAD(GenTextures) || !LOAD(BindTexture) ||
        !LOAD(TexParameteri) || !LOAD(GenFramebuffers) || !LOAD(BlitFramebuffer))
        return;
#undef LOAD
    GLint read_fbo = 0, draw_fbo = 0;
    gl.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read_fbo);
    gl.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw_fbo);
    unsigned char scissor = gl.IsEnabled(GL_SCISSOR_TEST);
    if (scissor)
        gl.Disable(GL_SCISSOR_TEST);

    GLuint small = 0, fbos[2] = {0, 0};
    gl.GenTextures(1, &small);
    gl.BindTexture(GL_TEXTURE_2D, small);
    gl.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    real.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, big->w, big->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gl.GenFramebuffers(2, fbos);
    real.BindFramebuffer(GL_READ_FRAMEBUFFER, fbos[0]);
    real.FramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    real.BindFramebuffer(GL_DRAW_FRAMEBUFFER, fbos[1]);
    real.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, small, 0);
    gl.BlitFramebuffer(0, 0, big->real_w, big->real_h, 0, 0, big->w, big->h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    real.GetTexImage(GL_TEXTURE_2D, 0, format, type, out);

    real.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read_fbo);
    real.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw_fbo);
    gl.BindTexture(GL_TEXTURE_2D, texture);
    real.DeleteFramebuffers(2, fbos);
    real.DeleteTextures(1, &small);
    if (scissor)
        gl.Enable(GL_SCISSOR_TEST);
}

// For MonoGame, in place of SDL's.
void *mg_SDL_GL_GetProcAddress(const char *name)
{
    void *function = SDL_GL_GetProcAddress(name);
    if (!function || !name)
        return function;
#define WRAP(short_name)                                                                   \
    if (strcmp(name, "gl" #short_name) == 0 || strcmp(name, "gl" #short_name "EXT") == 0) { \
        *(void **)&real.short_name = function;                                             \
        return (void *)big_##short_name;                                                   \
    }
    WRAP(Viewport)
    WRAP(Scissor)
    WRAP(BindFramebuffer)
    WRAP(DeleteFramebuffers)
    WRAP(FramebufferTexture2D)
    WRAP(TexImage2D)
    WRAP(GetTexImage)
    WRAP(DeleteTextures)
#undef WRAP
    return function;
}
