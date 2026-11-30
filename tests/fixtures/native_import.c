#include "onenb.h"

extern int ONENB_CALL es_gpio_read(int pin);

static volatile int os_test_value = 37;
static const char os_test_text[] = "near";

int ONENB_CALL esnb_main(one_api_t *api, const char *args)
{
    return api != NULL && args == NULL ? OS_OK : OS_ERR_INVALID_ARG;
}

int ONENB_CALL esnb_add(int index, int pin)
{
    return os_test_value + os_test_text[(unsigned)index % 4u] + es_gpio_read(pin);
}
