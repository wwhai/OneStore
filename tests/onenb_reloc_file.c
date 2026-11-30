#include "onenb_reloc.h"
#include "os_native.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#define OS_TEST_FILE_LIMIT (4u * 1024u * 1024u)

static uint32_t os_test_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main(int argc, char **argv)
{
    os_nb_reloc_section_t sections[4] = { {0} };
    os_pal_t pal = { .mem_alloc = malloc, .mem_free = free };
    uint8_t *data = NULL;
    size_t size = 0, capacity = 0, i, count;
    uintptr_t imports[1];
    size_t import_count = 0;
    os_err_t result;
    onenb_arch_t arch;
    bool all_sections;
    if (argc < 6 || argc > 8 || (argc >= 7 && strcmp(argv[6], "--all"))) return 2;
    all_sections = argc >= 7;
    if (argc == 8) {
        imports[0] = (uintptr_t)strtoull(argv[7], NULL, 0);
        import_count = 1;
    }
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 ||
        _setmode(_fileno(stdout), _O_BINARY) < 0) return 2;
#endif
    if (!strcmp(argv[1], "xtensa")) arch = ONENB_ARCH_XTENSA;
    else if (!strcmp(argv[1], "riscv32")) arch = ONENB_ARCH_RISCV32;
    else return 2;
    pal.arch = argv[1];
    for (;;) {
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
    result = os_nb_verify(&pal, data, size, NULL, true);
    for (i = 0; i < 4 && result == OS_OK; i++) {
        const uint8_t *entry = data + 64 + i * 16;
        size_t section_size = os_test_u32(entry + 8);
        sections[i].address = (uintptr_t)strtoull(argv[i + 2], NULL, 0);
        sections[i].size = section_size;
        if (section_size != 0) {
            sections[i].data = (uint8_t *)calloc(section_size, 1);
            if (sections[i].data == NULL) result = OS_ERR_NO_MEMORY;
            else if (i != ONENB_SEC_BSS - 1)
                memcpy(sections[i].data, data + os_test_u32(entry + 4), section_size);
        }
    }
    if (result == OS_OK) {
        const uint8_t *entry = data + 64 + (ONENB_SEC_RELOC - 1) * 16;
        size_t reloc_size = os_test_u32(entry + 8);
        const uint8_t *relocs = reloc_size ? data + os_test_u32(entry + 4) : NULL;
        result = os_nb_relocate(arch, sections, imports, import_count, relocs, reloc_size);
    }
    for (i = 0; result == OS_OK && i < (all_sections ? 3u : 1u); i++) {
        if (sections[i].size != 0 &&
            fwrite(sections[i].data, 1, sections[i].size, stdout) != sections[i].size)
            result = OS_ERR_IO;
    }
    if (result != OS_OK) fprintf(stderr, "relocation result=%d\n", (int)result);
    for (i = 0; i < 4; i++) free(sections[i].data);
    free(data);
    return result == OS_OK ? 0 : 1;
}
