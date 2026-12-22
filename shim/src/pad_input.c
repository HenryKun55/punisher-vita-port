/* Pad controls (see pad_input.h).
 *
 * In play a control does the action it is bound to (settings bind_<action>, set
 * on the CONTROLS page), and an action presses what the game's PC binding of it
 * is (readme.txt "Default Controls"; the game reads its keys from window
 * messages, its mouse through DirectInput): a key, a mouse button or a wheel
 * step. A binding may be a combination: a modifier (L, R or SELECT) held with
 * another control does the combination's action instead of that control's own
 * (the modifier still does its own when pressed).
 *
 * The default layout on the Vita:
 *   left stick  move (W A S D)           right stick  aim / look (mouse)
 *   R  fire (left button)                L  alt fire, throw (right button)
 *   cross  dodge (Space)                 circle  crouch (C)
 *   square  grab, use (E)                triangle  quick kill (Q)
 *   left  pistol (1)   up  rifle (2)     right  release held (N)
 *   down  reload (R)                     SELECT  continue (Enter: tutorial prompts)
 *   START  in-game menu (Esc)
 *   rear panel: upper left slaughter mode (Tab), upper right fine aim (F),
 *               lower left pick up weapon (G), lower right next weapon (wheel)
 * On a desktop controller the same, with LB slaughter mode, RB next weapon,
 * L3 pick up weapon, R3 fine aim.
 *
 * In the menus (the game's keyboard navigation) the controls keep the console
 * convention whatever the bindings: D-pad and move stick the arrow keys, cross
 * Enter (accept), circle and START Esc (back), R the left mouse button (the
 * look stick moves the game's cursor). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pad_input.h"
#include "menu_text.h"
#include "platform.h"
#include "runtime.h"
#include "settings.h"
#include "shim.h"

enum { OUT_NONE, OUT_KEY, OUT_MOUSE, OUT_WHEEL };

typedef struct Output {
    uint8_t kind;
    uint8_t code;            /* DIK code, mouse button, or wheel direction (0 up, 1 down) */
} Output;

#define KEY(k) { OUT_KEY, (k) }
#define MOUSE(b) { OUT_MOUSE, (b) }
#define WHEEL(d) { OUT_WHEEL, (d) }

#define DIK_ESCAPE 0x01
#define DIK_1 0x02
#define DIK_2 0x03
#define DIK_TAB 0x0F
#define DIK_Q 0x10
#define DIK_E 0x12
#define DIK_R 0x13
#define DIK_W 0x11
#define DIK_RETURN 0x1C
#define DIK_A 0x1E
#define DIK_S 0x1F
#define DIK_D 0x20
#define DIK_F 0x21
#define DIK_G 0x22
#define DIK_C 0x2E
#define DIK_N 0x31
#define DIK_SPACE 0x39
#define DIK_UP 0xC8
#define DIK_LEFT 0xCB
#define DIK_RIGHT 0xCD
#define DIK_DOWN 0xD0

/* What each action presses (the game's default PC controls). */
static const Output action_out[PAD_ACTION_COUNT] = {
    [PAD_ACTION_FIRE] = MOUSE(0),
    [PAD_ACTION_ALT_FIRE] = MOUSE(1),
    [PAD_ACTION_DODGE] = KEY(DIK_SPACE),
    [PAD_ACTION_CROUCH] = KEY(DIK_C),
    [PAD_ACTION_GRAB] = KEY(DIK_E),
    [PAD_ACTION_QUICK_KILL] = KEY(DIK_Q),
    [PAD_ACTION_RELOAD] = KEY(DIK_R),
    [PAD_ACTION_PISTOL] = KEY(DIK_1),
    [PAD_ACTION_RIFLE] = KEY(DIK_2),
    [PAD_ACTION_NEXT_WEAPON] = WHEEL(0),
    [PAD_ACTION_RELEASE] = KEY(DIK_N),
    [PAD_ACTION_PICKUP] = KEY(DIK_G),
    [PAD_ACTION_FINE_AIM] = KEY(DIK_F),
    [PAD_ACTION_SLAUGHTER] = KEY(DIK_TAB),
    [PAD_ACTION_CONTINUE] = KEY(DIK_RETURN),
    [PAD_ACTION_MENU] = KEY(DIK_ESCAPE),
};

/* Movement: the move stick's directions, whatever the layout. */
static const Output move_out[4] = { KEY(DIK_W), KEY(DIK_S), KEY(DIK_A), KEY(DIK_D) };

static const Output menu_out[PAD_CONTROL_COUNT] = {
    [PAD_CROSS] = KEY(DIK_RETURN),
    [PAD_CIRCLE] = KEY(DIK_ESCAPE),
    [PAD_R] = MOUSE(0),
    [PAD_START] = KEY(DIK_ESCAPE),
    [PAD_DPAD_UP] = KEY(DIK_UP),
    [PAD_DPAD_DOWN] = KEY(DIK_DOWN),
    [PAD_DPAD_LEFT] = KEY(DIK_LEFT),
    [PAD_DPAD_RIGHT] = KEY(DIK_RIGHT),
    [PAD_LSTICK_UP] = KEY(DIK_UP),
    [PAD_LSTICK_DOWN] = KEY(DIK_DOWN),
    [PAD_LSTICK_LEFT] = KEY(DIK_LEFT),
    [PAD_LSTICK_RIGHT] = KEY(DIK_RIGHT),
};

/* ---- actions, controls, presets ------------------------------------------ */

static const char *const action_keys[PAD_ACTION_COUNT] = {
#define PAD_ACTION_KEY(id, key, str) key,
    PAD_ACTIONS(PAD_ACTION_KEY)
#undef PAD_ACTION_KEY
};
static const int action_strings[PAD_ACTION_COUNT] = {
#define PAD_ACTION_STR(id, key, str) str,
    PAD_ACTIONS(PAD_ACTION_STR)
#undef PAD_ACTION_STR
};
static const char *const action_english[PAD_ACTION_COUNT] = {
    "Fire", "Alt Fire", "Dodge", "Crouch", "Grab / Use", "Quick Kill", "Reload", "Use Pistol", "Use Rifle",
    "Next Weapon", "Release Held", "Pickup Weapon", "Fine Aim", "Slaughter Mode", "Continue", "Pause menu",
};

int pad_action_count(void) { return PAD_ACTION_COUNT; }
const char *pad_action_key(int a) { return a >= 0 && a < PAD_ACTION_COUNT ? action_keys[a] : ""; }
int pad_action_string(int a) { return a >= 0 && a < PAD_ACTION_COUNT ? action_strings[a] : 0; }
const char *pad_action_english(int a) { return a >= 0 && a < PAD_ACTION_COUNT ? action_english[a] : ""; }

static const char *const control_names[PAD_CONTROL_COUNT] = {
    "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT",
    "MOVE_UP", "MOVE_DOWN", "MOVE_LEFT", "MOVE_RIGHT", "REAR_UL", "REAR_UR", "REAR_LL", "REAR_LR",
    "FRONT_TL", "FRONT_TR", "LB", "RB", "L3", "R3",
};
static const PadControl mod_control[PAD_MOD_COUNT] = { PAD_CONTROL_COUNT, PAD_L, PAD_R, PAD_SELECT };

int pad_control_exists(PadControl c)
{
    if ((unsigned)c >= PAD_CONTROL_COUNT || (c >= PAD_LSTICK_UP && c <= PAD_LSTICK_RIGHT))
        return 0;
#if defined(__vita__)
    return c < PAD_LB;
#else
    return c < PAD_REAR_UL || c >= PAD_LB;
#endif
}

static int is_modifier(PadControl c) { return c == PAD_L || c == PAD_R || c == PAD_SELECT; }

static int mod_of(PadControl c)
{
    for (int m = 1; m < PAD_MOD_COUNT; m++)
        if (mod_control[m] == c)
            return m;
    return PAD_MOD_NONE;
}

/* Every binding: none, each control alone, each control with each modifier. */
#define MAX_BIND_CHOICES (1 + PAD_CONTROL_COUNT * PAD_MOD_COUNT)
static int bind_values[MAX_BIND_CHOICES];
static const char *bind_names[MAX_BIND_CHOICES];
static char bind_name_buf[MAX_BIND_CHOICES][24];
static int n_bind_choices;

static void build_choices(void)
{
    if (n_bind_choices)
        return;
    bind_values[0] = 0;
    bind_names[0] = "NONE";
    n_bind_choices = 1;
    for (int m = 0; m < PAD_MOD_COUNT; m++)
        for (int c = 0; c < PAD_CONTROL_COUNT; c++) {
            if (c >= PAD_LSTICK_UP && c <= PAD_LSTICK_RIGHT)
                continue;
            if (m && (c == (int)mod_control[m] || is_modifier((PadControl)c)))
                continue;
            char *b = bind_name_buf[n_bind_choices];
            if (m)
                snprintf(b, sizeof(bind_name_buf[0]), "%s+%s", control_names[mod_control[m]], control_names[c]);
            else
                snprintf(b, sizeof(bind_name_buf[0]), "%s", control_names[c]);
            bind_values[n_bind_choices] = PAD_BIND(c, m);
            bind_names[n_bind_choices] = b;
            n_bind_choices++;
        }
}

int pad_bind_choices(const int **values, const char *const **names)
{
    build_choices();
    *values = bind_values;
    *names = bind_names;
    return n_bind_choices;
}

const char *pad_binding_name(int b)
{
    build_choices();
    for (int i = 0; i < n_bind_choices; i++)
        if (bind_values[i] == b)
            return bind_names[i];
    return "?";
}

#define B(c) PAD_BIND(c, PAD_MOD_NONE)
#define BL(c) PAD_BIND(c, PAD_MOD_L)
#define BR(c) PAD_BIND(c, PAD_MOD_R)

/* The presets. Default: the port's layout (above). Classic: an idea of how a
 * console shooter of 2005 played it: the face buttons for the hands (cross
 * grab / use, square reload, triangle quick kill, circle dodge), L to aim
 * finely and R to fire, the throw on the D-pad's down, the weapons on the
 * D-pad, slaughter mode and crouch as L combinations. Southpaw: the default with
 * the sticks and the shoulder buttons swapped. */
static const int preset_vita[3][PAD_ACTION_COUNT] = {
    [PAD_PRESET_DEFAULT] = {
        [PAD_ACTION_FIRE] = B(PAD_R), [PAD_ACTION_ALT_FIRE] = B(PAD_L), [PAD_ACTION_DODGE] = B(PAD_CROSS),
        [PAD_ACTION_CROUCH] = B(PAD_CIRCLE), [PAD_ACTION_GRAB] = B(PAD_SQUARE),
        [PAD_ACTION_QUICK_KILL] = B(PAD_TRIANGLE), [PAD_ACTION_RELOAD] = B(PAD_DPAD_DOWN),
        [PAD_ACTION_PISTOL] = B(PAD_DPAD_LEFT), [PAD_ACTION_RIFLE] = B(PAD_DPAD_UP),
        [PAD_ACTION_NEXT_WEAPON] = B(PAD_REAR_LR), [PAD_ACTION_RELEASE] = B(PAD_DPAD_RIGHT),
        [PAD_ACTION_PICKUP] = B(PAD_REAR_LL), [PAD_ACTION_FINE_AIM] = B(PAD_REAR_UR),
        [PAD_ACTION_SLAUGHTER] = B(PAD_REAR_UL), [PAD_ACTION_CONTINUE] = B(PAD_SELECT),
        [PAD_ACTION_MENU] = B(PAD_START),
    },
    [PAD_PRESET_CLASSIC] = {
        [PAD_ACTION_FIRE] = B(PAD_R), [PAD_ACTION_ALT_FIRE] = B(PAD_DPAD_DOWN), [PAD_ACTION_DODGE] = B(PAD_CIRCLE),
        [PAD_ACTION_CROUCH] = BL(PAD_CIRCLE), [PAD_ACTION_GRAB] = B(PAD_CROSS),
        [PAD_ACTION_QUICK_KILL] = B(PAD_TRIANGLE), [PAD_ACTION_RELOAD] = B(PAD_SQUARE),
        [PAD_ACTION_PISTOL] = B(PAD_DPAD_LEFT), [PAD_ACTION_RIFLE] = B(PAD_DPAD_RIGHT),
        [PAD_ACTION_NEXT_WEAPON] = B(PAD_DPAD_UP), [PAD_ACTION_RELEASE] = BL(PAD_CROSS),
        [PAD_ACTION_PICKUP] = BL(PAD_SQUARE), [PAD_ACTION_FINE_AIM] = B(PAD_L),
        [PAD_ACTION_SLAUGHTER] = BL(PAD_TRIANGLE), [PAD_ACTION_CONTINUE] = B(PAD_SELECT),
        [PAD_ACTION_MENU] = B(PAD_START),
    },
    [PAD_PRESET_SOUTHPAW] = {
        [PAD_ACTION_FIRE] = B(PAD_L), [PAD_ACTION_ALT_FIRE] = B(PAD_R), [PAD_ACTION_DODGE] = B(PAD_CROSS),
        [PAD_ACTION_CROUCH] = B(PAD_CIRCLE), [PAD_ACTION_GRAB] = B(PAD_SQUARE),
        [PAD_ACTION_QUICK_KILL] = B(PAD_TRIANGLE), [PAD_ACTION_RELOAD] = B(PAD_DPAD_DOWN),
        [PAD_ACTION_PISTOL] = B(PAD_DPAD_LEFT), [PAD_ACTION_RIFLE] = B(PAD_DPAD_UP),
        [PAD_ACTION_NEXT_WEAPON] = B(PAD_REAR_LL), [PAD_ACTION_RELEASE] = B(PAD_DPAD_RIGHT),
        [PAD_ACTION_PICKUP] = B(PAD_REAR_LR), [PAD_ACTION_FINE_AIM] = B(PAD_REAR_UL),
        [PAD_ACTION_SLAUGHTER] = B(PAD_REAR_UR), [PAD_ACTION_CONTINUE] = B(PAD_SELECT),
        [PAD_ACTION_MENU] = B(PAD_START),
    },
};

/* Desktop controllers: the touch zones are the bumpers and stick clicks. */
static int desktop_control(int b)
{
    static const PadControl from[] = { PAD_REAR_UL, PAD_REAR_UR, PAD_REAR_LL, PAD_REAR_LR };
    static const PadControl to[] = { PAD_LB, PAD_R3, PAD_L3, PAD_RB };
    if (!b)
        return 0;
    PadControl c = (PadControl)PAD_BIND_CONTROL(b);
    for (int i = 0; i < 4; i++)
        if (c == from[i])
            return PAD_BIND(to[i], PAD_BIND_MOD(b));
    return b;
}

int pad_preset_binding(int preset, int action)
{
    if (preset < 0 || preset > PAD_PRESET_SOUTHPAW || action < 0 || action >= PAD_ACTION_COUNT)
        preset = PAD_PRESET_DEFAULT;
    if (action < 0 || action >= PAD_ACTION_COUNT)
        return 0;
    int b = preset_vita[preset][action];
#if !defined(__vita__)
    b = desktop_control(b);
#endif
    return b;
}

void pad_apply_preset(int preset)
{
    if (preset < 0 || preset > PAD_PRESET_SOUTHPAW)
        return;
    for (int a = 0; a < PAD_ACTION_COUNT; a++) {
        char key[40];
        snprintf(key, sizeof(key), "bind_%s", action_keys[a]);
        SettingOption *o = settings_find(key);
        if (o)
            settings_set(o, pad_preset_binding(preset, a));
    }
    SettingOption *o = settings_find("swap_sticks");
    if (o)
        settings_set(o, preset == PAD_PRESET_SOUTHPAW);
    o = settings_find("control_preset");
    if (o)
        settings_set(o, preset);
    rt_log("controls: preset %d", preset);
}

void pad_bind(int action, int b)
{
    if (action < 0 || action >= PAD_ACTION_COUNT)
        return;
    char key[40];
    int old = g_settings.bind[action];
    for (int a = 0; a < PAD_ACTION_COUNT; a++)
        if (a != action && b && g_settings.bind[a] == b) {
            snprintf(key, sizeof(key), "bind_%s", action_keys[a]);
            settings_set(settings_find(key), old);
            rt_log("controls: %s takes %s (was %s)", action_keys[a], pad_binding_name(old), pad_binding_name(b));
        }
    snprintf(key, sizeof(key), "bind_%s", action_keys[action]);
    settings_set(settings_find(key), b);
    rt_log("controls: %s = %s", action_keys[action], pad_binding_name(b));
    int preset = PAD_PRESET_CUSTOM;
    for (int p = 0; p <= PAD_PRESET_SOUTHPAW; p++) {
        int same = (p == PAD_PRESET_SOUTHPAW) == (g_settings.swap_sticks != 0);
        for (int a = 0; a < PAD_ACTION_COUNT && same; a++)
            same = g_settings.bind[a] == pad_preset_binding(p, a);
        if (same) {
            preset = p;
            break;
        }
    }
    settings_set(settings_find("control_preset"), preset);
}

/* ---- output: keys and mouse buttons, reference counted -------------------- */

static uint8_t key_refs[256];
static uint8_t mouse_refs[4];

void pad_key(uint8_t dik, int down)
{
    if (!dik)
        return;
    if (down) {
        if (key_refs[dik]++ == 0u && !g_key_state[dik])
            platform_key(dik, 1);
    } else if (key_refs[dik] && --key_refs[dik] == 0u && g_key_state[dik]) {
        platform_key(dik, 0);
    }
}

void pad_mouse_button(int b, int down)
{
    if (down ? mouse_refs[b]++ != 0u : (!mouse_refs[b] || --mouse_refs[b] != 0u))
        return;
    g_mouse.buttons[b] = down ? 0x80 : 0;
    if (b < 3) {
        static const uint32_t msgs[3][2] = { { 0x0202, 0x0201 }, { 0x0205, 0x0204 }, { 0x0208, 0x0207 } };
        user32_post_message(msgs[b][down ? 1 : 0], 0, ((uint32_t)g_mouse.y << 16) | ((uint32_t)g_mouse.x & 0xFFFFu));
    }
}

static void output(Output o, int down)
{
    switch (o.kind) {
    case OUT_KEY: pad_key(o.code, down); break;
    case OUT_MOUSE: pad_mouse_button(o.code, down); break;
    case OUT_WHEEL:
        /* one notch per press (the game's DirectInput mouse reads its z) */
        if (down)
            g_mouse.dz += o.code ? -120 : 120;
        break;
    default: break;
    }
}

/* The game's mouse mode (0x535360 sets it): 0 while its menus show their cursor
 * (main menu, apartment, in-game menu), 1 when the mouse aims (play, cutscenes).
 * The menu cursor's position, in screen coordinates, is at 0xCC31B0 (x) and
 * 0xCC31AC (y); the game moves it by the DirectInput mouse's relative motion. */
#define GAME_MOUSE_AIMS 0xCC3288u
#define GAME_CURSOR_X 0xCC31B0u
#define GAME_CURSOR_Y 0xCC31ACu

int pad_in_gameplay(void)
{
    return RD8(GAME_MOUSE_AIMS) != 0u;
}

int pad_menu_cursor(int32_t *x, int32_t *y)
{
    if (pad_in_gameplay())
        return 0;
    *x = (int32_t)RD32(GAME_CURSOR_X);
    *y = (int32_t)RD32(GAME_CURSOR_Y);
    return 1;
}

/* ---- capture (the CONTROLS page waits for a button) ------------------------ */

static struct {
    int on;
    int mod;        /* a modifier held, waiting to see if a control comes with it */
    int result;     /* 0 waiting, 1 a binding, -1 cancelled */
    int binding;
} cap;
static uint8_t control_down[PAD_CONTROL_COUNT];

void pad_capture_start(void)
{
    memset(&cap, 0, sizeof(cap));
    cap.on = 1;
}

void pad_capture_stop(void) { cap.on = 0; }

int pad_capture_take(int *binding)
{
    if (!cap.on || !cap.result)
        return 0;
    int r = cap.result;
    *binding = cap.binding;
    cap.on = 0;
    return r;
}

int pad_capturing_key(void)
{
    return cap.on;
}

/* A control during capture: a modifier waits for a partner (or its own release,
 * then it is bound alone); anything else is bound, with the modifier held. */
static void capture_control(PadControl c, int down)
{
    if (cap.result || !pad_control_exists(c))
        return;
    if (down) {
        if (is_modifier(c) && !cap.mod) {
            cap.mod = mod_of(c);
            return;
        }
        cap.binding = PAD_BIND(c, cap.mod && mod_control[cap.mod] != c ? cap.mod : PAD_MOD_NONE);
        cap.result = 1;
    } else if (cap.mod && mod_control[cap.mod] == c) {
        cap.binding = PAD_BIND(c, PAD_MOD_NONE);
        cap.result = 1;
    }
}

/* ---- controls -> actions ---------------------------------------------------- */

/* The action a control does now: a combination with a held modifier first, then
 * its own binding. */
static int action_of(PadControl c)
{
    for (int m = 1; m < PAD_MOD_COUNT; m++) {
        if (!control_down[mod_control[m]] || mod_control[m] == c)
            continue;
        int want = PAD_BIND(c, m);
        for (int a = 0; a < PAD_ACTION_COUNT; a++)
            if (g_settings.bind[a] == want)
                return a;
    }
    int want = PAD_BIND(c, PAD_MOD_NONE);
    for (int a = 0; a < PAD_ACTION_COUNT; a++)
        if (g_settings.bind[a] == want)
            return a;
    return -1;
}

/* The controller was used after the keyboard and mouse: the menus show its buttons. */
static int pad_was_last;

void pad_note_keyboard(void) { pad_was_last = 0; }

int pad_show_buttons(void)
{
#if defined(__vita__)
    return 1;
#else
    static int forced = -1;   /* PUN_PAD_BUTTONS=1 (QA): as after a controller press */
    if (forced < 0) {
        const char *e = getenv("PUN_PAD_BUTTONS");
        forced = e && *e == '1';
    }
    return pad_was_last || forced;
#endif
}

void pad_control(PadControl control, int down)
{
    if (down)
        pad_was_last = 1;
    /* What each held control pressed, so its release lets go of that even if the
     * game went between play and the menus (or a modifier was let go) meanwhile. */
    static Output held[PAD_CONTROL_COUNT];
    if ((unsigned)control >= PAD_CONTROL_COUNT)
        return;
    control_down[control] = (uint8_t)(down != 0);
    Output *o = &held[control];
    if (down) {
        output(*o, 0);
        *o = (Output){ OUT_NONE, 0 };
        if (cap.on) {
            capture_control(control, 1);
            return;
        }
        if (!pad_in_gameplay()) {
            *o = menu_out[control];
        } else if (control >= PAD_LSTICK_UP && control <= PAD_LSTICK_RIGHT) {
            *o = move_out[control - PAD_LSTICK_UP];
        } else {
            int a = action_of(control);
            if (a >= 0) {
                *o = action_out[a];
                static int logged;   /* the first presses in play (QA: the bindings act) */
                if (logged < 12) {
                    logged++;
                    rt_log("controls: %s in play -> %s", pad_binding_name(PAD_BIND(control, PAD_MOD_NONE)),
                           pad_action_key(a));
                }
            }
        }
    } else if (cap.on) {
        capture_control(control, 0);
    }
    output(*o, down);
    if (!down)
        *o = (Output){ OUT_NONE, 0 };
}

void pad_tick(void)
{
    menu_text_pad_strings();
}

/* ---- sticks ------------------------------------------------------------------ */

#define STICK_PRESS 40       /* the move stick: a direction pressed past this */
/* The look stick -> mouse counts per second: in play linear past the dead zone,
 * about 900/s at full tilt times the sensitivity (the game's mouse sensitivity
 * applies on top); in the menus a slow-start curve up to 650/s. */
#define LOOK_PER_PERCENT 9.0f
#define MENU_CURSOR_MAX 650.0f

/* -100..100 with the dead zone (percent) taken out and the rest rescaled. */
static float past_deadzone(int v, int dz)
{
    int a = v < 0 ? -v : v;
    if (a <= dz)
        return 0.0f;
    float n = (float)(a - dz) / (float)(100 - dz);
    if (n > 1.0f)
        n = 1.0f;
    return v < 0 ? -n : n;
}

/* Aiming: the game's own fine aim (zoom) state. Its third-person camera
 * (f_00404CD0, each frame while that camera is on) zooms with the flags at
 * +0x2F0 of its second argument: 0x400 zoomed in (the view going to 35
 * degrees), 0x800 going back out (to 60). Patched to note that object and
 * when (then the game's code runs as it is); aiming while the camera ran in
 * the last 250 ms with 0x400 and not 0x800. The view at 0x00913294 (degrees,
 * its 3D setup 0x00515890) is only logged: other cameras (cutscenes, 90
 * degrees) changed it without any aiming. */
#define GAME_FOV 0x00913294u
#define CAM_FLAGS 0x2F0u
static uint32_t cam_obj, cam_ms;

int pun_camera_third(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)c; (void)ecx; (void)eax; (void)ret;
    cam_obj = RD32(esp + 4u);
    cam_ms = win32_tick_count();
    return 0;
}

static float fov_now;   /* for the log */
static int aiming(int playing)
{
    uint32_t v = RD32(GAME_FOV);
    memcpy(&fov_now, &v, 4);
    if (!playing || !cam_obj || win32_tick_count() - cam_ms > 250u)
        return 0;
    return (RD32(cam_obj + CAM_FLAGS) & 0xC00u) == 0x400u;
}

/* The tilt past the dead zone (0..1) -> 0..1 of the full speed. */
static float curve(float a)
{
    switch (g_settings.stick_curve) {
    case STICK_CURVE_EXPONENTIAL: return a * a * a;                 /* fine near the centre */
    case STICK_CURVE_CLASSIC: return 0.35f * a + 0.65f * a * a;     /* gentle start, then quick */
    default: return a;
    }
}

static float look_speed(float n, int sens, int invert)
{
    if (n == 0.0f)
        return 0.0f;
    if (pad_in_gameplay()) {
        float a = n < 0.0f ? -n : n, s = curve(a) * 100.0f * LOOK_PER_PERCENT * (float)sens * 0.01f;
        return (n < 0.0f) != (invert != 0) ? -s : s;
    }
    float a = n < 0.0f ? -n : n;
    float s = MENU_CURSOR_MAX * (0.25f * a + 0.75f * a * a);
    return n < 0.0f ? -s : s;
}

/* Gyro aim. The console turning at w rad/s moves the view by w x GYRO_COUNTS_PER_RAD x
 * the sensitivity (mouse counts, as the sticks: the full stick is 900 counts/s, a
 * quarter turn of the console in a second at 100 % is about 400). The sensors give a
 * speed, not a position, so "recentring" is: at each start of the fine aim what the
 * button press shook into the console and the drift collected are thrown away (the
 * first GYRO_SETTLE seconds are ignored), and a rate under GYRO_DEADBAND is noise. */
#define GYRO_COUNTS_PER_RAD 250.0f
#define GYRO_DEADBAND 0.03f
#define GYRO_SETTLE 0.12f
static float gyro_hw[2], gyro_qa[2];

void pad_gyro(float yaw, float pitch)
{
    gyro_hw[0] = yaw;
    gyro_hw[1] = pitch;
}

void pad_gyro_script(float yaw, float pitch)
{
    gyro_qa[0] = yaw;
    gyro_qa[1] = pitch;
}

/* The turn from the sensors in counts this poll (x, y), 0 when it is off. */
static void gyro_look(int aim, float dt, float *gx, float *gy)
{
    static int was_aim;
    static float settle, total_x, total_y, active;
    *gx = *gy = 0.0f;
    if (aim && !was_aim) {
        settle = GYRO_SETTLE;
        if (g_settings.gyro_mode != GYRO_OFF && active > 0.0f)
            rt_log("gyro: aim ended after %.1f s of turn: %.0f, %.0f counts", (double)active, (double)total_x,
                   (double)total_y);
        total_x = total_y = active = 0.0f;
    }
    was_aim = aim;
    const int mode = g_settings.gyro_mode;
    if (mode == GYRO_OFF || (mode == GYRO_AIMING && !aim) || !pad_in_gameplay())
        return;
    if (settle > 0.0f) {
        settle -= dt;
        return;
    }
    const float scale = GYRO_COUNTS_PER_RAD * (float)g_settings.gyro_sensitivity * 0.01f;
    float r[2] = { gyro_hw[0] + gyro_qa[0], gyro_hw[1] + gyro_qa[1] };
    for (int i = 0; i < 2; i++)
        if (r[i] > -GYRO_DEADBAND && r[i] < GYRO_DEADBAND)
            r[i] = 0.0f;
    *gx = r[0] * dt * scale * (g_settings.gyro_invert_x ? -1.0f : 1.0f);
    /* mouse y grows downwards: the top tilting up (pitch up) looks up */
    *gy = -r[1] * dt * scale * (g_settings.gyro_invert_y ? -1.0f : 1.0f);
    if (r[0] != 0.0f || r[1] != 0.0f) {
        total_x += *gx;
        total_y += *gy;
        active += dt;
    }
}

void pad_sticks(int lx, int ly, int rx, int ry, float dt, int32_t *mx, int32_t *my)
{
    static uint8_t dir_held[4];
    static float acc_x, acc_y;
    float l[2] = { past_deadzone(lx, g_settings.stick_deadzone), past_deadzone(ly, g_settings.stick_deadzone) };
    float r[2] = { past_deadzone(rx, g_settings.stick_deadzone_right),
                   past_deadzone(ry, g_settings.stick_deadzone_right) };
    const float *move = g_settings.swap_sticks ? r : l, *look = g_settings.swap_sticks ? l : r;
    /* The move stick: four controls, one per direction (pressed past 40 %, as
     * before the dead zone setting: the dead zone only moves where it starts). */
    float press = (float)STICK_PRESS / 100.0f;
    uint8_t want[4] = { move[1] < -press, move[1] > press, move[0] < -press, move[0] > press };
    for (int i = 0; i < 4; i++)
        if (want[i] != dir_held[i]) {
            dir_held[i] = want[i];
            pad_control((PadControl)(PAD_LSTICK_UP + i), want[i]);
        }
    const int aim = aiming(pad_in_gameplay());
    const int sx = aim ? g_settings.aim_sensitivity_x : g_settings.stick_sensitivity;
    const int sy = aim ? g_settings.aim_sensitivity_y : g_settings.stick_sensitivity_y;
    static int was_aiming = -1;
    static float turned, spent;   /* QA: the counts turned in x while in that state */
    if (aim != was_aiming && pad_in_gameplay()) {
        if (was_aiming >= 0 && spent > 0.0f)
            rt_log("controls: look %s for %.1f s: %.0f counts/s in x", was_aiming ? "aiming" : "free", (double)spent,
                   (double)(turned / spent));
        was_aiming = aim;
        turned = spent = 0.0f;
        rt_log("controls: look %s, sensitivity x %d%% y %d%% (view %.1f degrees)", aim ? "aiming" : "free", sx, sy,
               (double)fov_now);
    }
    const float vx = look_speed(look[0], sx, g_settings.invert_stick_x);
    if (vx != 0.0f && pad_in_gameplay()) {
        turned += (vx < 0.0f ? -vx : vx) * dt;
        spent += dt;
    }
    acc_x += vx * dt;
    acc_y += look_speed(look[1], sy, g_settings.invert_stick_y) * dt;
    float gx, gy;
    gyro_look(aim, dt, &gx, &gy);
    acc_x += gx;
    acc_y += gy;
    *mx = (int32_t)acc_x;
    *my = (int32_t)acc_y;
    acc_x -= (float)*mx;
    acc_y -= (float)*my;
}

/* ---- scripted axes ------------------------------------------------------------ */

static int axis_script[PAD_AXIS_COUNT];

void pad_axis_set(PadAxis axis, int value)
{
    if ((unsigned)axis < PAD_AXIS_COUNT)
        axis_script[axis] = value < -100 ? -100 : value > 100 ? 100 : value;
}

int pad_axis_scripted(PadAxis axis)
{
    return (unsigned)axis < PAD_AXIS_COUNT ? axis_script[axis] : 0;
}
