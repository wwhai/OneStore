#include "onenb.h"

extern int ONENB_CALL es_gpio_read(int pin);

static one_api_t *os_test_api;
static void *os_test_memory;

static int ONENB_CALL os_test_lua(struct lua_State *lua)
{
    (void)lua;
    return 0;
}

static void ONENB_CALL os_test_worker(void *arg)
{
    (void)arg;
    if (os_test_api->task_stop_requested()) os_test_api->gpio_write(5, 1);
}

static void ONENB_CALL os_test_timer(void *arg)
{
    (void)arg;
    os_test_api->gpio_write(6, 1);
}

int ONENB_CALL esnb_main(one_api_t *api, const char *args)
{
    one_lua_module_t module[] = { { "run", os_test_lua }, { NULL, NULL } };
    os_test_api = api;
    if (es_gpio_read(4) != 7) return OS_ERR_NATIVE;
    os_test_memory = api->mem_alloc(100);
    if (os_test_memory == NULL) return OS_ERR_NO_MEMORY;
    if (api->lua_register_module("probe", module) != OS_OK ||
        api->timer_alloc(os_test_timer, NULL, 5) != OS_OK ||
        api->task_spawn(os_test_worker, NULL, 1024, 1, "worker") != OS_OK ||
        api->gpio_write(4, 1) != OS_OK) return OS_ERR_NATIVE;
    return args != NULL && args[0] == '!' ? OS_ERR_NATIVE : OS_OK;
}

void ONENB_CALL esnb_on_unload(void)
{
    os_test_api->gpio_write(4, 0);
    os_test_api->mem_free(os_test_memory);
    os_test_memory = NULL;
}

int ONENB_CALL esnb_value(void)
{
    return 37;
}
