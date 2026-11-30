#include "demo.h"
#include "store_ui.h"
#include "os_manifest.h"
#include <stdio.h>
#include <string.h>

static os_pal_t os_demo_pal;
static os_lua_rt_t *os_demo_runtime;
static onesim_store_ui_t *os_demo_ui;
static lv_group_t *os_demo_group;
static bool os_demo_initialized;
static const char os_demo_url[] = "http://onestore.demo/";

static int os_demo_http(const char *url, http_resp_cb callback, void *user)
{
    char path[OS_PATH_SIZE];
    uint8_t *data = NULL;
    size_t len = 0;
    int result;
    const char *relative;
    if (url == NULL || callback == NULL ||
        strncmp(url, os_demo_url, sizeof(os_demo_url) - 1)) return OS_ERR_INVALID_ARG;
    relative = url + sizeof(os_demo_url) - 1;
    if (!os_manifest_valid_path(relative) ||
        snprintf(path, sizeof(path), "/store/repository/%s", relative) >= (int)sizeof(path))
        return OS_ERR_INVALID_ARG;
    result = os_demo_pal.fs_read(path, &data, &len);
    if (result == OS_OK) result = callback(data, len, len, user);
    os_demo_pal.mem_free(data);
    return result;
}

static int os_demo_launch(const char *id, void *user)
{
    int result = os_rt_start((os_lua_rt_t *)user, id);
    os_demo_pal.log(result == OS_OK ? 1 : 3, "demo", "APP_START %s result=%d", id, result);
    return result;
}

static int os_demo_stop(void *user)
{
    return os_rt_stop((os_lua_rt_t *)user);
}

int os_demo_init(const os_pal_t *base)
{
    os_config_t config = {0};
    os_state_t state;
    int result;
    os_demo_pal = *base;
    os_demo_pal.http_get = os_demo_http;
    os_demo_runtime = os_rt_create(&os_demo_pal, lv_scr_act(), 0);
    if (os_demo_runtime == NULL) return OS_ERR_NO_MEMORY;
    result = os_rt_configure_native(os_demo_runtime, NULL, false, 0);
    if (result != OS_OK) return result;
    config.pal = &os_demo_pal;
    config.repo_url = os_demo_url;
    config.allow_unsigned_repo = true;
    config.use_gui = true;
    config.launch = os_demo_launch;
    config.stop = os_demo_stop;
    config.runtime_user = os_demo_runtime;
    result = os_init(&config);
    if (result != OS_OK) return result;
    os_demo_initialized = true;
    result = os_refresh();
    if (result != OS_OK) return result;
    result = os_open();
    if (result != OS_OK) return result;
    os_demo_group = lv_group_create();
    if (os_demo_group == NULL) return OS_ERR_NO_MEMORY;
    lv_group_set_default(os_demo_group);
    os_demo_ui = onesim_store_create(&os_demo_pal, os_demo_runtime);
    if (os_demo_ui == NULL) return OS_ERR_NO_MEMORY;
    onesim_store_notice(os_demo_ui, "Offline demo | WASD / E / B");
    result = os_get_state(&state);
    if (result != OS_OK) return result;
    os_demo_pal.log(1, "demo", "DEMO_READY apps=%u; WASD=move E/space=OK B=home",
                    (unsigned)state.app_count);
    return OS_OK;
}

const char *os_demo_focus(void)
{
    lv_obj_t *focus = lv_group_get_focused(os_demo_group), *label;
    if (focus == NULL || lv_obj_get_child_cnt(focus) == 0) return "";
    label = lv_obj_get_child(focus, 0);
    return lv_obj_check_type(label, &lv_label_class) ? lv_label_get_text(label) : "";
}

bool os_demo_running(void)
{
    return os_rt_running(os_demo_runtime);
}

int os_demo_key(char key)
{
    const char *mapped = NULL;
    int result;
    lv_obj_t *focus;
    if (key == '\r' || key == '\n') return OS_OK;
    if (key >= 'A' && key <= 'Z') key = (char)(key - 'A' + 'a');
    if (key == 'b' || key == 27) {
        result = os_stop();
        if (result != OS_OK) return result;
        onesim_store_show(os_demo_ui);
        os_demo_pal.log(1, "demo", "HOME");
        return OS_OK;
    }
    if (os_demo_running()) {
        if (key == 'w') mapped = "up";
        else if (key == 's') mapped = "down";
        else if (key == 'a') mapped = "left";
        else if (key == 'd') mapped = "right";
        else if (key == 'e' || key == ' ') mapped = "ok";
        if (mapped == NULL) return OS_ERR_INVALID_ARG;
        os_rt_key(os_demo_runtime, mapped);
        os_demo_pal.log(1, "demo", "APP_KEY %s", mapped);
        return OS_OK;
    }
    if (key == 'w' || key == 'a') lv_group_focus_prev(os_demo_group);
    else if (key == 's' || key == 'd') lv_group_focus_next(os_demo_group);
    else if (key == 'e' || key == ' ') {
        focus = lv_group_get_focused(os_demo_group);
        if (focus == NULL) return OS_ERR_BUSY;
        lv_event_send(focus, LV_EVENT_CLICKED, NULL);
    } else return OS_ERR_INVALID_ARG;
    focus = lv_group_get_focused(os_demo_group);
    if (focus != NULL && !os_demo_running()) lv_obj_scroll_to_view_recursive(focus, LV_ANIM_OFF);
    os_demo_pal.log(1, "demo", "FOCUS %s", os_demo_focus());
    return OS_OK;
}

void os_demo_poll(uint32_t elapsed)
{
    lv_tick_inc(elapsed);
    os_poll();
    os_rt_loop(os_demo_runtime, elapsed);
    if (os_demo_running() && os_rt_error(os_demo_runtime)[0]) {
        int result;
        os_demo_pal.log(3, "demo", "Application failed (%d): %s",
                        OS_ERR_LUA, os_rt_error(os_demo_runtime));
        result = os_stop();
        if (result == OS_OK) onesim_store_show(os_demo_ui);
        else os_demo_pal.log(3, "demo", "Stop failed (%d)", result);
    }
    onesim_store_poll(os_demo_ui);
    lv_timer_handler();
}

int os_demo_close(void)
{
    int result;
    if (os_demo_ui != NULL) {
        onesim_store_destroy(os_demo_ui);
        os_demo_ui = NULL;
    }
    if (os_demo_initialized) {
        result = os_deinit();
        if (result != OS_OK) return result;
        os_demo_initialized = false;
    }
    result = os_rt_destroy(os_demo_runtime);
    if (result != OS_OK) return result;
    os_demo_runtime = NULL;
    lv_group_set_default(NULL);
    if (os_demo_group != NULL) lv_group_del(os_demo_group);
    os_demo_group = NULL;
    return OS_OK;
}
