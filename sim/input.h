#ifndef ONESIM_INPUT_H
#define ONESIM_INPUT_H

#include <SDL.h>

static const char *onesim_key_name(SDL_Keycode key)
{
    switch (key) {
    case SDLK_UP: case SDLK_w: return "up";
    case SDLK_DOWN: case SDLK_s: return "down";
    case SDLK_LEFT: case SDLK_a: return "left";
    case SDLK_RIGHT: case SDLK_d: return "right";
    case SDLK_ESCAPE: return "back";
    case SDLK_SPACE: case SDLK_RETURN: case SDLK_KP_ENTER: return "ok";
    default: return SDL_GetKeyName(key);
    }
}

static const char *onesim_touch_name(Uint32 type)
{
    switch (type) {
    case SDL_MOUSEBUTTONDOWN: return "down";
    case SDL_MOUSEMOTION: return "move";
    case SDL_MOUSEBUTTONUP: return "up";
    default: return NULL;
    }
}

#endif
