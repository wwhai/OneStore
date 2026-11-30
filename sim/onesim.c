#include "store_ui.h"
#include "input.h"
#include "os_pal_sdl.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#endif

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    int mouse_x;
    int mouse_y;
    bool pressed;
} onesim_display_t;

static void onesim_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    onesim_display_t *display = (onesim_display_t *)driver->user_data;
    SDL_Rect rect;
    rect.x = area->x1;
    rect.y = area->y1;
    rect.w = area->x2 - area->x1 + 1;
    rect.h = area->y2 - area->y1 + 1;
    if (SDL_UpdateTexture(display->texture, &rect, pixels, rect.w * (int)sizeof(lv_color_t)) != 0 ||
        SDL_RenderClear(display->renderer) != 0 ||
        SDL_RenderCopy(display->renderer, display->texture, NULL, NULL) != 0) {
        fprintf(stderr, "Display update failed: %s\n", SDL_GetError());
    } else {
        SDL_RenderPresent(display->renderer);
    }
    lv_disp_flush_ready(driver);
}

static void onesim_mouse_read(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    onesim_display_t *display = (onesim_display_t *)driver->user_data;
    data->point.x = (lv_coord_t)display->mouse_x;
    data->point.y = (lv_coord_t)display->mouse_y;
    data->state = display->pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static int onesim_launch(const char *id, void *user)
{
    return os_rt_start((os_lua_rt_t *)user, id);
}

static int onesim_stop(void *user)
{
    return os_rt_stop((os_lua_rt_t *)user);
}

static int onesim_read_key(const char *path, uint8_t key[32])
{
#ifdef _WIN32
    wchar_t wide[1024];
    FILE *file;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 1024))
        return -1;
    file = _wfopen(wide, L"rb");
#else
    FILE *file = fopen(path, "rb");
#endif
    size_t count;
    int extra, error, close_result;
    if (file == NULL) return -1;
    count = fread(key, 1, 32, file);
    extra = fgetc(file);
    error = ferror(file);
    close_result = fclose(file);
    if (error || close_result != 0 || count != 32 || extra != EOF) return -1;
    return 0;
}

static bool onesim_read_size(const char *text, size_t *value)
{
    size_t result = 0;
    if (*text == '\0') return false;
    while (*text != '\0') {
        unsigned digit;
        if (*text < '0' || *text > '9') return false;
        digit = (unsigned)(*text++ - '0');
        if (result > (SIZE_MAX - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

static void onesim_usage(const char *name)
{
    fprintf(stderr,
            "Usage: %s [--repo URL] [--root DIRECTORY] [--offline]\n"
            "       (--repo-key RAW_ED25519_PUBLIC_KEY | --allow-unsigned)\n"
            "       [--native-key RAW_ED25519_PUBLIC_KEY] [--allow-unsigned-native]\n"
            "       [--native-pool BYTES]\n"
            "Home/Esc: return to store, R: reload app, F1: toggle offline.\n",
            name);
}

static int onesim_main(int argc, char **argv)
{
    const char *repo = "http://127.0.0.1:8000";
    const char *root = "onesim_data";
    const char *key_path = NULL;
    const char *native_key_path = NULL;
    bool allow_unsigned = false, allow_unsigned_native = false, offline = false, running = true;
    bool configured = false, initialized = false;
    uint8_t key[32], native_key[32];
    size_t native_pool_bytes = 0;
    int i, exit_code = 1;
    uint32_t previous;
    os_config_t config;
    os_lua_rt_t *runtime = NULL;
    onesim_store_ui_t *ui = NULL;
    const os_pal_t *pal;
    os_err_t result;
    onesim_display_t display;
    static lv_color_t draw_pixels[320 * 20];
    static lv_disp_draw_buf_t draw_buffer;
    static lv_disp_drv_t display_driver;
    static lv_indev_drv_t input_driver;
    SDL_Event event;
    memset(&display, 0, sizeof(display));
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--repo") && i + 1 < argc) repo = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--repo-key") && i + 1 < argc) key_path = argv[++i];
        else if (!strcmp(argv[i], "--native-key") && i + 1 < argc) native_key_path = argv[++i];
        else if (!strcmp(argv[i], "--native-pool") && i + 1 < argc) {
            if (!onesim_read_size(argv[++i], &native_pool_bytes)) {
                fprintf(stderr, "Native pool size must be a nonnegative byte count.\n");
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--allow-unsigned")) allow_unsigned = true;
        else if (!strcmp(argv[i], "--allow-unsigned-native")) allow_unsigned_native = true;
        else if (!strcmp(argv[i], "--offline")) offline = true;
        else if (!strcmp(argv[i], "--help")) { onesim_usage(argv[0]); return 0; }
        else { onesim_usage(argv[0]); return 2; }
    }
    if ((!allow_unsigned && key_path == NULL) ||
        (key_path != NULL && onesim_read_key(key_path, key) != 0)) {
        fprintf(stderr, "Specify a valid 32-byte repository public key, or explicitly enable --allow-unsigned.\n");
        return 2;
    }
    if (native_key_path != NULL && onesim_read_key(native_key_path, native_key) != 0) {
        fprintf(stderr, "Native public key must be a 32-byte Ed25519 public key.\n");
        return 2;
    }
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        fprintf(stderr, "SDL initialization failed: %s\n", SDL_GetError());
        return 1;
    }
    display.window = SDL_CreateWindow("OneSim", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                      960, 720, SDL_WINDOW_SHOWN);
    if (display.window == NULL) {
        fprintf(stderr, "Window creation failed: %s\n", SDL_GetError());
        goto cleanup;
    }
    display.renderer = SDL_CreateRenderer(display.window, -1,
                                           SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (display.renderer == NULL) {
        fprintf(stderr, "Accelerated rendering unavailable; using software: %s\n", SDL_GetError());
        display.renderer = SDL_CreateRenderer(display.window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (display.renderer == NULL || SDL_RenderSetLogicalSize(display.renderer, 320, 240) != 0) {
        fprintf(stderr, "Renderer initialization failed: %s\n", SDL_GetError());
        goto cleanup;
    }
    display.texture = SDL_CreateTexture(display.renderer, SDL_PIXELFORMAT_RGB565,
                                         SDL_TEXTUREACCESS_STREAMING, 320, 240);
    if (display.texture == NULL) {
        fprintf(stderr, "Texture creation failed: %s\n", SDL_GetError());
        goto cleanup;
    }
    result = (os_err_t)os_pal_sdl_configure(root, offline);
    if (result != OS_OK) {
        fprintf(stderr, "Storage initialization failed: %s\n", os_error_string(result));
        goto cleanup;
    }
    configured = true;
    pal = os_pal_default();
    lv_init();
    lv_disp_draw_buf_init(&draw_buffer, draw_pixels, NULL, 320 * 20);
    lv_disp_drv_init(&display_driver);
    display_driver.hor_res = 320;
    display_driver.ver_res = 240;
    display_driver.flush_cb = onesim_flush;
    display_driver.draw_buf = &draw_buffer;
    display_driver.user_data = &display;
    if (lv_disp_drv_register(&display_driver) == NULL) {
        fprintf(stderr, "LVGL display registration failed\n");
        goto cleanup;
    }
    lv_indev_drv_init(&input_driver);
    input_driver.type = LV_INDEV_TYPE_POINTER;
    input_driver.read_cb = onesim_mouse_read;
    input_driver.user_data = &display;
    if (lv_indev_drv_register(&input_driver) == NULL) {
        fprintf(stderr, "LVGL input registration failed\n");
        goto cleanup;
    }
    runtime = os_rt_create(pal, lv_scr_act(), 0);
    if (runtime == NULL) {
        fprintf(stderr, "Lua runtime initialization failed\n");
        goto cleanup;
    }
    memset(&config, 0, sizeof(config));
    config.repo_url = repo;
    config.use_gui = true;
    config.pal = pal;
    config.allow_unsigned_repo = allow_unsigned;
    config.repo_public_key = key_path != NULL ? key : NULL;
    config.allow_unsigned_native = allow_unsigned_native;
    config.native_public_key = native_key_path != NULL ? native_key : NULL;
    config.native_pool_bytes = native_pool_bytes;
    config.launch = onesim_launch;
    config.stop = onesim_stop;
    config.runtime_user = runtime;
    result = os_rt_configure_native(runtime, config.native_public_key,
                                    config.allow_unsigned_native, config.native_pool_bytes);
    if (result != OS_OK) {
        fprintf(stderr, "Native runtime configuration failed: %s\n", os_error_string(result));
        goto cleanup;
    }
    result = os_init(&config);
    if (result != OS_OK) {
        fprintf(stderr, "Store initialization failed: %s\n", os_error_string(result));
        goto cleanup;
    }
    initialized = true;
    ui = onesim_store_create(pal, runtime);
    if (ui == NULL) {
        fprintf(stderr, "Store UI initialization failed\n");
        goto cleanup;
    }
    os_open();
    onesim_store_refresh(ui);
    previous = SDL_GetTicks();
    while (running) {
        uint32_t now, dt;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) running = false;
            else if (event.type == SDL_MOUSEMOTION) {
                display.mouse_x = event.motion.x;
                display.mouse_y = event.motion.y;
                if (display.pressed)
                    os_rt_touch(runtime, display.mouse_x, display.mouse_y,
                                onesim_touch_name(event.type));
            } else if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP) {
                if (event.button.button == SDL_BUTTON_LEFT) {
                    display.mouse_x = event.button.x;
                    display.mouse_y = event.button.y;
                    display.pressed = event.type == SDL_MOUSEBUTTONDOWN;
                    os_rt_touch(runtime, display.mouse_x, display.mouse_y,
                                onesim_touch_name(event.type));
                }
            } else if (event.type == SDL_KEYDOWN && !event.key.repeat) {
                SDL_Keycode code = event.key.keysym.sym;
                if (code == SDLK_HOME || code == SDLK_ESCAPE) {
                    if (code == SDLK_ESCAPE) os_rt_key(runtime, onesim_key_name(code));
                    result = os_stop();
                    if (result == OS_OK) onesim_store_show(ui);
                    else fprintf(stderr, "Stop failed: %s (%d)\n", os_error_string(result), result);
                } else if (code == SDLK_F1) {
                    offline = !offline;
                    os_pal_sdl_set_offline(offline);
                    onesim_store_notice(ui, offline ? "离线模式" : "在线模式");
                } else if (code == SDLK_r && os_rt_running(runtime)) {
                    char id[OS_ID_SIZE];
                    uint32_t start = SDL_GetTicks();
                    snprintf(id, sizeof(id), "%s", os_rt_app_id(runtime));
                    result = os_stop();
                    if (result == OS_OK) result = os_launch(id);
                    fprintf(stderr, "Reload %s: %s (%lu ms)\n", id, os_error_string(result),
                            (unsigned long)(SDL_GetTicks() - start));
                    if (result != OS_OK) {
                        if (!os_rt_running(runtime)) onesim_store_show(ui);
                        onesim_store_notice(ui, os_rt_error(runtime));
                    }
                } else {
                    os_rt_key(runtime, onesim_key_name(code));
                }
            }
        }
        now = SDL_GetTicks();
        dt = now - previous;
        previous = now;
        lv_tick_inc(dt);
        os_rt_loop(runtime, dt);
        if (os_rt_running(runtime) && os_rt_error(runtime)[0] != '\0') {
            char error[1024];
            snprintf(error, sizeof(error), "%s", os_rt_error(runtime));
            result = os_stop();
            if (result == OS_OK) {
                onesim_store_show(ui);
                onesim_store_notice(ui, error);
            } else {
                fprintf(stderr, "Stop failed: %s (%d)\n", os_error_string(result), result);
                running = false;
            }
        }
        os_poll();
        onesim_store_poll(ui);
        lv_timer_handler();
        SDL_Delay(5);
    }
    exit_code = 0;
cleanup:
    if (ui != NULL) onesim_store_destroy(ui);
    if (initialized) {
        result = os_deinit();
        if (result != OS_OK) {
            fprintf(stderr, "Store shutdown failed: %s (%d)\n", os_error_string(result), result);
            return 1;
        }
    }
    if (runtime != NULL) {
        result = os_rt_destroy(runtime);
        if (result != OS_OK) {
            fprintf(stderr, "Runtime shutdown failed: %s (%d)\n", os_error_string(result), result);
            return 1;
        }
    }
    if (configured) os_pal_sdl_shutdown();
    if (display.texture != NULL) SDL_DestroyTexture(display.texture);
    if (display.renderer != NULL) SDL_DestroyRenderer(display.renderer);
    if (display.window != NULL) SDL_DestroyWindow(display.window);
    SDL_Quit();
    return exit_code;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide_argv)
{
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(*argv));
    int i, result = 1;
    if (argv == NULL) return 1;
    for (i = 0; i < argc; i++) {
        int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i],
                                       -1, NULL, 0, NULL, NULL);
        if (size <= 0 || (argv[i] = (char *)malloc((size_t)size)) == NULL ||
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide_argv[i],
                                -1, argv[i], size, NULL, NULL) == 0) {
            fprintf(stderr, "Cannot decode command-line arguments\n");
            goto cleanup_args;
        }
    }
    result = onesim_main(argc, argv);
cleanup_args:
    for (i = 0; i < argc; i++) free(argv[i]);
    free(argv);
    return result;
}
#else
int main(int argc, char **argv) { return onesim_main(argc, argv); }
#endif
