/* The port's settings: one table of options, read from punisher.toml at start,
 * written when one changes (the F10 overlay), and what the game reads from its
 * registry key (HKCU\Software\THQ\The Punisher) comes from here. */
#ifndef PUN_SETTINGS_H
#define PUN_SETTINGS_H

#include <stdint.h>

enum { DISPLAY_WINDOWED, DISPLAY_BORDERLESS, DISPLAY_FULLSCREEN };
enum { HUD_LAYOUT_43, HUD_LAYOUT_EDGES };
enum { MENUS_43, MENUS_FULL };
enum { SUBTITLES_43, SUBTITLES_WIDE };

typedef struct Settings {
    /* display */
    int display_mode;     /* DISPLAY_* */
    int width, height;    /* output resolution; 0 = the desktop's (borderless/fullscreen) or the window's */
    int game_res;         /* the game's own resolution, one of its four layouts: 0 640x480 .. 3 1280x960 */
    int render_scale;     /* % of the output resolution the game renders at (50-200) */
    int widescreen;       /* render at the output's aspect (hor+), else 4:3 with bars */
    int fov;              /* % of the game's field of view (75-150), hor+ applied first */
    int hud_layout;       /* HUD_LAYOUT_*: widescreen HUD at the wide screen's edges or in the 4:3 middle */
    int menus;            /* MENUS_*: widescreen menus over the whole width or in the 4:3 middle */
    int subtitles;        /* SUBTITLES_*: widescreen subtitles and messages at the wide screen's sides or in the 4:3 middle */
    int hud_margin;       /* % of the screen's width kept clear at the sides by the HUD at the edges (0-15) */
    int wide_cull;        /* the game culls at the widened view (wide_cull.c), else at its own 4:3 one */
    int vsync;
    int fps_cap;          /* 0 = the game's own limiter (120 fps), else frames per second (1000 = unlocked) */
    int show_fps;
    /* graphics */
    int msaa;             /* 0, 2, 4, 8 */
    int post_aa;          /* 0 off, 1 FXAA, 2 SMAA */
    int aniso;            /* 1 (off), 2, 4, 8, 16 */
    int ao;               /* 0 off, 1 SSAO */
    int ao_strength;      /* % */
    int lowres_textures;  /* the game's own "Lowres Textures" registry switch */
    int sharpen;          /* % of a contrast-adaptive sharpen after SMAA (0 = off) */
    /* textures */
    int texture_replace;
    int texture_dump;
    /* general */
    int skip_intro;
    int execution_colour; /* 1: quick kills and interrogations in colour (the game's black and white filter off) */
    int language;         /* strings.tbl column: 0 English, 2 French, 3 Spanish, 4 Italian; 5 pt-BR (lang.h) */
    int pause_on_focus_loss;
    int gore;             /* 0 the game's own gore, 1 the Gore Patch (mods.c) */
    int mods;             /* the folders of mods/ replace game files (mods.c) */
    /* controller (pad_input.c) */
    int stick_sensitivity; /* % of the look stick's horizontal speed */
    int stick_sensitivity_y; /* % of its vertical speed */
    int aim_sensitivity_x; /* the same while aiming (fine aim, a zoomed view) */
    int aim_sensitivity_y;
    int stick_curve;       /* STICK_CURVE_*: the look stick's response */
    int gyro_mode;         /* Vita: GYRO_*: the motion sensors' fine aim (pad_input.c) */
    int gyro_sensitivity;  /* % of the base speed (GYRO_COUNTS_PER_RAD) */
    int gyro_invert_x;     /* turning the console to the right turns the view left */
    int gyro_invert_y;     /* tilting the top of the console up looks down */
    int stick_deadzone;    /* % of the move stick's travel ignored */
    int stick_deadzone_right; /* % of the look stick's travel ignored */
    int invert_stick_x;    /* look stick right turns left (in play) */
    int invert_stick_y;    /* look stick up looks down (in play) */
    int swap_sticks;       /* southpaw: move on the right stick, look on the left */
    int control_preset;    /* PAD_PRESET_*: the buttons' layout, PAD_PRESET_CUSTOM once one is rebound */
    int front_touch;       /* Vita: the front panel (look by dragging, its corner buttons) */
    int rear_touch;        /* Vita: the rear panel's four buttons */
    int bind[32];          /* per pad action (PAD_ACTION_*): the control (and modifier) that does it */
    /* audio */
    int master_volume;    /* % of everything */
    int movie_volume;     /* % of the movies' sound */
    int audio_device;     /* 0 the system's default, else the SDL output device index + 1 */
    int brightness_boost; /* % added to the game's gamma ramp (0 = the game's) */
} Settings;

extern Settings g_settings;

/* Bumped on every change: the renderer and the window re-read what they need. */
extern volatile uint32_t g_settings_serial;

void settings_load(void);
void settings_save(void);
const char *settings_path(void);

/* The option table, shared by the file and the overlay. */
typedef struct SettingOption {
    const char *key;       /* file key */
    const char *section;   /* overlay tab */
    const char *label;
    const char *help;
    int *value;
    int min, max, step;    /* step 0 = choices below */
    const int *choices;    /* values (with names), NULL for a slider / switch */
    const char *const *names;
    int nchoices;
    int restart;           /* takes effect at the next start */
    int def;
    int platforms;         /* SET_DESKTOP / SET_VITA where the option exists; 0 = everywhere */
    int pending;           /* restart options: the value chosen, used at the next start
                            * (*value keeps the one the game started with) */
} SettingOption;

enum { SET_DESKTOP = 1, SET_VITA = 2 };
enum { GYRO_OFF, GYRO_AIMING, GYRO_ALWAYS };
enum { STICK_CURVE_LINEAR, STICK_CURVE_EXPONENTIAL, STICK_CURVE_CLASSIC };

int settings_count(void);
SettingOption *settings_option(int i);
SettingOption *settings_find(const char *key);
/* Set an option (clamped / snapped to its choices) and save. A live option takes
 * the value at once (the serial is bumped); a restart option only records it
 * (o->pending, written to the file): what it drives (render targets, MSAA, the
 * resolution, texture loading, threads...) is made once at start and never
 * re-made while the game runs. */
void settings_set(SettingOption *o, int v);
/* The value shown and saved: the chosen one (pending for restart options). */
int settings_value(const SettingOption *o);
/* 1 when a restart option was changed and waits for the next start. */
int settings_waits_restart(const SettingOption *o);
int settings_restart_needed(void);
/* 1 when the option exists on this platform (the menu pages and the overlay
 * show only those). */
int settings_shown(const SettingOption *o);

/* The game's resolution (registry), decided once at start: the game reads it
 * once, and only its four layouts of gui.tbl / hud.tbl exist (any other size
 * makes it loop forever looking for "#WxH"). */
void settings_game_resolution(int *w, int *h);
/* The output resolution in pixels (desktop for borderless/fullscreen, else the
 * window's size or the setting). Set by the platform layer. */
void settings_set_desktop(int w, int h);
/* The game's frame limiter from fps_cap (main thread, every pump). */
void settings_apply_frame_limit(void);
void settings_output(int *w, int *h);
/* The output devices' names for the audio_device choices (dsound.c, at open). */
void settings_set_audio_devices(const char *const *names, int n);

#endif
