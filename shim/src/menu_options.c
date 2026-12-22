/* The port's settings inside the game's own OPTIONS menu.
 *
 * OPTIONS (CONTROLS, GAME SETTINGS, AUDIO/VIDEO) gets more rows: the port's
 * pages (DISPLAY, GRAPHICS, SOUND, CONTROLLER, CONTROL MAPPING, RECOMP; on the
 * Vita DISPLAY, SOUND, CONTROLLER, CONTROL MAPPING, GENERAL, and the game's
 * keyboard CONTROLS row is left out). Each opens the game's AUDIO/VIDEO screen
 * with the rows of one page in place of its own: the same paper, font,
 * selection bar, value arrows, sounds and transitions, because the screen and
 * its lists are the game's; the rows' text, what Left/Right/Enter do, the
 * button glyphs, the Vita diagram and the markers (menu_art.c) are the port's.
 *
 * How the game's menus are built (pun.exe):
 *   - a screen object (OPTIONS 0x74B9B8, AUDIO/VIDEO 0x747238) has its input
 *     handler at +0x1C, its key help (the "ARROW KEYS: CHANGE" lines, count at
 *     +0x64, drawn by f_00479170) and its title (a string-table slot, char **)
 *     at +0x84;
 *   - its lists (gui.tbl elements, ctor f_00478B20: x +0x2C, y +0x30, w +0x34,
 *     h +0x38, selection +0x60, data source +0x64, wrap +0x68) draw the rows of
 *     a data source (ctor f_0048D3F0: count +0x168, rows +0x178, an array of
 *     char **, at most 20 rows); Up/Down move the selection outside the
 *     screens' handlers;
 *   - OPTIONS' handler f_00486FE0 opens screen 0xC/0xD/0xE for rows 0/1/2
 *     (f_0048B800) and leaves with f_0048B770; AUDIO/VIDEO's handler f_0047E320
 *     does nothing while f_004891C0 says a transition runs, reads the event
 *     with f_0053D870/f_0053D790 (keys) and f_0055CF90 (controller), the mouse
 *     with f_004794C0, plays the menu sounds with f_00461300, and leaves
 *     through f_0048A680.
 * Hooks (tools/recomp/gen.py): PATCHES f_00486FE0 (OPTIONS' input: our rows
 * are put in, its Esc offers the restart) and f_0047E320 (AUDIO/VIDEO input
 * while one of our pages is shown), BLOCK_HOOKS 0x004870B4 (OPTIONS: a row was
 * chosen).
 *
 * The pages show at most VIS_ROWS rows: longer ones scroll by whole rows inside
 * the paper, the selection kept one row from the edge while more rows are
 * there, with arrows above and below. A page's content changes only when its
 * screen opens (the game's fade is over a black screen then), never while it
 * fades out. Leaving a page selects its row in OPTIONS again, and each page
 * remembers its row.
 *
 * Restart-only settings (settings.c) are marked on their row; when one waits
 * for the next start the page says so at its foot, and leaving OPTIONS offers
 * RESTART NOW / LATER (platform_restart). */
#include <stdio.h>
#include <string.h>

#include "menu_art.h"
#include "menu_text.h"
#include "pad_input.h"
#include "platform.h"
#include "runtime.h"
#include "settings.h"
#include "shim.h"

#define OP_SCREEN 0x74B9B8u
#define OP_LIST 0x74B938u
#define OP_SOURCE 0x74B528u
#define AV_SCREEN 0x747238u
#define AV_LABELS 0x746D28u     /* av_setting_list */
#define AV_VALUES 0x7471B8u     /* av_value_list */
#define AV_LABEL_SOURCE 0x746918u
#define AV_VALUE_SOURCE 0x746DA8u
#define OP_BG 0x74B4B8u          /* op_menu_bg */
#define AV_BG 0x7468A8u          /* av_menu_bg */
#define SRC_COUNT 0x168u
#define SRC_ROWS 0x178u
#define EL_X 0x2Cu
#define EL_Y 0x30u
#define EL_W 0x34u
#define EL_H 0x38u
#define LIST_SEL 0x60u
#define SCREEN_HELP_COUNT 0x64u
#define SCREEN_TITLE 0x84u
#define ROW_PITCH 20

#define F_OPEN_SCREEN 0x48B800u   /* thiscall (screen, id, 0, f_00494130()) */
#define F_CLOSE_MENU 0x48B770u    /* thiscall (screen, movie or 0): back out of the options */
#define F_IN_GAME 0x494130u
#define F_BUSY 0x4891C0u          /* a menu transition runs: no input */
#define F_KEY 0x53D870u           /* (event, DIK, 0): pressed */
#define F_KEY_REPEAT 0x53D790u    /* (event, DIK, 0): pressed or repeating */
#define F_PAD 0x55CF90u           /* (event, 0, n): controller direction n (2 left, 3 right) */
#define F_MOUSE 0x4794C0u         /* thiscall (screen, &act, &row, &arrow, 0): the list hit */
#define F_SOUND 0x461300u         /* (sound, 0, -1, 1.0f) */
#define F_LEAVE 0x48A680u         /* (event, screen, 0, -1) */
#define F_SELECT 0x478BB0u        /* thiscall (list, row) */
#define OPTIONS_MOVIE 0x5FD808u   /* "op_m.bik": OPTIONS' way out to the main menu */
#define SND_MOVE 0x73D6C0u        /* the sounds' globals */
#define SND_LEFT 0x73D69Cu
#define SND_RIGHT 0x73D6A0u
#define SND_BACK 0x73D6BCu
#define SND_NO 0x70FDC0u

#define DIK_ESCAPE 0x01
#define DIK_RETURN 0x1C
#define DIK_LEFT 0xCB
#define DIK_RIGHT 0xCD

#define MAX_ROWS 40
#define VIS_ROWS 15     /* rows on the paper (y 100..400 of 480) */
/* A page's content in the middle of the paper (the screen's 640): the labels'
 * text from PAGE_L, the restart markers ending at 640 - PAGE_L, the same margin
 * on both sides (AUDIO/VIDEO's label list is at x 50, its text 9 further, at
 * 59; our markers ended at 599). PAGE_DX moves what was placed for text at 59. */
#define PAGE_L 50
#define LABEL_PAD 9
#define PAGE_DX ((float)(PAGE_L - 59))
#define VALUE_LEN 48

/* game strings (strings.tbl) */
#define GS_RESTORE_DEFAULTS 241
#define GS_OFF 271
#define GS_ON 272
#define GS_DEFAULT 294
#define GS_CLASSIC 292
#define GS_CONTROLLER 137
#define GS_CONTROL_MAPPING 289
#define GS_BACK 43
#define GS_SELECT 68
#define GS_NONE 200

enum { ROW_OPTION, ROW_BIND, ROW_RESTORE, ROW_RESTART_NOW, ROW_RESTART_LATER };
enum { PAGE_SETTINGS, PAGE_BINDINGS, PAGE_RESTART };

typedef struct Row {
    int kind, index;
} Row;

typedef struct Page {
    const char *title;       /* English (tr) when title_id is 0 */
    int title_id;            /* the game's own word */
    int icon;
    int kind;
    const char *sections[3]; /* settings.c sections shown */
    Row rows[MAX_ROWS];
    int nrows;
    int top, cur;            /* first row shown, row selected (kept between visits) */
} Page;

static Page pages[] = {
#if defined(__vita__)
    { "DISPLAY", 0, ART_ICON_DISPLAY, PAGE_SETTINGS, { "Display", "Graphics", NULL }, { { 0, 0 } }, 0, 0, 0 },
#else
    { "DISPLAY", 0, ART_ICON_DISPLAY, PAGE_SETTINGS, { "Display", NULL, NULL }, { { 0, 0 } }, 0, 0, 0 },
    { "GRAPHICS", 0, ART_ICON_GRAPHICS, PAGE_SETTINGS, { "Graphics", NULL, NULL }, { { 0, 0 } }, 0, 0, 0 },
#endif
    { "SOUND", 0, ART_ICON_SOUND, PAGE_SETTINGS, { "Audio", NULL, NULL }, { { 0, 0 } }, 0, 0, 0 },
    { "CONTROLLER", GS_CONTROLLER, ART_ICON_CONTROLLER, PAGE_SETTINGS, { "Controller", NULL, NULL }, { { 0, 0 } }, 0,
      0, 0 },
    { "CONTROL MAPPING", GS_CONTROL_MAPPING, ART_ICON_BUTTONS, PAGE_BINDINGS, { NULL, NULL, NULL }, { { 0, 0 } }, 0, 0,
      0 },
#if defined(__vita__)
    { "GENERAL", 0, ART_ICON_GENERAL, PAGE_SETTINGS, { "General", NULL, NULL }, { { 0, 0 } }, 0, 0, 0 },
#else
    { "RECOMP", 0, ART_ICON_GENERAL, PAGE_SETTINGS, { "Textures", "General", NULL }, { { 0, 0 } }, 0, 0, 0 },
#endif
    { "RESTART", 0, ART_ICON_RESTART, PAGE_RESTART, { NULL, NULL, NULL }, { { 0, 0 } }, 0, 0, 0 },
};
#define NUM_PAGES ((int)(sizeof(pages) / sizeof(pages[0])))
#define RESTART_PAGE (NUM_PAGES - 1)
#define LISTED_PAGES (NUM_PAGES - 1)   /* the restart page is not an OPTIONS row */

/* OPTIONS' rows: the game's (by its screen number) and the pages. */
#define MAX_OP_ROWS 12
static struct {
    int game;       /* 0, 1, 2: the game's CONTROLS, GAME SETTINGS, AUDIO/VIDEO; -1 a page */
    int page;
} op_entries[MAX_OP_ROWS];
static int n_op_entries;
static int op_row_last = -1;        /* the OPTIONS row chosen last (selected again on return) */
static uint64_t op_seen_us;         /* OPTIONS' handler last ran (a gap: it opened again) */

static int ready;
static uint32_t op_list_h, op_bg_h;  /* OPTIONS' list and paper with our rows */

/* OPTIONS takes its rectangles from gui.tbl again whenever it opens (its list
 * back to 3 rows, which then scrolled up under the title, first row at +0x78):
 * ours are put back on every frame, the whole list shown from its first row. */
#define LIST_TOP 0x78u
static void op_layout(void)
{
    WR32(OP_LIST + EL_H, op_list_h);
    WR32(OP_BG + EL_H, op_bg_h);
    WR32(OP_LIST + LIST_TOP, 0);
}
static int active = -1;             /* the page on the AUDIO/VIDEO screen, -1 none */
static int closing;                 /* the page was left: put away once OPTIONS runs again */
static int shown_window[2];         /* top and row count of the rows last written */
static uint32_t op_rows;            /* OPTIONS: our row array (char **) */
static uint32_t label_rows, value_rows, title_slot;
static uint32_t label_text, value_text;
static uint32_t out_args;           /* three ints for f_004794C0 */
static uint32_t page_title_text[NUM_PAGES];
static uint32_t restart_sig_asked;  /* the restart choices offered last (not asked again for them) */
static int close_options;           /* LATER: out of OPTIONS once it is back */

/* Capture of a button for an action (CONTROL MAPPING). */
static struct {
    int action;                     /* -1: none */
    uint64_t since_us;
} capture = { -1, 0 };
#define CAPTURE_TIMEOUT_US 6000000u

/* AUDIO/VIDEO's own values, put back when a page closes. */
static struct {
    uint32_t label_count, label_rows, value_count, value_rows, title;
    uint32_t bg_h, bg_w, label_h, value_x, value_w, value_h, label_w, label_x, bg_x;
} saved;

static uint32_t guest_str(const char *s)
{
    uint32_t n = (uint32_t)strlen(s) + 1u;
    uint32_t a = scratch_alloc(n < 64u ? 64u : n, 4);
    memcpy(g_mem + a, s, n);
    return a;
}

static uint32_t call(Ctx *c, uint32_t fn, int n, const uint32_t *args) { return guest_call(c, fn, n, args); }

static uint32_t thiscall(Ctx *c, uint32_t fn, uint32_t self, int n, const uint32_t *args)
{
    c->r[1] = self;
    return guest_call(c, fn, n, args);
}

static void sound(Ctx *c, uint32_t global)
{
    uint32_t a[4] = { RD32(global), 0, 0xFFFFFFFFu, 0x3F800000u };
    call(c, F_SOUND, 4, a);
}

static int key(Ctx *c, uint32_t ev, uint32_t dik)
{
    uint32_t a[3] = { ev, dik, 0 };
    return call(c, F_KEY, 3, a) != 0;
}

static int key_repeat(Ctx *c, uint32_t ev, uint32_t dik)
{
    uint32_t a[3] = { ev, dik, 0 };
    return call(c, F_KEY_REPEAT, 3, a) != 0;
}

static int pad_dir(Ctx *c, uint32_t ev, uint32_t n)
{
    uint32_t a[3] = { ev, 0, n };
    return call(c, F_PAD, 3, a) != 0;
}

static void select_row(Ctx *c, uint32_t list, int row)
{
    uint32_t sel[1] = { (uint32_t)row };
    thiscall(c, F_SELECT, list, 1, sel);
}

static uint64_t now_us(void) { return win32_perf_counter(); }

/* ---- text ---------------------------------------------------------------- */

static const char *page_title(int p)
{
    static char buf[64];
    const Page *pg = &pages[p];
    text_upper(buf, pg->title_id ? game_text(pg->title_id, pg->title) : tr(pg->title), sizeof(buf));
    return buf;
}

static const char *action_name(int a)
{
    int id = pad_action_string(a);
    return id ? game_text(id, pad_action_english(a)) : tr(pad_action_english(a));
}

static const char *choice_name(const SettingOption *o, int k)
{
    const char *n = o->names[k];
    if (!strcmp(n, "Off"))
        return game_text(GS_OFF, "Off");
    if (!strcmp(n, "On"))
        return game_text(GS_ON, "On");
    if (o->value == &g_settings.control_preset) {
        if (k == PAD_PRESET_DEFAULT)
            return game_text(GS_DEFAULT, "Default");
        if (k == PAD_PRESET_CLASSIC)
            return game_text(GS_CLASSIC, "Classic");
    }
    return tr(n);
}

static void value_text_of(const SettingOption *o, char *out, size_t n)
{
    int v = settings_value(o);
    if (o->choices) {
        for (int k = 0; k < o->nchoices; k++)
            if (o->choices[k] == v) {
                /* the value column holds ~14 letters: longer names (audio devices) are cut */
                text_upper(out, choice_name(o, k), n < 15 ? n : 15);
                if (strlen(o->names[k]) > 14 && n > 15) {
                    out[13] = '.';
                    out[14] = 0;
                }
                return;
            }
    }
    if ((o->value == &g_settings.width || o->value == &g_settings.height) && !v) {
        text_upper(out, tr("Auto"), n);
        return;
    }
    snprintf(out, n, "%d", v);
}

/* ---- pages --------------------------------------------------------------- */

static void build_pages(void)
{
    for (int p = 0; p < NUM_PAGES; p++) {
        Page *pg = &pages[p];
        pg->nrows = 0;
        if (pg->kind == PAGE_RESTART) {
            pg->rows[pg->nrows++] = (Row){ ROW_RESTART_NOW, 0 };
            pg->rows[pg->nrows++] = (Row){ ROW_RESTART_LATER, 0 };
            continue;
        }
        if (pg->kind == PAGE_BINDINGS) {
            for (int a = 0; a < pad_action_count(); a++)
                pg->rows[pg->nrows++] = (Row){ ROW_BIND, a };
        } else {
            for (int i = 0; i < settings_count() && pg->nrows < MAX_ROWS - 1; i++) {
                SettingOption *o = settings_option(i);
                if (!settings_shown(o))
                    continue;
                for (int s = 0; s < 3 && pg->sections[s]; s++)
                    if (!strcmp(o->section, pg->sections[s]))
                        pg->rows[pg->nrows++] = (Row){ ROW_OPTION, i };
            }
        }
        pg->rows[pg->nrows++] = (Row){ ROW_RESTORE, 0 };
    }
}

static int visible_rows(const Page *pg) { return pg->nrows < VIS_ROWS ? pg->nrows : VIS_ROWS; }

/* Guest memory for the rows: per row a char * slot and its text. */
static void init_once(void)
{
    if (ready)
        return;
    ready = 1;
    build_pages();
    label_rows = scratch_alloc(VIS_ROWS * 8u, 4);   /* char ** then the char * slots */
    value_rows = scratch_alloc(VIS_ROWS * 8u, 4);
    label_text = scratch_alloc(VIS_ROWS * VALUE_LEN, 4);
    value_text = scratch_alloc(VIS_ROWS * VALUE_LEN, 4);
    title_slot = scratch_alloc(4, 4);
    out_args = scratch_alloc(16, 4);
    for (int p = 0; p < NUM_PAGES; p++)
        page_title_text[p] = guest_str(page_title(p));
    for (uint32_t i = 0; i < VIS_ROWS; i++) {
        WR32(label_rows + i * 4u, label_rows + VIS_ROWS * 4u + i * 4u);
        WR32(label_rows + VIS_ROWS * 4u + i * 4u, label_text + i * VALUE_LEN);
        WR32(value_rows + i * 4u, value_rows + VIS_ROWS * 4u + i * 4u);
        WR32(value_rows + VIS_ROWS * 4u + i * 4u, value_text + i * VALUE_LEN);
    }
    /* OPTIONS: the game's rows (not its keyboard CONTROLS on the Vita), then ours. */
    uint32_t n = RD32(OP_SOURCE + SRC_COUNT), old = RD32(OP_SOURCE + SRC_ROWS);
    n_op_entries = 0;
    for (uint32_t i = 0; i < n && n_op_entries < MAX_OP_ROWS; i++) {
#if defined(__vita__)
        if (i == 0)
            continue;
#endif
        op_entries[n_op_entries].game = (int)i;
        op_entries[n_op_entries].page = -1;
        n_op_entries++;
    }
    int game_rows = n_op_entries;
    for (int p = 0; p < LISTED_PAGES && n_op_entries < MAX_OP_ROWS; p++) {
        op_entries[n_op_entries].game = -1;
        op_entries[n_op_entries].page = p;
        n_op_entries++;
    }
    op_rows = scratch_alloc((uint32_t)n_op_entries * 8u, 4);
    for (int r = 0; r < n_op_entries; r++) {
        uint32_t slot = op_rows + (uint32_t)n_op_entries * 4u + (uint32_t)r * 4u;
        if (op_entries[r].game >= 0)
            WR32(slot, RD32(RD32(old + (uint32_t)op_entries[r].game * 4u)));
        else
            WR32(slot, page_title_text[op_entries[r].page]);
        WR32(op_rows + (uint32_t)r * 4u, slot);
    }
    WR32(OP_SOURCE + SRC_ROWS, op_rows);
    WR32(OP_SOURCE + SRC_COUNT, (uint32_t)n_op_entries);
    /* The list and its paper grow by a row each. */
    int grow = n_op_entries - (int)n;
    op_list_h = (uint32_t)((int)RD32(OP_LIST + EL_H) + grow * ROW_PITCH);
    op_bg_h = (uint32_t)((int)RD32(OP_BG + EL_H) + grow * ROW_PITCH);
    op_layout();
    rt_log("menu: OPTIONS has %d rows (%d of the game, %d of the port)", n_op_entries, game_rows,
           n_op_entries - game_rows);
}

/* The rows top .. top + VIS_ROWS of the page into the lists' text. */
static void fill_rows(void)
{
    Page *pg = &pages[active];
    int vis = visible_rows(pg);
    int values = 0;
    for (int w = 0; w < vis; w++) {
        const Row *r = &pg->rows[pg->top + w];
        char label[VALUE_LEN] = "", value[VALUE_LEN] = "";
        switch (r->kind) {
        case ROW_RESTORE:
            text_upper(label, game_text(GS_RESTORE_DEFAULTS, "Restore Default Settings"), sizeof(label));
            break;
        case ROW_RESTART_NOW:
            text_upper(label, tr("RESTART NOW"), sizeof(label));
            break;
        case ROW_RESTART_LATER:
            text_upper(label, tr("LATER"), sizeof(label));
            break;
        case ROW_BIND:
            text_upper(label, action_name(r->index), sizeof(label));
            break;
        default: {
            const SettingOption *o = settings_option(r->index);
            text_upper(label, tr(o->label), sizeof(label));
            value_text_of(o, value, sizeof(value));
            values = w + 1;
            break;
        }
        }
        memcpy(g_mem + label_text + (uint32_t)w * VALUE_LEN, label, VALUE_LEN);
        memcpy(g_mem + value_text + (uint32_t)w * VALUE_LEN, value, VALUE_LEN);
    }
    /* The value list draws its arrows on its first rows: only the rows with a
     * value (settings come first on every page: the restore row is last). */
    WR32(AV_LABEL_SOURCE + SRC_COUNT, (uint32_t)vis);
    WR32(AV_VALUE_SOURCE + SRC_COUNT, (uint32_t)values);
    shown_window[0] = pg->top;
    shown_window[1] = vis;
}

/* The screen's elements take their place from gui.tbl when it opens: ours is
 * put back on every frame while a page is shown. */
/* A settings row's restart marker: its x, ending at 640 - PAGE_L. */
static float restart_x(void) { return 640.0f - (float)PAGE_L - art_sprite_w(ART_RESTART); }

static void page_layout(void)
{
    const Page *pg = &pages[active];
    uint32_t h = (uint32_t)visible_rows(pg) * ROW_PITCH;
    WR32(AV_LABELS + EL_H, h);
    WR32(AV_VALUES + EL_H, h);
    WR32(AV_LABELS + LIST_TOP, 0);   /* the page scrolls itself (follow_selection) */
    WR32(AV_VALUES + LIST_TOP, 0);
    WR32(AV_LABELS + EL_X, PAGE_L - LABEL_PAD);
    if (pg->kind == PAGE_BINDINGS) {
        /* the actions on the left, their buttons beside, the Vita on the right */
        WR32(AV_LABELS + EL_W, 214);
    } else {
        /* the values end 8 before the restart marker, which ends at 640 - PAGE_L */
        const uint32_t right = (uint32_t)(restart_x() - 8.0f);
        WR32(AV_LABELS + EL_W, 300);
        WR32(AV_VALUES + EL_X, right - 224u);
        WR32(AV_VALUES + EL_W, 224);
    }
    WR32(AV_BG + EL_H, h + 16u);
    WR32(AV_BG + EL_X, (640u - 560u) / 2u);
    WR32(AV_BG + EL_W, 560);
}

static void page_enter(int p)
{
    init_once();
    if (active < 0) {
        saved.label_count = RD32(AV_LABEL_SOURCE + SRC_COUNT);
        saved.label_rows = RD32(AV_LABEL_SOURCE + SRC_ROWS);
        saved.value_count = RD32(AV_VALUE_SOURCE + SRC_COUNT);
        saved.value_rows = RD32(AV_VALUE_SOURCE + SRC_ROWS);
        saved.title = RD32(AV_SCREEN + SCREEN_TITLE);
        saved.label_h = RD32(AV_LABELS + EL_H);
        saved.label_w = RD32(AV_LABELS + EL_W);
        saved.label_x = RD32(AV_LABELS + EL_X);
        saved.bg_x = RD32(AV_BG + EL_X);
        saved.value_x = RD32(AV_VALUES + EL_X);
        saved.value_w = RD32(AV_VALUES + EL_W);
        saved.value_h = RD32(AV_VALUES + EL_H);
        saved.bg_h = RD32(AV_BG + EL_H);
        saved.bg_w = RD32(AV_BG + EL_W);
    }
    active = p;
    closing = 0;
    Page *pg = &pages[p];
    if (pg->kind == PAGE_RESTART)
        pg->cur = pg->top = 0;
    if (pg->cur >= pg->nrows)
        pg->cur = 0;
    if (pg->top > pg->cur || pg->top + visible_rows(pg) <= pg->cur)
        pg->top = pg->cur < VIS_ROWS - 1 ? 0 : pg->cur - (VIS_ROWS - 2);
    if (pg->top + visible_rows(pg) > pg->nrows)
        pg->top = pg->nrows - visible_rows(pg);
    fill_rows();
    WR32(AV_LABEL_SOURCE + SRC_ROWS, label_rows);
    WR32(AV_VALUE_SOURCE + SRC_ROWS, value_rows);
    WR32(title_slot, page_title_text[p]);
    WR32(AV_SCREEN + SCREEN_TITLE, title_slot);
    page_layout();
    rt_log("menu: page %s (%d rows, row %d; the game's labels at x %u, paper %u,%u %ux%u)", pg->title, pg->nrows, pg->cur,
           saved.label_x, saved.bg_x, RD32(AV_BG + EL_Y), saved.bg_w, saved.bg_h);
}

static void page_leave(void)
{
    if (active < 0)
        return;
    WR32(AV_LABEL_SOURCE + SRC_COUNT, saved.label_count);
    WR32(AV_LABEL_SOURCE + SRC_ROWS, saved.label_rows);
    WR32(AV_VALUE_SOURCE + SRC_COUNT, saved.value_count);
    WR32(AV_VALUE_SOURCE + SRC_ROWS, saved.value_rows);
    WR32(AV_SCREEN + SCREEN_TITLE, saved.title);
    WR32(AV_LABELS + EL_H, saved.label_h);
    WR32(AV_LABELS + EL_W, saved.label_w);
    WR32(AV_LABELS + EL_X, saved.label_x);
    WR32(AV_BG + EL_X, saved.bg_x);
    WR32(AV_VALUES + EL_X, saved.value_x);
    WR32(AV_VALUES + EL_W, saved.value_w);
    WR32(AV_VALUES + EL_H, saved.value_h);
    WR32(AV_BG + EL_H, saved.bg_h);
    WR32(AV_BG + EL_W, saved.bg_w);
    active = -1;
    closing = 0;
    pad_capture_stop();
    capture.action = -1;
}

/* Left (-1) / right (+1) on an option: the next choice, or a slider step. */
static int step_option(SettingOption *o, int dir)
{
    int v = settings_value(o), nv = v;
    if (o->choices) {
        int k = 0;
        for (int i = 0; i < o->nchoices; i++)
            if (o->choices[i] == v)
                k = i;
        k += dir;
        /* choices go round (Custom is never landed on) */
        int n = o->nchoices - (o->value == &g_settings.control_preset ? 1 : 0);
        if (n < 2)
            return 0;
        k = (k + n) % n;
        nv = o->choices[k];
    } else if (o->step > 0) {
        nv = v + dir * o->step;
        if (nv < o->min || nv > o->max)
            return 0;
    } else {
        /* width / height: the common sizes */
        static const int ws[] = { 0, 1280, 1600, 1920, 2560, 3200, 3840, 5120 };
        static const int hs[] = { 0, 720, 900, 1080, 1440, 1800, 2160, 2880 };
        const int *t = o->value == &g_settings.width ? ws : hs;
        int k = 0;
        for (int i = 0; i < 8; i++)
            if (t[i] <= v)
                k = i;
        k += dir;
        if (k < 0 || k >= 8)
            return 0;
        nv = t[k];
    }
    if (o->value == &g_settings.control_preset) {
        pad_apply_preset(nv);
        return 1;
    }
    settings_set(o, nv);
    return settings_value(o) != v;
}

/* What the restart offer is about: the restart options' chosen values. */
static uint32_t restart_signature(void)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < settings_count(); i++) {
        const SettingOption *o = settings_option(i);
        if (settings_shown(o) && settings_waits_restart(o))
            h = (h ^ (uint32_t)(i * 131 + o->pending)) * 16777619u;
    }
    return h;
}

/* ---- art: glyphs, diagram, markers, hints -------------------------------- */

#define C_TEXT 0xFF1A1A1Au       /* the rows' dark ink */
#define C_RED 0xFFB01010u
#define C_HINT 0xFFA8E0A0u       /* the game's key help green */
#define C_WHITE 0xFFEEEEEEu

static int glyph_of(PadControl c)
{
    static const int g[PAD_CONTROL_COUNT] = {
        [PAD_CROSS] = ART_BTN_CROSS, [PAD_CIRCLE] = ART_BTN_CIRCLE, [PAD_SQUARE] = ART_BTN_SQUARE,
        [PAD_TRIANGLE] = ART_BTN_TRIANGLE, [PAD_L] = ART_BTN_L, [PAD_R] = ART_BTN_R, [PAD_SELECT] = ART_BTN_SELECT,
        [PAD_START] = ART_BTN_START, [PAD_DPAD_UP] = ART_BTN_UP, [PAD_DPAD_DOWN] = ART_BTN_DOWN,
        [PAD_DPAD_LEFT] = ART_BTN_LEFT, [PAD_DPAD_RIGHT] = ART_BTN_RIGHT, [PAD_LSTICK_UP] = ART_BTN_LSTICK,
        [PAD_LSTICK_DOWN] = ART_BTN_LSTICK, [PAD_LSTICK_LEFT] = ART_BTN_LSTICK, [PAD_LSTICK_RIGHT] = ART_BTN_LSTICK,
        [PAD_REAR_UL] = ART_BTN_REAR_UL, [PAD_REAR_UR] = ART_BTN_REAR_UR, [PAD_REAR_LL] = ART_BTN_REAR_LL,
        [PAD_REAR_LR] = ART_BTN_REAR_LR, [PAD_FRONT_TL] = ART_BTN_FRONT_TL, [PAD_FRONT_TR] = ART_BTN_FRONT_TR,
        [PAD_LB] = ART_BTN_LB, [PAD_RB] = ART_BTN_RB, [PAD_L3] = ART_BTN_L3, [PAD_R3] = ART_BTN_R3,
    };
    return (unsigned)c < PAD_CONTROL_COUNT ? g[c] : ART_BTN_CROSS;
}

static const PadControl mod_controls[PAD_MOD_COUNT] = { PAD_CONTROL_COUNT, PAD_L, PAD_R, PAD_SELECT };

/* A binding's glyphs (modifier, plus, control) from x, centred on cy, height h.
 * Returns the width. */
static float draw_binding(int b, float x, float cy, float h)
{
    if (!b) {
        char t[32];
        text_upper(t, tr("Not set"), sizeof(t));
        return art_text(ART_FONT_SMALL, x, cy - 7.0f, 1.0f, ART_LEFT, 0xFF606060u, t);
    }
    float x0 = x;
    int mod = PAD_BIND_MOD(b);
    if (mod > 0 && mod < PAD_MOD_COUNT) {
        int g = glyph_of(mod_controls[mod]);
        float k = h / art_sprite_h(g);
        art_sprite_at(g, x, cy - h * 0.5f, k, 0xFFFFFFFFu);
        x += art_sprite_w(g) * k + 2.0f;
        art_sprite_at(ART_PLUS, x, cy - 3.0f, 0.75f, 0xFF202020u);
        x += 8.0f;
    }
    int g = glyph_of((PadControl)PAD_BIND_CONTROL(b));
    float k = h / art_sprite_h(g);
    art_sprite_at(g, x, cy - h * 0.5f, k, 0xFFFFFFFFu);
    x += art_sprite_w(g) * k;
    return x - x0;
}

static float list_y(void) { return (float)(int32_t)RD32(AV_LABELS + EL_Y); }

/* The Vita, with the controls bound to something dotted and the selected
 * action's controls ringed in red, and its name and buttons below. */
static void draw_diagram(const Page *pg)
{
    const float fx = 320.0f + PAGE_DX, fy = list_y() + 6.0f, fs = 0.94f;
    float rw = art_sprite_w(ART_VITA_REAR) * fs, rx = fx + (art_sprite_w(ART_VITA_FRONT) * fs - rw) * 0.5f;
    float ry = fy + art_sprite_h(ART_VITA_FRONT) * fs + 22.0f;
    char t[64];
    int sel_action = pg->rows[pg->cur].kind == ROW_BIND ? pg->rows[pg->cur].index : -1;
#if defined(__vita__)
    /* the drawing of the Vita: only on the Vita (a desktop controller is another shape) */
    art_sprite_at(ART_VITA_FRONT, fx, fy, fs, 0xFFFFFFFFu);
    art_sprite_at(ART_VITA_REAR, rx, ry, fs, 0xFFFFFFFFu);
    text_upper(t, tr("Rear"), sizeof(t));
    art_text(ART_FONT_SMALL, rx + rw * 0.5f, ry - 15.0f, 0.9f, ART_CENTER, 0xFF303030u, t);
    for (int a = 0; a < pad_action_count(); a++) {
        int b = g_settings.bind[a];
        if (!b)
            continue;
        PadControl parts[2] = { (PadControl)PAD_BIND_CONTROL(b), PAD_CONTROL_COUNT };
        int mod = PAD_BIND_MOD(b);
        if (mod > 0 && mod < PAD_MOD_COUNT)
            parts[1] = mod_controls[mod];
        for (int k = 0; k < 2; k++) {
            if (parts[k] == PAD_CONTROL_COUNT)
                continue;
            static const char *const names[PAD_CONTROL_COUNT] = {
                "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START", "UP", "DOWN", "LEFT",
                "RIGHT", NULL, NULL, NULL, NULL, "REAR_UL", "REAR_UR", "REAR_LL", "REAR_LR", "FRONT_TL",
                "FRONT_TR", "L", "R", "LSTICK", "RSTICK",
            };
            const char *n = names[parts[k]];
            if (!n)
                continue;
            const ArtPoint *pts = !strncmp(n, "REAR", 4) ? menu_art_rear_points : menu_art_front_points;
            float ox = pts == menu_art_rear_points ? rx : fx, oy = pts == menu_art_rear_points ? ry : fy;
            for (const ArtPoint *p = pts; p->name; p++)
                if (!strcmp(p->name, n)) {
                    float x = ox + (float)p->x * fs, y = oy + (float)p->y * fs;
                    if (a == sel_action) {
                        art_sprite(ART_BTN_CIRCLE, x - 11.0f, y - 11.0f, 22.0f, 22.0f, 0x00000000u);
                        /* a red ring: four thin bars would be square; the restart marker's arc
                         * reads as a ring at this size */
                        art_rect(x - 10.0f, y - 10.0f, 20.0f, 2.0f, C_RED);
                        art_rect(x - 10.0f, y + 8.0f, 20.0f, 2.0f, C_RED);
                        art_rect(x - 10.0f, y - 10.0f, 2.0f, 20.0f, C_RED);
                        art_rect(x + 8.0f, y - 10.0f, 2.0f, 20.0f, C_RED);
                    } else {
                        art_rect(x - 2.0f, y - 2.0f, 4.0f, 4.0f, 0xC0B01010u);
                    }
                }
        }
    }
    /* the sticks: what they do */
    const ArtPoint *ls = NULL, *rs = NULL;
    for (const ArtPoint *p = menu_art_front_points; p->name; p++) {
        if (!strcmp(p->name, "LSTICK"))
            ls = p;
        if (!strcmp(p->name, "RSTICK"))
            rs = p;
    }
    if (ls && rs) {
        const char *move = tr("Move"), *look = tr("Look / aim");
        if (g_settings.swap_sticks) {
            const char *t2 = move;
            move = look;
            look = t2;
        }
        text_upper(t, move, sizeof(t));
        art_text(ART_FONT_SMALL, fx + (float)ls->x * fs, fy + art_sprite_h(ART_VITA_FRONT) * fs + 1.0f, 0.85f,
                 ART_CENTER, 0xFF303030u, t);
        text_upper(t, look, sizeof(t));
        art_text(ART_FONT_SMALL, fx + (float)rs->x * fs, fy + art_sprite_h(ART_VITA_FRONT) * fs + 1.0f, 0.85f,
                 ART_CENTER, 0xFF303030u, t);
    }
#else
    (void)rx;
    ry = fy + 40.0f;   /* no drawing: the action's name higher up */
#endif
    /* the selected action, big */
    if (sel_action >= 0) {
        float y = ry + art_sprite_h(ART_VITA_REAR) * fs + 10.0f;
        text_upper(t, action_name(sel_action), sizeof(t));
        art_text(ART_FONT_BIG, fx + art_sprite_w(ART_VITA_FRONT) * fs * 0.5f, y, 1.0f, ART_CENTER, C_RED, t);
        float w = 0;
        /* centred: measure by drawing off screen is not possible; estimate */
        int b = g_settings.bind[sel_action];
        w = b ? (PAD_BIND_MOD(b) ? 60.0f : 26.0f) : 40.0f;
        draw_binding(b, fx + art_sprite_w(ART_VITA_FRONT) * fs * 0.5f - w * 0.5f, y + 32.0f, 22.0f);
    }
}

static void draw_capture(void)
{
    if (capture.action < 0)
        return;
    const float x = 120.0f, y = 170.0f, w = 400.0f, h = 128.0f;
    art_rect(x - 2.0f, y - 2.0f, w + 4.0f, h + 4.0f, C_RED);
    art_rect(x, y, w, h, 0xF0080808u);
    art_sprite_at(ART_SKULL, x + 12.0f, y + 14.0f, 1.2f, 0xFFB01010u);
    char t[96];
    text_upper(t, tr("Press a button for"), sizeof(t));
    art_text(ART_FONT_SMALL, x + w * 0.5f + 20.0f, y + 18.0f, 1.0f, ART_CENTER, C_WHITE, t);
    text_upper(t, action_name(capture.action), sizeof(t));
    art_text(ART_FONT_BIG, x + w * 0.5f + 20.0f, y + 38.0f, 1.3f, ART_CENTER, C_RED, t);
    art_text(ART_FONT_SMALL, x + w * 0.5f + 20.0f, y + 74.0f, 0.82f, ART_CENTER, 0xFFB0B0B0u,
             tr("Hold L, R or SELECT with a button for a combination."));
    /* the time left */
    uint64_t gone = now_us() - capture.since_us;
    float left = gone >= CAPTURE_TIMEOUT_US ? 0.0f : 1.0f - (float)gone / (float)CAPTURE_TIMEOUT_US;
    art_rect(x + 60.0f, y + h - 18.0f, (w - 80.0f) * left, 4.0f, C_RED);
}

/* Draw the page's art for this frame (game thread, queued for the present). */
static void draw_page(void)
{
    if (active < 0)
        return;
    Page *pg = &pages[active];
    int vis = visible_rows(pg);
    const float ly = list_y();
    /* page icon beside the title */
    /* scroll markers */
    if (pg->top > 0)
        art_sprite_at(ART_ARROW_UP, 52.0f + PAGE_DX, ly - 11.0f, 0.9f, 0xFFFFFFFFu);
    if (pg->top + vis < pg->nrows)
        art_sprite_at(ART_ARROW_DOWN, 52.0f + PAGE_DX, ly + (float)(vis * ROW_PITCH) + 2.0f, 0.9f, 0xFFFFFFFFu);
    int waiting = 0;
    for (int w = 0; w < vis; w++) {
        const Row *r = &pg->rows[pg->top + w];
        float cy = ly + (float)(w * ROW_PITCH) + 10.0f;
        if (r->kind == ROW_OPTION && settings_option(r->index)->restart) {
            /* restart-only: a faint marker; bright once a change waits for the start */
            int w8 = settings_waits_restart(settings_option(r->index));
            art_sprite_at(ART_RESTART, pg->kind == PAGE_BINDINGS ? 318.0f + PAGE_DX : restart_x(), cy - 7.0f, 1.0f,
                          w8 ? 0xFFFFFFFFu : 0x50FFFFFFu);
            waiting |= w8;
        }
        if (r->kind == ROW_BIND)
            draw_binding(g_settings.bind[r->index], 272.0f + PAGE_DX, cy, 18.0f);
    }
    for (int i = 0; i < pg->nrows && !waiting; i++)
        waiting = pg->rows[i].kind == ROW_OPTION && settings_waits_restart(settings_option(pg->rows[i].index));
    if (pg->kind == PAGE_BINDINGS)
        draw_diagram(pg);
    float foot = ly + (float)(vis * ROW_PITCH) + 16.0f;
    if (pg->kind == PAGE_RESTART) {
        /* what changed: name, the value now -> the value at the next start */
        float y = ly + (float)(vis * ROW_PITCH) + 22.0f;
        art_text(ART_FONT_SMALL, 52.0f + PAGE_DX, y, 1.0f, ART_LEFT, C_TEXT, tr("Some changes apply when the game starts again."));
        y += 22.0f;
        for (int i = 0; i < settings_count() && y < 440.0f; i++) {
            SettingOption *o = settings_option(i);
            if (!settings_shown(o) || !settings_waits_restart(o))
                continue;
            char name[64], now[VALUE_LEN], next[VALUE_LEN];
            text_upper(name, tr(o->label), sizeof(name));
            int keep = o->pending;
            o->pending = *o->value;
            value_text_of(o, now, sizeof(now));
            o->pending = keep;
            value_text_of(o, next, sizeof(next));
            art_sprite_at(ART_RESTART, 52.0f + PAGE_DX, y + 1.0f, 0.9f, 0xFFFFFFFFu);
            art_text(ART_FONT_SMALL, 70.0f + PAGE_DX, y, 1.0f, ART_LEFT, C_TEXT, name);
            art_text(ART_FONT_SMALL, 420.0f + PAGE_DX, y, 1.0f, ART_RIGHT, 0xFF606060u, now);
            art_text(ART_FONT_SMALL, 436.0f + PAGE_DX, y, 1.0f, ART_LEFT, C_TEXT, "\xBB");
            art_text(ART_FONT_SMALL, 452.0f + PAGE_DX, y, 1.0f, ART_LEFT, C_RED, next);
            y += 18.0f;
        }
    } else if (waiting) {
        if (foot > 446.0f)
            foot = 446.0f;
        art_sprite_at(ART_RESTART, 52.0f + PAGE_DX, foot + 1.0f, 1.0f, 0xFFFFFFFFu);
        art_text(ART_FONT_SMALL, 72.0f + PAGE_DX, foot, 1.0f, ART_LEFT, C_RED, tr("Restart the game to apply"));
    }
    draw_capture();
}

/* ---- the window over the page's rows ------------------------------------- */

/* The list moves its selection itself (Up/Down, the mouse); the window follows:
 * at its last row with more below it scrolls one row (the selection stays one
 * row from the edge), the same at the top; a wrap from the last row to the
 * first (or back) shows the page's first (last) rows. */
static void follow_selection(Ctx *c)
{
    Page *pg = &pages[active];
    int vis = visible_rows(pg);
    int sel = (int)RD32(AV_LABELS + LIST_SEL);
    if (sel < 0 || sel >= vis)
        return;
    int was = pg->cur - pg->top;
    int top = pg->top;
    if (sel == 0 && was == vis - 1 && vis > 1) {
        top = 0;                                   /* wrapped down */
    } else if (sel == vis - 1 && was == 0 && vis > 1 && pg->nrows > vis) {
        top = pg->nrows - vis;                     /* wrapped up */
    } else if (sel == vis - 1 && top + vis < pg->nrows) {
        top++;
        sel--;
    } else if (sel == 0 && top > 0) {
        top--;
        sel++;
    }
    pg->cur = top + sel;
    if (top != pg->top) {
        pg->top = top;
        fill_rows();
    }
    if (sel != (int)RD32(AV_LABELS + LIST_SEL))
        select_row(c, AV_LABELS, sel);
}

/* ---- the game's own pages, centred like ours --------------------------- */

/* CONFIGURE COMMANDS (screen 0x74E8F0, its input f_00487A00): two columns of
 * actions, each with its two keys, and below them the mouse's Y axis and its
 * sensitivity. The game puts them at x 5, 175, 245, 325, 495, 565 (the last
 * one 80 wide, to 645: past the screen) whatever the text; longer languages
 * run into the next column (Brazilian Portuguese's ESPACO into the second
 * key). Laid out again every frame from the widest row of each column, by the
 * game's own measure (0x00518520), the block in the middle of the 640. */
#define CC_SCREEN 0x74E8F0u
#define F_TEXT_CENTRE_X 0x518520u   /* eax = a line: (clip width - its width) / 2 */
#define FONT_CUR 0x913CA8u
#define FONT_DEFAULT 0x913CACu
#define FONT_TABLE 0x913C88u
#define CLIP_X 0x91325Cu
#define CLIP_Y 0x913260u
#define CLIP_W 0x913264u
#define EL_FONT 0x4Cu
#define EL_SOURCE 0x64u
#define LIST_TEXT_PAD 10            /* a list's text from its x (CONFIGURE COMMANDS' lists) */
static const uint32_t cc_cols[7] = { 0x74BF40u, 0x74C3D8u, 0x74C870u, 0x74CD00u, 0x74D198u, 0x74D630u,
                                     0x74E3E0u /* CC_SETTING: measured too */ };
#define CC_TOGGLE 0x74DAC0u         /* "Y axis", "Restore defaults": under the first actions */
#define CC_VALUE 0x74DF50u          /* NORMAL / INVERTED with its arrows: under the first keys */
#define CC_SETTING 0x74E3E0u        /* "Sensitivity": under the second actions */
#define CC_SETVAL 0x74E870u         /* its value with arrows: under the second keys */

/* The widest text the game drew last frame in each column, seen by
 * menu_options_text_seen (the key columns' texts are made as they are drawn:
 * no rows to measure beforehand). */
static int32_t cc_seen[7], cc_last[7];
static uint64_t cc_shown_us;        /* CONFIGURE COMMANDS' input ran last */

/* A text's width in the game's font (index font, as its text drawing takes it),
 * by its own measure. */
static int32_t text_width(Ctx *c, uint32_t esp, uint32_t str, int32_t font_arg)
{
    const uint32_t font = font_arg >= 0 && font_arg < 8 ? RD32(FONT_TABLE + 4u * (uint32_t)font_arg) : RD32(FONT_DEFAULT);
    if (!font || !str)
        return 0;
    const uint32_t old_font = RD32(FONT_CUR), old_sp = c->r[4];
    WR32(FONT_CUR, font);
    c->r[4] = (esp - 0x200u) & ~15u;
    c->r[0] = str;
    const int32_t w = (int32_t)RD32(CLIP_W) - 2 * (int32_t)guest_call(c, F_TEXT_CENTRE_X, 0, NULL);
    c->r[4] = old_sp;
    WR32(FONT_CUR, old_font);
    return w;
}

/* pun_text (hud_anchor.c): the game draws a text (x, y, string, font). On
 * CONFIGURE COMMANDS, its width goes to the column it is in. */
void menu_options_text_seen(Ctx *c, uint32_t esp)
{
    if (!cc_shown_us || now_us() - cc_shown_us > 100000u)
        return;
    const int32_t x = (int32_t)RD32(esp + 4u) + (int32_t)RD32(CLIP_X);
    const int32_t y = (int32_t)RD32(esp + 8u) + (int32_t)RD32(CLIP_Y);
    const uint32_t str = RD32(esp + 12u);
    for (int i = 0; i < 7; i++) {
        const int32_t x0 = (int32_t)RD32(cc_cols[i] + EL_X), w0 = (int32_t)RD32(cc_cols[i] + EL_W);
        const int32_t y0 = (int32_t)RD32(cc_cols[i] + EL_Y), h0 = (int32_t)RD32(cc_cols[i] + EL_H);
        if (x >= x0 && x < x0 + w0 && y >= y0 && y < y0 + h0) {
            const int32_t w = text_width(c, esp, str, (int32_t)RD32(esp + 16u));
            if (w > cc_seen[i])
                cc_seen[i] = w;
            return;
        }
    }
}

static void controls_layout(Ctx *c)
{
    static const int32_t gap[5] = { 24, 16, 32, 24, 16 };   /* after each column */
    int32_t w[6], total = 0, gaps = 0;
    (void)c;
    for (int i = 0; i < 7; i++) {
        /* last frame's widths (a frame without a column's text keeps the one before) */
        if (cc_seen[i] > 0)
            cc_last[i] = cc_seen[i];
        cc_seen[i] = 0;
    }
    for (int i = 0; i < 6; i++) {
        w[i] = cc_last[i];
        if (w[i] <= 0)
            return;   /* not seen yet: the game's layout this frame */
        total += w[i];
    }
    for (int i = 0; i < 5; i++)
        gaps += gap[i];
    /* the gaps shrink (to a third) if the text needs the room; the margins at least 8 */
    const int32_t room = 640 - 16 - total;
    const float k = gaps <= room ? 1.0f : room <= gaps / 3 ? 1.0f / 3.0f : (float)room / (float)gaps;
    int32_t x[6], used = total;
    for (int i = 0; i < 5; i++)
        used += (int32_t)((float)gap[i] * k);
    x[0] = (640 - used) / 2;
    for (int i = 1; i < 6; i++)
        x[i] = x[i - 1] + w[i - 1] + (int32_t)((float)gap[i - 1] * k);
    for (int i = 0; i < 6; i++) {
        const int32_t right = i < 5 ? x[i + 1] : x[i] + w[i] + LIST_TEXT_PAD;
        WR32(cc_cols[i] + EL_X, (uint32_t)(x[i] - LIST_TEXT_PAD));
        WR32(cc_cols[i] + EL_W, (uint32_t)(right - x[i] + LIST_TEXT_PAD));
    }
    /* the row below, each under its column as the game has it: the Y axis's value
     * (its arrows at its ends) 140 wide as the game's, "Sensitivity" after it, its
     * value (80) after that text, inside the right margin */
    const int32_t vx = x[1] - LIST_TEXT_PAD, vw = 140;
    const int32_t sx = x[3] - LIST_TEXT_PAD > vx + vw + 4 ? x[3] - LIST_TEXT_PAD : vx + vw + 4;
    int32_t svx = x[4] - LIST_TEXT_PAD;
    if (cc_last[6] > 0 && svx < sx + LIST_TEXT_PAD + cc_last[6] + 6)
        svx = sx + LIST_TEXT_PAD + cc_last[6] + 6;
    if (svx > 640 - (640 - used) / 2 - 80 + LIST_TEXT_PAD)
        svx = 640 - (640 - used) / 2 - 80 + LIST_TEXT_PAD;
    WR32(CC_TOGGLE + EL_X, (uint32_t)(x[0] - LIST_TEXT_PAD));
    WR32(CC_VALUE + EL_X, (uint32_t)vx);
    WR32(CC_VALUE + EL_W, (uint32_t)vw);
    WR32(CC_SETTING + EL_X, (uint32_t)sx);
    WR32(CC_SETVAL + EL_X, (uint32_t)svx);
    WR32(CC_SETVAL + EL_W, 80u);
}

/* PATCHES f_00487A00: CONFIGURE COMMANDS' input (event, screen), every frame it
 * is shown: its columns laid out, then the game's code. */
int pun_menu_controls_input(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    (void)eax;
    (void)ret;
    if (RD32(esp + 8u) == CC_SCREEN) {
        if (!cc_shown_us || now_us() - cc_shown_us > 150000u)
            memset(cc_last, 0, sizeof(cc_last));   /* opened anew: its texts measured again */
        cc_shown_us = now_us();
        controls_layout(c);
    }
    return 0;
}

/* AUDIO/VIDEO (the game's own, no page of ours on it): its values where our
 * pages have theirs, the labels from PAGE_L, the same margins. */
static void av_layout(void)
{
    const uint32_t right = (uint32_t)(restart_x() - 8.0f);
    WR32(AV_LABELS + EL_X, PAGE_L - LABEL_PAD);
    WR32(AV_VALUES + EL_X, right - 224u);
    WR32(AV_VALUES + EL_W, 224);
}

/* ---- OPTIONS ------------------------------------------------------------- */

static void open_page(Ctx *c, int p)
{
    page_enter(p);
    uint32_t ingame = call(c, F_IN_GAME, 0, NULL) & 0xFFu;
    uint32_t a[3] = { 0xEu, 0u, ingame };
    thiscall(c, F_OPEN_SCREEN, OP_SCREEN, 3, a);
    select_row(c, AV_LABELS, pages[p].cur - pages[p].top);
}

/* PATCHES f_00486FE0: OPTIONS' input (every frame it is shown). Our rows go in,
 * a page left is put away (its screen has faded out by now), the row it came
 * from is selected again when OPTIONS opens anew, and Esc with restart-only
 * changes waiting offers to restart; otherwise the game's code runs on. */
int pun_menu_options_input(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    init_once();
    /* OPTIONS' handler also runs while it fades out to a page: only a page
     * that was left is put away */
    if (closing)
        page_leave();
    op_layout();
    uint64_t t = now_us();
    int reopened = op_seen_us && t - op_seen_us > 150000u;
    op_seen_us = t;
    if (reopened && op_row_last >= 0 && op_row_last < n_op_entries &&
        (int)RD32(OP_LIST + LIST_SEL) != op_row_last)
        select_row(c, OP_LIST, op_row_last);
    if (call(c, F_BUSY, 0, NULL) & 0xFFu)
        return 0;
    if (close_options) {
        /* LATER on the restart page: OPTIONS' own way out, from OPTIONS */
        close_options = 0;
        c->r[4] = esp;
        *ret = ((uint64_t)(esp + 4u) << 32) | eax;
        uint32_t ingame = call(c, F_IN_GAME, 0, NULL) & 0xFFu;
        uint32_t a[1] = { ingame ? 0u : OPTIONS_MOVIE };
        thiscall(c, F_CLOSE_MENU, OP_SCREEN, 1, a);
        rt_log("menu: restart later, out of OPTIONS");
        return 1;
    }
    uint32_t ev = RD32(esp + 4u);
    if (settings_restart_needed() && restart_signature() != restart_sig_asked && key(c, ev, DIK_ESCAPE)) {
        restart_sig_asked = restart_signature();
        c->r[4] = esp;
        *ret = ((uint64_t)(esp + 4u) << 32) | eax;
        sound(c, SND_MOVE);
        open_page(c, RESTART_PAGE);
        rt_log("menu: restart offered");
        return 1;
    }
    return 0;
}

/* BLOCK_HOOKS 0x004870B4: OPTIONS row eax was chosen. The game's rows open its
 * screens (by their number: a row may be left out), ours open AUDIO/VIDEO as a
 * page; continue at 0x00487149 (the handler's return). */
int pun_menu_options_chosen(Ctx *c)
{
    int row = (int)c->r[0];
    if (!ready || row < 0 || row >= n_op_entries) {
        page_leave();
        return 0;
    }
    op_row_last = row;
    if (op_entries[row].game >= 0) {
        page_leave();
        uint32_t ingame = call(c, F_IN_GAME, 0, NULL) & 0xFFu;
        uint32_t a[3] = { 0xCu + (uint32_t)op_entries[row].game, 0u, ingame };
        thiscall(c, F_OPEN_SCREEN, OP_SCREEN, 3, a);
        return 1;
    }
    open_page(c, op_entries[row].page);
    return 1;
}

/* Leave the page for OPTIONS (its content stays until the screen is gone). */
static void leave_page(Ctx *c, uint32_t ev)
{
    uint32_t a[4] = { ev, AV_SCREEN, 0, 0xFFFFFFFFu };
    sound(c, SND_BACK);
    closing = 1;
    if (op_row_last >= 0)
        select_row(c, OP_LIST, op_row_last);
    call(c, F_LEAVE, 4, a);
}

/* LATER on the restart page: back to OPTIONS, which then goes out as its own
 * Esc does (to the main menu with its movie, or the game's pause menu). */
static void leave_options(Ctx *c, uint32_t ev)
{
    close_options = 1;
    leave_page(c, ev);
}

/* PATCHES f_0047E320: AUDIO/VIDEO's input, while one of our pages is shown
 * (the game's own code otherwise). Called (event, screen), cdecl. */
int pun_menu_av_input(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    (void)ecx;
    if (RD32(esp + 8u) != AV_SCREEN)
        return 0;
    if (active < 0) {
        av_layout();
        return 0;
    }
    c->r[4] = esp;
    uint32_t ev = RD32(esp + 4u);
    Page *pg = &pages[active];
    *ret = ((uint64_t)(esp + 4u) << 32) | eax;
    page_layout();
    art_space(640, 480);
    /* During the screen's transitions no input (as the game's handler) and no
     * art: the game's paper slides and fades, the art would stay. It fades in
     * once the screen has settled. */
    static uint64_t settled_us;
    if (call(c, F_BUSY, 0, NULL) & 0xFFu) {
        settled_us = 0;
        return 1;
    }
    if (!settled_us)
        settled_us = now_us();
    art_fade((float)(now_us() - settled_us) / 150000.0f);

    /* A button being captured for an action: nothing else until it comes. */
    if (capture.action >= 0) {
        int b = 0, r = pad_capture_take(&b);
        if (r > 0) {
            pad_bind(capture.action, b);
            sound(c, SND_RIGHT);
            capture.action = -1;
        } else if (key(c, ev, DIK_ESCAPE) || now_us() - capture.since_us > CAPTURE_TIMEOUT_US) {
            pad_capture_stop();
            sound(c, SND_BACK);
            capture.action = -1;
            rt_log("controls: capture cancelled");
        }
        draw_page();
        return 1;
    }

    follow_selection(c);

    /* The mouse: a row under the pointer is selected; a click on a value or its
     * arrows changes it. */
    WR32(out_args, 0xFFFFFFFFu);
    WR32(out_args + 4u, 0xFFFFFFFFu);
    WR32(out_args + 8u, 0xFFFFFFFFu);
    uint32_t m[4] = { out_args, out_args + 4u, out_args + 8u, 0 };
    uint32_t hit = thiscall(c, F_MOUSE, AV_SCREEN, 4, m);
    int32_t act = (int32_t)RD32(out_args), row = (int32_t)RD32(out_args + 4u), arrow = (int32_t)RD32(out_args + 8u);
    int activate = 0;
    if (row > -1 && row < visible_rows(pg)) {
        sound(c, SND_MOVE);
        select_row(c, AV_LABELS, row);
        pg->cur = pg->top + row;
        if (hit == AV_LABELS && pg->rows[pg->cur].kind != ROW_OPTION)
            activate = 1;
        else if (hit == AV_VALUES && arrow == -1)
            arrow = 1;
        else if (hit != AV_VALUES)
            arrow = -1;
    }
    if (key(c, ev, DIK_ESCAPE) || act == 0) {
        if (pg->kind == PAGE_RESTART) {
            leave_options(c, ev);
        } else {
            leave_page(c, ev);
        }
        draw_page();
        return 1;
    }
    int dir = 0;
    int enter = key(c, ev, DIK_RETURN);
    if (key_repeat(c, ev, DIK_RIGHT) || pad_dir(c, ev, 3) || arrow == 1)
        dir = 1;
    else if (key_repeat(c, ev, DIK_LEFT) || pad_dir(c, ev, 2) || arrow == 0)
        dir = -1;
    const Row *r = &pg->rows[pg->cur];
    if (enter || activate) {
        switch (r->kind) {
        case ROW_RESTORE:
            if (pg->kind == PAGE_BINDINGS) {
                pad_apply_preset(PAD_PRESET_DEFAULT);
            } else {
                for (int i = 0; i < pg->nrows; i++)
                    if (pg->rows[i].kind == ROW_OPTION) {
                        SettingOption *o = settings_option(pg->rows[i].index);
                        if (o->value == &g_settings.control_preset)
                            pad_apply_preset(o->def);
                        else
                            settings_set(o, o->def);
                    }
            }
            sound(c, SND_RIGHT);
            fill_rows();
            break;
        case ROW_BIND:
            capture.action = r->index;
            capture.since_us = now_us();
            pad_capture_start();
            sound(c, SND_MOVE);
            rt_log("controls: waiting for the button of %s", pad_action_key(r->index));
            break;
        case ROW_RESTART_NOW:
            sound(c, SND_RIGHT);
            rt_log("menu: restart now");
            settings_save();
            platform_restart();
            break;
        case ROW_RESTART_LATER:
            leave_options(c, ev);
            break;
        default:
            if (enter && !dir)
                dir = 1;
            break;
        }
    }
    if (dir && r->kind == ROW_OPTION) {
        SettingOption *o = settings_option(r->index);
        if (step_option(o, dir))
            sound(c, dir > 0 ? SND_RIGHT : SND_LEFT);
        else
            sound(c, SND_NO);
        fill_rows();
    }
    draw_page();
    art_fade(1.0f);
    return 1;
}

/* ---- the menus' key help with the controller's buttons ------------------- */

/* PATCHES f_00479170: a screen draws its key help ("ENTER: SELECT", "ESC:
 * BACK", "ARROW KEYS: CHANGE": per line a DirectInput key code at +0x68 and a
 * string-table slot at +0x6C, count +0x64, shown when +0x80). With the
 * controller (always on the Vita) the key names become its buttons, as they
 * act in the menus (pad_input.c: cross accepts, circle goes back, the d-pad
 * moves, L/R page), drawn with the game's words beside them. thiscall
 * (screen, float), ret 4. Only for the screens' own call (from f_0048B5xx). */
#define HELP_FROM_SCREEN 0x48B611u
int pun_menu_help_draw(Ctx *c, uint32_t esp, uint32_t ecx, uint32_t eax, uint64_t *ret)
{
    if (!pad_show_buttons() || RD32(esp) != HELP_FROM_SCREEN)
        return 0;
    c->r[4] = esp;
    *ret = ((uint64_t)(esp + 8u) << 32) | eax;
    if (!g_mem[ecx + 0x80u] || (call(c, F_BUSY, 0, NULL) & 0xFFu))
        return 1;   /* hidden, or the screen moving: nothing (the art would not move with it) */
    int n = (int)RD32(ecx + SCREEN_HELP_COUNT);
    uint32_t codes = RD32(ecx + 0x68u), texts = RD32(ecx + 0x6Cu);
    art_space(640, 480);
    float y = 30.0f;
    for (int i = 0; i < n && i < 4; i++) {
        int32_t code = (int32_t)RD32(codes + (uint32_t)i * 4u);
        uint32_t slot = RD32(texts + (uint32_t)i * 4u);
        const char *word = slot && RD32(slot) ? (const char *)(g_mem + RD32(slot)) : "";
        int g1 = -1, g2 = -1;
        switch (code) {
        case 0x1C: g1 = ART_BTN_CROSS; break;           /* Enter */
        case 0x01: g1 = ART_BTN_CIRCLE; break;          /* Esc */
        case 0xCB: g1 = ART_BTN_LEFT; g2 = ART_BTN_RIGHT; break;   /* the arrow keys */
        case 0xC9: g1 = ART_BTN_L; break;               /* PgUp */
        case 0xD1: g1 = ART_BTN_R; break;               /* PgDn */
        case 0x0E: g1 = ART_BTN_SQUARE; break;          /* Backspace */
        case 0x08: case 0x09: case 0x0A: case 0x0B: g1 = ART_BTN_DPAD; break;
        default: break;
        }
        char t[64];
        text_upper(t, word, sizeof(t));
        float x = 610.0f;
        x -= art_text(ART_FONT_SMALL, x, y, 1.0f, ART_RIGHT, C_HINT, t) + 5.0f;
        if (g2 >= 0) {
            art_sprite_at(g2, x - 16.0f, y - 1.0f, 0.68f, 0xFFFFFFFFu);
            x -= 18.0f;
        }
        if (g1 >= 0)
            art_sprite_at(g1, x - 16.0f, y - 1.0f, 0.68f, 0xFFFFFFFFu);
        y += 20.0f;
    }
    return 1;
}
