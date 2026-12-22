/* PS Vita start-up screen: the port's version and the update check, drawn straight
 * into the boot picture's display buffer (platform_vita.c) before vitaGL and the game
 * start.
 *
 * The port's version goes in the bottom right corner and stays for as long as the boot
 * picture does. Then, unless punisher.cfg says update_check=0, a check for a newer release
 * runs in the background (vita_update.c); a semi-transparent panel over the picture tells
 * what is going on: checking, a new version (X: install, O: skip), the download with a
 * progress bar, the installation, or what went wrong. When nothing is found within about
 * three seconds (no network, a slow one) the game starts as usual. After an update the
 * result that updater.bin left is shown once.
 *
 * Installing needs HENkaku's "Enable Unsafe Homebrew": without it a new version is only
 * announced, with how to turn it on. When the Vita refuses to start updater.bin, the game
 * says so and closes on a button press rather than starting in that state.
 *
 * Text: two sizes of Oswald (SIL Open Font License, platform/vita/fonts), turned into
 * 8-bit alpha glyphs by tools/make_vita_boot_font.py and packed as app0:font/.
 *
 * Ported from the author's OpenMoHAA Vita port (code/sys/vita_bootui.c there),
 * relicensed by its author under this repository's license (GPL-3.0). */
#if defined(__vita__)
#include "vita_bootui.h"
#include "vita_update.h"
#include "runtime.h"

#include <psp2/apputil.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/system_param.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PUN_PORT_VERSION
#define PUN_PORT_VERSION "0.0.0"
#endif

#define FB_W 960
#define FB_H 544
#define PANEL_W 720
#define PANEL_X ((FB_W - PANEL_W) / 2)
#define PANEL_BOTTOM (FB_H - 36)
#define PAD 22
#define TEXT_W (PANEL_W - 2 * PAD)
#define CHECK_WAIT_MS 3000   /* the longest the boot waits for the check */
#define CFG_PATH "ux0:data/punisher/punisher.cfg"
#define LOG_PATH "ux0:data/punisher/update/update.log"
#define NOTES_PATH "app0:notes/whatsnew.txt"
#define NOTES_SEEN_PATH "ux0:data/punisher/notes_seen.txt"
#define NOTES_WAIT_MS 8000

#define ANY_BUTTON (SCE_CTRL_SELECT | SCE_CTRL_START | SCE_CTRL_UP | SCE_CTRL_RIGHT | SCE_CTRL_DOWN | SCE_CTRL_LEFT | \
                    SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_TRIANGLE | SCE_CTRL_CIRCLE | SCE_CTRL_CROSS | \
                    SCE_CTRL_SQUARE)
#define RGB(r, g, b) (0xFF000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
#define C_TEXT RGB(0xF2, 0xF2, 0xF2)
#define C_DIM RGB(0xA8, 0xAE, 0xB4)
#define C_ACCENT RGB(0xF0, 0xB0, 0x40)
#define C_ERROR RGB(0xFF, 0x80, 0x70)
#define C_OK RGB(0x80, 0xE0, 0x90)

typedef struct __attribute__((packed)) {   /* 14 bytes, as in the file */
    uint16_t w, h;
    int16_t x, y;
    uint16_t advance;
    uint32_t offset;
} Glyph;

typedef struct {
    Glyph glyph[224];
    unsigned char *bits;
    int line_h, ascent;
} Font;

static Font s_big, s_small;
static uint32_t *s_screen;   /* the picture on display */
static uint32_t *s_bg;       /* the picture without the panel */
static uint32_t *s_fb;       /* where the panel is put together, off screen */
static int s_dirty_y0 = FB_H, s_dirty_y1;   /* rows the panel covers on screen */
static int s_check_started;                 /* vita_bootui_start_check ran the check */

/* ---- font ---------------------------------------------------------------- */

static int font_load(Font *f, const char *path)
{
    FILE *fp = fopen(path, "rb");
    unsigned char hdr[8];
    uint32_t size = 0;
    if (!fp)
        return 0;
    int ok = fread(hdr, 1, 8, fp) == 8 && !memcmp(hdr, "VBF1", 4) &&
             fread(f->glyph, sizeof(Glyph), 224, fp) == 224 && fread(&size, 4, 1, fp) == 1 &&
             (f->bits = malloc(size)) != NULL && fread(f->bits, 1, size, fp) == size;
    fclose(fp);
    if (!ok) {
        free(f->bits);
        f->bits = NULL;
        return 0;
    }
    f->line_h = hdr[4] | hdr[5] << 8;
    f->ascent = hdr[6] | hdr[7] << 8;
    return 1;
}

static int text_width(const Font *f, const char *s)
{
    int w = 0;
    for (; *s; s++) {
        unsigned c = (unsigned char)*s;
        if (c >= 32)
            w += f->glyph[c - 32].advance;
    }
    return w;
}

static uint32_t blend(uint32_t d, uint32_t c, int a)
{
    int dr = d & 0xFF, dg = d >> 8 & 0xFF, db = d >> 16 & 0xFF;
    int r = c & 0xFF, g = c >> 8 & 0xFF, b = c >> 16 & 0xFF;
    return RGB(dr + (r - dr) * a / 255, dg + (g - dg) * a / 255, db + (b - db) * a / 255);
}

/* Latin-1 text, alpha-blended into dst at x, y (top of the line). */
static void text_draw(uint32_t *dst, const Font *f, int x, int y, const char *s, uint32_t colour)
{
    for (; *s; s++) {
        unsigned c = (unsigned char)*s;
        if (c < 32)
            continue;
        const Glyph *g = &f->glyph[c - 32];
        for (int gy = 0; gy < g->h; gy++) {
            int py = y + g->y + gy;
            if (py < 0 || py >= FB_H)
                continue;
            for (int gx = 0; gx < g->w; gx++) {
                int px = x + g->x + gx, a = f->bits[g->offset + gy * g->w + gx];
                if (a && px >= 0 && px < FB_W)
                    dst[py * FB_W + px] = blend(dst[py * FB_W + px], colour, a);
            }
        }
        x += g->advance;
    }
}

/* Lines no wider than the panel, cut at spaces, centred. Returns the next y; draw = 0
 * only measures. */
static int text_wrapped(const Font *f, int y, const char *text, uint32_t colour, int draw)
{
    char line[256];
    while (*text) {
        int n = 0, cut = 0;
        while (text[n] && text[n] != '\n' && n < (int)sizeof(line) - 1) {
            line[n] = text[n];
            line[n + 1] = 0;
            if (text_width(f, line) > TEXT_W)
                break;
            if (text[n] == ' ')
                cut = n;
            n++;
        }
        if (text[n] && text[n] != '\n' && cut)
            n = cut;
        memcpy(line, text, (size_t)n);
        line[n] = 0;
        if (draw)
            text_draw(s_fb, f, (FB_W - text_width(f, line)) / 2, y, line, colour);
        y += f->line_h;
        text += n;
        if (*text == '\n')
            text++;
        while (*text == ' ')
            text++;
    }
    return y;
}

/* ---- screen -------------------------------------------------------------- */

/* A rounded rectangle, colour c at alpha a (0-255), blended into s_fb. */
static void panel_rect(int x0, int y0, int w, int h, uint32_t c, int a, int radius)
{
    for (int y = y0; y < y0 + h; y++) {
        int inset = 0;
        int dy = y < y0 + radius ? y0 + radius - y : y >= y0 + h - radius ? y - (y0 + h - radius - 1) : 0;
        if (dy > 0) {   /* the corners: skip the pixels outside the circle */
            while (inset < radius && (radius - inset) * (radius - inset) + dy * dy > radius * radius)
                inset++;
        }
        for (int x = x0 + inset; x < x0 + w - inset; x++)
            s_fb[y * FB_W + x] = blend(s_fb[y * FB_W + x], c, a);
    }
}

/* Puts the panel's rows of s_fb on screen right after the vertical blank, and the
 * picture back where an earlier, taller panel was. */
static void present(int y0, int y1)
{
    int from = y0 < s_dirty_y0 ? y0 : s_dirty_y0, to = y1 > s_dirty_y1 ? y1 : s_dirty_y1;
    sceDisplayWaitVblankStart();
    if (to > from)
        memcpy(s_screen + from * FB_W, s_fb + from * FB_W, (size_t)(to - from) * FB_W * 4);
    s_dirty_y0 = y0;
    s_dirty_y1 = y1;
}

static int boot_pt(void);
#define T(en, pt) (boot_pt() ? (pt) : (en))

/* The panel: the version line, a title, an optional detail, a progress bar (progress < 0:
 * none) and a button hint. */
static void show(const char *title, uint32_t title_colour, const char *detail, float progress, const char *hint)
{
    static char last[2400];
    char key[2400];
    if (progress > 1.0f)
        progress = 1.0f;
    /* drawn again only when something changes (the bar: when it grows by a pixel) */
    snprintf(key, sizeof(key), "%s|%s|%d|%s", title ? title : "", detail ? detail : "",
             progress < 0.0f ? -1 : (int)(TEXT_W * progress), hint ? hint : "");
    if (!strcmp(key, last))
        return;
    snprintf(last, sizeof(last), "%s", key);

    int h = s_small.line_h + 6;
    if (title)
        h = text_wrapped(&s_big, h, title, 0, 0);
    if (detail && detail[0])
        h = text_wrapped(&s_small, h + 4, detail, 0, 0);
    if (progress >= 0.0f)
        h += 26;
    if (hint && hint[0])
        h += 10 + s_small.line_h;
    int top = PANEL_BOTTOM - h - 2 * PAD, y = top + PAD;

    memcpy(s_fb, s_bg, (size_t)FB_W * FB_H * 4);
    panel_rect(PANEL_X, top, PANEL_W, PANEL_BOTTOM - top, RGB(0x0A, 0x0D, 0x12), 200, 12);
    panel_rect(PANEL_X + 12, top, PANEL_W - 24, 3, C_ACCENT, 230, 0);

    char head[96];
    snprintf(head, sizeof(head), T("The Punisher for PS Vita  -  version %s", "The Punisher para PS Vita  -  vers\xE3o %s"),
             PUN_PORT_VERSION);
    text_draw(s_fb, &s_small, (FB_W - text_width(&s_small, head)) / 2, y, head, C_DIM);
    y += s_small.line_h + 6;
    if (title)
        y = text_wrapped(&s_big, y, title, title_colour, 1);
    if (detail && detail[0])
        y = text_wrapped(&s_small, y + 4, detail, C_DIM, 1);
    if (progress >= 0.0f) {
        int x0 = PANEL_X + PAD, by = y + 10, done = (int)(TEXT_W * progress);
        panel_rect(x0, by, TEXT_W, 12, RGB(0x30, 0x34, 0x3A), 255, 6);
        if (done >= 12)
            panel_rect(x0, by, done, 12, C_ACCENT, 255, 6);
        y += 26;
    }
    if (hint && hint[0])
        text_draw(s_fb, &s_small, (FB_W - text_width(&s_small, hint)) / 2, y + 10, hint, C_ACCENT);
    present(top, PANEL_BOTTOM);
}

/* The picture as it was, the version in the corner included. */
static void hide(void)
{
    memcpy(s_fb, s_bg, (size_t)FB_W * FB_H * 4);
    present(FB_H, FB_H);
}

static unsigned buttons(void)
{
    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    sceCtrlPeekBufferPositive(0, &pad, 1);
    return pad.buttons;
}

/* Waits for one of the buttons in mask; returns it, or 0 after timeout_ms (0: no
 * timeout). A button still held from an earlier screen (X for "install") must be let go
 * first: only a new press counts. */
static unsigned wait_button(unsigned mask, int timeout_ms)
{
    for (int waited = 0; (buttons() & mask) && waited < 3000; waited += 16)
        sceKernelDelayThread(16 * 1000);
    unsigned prev = buttons();
    for (int waited = 0; !timeout_ms || waited < timeout_ms; waited += 16) {
        unsigned now = buttons(), pressed = now & ~prev & mask;
        if (pressed)
            return pressed;
        prev = now;
        sceKernelDelayThread(16 * 1000);
    }
    return 0;
}

/* key=value from punisher.cfg, or def. */
static void cfg_value(const char *name, char *out, size_t out_size, const char *def)
{
    snprintf(out, out_size, "%s", def);
    FILE *f = fopen(CFG_PATH, "r");
    if (!f)
        return;
    char line[512];
    size_t n = strlen(name);
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, name, n) && line[n] == '=') {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, out_size, "%s", line + n + 1);
        }
    }
    fclose(f);
}

/* ---- what's new ---------------------------------------------------------- */

/* 1 when the system language is Portuguese (Portugal or Brazil). */
static int system_portuguese(void)
{
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    int lang = -1, own;
    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    own = sceAppUtilInit(&init, &boot) >= 0;   /* fails if the game already holds it: still readable */
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) < 0)
        lang = -1;
    if (own)
        sceAppUtilShutdown();
    return lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_PT || lang == SCE_SYSTEM_PARAM_LANG_PORTUGUESE_BR;
}

/* The boot screens' language: the game's (language in punisher.toml: 5 is the
 * port's Brazilian Portuguese), or, before it was ever set, the system's. */
static int boot_pt(void)
{
    static int pt = -1;
    if (pt >= 0)
        return pt;
    pt = -1;
    FILE *f = fopen("ux0:data/punisher/punisher.toml", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            if (strncmp(p, "language", 8))
                continue;
            p += 8;
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p != '=')
                continue;
            pt = atoi(p + 1) == 5;
        }
        fclose(f);
    }
    if (pt < 0)
        pt = system_portuguese();
    return pt;
}
/* UTF-8 to Latin-1 in place (the boot fonts' characters); others become '?'. */
static void utf8_to_latin1(char *s)
{
    unsigned char *in = (unsigned char *)s, *out = in;
    while (*in) {
        unsigned c = *in++;
        if (c >= 0xC0 && c < 0xE0 && (*in & 0xC0) == 0x80) {
            c = (c & 0x1F) << 6 | (*in++ & 0x3F);
        } else if (c >= 0x80) {
            while ((*in & 0xC0) == 0x80)
                in++;
            c = '?';
        }
        *out++ = (unsigned char)(c > 0xFF ? '?' : c);
    }
    *out = 0;
}

/* The [en] or [pt] section of app0:notes/whatsnew.txt, one paragraph a line ('#' lines
 * skipped), into out with '\n' between paragraphs; 0 when there is none. */
static int notes_read(int portuguese, char *out, size_t size)
{
    FILE *f = fopen(NOTES_PATH, "r");
    char line[512];
    int in = 0;
    size_t n = 0;
    if (!f)
        return 0;
    out[0] = 0;
    for (int pass = 0; pass < 2 && !n; pass++) {   /* no [pt]: the English notes */
        const char *want = pass == 0 && portuguese ? "[pt]" : "[en]";
        rewind(f);
        in = 0;
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '#')
                continue;
            if (line[0] == '[') {
                in = !strncmp(line, want, 4);
                continue;
            }
            if (!in || !line[0] || n + strlen(line) + 2 >= size)
                continue;
            n += (size_t)snprintf(out + n, size - n, "%s%s", n ? "\n" : "", line);
        }
        if (!portuguese)
            break;
    }
    fclose(f);
    utf8_to_latin1(out);
    return n > 0;
}

/* Once per version (ux0:data/punisher/notes_seen.txt keeps the last one shown): the notes
 * of this version, in Portuguese when the boot screens are (boot_pt). X, O or START, or 8 s, go on. */
static void show_whatsnew(void)
{
    char seen[32] = "", text[1600], title[96];
    FILE *f = fopen(NOTES_SEEN_PATH, "r");
    if (f) {
        if (fgets(seen, sizeof(seen), f))
            seen[strcspn(seen, "\r\n")] = 0;
        fclose(f);
    }
    if (!strcmp(seen, PUN_PORT_VERSION))
        return;
    const int pt = boot_pt();
    if (!notes_read(pt, text, sizeof(text)))
        return;
    rt_log("notes: what's new in %s shown (%s)", PUN_PORT_VERSION, pt ? "pt" : "en");
    snprintf(title, sizeof(title), pt ? "Novidades da vers\xE3o %s" : "What's new in version %s", PUN_PORT_VERSION);
    show(title, C_ACCENT, text, -1.0f, pt ? "X: continuar" : "X: continue");
    wait_button(SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START, NOTES_WAIT_MS);
    hide();
    if ((f = fopen(NOTES_SEEN_PATH, "w")) != NULL) {
        fprintf(f, "%s\n", PUN_PORT_VERSION);
        fclose(f);
    }
}

/* ---- the check ----------------------------------------------------------- */

static const char *s_err_en, *s_err_pt;

void vita_bootui_set_error(const char *en, const char *pt)
{
    s_err_en = en;
    s_err_pt = pt;
}

void vita_bootui_start_check(void)
{
    char enabled[16], url[256];
    cfg_value("update_check", enabled, sizeof(enabled), "1");
    if (atoi(enabled) == 0)
        return;
    cfg_value("update_url", url, sizeof(url), "");
    VitaUpdate_Check(url);
    s_check_started = 1;
}

/* What updater.bin did, once after an update. */
static void show_install_result(void)
{
    char version[32], error[256], detail[400], text[700];
    int r = VitaUpdate_TakeInstallResult(version, sizeof(version), error, sizeof(error), detail, sizeof(detail));
    if (r > 0) {
        rt_log("update: version %s installed", version);
        snprintf(text, sizeof(text), T("Version %s is installed.", "Vers\xE3o %s instalada."), version);
        show(text, C_OK, T("Settings, saves and game files were kept.", "Configura\xE7\xF5" "es, saves e arquivos do jogo foram mantidos."),
             -1.0f, NULL);
        wait_button(ANY_BUTTON, 2500);
    } else if (r < 0) {
        rt_log("update: install failed: %s (%s)", error, detail);
        /* only a failure while files were replaced (step "install") can leave the game
         * incomplete, and then updater.bin's message says what to do */
        snprintf(text, sizeof(text), T("%s. %sDetails: " LOG_PATH, "%s. %sDetalhes: " LOG_PATH), detail,
                 strncmp(detail, "install", 7) ? T("The installed game still works. ", "O jogo instalado continua funcionando. ")
                                               : "");
        show(error, C_ERROR, text, -1.0f, T("Press any button to continue.", "Aperte qualquer bot\xE3o para continuar."));
        wait_button(ANY_BUTTON, 20000);
    }
}

/* updater.bin did not take over. Whether the Vita is still switching to it is unknown,
 * so the game does not go on starting in that state: it closes after a button press. */
static void launch_failed(void) __attribute__((noreturn));
static void launch_failed(void)
{
    char text[512];
    rt_log("update: %s (%s)", VitaUpdate_Error(), VitaUpdate_ErrorDetail());
    snprintf(text, sizeof(text),
             T("%s. The installed game still works: close it and start it again.",
               "%s. O jogo instalado continua funcionando: feche e abra de novo."),
             VitaUpdate_ErrorDetail());
    show(VitaUpdate_Error(), C_ERROR, text, -1.0f,
         T("Press any button to close the game.", "Aperte qualquer bot\xE3o para fechar o jogo."));
    wait_button(ANY_BUTTON, 0);
    rt_log("update: closing the game after the failed start of updater.bin");
    sceKernelExitProcess(0);
    for (;;)
        sceKernelDelayThread(1000 * 1000);
}

static void run_check(void)
{
    char url[256], text[512];
    vitaUpdateState_t st;
    int shown = 0, installing = 0;

    cfg_value("update_url", url, sizeof(url), "");
    if (!s_check_started)
        VitaUpdate_Check(url);
    /* no network: the check fails at once, nothing is shown */
    for (int t = 0; (st = VitaUpdate_State()) == VU_CHECKING && t < CHECK_WAIT_MS; t += 50) {
        if (t >= 250 && !shown) {
            show(T("Checking for updates...", "Procurando atualiza\xE7\xF5" "es..."), C_TEXT, NULL, -1.0f, NULL);
            shown = 1;
        }
        sceKernelDelayThread(50 * 1000);
    }
    if (st == VU_CHECKING) {
        /* the answer comes too late: it is left to the next start */
        rt_log("update: no answer in %d ms, starting the game", CHECK_WAIT_MS);
        return;
    }
    if (st == VU_UPTODATE) {
        rt_log("update: version %s is the latest", PUN_PORT_VERSION);
        if (shown) {
            show(T("This is the latest version.", "Esta \xE9 a vers\xE3o mais recente."), C_OK, NULL, -1.0f, NULL);
            sceKernelDelayThread(700 * 1000);
        }
        return;
    }
    if (st == VU_AVAILABLE) {
        rt_log("update: version %s is available", VitaUpdate_NewVersion());
        snprintf(text, sizeof(text), T("Version %s is available (you have %s).", "Vers\xE3o %s dispon\xEDvel (voc\xEA tem a %s)."),
                 VitaUpdate_NewVersion(),
                 VitaUpdate_CurrentVersion());
        if (!VitaUpdate_CanInstall()) {
            /* updater.bin could neither be started nor write the game's folder */
            rt_log("update: Unsafe Homebrew is off, the update is not offered");
            show(text, C_TEXT,
                 T("Updates need \"Enable Unsafe Homebrew\" in Settings > HENkaku Settings. Turn it on and start "
                   "the game again to install.",
                   "Atualiza\xE7\xF5" "es precisam de \"Enable Unsafe Homebrew\" em Settings > HENkaku Settings. Ligue e "
                   "abra o jogo de novo para instalar."),
                 -1.0f, T("Press any button to continue.", "Aperte qualquer bot\xE3o para continuar."));
            wait_button(ANY_BUTTON, 15000);
            return;
        }
        show(text, C_TEXT, T("Settings, saves and game files are kept.", "Configura\xE7\xF5" "es, saves e arquivos do jogo s\xE3o mantidos."),
             -1.0f, T("X: install      O: skip", "X: instalar      O: pular"));
        /* update_auto=1 (for testing) installs without asking */
        cfg_value("update_auto", url, sizeof(url), "0");
        if (atoi(url) != 0) {
            sceKernelDelayThread(1500 * 1000);
        } else if (wait_button(SCE_CTRL_CROSS | SCE_CTRL_CIRCLE, 0) != SCE_CTRL_CROSS) {
            rt_log("update: skipped");
            return;
        }
        installing = 1;
        VitaUpdate_Download();
        while ((st = VitaUpdate_State()) == VU_DOWNLOADING) {
            long long done, total;
            char amount[96];
            VitaUpdate_Progress(&done, &total);
            snprintf(text, sizeof(text), T("Downloading version %s...", "Baixando a vers\xE3o %s..."), VitaUpdate_NewVersion());
            snprintf(amount, sizeof(amount), T("%.1f of %.1f MB", "%.1f de %.1f MB"), (double)done / 1048576.0,
                     (double)total / 1048576.0);
            show(text, C_TEXT, amount, total > 0 ? (float)done / (float)total : 0.0f, T("O: cancel", "O: cancelar"));
            if (buttons() & SCE_CTRL_CIRCLE)
                VitaUpdate_Cancel();
            sceKernelDelayThread(100 * 1000);
        }
        if (st == VU_READY) {
            snprintf(text, sizeof(text), T("Installing version %s...", "Instalando a vers\xE3o %s..."), VitaUpdate_NewVersion());
            show(text, C_TEXT,
                 T("The game closes, installs the new version and starts again.",
                   "O jogo fecha, instala a nova vers\xE3o e abre de novo."),
                 1.0f, NULL);
            sceKernelDelayThread(1200 * 1000);
            VitaUpdate_Launch();   /* returns only when the Vita refused */
            launch_failed();
        }
    }
    /* A failed check (no Wi-Fi, no internet, GitHub unreachable or without a release)
     * only goes to the log: the game just starts. Once the player chose to install,
     * every failure is told. */
    if (st == VU_ERROR) {
        rt_log("update: %s (%s)", VitaUpdate_Error(), VitaUpdate_ErrorDetail());
        if (installing) {
            snprintf(text, sizeof(text), T("%s. The installed game still works.", "%s. O jogo instalado continua funcionando."),
                     VitaUpdate_ErrorDetail());
            show(VitaUpdate_Error(), C_ERROR, text, -1.0f,
                 T("Press any button to continue.", "Aperte qualquer bot\xE3o para continuar."));
            wait_button(ANY_BUTTON, 15000);   /* nobody looking: the game goes on by itself */
        }
    }
}

void vita_bootui_run(uint32_t *framebuffer)
{
    char enabled[16];
    if (!framebuffer)
        return;
    if (!font_load(&s_big, "app0:font/boot.font") || !font_load(&s_small, "app0:font/boot_small.font")) {
        rt_log("boot screen: app0:font/boot*.font missing, no update check");
        goto out;
    }
    s_screen = framebuffer;
    s_bg = malloc((size_t)FB_W * FB_H * 4);
    s_fb = malloc((size_t)FB_W * FB_H * 4);
    if (!s_bg || !s_fb)
        goto out;

    /* the version, small, in the bottom right corner of the picture */
    char version[48];
    snprintf(version, sizeof(version), "v%s", PUN_PORT_VERSION);
    int vx = FB_W - 14 - text_width(&s_small, version), vy = FB_H - 8 - s_small.line_h;
    text_draw(s_screen, &s_small, vx + 1, vy + 1, version, RGB(0, 0, 0));
    text_draw(s_screen, &s_small, vx, vy, version, C_DIM);
    memcpy(s_bg, s_screen, (size_t)FB_W * FB_H * 4);

    if (s_err_en) {
        show(T("This pun.exe cannot be used", "Este pun.exe n\xE3o pode ser usado"), C_ERROR,
             T(s_err_en, s_err_pt), -1.0f,
             T("Press any button to close the game.", "Aperte qualquer bot\xE3o para fechar o jogo."));
        wait_button(ANY_BUTTON, 0);
        sceKernelExitProcess(0);
        for (;;)
            sceKernelDelayThread(1000 * 1000);
    }
    show_install_result();
    show_whatsnew();
    cfg_value("update_check", enabled, sizeof(enabled), "1");
    if (atoi(enabled) != 0)
        run_check();
    else
        rt_log("update: check off (update_check=0)");
    hide();
out:
    free(s_bg);
    free(s_fb);
    free(s_big.bits);
    free(s_small.bits);
    s_bg = s_fb = NULL;
    s_big.bits = s_small.bits = NULL;
}

/* A full-screen message on black, before anything else was started (no install found: main.c):
 * waits for a button, then closes the game. Does not return. Needs only the two fonts
 * from the app; when they cannot be read, the log says so and the game closes at once. */
void vita_bootui_message(const char *title_en, const char *title_pt, const char *detail_en, const char *detail_pt)
{
    void *base = NULL;
    SceUID block = sceKernelAllocMemBlock("pun_msg_fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x200000u, NULL);
    s_bg = calloc((size_t)FB_W * FB_H, 4);
    s_fb = malloc((size_t)FB_W * FB_H * 4);
    if (block >= 0 && sceKernelGetMemBlockBase(block, &base) >= 0 && s_bg && s_fb &&
        font_load(&s_big, "app0:font/boot.font") && font_load(&s_small, "app0:font/boot_small.font")) {
        memset(base, 0, 0x200000u);
        SceDisplayFrameBuf dfb;
        memset(&dfb, 0, sizeof(dfb));
        dfb.size = sizeof(dfb);
        dfb.base = base;
        dfb.pitch = FB_W;
        dfb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
        dfb.width = FB_W;
        dfb.height = FB_H;
        sceDisplaySetFrameBuf(&dfb, SCE_DISPLAY_SETBUF_NEXTFRAME);
        s_screen = base;
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
        char title[256];
        int pt = boot_pt();
        if (pt)
            snprintf(title, sizeof(title), "%s  /  %s", title_en, title_pt);
        else
            snprintf(title, sizeof(title), "%s", title_en);
        show(title, C_ERROR, pt ? detail_pt : detail_en, -1.0f,
             T("Press any button to close the game.", "Aperte qualquer bot\xE3o para fechar o jogo."));
        wait_button(ANY_BUTTON, 0);
    } else {
        rt_log("install: no font or screen for the message (%s)", title_en);
    }
    rt_log("install: closing the game");
    rt_log_sync();
    sceKernelExitProcess(0);
    for (;;)
        sceKernelDelayThread(1000 * 1000);
}

#endif
