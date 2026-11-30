#include "onenb_image.h"
#include "os_crc32.h"
#include "os_sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static size_t os_test_allocations, os_test_exec_allocations;
static int os_test_fail_after = -1;
static int os_test_write_error;
static uint8_t *os_test_source_to_mutate;
static uintptr_t os_test_log_address = UINTPTR_MAX;

static void *os_test_alloc(size_t size)
{
    void *ptr;
    if (os_test_fail_after == 0) return NULL;
    if (os_test_fail_after > 0) os_test_fail_after--;
    ptr = malloc(size);
    if (ptr != NULL) os_test_allocations++;
    return ptr;
}

static void os_test_free(void *ptr)
{
    if (ptr != NULL) {
        os_test_allocations--;
        free(ptr);
    }
}

static void *os_test_exec(size_t size)
{
    void *ptr = os_test_alloc(size);
    if (ptr != NULL) os_test_exec_allocations++;
    return ptr;
}

static void os_test_free_exec(void *ptr)
{
    if (ptr != NULL) os_test_exec_allocations--;
    os_test_free(ptr);
}

static int os_test_write_exec(void *dest, size_t capacity,
                              const uint8_t *source, size_t len)
{
    if (os_test_write_error != OS_OK) return os_test_write_error;
    if (dest == NULL || source == NULL || capacity < len) return OS_ERR_INVALID_ARG;
    memcpy(dest, source, len);
    memset((uint8_t *)dest + len, 0, capacity - len);
    return OS_OK;
}

static void os_test_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint32_t os_test_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void os_test_seal(uint8_t *data, size_t len)
{
    char digest_hex[65];
    uint8_t digest[32];
    os_sha256_t sha;
    os_test_u32(data + 60, os_crc32(data, 60));
    os_sha256_init(&sha);
    os_sha256_update(&sha, data, len - ONENB_SIGNATURE_SIZE);
    os_sha256_final(&sha, digest);
    os_sha256_hex(digest, digest_hex);
    memcpy(data + len - ONENB_SIGNATURE_SIZE, digest_hex, 64);
}

static size_t os_test_file(uint8_t *data, size_t capacity,
                           const char *permissions, const char *import, unsigned flags)
{
    static const uint8_t uuid[16] = {
        0xf2,0x4b,0xea,0xc4,0x7f,0x6b,0x4b,0x13,
        0x87,0x99,0x6e,0xc2,0x22,0x55,0x0f,0x75
    };
    char meta[256];
    size_t i, import_len = import != NULL ? strlen(import) : 0;
    size_t import_size = import != NULL ? 16 + import_len : 4;
    size_t meta_offset = 232 + import_size, len;
    int written = snprintf(meta, sizeof(meta),
        "{\"name\":\"probe\",\"version\":\"1.0.0\","
        "\"uuid\":\"f24beac4-7f6b-4b13-8799-6ec222550f75\","
        "\"abi\":%d,\"permissions\":[%s],\"ram_required\":64,"
        "\"provides_lua\":[],\"flags\":%u}",
        ONENB_ABI_VERSION, permissions, flags);
    if (written < 0 || (size_t)written >= sizeof(meta)) return 0;
    len = meta_offset + (size_t)written + ONENB_SIGNATURE_SIZE;
    if (len > capacity || import_len > 255) return 0;
    memset(data, 0, len);
    os_test_u32(data, ONENB_MAGIC);
    data[4] = ONENB_VERSION;
    data[5] = ONENB_ARCH_X86_64;
    data[6] = ONENB_ABI_VERSION;
    data[7] = (uint8_t)flags;
    os_test_u32(data + 12, (uint32_t)len);
    os_test_u32(data + 16, 64);
    memcpy(data + 28, uuid, sizeof(uuid));
    for (i = 0; i < ONENB_SECTION_COUNT; i++) data[64 + i * 16] = (uint8_t)(i + 1);
    data[65] = 2;
    os_test_u32(data + 68, 192);
    os_test_u32(data + 72, 8);
    data[64 + 2 * 16 + 1] = 2;
    os_test_u32(data + 64 + 2 * 16 + 4, 200);
    os_test_u32(data + 64 + 2 * 16 + 8, 4);
    data[64 + 3 * 16 + 1] = 2;
    os_test_u32(data + 64 + 3 * 16 + 8, 8);
    data[64 + 5 * 16 + 1] = 2;
    os_test_u32(data + 64 + 5 * 16 + 4, 204);
    os_test_u32(data + 64 + 5 * 16 + 8, 25);
    data[64 + 6 * 16 + 1] = 2;
    os_test_u32(data + 64 + 6 * 16 + 4, 232);
    os_test_u32(data + 64 + 6 * 16 + 8, (uint32_t)import_size);
    os_test_u32(data + 64 + 7 * 16 + 4, (uint32_t)meta_offset);
    os_test_u32(data + 64 + 7 * 16 + 8, (uint32_t)written);
    data[192] = 0xc3;
    os_test_u32(data + 200, 0x11223344);
    os_test_u32(data + 204, 1);
    os_test_u32(data + 208, 16);
    data[216] = 9;
    memcpy(data + 220, "esnb_main", 9);
    if (import != NULL) {
        os_test_u32(data + 232, 1);
        os_test_u32(data + 236, 16);
        data[244] = (uint8_t)import_len;
        memcpy(data + 248, import, import_len);
    }
    memcpy(data + meta_offset, meta, (size_t)written);
    os_test_seal(data, len);
    return len;
}

static size_t os_test_bad_relocation(uint8_t *data, size_t capacity)
{
    size_t i, len = os_test_file(data, capacity, "", "es_log", 0);
    if (len == 0 || len + 8 > capacity) return 0;
    memmove(data + 212, data + 204, len - 204);
    memset(data + 204, 0, 8);
    len += 8;
    os_test_u32(data + 12, (uint32_t)len);
    os_test_u32(data + 192, 1);
    data[64 + 4 * 16 + 1] = 2;
    os_test_u32(data + 64 + 4 * 16 + 4, 204);
    os_test_u32(data + 64 + 4 * 16 + 8, 8);
    for (i = 5; i < 8; i++) {
        uint8_t *offset = data + 64 + i * 16 + 4;
        os_test_u32(offset, os_test_get_u32(offset) + 8);
    }
    data[208] = ONENB_SEC_TEXT;
    data[209] = ONENB_R_ABS32;
    os_test_seal(data, len);
    return len;
}

static int os_test_resolve(const char *name, size_t len,
                           uintptr_t *address, void *user)
{
    int *calls = (int *)user;
    (*calls)++;
    if (len == strlen("es_log") && !memcmp(name, "es_log", len)) {
        *address = os_test_log_address;
        return OS_OK;
    }
    if (len == strlen("es_lua_gettop") && !memcmp(name, "es_lua_gettop", len)) {
        *address = 0x1000;
        return OS_OK;
    }
    if (len != strlen("es_gpio_read") || memcmp(name, "es_gpio_read", len))
        return OS_ERR_UNRESOLVED_SYM;
    if (os_test_source_to_mutate != NULL) os_test_source_to_mutate[192] ^= 1;
    *address = 0x1000;
    return OS_OK;
}

int main(void)
{
    uint8_t data[1024];
    size_t len;
    uintptr_t address = 0;
    int calls = 0, fail;
    const char *permissions[] = { "gpio" };
    os_nb_image_t *image = NULL;
    os_pal_t pal = { .arch = "x86_64", .mem_alloc = os_test_alloc,
                     .mem_free = os_test_free, .mem_alloc_exec = os_test_exec,
                     .mem_free_exec = os_test_free_exec, .mem_write_exec = os_test_write_exec };
    os_nb_image_options_t options = { .pal = &pal, .allow_unsigned = true,
        .pool_remaining = 64, .resolve = os_test_resolve, .user = &calls };

    len = os_test_file(data, sizeof(data), "", NULL, 0);
    CHECK(len != 0 && os_nb_image_open(&options, data, len, &image) == OS_OK);
    CHECK(image != NULL);
    CHECK(os_nb_image_symbol(image, "esnb_main", &address) == OS_OK && address != 0);
    CHECK(os_nb_image_symbol(image, "missing", &address) == OS_ERR_NOT_FOUND);
    os_nb_image_close(image);
    image = NULL;
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);

    data[192] ^= 1;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_CHECKSUM);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    data[192] ^= 1;
    pal.arch = "riscv32";
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_ARCH);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    pal.arch = "x86_64";
    options.allow_unsigned = false;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_SIGNATURE);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    options.allow_unsigned = true;

    options.pool_remaining = 63;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_NO_MEMORY);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    options.pool_remaining = 64;

    len = os_test_file(data, sizeof(data), "", NULL, 4);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_UNSUPPORTED);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);

    len = os_test_file(data, sizeof(data), "\"mem_8k\",\"mem_16k\"", NULL, 0);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_MANIFEST_INVALID);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);

    len = os_test_file(data, sizeof(data), "\"gpio\"", "es_gpio_read", 0);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_PERMISSION);
    CHECK(image == NULL && calls == 0 && os_test_allocations == 0);
    options.permissions = permissions;
    options.permission_count = 1;
    os_test_source_to_mutate = data;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_OK && calls == 1);
    os_test_source_to_mutate = NULL;
    CHECK(os_nb_image_symbol(image, "esnb_main", &address) == OS_OK);
    CHECK(data[192] == 0xc2 && *(const uint8_t *)address == 0xc3);
    os_nb_image_close(image);
    image = NULL;
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);

    len = os_test_file(data, sizeof(data), "", "es_gpio_read", 0);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_PERMISSION);
    CHECK(image == NULL && calls == 1 && os_test_allocations == 0);
    len = os_test_file(data, sizeof(data), "", "es_not_whitelisted", 0);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_UNRESOLVED_SYM);
    CHECK(image == NULL && calls == 1 && os_test_allocations == 0);

    len = os_test_file(data, sizeof(data), "\"lua\"", "es_lua_gettop", 0);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_PERMISSION);
    CHECK(image == NULL && calls == 1 && os_test_allocations == 0);
    {
        const char *lua_permissions[] = { "lua" };
        options.permissions = lua_permissions;
        CHECK(os_nb_image_open(&options, data, len, &image) == OS_OK && calls == 2);
        os_nb_image_close(image);
        image = NULL;
    }
    options.permissions = permissions;

    len = os_test_bad_relocation(data, sizeof(data));
    CHECK(len != 0 && os_nb_image_open(&options, data, len, &image) == OS_ERR_RELOCATION);
    CHECK(image == NULL && calls == 3 && os_test_allocations == 0 &&
          os_test_exec_allocations == 0);

    data[209] = ONENB_R_REL32;
    os_test_u32(data + 192, 0);
    os_test_log_address = 0x1000;
    os_test_seal(data, len);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_OK);
    CHECK(os_nb_image_symbol(image, "esnb_main", &address) == OS_OK);
    {
        const uint8_t *text = (const uint8_t *)address;
        int32_t displacement = (int32_t)os_test_get_u32(text);
        const uint8_t *trampoline = text + 8;
        CHECK(displacement == 4);
        CHECK(trampoline[0] == 0xff && trampoline[1] == 0x25 &&
              os_test_get_u32(trampoline + 2) == 0);
        CHECK(os_test_get_u32(trampoline + 6) == 0x1000 &&
              os_test_get_u32(trampoline + 10) == 0);
    }
    os_nb_image_close(image);
    image = NULL;
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);
    os_test_u32(data + 192, 1);
    os_test_seal(data, len);
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_RELOCATION);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    os_test_log_address = UINTPTR_MAX;

    len = os_test_file(data, sizeof(data), "", NULL, 0);
    os_test_write_error = OS_ERR_IO;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_IO);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    os_test_write_error = 1;
    CHECK(os_nb_image_open(&options, data, len, &image) == OS_ERR_NATIVE);
    CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    os_test_write_error = OS_OK;
    for (fail = 0; fail < 20; fail++) {
        os_err_t result;
        os_test_fail_after = fail;
        result = os_nb_image_open(&options, data, len, &image);
        if (result == OS_OK) {
            os_nb_image_close(image);
            image = NULL;
            break;
        }
        CHECK(result == OS_ERR_NO_MEMORY);
        CHECK(image == NULL && os_test_allocations == 0 && os_test_exec_allocations == 0);
    }
    os_test_fail_after = -1;
    CHECK(fail > 0 && fail < 20);
    CHECK(os_test_allocations == 0 && os_test_exec_allocations == 0);
    return 0;
}
