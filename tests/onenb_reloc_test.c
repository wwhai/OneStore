#include "onenb_reloc.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static void os_test_put(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint32_t os_test_get(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void os_test_record(uint8_t *record, uint32_t offset,
                           uint8_t section, uint8_t type, uint8_t symbol)
{
    os_test_put(record, offset);
    record[4] = section;
    record[5] = type;
    record[6] = symbol;
    record[7] = 0;
}

static int os_test_generic(void)
{
    uint8_t text[8] = { 3, 0, 0, 0, 0xff, 0xff, 0xff, 0xff };
    uint8_t rodata[4] = {0}, records[16];
    uintptr_t imports[1] = { UINT32_MAX };
    os_nb_reloc_section_t sections[4] = {
        { text, sizeof(text), 0x1000 }, { rodata, sizeof(rodata), 0x2000 },
        { NULL, 0, 0 }, { NULL, 0, 0 }
    };
    os_test_record(records, 0, ONENB_SEC_TEXT, ONENB_R_ABS32,
                   0x80 | ONENB_SEC_RODATA);
    os_test_record(records + 8, 4, ONENB_SEC_TEXT, ONENB_R_REL32,
                   0x80 | ONENB_SEC_RODATA);
    CHECK(os_nb_relocate(ONENB_ARCH_X86_64, sections, NULL, 0,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text) == 0x2003 && os_test_get(text + 4) == 0xff7);
    os_test_put(text, 1);
    os_test_record(records, 0, ONENB_SEC_TEXT, ONENB_R_ABS32, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_X86_64, sections, imports, 1,
                         records, 8) == OS_ERR_RELOCATION);
    CHECK(os_nb_relocate(ONENB_ARCH_X86_64, sections, NULL, 0,
                         records, 8) == OS_ERR_UNRESOLVED_SYM);
    os_test_record(records, 5, ONENB_SEC_TEXT, ONENB_R_ABS32,
                   0x80 | ONENB_SEC_RODATA);
    CHECK(os_nb_relocate(ONENB_ARCH_X86_64, sections, NULL, 0,
                         records, 8) == OS_ERR_RELOCATION);
    return 0;
}

static int os_test_xtensa(void)
{
    uint8_t text[20] = {0}, rodata[4] = {0}, records[16];
    os_nb_reloc_section_t sections[4] = {
        { text, sizeof(text), 0x1000 }, { rodata, sizeof(rodata), 0x2000 },
        { NULL, 0, 0 }, { NULL, 0, 0 }
    };
    text[16] = 0x21;
    os_test_record(records, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 8, 16, ONENB_SEC_TEXT, ONENB_R_XTENSA_L32R,
                   0x80 | ONENB_SEC_TEXT);
    CHECK(os_nb_relocate(ONENB_ARCH_XTENSA, sections, NULL, 0,
                         records, sizeof(records)) == OS_OK);
    CHECK(text[16] == 0x21 && text[17] == 0xfc && text[18] == 0xff);
    os_test_record(records + 8, 16, ONENB_SEC_TEXT, ONENB_R_XTENSA_L32R,
                   0x80 | ONENB_SEC_RODATA);
    CHECK(os_nb_relocate(ONENB_ARCH_XTENSA, sections, NULL, 0,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    return 0;
}

static int os_test_x86_abs64(void)
{
    uint8_t text[8], records[8];
    uintptr_t imports[1] = {
        UINTPTR_MAX > UINT32_MAX ? (uintptr_t)UINT64_C(0x123456780000) : UINTPTR_MAX - 100
    };
    os_nb_reloc_section_t sections[4] = {
        { text, sizeof(text), 0x1000 }, { NULL, 0, 0 },
        { NULL, 0, 0 }, { NULL, 0, 0 }
    };
    uint64_t expected = (uint64_t)imports[0] - 3u;
    os_test_put(text, UINT32_MAX - 2u);
    os_test_put(text + 4, UINT32_MAX);
    os_test_record(records, 0, ONENB_SEC_TEXT, ONENB_R_ABS64, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_X86_64, sections, imports, 1,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text) == (uint32_t)expected &&
          os_test_get(text + 4) == (uint32_t)(expected >> 32));
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    return 0;
}

static int os_test_riscv(void)
{
    uint8_t text[24] = {0}, rodata[4] = {0}, records[80];
    uintptr_t imports[2] = { 0x1018, 0x2234 };
    os_nb_reloc_section_t sections[4] = {
        { text, sizeof(text), 0x1000 }, { rodata, sizeof(rodata), 0x2234 },
        { NULL, 0, 0 }, { NULL, 0, 0 }
    };
    os_test_put(text, 0x00000297);
    os_test_put(text + 4, 0x00028293);
    os_test_put(text + 8, 0x000000ef);
    os_test_put(text + 12, 0x00000063);
    os_test_put(text + 16, 0x00000097);
    os_test_put(text + 20, 0x000080e7);
    os_test_record(records, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 8, 0, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_HI20,
                   0x80 | ONENB_SEC_RODATA);
    os_test_record(records + 16, 4, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 24, 4, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_LO12_I,
                   0x80 | ONENB_SEC_RODATA);
    os_test_record(records + 32, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 40, 8, ONENB_SEC_TEXT, ONENB_R_RISCV_JAL, 0);
    os_test_record(records + 48, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 56, 12, ONENB_SEC_TEXT, ONENB_R_RISCV_BRANCH, 0);
    os_test_record(records + 64, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 72, 16, ONENB_SEC_TEXT, ONENB_R_RISCV_CALL, 1);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 2,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text) == 0x00001297);
    CHECK(os_test_get(text + 4) == 0x23428293);
    CHECK(os_test_get(text + 8) == 0x010000ef);
    CHECK(os_test_get(text + 12) == 0x00000663);
    CHECK(os_test_get(text + 16) == 0x00001097);
    CHECK(os_test_get(text + 20) == 0x224080e7);
    os_test_record(records, 0, 0, ONENB_R_ADDEND, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 2,
                         records, 8) == OS_ERR_RELOCATION);
    return 0;
}

static int os_test_riscv_errors(void)
{
    uint8_t text[24] = {0}, records[16];
    uintptr_t imports[1] = { 0x1ffc };
    os_nb_reloc_section_t sections[4] = {
        { text, sizeof(text), 0x1000 }, { NULL, 0, 0 },
        { NULL, 0, 0 }, { NULL, 0, 0 }
    };
    os_test_put(text, 0x0002a023);
    os_test_record(records, 0, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 8, 0, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_LO12_S, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text) == 0xfe02ae23);
    os_test_put(text + 16, 0x00000063);
    imports[0] = 0x1000;
    os_test_record(records + 8, 16, ONENB_SEC_TEXT, ONENB_R_RISCV_BRANCH, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text + 16) == 0xfe0008e3);
    imports[0] = 0x1001;
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    os_test_put(text + 8, 0x000000ef);
    imports[0] = 0x210000;
    os_test_record(records + 8, 8, ONENB_SEC_TEXT, ONENB_R_RISCV_JAL, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    os_test_put(text, 0x00000293);
    imports[0] = 0x2000;
    os_test_record(records + 8, 0, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_HI20, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    os_test_put(text, 0x00000297);
    os_test_put(text + 4, 0x000080e7);
    os_test_record(records + 8, 0, ONENB_SEC_TEXT, ONENB_R_RISCV_CALL, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_ERR_RELOCATION);
    CHECK(os_test_get(text) == 0x00000297 && os_test_get(text + 4) == 0x000080e7);
    imports[0] = 0x80000800;
    os_test_put(text, 0x00000297);
    os_test_put(text + 4, 0x00028293);
    os_test_record(records + 8, 0, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_HI20, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text) == 0x80000297);
    os_test_record(records, 4, 0, ONENB_R_ADDEND, 0);
    os_test_record(records + 8, 4, ONENB_SEC_TEXT, ONENB_R_RISCV_PCREL_LO12_I, 0);
    CHECK(os_nb_relocate(ONENB_ARCH_RISCV32, sections, imports, 1,
                         records, sizeof(records)) == OS_OK);
    CHECK(os_test_get(text + 4) == 0x80028293);
    return 0;
}

int main(void)
{
    return os_test_generic() || os_test_x86_abs64() || os_test_xtensa() || os_test_riscv() ||
           os_test_riscv_errors();
}
