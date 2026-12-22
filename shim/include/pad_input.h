/* Game controls driven by a pad (the Vita's buttons, sticks and touch panels, or
 * a desktop game controller through SDL). In play every control does the game
 * action it is bound to (the CONTROLS page, settings bind_*), which presses the
 * key or mouse button the game's PC binding of that action has; in the menus the
 * controls keep the console convention (cross accept, circle back) whatever the
 * binding (shim/src/pad_input.c). */
#ifndef PAD_INPUT_H
#define PAD_INPUT_H

#include <stdint.h>

/* The physical controls. The first sixteen keep their numbers (scripted input
 * "pad+N" uses them). */
typedef enum PadControl {
    PAD_CROSS,
    PAD_CIRCLE,
    PAD_SQUARE,
    PAD_TRIANGLE,
    PAD_L,
    PAD_R,
    PAD_SELECT,
    PAD_START,
    PAD_DPAD_UP,
    PAD_DPAD_DOWN,
    PAD_DPAD_LEFT,
    PAD_DPAD_RIGHT,
    PAD_LSTICK_UP,       /* the move stick's directions (the right stick when */
    PAD_LSTICK_DOWN,     /* the sticks are swapped): movement, not rebindable */
    PAD_LSTICK_LEFT,
    PAD_LSTICK_RIGHT,
    /* Vita touch zones: the rear panel's quarters, the front panel's top corners. */
    PAD_REAR_UL,
    PAD_REAR_UR,
    PAD_REAR_LL,
    PAD_REAR_LR,
    PAD_FRONT_TL,
    PAD_FRONT_TR,
    /* Desktop controllers only (the Vita has no such buttons). */
    PAD_LB,
    PAD_RB,
    PAD_L3,
    PAD_R3,
    PAD_CONTROL_COUNT
} PadControl;

/* The game actions a control can be bound to (in play). Each has the game's PC
 * input (a key, a mouse button or the wheel) and its name: an id of the game's
 * own string table (strings.tbl, translated in every language it ships), or 0
 * when the port's text is used. */
#define PAD_ACTIONS(X)                                \
    X(FIRE, "fire", 331)                              \
    X(ALT_FIRE, "alt_fire", 332)                      \
    X(DODGE, "dodge", 275)                            \
    X(CROUCH, "crouch", 283)                          \
    X(GRAB, "grab", 649)                              \
    X(QUICK_KILL, "quick_kill", 276)                  \
    X(RELOAD, "reload", 333)                          \
    X(PISTOL, "pistol", 336)                          \
    X(RIFLE, "rifle", 337)                            \
    X(NEXT_WEAPON, "next_weapon", 334)                \
    X(RELEASE, "release", 339)                        \
    X(PICKUP, "pickup", 648)                          \
    X(FINE_AIM, "fine_aim", 282)                      \
    X(SLAUGHTER, "slaughter", 277)                    \
    X(CONTINUE, "continue", 190)                      \
    X(MENU, "menu", 0)

typedef enum PadAction {
#define PAD_ACTION_ENUM(id, key, str) PAD_ACTION_##id,
    PAD_ACTIONS(PAD_ACTION_ENUM)
#undef PAD_ACTION_ENUM
    PAD_ACTION_COUNT
} PadAction;

/* A binding: 0 none, else (control + 1) | modifier << 8, the modifier being
 * 0 none or one of PAD_MODIFIERS + 1 (held with the control: a combination). */
#define PAD_BIND(control, mod) ((int)(control) + 1 + ((int)(mod) << 8))
#define PAD_BIND_CONTROL(b) (((b) & 0xFF) - 1)
#define PAD_BIND_MOD(b) ((b) >> 8)
enum { PAD_MOD_NONE, PAD_MOD_L, PAD_MOD_R, PAD_MOD_SELECT, PAD_MOD_COUNT };

/* The ready layouts (settings control_preset). */
enum { PAD_PRESET_DEFAULT, PAD_PRESET_CLASSIC, PAD_PRESET_SOUTHPAW, PAD_PRESET_CUSTOM, PAD_PRESET_COUNT };

/* A control going down or up. A release lets go of what the press sent, even
 * if the game moved between play and the menus in between. */
void pad_control(PadControl control, int down);
/* Press or release a key directly; counted together with the controls' keys,
 * so two controls holding the same key release it only when both let go. */
void pad_key(uint8_t dik, int down);
/* Press or release mouse button b (0 left, 1 right, 2 middle), counted the same way. */
void pad_mouse_button(int b, int down);
/* 1 while the game is being played (the gameplay HUD window is up), 0 in the
 * menus, cutscenes, videos and loading screens. */
int pad_in_gameplay(void);
/* 1 while a key or a button is being captured (the game's controls screen, or
 * the CONTROLS page waiting for the button of an action). */
int pad_capturing_key(void);
/* Once per input poll (follows the controls screen). */
void pad_tick(void);
/* The game's own menu cursor (screen coordinates): 1 and its position in the
 * menus, 0 in play. */
int pad_menu_cursor(int32_t *x, int32_t *y);

/* The sticks, -100..100 each (x right, y down), once per poll with the time
 * since the last one: dead zones, swap (southpaw), the move stick's four
 * directions as controls, the look stick as mouse motion (aim in play with
 * the sensitivity and inversion settings, a slow cursor in the menus). The
 * platform moves the mouse by *mx, *my (counts). */
void pad_sticks(int lx, int ly, int rx, int ry, float dt, int32_t *mx, int32_t *my);

/* The motion sensors' angular velocity in rad/s (yaw: turning the console to
 * the right is positive; pitch: the top tilting up is positive), once per poll,
 * from the Vita's sceMotion; "gyro=YAW/PITCH" in the QA input script adds a
 * scripted one on any platform. pad_sticks adds the turn to the look (setting
 * gyro_aim: off, while the game's fine aim is on, always), recentred each time
 * the fine aim starts. */
void pad_gyro(float yaw, float pitch);
void pad_gyro_script(float yaw, float pitch);

/* ---- bindings (the CONTROLS page) ---- */
int pad_action_count(void);
const char *pad_action_key(int action);       /* "fire": the settings key is bind_fire */
int pad_action_string(int action);            /* game string id, 0 = the port's text */
const char *pad_action_english(int action);   /* the port's English name */
/* The binding choices (every control, alone and with each modifier) for the
 * settings table; their names ("CROSS", "L+CROSS") are what punisher.toml holds. */
int pad_bind_choices(const int **values, const char *const **names);
int pad_preset_binding(int preset, int action);
/* Apply a preset: its bindings, and the sticks swapped for southpaw. */
void pad_apply_preset(int preset);
/* Bind an action to b; the action that had b takes the old binding of this one
 * (a swap, so no control is left doing two things). Marks the layout custom. */
void pad_bind(int action, int b);
/* Controls that exist here (the Vita has no LB/RB/L3/R3; the desktop no touch). */
int pad_control_exists(PadControl c);
/* Capture: the next control pressed (or modifier + control) is handed to the
 * CONTROLS page instead of the game; 0 while nothing came yet, -1 cancelled. */
/* The menus show controller buttons (always on the Vita; on the desktop when
 * the controller was used after the keyboard or mouse, pad_note_keyboard). */
int pad_show_buttons(void);
void pad_note_keyboard(void);

void pad_capture_start(void);
void pad_capture_stop(void);
int pad_capture_take(int *binding);
/* Short name of a control or binding ("L+CROSS"), English, for logs and files. */
const char *pad_binding_name(int b);

/* Analog axes of a desktop controller, -100..100 (triggers 0..100). Scripted
 * input (PUN_INPUT "axisN=V") sets them as a controller would; the desktop
 * platform combines them with a real controller's. */
typedef enum PadAxis {
    PAD_AXIS_LX,
    PAD_AXIS_LY,
    PAD_AXIS_RX,
    PAD_AXIS_RY,
    PAD_AXIS_LT,
    PAD_AXIS_RT,
    PAD_AXIS_COUNT
} PadAxis;
void pad_axis_set(PadAxis axis, int value);
int pad_axis_scripted(PadAxis axis);

#endif
