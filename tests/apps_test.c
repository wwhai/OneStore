#include "os_lua_internal.h"
#include "os_pal_sdl.h"

#include <SDL.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static const char *os_test_sources;
static const char *os_test_text;
static int os_test_read_error;
static char os_test_log[1024];
static unsigned os_test_logs, os_test_samples;
static int os_test_mv = 1650, os_test_adc_error;
static bool os_test_simulated = true;

static int os_test_open(const char *path, void **handle)
{
    char source[1024];
    FILE *file;
    if (strncmp(path, "/store/apps/", 12)) return OS_ERR_NOT_FOUND;
    if (strstr(path, "/data/") != NULL) {
        if (os_test_read_error != OS_OK) return os_test_read_error;
        if (os_test_text == NULL || strstr(path, "/data/text.txt") == NULL)
            return OS_ERR_NOT_FOUND;
        file = tmpfile();
        if (file == NULL) return OS_ERR_IO;
        if (fwrite(os_test_text, 1, strlen(os_test_text), file) != strlen(os_test_text) ||
            fseek(file, 0, SEEK_SET) != 0) {
            fclose(file);
            return OS_ERR_IO;
        }
    } else {
        if (snprintf(source, sizeof(source), "%s/%s", os_test_sources, path + 12) >=
            (int)sizeof(source)) return OS_ERR_LIMIT;
        file = fopen(source, "rb");
        if (file == NULL) return errno == ENOENT ? OS_ERR_NOT_FOUND : OS_ERR_IO;
    }
    *handle = file;
    return OS_OK;
}

static int os_test_read(void *handle, uint8_t *data, size_t capacity, size_t *len)
{
    *len = fread(data, 1, capacity, (FILE *)handle);
    return ferror((FILE *)handle) ? OS_ERR_IO : OS_OK;
}

static int os_test_close(void *handle)
{
    return fclose((FILE *)handle) == 0 ? OS_OK : OS_ERR_IO;
}

static bool os_test_exists(const char *path)
{
    (void)path;
    return false;
}

static void os_test_print(int level, const char *tag, const char *format, ...)
{
    va_list args;
    (void)tag;
    va_start(args, format);
    vsnprintf(os_test_log, sizeof(os_test_log), format, args);
    va_end(args);
    os_test_logs++;
    if (level == 3) fprintf(stderr, "%s\n", os_test_log);
}

static int os_test_adc(int *millivolts, bool *simulated)
{
    os_test_samples++;
    if (os_test_adc_error != OS_OK) return os_test_adc_error;
    *millivolts = os_test_mv;
    *simulated = os_test_simulated;
    return OS_OK;
}

static void os_test_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static bool os_test_label(lv_obj_t *object, const char *text)
{
    uint32_t i;
    if (lv_obj_check_type(object, &lv_label_class) &&
        !strcmp(lv_label_get_text(object), text)) return true;
    for (i = 0; i < lv_obj_get_child_cnt(object); i++)
        if (os_test_label(lv_obj_get_child(object, (int32_t)i), text)) return true;
    return false;
}

static int os_test_eval(os_lua_rt_t *rt, const char *script)
{
    lua_rawgeti(rt->lua, LUA_REGISTRYINDEX, rt->app_ref);
    lua_setglobal(rt->lua, "app");
    if (luaL_dostring(rt->lua, script) != LUA_OK) {
        fprintf(stderr, "%s\n", lua_tostring(rt->lua, -1));
        lua_pop(rt->lua, 1);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    os_pal_t pal;
    os_lua_rt_t *rt;
    static lv_color_t pixels[320 * 10];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    unsigned before;
    int mv;
    bool simulated;
    CHECK(argc == 2);
    os_test_sources = argv[1];
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    pal = *os_pal_default();
    CHECK(pal.adc_read_mv(&mv, &simulated) == OS_OK && mv == 1650 && simulated);
    CHECK(pal.adc_read_mv(NULL, &simulated) == OS_ERR_INVALID_ARG);
    CHECK(pal.adc_read_mv(&mv, NULL) == OS_ERR_INVALID_ARG);
    pal.fs_open_read = os_test_open;
    pal.fs_read_chunk = os_test_read;
    pal.fs_close_read = os_test_close;
    pal.fs_exists = os_test_exists;
    pal.log = os_test_print;
    pal.adc_read_mv = os_test_adc;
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
    CHECK(os_rt_start(rt, "demo-stopwatch") == OS_OK);
    CHECK(os_test_eval(rt, "local v,e=os.adc.read(); assert(v==nil and e=='permission denied')") == 0);
    CHECK(os_test_samples == 0);
    lv_event_send(lv_obj_get_child(rt->root, 2), LV_EVENT_CLICKED, NULL);
    os_rt_loop(rt, 1234);
    CHECK(os_test_label(rt->root, "00:01.234"));
    os_rt_key(rt, "ok");
    os_rt_loop(rt, 500);
    CHECK(os_test_label(rt->root, "00:01.234"));
    os_rt_key(rt, "down");
    CHECK(os_test_label(rt->root, "00:00.000"));
    CHECK(os_rt_stop(rt) == OS_OK);

    CHECK(os_rt_start(rt, "demo-serial-text") == OS_OK);
    before = os_test_logs;
    os_rt_loop(rt, 999);
    CHECK(os_test_logs == before);
    os_rt_loop(rt, 1);
    CHECK(!strcmp(os_test_log, "Hello from OneStore."));
    CHECK(os_rt_stop(rt) == OS_OK);
    os_test_text = "First\r\nSecond\n";
    CHECK(os_rt_start(rt, "demo-serial-text") == OS_OK);
    os_rt_loop(rt, 1000);
    CHECK(!strcmp(os_test_log, "First"));
    os_rt_loop(rt, 1000);
    CHECK(!strcmp(os_test_log, "Second"));
    before = os_test_logs;
    os_rt_loop(rt, 1000);
    CHECK(os_test_logs == before && os_test_label(rt->root, "Done"));
    os_rt_key(rt, "ok");
    os_rt_loop(rt, 1000);
    CHECK(!strcmp(os_test_log, "First"));
    CHECK(os_rt_stop(rt) == OS_OK);
    os_test_text = "";
    CHECK(os_rt_start(rt, "demo-serial-text") == OS_OK);
    CHECK(os_test_label(rt->root, "Text file is empty"));
    before = os_test_logs;
    os_rt_loop(rt, 1000);
    CHECK(os_test_logs == before);
    CHECK(os_rt_stop(rt) == OS_OK);
    os_test_read_error = OS_ERR_IO;
    CHECK(os_rt_start(rt, "demo-serial-text") == OS_OK);
    CHECK(strstr(os_test_log, "Text read failed:") != NULL);
    before = os_test_logs;
    os_rt_loop(rt, 1000);
    CHECK(os_test_logs == before);
    CHECK(os_rt_stop(rt) == OS_OK);
    os_test_text = NULL;
    os_test_read_error = OS_OK;

    CHECK(os_rt_start(rt, "demo-voltage") == OS_OK);
    before = os_test_logs;
    os_rt_loop(rt, 4999);
    CHECK(os_test_samples == 0 && os_test_logs == before);
    os_rt_loop(rt, 1);
    CHECK(os_test_samples == 1 && !strcmp(os_test_log, "[SIM] 1.650 V"));
    CHECK(os_test_label(rt->root, "[SIM] 1.650 V"));
    os_test_simulated = false;
    os_test_mv = 2498;
    os_rt_loop(rt, 5000);
    CHECK(os_test_samples == 2 && !strcmp(os_test_log, "[ADC] 2.498 V"));
    os_test_adc_error = OS_ERR_IO;
    os_rt_loop(rt, 5000);
    CHECK(strstr(os_test_log, "ADC error:") == os_test_log);
    CHECK(os_test_eval(rt, "local v,e=os.adc.read(); assert(v==nil and e=='filesystem error')") == 0);
    os_test_adc_error = OS_OK;
    os_test_mv = -1;
    CHECK(os_test_eval(rt, "local v,e=os.adc.read(); assert(v==nil and e=='filesystem error')") == 0);
    pal.adc_read_mv = NULL;
    CHECK(os_test_eval(rt, "local v,e=os.adc.read(); assert(v==nil and e=='not supported')") == 0);
    CHECK(os_rt_stop(rt) == OS_OK);
    before = os_test_samples;
    os_rt_loop(rt, 5000);
    CHECK(os_test_samples == before);
    pal.adc_read_mv = os_test_adc;

    CHECK(os_rt_start(rt, "demo-snake") == OS_OK);
    CHECK(os_test_eval(rt, "app.food={x=9,y=5}") == 0);
    os_rt_key(rt, "left");
    os_rt_loop(rt, 150);
    CHECK(os_test_label(rt->root, "Score: 1"));
    os_rt_key(rt, "up");
    os_rt_key(rt, "left");
    os_rt_loop(rt, 150);
    CHECK(os_test_eval(rt, "assert(app.snake[1].x==9 and app.snake[1].y==4)") == 0);
    CHECK(os_test_eval(rt, "app.snake={{x=16,y=5},{x=15,y=5}}; app.dx=1; app.dy=0") == 0);
    os_rt_loop(rt, 150);
    CHECK(os_test_label(rt->root, "Game over - OK to restart"));
    os_rt_key(rt, "ok");
    CHECK(os_test_label(rt->root, "Score: 0"));
    CHECK(os_test_eval(rt,
        "app.snake={{x=3,y=3},{x=3,y=4},{x=2,y=4},{x=2,y=3},{x=2,y=2}};"
        "app.dx=-1; app.dy=0") == 0);
    os_rt_loop(rt, 150);
    CHECK(os_test_label(rt->root, "Game over - OK to restart"));
    os_rt_key(rt, "ok");
    CHECK(os_test_eval(rt,
        "app.snake={{x=15,y=10}};"
        "for y=1,10 do for x=1,16 do if not (y==10 and x>=15) then "
        "table.insert(app.snake,{x=x,y=y}) end end end;"
        "app.food={x=16,y=10}; app.dx=1; app.dy=0") == 0);
    os_rt_loop(rt, 150);
    CHECK(os_test_label(rt->root, "You win - OK to restart"));
    CHECK(os_rt_error(rt)[0] == '\0');
    CHECK(os_rt_stop(rt) == OS_OK);

    CHECK(os_rt_start(rt, "demo-climb") == OS_OK);
    CHECK(os_test_eval(rt,
        "app.x=app.platforms[1]+20; app.y=37; app.velocity=-100") == 0);
    os_rt_loop(rt, 20);
    CHECK(os_test_label(rt->root, "Floor: 1/100"));
    CHECK(os_test_eval(rt,
        "app.camera=200; app.y=170; app.x=280; app.velocity=-100") == 0);
    os_rt_loop(rt, 20);
    CHECK(os_test_label(rt->root, "Game over - OK to restart"));
    os_rt_key(rt, "ok");
    CHECK(os_test_label(rt->root, "Floor: 0/100"));
    CHECK(os_test_eval(rt,
        "app.x=app.platforms[100]+20; app.y=3601; app.velocity=-100; app.camera=3500") == 0);
    os_rt_loop(rt, 20);
    CHECK(os_test_label(rt->root, "100 floors! OK to restart"));
    os_rt_key(rt, "ok");
    os_rt_key(rt, "left");
    os_rt_key(rt, "right");
    os_rt_loop(rt, 20);
    for (before = 0; before < 6000 && !os_test_label(rt->root, "100 floors! OK to restart"); before++) {
        CHECK(os_test_eval(rt,
            "local target=app.platforms[math.min(100,app.floor+1)]+32;"
            "if app.x<target-12 then app:onKey('right') "
            "elseif app.x>target+12 then app:onKey('left') end") == 0);
        os_rt_loop(rt, 20);
    }
    CHECK(os_test_label(rt->root, "100 floors! OK to restart"));
    CHECK(os_rt_error(rt)[0] == '\0');
    CHECK(os_rt_stop(rt) == OS_OK);
    CHECK(os_rt_start(rt, "demo-stopwatch") == OS_OK);
    before = os_test_samples;
    CHECK(os_test_eval(rt, "local v,e=os.adc.read(); assert(v==nil and e=='permission denied')") == 0);
    CHECK(os_test_samples == before);
    CHECK(os_rt_destroy(rt) == OS_OK);
    lv_deinit();
    SDL_Quit();
    puts("PASS: five apps, gameplay, text playback, ADC timing/errors and permissions");
    return 0;
}
