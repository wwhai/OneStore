#ifndef ONENB_H
#define ONENB_H

#include "os_pal.h"
#include "os_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ONENB_MAGIC 0x454F4E42u
#define ONENB_VERSION 1
#define ONENB_ABI_VERSION 2
#define ONENB_SECTION_COUNT 8
#define ONENB_SIGNATURE_SIZE 128

typedef enum {
    ONENB_ARCH_XTENSA = 1,
    ONENB_ARCH_RISCV32 = 2,
    ONENB_ARCH_X86_64 = 3
} onenb_arch_t;

typedef enum {
    ONENB_SEC_TEXT = 1,
    ONENB_SEC_RODATA = 2,
    ONENB_SEC_DATA = 3,
    ONENB_SEC_BSS = 4,
    ONENB_SEC_RELOC = 5,
    ONENB_SEC_EXPORTS = 6,
    ONENB_SEC_IMPORTS = 7,
    ONENB_SEC_META = 8
} onenb_sec_type_t;

enum {
    ONENB_R_ABS32 = 1,
    ONENB_R_REL32 = 2,
    ONENB_R_REL16_B = 3,
    ONENB_R_XTENSA_L32R = 4,
    ONENB_R_RISCV_PCREL_HI20 = 5,
    ONENB_R_RISCV_PCREL_LO12_I = 6,
    ONENB_R_RISCV_PCREL_LO12_S = 7,
    ONENB_R_RISCV_BRANCH = 8,
    ONENB_R_RISCV_JAL = 9,
    ONENB_R_RISCV_CALL = 10,
    ONENB_R_ABS64 = 11,
    ONENB_R_ADDEND = 255
};

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;
    uint8_t version;
    uint8_t arch;
    uint8_t abi_version;
    uint8_t flags;
    uint32_t entry_offset;
    uint32_t total_size;
    uint32_t ram_required;
    uint32_t reserved[2];
    uint8_t uuid[16];
    uint32_t build_ts;
    uint32_t reserved_tail[3];
    uint32_t header_crc32;
} onenb_header_t;

typedef struct {
    uint8_t type;
    uint8_t align_log2;
    uint16_t reserved;
    uint32_t file_offset;
    uint32_t size;
    uint32_t reserved2;
} onenb_sec_entry_t;

typedef struct {
    uint32_t offset;
    uint8_t section;
    uint8_t type;
    uint8_t sym_index;
    uint8_t reserved;
} onenb_reloc_t;

typedef struct {
    uint32_t name_offset;
    uint32_t value;
    uint16_t name_len;
    uint16_t kind;
} onenb_sym_t;
#pragma pack(pop)

typedef char os_onenb_header_size_check[sizeof(onenb_header_t) == 64 ? 1 : -1];
typedef char os_onenb_section_size_check[sizeof(onenb_sec_entry_t) == 16 ? 1 : -1];
typedef char os_onenb_reloc_size_check[sizeof(onenb_reloc_t) == 8 ? 1 : -1];
typedef char os_onenb_symbol_size_check[sizeof(onenb_sym_t) == 12 ? 1 : -1];

struct lua_State;

typedef int (ONENB_CALL *one_lua_func_t)(struct lua_State *lua);
typedef void (ONENB_CALL *one_task_func_t)(void *arg);
typedef int (ONENB_CALL *one_http_resp_cb)(const uint8_t *data, size_t len,
                                          size_t total, void *user);

typedef struct {
    const char *name;
    one_lua_func_t func;
} one_lua_module_t;

enum {
    ONE_LUA_TNONE = -1,
    ONE_LUA_TNIL = 0,
    ONE_LUA_TBOOLEAN = 1,
    ONE_LUA_TLIGHTUSERDATA = 2,
    ONE_LUA_TNUMBER = 3,
    ONE_LUA_TSTRING = 4,
    ONE_LUA_TTABLE = 5,
    ONE_LUA_TFUNCTION = 6,
    ONE_LUA_TUSERDATA = 7,
    ONE_LUA_TTHREAD = 8
};

enum {
    ONE_GPIO_INPUT = 0,
    ONE_GPIO_OUTPUT = 1,
    ONE_GPIO_INPUT_OUTPUT = 2
};

typedef struct {
    void *(ONENB_CALL *mem_alloc)(size_t size);
    void (ONENB_CALL *mem_free)(void *ptr);
    int (ONENB_CALL *gpio_config)(int pin, int mode);
    int (ONENB_CALL *gpio_write)(int pin, int val);
    int (ONENB_CALL *gpio_read)(int pin);
    int (ONENB_CALL *i2c_write_read)(int port, uint8_t addr, const uint8_t *w,
                                     size_t wlen, uint8_t *r, size_t rlen);
    int (ONENB_CALL *spi_transfer)(int port, const uint8_t *tx, uint8_t *rx, size_t len);
    int (ONENB_CALL *uart_write)(int port, const uint8_t *data, size_t len);
    int (ONENB_CALL *uart_read)(int port, uint8_t *buf, size_t len);
    void (ONENB_CALL *delay_ms)(uint32_t ms);
    uint32_t (ONENB_CALL *time_ms)(void);
    int (ONENB_CALL *timer_alloc)(one_task_func_t cb, void *arg, uint32_t period_ms);
    int (ONENB_CALL *http_request)(const char *url, const char *method,
                                   const uint8_t *body, size_t blen,
                                   one_http_resp_cb cb, void *user);
    int (ONENB_CALL *mqtt_publish)(const char *topic, const uint8_t *data, size_t len);
    int (ONENB_CALL *task_spawn)(one_task_func_t entry, void *arg, uint32_t stack,
                                 int prio, const char *name);
    int (ONENB_CALL *lua_register_module)(const char *name, const one_lua_module_t *mod);
    void (ONENB_CALL *lua_unregister_module)(const char *name);
    void (ONENB_CALL *log)(int level, const char *fmt, ...);
    int (ONENB_CALL *lua_gettop)(struct lua_State *lua);
    void (ONENB_CALL *lua_settop)(struct lua_State *lua, int index);
    int (ONENB_CALL *lua_checkstack)(struct lua_State *lua, int slots);
    int (ONENB_CALL *lua_type)(struct lua_State *lua, int index);
    int (ONENB_CALL *lua_toboolean)(struct lua_State *lua, int index);
    int32_t (ONENB_CALL *lua_tointegerx)(struct lua_State *lua, int index, int *is_number);
    float (ONENB_CALL *lua_tonumberx)(struct lua_State *lua, int index, int *is_number);
    const char *(ONENB_CALL *lua_tolstring)(struct lua_State *lua, int index, size_t *len);
    void (ONENB_CALL *lua_pushnil)(struct lua_State *lua);
    void (ONENB_CALL *lua_pushboolean)(struct lua_State *lua, int value);
    void (ONENB_CALL *lua_pushinteger)(struct lua_State *lua, int32_t value);
    void (ONENB_CALL *lua_pushnumber)(struct lua_State *lua, float value);
    const char *(ONENB_CALL *lua_pushlstring)(struct lua_State *lua,
                                             const char *value, size_t len);
    void (ONENB_CALL *lua_createtable)(struct lua_State *lua, int array, int records);
    int (ONENB_CALL *lua_getfield)(struct lua_State *lua, int index, const char *key);
    void (ONENB_CALL *lua_setfield)(struct lua_State *lua, int index, const char *key);
    int (ONENB_CALL *lua_error)(struct lua_State *lua);
    bool (ONENB_CALL *task_stop_requested)(void);
} one_api_t;

#ifdef __cplusplus
}
#endif
#endif
