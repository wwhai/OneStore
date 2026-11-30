#include "onenb_reloc.h"

#include <limits.h>

static uint32_t os_nb_reloc_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static uint64_t os_nb_reloc_u64(const uint8_t *data)
{
    return (uint64_t)os_nb_reloc_u32(data) |
           ((uint64_t)os_nb_reloc_u32(data + 4) << 32);
}

static void os_nb_reloc_put(uint8_t *data, uint32_t value)
{
    data[0] = (uint8_t)value;
    data[1] = (uint8_t)(value >> 8);
    data[2] = (uint8_t)(value >> 16);
    data[3] = (uint8_t)(value >> 24);
}

static int64_t os_nb_signed32(uint32_t value)
{
    return value <= INT32_MAX ? (int64_t)value : (int64_t)value - INT64_C(0x100000000);
}

static int64_t os_nb_signed64(uint64_t value)
{
    return value <= INT64_MAX ? (int64_t)value : -1 - (int64_t)(UINT64_MAX - value);
}

static bool os_nb_add(uintptr_t base, int64_t addend, uintptr_t *out)
{
    if (addend >= 0) {
        uint64_t value = (uint64_t)addend;
        if (value > UINTPTR_MAX - base) return false;
        *out = base + (uintptr_t)value;
    } else {
        uint64_t value = (uint64_t)(-(addend + 1)) + 1u;
        if (value > base) return false;
        *out = base - (uintptr_t)value;
    }
    return true;
}

static bool os_nb_delta(uintptr_t target, uintptr_t place, int64_t *out)
{
    if (target >= place) {
        uintptr_t magnitude = target - place;
        if (magnitude > INT32_MAX) return false;
        *out = (int64_t)magnitude;
    } else {
        uintptr_t magnitude = place - target;
        if (magnitude > UINT32_C(0x80000000)) return false;
        *out = -(int64_t)magnitude;
    }
    return true;
}

static int64_t os_nb_high20(int64_t delta)
{
    int64_t rounded = delta + 2048;
    return rounded >= 0 ? rounded / 4096 : -((-rounded + 4095) / 4096);
}

static os_err_t os_nb_riscv(uint8_t type, uint8_t *patch,
                             uintptr_t place, uintptr_t target)
{
    uint32_t word = os_nb_reloc_u32(patch), opcode = word & 0x7fu;
    int64_t delta, high, low;
    uint32_t immediate;
    if ((place & 1u) != 0 || !os_nb_delta(target, place, &delta))
        return OS_ERR_RELOCATION;
    if (type == ONENB_R_RISCV_BRANCH) {
        if (opcode != 0x63 || delta % 2 != 0 || delta < -4096 || delta > 4094)
            return OS_ERR_RELOCATION;
        immediate = (uint32_t)delta & 0x1fffu;
        word = (word & ~UINT32_C(0xfe000f80)) |
               (((immediate >> 12) & 1u) << 31) |
               (((immediate >> 5) & 0x3fu) << 25) |
               (((immediate >> 1) & 0x0fu) << 8) |
               (((immediate >> 11) & 1u) << 7);
        os_nb_reloc_put(patch, word);
        return OS_OK;
    }
    if (type == ONENB_R_RISCV_JAL) {
        if (opcode != 0x6f || delta % 2 != 0 || delta < -1048576 || delta > 1048574)
            return OS_ERR_RELOCATION;
        immediate = (uint32_t)delta & 0x1fffffu;
        word = (word & UINT32_C(0xfff)) |
               (((immediate >> 20) & 1u) << 31) |
               (((immediate >> 1) & 0x3ffu) << 21) |
               (((immediate >> 11) & 1u) << 20) |
               (((immediate >> 12) & 0xffu) << 12);
        os_nb_reloc_put(patch, word);
        return OS_OK;
    }
    high = os_nb_high20(delta);
    /* RV32 arithmetic wraps, so rounded +0x80000 is a valid high field. */
    if (high < -524288 || high > 524288) return OS_ERR_RELOCATION;
    low = delta - high * 4096;
    immediate = (uint32_t)low & 0xfffu;
    if (type == ONENB_R_RISCV_PCREL_HI20) {
        if (opcode != 0x17) return OS_ERR_RELOCATION;
        word = (word & UINT32_C(0xfff)) | (((uint32_t)high & 0xfffffu) << 12);
    } else if (type == ONENB_R_RISCV_PCREL_LO12_I) {
        if (opcode != 0x03 && opcode != 0x07 && opcode != 0x13 &&
            opcode != 0x1b && opcode != 0x67) return OS_ERR_RELOCATION;
        word = (word & UINT32_C(0x000fffff)) | (immediate << 20);
    } else if (type == ONENB_R_RISCV_PCREL_LO12_S) {
        if (opcode != 0x23 && opcode != 0x27) return OS_ERR_RELOCATION;
        word = (word & ~UINT32_C(0xfe000f80)) |
               (((immediate >> 5) & 0x7fu) << 25) |
               ((immediate & 0x1fu) << 7);
    } else if (type == ONENB_R_RISCV_CALL) {
        uint32_t second = os_nb_reloc_u32(patch + 4);
        if (opcode != 0x17 || (second & 0x707fu) != 0x67 ||
            ((word >> 7) & 0x1fu) != ((second >> 15) & 0x1fu))
            return OS_ERR_RELOCATION;
        word = (word & UINT32_C(0xfff)) | (((uint32_t)high & 0xfffffu) << 12);
        second = (second & UINT32_C(0x000fffff)) | (immediate << 20);
        os_nb_reloc_put(patch + 4, second);
    } else {
        return OS_ERR_RELOCATION;
    }
    os_nb_reloc_put(patch, word);
    return OS_OK;
}

static os_err_t os_nb_xtensa(uint8_t *patch, uintptr_t place, uintptr_t target)
{
    uintptr_t aligned;
    int64_t delta;
    uint16_t immediate;
    if ((patch[0] & 15u) != 1 || place > UINTPTR_MAX - 3u || (target & 3u) != 0)
        return OS_ERR_RELOCATION;
    aligned = (place + 3u) & ~(uintptr_t)3u;
    if (!os_nb_delta(target, aligned, &delta) || delta >= 0 ||
        delta < -262144 || delta % 4 != 0) return OS_ERR_RELOCATION;
    immediate = (uint16_t)(delta / 4);
    patch[1] = (uint8_t)immediate;
    patch[2] = (uint8_t)(immediate >> 8);
    return OS_OK;
}

os_err_t os_nb_relocate(onenb_arch_t arch, os_nb_reloc_section_t sections[4],
                        const uintptr_t *imports, size_t import_count,
                        const uint8_t *records, size_t records_size)
{
    size_t i;
    int64_t addend = 0;
    bool pending = false;
    if (sections == NULL || (records == NULL && records_size != 0) ||
        (imports == NULL && import_count != 0) || import_count > 128 ||
        (arch != ONENB_ARCH_XTENSA && arch != ONENB_ARCH_RISCV32 &&
         arch != ONENB_ARCH_X86_64)) return OS_ERR_INVALID_ARG;
    if (records_size % 8 != 0) return OS_ERR_RELOCATION;
    for (i = 0; i < records_size; i += 8) {
        const uint8_t *record = records + i;
        uint32_t offset = os_nb_reloc_u32(record);
        uint8_t section = record[4], type = record[5], symbol = record[6];
        bool instruction = type >= ONENB_R_XTENSA_L32R && type <= ONENB_R_RISCV_CALL;
        size_t width;
        uintptr_t base, target, place;
        uint8_t *patch;
        int64_t delta;
        os_err_t result;
        if (record[7] != 0) return OS_ERR_RELOCATION;
        if (type == ONENB_R_ADDEND) {
            if (pending || section != 0 || symbol != 0) return OS_ERR_RELOCATION;
            addend = os_nb_signed32(offset);
            pending = true;
            continue;
        }
        if (type == ONENB_R_ABS32 || type == ONENB_R_REL32) width = 4;
        else if (type == ONENB_R_ABS64 && arch == ONENB_ARCH_X86_64) width = 8;
        else if (type == ONENB_R_XTENSA_L32R && arch == ONENB_ARCH_XTENSA) width = 3;
        else if (type >= ONENB_R_RISCV_PCREL_HI20 &&
                 type <= ONENB_R_RISCV_CALL && arch == ONENB_ARCH_RISCV32)
            width = type == ONENB_R_RISCV_CALL ? 8 : 4;
        else return OS_ERR_RELOCATION;
        if (pending != instruction || section < ONENB_SEC_TEXT ||
            section > ONENB_SEC_DATA || sections[section - 1].data == NULL ||
            offset > sections[section - 1].size ||
            width > sections[section - 1].size - offset ||
            offset > UINTPTR_MAX - sections[section - 1].address)
            return OS_ERR_RELOCATION;
        patch = sections[section - 1].data + offset;
        place = sections[section - 1].address + offset;
        if (symbol & 0x80u) {
            uint8_t target_section = symbol & 0x7fu;
            if (target_section < ONENB_SEC_TEXT || target_section > ONENB_SEC_BSS ||
                sections[target_section - 1].data == NULL ||
                sections[target_section - 1].size == 0) return OS_ERR_RELOCATION;
            base = sections[target_section - 1].address;
        } else {
            if (symbol >= import_count || imports[symbol] == 0) return OS_ERR_UNRESOLVED_SYM;
            base = imports[symbol];
        }
        if (!instruction) addend = type == ONENB_R_ABS64
            ? os_nb_signed64(os_nb_reloc_u64(patch))
            : os_nb_signed32(os_nb_reloc_u32(patch));
        if (!os_nb_add(base, addend, &target)) return OS_ERR_RELOCATION;
        pending = false;
        if (type == ONENB_R_ABS32) {
            if (target > UINT32_MAX) return OS_ERR_RELOCATION;
            os_nb_reloc_put(patch, (uint32_t)target);
        } else if (type == ONENB_R_ABS64) {
            uint64_t value = (uint64_t)target;
            os_nb_reloc_put(patch, (uint32_t)value);
            os_nb_reloc_put(patch + 4, (uint32_t)(value >> 32));
        } else if (type == ONENB_R_REL32) {
            if (place > UINTPTR_MAX - 4u || !os_nb_delta(target, place + 4u, &delta))
                return OS_ERR_RELOCATION;
            os_nb_reloc_put(patch, (uint32_t)delta);
        } else {
            result = type == ONENB_R_XTENSA_L32R
                ? os_nb_xtensa(patch, place, target)
                : os_nb_riscv(type, patch, place, target);
            if (result != OS_OK) return result;
        }
    }
    return pending ? OS_ERR_RELOCATION : OS_OK;
}
