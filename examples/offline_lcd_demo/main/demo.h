#ifndef OS_DEMO_H
#define OS_DEMO_H
#include "os_lua_rt.h"
int os_demo_init(const os_pal_t *base);
int os_demo_key(char key);
void os_demo_poll(uint32_t elapsed);
int os_demo_close(void);
bool os_demo_running(void);
const char *os_demo_focus(void);
#endif
