/* The port's settings file (punisher.toml): flat "key = value" lines (TOML
 * integers, booleans and strings), one table of options shared with the F10
 * overlay. Unknown keys are kept out; a missing file means the defaults. */
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__vita__)
#include <psp2/apputil.h>
#include <psp2/system_param.h>
#endif

#include "lang.h"
#include "runtime.h"
#include "pad_input.h"
#include "settings.h"

Settings g_settings;
volatile uint32_t g_settings_serial = 1;

static const int msaa_values[] = { 0, 2, 4, 8 };
static const char *const msaa_names[] = { "Off", "2x", "4x", "8x" };
static const int post_aa_values[] = { 0, 1, 2, 3 };
static const char *const post_aa_names[] = { "Off", "FXAA", "SMAA", "TAA (exp.)" };
static const int aniso_values[] = { 1, 2, 4, 8, 16 };
static const char *const aniso_names[] = { "Off", "2x", "4x", "8x", "16x" };
static const int display_values[] = { DISPLAY_WINDOWED, DISPLAY_BORDERLESS, DISPLAY_FULLSCREEN };
static const char *const display_names[] = { "Windowed", "Borderless", "Fullscreen" };
static const int hud_layout_values[] = { HUD_LAYOUT_EDGES, HUD_LAYOUT_43 };
static const char *const hud_layout_names[] = { "Screen corners", "4:3 middle" };
static const int menus_values[] = { MENUS_FULL, MENUS_43 };
static const char *const menus_names[] = { "Full screen", "4:3 middle" };
static const int subtitles_values[] = { SUBTITLES_WIDE, SUBTITLES_43 };
static const char *const subtitles_names[] = { "Wide", "4:3 middle" };
static const int ao_values[] = { 0, 1 };
static const char *const ao_names[] = { "Off", "SSAO" };
static const int fps_values[] = { 0, 30, 60, 144, 165, 240, 1000 };
static const char *const fps_names[] = { "Game (120)", "30", "60", "144", "165", "240", "Unlocked" };
static const int game_res_values[] = { 0, 1, 2, 3 };
static const char *const game_res_names[] = { "640x480", "800x600", "1024x768", "1280x960" };
static const int game_res_w[] = { 640, 800, 1024, 1280 }, game_res_h[] = { 480, 600, 768, 960 };
static const int language_values[] = { 0, 2, 3, 4, 5 };
static const char *const language_names[] = { "English", "Francais", "Espanol", "Italiano", "Portugues (BR)" };
#define MAX_AUDIO_DEVICES 8
static const int audio_device_values[MAX_AUDIO_DEVICES + 1] = { 0, 1, 2, 3, 4, 5, 6, 7, 8 };
static const char *audio_device_names[MAX_AUDIO_DEVICES + 1] = { "Default", "Device 1", "Device 2", "Device 3",
                                                                  "Device 4", "Device 5", "Device 6", "Device 7",
                                                                  "Device 8" };
static const int gore_values[] = { 0, 1 };
static const char *const gore_names[] = { "Original", "Gore patch" };
static const int exec_filter_values[] = { 0, 1 };
static const char *const exec_filter_names[] = { "Black & white", "Colour" };
static const int onoff_values[] = { 0, 1 };
static const char *const onoff_names[] = { "Off", "On" };

#define CHOICES(v, n) v, n, (int)(sizeof(v) / sizeof(v[0]))
#define SWITCH CHOICES(onoff_values, onoff_names)
#define SLIDER NULL, NULL, 0
/* the last fields: restart, default, platforms */
#define LIVE 0
#define RESTART 1
/* the platforms, then pending (set by settings_settle) */
#define DESKTOP SET_DESKTOP, 0
#define VITA SET_VITA, 0
#define ALL 0, 0

static const int preset_values[] = { PAD_PRESET_DEFAULT, PAD_PRESET_CLASSIC, PAD_PRESET_SOUTHPAW, PAD_PRESET_CUSTOM };
static const char *const preset_names[] = { "Default", "Classic", "Southpaw", "Custom" };

/* Restart: everything that touches what the renderer makes once (render targets
 * and their size, MSAA, the post-processing passes and their buffers, the
 * output resolution and window), texture loading, the audio device, the
 * language of the string table, threads. Changing one records it for the next
 * start (settings_set); the menu offers to restart. Live: what is read every
 * frame and allocates nothing (volumes, field of view, frame limit, the pad). */
/* Off on the Vita, where it is not offered: every texture would be hashed for
 * the lookup at load time. */
#if defined(__vita__)
#define TEXTURE_REPLACE_DEFAULT 0
#else
#define TEXTURE_REPLACE_DEFAULT 1
#endif

static const int curve_values[] = { STICK_CURVE_LINEAR, STICK_CURVE_EXPONENTIAL, STICK_CURVE_CLASSIC };
static const char *const curve_names[] = { "Linear", "Exponential", "Classic" };

static const int gyro_values[] = { GYRO_OFF, GYRO_AIMING, GYRO_ALWAYS };
static const char *const gyro_names[] = { "Off", "While aiming", "Always" };

static SettingOption options[] = {
    { "display_mode", "Display", "Display mode", "Windowed, borderless (desktop resolution) or fullscreen.",
      &g_settings.display_mode, 0, 2, 0, CHOICES(display_values, display_names), RESTART, DISPLAY_WINDOWED, DESKTOP },
    { "width", "Display", "Width", "Output width in pixels; 0 = automatic (desktop or window).",
      &g_settings.width, 0, 7680, 0, SLIDER, RESTART, 0, DESKTOP },
    { "height", "Display", "Height", "Output height in pixels; 0 = automatic.",
      &g_settings.height, 0, 4320, 0, SLIDER, RESTART, 0, DESKTOP },
    { "game_resolution", "Display", "Game resolution", "The game's own resolution and HUD/menu layout (one of its four).",
      &g_settings.game_res, 0, 3, 0, CHOICES(game_res_values, game_res_names), RESTART, 0, DESKTOP },
    { "render_scale", "Display", "Render resolution %", "The 3D scene and its effects render at this % of the output resolution (100 = native, 200 = 2x2 supersampling).",
      &g_settings.render_scale, 50, 200, 10, SLIDER, RESTART, 100, ALL },
    { "widescreen", "Display", "Widescreen", "The 3D at the window's aspect ratio (hor+: more to the sides), the menus kept 4:3 in the middle; off = 4:3 with bars.",
      &g_settings.widescreen, 0, 1, 0, SWITCH, RESTART, 1, ALL },
    { "fov", "Display", "Field of view %", "The game's field of view in the 3D view, on top of the widescreen widening (100 = the game's).",
      &g_settings.fov, 75, 150, 5, SLIDER, LIVE, 100, ALL },
    { "hud", "Display", "HUD", "With widescreen: the HUD (health, score, tips) at the corners of the wide screen, or in its 4:3 middle as the game drew it.",
      &g_settings.hud_layout, 0, 1, 0, CHOICES(hud_layout_values, hud_layout_names), LIVE, HUD_LAYOUT_EDGES, ALL },
    { "hud_margin", "Display", "HUD margin %", "Room kept clear between the HUD and the sides of the wide screen (TV safe area), in % of its width.",
      &g_settings.hud_margin, 0, 15, 1, SLIDER, LIVE, 2, ALL },
    { "menus", "Display", "Menus", "With widescreen: the menus' backgrounds over the whole width (their art blurred and dimmed at the sides, nothing stretched, movies with black sides) and their titles and hints at its edges, or the menus in the 4:3 middle as the game drew them.",
      &g_settings.menus, 0, 1, 0, CHOICES(menus_values, menus_names), LIVE, MENUS_FULL, ALL },
    { "subtitles", "Display", "Subtitles", "With widescreen: the subtitles, tips and messages on the wide screen's sides (as the HUD margin says), or in the 4:3 middle.",
      &g_settings.subtitles, 0, 1, 0, CHOICES(subtitles_values, subtitles_names), LIVE, SUBTITLES_WIDE, ALL },
    { "wide_cull", "Display", "Wide view culling", "The game decides what to draw at the wider view of widescreen and field of view; off = at its own 4:3 view (less to draw, things missing at the sides).",
      &g_settings.wide_cull, 0, 1, 0, SWITCH, LIVE, 1, ALL },
    { "vsync", "Display", "V-Sync", "Wait for the display's refresh.",
      &g_settings.vsync, 0, 1, 0, SWITCH, LIVE, 1, DESKTOP },
    { "fps_cap", "Display", "Max frame rate", "The game's limiter (its shortest frame, 1/120 s by default); above 120 is past what the game was tuned for (experimental). V-Sync also caps at the display's refresh.",
      &g_settings.fps_cap, 0, 1000, 0, CHOICES(fps_values, fps_names), LIVE, 0, DESKTOP },
    { "show_fps", "Display", "FPS counter", "Frame rate and frame time in the corner.",
      &g_settings.show_fps, 0, 1, 0, SWITCH, LIVE, 0, DESKTOP },
    { "msaa", "Graphics", "MSAA", "Multisample anti-aliasing of the 3D scene.",
      &g_settings.msaa, 0, 8, 0, CHOICES(msaa_values, msaa_names), RESTART, 4, DESKTOP },
    { "post_aa", "Graphics", "Post anti-aliasing", "Edge smoothing of the 3D scene after it is drawn: FXAA (fast), SMAA (sharper) or TAA (experimental: steadiest on still scenery, ghosts behind moving characters); also catches the alpha-tested edges MSAA misses.",
      &g_settings.post_aa, 0, 3, 0, CHOICES(post_aa_values, post_aa_names), RESTART, 2, DESKTOP },
    { "anisotropic_filtering", "Graphics", "Anisotropic filtering", "Sharper textures at grazing angles.",
      &g_settings.aniso, 1, 16, 0, CHOICES(aniso_values, aniso_names), RESTART, 16, DESKTOP },
    { "ambient_occlusion", "Graphics", "Ambient occlusion", "Screen-space contact shadows in the 3D scene (from its depth).",
      &g_settings.ao, 0, 1, 0, CHOICES(ao_values, ao_names), RESTART, 0, DESKTOP },
    { "ao_strength", "Graphics", "AO strength %", "How dark the ambient occlusion gets.",
      &g_settings.ao_strength, 25, 200, 25, SLIDER, LIVE, 100, DESKTOP },
    { "sharpen", "Graphics", "Sharpen %", "Contrast-adaptive sharpening (AMD CAS) of the 3D scene, after the anti-aliasing.",
      &g_settings.sharpen, 0, 100, 10, SLIDER, RESTART, 0, DESKTOP },
    { "lowres_textures", "Graphics", "Low-res textures (game)", "The game's own registry switch for half-size textures.",
      &g_settings.lowres_textures, 0, 1, 0, SWITCH, RESTART, 0, ALL },
    { "brightness_boost", "Graphics", "Extra brightness %", "Lifts the dark tones of the 3D scene (a gamma curve) on top of the game's own brightness; the HUD and menus are left as they are.",
      &g_settings.brightness_boost, 0, 50, 5, SLIDER, RESTART, 0, DESKTOP },
    { "texture_replacement", "Textures", "Texture replacement", "Load PNG files from textures/replacement.",
      &g_settings.texture_replace, 0, 1, 0, SWITCH, RESTART, TEXTURE_REPLACE_DEFAULT, DESKTOP },
    { "texture_dump", "Textures", "Texture dumping", "Save every texture to textures/dump as PNG.",
      &g_settings.texture_dump, 0, 1, 0, SWITCH, RESTART, 0, DESKTOP },
    { "control_preset", "Controller", "Button layout", "A ready layout of the buttons; Custom once one is rebound.",
      &g_settings.control_preset, 0, 3, 0, CHOICES(preset_values, preset_names), LIVE, PAD_PRESET_DEFAULT, ALL },
    { "stick_sensitivity", "Controller", "Look sensitivity X %", "How fast the look stick turns the view (the game's mouse sensitivity applies on top).",
      &g_settings.stick_sensitivity, 10, 300, 5, SLIDER, LIVE, 50, ALL },
    { "stick_sensitivity_y", "Controller", "Look sensitivity Y %", "How fast the look stick moves the view up and down.",
      &g_settings.stick_sensitivity_y, 10, 300, 5, SLIDER, LIVE, 50, ALL },
    { "aim_sensitivity_x", "Controller", "Aim sensitivity X %", "The look stick's horizontal speed while aiming (fine aim, a zoomed view), as a % of the full speed.",
      &g_settings.aim_sensitivity_x, 10, 300, 5, SLIDER, LIVE, 35, ALL },
    { "aim_sensitivity_y", "Controller", "Aim sensitivity Y %", "Its vertical speed while aiming.",
      &g_settings.aim_sensitivity_y, 10, 300, 5, SLIDER, LIVE, 35, ALL },
    { "stick_curve", "Controller", "Response curve", "How the look stick's tilt becomes speed: linear; exponential (slow near the centre, for precision); classic (a gentle start, then quick).",
      &g_settings.stick_curve, 0, 2, 0, CHOICES(curve_values, curve_names), LIVE, STICK_CURVE_LINEAR, ALL },
    { "gyro_aim", "Controller", "Gyro aim", "Fine aim with the console's motion sensors: tilt and turn the Vita to move the view. Off, only while aiming (the game's fine aim state) or always.",
      &g_settings.gyro_mode, 0, 2, 0, CHOICES(gyro_values, gyro_names), LIVE, GYRO_OFF, VITA },
    { "gyro_sensitivity", "Controller", "Gyro sensitivity %", "How far the view turns for a turn of the console (100 = about a third of the stick's full speed per radian).",
      &g_settings.gyro_sensitivity, 10, 400, 10, SLIDER, LIVE, 100, VITA },
    { "gyro_invert_x", "Controller", "Invert gyro X", "Turning the console to the right turns the view to the left.",
      &g_settings.gyro_invert_x, 0, 1, 0, SWITCH, LIVE, 0, VITA },
    { "gyro_invert_y", "Controller", "Invert gyro Y", "Tilting the top of the console up looks down.",
      &g_settings.gyro_invert_y, 0, 1, 0, SWITCH, LIVE, 0, VITA },
    { "invert_stick_x", "Controller", "Invert look X", "Look stick right turns left while playing.",
      &g_settings.invert_stick_x, 0, 1, 0, SWITCH, LIVE, 0, ALL },
    { "invert_stick_y", "Controller", "Invert look Y", "Look stick up looks down while playing.",
      &g_settings.invert_stick_y, 0, 1, 0, SWITCH, LIVE, 0, ALL },
    { "stick_deadzone", "Controller", "Left stick dead zone %", "How far the left stick must move before it counts.",
      &g_settings.stick_deadzone, 5, 40, 1, SLIDER, LIVE, 22, ALL },
    { "stick_deadzone_right", "Controller", "Right stick dead zone %", "How far the right stick must move before it counts.",
      &g_settings.stick_deadzone_right, 5, 40, 1, SLIDER, LIVE, 22, ALL },
    { "swap_sticks", "Controller", "Swap sticks", "Move with the right stick and look with the left (southpaw).",
      &g_settings.swap_sticks, 0, 1, 0, SWITCH, LIVE, 0, ALL },
    { "front_touch", "Controller", "Front touch", "Drag to look in play, tap in the menus, and the two top corners as buttons.",
      &g_settings.front_touch, 0, 1, 0, SWITCH, LIVE, 1, VITA },
    { "rear_touch", "Controller", "Rear touch", "The rear panel's four quarters as buttons.",
      &g_settings.rear_touch, 0, 1, 0, SWITCH, LIVE, 1, VITA },
#define BIND_OPTION(id, key, str) \
    { "bind_" key, "Bindings", key, "The control that does this action in play.", &g_settings.bind[PAD_ACTION_##id], \
      0, 0, 0, NULL, NULL, 0, LIVE, 0, ALL },
    PAD_ACTIONS(BIND_OPTION)
#undef BIND_OPTION
    { "master_volume", "Audio", "Master volume %", "Everything: the game's effects, music and voices (their own volumes are in AUDIO/VIDEO) and the movies.",
      &g_settings.master_volume, 0, 100, 5, SLIDER, LIVE, 100, ALL },
    { "movie_volume", "Audio", "Movie volume %", "The sound of the movies (intro, briefings, cutscenes).",
      &g_settings.movie_volume, 0, 100, 5, SLIDER, LIVE, 100, ALL },
    { "audio_device", "Audio", "Output device", "Where the sound goes.",
      &g_settings.audio_device, 0, MAX_AUDIO_DEVICES, 0, audio_device_values, audio_device_names, MAX_AUDIO_DEVICES + 1, RESTART, 0, DESKTOP },
    { "language", "General", "Language", "The game's text (menus, HUD, subtitles) in one of the languages strings.tbl carries, or the port's Brazilian Portuguese; the voices stay in English.",
      &g_settings.language, 0, 5, 0, CHOICES(language_values, language_names), RESTART, 0, ALL },
    { "gore", "General", "Gore", "Original: the game's kills. Gore patch: the PC Gore Patch 3.7's blood in the rail and piano interrogations, made by the port from your own tables.vpp (mods/.cache/gore); a mod folder with its own tables.vpp wins.",
      &g_settings.gore, 0, 1, 0, CHOICES(gore_values, gore_names), RESTART, 0, ALL },
    { "mods", "General", "Mods", "The folders of mods/ (beside punisher.toml; ux0:data/punisher/mods on the Vita) replace the game's dvd_pc files, in alphabetical order. A folder named with a leading - or . is off.",
      &g_settings.mods, 0, 1, 0, SWITCH, RESTART, 1, ALL },
    { "skip_intro", "General", "Skip intro", "Start without the intro movie (28 s).",
      &g_settings.skip_intro, 0, 1, 0, SWITCH, RESTART, 0, ALL },
    { "execution_filter", "General", "Execution filter", "The game turns the screen black and white during executions (quick kills, interrogations, slaughter kills); Colour leaves them in colour, as the PC patch \"No Black & White\" does.",
      &g_settings.execution_colour, 0, 1, 0, CHOICES(exec_filter_values, exec_filter_names), LIVE, 0, ALL },
    { "pause_on_focus_loss", "General", "Pause on focus loss", "Pause the game and its sound in the background.",
      &g_settings.pause_on_focus_loss, 0, 1, 0, SWITCH, LIVE, 1, DESKTOP },
};
#define NUM_OPTIONS ((int)(sizeof(options) / sizeof(options[0])))

int settings_count(void) { return NUM_OPTIONS; }
SettingOption *settings_option(int i) { return i >= 0 && i < NUM_OPTIONS ? &options[i] : NULL; }

SettingOption *settings_find(const char *key)
{
    for (int i = 0; i < NUM_OPTIONS; i++)
        if (!strcmp(options[i].key, key))
            return &options[i];
    return NULL;
}

int settings_shown(const SettingOption *o)
{
#if defined(__vita__)
    return !o->platforms || (o->platforms & SET_VITA);
#else
    return !o->platforms || (o->platforms & SET_DESKTOP);
#endif
}

int settings_value(const SettingOption *o) { return o->restart ? o->pending : *o->value; }

int settings_waits_restart(const SettingOption *o) { return o->restart && o->pending != *o->value; }

int settings_restart_needed(void)
{
    for (int i = 0; i < NUM_OPTIONS; i++)
        if (settings_shown(&options[i]) && settings_waits_restart(&options[i]))
            return 1;
    return 0;
}

/* The bindings' choices and defaults come from pad_input.c (they differ on the
 * Vita and on a desktop controller). */
static void bindings_init(void)
{
    const int *values;
    const char *const *names;
    int n = pad_bind_choices(&values, &names);
    for (int i = 0; i < NUM_OPTIONS; i++)
        if (!strcmp(options[i].section, "Bindings")) {
            int a = (int)(options[i].value - g_settings.bind);
            options[i].choices = values;
            options[i].names = names;
            options[i].nchoices = n;
            options[i].def = pad_preset_binding(PAD_PRESET_DEFAULT, a);
        }
}

static int clamp_option(const SettingOption *o, int v)
{
    if (o->choices) {
        int best = o->choices[0];
        for (int i = 0; i < o->nchoices; i++) {
            if (o->choices[i] == v)
                return v;
            if (abs(o->choices[i] - v) < abs(best - v))
                best = o->choices[i];
        }
        return best;
    }
    if (o == &options[1] || o == &options[2])   /* width / height: 0 or a size */
        return v <= 0 ? 0 : v < 320 ? 320 : v > o->max ? o->max : v;
    int max = o->max;
#if defined(__vita__)
    /* past the screen's 960x544 the targets outgrow the Vita's memory for no gain */
    if (o->value == &g_settings.render_scale)
        max = 100;
#endif
    return v < o->min ? o->min : v > max ? max : v;
}

static char path_buf[1024];

const char *settings_path(void)
{
    if (path_buf[0])
        return path_buf;
    const char *e = getenv("PUN_SETTINGS");
    if (e && e[0]) {
        snprintf(path_buf, sizeof(path_buf), "%s", e);
        return path_buf;
    }
#if defined(__vita__)
    snprintf(path_buf, sizeof(path_buf), "ux0:data/punisher/punisher.toml");
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    char dir[900];
    snprintf(dir, sizeof(dir), "%s/Library/Application Support/Punisher", home ? home : ".");
    mkdir(dir, 0755);
    snprintf(path_buf, sizeof(path_buf), "%s/punisher.toml", dir);
#else
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char dir[900];
    if (xdg && xdg[0])
        snprintf(dir, sizeof(dir), "%s/punisher", xdg);
    else
        snprintf(dir, sizeof(dir), "%s/.config/punisher", home ? home : ".");
    mkdir(dir, 0755);
    snprintf(path_buf, sizeof(path_buf), "%s/punisher.toml", dir);
#endif
    return path_buf;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1]))
        *--e = 0;
    return s;
}

/* A value: true/false, an integer, or a quoted choice name ("Borderless"). */
static int parse_value(const SettingOption *o, const char *v, int *out)
{
    if (!strcmp(v, "true")) { *out = 1; return 1; }
    if (!strcmp(v, "false")) { *out = 0; return 1; }
    if (v[0] == '"' && o->names) {
        size_t n = strlen(v);
        for (int i = 0; i < o->nchoices; i++)
            if (n >= 2 && strlen(o->names[i]) == n - 2 && !strncasecmp(v + 1, o->names[i], n - 2)) {
                *out = o->choices[i];
                return 1;
            }
        return 0;
    }
    char *end;
    long x = strtol(v, &end, 10);
    if (end == v)
        return 0;
    *out = (int)x;
    return 1;
}

static void env_overrides(void);

/* The language's default: Brazilian Portuguese when the Vita's system language is
 * Portuguese (either), else English. OPTIONS > RECOMP still changes it. */
static int default_language(void)
{
#if defined(__vita__)
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    int inited = sceAppUtilInit(&init, &boot) >= 0;
    int lang = -1;
    int r = sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
    if (inited)
        sceAppUtilShutdown();
    rt_log("settings: system language %d (%s)", lang, r < 0 ? "not read" : "read");
    if (r >= 0 && (lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_BR || lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT))
        return LANG_PT_BR;
#endif
    return 0;
}

/* After loading: an option this platform does not have keeps its default (a
 * value saved by another build, or before it was hidden, must not act unseen:
 * texture dumping on the Vita did), and the value chosen is the value used. */
static void settings_settle(void)
{
    for (int i = 0; i < NUM_OPTIONS; i++) {
        if (!settings_shown(&options[i]))
            *options[i].value = options[i].def;
        options[i].pending = *options[i].value;
    }
}

void settings_load(void)
{
    bindings_init();
    for (int i = 0; i < NUM_OPTIONS; i++)
        if (options[i].value == &g_settings.language)
            options[i].def = default_language();
    for (int i = 0; i < NUM_OPTIONS; i++)
        *options[i].value = options[i].def;
    FILE *f = fopen(settings_path(), "r");
    if (!f) {
        rt_log("settings: %s not found, defaults (written now)", settings_path());
        settings_settle();
        settings_save();
        env_overrides();
        settings_settle();
        return;
    }
    char line[512];
    int n = 0, aim_saved = 0;
    while (fgets(line, sizeof(line), f)) {
        char *s = trim(line);
        if (!s[0] || s[0] == '#' || s[0] == '[')
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = 0;
        char *k = trim(s), *v = trim(eq + 1);
        char *hash = v[0] == '"' ? NULL : strchr(v, '#');
        if (hash) {
            *hash = 0;
            v = trim(v);
        }
        for (int i = 0; i < NUM_OPTIONS; i++) {
            int x;
            if (strcmp(k, options[i].key) == 0 && parse_value(&options[i], v, &x)) {
                *options[i].value = clamp_option(&options[i], x);
                n++;
                aim_saved |= options[i].value == &g_settings.aim_sensitivity_x;
            }
        }
    }
    fclose(f);
    /* A file from before the aim sensitivities saved the look stick's old default
     * (100 %): it takes the new, slower one (50 %); a value chosen stays. */
    if (!aim_saved) {
        if (g_settings.stick_sensitivity == 100)
            g_settings.stick_sensitivity = 50;
        if (g_settings.stick_sensitivity_y == 100)
            g_settings.stick_sensitivity_y = 50;
    }
    rt_log("settings: %d values from %s", n, settings_path());
    env_overrides();
    settings_settle();
}

/* Environment overrides for tests: PUN_SET_<key>=<value> (not saved unless the
 * option is changed later). */
static void env_overrides(void)
{
    for (int i = 0; i < NUM_OPTIONS; i++) {
        char name[80];
        snprintf(name, sizeof(name), "PUN_SET_%s", options[i].key);
        const char *e = getenv(name);
        int x;
        if (e && parse_value(&options[i], e, &x)) {
            *options[i].value = clamp_option(&options[i], x);
            rt_log("settings: %s = %d (environment)", options[i].key, *options[i].value);
        }
    }
}

void settings_save(void)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", settings_path());
    FILE *f = fopen(tmp, "w");
    if (!f) {
        rt_log("settings: cannot write %s: %s", tmp, strerror(errno));
        return;
    }
    fprintf(f, "# The Punisher port settings (F10 in game). Delete a line for its default.\n");
    const char *section = "";
    for (int i = 0; i < NUM_OPTIONS; i++) {
        const SettingOption *o = &options[i];
        if (strcmp(section, o->section)) {
            section = o->section;
            fprintf(f, "\n# %s\n", section);
        }
        int v = settings_value(o);
        if (!strcmp(o->section, "Bindings"))
            fprintf(f, "%s = \"%s\"", o->key, pad_binding_name(v));
        else if (o->choices == preset_values)
            fprintf(f, "%s = \"%s\"", o->key, preset_names[v < 0 || v > 3 ? 3 : v]);
        else if (o->names && o->choices == display_values)
            fprintf(f, "%s = \"%s\"", o->key, display_names[v]);
        else if (o->choices == game_res_values)
            fprintf(f, "%s = \"%s\"", o->key, game_res_names[v]);
        else if (o->choices == onoff_values)
            fprintf(f, "%s = %s", o->key, v ? "true" : "false");
        else
            fprintf(f, "%s = %d", o->key, v);
        fprintf(f, "   # %s%s\n", o->help, o->restart ? " (restart)" : "");
    }
    fclose(f);
    rename(tmp, settings_path());
}

void settings_set(SettingOption *o, int v)
{
    if (!o)
        return;
    v = clamp_option(o, v);
    if (settings_value(o) == v)
        return;
    o->pending = v;
    if (o->restart) {
        rt_log("settings: %s = %d (at the next start; running with %d)", o->key, v, *o->value);
    } else {
        *o->value = v;
        g_settings_serial++;
        rt_log("settings: %s = %d", o->key, v);
    }
    settings_save();
}

void settings_set_audio_devices(const char *const *names, int n)
{
    if (n > MAX_AUDIO_DEVICES)
        n = MAX_AUDIO_DEVICES;
    for (int i = 0; i < n; i++)
        audio_device_names[i + 1] = strdup(names[i]);
    for (int i = 0; i < NUM_OPTIONS; i++)
        if (options[i].value == &g_settings.audio_device)
            options[i].nchoices = n + 1;
}

/* ---- frame rate ----------------------------------------------------------- */

/* The game's frame limiter (f_00524A90) waits until a frame has lasted the float
 * at 0x676A00 (1/120 s, set by f_00524A30 at the first frame); fps_cap rewrites
 * it. Called on every pump: cheap, and it must follow the game's own write. */
#define GAME_MIN_FRAME 0x676A00u
void settings_apply_frame_limit(void)
{
    float want = g_settings.fps_cap > 0 ? 1.0f / (float)g_settings.fps_cap : 1.0f / 120.0f;
    uint32_t bits;
    memcpy(&bits, &want, 4);
    if (RD32(GAME_MIN_FRAME) != bits && RD32(GAME_MIN_FRAME) != 0)
        WR32(GAME_MIN_FRAME, bits);
}

/* ---- resolution ----------------------------------------------------------- */

static int desktop_w = 1920, desktop_h = 1080;

void settings_set_desktop(int w, int h)
{
    if (w > 0 && h > 0) {
        desktop_w = w;
        desktop_h = h;
    }
}

void settings_output(int *w, int *h)
{
    const Settings *s = &g_settings;
    if (s->width && s->height) {
        *w = s->width;
        *h = s->height;
    } else if (s->display_mode != DISPLAY_WINDOWED) {
        *w = desktop_w;
        *h = desktop_h;
    } else {
        /* A window of 80% of the desktop at its aspect ratio (16:9 when unusual). */
        *w = desktop_w * 4 / 5;
        *h = desktop_h * 4 / 5;
    }
}

void settings_game_resolution(int *w, int *h)
{
    static int logged;
    int i = g_settings.game_res < 0 || g_settings.game_res > 3 ? 0 : g_settings.game_res;
    *w = game_res_w[i];
    *h = game_res_h[i];
    if (!logged++)
        rt_log("settings: game resolution %dx%d", *w, *h);
}
