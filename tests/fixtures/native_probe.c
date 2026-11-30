#include "onenb.h"

int esnb_main(one_api_t *api, const char *args)
{
    static const char message[] = "native probe";
    (void)args;
    api->log(1, "%s", message);
    return 0;
}
