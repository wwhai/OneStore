#ifndef OS_PAL_SDL_H
#define OS_PAL_SDL_H

#include "os_pal.h"

int os_pal_sdl_configure(const char *root, bool offline);
void os_pal_sdl_set_offline(bool offline);
void os_pal_sdl_shutdown(void);

#endif
