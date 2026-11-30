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

static int os_test_card_layout(lv_obj_t *object, unsigned *count)
{
    uint32_t i;
    if (lv_obj_check_type(object, &lv_btn_class) && lv_obj_get_child_cnt(object) == 2) {
        lv_obj_t *title = lv_obj_get_child(object, 0);
        lv_obj_t *summary = lv_obj_get_child(object, 1);
        if (lv_obj_check_type(title, &lv_label_class) &&
            lv_obj_check_type(summary, &lv_label_class)) {
            lv_area_t title_area, summary_area, card_area;
            lv_obj_get_coords(title, &title_area);
            lv_obj_get_coords(summary, &summary_area);
            lv_obj_get_coords(object, &card_area);
            CHECK(title_area.x1 >= card_area.x1 && title_area.x2 <= card_area.x2);
            CHECK(summary_area.x1 >= card_area.x1 && summary_area.x2 <= card_area.x2);
            CHECK(title_area.y1 >= card_area.y1);
            CHECK(title_area.y2 < summary_area.y1);
            CHECK(summary_area.y2 <= card_area.y2);
            CHECK(strstr(lv_label_get_text(summary), "\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85") != NULL);
            (*count)++;
        }
    }
    for (i = 0; i < lv_obj_get_child_cnt(object); i++)
        CHECK(os_test_card_layout(lv_obj_get_child(object, (int32_t)i), count) == 0);
    return 0;
}

static lv_obj_t *os_test_find_card(lv_obj_t *object, const char *name)
{
    uint32_t i;
    if (lv_obj_check_type(object, &lv_btn_class) && lv_obj_get_child_cnt(object) == 2) {
        lv_obj_t *title = lv_obj_get_child(object, 0);
        if (lv_obj_check_type(title, &lv_label_class) &&
            !strcmp(lv_label_get_text(title), name)) return object;
    }
    for (i = 0; i < lv_obj_get_child_cnt(object); i++) {
        lv_obj_t *card = os_test_find_card(lv_obj_get_child(object, (int32_t)i), name);
        if (card != NULL) return card;
    }
    return NULL;
}

int main(int argc, char **argv)
{
    static uint16_t source[320 * 2];
    static uint8_t output[160 * 2];
    static lv_color_t pixels[320 * 20];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    lv_obj_t *card, *title, *summary;
    const char *names[] = {"Stopwatch", "Serial Text", "Snake", "Climb 100", "ADC Voltage", "Hello OneStore"};
    size_t i;
    unsigned attempts, confirmations = 0, cards = 0;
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
    lv_obj_update_layout(lv_scr_act());
    CHECK(os_test_card_layout(lv_scr_act(), &cards) == 0);
    CHECK(cards == 6);
    card = os_test_find_card(lv_scr_act(), "Snake");
    CHECK(card != NULL);
    title = lv_obj_get_child(card, 0);
    summary = lv_obj_get_child(card, 1);
    lv_label_set_text(title, "Snake with a very long application name");
    lv_label_set_text(summary, "[V] [\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85] A very long application summary");
    lv_obj_update_layout(lv_scr_act());
    CHECK(strstr(lv_label_get_text(title), "...") != NULL);
    CHECK(strstr(lv_label_get_text(summary), "[V] [\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85]") != NULL);
    CHECK(strstr(lv_label_get_text(summary), "...") != NULL);
    cards = 0;
    CHECK(os_test_card_layout(lv_scr_act(), &cards) == 0);
    CHECK(cards == 6);
    lv_event_send(card, LV_EVENT_CLICKED, NULL);
    for (attempts = 0; attempts < 200 && strcmp(os_demo_focus(), "\xe8\xbf\x94\xe5\x9b\x9e"); attempts++) {
        os_demo_poll(10);
        SDL_Delay(1);
    }
    CHECK(attempts < 200);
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
    CHECK(os_demo_key('b') == OS_OK);
    lv_obj_update_layout(lv_scr_act());
    card = os_test_find_card(lv_scr_act(), "Stopwatch");
    CHECK(card != NULL);
    CHECK(strstr(lv_label_get_text(lv_obj_get_child(card, 1)),
                 "\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85") == NULL);
    CHECK(os_install("demo-stopwatch", os_test_confirm, NULL, &confirmations) == OS_OK);
    CHECK(confirmations == 1);
    CHECK(os_pal_default()->fs_exists("/store/apps/demo-stopwatch/app.lua"));
    CHECK(os_demo_key('b') == OS_OK);
    lv_obj_update_layout(lv_scr_act());
    card = os_test_find_card(lv_scr_act(), "Stopwatch");
    CHECK(card != NULL);
    CHECK(strstr(lv_label_get_text(lv_obj_get_child(card, 1)),
                 "\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85") != NULL);
    CHECK(os_launch("demo-stopwatch") == OS_OK && os_demo_running());
    CHECK(os_demo_key('b') == OS_OK && !os_demo_running());
    CHECK(os_demo_close() == OS_OK);
    lv_deinit();
    os_pal_sdl_shutdown();
    SDL_Quit();
    puts("PASS: RGB565 reduction, six app launches and offline uninstall/reinstall");
    return 0;
}
