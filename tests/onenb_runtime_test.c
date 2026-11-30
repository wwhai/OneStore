#include "os_lua_rt.h"
#include "os_pal_sdl.h"

#include <SDL.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static const char os_test_manifest[] =
    "{\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.0.0\",\"build\":1,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Demo\","
    "\"description\":\"A demo\",\"size\":4,\"publisher\":{\"id\":\"pub\"},"
    "\"updated\":1,\"created\":1,\"min_sdk\":\"1.0.0\","
    "\"arch\":[\"x86_64\"],\"permissions\":[\"gpio\",\"task\"]}";
static const char os_test_denied_manifest[] =
    "{\"id\":\"demo\",\"name\":\"Demo\",\"version\":\"1.0.0\",\"build\":1,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Demo\","
    "\"description\":\"A demo\",\"size\":4,\"publisher\":{\"id\":\"pub\"},"
    "\"updated\":1,\"created\":1,\"min_sdk\":\"1.0.0\","
    "\"arch\":[\"x86_64\"],\"permissions\":[\"task\"]}";
static const char os_test_script[] =
    "local counter = require('counter')\n"
    "assert(counter.triple(7) == 21)\n"
    "return {onStart = function(self)\n"
    "  assert(os.fs.write('started.txt', 'ok'))\n"
    "end, onStop = function(self)\n"
    "  assert(counter.triple(2) == 6)\n"
    "  local old = os.fs.read('stopped.txt') or ''\n"
    "  assert(os.fs.write('stopped.txt', old .. 'x'))\n"
    "end}\n";

typedef struct {
    void (*function)(void *);
    void *argument;
    bool active;
    bool running;
    bool stopped;
    bool done;
} os_test_task_t;

static os_test_task_t os_test_task;

static int os_test_task_create(void (*function)(void *), const char *name,
                               uint32_t stack, int priority, void *argument, void **out)
{
    if (os_test_task.active || function == NULL || name == NULL ||
        stack != 1024 || priority != 1 || out == NULL) return OS_ERR_INVALID_ARG;
    memset(&os_test_task, 0, sizeof(os_test_task));
    os_test_task.function = function;
    os_test_task.argument = argument;
    os_test_task.active = true;
    *out = &os_test_task;
    return OS_OK;
}

static int os_test_task_stop(void *handle)
{
    if (handle != &os_test_task || !os_test_task.active) return OS_ERR_INVALID_ARG;
    os_test_task.stopped = true;
    return OS_OK;
}

static bool os_test_task_stop_requested(void)
{
    return os_test_task.running && os_test_task.stopped;
}

static int os_test_task_join(void *handle, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (handle != &os_test_task || !os_test_task.active) return OS_ERR_INVALID_ARG;
    if (!os_test_task.done) return OS_ERR_BUSY;
    os_test_task.active = false;
    return OS_OK;
}

static void os_test_run_task(void)
{
    os_test_task.running = true;
    os_test_task.function(os_test_task.argument);
    os_test_task.running = false;
    os_test_task.done = true;
}

static void os_test_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static bool os_test_file_equals(const os_pal_t *pal, const char *path, const char *expected)
{
    uint8_t *data = NULL;
    size_t len = 0;
    bool result = pal->fs_read(path, &data, &len) == OS_OK &&
                  len == strlen(expected) && !memcmp(data, expected, len);
    pal->mem_free(data);
    return result;
}

int main(int argc, char **argv)
{
    static uint8_t image[65536];
    static uint8_t variant[65536];
    static lv_color_t pixels[320 * 10];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    os_pal_t pal;
    os_lua_rt_t *rt;
    size_t len, variant_len;
    uint8_t public_key[32], wrong_key[32] = {0};
    const uint8_t *key = NULL;
    bool allow_unsigned;
    FILE *variant_file;
    CHECK(argc == 3 || argc == 4);
    variant_file = fopen(argv[2], "rb");
    CHECK(variant_file != NULL);
    variant_len = fread(variant, 1, sizeof(variant), variant_file);
    CHECK(variant_len > 0 && !ferror(variant_file) && feof(variant_file));
    CHECK(fclose(variant_file) == 0);
    allow_unsigned = argc == 3;
    if (!allow_unsigned) {
        FILE *file = fopen(argv[3], "rb");
        CHECK(file != NULL);
        CHECK(fread(public_key, 1, sizeof(public_key), file) == sizeof(public_key));
        CHECK(fgetc(file) == EOF && !ferror(file) && fclose(file) == 0);
        key = public_key;
    }
#ifdef _WIN32
    CHECK(_setmode(_fileno(stdin), _O_BINARY) >= 0);
#endif
    len = fread(image, 1, sizeof(image), stdin);
    CHECK(len > 0 && !ferror(stdin) && feof(stdin));
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    CHECK(os_pal_sdl_configure(argv[1], true) == OS_OK);
    pal = *os_pal_default();
    pal.task_create_tracked = os_test_task_create;
    pal.task_request_stop = os_test_task_stop;
    pal.task_stop_requested = os_test_task_stop_requested;
    pal.task_join = os_test_task_join;
    CHECK(pal.fs_mkdir("/store/apps/demo/data") == OS_OK);
    CHECK(pal.fs_mkdir("/store/apps/demo/libs/x86_64") == OS_OK);
    CHECK(pal.fs_write("/store/apps/demo/manifest.json",
                       (const uint8_t *)os_test_manifest, strlen(os_test_manifest)) == OS_OK);
    CHECK(pal.fs_write("/store/apps/demo/app.lua",
                       (const uint8_t *)os_test_script, strlen(os_test_script)) == OS_OK);
    CHECK(pal.fs_write("/store/apps/demo/libs/x86_64/counter.onenb", image, len) == OS_OK);
    CHECK(pal.fs_write("/store/apps/demo/libs/x86_64/duplicate.onenb", image, len) == OS_OK);
    lv_init();
    lv_disp_draw_buf_init(&draw, pixels, NULL, 320 * 10);
    lv_disp_drv_init(&driver);
    driver.hor_res = 320;
    driver.ver_res = 240;
    driver.flush_cb = os_test_flush;
    driver.draw_buf = &draw;
    CHECK(lv_disp_drv_register(&driver) != NULL);
    rt = os_rt_create(&pal, lv_scr_act(), 0);
    CHECK(rt != NULL);

    CHECK(os_rt_start(rt, "demo") == OS_ERR_SIGNATURE);
    CHECK(!os_test_task.active && pal.native_gpio_read(7) == OS_ERR_NOT_INITIALIZED);
    if (key != NULL) {
        CHECK(os_rt_configure_native(rt, wrong_key, false, 6144) == OS_OK);
        CHECK(os_rt_start(rt, "demo") == OS_ERR_SIGNATURE && !os_test_task.active);
    }
    CHECK(os_rt_configure_native(rt, key, allow_unsigned, 6143) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_NO_MEMORY && !os_test_task.active);
    CHECK(os_rt_configure_native(rt, key, allow_unsigned, 6144) == OS_OK);
    memset(public_key, 0, sizeof(public_key));
    CHECK(os_rt_start(rt, "demo") == OS_OK && os_rt_running(rt));
    CHECK(os_test_file_equals(&pal, "/store/apps/demo/data/started.txt", "ok"));
    CHECK(pal.native_gpio_read(7) == 1 && pal.native_gpio_read(6) == 0);
    CHECK(os_rt_configure_native(rt, NULL, true, 6144) == OS_ERR_BUSY);
    os_rt_loop(rt, 1);
    CHECK(os_rt_error(rt)[0] == '\0');
    CHECK(os_rt_stop(rt) == OS_ERR_BUSY && !os_rt_running(rt));
    CHECK(os_test_task.stopped && pal.native_gpio_read(6) == 1);
    CHECK(os_test_file_equals(&pal, "/store/apps/demo/data/stopped.txt", "x"));
    CHECK(os_rt_start(rt, "demo") == OS_ERR_BUSY);
    os_test_run_task();
    CHECK(os_rt_stop(rt) == OS_OK && pal.native_gpio_read(7) == 0);
    CHECK(os_test_file_equals(&pal, "/store/apps/demo/data/stopped.txt", "x"));

    CHECK(os_rt_start(rt, "demo") == OS_OK && pal.native_gpio_read(7) == 1);
    CHECK(os_rt_stop(rt) == OS_ERR_BUSY);
    os_test_run_task();
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(os_test_file_equals(&pal, "/store/apps/demo/data/stopped.txt", "xx"));

    CHECK(pal.fs_write("/store/apps/demo/libs/x86_64/duplicate.onenb",
                       variant, variant_len) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_BUSY && !os_rt_running(rt));
    CHECK(os_test_task.active && os_test_task.stopped && os_rt_error(rt)[0] != '\0');
    os_test_run_task();
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(pal.fs_write("/store/apps/demo/libs/x86_64/duplicate.onenb", image, len) == OS_OK);

    CHECK(pal.fs_write("/store/apps/demo/app.lua", (const uint8_t *)"invalid lua !", 13) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_BUSY && !os_rt_running(rt));
    CHECK(os_test_task.active && os_test_task.stopped && os_rt_error(rt)[0] != '\0');
    os_test_run_task();
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(os_test_file_equals(&pal, "/store/apps/demo/data/stopped.txt", "xx"));
    CHECK(pal.fs_write("/store/apps/demo/app.lua",
                       (const uint8_t *)os_test_script, strlen(os_test_script)) == OS_OK);

    CHECK(pal.fs_write("/store/apps/demo/manifest.json",
                       (const uint8_t *)os_test_denied_manifest,
                       strlen(os_test_denied_manifest)) == OS_OK);
    CHECK(os_rt_start(rt, "demo") == OS_ERR_PERMISSION && !os_test_task.active);
    CHECK(os_rt_destroy(rt) == OS_OK);
    os_pal_sdl_shutdown();
    SDL_Quit();
    return 0;
}
