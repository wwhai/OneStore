#include "video.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <SDL_syswm.h>
#include <windows.h>
#endif

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #expr, SDL_GetError()); \
    return 1; \
} } while (0)

#ifdef _WIN32
typedef HANDLE (WINAPI *onesim_get_dpi_context_t)(HWND);
typedef int (WINAPI *onesim_get_dpi_awareness_t)(HANDLE);
typedef UINT (WINAPI *onesim_get_window_dpi_t)(HWND);

static int check_window_dpi(SDL_Window *window, int window_w, int window_h,
                            int output_w, int output_h)
{
    union { FARPROC raw; onesim_get_dpi_context_t call; } get_context;
    union { FARPROC raw; onesim_get_dpi_awareness_t call; } get_awareness;
    union { FARPROC raw; onesim_get_window_dpi_t call; } get_dpi;
    SDL_SysWMinfo info;
    HMODULE user32 = GetModuleHandleA("user32.dll");
    UINT dpi;
    CHECK(user32 != NULL);
    get_context.raw = GetProcAddress(user32, "GetWindowDpiAwarenessContext");
    get_awareness.raw = GetProcAddress(user32, "GetAwarenessFromDpiAwarenessContext");
    get_dpi.raw = GetProcAddress(user32, "GetDpiForWindow");
    CHECK(get_context.raw != NULL && get_awareness.raw != NULL && get_dpi.raw != NULL);
    SDL_VERSION(&info.version);
    CHECK(SDL_GetWindowWMInfo(window, &info) == SDL_TRUE);
    CHECK(info.subsystem == SDL_SYSWM_WINDOWS);
    CHECK(get_awareness.call(get_context.call(info.info.win.window)) > 0);
    dpi = get_dpi.call(info.info.win.window);
    CHECK(dpi > 0);
    CHECK(output_w == MulDiv(window_w, (int)dpi, 96));
    CHECK(output_h == MulDiv(window_h, (int)dpi, 96));
    return 0;
}
#endif

int main(void)
{
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Event event;
    int window_w, window_h, output_w, output_h;

#ifdef _WIN32
    CHECK(_putenv_s("SDL_WINDOWS_DPI_SCALING", "") == 0);
#else
    CHECK(SDL_setenv("SDL_VIDEODRIVER", "dummy", 1) == 0);
#endif
    CHECK(onesim_video_init() == 0);
    window = SDL_CreateWindow("OneSim video test", SDL_WINDOWPOS_CENTERED,
                              SDL_WINDOWPOS_CENTERED, 960, 720, SDL_WINDOW_HIDDEN);
    CHECK(window != NULL);
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    CHECK(renderer != NULL);
    SDL_GetWindowSize(window, &window_w, &window_h);
    CHECK(SDL_GetRendererOutputSize(renderer, &output_w, &output_h) == 0);
    CHECK(output_w > 0 && output_h > 0);
    CHECK(SDL_RenderSetLogicalSize(renderer, 320, 240) == 0);
#ifdef _WIN32
    CHECK(check_window_dpi(window, window_w, window_h, output_w, output_h) == 0);
#endif
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_zero(event);
    event.type = SDL_MOUSEMOTION;
    event.motion.windowID = SDL_GetWindowID(window);
    event.motion.x = window_w / 2;
    event.motion.y = window_h / 2;
    CHECK(SDL_PushEvent(&event) == 1);
    CHECK(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_MOUSEMOTION, SDL_MOUSEMOTION) == 1);
    CHECK(event.type == SDL_MOUSEMOTION);
    CHECK(event.motion.x == 160 && event.motion.y == 120);
    SDL_zero(event);
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = window_w * 3 / 4;
    event.button.y = window_h * 3 / 4;
    CHECK(SDL_PushEvent(&event) == 1);
    CHECK(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_MOUSEBUTTONDOWN, SDL_MOUSEBUTTONDOWN) == 1);
    CHECK(event.button.x == 240 && event.button.y == 180);
    SDL_zero(event);
    event.type = SDL_MOUSEBUTTONUP;
    event.button.windowID = SDL_GetWindowID(window);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = window_w / 4;
    event.button.y = window_h / 4;
    CHECK(SDL_PushEvent(&event) == 1);
    CHECK(SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_MOUSEBUTTONUP, SDL_MOUSEBUTTONUP) == 1);
    CHECK(event.button.x == 80 && event.button.y == 60);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    puts("PASS: OneSim video output and logical mouse coordinates");
    return 0;
}
