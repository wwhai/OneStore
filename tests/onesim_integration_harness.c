#include "store_ui.h"
#include "store_cli.h"
#include "os_pal_sdl.h"

#include <SDL.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static void display_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static int launch_app(const char *id, void *user) { return os_rt_start((os_lua_rt_t *)user, id); }
static int stop_app(void *user) { return os_rt_stop((os_lua_rt_t *)user); }

static lv_obj_t *find_button(lv_obj_t *object, const char *text, bool contains)
{
    uint32_t i, count;
    if (lv_obj_check_type(object, &lv_label_class)) {
        const char *label = lv_label_get_text(object);
        lv_obj_t *parent = lv_obj_get_parent(object);
        if (parent != NULL && lv_obj_check_type(parent, &lv_btn_class) &&
            (contains ? strstr(label, text) != NULL : !strcmp(label, text)))
            return parent;
    }
    count = lv_obj_get_child_cnt(object);
    for (i = 0; i < count; i++) {
        lv_obj_t *result = find_button(lv_obj_get_child(object, (int32_t)i), text, contains);
        if (result != NULL) return result;
    }
    return NULL;
}

static bool buttons_at_least_40(lv_obj_t *object)
{
    uint32_t i, count;
    if (lv_obj_check_type(object, &lv_btn_class) && lv_obj_get_height(object) < 40)
        return false;
    count = lv_obj_get_child_cnt(object);
    for (i = 0; i < count; i++)
        if (!buttons_at_least_40(lv_obj_get_child(object, (int32_t)i))) return false;
    return true;
}

static bool store_buttons_usable(void)
{
    lv_obj_update_layout(lv_scr_act());
    return buttons_at_least_40(lv_scr_act());
}

static bool has_label(lv_obj_t *object, const char *text)
{
    uint32_t i, count;
    if (lv_obj_check_type(object, &lv_label_class) &&
        strstr(lv_label_get_text(object), text) != NULL) return true;
    count = lv_obj_get_child_cnt(object);
    for (i = 0; i < count; i++)
        if (has_label(lv_obj_get_child(object, (int32_t)i), text)) return true;
    return false;
}

static bool label_is_scrollable(lv_obj_t *object, const char *text)
{
    uint32_t i, count;
    if (lv_obj_check_type(object, &lv_label_class) &&
        strstr(lv_label_get_text(object), text) != NULL) {
        lv_obj_t *parent = lv_obj_get_parent(object);
        return parent != NULL && lv_obj_has_flag(parent, LV_OBJ_FLAG_SCROLLABLE) &&
               lv_obj_get_scroll_bottom(parent) > 0;
    }
    count = lv_obj_get_child_cnt(object);
    for (i = 0; i < count; i++)
        if (label_is_scrollable(lv_obj_get_child(object, (int32_t)i), text)) return true;
    return false;
}

static bool font_has_text(const lv_font_t *font, const char *text)
{
    uint32_t offset = 0, character;
    lv_font_glyph_dsc_t glyph;
    while ((character = _lv_txt_encoded_next(text, &offset)) != 0) {
        if (character >= 0x20 && !lv_font_get_glyph_dsc(font, &glyph, character, 0)) {
            fprintf(stderr, "Missing UI font glyph U+%04lX\n", (unsigned long)character);
            return false;
        }
    }
    return true;
}

static bool labels_have_glyphs(lv_obj_t *object)
{
    uint32_t i, count;
    if (lv_obj_check_type(object, &lv_label_class) &&
        !font_has_text(lv_obj_get_style_text_font(object, LV_PART_MAIN),
                       lv_label_get_text(object))) return false;
    count = lv_obj_get_child_cnt(object);
    for (i = 0; i < count; i++)
        if (!labels_have_glyphs(lv_obj_get_child(object, (int32_t)i))) return false;
    return true;
}

typedef struct {
    char text[16384];
    size_t used;
} cli_output_t;

static int cli_write(const char *text, size_t len, void *user)
{
    cli_output_t *output = (cli_output_t *)user;
    if (len >= sizeof(output->text) - output->used) return OS_ERR_LIMIT;
    memcpy(output->text + output->used, text, len);
    output->used += len;
    output->text[output->used] = '\0';
    return OS_OK;
}

static int cli_write_failure(const char *text, size_t len, void *user)
{
    (void)text;
    (void)len;
    (void)user;
    return OS_ERR_IO;
}

typedef struct {
    cli_output_t output;
    os_store_cli_t *cli;
    os_err_t reentrant_result;
    bool attempted;
} cli_reentrant_t;

static int cli_write_reentrant(const char *text, size_t len, void *user)
{
    cli_reentrant_t *ctx = (cli_reentrant_t *)user;
    if (!ctx->attempted) {
        ctx->attempted = true;
        ctx->reentrant_result = os_store_cli_command(ctx->cli, "store list");
    }
    return cli_write(text, len, &ctx->output);
}

static bool wait_cli_text(cli_output_t *output, const char *text)
{
    uint32_t start = SDL_GetTicks();
    do {
        os_poll();
        if (strstr(output->text, text) != NULL) return true;
        SDL_Delay(5);
    } while (SDL_GetTicks() - start < 10000);
    fprintf(stderr, "Timed out waiting for CLI output: %s\n", text);
    return false;
}

static bool change_cached_update(const os_pal_t *pal, uint8_t **saved, size_t *len)
{
    const char *path = "/store/cache/detail/demo-hello.json";
    const char *original = "第一个版本";
    size_t i, original_len = strlen(original);
    uint8_t *changed;
    bool found = false;
    if (pal->fs_read(path, saved, len) != OS_OK) return false;
    changed = (uint8_t *)pal->mem_alloc(*len);
    if (changed == NULL) {
        pal->mem_free(*saved);
        *saved = NULL;
        return false;
    }
    memcpy(changed, *saved, *len);
    for (i = 0; i + original_len <= *len; i++) {
        if (memcmp(changed + i, original, original_len) == 0) {
            memset(changed + i, 'x', original_len);
            found = true;
            break;
        }
    }
    if (found) found = pal->fs_write(path, changed, *len) == OS_OK;
    pal->mem_free(changed);
    if (!found) {
        pal->mem_free(*saved);
        *saved = NULL;
    }
    return found;
}

static lv_obj_t *wait_button(onesim_store_ui_t *ui, const char *text, bool contains)
{
    uint32_t start = SDL_GetTicks();
    do {
        lv_obj_t *button;
        os_poll();
        onesim_store_poll(ui);
        lv_tick_inc(5);
        lv_timer_handler();
        button = find_button(lv_scr_act(), text, contains);
        if (button != NULL) return button;
        SDL_Delay(5);
    } while (SDL_GetTicks() - start < 10000);
    fprintf(stderr, "Timed out waiting for UI button: %s\n", text);
    return NULL;
}

static int click(onesim_store_ui_t *ui, const char *text, bool contains)
{
    lv_obj_t *button = wait_button(ui, text, contains);
    if (button == NULL) return 1;
    lv_event_send(button, LV_EVENT_CLICKED, NULL);
    return 0;
}

int main(int argc, char **argv)
{
    static lv_color_t pixels[320 * 10];
    static lv_disp_draw_buf_t draw;
    static lv_disp_drv_t driver;
    const os_pal_t *pal;
    os_lua_rt_t *runtime;
    onesim_store_ui_t *ui;
    os_store_cli_t *cli;
    cli_output_t output = {{0}, 0};
    cli_reentrant_t reentrant = {{{0}, 0}, NULL, OS_OK, false};
    os_config_t config;
    uint8_t native_key[32];
    uint8_t *saved = NULL;
    size_t len;
    CHECK(argc == 3 || argc == 4);
    if (argc == 4) {
        FILE *file = fopen(argv[3], "rb");
        CHECK(file != NULL);
        CHECK(fread(native_key, 1, sizeof(native_key), file) == sizeof(native_key));
        CHECK(fgetc(file) == EOF && !ferror(file) && fclose(file) == 0);
    }
    SDL_SetMainReady();
    CHECK(SDL_Init(SDL_INIT_TIMER) == 0);
    CHECK(os_pal_sdl_configure(argv[1], false) == OS_OK);
    pal = os_pal_default();
    lv_init();
    lv_disp_draw_buf_init(&draw, pixels, NULL, 320 * 10);
    lv_disp_drv_init(&driver);
    driver.hor_res = 320; driver.ver_res = 240;
    driver.flush_cb = display_flush; driver.draw_buf = &draw;
    CHECK(lv_disp_drv_register(&driver) != NULL);
    runtime = os_rt_create(pal, lv_scr_act(), 0);
    CHECK(runtime != NULL);
    memset(&config, 0, sizeof(config));
    config.repo_url = argv[2]; config.pal = pal; config.allow_unsigned_repo = true;
    config.native_public_key = argc == 4 ? native_key : NULL;
    config.launch = launch_app; config.stop = stop_app; config.runtime_user = runtime;
    CHECK(os_rt_configure_native(runtime, config.native_public_key,
                                 config.allow_unsigned_native, config.native_pool_bytes) == OS_OK);
    CHECK(os_init(&config) == OS_OK);
    ui = onesim_store_create(pal, runtime);
    CHECK(ui != NULL);
    onesim_store_refresh(ui);
    CHECK(wait_button(ui, "Hello OneStore", true) != NULL);
    CHECK(store_buttons_usable());
    CHECK(labels_have_glyphs(lv_scr_act()));
    CHECK(click(ui, "Hello OneStore", true) == 0);
    CHECK(wait_button(ui, "安装", false) != NULL);
    CHECK(store_buttons_usable());
    CHECK(labels_have_glyphs(lv_scr_act()));
    CHECK(click(ui, "安装", false) == 0);
    CHECK(wait_button(ui, "确认", false) != NULL);
    CHECK(store_buttons_usable());
    CHECK(has_label(lv_scr_act(), "第一个版本"));
    CHECK(has_label(lv_scr_act(), "net"));
    CHECK(has_label(lv_scr_act(), "gpio"));
    CHECK(has_label(lv_scr_act(), "i2c"));
    CHECK(has_label(lv_scr_act(), "perm_12"));
    CHECK(has_label(lv_scr_act(), "thermometer"));
    CHECK(has_label(lv_scr_act(), "component_7"));
    CHECK(label_is_scrollable(lv_scr_act(), "component_7"));
    CHECK(labels_have_glyphs(lv_scr_act()));
    CHECK(change_cached_update(pal, &saved, &len));
    CHECK(click(ui, "确认", false) == 0);
    CHECK(wait_button(ui, "Hello OneStore", true) != NULL);
    CHECK(has_label(lv_scr_act(), "cancelled"));
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(pal->fs_write("/store/cache/detail/demo-hello.json", saved, len) == OS_OK);
    pal->mem_free(saved);
    saved = NULL;
    CHECK(click(ui, "Hello OneStore", true) == 0);
    CHECK(click(ui, "安装", false) == 0);
    CHECK(click(ui, "确认", false) == 0);
    CHECK(wait_button(ui, "Hello OneStore", true) != NULL);
    CHECK(has_label(find_button(lv_scr_act(), "Hello OneStore", true),
                    "\xe5\xb7\xb2\xe5\xae\x89\xe8\xa3\x85"));
    CHECK(click(ui, "Hello OneStore", true) == 0);
    CHECK(labels_have_glyphs(lv_scr_act()));
    CHECK(click(ui, "运行", false) == 0);
    CHECK(os_rt_running(runtime));
    CHECK(click(ui, "Tap me", false) == 0);
    CHECK(pal->fs_read("/store/apps/demo-hello/data/count.txt", &saved, &len) == OS_OK);
    CHECK(len == 1 && saved[0] == '1');
    pal->mem_free(saved);
    CHECK(os_stop() == OS_OK);
    if (argc == 4) CHECK(pal->native_gpio_read(6) == 1);
    onesim_store_show(ui);
    CHECK(click(ui, "Hello OneStore", true) == 0);
    CHECK(click(ui, "卸载", false) == 0);
    CHECK(labels_have_glyphs(lv_scr_act()));
    CHECK(click(ui, "确认", false) == 0);
    CHECK(wait_button(ui, "Hello OneStore", true) != NULL);
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    cli = os_store_cli_create(pal, cli_write, &output);
    CHECK(cli != NULL);
    CHECK(os_store_cli_command(cli, "store list") == OS_OK);
    CHECK(strstr(output.text, "demo-hello") != NULL);
    CHECK(pal->fs_delete("/store/cache/detail/demo-hello.json") == OS_OK);
    CHECK(os_store_cli_command(cli, "store detail demo-hello") == OS_OK);
    CHECK(os_store_cli_command(cli, "store list") == OS_ERR_BUSY);
    CHECK(wait_cli_text(&output, "第一个版本"));
    CHECK(strchr(output.text, '\x1b') == NULL);
    output.used = 0; output.text[0] = '\0';
    CHECK(os_store_cli_command(cli, "store download demo-hello") == OS_OK);
    CHECK(wait_cli_text(&output, "Confirm installation"));
    CHECK(strstr(output.text, "perm_12") != NULL);
    CHECK(strstr(output.text, "component_7") != NULL);
    CHECK(os_store_cli_command(cli, "no") == OS_ERR_CANCELLED);
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(os_store_cli_command(cli, "store download demo-hello") == OS_OK);
    CHECK(change_cached_update(pal, &saved, &len));
    CHECK(os_store_cli_command(cli, "yes") == OS_ERR_CANCELLED);
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(pal->fs_write("/store/cache/detail/demo-hello.json", saved, len) == OS_OK);
    pal->mem_free(saved);
    saved = NULL;
    CHECK(os_store_cli_command(cli, "store download demo-hello") == OS_OK);
    CHECK(os_store_cli_command(cli, "yes") == OS_OK);
    CHECK(pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(os_store_cli_command(cli, "store run demo-hello") == OS_OK);
    CHECK(os_rt_running(runtime));
    CHECK(os_store_cli_command(cli, "store run demo-hello extra") == OS_ERR_INVALID_ARG);
    CHECK(os_store_cli_command(cli, "store uninstall demo-hello") == OS_OK);
    CHECK(os_store_cli_command(cli, "no") == OS_ERR_CANCELLED);
    CHECK(pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(os_store_cli_command(cli, "store uninstall demo-hello") == OS_OK);
    CHECK(os_store_cli_command(cli, "yes") == OS_OK);
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    CHECK(!os_rt_running(runtime));
    os_store_cli_destroy(cli);
    cli = os_store_cli_create(pal, cli_write_failure, NULL);
    CHECK(cli != NULL);
    CHECK(os_store_cli_command(cli, "store download demo-hello") == OS_ERR_IO);
    CHECK(os_store_cli_command(cli, "yes") == OS_ERR_IO);
    CHECK(!pal->fs_exists("/store/apps/demo-hello/app.lua"));
    os_store_cli_destroy(cli);
    CHECK(pal->fs_delete("/store/cache/detail/demo-hello.json") == OS_OK);
    os_pal_sdl_set_offline(true);
    cli = os_store_cli_create(pal, cli_write_reentrant, &reentrant);
    CHECK(cli != NULL);
    reentrant.cli = cli;
    CHECK(os_store_cli_command(cli, "store detail demo-hello") == OS_OK);
    os_store_cli_destroy(cli);
    CHECK(reentrant.attempted && reentrant.reentrant_result == OS_ERR_BUSY);
    CHECK(strstr(reentrant.output.text, "Error -5: network error") != NULL);
    os_pal_sdl_set_offline(false);
    onesim_store_destroy(ui);
    CHECK(os_deinit() == OS_OK);
    CHECK(os_rt_destroy(runtime) == OS_OK);
    os_pal_sdl_shutdown();
    SDL_Quit();
    return 0;
}
