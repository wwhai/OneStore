#ifndef ONESIM_VIDEO_H
#define ONESIM_VIDEO_H

#include <SDL.h>

static inline int onesim_video_init(void)
{
#ifdef _WIN32
    /* This hint was added in SDL 2.24; older headers need no new dependency. */
    const char *dpi_hint = "SDL_WINDOWS_DPI_SCALING";
    if (SDL_GetHint(dpi_hint) == NULL) {
        SDL_version version;
        SDL_GetVersion(&version);
        if (SDL_VERSIONNUM(version.major, version.minor, version.patch) <
            SDL_VERSIONNUM(2, 24, 0)) {
            SDL_LogWarn(SDL_LOG_CATEGORY_VIDEO,
                        "DPI-aware rendering requires SDL 2.24 or newer");
        } else if (SDL_SetHint(dpi_hint, "1") != SDL_TRUE) {
            return SDL_SetError("Cannot enable Windows DPI-aware video scaling");
        }
    }
#endif
    SDL_SetMainReady();
    return SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER);
}

#endif
