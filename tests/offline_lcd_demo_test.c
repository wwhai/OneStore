#include "demo.h"
#include "pal/scale.h"
#include "os_pal_sdl.h"
#include <SDL.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); return 1; } } while (0)
static void os_test_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area; (void)pixels;
    lv_disp_flush_ready(driver);
}

static bool os_test_confirm(const os_app_detail_t *detail, void *user)
{
    unsigned *calls = (unsigned *)user;
    (*calls)++;
    return !strcmp(detail->info.id, "demo-stopwatch");
}

int main(int argc, char **argv)
{
    static uint16_t source[320 * 2];
    static uint8_t output[160 * 2];
    static lv_color_t pixels[320 * 20];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    const char *names[] = {"Stopwatch", "Serial Text", "Snake", "Climb 100", "ADC Voltage", "Hello OneStore"};
    size_t i;
    unsigned attempts, confirmations = 0;
    CHECK(argc == 2);
    source[0] = 0xf800; source[1] = 0x07e0;
    source[320] = 0x001f; source[321] = 0xffff;
    source[2] = source[3] = source[322] = source[323] = 0xffff;
    os_demo_scale_rows(source, output, 1);
    CHECK(output[0] == 0x84 && output[1] == 0x10);
    CHECK(output[2] == 0xff && output[3] == 0xff && output[4] == 0 && output[5] == 0);
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    CHECK(os_pal_sdl_configure(argv[1], true) == OS_OK);
    lv_init();
    lv_disp_draw_buf_init(&draw, pixels, NULL, 320 * 20);
    lv_disp_drv_init(&driver);
    driver.hor_res = 320; driver.ver_res = 240;
    driver.flush_cb = os_test_flush; driver.draw_buf = &draw;
    CHECK(lv_disp_drv_register(&driver) != NULL);
    CHECK(os_demo_init(os_pal_default()) == OS_OK);
    CHECK(os_demo_key('\n') == OS_OK);
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        CHECK(os_demo_key('b') == OS_OK);
        for (attempts = 0; attempts < 30 && strncmp(os_demo_focus(), names[i], strlen(names[i])); attempts++)
            CHECK(os_demo_key('s') == OS_OK);
        CHECK(attempts < 30);
        CHECK(os_demo_key('e') == OS_OK);
        for (attempts = 0; attempts < 200 && strcmp(os_demo_focus(), "\xe8\xbf\x94\xe5\x9b\x9e"); attempts++) {
            os_demo_poll(10);
            SDL_Delay(1);
        }
        CHECK(attempts < 200);
        CHECK(os_demo_key('s') == OS_OK);
        CHECK(!strcmp(os_demo_focus(), "\xe8\xbf\x90\xe8\xa1\x8c"));
        CHECK(os_demo_key('e') == OS_OK);
        CHECK(os_demo_running());
        CHECK(os_demo_key('e') == OS_OK);
        CHECK(os_demo_key('w') == OS_OK);
        os_demo_poll(5000);
        CHECK(os_demo_running());
    }
    CHECK(os_demo_key('b') == OS_OK && !os_demo_running());
    CHECK(os_uninstall("demo-stopwatch") == OS_OK);
    CHECK(!os_pal_default()->fs_exists("/store/apps/demo-stopwatch/app.lua"));
    CHECK(os_install("demo-stopwatch", os_test_confirm, NULL, &confirmations) == OS_OK);
    CHECK(confirmations == 1);
    CHECK(os_pal_default()->fs_exists("/store/apps/demo-stopwatch/app.lua"));
    CHECK(os_launch("demo-stopwatch") == OS_OK && os_demo_running());
    CHECK(os_demo_key('b') == OS_OK && !os_demo_running());
    CHECK(os_demo_close() == OS_OK);
    lv_deinit();
    os_pal_sdl_shutdown();
    SDL_Quit();
    puts("PASS: RGB565 reduction, six app launches and offline uninstall/reinstall");
    return 0;
}
