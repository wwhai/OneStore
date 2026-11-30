#ifndef ONESIM_STORE_UI_H
#define ONESIM_STORE_UI_H

#include "os_lua_rt.h"

typedef struct onesim_store_ui onesim_store_ui_t;

onesim_store_ui_t *onesim_store_create(const os_pal_t *pal, os_lua_rt_t *runtime);
void onesim_store_destroy(onesim_store_ui_t *ui);
void onesim_store_show(onesim_store_ui_t *ui);
void onesim_store_poll(onesim_store_ui_t *ui);
void onesim_store_refresh(onesim_store_ui_t *ui);
void onesim_store_notice(onesim_store_ui_t *ui, const char *message);

#endif
