/* advapi32 registry: the game's own key, HKCU\Software\THQ\The Punisher, answered
 * from the port's settings (settings.c). The launcher wrote these values on
 * Windows; without them the game falls back on 640x480. What pun.exe reads
 * (f_004DD650, f_00511C80; see docs/OPTIONS.md):
 *   Resolution Width / Height (DWORD, default 640 x 480; any size works)
 *   Resolution Bit Depth      (DWORD, 16 or 32; 32 here)
 *   Lowres Textures           (DWORD, nonzero = half-size textures)
 *   Selected Video Card       (DWORD, adapter number)
 *   Soundcard                 (string, "No Sound" turns sound off)
 * Every other key is absent, and the game's writes are only logged. */
#include <string.h>

#include "settings.h"
#include "shim.h"

#define ERROR_FILE_NOT_FOUND 2u
#define ERROR_MORE_DATA 234u
#define GAME_KEY 0x80000100u   /* the handle of the game's key */
#define REG_SZ 1u
#define REG_DWORD 4u

static int game_key_name(const char *s)
{
    if (!s)
        return 0;
    const char *t = strstr(s, "THQ\\The Punisher");
    return t && (t[16] == 0 || t[16] == '\\');
}

/* RegOpenKeyExA(key, subkey, options, sam, &result) */
SHIM(advapi32, RegOpenKeyExA)
{
    const char *sub = ARG(1) ? gstr(ARG(1)) : "";
    if (game_key_name(sub) || ARG(0) == GAME_KEY) {
        if (ARG(4))
            WR32(ARG(4), GAME_KEY);
        stdcall_ret(c, 0, 5);
        return;
    }
    rt_log("RegOpenKeyExA(%08X, %s) -> not found", ARG(0), sub);
    stdcall_ret(c, ERROR_FILE_NOT_FOUND, 5);
}

/* RegCreateKeyExA(key, subkey, reserved, class, options, sam, security, &result, &disposition) */
SHIM(advapi32, RegCreateKeyExA)
{
    if (ARG(7))
        WR32(ARG(7), GAME_KEY);
    if (ARG(8))
        WR32(ARG(8), 2u);   /* REG_OPENED_EXISTING_KEY */
    stdcall_ret(c, 0, 9);
}

static int reg_dword(const char *name, uint32_t *v)
{
    int w, h;
    settings_game_resolution(&w, &h);
    if (!strcmp(name, "Resolution Width"))
        *v = (uint32_t)w;
    else if (!strcmp(name, "Resolution Height"))
        *v = (uint32_t)h;
    else if (!strcmp(name, "Resolution Bit Depth"))
        *v = 32u;
    else if (!strcmp(name, "Lowres Textures"))
        *v = g_settings.lowres_textures ? 1u : 0u;
    else if (!strcmp(name, "Selected Video Card"))
        *v = 0u;
    else
        return 0;
    return 1;
}

/* RegQueryValueExA(key, name, reserved, &type, data, &size) */
SHIM(advapi32, RegQueryValueExA)
{
    const char *name = ARG(1) ? gstr(ARG(1)) : "";
    uint32_t v, data = ARG(4), psize = ARG(5);
    if (ARG(0) != GAME_KEY || !reg_dword(name, &v)) {
        static int logged;
        if (logged++ < 32)
            rt_log("registry: %s not set", name);
        stdcall_ret(c, ERROR_FILE_NOT_FOUND, 6);
        return;
    }
    if (ARG(3))
        WR32(ARG(3), REG_DWORD);
    if (psize) {
        uint32_t size = RD32(psize);
        WR32(psize, 4u);
        if (data && size < 4u) {
            stdcall_ret(c, ERROR_MORE_DATA, 6);
            return;
        }
    }
    if (data)
        WR32(data, v);
    rt_log("registry: %s = %u", name, v);
    stdcall_ret(c, 0, 6);
}

/* RegSetValueExA(key, name, reserved, type, data, size) */
SHIM(advapi32, RegSetValueExA)
{
    const char *name = ARG(1) ? gstr(ARG(1)) : "";
    if (ARG(3) == REG_DWORD && ARG(4))
        rt_log("registry: the game writes %s = %u (ignored)", name, RD32(ARG(4)));
    else if (ARG(3) == REG_SZ && ARG(4))
        rt_log("registry: the game writes %s = \"%.64s\" (ignored)", name, gstr(ARG(4)));
    stdcall_ret(c, 0, 6);
}

SHIM(advapi32, RegCloseKey) { stdcall_ret(c, 0, 1); }
