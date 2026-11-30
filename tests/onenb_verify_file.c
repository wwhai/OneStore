#include "os_native.h"
#include "onenb_image.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define OS_TEST_FILE_LIMIT (4u * 1024u * 1024u)

static unsigned os_test_api_calls;
static uint8_t os_test_allocation;

static void *ONENB_CALL os_test_mem_alloc(size_t size)
{
    if (size != 37) return NULL;
    os_test_api_calls |= 1u;
    return &os_test_allocation;
}

static void ONENB_CALL os_test_mem_free(void *ptr)
{
    if (ptr == &os_test_allocation) os_test_api_calls |= 2u;
}

static int ONENB_CALL os_test_gpio_read(int pin)
{
    return pin == 4 ? 7 : OS_ERR_INVALID_ARG;
}

static int os_test_resolve(const char *name, size_t len, uintptr_t *address, void *user)
{
    int (ONENB_CALL *function)(int) = os_test_gpio_read;
    (void)user;
    if (len != strlen("es_gpio_read") || memcmp(name, "es_gpio_read", len) ||
        sizeof(function) != sizeof(*address)) return OS_ERR_UNRESOLVED_SYM;
    memcpy(address, &function, sizeof(function));
    return OS_OK;
}

static int os_test_hex(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

int main(int argc, char **argv)
{
    os_pal_t pal;
    uint8_t key[32], *data = NULL;
    size_t size = 0, capacity = 0, i;
    bool call = false, import_call = false, signed_input = false;
    os_err_t result;
    if (argc < 2 || argc > 4) return 2;
    if (argc >= 3 && !strcmp(argv[argc - 1], "--call")) call = true;
    if (argc >= 3 && !strcmp(argv[argc - 1], "--import-call"))
        call = import_call = true;
    signed_input = argc - (call ? 1 : 0) == 3;
    if (argc - (call ? 1 : 0) != 2 && !signed_input) return 2;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0) return 2;
#endif
    if (signed_input) {
        if (strlen(argv[2]) != 64) return 2;
        for (i = 0; i < sizeof(key); i++) {
            int high = os_test_hex(argv[2][i * 2]);
            int low = os_test_hex(argv[2][i * 2 + 1]);
            if (high < 0 || low < 0) return 2;
            key[i] = (uint8_t)((high << 4) | low);
        }
    }
    for (;;) {
        size_t count;
        if (size == capacity) {
            size_t next = capacity == 0 ? 4096 : capacity * 2;
            uint8_t *grown;
            if (next > OS_TEST_FILE_LIMIT) { free(data); return 2; }
            grown = (uint8_t *)realloc(data, next);
            if (grown == NULL) { free(data); return 2; }
            data = grown;
            capacity = next;
        }
        count = fread(data + size, 1, capacity - size, stdin);
        size += count;
        if (count == 0) break;
    }
    if (ferror(stdin)) { free(data); return 2; }
    pal = *os_pal_default();
    pal.arch = argv[1];
    if (call) {
#if (!defined(__x86_64__) && !defined(_M_X64)) || !ONENB_CALL_SUPPORTED
        result = OS_ERR_UNSUPPORTED;
#else
        os_nb_image_options_t options = {
            .pal = &pal, .public_key = signed_input ? key : NULL,
            .allow_unsigned = !signed_input, .pool_remaining = 65536
        };
        os_nb_image_t *image = NULL;
        const char *permissions[] = { "gpio" };
        one_api_t api = {0};
        uintptr_t entry_address = 0, export_address = 0;
        int (ONENB_CALL *entry)(one_api_t *, const char *);
        int (ONENB_CALL *add)(int, int);
        api.mem_alloc = os_test_mem_alloc;
        api.mem_free = os_test_mem_free;
        if (import_call) {
            options.permissions = permissions;
            options.permission_count = 1;
            options.resolve = os_test_resolve;
        }
        result = strcmp(pal.arch, "x86_64") ? OS_ERR_ARCH
                 : os_nb_image_open(&options, data, size, &image);
        if (result == OS_OK) result = os_nb_image_symbol(image, "esnb_main", &entry_address);
        if (result == OS_OK) result = os_nb_image_symbol(image, "esnb_add", &export_address);
        if (result == OS_OK && (sizeof(entry) != sizeof(entry_address) ||
                                sizeof(add) != sizeof(export_address)))
            result = OS_ERR_UNSUPPORTED;
        if (result == OS_OK) {
            memcpy(&entry, &entry_address, sizeof(entry));
            memcpy(&add, &export_address, sizeof(add));
            if (entry(&api, NULL) != 0 ||
                (import_call ? add(0, 4) != 154
                             : os_test_api_calls != 3u || add(3, 7) != 42))
                result = OS_ERR_NATIVE;
        }
        os_nb_image_close(image);
#endif
    } else {
        result = os_nb_verify(&pal, data, size, signed_input ? key : NULL, !signed_input);
    }
    fprintf(stderr, "result=%d (%s)\n", result, os_error_string(result));
    free(data);
    return result == OS_OK ? 0 : 1;
}
