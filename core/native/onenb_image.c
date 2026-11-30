#include "onenb_image.h"
#include "onenb_reloc.h"
#include "onenb_verify.h"

#include <string.h>

#define OS_NB_X86_TRAMPOLINE_SIZE 14u
#define OS_NB_X86_NEAR_DISTANCE ((size_t)0x3fffffffu)

typedef struct {
    const char *name;
    const char *permission;
} os_nb_import_t;

static const os_nb_import_t os_nb_imports[] = {
    { "es_mem_alloc", "mem" }, { "es_mem_free", "mem" },
    { "es_gpio_config", "gpio" }, { "es_gpio_write", "gpio" }, { "es_gpio_read", "gpio" },
    { "es_i2c_write_read", "i2c" }, { "es_spi_transfer", "spi" },
    { "es_uart_write", "uart" }, { "es_uart_read", "uart" },
    { "es_delay_ms", "timer" }, { "es_time_ms", "timer" }, { "es_timer_alloc", "timer" },
    { "es_http_request", "net" }, { "es_mqtt_publish", "net" },
    { "es_task_spawn", "task" }, { "es_lua_register_module", "lua" },
    { "es_lua_unregister_module", "lua" }, { "es_log", NULL },
    { "es_lua_gettop", "lua" }, { "es_lua_settop", "lua" },
    { "es_lua_checkstack", "lua" }, { "es_lua_type", "lua" },
    { "es_lua_toboolean", "lua" }, { "es_lua_tointegerx", "lua" },
    { "es_lua_tonumberx", "lua" }, { "es_lua_tolstring", "lua" },
    { "es_lua_pushnil", "lua" }, { "es_lua_pushboolean", "lua" },
    { "es_lua_pushinteger", "lua" }, { "es_lua_pushnumber", "lua" },
    { "es_lua_pushlstring", "lua" }, { "es_lua_createtable", "lua" },
    { "es_lua_getfield", "lua" }, { "es_lua_setfield", "lua" },
    { "es_lua_error", "lua" }, { "es_task_stop_requested", "task" }
};

struct os_nb_image {
    const os_pal_t *pal;
    void *raw[4];
    uintptr_t text;
    uint8_t *exports;
    size_t exports_size;
    os_nb_meta_t *meta;
};

static uint16_t os_nb_image_u16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t os_nb_image_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static bool os_nb_permission_declared(const os_nb_meta_t *meta, const char *permission)
{
    size_t i;
    if (permission == NULL) return true;
    if (!strcmp(permission, "lua") && meta->provides_count != 0) return true;
    for (i = 0; i < meta->permission_count; i++) {
        if (!strcmp(meta->permissions[i], permission) ||
            (!strcmp(permission, "mem") && !strncmp(meta->permissions[i], "mem_", 4)))
            return true;
    }
    return false;
}

static os_err_t os_nb_preflight(const os_nb_image_options_t *options,
                                const os_nb_meta_t *meta)
{
    size_t i, j;
    if (meta->flags & 4u) return OS_ERR_UNSUPPORTED;
    if (meta->ram > options->pool_remaining) return OS_ERR_NO_MEMORY;
    for (i = 0; i < meta->permission_count; i++) {
        bool granted = false;
        for (j = 0; j < options->permission_count; j++) {
            if (!strcmp(meta->permissions[i], options->permissions[j])) {
                granted = true;
                break;
            }
        }
        if (!granted) return OS_ERR_PERMISSION;
    }
    return OS_OK;
}

static os_err_t os_nb_resolve_imports(const os_nb_image_options_t *options,
                                      const os_nb_meta_t *meta, const uint8_t *block,
                                      uintptr_t addresses[OS_NB_MAX_IMPORTS], size_t *count_out)
{
    uint32_t count = os_nb_image_u32(block), i;
    for (i = 0; i < count; i++) {
        const uint8_t *record = block + 4 + (size_t)i * 12;
        const char *name = (const char *)(block + os_nb_image_u32(record));
        size_t len = os_nb_image_u16(record + 8), j;
        const os_nb_import_t *match = NULL;
        int result;
        if (os_nb_image_u16(record + 10) != 0) return OS_ERR_UNRESOLVED_SYM;
        for (j = 0; j < sizeof(os_nb_imports) / sizeof(os_nb_imports[0]); j++) {
            if (strlen(os_nb_imports[j].name) == len &&
                !memcmp(os_nb_imports[j].name, name, len)) {
                match = &os_nb_imports[j];
                break;
            }
        }
        if (match == NULL || options->resolve == NULL) return OS_ERR_UNRESOLVED_SYM;
        if (!os_nb_permission_declared(meta, match->permission)) return OS_ERR_PERMISSION;
        addresses[i] = 0;
        result = options->resolve(name, len, &addresses[i], options->user);
        if (result != OS_OK) return result < OS_OK ? (os_err_t)result : OS_ERR_UNRESOLVED_SYM;
        if (addresses[i] == 0) return OS_ERR_UNRESOLVED_SYM;
    }
    *count_out = count;
    return OS_OK;
}

static os_err_t os_nb_alloc_section(const os_pal_t *pal, size_t size, size_t alignment,
                                    bool executable, const void *near,
                                    void **raw, uint8_t **aligned)
{
    size_t padding;
    if (size == 0) {
        *raw = NULL;
        *aligned = NULL;
        return OS_OK;
    }
    if (size > SIZE_MAX - (alignment - 1u)) return OS_ERR_NO_MEMORY;
    if (executable && near != NULL && pal->mem_alloc_exec_near != NULL) {
        uintptr_t distance;
        *raw = pal->mem_alloc_exec_near(size + alignment - 1u, near,
                                        OS_NB_X86_NEAR_DISTANCE);
        if (*raw != NULL) {
            distance = (uintptr_t)*raw >= (uintptr_t)near
                ? (uintptr_t)*raw - (uintptr_t)near : (uintptr_t)near - (uintptr_t)*raw;
            if (distance > OS_NB_X86_NEAR_DISTANCE) {
                pal->mem_free_exec(*raw);
                *raw = NULL;
                return OS_ERR_RELOCATION;
            }
        }
    } else {
        *raw = executable ? pal->mem_alloc_exec(size + alignment - 1u)
                          : pal->mem_alloc(size + alignment - 1u);
    }
    if (*raw == NULL) return OS_ERR_NO_MEMORY;
    padding = (size_t)(-(uintptr_t)*raw & (alignment - 1u));
    *aligned = (uint8_t *)*raw + padding;
    return OS_OK;
}

static os_err_t os_nb_alloc_x86_data(os_nb_image_t *image, const uint8_t *snapshot,
                                     os_nb_reloc_section_t sections[4])
{
    size_t i, total = 0, alignment = 1, offsets[4] = {0};
    uint8_t *base;
    os_err_t result;
    for (i = 1; i < 4; i++) {
        const uint8_t *record = snapshot + 64 + i * 16;
        size_t size = os_nb_image_u32(record + 8);
        size_t required = (size_t)1u << record[1];
        size_t padding;
        if (size == 0) continue;
        if (required > alignment) alignment = required;
        padding = (size_t)(-total & (required - 1u));
        if (padding > SIZE_MAX - total || size > SIZE_MAX - total - padding)
            return OS_ERR_NO_MEMORY;
        total += padding;
        offsets[i] = total;
        total += size;
    }
    result = os_nb_alloc_section(image->pal, total, alignment, false, NULL,
                                 &image->raw[1], &base);
    if (result != OS_OK) return result;
    for (i = 1; i < 4; i++) {
        const uint8_t *record = snapshot + 64 + i * 16;
        size_t size = os_nb_image_u32(record + 8);
        sections[i].size = size;
        if (size == 0) continue;
        sections[i].data = base + offsets[i];
        sections[i].address = (uintptr_t)sections[i].data;
        if (i == ONENB_SEC_BSS - 1) memset(sections[i].data, 0, size);
        else memcpy(sections[i].data, snapshot + os_nb_image_u32(record + 4), size);
    }
    return OS_OK;
}

static void os_nb_x86_trampolines(uint8_t *staging, size_t text_size,
                                  const uintptr_t *imports, size_t count)
{
    size_t i, j;
    for (i = 0; i < count; i++) {
        uint8_t *stub = staging + text_size + i * OS_NB_X86_TRAMPOLINE_SIZE;
        uint64_t address = (uint64_t)imports[i];
        stub[0] = 0xff;
        stub[1] = 0x25;
        memset(stub + 2, 0, 4);
        for (j = 0; j < 8; j++) stub[6 + j] = (uint8_t)(address >> (j * 8));
    }
}

static os_err_t os_nb_relocate_x86(os_nb_reloc_section_t sections[4],
                                   uintptr_t *imports, size_t import_count,
                                   const uint8_t *records, size_t records_size)
{
    size_t i;
    for (i = 0; i < records_size; i += 8) {
        const uint8_t *record = records + i;
        uint8_t section = record[4], type = record[5], symbol = record[6];
        os_err_t result = os_nb_relocate(ONENB_ARCH_X86_64, sections, imports,
                                          import_count, record, 8);
        if (result == OS_ERR_RELOCATION && type == ONENB_R_REL32 &&
            !(symbol & 0x80u) && symbol < import_count &&
            section >= ONENB_SEC_TEXT && section <= ONENB_SEC_DATA &&
            os_nb_image_u32(record) <= sections[section - 1].size &&
            sections[section - 1].size - os_nb_image_u32(record) >= 4 &&
            os_nb_image_u32(sections[section - 1].data + os_nb_image_u32(record)) == 0) {
            uintptr_t original = imports[symbol];
            imports[symbol] = sections[0].address + sections[0].size +
                              (size_t)symbol * OS_NB_X86_TRAMPOLINE_SIZE;
            result = os_nb_relocate(ONENB_ARCH_X86_64, sections, imports,
                                     import_count, record, 8);
            imports[symbol] = original;
        }
        if (result != OS_OK) return result;
    }
    return OS_OK;
}

void os_nb_image_close(os_nb_image_t *image)
{
    const os_pal_t *pal;
    size_t i;
    if (image == NULL) return;
    pal = image->pal;
    if (image->raw[0] != NULL) pal->mem_free_exec(image->raw[0]);
    for (i = 1; i < 4; i++)
        if (image->raw[i] != NULL) pal->mem_free(image->raw[i]);
    if (image->exports != NULL) pal->mem_free(image->exports);
    if (image->meta != NULL) pal->mem_free(image->meta);
    pal->mem_free(image);
}

os_err_t os_nb_image_open(const os_nb_image_options_t *options,
                          const uint8_t *data, size_t len, os_nb_image_t **out)
{
    const os_pal_t *pal;
    uint8_t *snapshot, *staging = NULL;
    const uint8_t *record, *relocs = NULL, *exports = NULL;
    os_nb_meta_t *meta = NULL;
    os_nb_image_t *image = NULL;
    os_nb_reloc_section_t sections[4];
    uintptr_t imports[OS_NB_MAX_IMPORTS];
    size_t i, import_count = 0, reloc_size = 0, text_capacity = 0;
    os_err_t result;
    if (out != NULL) *out = NULL;
    if (options == NULL || out == NULL || data == NULL || options->pal == NULL ||
        (options->permission_count != 0 && options->permissions == NULL))
        return OS_ERR_INVALID_ARG;
    for (i = 0; i < options->permission_count; i++)
        if (options->permissions[i] == NULL) return OS_ERR_INVALID_ARG;
    pal = options->pal;
    if (pal->mem_alloc == NULL || pal->mem_free == NULL ||
        pal->mem_alloc_exec == NULL || pal->mem_free_exec == NULL ||
        pal->mem_write_exec == NULL) return OS_ERR_INVALID_ARG;
    if (len < 64u + ONENB_SECTION_COUNT * 16u + ONENB_SIGNATURE_SIZE ||
        len > UINT32_MAX) return OS_ERR_BAD_FORMAT;
    snapshot = (uint8_t *)pal->mem_alloc(len);
    if (snapshot == NULL) return OS_ERR_NO_MEMORY;
    memcpy(snapshot, data, len);
    result = os_nb_verify_details(pal, snapshot, len, options->public_key,
                                  options->allow_unsigned, &meta);
    if (result == OS_OK) result = os_nb_preflight(options, meta);
    if (result == OS_OK && snapshot[5] == ONENB_ARCH_X86_64 &&
        sizeof(uintptr_t) != 8) result = OS_ERR_UNSUPPORTED;
    if (result == OS_OK && options->prepare != NULL) {
        size_t data_size = os_nb_image_u32(snapshot + 64 + (ONENB_SEC_DATA - 1) * 16 + 8);
        size_t bss_size = os_nb_image_u32(snapshot + 64 + (ONENB_SEC_BSS - 1) * 16 + 8);
        result = options->prepare(meta, snapshot + len - ONENB_SIGNATURE_SIZE,
                                  data_size + bss_size, options->user);
    }
    if (result == OS_OK) {
        record = snapshot + 64 + (ONENB_SEC_IMPORTS - 1) * 16;
        result = os_nb_resolve_imports(options, meta, snapshot + os_nb_image_u32(record + 4),
                                       imports, &import_count);
    }
    if (result == OS_OK) {
        image = (os_nb_image_t *)pal->mem_alloc(sizeof(*image));
        if (image == NULL) result = OS_ERR_NO_MEMORY;
        else {
            memset(image, 0, sizeof(*image));
            image->pal = pal;
            image->meta = meta;
            meta = NULL;
        }
    }
    memset(sections, 0, sizeof(sections));
    if (result == OS_OK && snapshot[5] == ONENB_ARCH_X86_64)
        result = os_nb_alloc_x86_data(image, snapshot, sections);
    for (i = 0; i < 4 && result == OS_OK; i++) {
        size_t size, alignment, allocation;
        uint8_t *aligned;
        if (i != 0 && snapshot[5] == ONENB_ARCH_X86_64) continue;
        record = snapshot + 64 + i * 16;
        size = os_nb_image_u32(record + 8);
        alignment = (size_t)1u << record[1];
        allocation = size;
        if (i == 0) {
            if (snapshot[5] == ONENB_ARCH_X86_64) {
                size_t extra = import_count * OS_NB_X86_TRAMPOLINE_SIZE;
                if (size > SIZE_MAX - extra) { result = OS_ERR_NO_MEMORY; break; }
                allocation += extra;
            }
            if (allocation > SIZE_MAX - 3u) { result = OS_ERR_NO_MEMORY; break; }
            allocation = (allocation + 3u) & ~(size_t)3u;
            if (alignment < 4) alignment = 4;
            text_capacity = allocation;
        }
        result = os_nb_alloc_section(pal, allocation, alignment, i == 0,
                                     i == 0 && snapshot[5] == ONENB_ARCH_X86_64
                                         ? sections[1].data != NULL ? sections[1].data
                                           : sections[2].data != NULL ? sections[2].data
                                           : sections[3].data : NULL,
                                     &image->raw[i], &aligned);
        if (result != OS_OK) break;
        sections[i].size = size;
        sections[i].address = (uintptr_t)aligned;
        if (i == 0) {
            image->text = (uintptr_t)aligned;
            staging = (uint8_t *)pal->mem_alloc(text_capacity);
            if (staging == NULL) { result = OS_ERR_NO_MEMORY; break; }
            memset(staging, 0, text_capacity);
            sections[i].data = staging;
        } else {
            sections[i].data = aligned;
        }
        if (size != 0) {
            if (i == ONENB_SEC_BSS - 1) memset(sections[i].data, 0, size);
            else memcpy(sections[i].data, snapshot + os_nb_image_u32(record + 4), size);
        }
    }
    if (result == OS_OK && snapshot[5] == ONENB_ARCH_X86_64)
        os_nb_x86_trampolines(staging, sections[0].size, imports, import_count);
    if (result == OS_OK) {
        record = snapshot + 64 + (ONENB_SEC_RELOC - 1) * 16;
        reloc_size = os_nb_image_u32(record + 8);
        if (reloc_size != 0) relocs = snapshot + os_nb_image_u32(record + 4);
        result = snapshot[5] == ONENB_ARCH_X86_64
            ? os_nb_relocate_x86(sections, imports, import_count, relocs, reloc_size)
            : os_nb_relocate((onenb_arch_t)snapshot[5], sections,
                             imports, import_count, relocs, reloc_size);
    }
    if (result == OS_OK) {
        record = snapshot + 64 + (ONENB_SEC_EXPORTS - 1) * 16;
        image->exports_size = os_nb_image_u32(record + 8);
        exports = snapshot + os_nb_image_u32(record + 4);
        image->exports = (uint8_t *)pal->mem_alloc(image->exports_size);
        if (image->exports == NULL) result = OS_ERR_NO_MEMORY;
        else memcpy(image->exports, exports, image->exports_size);
    }
    if (result == OS_OK) {
        int written = pal->mem_write_exec((void *)image->text, text_capacity,
                                           staging, text_capacity);
        result = written > OS_OK ? OS_ERR_NATIVE : (os_err_t)written;
    }
    if (staging != NULL) pal->mem_free(staging);
    pal->mem_free(snapshot);
    if (meta != NULL) pal->mem_free(meta);
    if (result == OS_OK) *out = image;
    else os_nb_image_close(image);
    return result;
}

os_err_t os_nb_image_symbol(const os_nb_image_t *image, const char *name,
                            uintptr_t *address)
{
    uint32_t count, i;
    size_t len;
    bool found = false;
    uintptr_t value = 0;
    if (image == NULL || name == NULL || address == NULL) return OS_ERR_INVALID_ARG;
    *address = 0;
    len = strlen(name);
    count = os_nb_image_u32(image->exports);
    for (i = 0; i < count; i++) {
        const uint8_t *record = image->exports + 4 + (size_t)i * 12;
        uint16_t name_len = os_nb_image_u16(record + 8);
        if (os_nb_image_u16(record + 10) == 0 && len == name_len &&
            !memcmp(image->exports + os_nb_image_u32(record), name, len)) {
            uint32_t offset = os_nb_image_u32(record + 4);
            if (found || offset > UINTPTR_MAX - image->text) return OS_ERR_BAD_FORMAT;
            value = image->text + offset;
            found = true;
        }
    }
    if (!found) return OS_ERR_NOT_FOUND;
    *address = value;
    return OS_OK;
}
