# OneAPI 白名单契约

> 本页收录原始项目设计第 6 章，保留原章节编号和正文。原文中的需求、目录、里程碑和性能数字是设计目标，不代表均已实现或验证；当前状态见 [项目 README](../README.md)。[返回文档目录](README.md)。
>
> 原文中的结构体是便于阅读的示意；完整签名和调用约定以 [onenb.h](../core/include/onenb.h) 为准，符号与权限见 [白名单](../tools/one_api_whitelist.json)。

## 6. OneAPI 白名单契约
> ⚠️ **本章为第二份宪法。** 函数签名、语义、错误码一经冻结不可变更，只能追加。
原生库唯一被允许调用的“系统调用”集，按权限组划分。以下省略各指针上的
`ONENB_CALL` 标记以便阅读；可编译的 ABI 2 声明以 `core/include/onenb.h` 为准，
库提供的 Lua、任务、定时器及 HTTP 回调也必须使用该标记：
```c
typedef struct {
    /* 内存组 "mem"（从库专属池分配，配额由 permissions 声明） */
    void*     (*mem_alloc)(size_t size);
    void      (*mem_free)(void *ptr);
    /* GPIO/外设组 "gpio" "i2c" "spi" "uart" */
    int       (*gpio_config)(int pin, int mode);
    int       (*gpio_write)(int pin, int val);
    int       (*gpio_read)(int pin);
    int       (*i2c_write_read)(int port, uint8_t addr,
                                const uint8_t *w, size_t wlen,
                                uint8_t *r, size_t rlen);
    int       (*spi_transfer)(int port, const uint8_t *tx,
                              uint8_t *rx, size_t len);
    int       (*uart_write)(int port, const uint8_t *d, size_t len);
    int       (*uart_read)(int port, uint8_t *buf, size_t len);
    /* 时序组 "timer" */
    void      (*delay_ms)(uint32_t ms);
    uint32_t  (*time_ms)(void);
    int       (*timer_alloc)(one_task_func_t cb, void *arg, uint32_t period_ms);
    /* 通信组 "net" */
    int       (*http_request)(const char *url, const char *method,
                              const uint8_t *body, size_t blen,
                              one_http_resp_cb cb, void *user);
    int       (*mqtt_publish)(const char *topic,
                              const uint8_t *data, size_t len);
    /* 任务组 "task" */
    int       (*task_spawn)(one_task_func_t entry, void *arg,
                            uint32_t stack, int prio, const char *name);
    /* Lua桥接组 "lua" */
    int       (*lua_register_module)(const char *name,
                                     const one_lua_module_t *mod);
    void      (*lua_unregister_module)(const char *name);
    /* 日志（无权限要求） */
    void      (*log)(int level, const char *fmt, ...);
    /* ABI 2 追加 Lua 栈操作和任务停止查询；详见 onenb.h */
    int       (*lua_gettop)(struct lua_State *lua);
    /* ... lua_settop、检查/读取/压栈、表操作和 lua_error ... */
    bool      (*task_stop_requested)(void);
} one_api_t;
```
---
