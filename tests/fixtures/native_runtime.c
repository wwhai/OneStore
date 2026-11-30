#include "onenb.h"

static one_api_t *os_test_api;
static struct lua_State *os_test_lua;

static int ONENB_CALL os_test_triple(struct lua_State *lua)
{
    int valid;
    int32_t value = os_test_api->lua_tointegerx(lua, 1, &valid);
    os_test_lua = lua;
    if (!valid) return OS_ERR_INVALID_ARG;
    os_test_api->lua_pushinteger(lua, value * 3);
    return 1;
}

static void ONENB_CALL os_test_worker(void *arg)
{
    (void)arg;
    if (os_test_api->task_stop_requested()) os_test_api->gpio_write(7, 0);
}

int ONENB_CALL esnb_main(one_api_t *api, const char *args)
{
    one_lua_module_t module[] = { { "triple", os_test_triple }, { NULL, NULL } };
    if (args != NULL) return OS_ERR_INVALID_ARG;
    os_test_api = api;
    if (api->gpio_config(6, ONE_GPIO_OUTPUT) != OS_OK ||
        api->gpio_config(7, ONE_GPIO_OUTPUT) != OS_OK ||
        api->gpio_write(6, 0) != OS_OK || api->gpio_write(7, 1) != OS_OK ||
        api->lua_register_module("counter", module) != OS_OK ||
        api->task_spawn(os_test_worker, NULL, 1024, 1, "worker") != OS_OK)
        return OS_ERR_NATIVE;
    return OS_OK;
}

void ONENB_CALL esnb_on_unload(void)
{
    os_test_api->gpio_write(6, os_test_api->lua_gettop(os_test_lua) == OS_ERR_PERMISSION);
}
