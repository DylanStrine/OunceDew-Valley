// SPDX-License-Identifier: MIT
//
// Touch screen, USB keyboard and USB mouse for MonoGame, read straight from libnx HID.
//
// MonoGame polls the mouse with SDL_GetGlobalMouseState (buttons only while SDL_GetWindowFlags
// says the window has mouse focus) and moves it with SDL_WarpMouseInWindow; keys, typed text and
// the wheel come as SDL events. devkitPro SDL's own Switch input reports positions in the
// screen-sized window rather than the game's back buffer and gives no text events, so we drop its
// keyboard, mouse and touch events and give MonoGame ours instead, everything in game coordinates.
//
// Touch: a finger moves the cursor; a tap is a left click there; touch, move and drag holds the
// left button (from where the finger went down); a long press (half a second without moving) or a
// two-finger tap is a right click.
// Mouse: relative motion moves one cursor (shared with touch and the game's own warps), clamped to
// the game; buttons and wheel. Keyboard: key down/up events with SDL keycodes, held keys repeat,
// and text input for a US layout (letters, digits, punctuation, keypad).

#include <stdio.h>
#include <string.h>
#include <switch.h>

void mg_game_size(int *w, int *h);
extern int SDL_GetKeyFromScancode(int scancode);
extern unsigned int SDL_GetWindowFlags(void *window);

enum {
    EV_KEYDOWN = 0x300, EV_KEYUP = 0x301, EV_TEXTINPUT = 0x303,
    EV_MOUSEWHEEL = 0x403,
    BTN_LEFT = 1, BTN_MIDDLE = 2, BTN_RIGHT = 4, BTN_X1 = 8, BTN_X2 = 16,
};

static int g_ready;
static float g_mx = -1, g_my = -1;   // the cursor, in game coordinates (-1: not placed yet)
static unsigned int g_touch_buttons, g_usb_buttons;
static u64 g_frame;                  // counts SDL_GL_SwapWindow calls
static u64 g_polled_frame = ~0ULL;

// ---- our own event queue ----

#define QUEUE 64
static unsigned char g_queue[QUEUE][56];
static int g_head, g_tail;

static unsigned char *queue_slot(void)
{
    int next = (g_tail + 1) % QUEUE;
    if (next == g_head)
        return NULL; // full: drop
    unsigned char *e = g_queue[g_tail];
    memset(e, 0, 56);
    g_tail = next;
    return e;
}

int mg_input_next_event(void *event)
{
    if (g_head == g_tail)
        return 0;
    if (event) {
        memcpy(event, g_queue[g_head], 56);
        g_head = (g_head + 1) % QUEUE;
    }
    return 1;
}

static u32 ticks_ms(void) { return (u32)(armTicksToNs(armGetSystemTick()) / 1000000ULL); }

static void game_size(float *w, float *h)
{
    int gw = 0, gh = 0;
    mg_game_size(&gw, &gh);
    *w = gw > 0 ? (float)gw : 1280.0f;
    *h = gh > 0 ? (float)gh : 720.0f;
}

static void move_to(float x, float y)
{
    float w, h;
    game_size(&w, &h);
    g_mx = x < 0 ? 0 : x > w - 1 ? w - 1 : x;
    g_my = y < 0 ? 0 : y > h - 1 ? h - 1 : y;
}

// ---- touch ----

enum { T_IDLE, T_PENDING, T_DRAG, T_LONG, T_TWO };
static int g_tstate = T_IDLE;
static float g_touch_w = 1280, g_touch_h = 720; // the panel's coordinate space
static float g_t0x, g_t0y;                     // where the first finger went down (touch space)
static u64 g_t0_tick;
static u64 g_last_touch_sample;
static unsigned int g_pulse_buttons; // a click being played out
static int g_pulse_frames;           // frames left with the button down (then one up)
static int g_touch_logs;

static void touch_to_game(float tx, float ty, float *gx, float *gy)
{
    float w, h;
    game_size(&w, &h);
    *gx = tx * w / g_touch_w;
    *gy = ty * h / g_touch_h;
}

static void click(unsigned int button)
{
    g_pulse_buttons = button;
    g_pulse_frames = 2;
}

static void poll_touch(void)
{
    HidTouchScreenState st;
    if (hidGetTouchScreenStates(&st, 1) < 1 || st.sampling_number == g_last_touch_sample)
        return;
    g_last_touch_sample = st.sampling_number;
    int count = st.count < 0 ? 0 : st.count > 16 ? 16 : st.count;

    for (int i = 0; i < count; i++) {
        // Our panel's space: 1280x720 on the first Switch; grow to the screen if we see more.
        if (st.touches[i].x > g_touch_w + 1 || st.touches[i].y > g_touch_h + 1) {
            g_touch_w = 1920;
            g_touch_h = 1080;
            fprintf(stderr, "mg: touch coordinates go past 1280x720 (%u,%u): using 1920x1080\n", st.touches[i].x, st.touches[i].y);
        }
    }
    if (count && g_touch_logs < 6) {
        g_touch_logs++;
        fprintf(stderr, "mg: touch %d finger(s), first at %u,%u\n", count, st.touches[0].x, st.touches[0].y);
    }

    u64 now = armGetSystemTick();
    float tx = count ? (float)st.touches[0].x : 0, ty = count ? (float)st.touches[0].y : 0;
    float gx, gy;
    touch_to_game(tx, ty, &gx, &gy);
    // movement threshold: ~24 px of a 1280-wide panel
    float scale = 1280.0f / g_touch_w;
    float dx = (tx - g_t0x) * scale, dy = (ty - g_t0y) * scale;
    int moved = dx * dx + dy * dy > 24.0f * 24.0f;
    u64 held_ms = armTicksToNs(now - g_t0_tick) / 1000000ULL;

    switch (g_tstate) {
    case T_IDLE:
        if (count) {
            g_t0x = tx;
            g_t0y = ty;
            g_t0_tick = now;
            move_to(gx, gy); // the cursor jumps to the finger, no button yet
            g_tstate = count > 1 ? T_TWO : T_PENDING;
        }
        break;
    case T_PENDING:
        if (!count) {
            click(BTN_LEFT); // a tap
            g_tstate = T_IDLE;
        } else if (count > 1) {
            g_tstate = T_TWO;
        } else if (moved) {
            // a drag: press where the finger went down, then follow it
            float sx, sy;
            touch_to_game(g_t0x, g_t0y, &sx, &sy);
            move_to(sx, sy);
            g_touch_buttons = BTN_LEFT;
            g_tstate = T_DRAG;
        } else if (held_ms >= 500) {
            click(BTN_RIGHT); // a long press
            g_tstate = T_LONG;
        } else {
            move_to(gx, gy);
        }
        break;
    case T_DRAG:
        if (!count) {
            g_touch_buttons = 0;
            g_tstate = T_IDLE;
        } else {
            move_to(gx, gy);
        }
        break;
    case T_LONG:
        if (!count)
            g_tstate = T_IDLE;
        else
            move_to(gx, gy);
        break;
    case T_TWO:
        if (!count) {
            float sx, sy;
            touch_to_game(g_t0x, g_t0y, &sx, &sy);
            move_to(sx, sy);
            click(BTN_RIGHT); // a two-finger tap
            g_tstate = T_IDLE;
        }
        break;
    }
}

// ---- mouse ----

static u64 g_last_mouse_sample;
static int g_mouse_logged;

static void push_wheel(int x, int y)
{
    unsigned char *e = queue_slot();
    if (!e)
        return;
    u32 v;
    v = EV_MOUSEWHEEL; memcpy(e + 0, &v, 4);
    v = ticks_ms(); memcpy(e + 4, &v, 4);
    v = 1; memcpy(e + 8, &v, 4); // windowID
    memcpy(e + 16, &x, 4);
    memcpy(e + 20, &y, 4);
    float fx = (float)x, fy = (float)y;
    memcpy(e + 28, &fx, 4);
    memcpy(e + 32, &fy, 4);
    int mx = (int)g_mx, my = (int)g_my;
    memcpy(e + 36, &mx, 4);
    memcpy(e + 40, &my, 4);
}

static int wheel_steps(int delta)
{
    if (!delta) return 0;
    if (delta >= 120 || delta <= -120) return delta / 120;
    return delta > 0 ? 1 : -1;
}

static void poll_mouse(void)
{
    HidMouseState st[17];
    size_t n = hidGetMouseStates(st, 17);
    if (!n)
        return;
    if (!(st[0].attributes & HidMouseAttribute_IsConnected)) {
        g_usb_buttons = 0;
        g_last_mouse_sample = st[0].sampling_number;
        return;
    }
    if (!g_mouse_logged) {
        g_mouse_logged = 1;
        fprintf(stderr, "mg: USB mouse connected\n");
    }
    float w, h;
    game_size(&w, &h);
    float speed = w / 1280.0f;
    int sum_dx = 0, sum_dy = 0, wheel_x = 0, wheel_y = 0;
    // newest first; take every sample we have not seen
    for (size_t i = 0; i < n; i++) {
        if (g_last_mouse_sample && st[i].sampling_number <= g_last_mouse_sample)
            break;
        sum_dx += st[i].delta_x;
        sum_dy += st[i].delta_y;
        wheel_x += st[i].wheel_delta_x;
        wheel_y += st[i].wheel_delta_y;
    }
    g_last_mouse_sample = st[0].sampling_number;
    if (sum_dx || sum_dy) {
        if (g_mx < 0) {
            g_mx = w / 2;
            g_my = h / 2;
        }
        move_to(g_mx + sum_dx * speed, g_my + sum_dy * speed);
    }
    if (wheel_x || wheel_y) {
        static int wheel_logs;
        if (wheel_logs < 5) {
            wheel_logs++;
            fprintf(stderr, "mg: mouse wheel raw x %d y %d\n", wheel_x, wheel_y);
        }
        // Some mice report the ordinary (vertical) wheel in the X field: take X as vertical when Y
        // is still.
        if (wheel_y)
            push_wheel(wheel_steps(wheel_x), wheel_steps(wheel_y));
        else
            push_wheel(0, wheel_steps(wheel_x));
    }
    u32 b = st[0].buttons;
    g_usb_buttons = (b & HidMouseButton_Left ? BTN_LEFT : 0) | (b & HidMouseButton_Right ? BTN_RIGHT : 0) |
                    (b & HidMouseButton_Middle ? BTN_MIDDLE : 0) | (b & HidMouseButton_Back ? BTN_X1 : 0) |
                    (b & HidMouseButton_Forward ? BTN_X2 : 0);
}

// ---- keyboard ----

static u64 g_keys[4];          // what we last reported down
static u64 g_modifiers;
static u64 g_last_key_sample;
static int g_repeat_key;       // the last key pressed, while held
static u64 g_repeat_next;      // when it next repeats (ticks)
static int g_keyboard_logged;

static unsigned short sdl_mod(void)
{
    unsigned short m = 0;
    if (g_modifiers & HidKeyboardModifier_Shift) m |= 0x0001;    // KMOD_LSHIFT
    if (g_modifiers & HidKeyboardModifier_Control) m |= 0x0040;  // KMOD_LCTRL
    if (g_modifiers & HidKeyboardModifier_LeftAlt) m |= 0x0100;  // KMOD_LALT
    if (g_modifiers & HidKeyboardModifier_RightAlt) m |= 0x0200; // KMOD_RALT
    if (g_modifiers & HidKeyboardModifier_Gui) m |= 0x0400;      // KMOD_LGUI
    if (g_modifiers & HidKeyboardModifier_NumLock) m |= 0x1000;  // KMOD_NUM
    if (g_modifiers & HidKeyboardModifier_CapsLock) m |= 0x2000; // KMOD_CAPS
    return m;
}

unsigned int mg_input_mod_state(void) { return sdl_mod(); }

static void push_key(int scancode, int down, int repeat)
{
    unsigned char *e = queue_slot();
    if (!e)
        return;
    u32 v;
    v = down ? EV_KEYDOWN : EV_KEYUP; memcpy(e + 0, &v, 4);
    v = ticks_ms(); memcpy(e + 4, &v, 4);
    v = 1; memcpy(e + 8, &v, 4);
    e[12] = down ? 1 : 0; // state
    e[13] = repeat ? 1 : 0;
    int sym = SDL_GetKeyFromScancode(scancode);
    memcpy(e + 16, &scancode, 4);
    memcpy(e + 20, &sym, 4);
    unsigned short mod = sdl_mod();
    memcpy(e + 24, &mod, 2);
}

// US layout text for a key, or 0.
static char key_text(int sc)
{
    int shift = (g_modifiers & HidKeyboardModifier_Shift) != 0;
    int caps = (g_modifiers & HidKeyboardModifier_CapsLock) != 0;
    if (sc >= 4 && sc <= 29) {
        char c = (char)('a' + sc - 4);
        return (shift ^ caps) ? (char)(c - 32) : c;
    }
    static const char plain[] = "1234567890\0\0\0\0 -=[]\\#;'`,./";
    static const char shifted[] = "!@#$%^&*()\0\0\0\0 _+{}|~:\"~<>?";
    if (sc >= 30 && sc <= 56)
        return shift ? shifted[sc - 30] : plain[sc - 30];
    switch (sc) {
    case 84: return '/';
    case 85: return '*';
    case 86: return '-';
    case 87: return '+';
    case 98: return '0';
    case 99: return '.';
    default: break;
    }
    if (sc >= 89 && sc <= 97)
        return (char)('1' + sc - 89);
    return 0;
}

static void push_text(int scancode)
{
    if (g_modifiers & (HidKeyboardModifier_Control | HidKeyboardModifier_Gui | HidKeyboardModifier_LeftAlt))
        return;
    char c = key_text(scancode);
    if (!c)
        return;
    unsigned char *e = queue_slot();
    if (!e)
        return;
    u32 v;
    v = EV_TEXTINPUT; memcpy(e + 0, &v, 4);
    v = ticks_ms(); memcpy(e + 4, &v, 4);
    v = 1; memcpy(e + 8, &v, 4);
    e[12] = (unsigned char)c; // UTF-8 (ASCII), zero-terminated by the memset
}

static int is_modifier_key(int sc) { return sc >= 224 && sc <= 231; }

static void apply_keyboard(const HidKeyboardState *st)
{
    g_modifiers = st->modifiers;
    u64 keys[4];
    memcpy(keys, st->keys, sizeof keys);
    // Modifier keys as keys too (LCtrl 224, LShift 225, LAlt 226, LGui 227, RAlt 230), in case the
    // bitmap leaves them out; not when the bitmap already has either side.
#define HAS(sc) ((st->keys[(sc) >> 6] >> ((sc) & 63)) & 1)
#define ADD(sc) (keys[(sc) >> 6] |= 1ULL << ((sc) & 63))
    if ((st->modifiers & HidKeyboardModifier_Control) && !HAS(224) && !HAS(228)) ADD(224);
    if ((st->modifiers & HidKeyboardModifier_Shift) && !HAS(225) && !HAS(229)) ADD(225);
    if ((st->modifiers & HidKeyboardModifier_LeftAlt) && !HAS(226)) ADD(226);
    if ((st->modifiers & HidKeyboardModifier_RightAlt) && !HAS(230)) ADD(230);
    if ((st->modifiers & HidKeyboardModifier_Gui) && !HAS(227) && !HAS(231)) ADD(227);
#undef HAS
#undef ADD
    for (int sc = 1; sc < 256; sc++) {
        u64 bit = 1ULL << (sc & 63);
        int was = (g_keys[sc >> 6] & bit) != 0, now = (keys[sc >> 6] & bit) != 0;
        if (was == now)
            continue;
        push_key(sc, now, 0);
        if (now) {
            push_text(sc);
            if (!is_modifier_key(sc)) {
                g_repeat_key = sc;
                g_repeat_next = armGetSystemTick() + armNsToTicks(500000000ULL);
            }
        } else if (sc == g_repeat_key) {
            g_repeat_key = 0;
        }
    }
    memcpy(g_keys, keys, sizeof g_keys);
}

static void poll_keyboard(void)
{
    HidKeyboardState st[17];
    size_t n = hidGetKeyboardStates(st, 17);
    if (!n)
        return;
    if (!g_keyboard_logged && (st[0].keys[0] | st[0].keys[1] | st[0].keys[2] | st[0].keys[3])) {
        g_keyboard_logged = 1;
        fprintf(stderr, "mg: USB keyboard in use\n");
    }
    // oldest unseen first, so quick taps between frames still go down and up
    size_t first = 0;
    while (first < n && (!g_last_key_sample || st[first].sampling_number > g_last_key_sample))
        first++;
    for (size_t i = first; i-- > 0;)
        apply_keyboard(&st[i]);
    g_last_key_sample = st[0].sampling_number;

    if (g_repeat_key && armGetSystemTick() >= g_repeat_next) {
        g_repeat_next = armGetSystemTick() + armNsToTicks(40000000ULL);
        push_key(g_repeat_key, 1, 1);
        push_text(g_repeat_key);
    }
}

// ---- hooks ----

void mg_input_init(void)
{
    if (g_ready)
        return;
    hidInitializeTouchScreen();
    hidInitializeMouse();
    hidInitializeKeyboard();
    g_ready = 1;
    fprintf(stderr, "mg: touch screen, USB mouse and USB keyboard on (tap: left click; hold or two-finger tap: right click)\n");
}

// Once a frame (from SDL_PollEvent).
void mg_input_poll(void)
{
    if (!g_ready || g_polled_frame == g_frame)
        return;
    g_polled_frame = g_frame;
    if (g_pulse_frames > 0)
        g_pulse_frames--;
    else
        g_pulse_buttons = 0;
    poll_touch();
    poll_mouse();
    poll_keyboard();
}

void mg_input_frame(void) { g_frame++; }

// SDL's own events that we replace.
int mg_input_drops(unsigned int type)
{
    if (!g_ready)
        return 0;
    return (type >= 0x300 && type <= 0x303) ||   // keys, text editing and input
           (type >= 0x400 && type <= 0x403) ||   // mouse
           (type >= 0x700 && type <= 0x702) ||   // fingers
           (type >= 0x800 && type <= 0x802);     // gestures
}

static unsigned int buttons(void)
{
    return g_touch_buttons | g_usb_buttons | (g_pulse_frames > 0 ? g_pulse_buttons : 0);
}

unsigned int mg_SDL_GetGlobalMouseState(int *x, int *y)
{
    mg_input_poll();
    if (x) *x = g_mx < 0 ? 0 : (int)g_mx;
    if (y) *y = g_my < 0 ? 0 : (int)g_my;
    return buttons();
}

unsigned int mg_SDL_GetMouseState(int *x, int *y) { return mg_SDL_GetGlobalMouseState(x, y); }

unsigned int mg_SDL_GetWindowFlags(void *window)
{
    unsigned int flags = SDL_GetWindowFlags(window);
    return g_ready ? flags | 0x200 | 0x400 : flags; // input and mouse focus
}

void mg_SDL_WarpMouseInWindow(void *window, int x, int y)
{
    (void)window;
    move_to((float)x, (float)y);
}

unsigned int mg_SDL_GetModState(void) { return sdl_mod(); }
