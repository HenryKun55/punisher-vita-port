/* Win32 environment setup shared by the API shims. */
#include "mods.h"
#include "platform.h"
#include "settings.h"
#include "shim.h"

void kernel32_init(void);

void win32_init(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    settings_load();
    mods_init();
    platform_init();
    kernel32_init();
}
