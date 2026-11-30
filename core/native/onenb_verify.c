#include "onenb_verify.h"
#include "os_crc32.h"
#include "os_json.h"
#include "os_manifest.h"
#include "os_sha256.h"

#include <limits.h>
#include <string.h>

#define OS_NB_TABLE_END (64u + ONENB_SECTION_COUNT * 16u)

typedef struct {
    const uint8_t *data;
    size_t size;
} os_nb_section_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t position;
} os_nb_reader_t;

static uint16_t os_nb_u16(const uint8_t *data)
{
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t os_nb_u32(const uint8_t *data)
{
    return (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
           ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static bool os_nb_zero(const uint8_t *data, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) if (data[i] != 0) return false;
    return true;
}

static bool os_nb_utf8(const uint8_t *data, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t first = data[i++];
        size_t extra, j;
        if (first == 0) return false;
        if (first < 0x80) continue;
        if (first >= 0xc2 && first <= 0xdf) extra = 1;
        else if (first >= 0xe0 && first <= 0xef) extra = 2;
        else if (first >= 0xf0 && first <= 0xf4) extra = 3;
        else return false;
        if (extra > len - i) return false;
        for (j = 0; j < extra; j++)
            if ((data[i + j] & 0xc0) != 0x80) return false;
        if ((first == 0xe0 && data[i] < 0xa0) ||
            (first == 0xed && data[i] >= 0xa0) ||
            (first == 0xf0 && data[i] < 0x90) ||
            (first == 0xf4 && data[i] >= 0x90)) return false;
        i += extra;
    }
    return true;
}

static bool os_nb_name_is(const uint8_t *name, size_t len, const char *expected)
{
    size_t wanted = strlen(expected);
    return len == wanted && memcmp(name, expected, wanted) == 0;
}

static os_err_t os_nb_symbols(const os_nb_section_t *section, bool imports,
                              uint32_t text_size, uint32_t entry, uint32_t *count_out)
{
    uint32_t count, i;
    size_t table_size;
    bool found_entry = false, found_unload = false;
    if (section->size < 4) return OS_ERR_BAD_FORMAT;
    count = os_nb_u32(section->data);
    if (count > (section->size - 4) / 12 ||
        (imports && count > OS_NB_MAX_IMPORTS)) return OS_ERR_BAD_FORMAT;
    table_size = 4 + (size_t)count * 12;
    for (i = 0; i < count; i++) {
        const uint8_t *symbol = section->data + 4 + (size_t)i * 12;
        uint32_t offset = os_nb_u32(symbol), value = os_nb_u32(symbol + 4);
        uint16_t name_len = os_nb_u16(symbol + 8), kind = os_nb_u16(symbol + 10);
        const uint8_t *name;
        if (offset < table_size || offset > section->size ||
            name_len == 0 || name_len > section->size - offset || kind > 2 ||
            (imports ? value != 0 : value >= text_size))
            return OS_ERR_BAD_FORMAT;
        name = section->data + offset;
        if (!os_nb_utf8(name, name_len)) return OS_ERR_BAD_FORMAT;
        if (!imports && os_nb_name_is(name, name_len, "esnb_main")) {
            if (found_entry || kind != 0 || value != entry) return OS_ERR_BAD_FORMAT;
            found_entry = true;
        } else if (!imports && os_nb_name_is(name, name_len, "esnb_on_unload")) {
            if (found_unload || kind != 0) return OS_ERR_BAD_FORMAT;
            found_unload = true;
        }
    }
    if (!imports && !found_entry) return OS_ERR_BAD_FORMAT;
    *count_out = count;
    return OS_OK;
}

static os_err_t os_nb_relocations(const os_nb_section_t sections[ONENB_SECTION_COUNT],
                                  uint8_t arch, uint32_t imports)
{
    const os_nb_section_t *relocs = &sections[ONENB_SEC_RELOC - 1];
    size_t i;
    bool addend = false;
    if (relocs->size % 8 != 0) return OS_ERR_BAD_FORMAT;
    for (i = 0; i < relocs->size; i += 8) {
        const uint8_t *record = relocs->data + i;
        uint32_t offset = os_nb_u32(record);
        uint8_t section = record[4], type = record[5], symbol = record[6];
        size_t width;
        bool instruction;
        if (record[7] != 0) return OS_ERR_BAD_FORMAT;
        if (type == ONENB_R_ADDEND) {
            if (addend || section != 0 || symbol != 0) return OS_ERR_BAD_FORMAT;
            addend = true;
            continue;
        }
        instruction = type >= ONENB_R_XTENSA_L32R && type <= ONENB_R_RISCV_CALL;
        if (type == ONENB_R_ABS32 || type == ONENB_R_REL32) width = 4;
        else if (type == ONENB_R_ABS64 && arch == ONENB_ARCH_X86_64) width = 8;
        else if (type == ONENB_R_XTENSA_L32R && arch == ONENB_ARCH_XTENSA) width = 3;
        else if (type >= ONENB_R_RISCV_PCREL_HI20 &&
                 type <= ONENB_R_RISCV_CALL && arch == ONENB_ARCH_RISCV32)
            width = type == ONENB_R_RISCV_CALL ? 8 : 4;
        else return OS_ERR_RELOCATION;
        if (instruction != addend || section < ONENB_SEC_TEXT ||
            section > ONENB_SEC_DATA ||
            offset > sections[section - 1].size ||
            width > sections[section - 1].size - offset) return OS_ERR_RELOCATION;
        if (symbol & 0x80u) {
            uint8_t target = symbol & 0x7fu;
            if (target < ONENB_SEC_TEXT || target > ONENB_SEC_BSS ||
                sections[target - 1].size == 0) return OS_ERR_RELOCATION;
        } else if (symbol >= imports) return OS_ERR_UNRESOLVED_SYM;
        addend = false;
    }
    return addend ? OS_ERR_RELOCATION : OS_OK;
}

static int os_nb_read(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_nb_reader_t *reader = (os_nb_reader_t *)user;
    size_t count = reader->size - reader->position;
    if (count > capacity) count = capacity;
    if (count != 0) memcpy(data, reader->data + reader->position, count);
    reader->position += count;
    *len = count;
    return OS_OK;
}

os_err_t os_nb_heap_quota(const char *const *permissions, size_t count, size_t *quota)
{
    bool plain = false, sized = false;
    size_t i, limit = 0;
    if (quota == NULL || (count != 0 && permissions == NULL)) return OS_ERR_INVALID_ARG;
    *quota = 0;
    for (i = 0; i < count; i++) {
        const char *name = permissions[i], *p;
        uint32_t units = 0;
        if (name == NULL) return OS_ERR_INVALID_ARG;
        if (!strcmp(name, "mem")) {
            plain = true;
            continue;
        }
        if (strncmp(name, "mem_", 4)) continue;
        if (sized) return OS_ERR_MANIFEST_INVALID;
        p = name + 4;
        if (*p < '0' || *p > '9') return OS_ERR_MANIFEST_INVALID;
        while (*p >= '0' && *p <= '9') {
            unsigned digit = (unsigned)(*p++ - '0');
            if (units > (UINT32_C(4194303) - digit) / 10u)
                return OS_ERR_MANIFEST_INVALID;
            units = units * 10u + digit;
        }
        if (units == 0 || p[0] != 'k' || p[1] != '\0') return OS_ERR_MANIFEST_INVALID;
        limit = (size_t)units * 1024u;
        sized = true;
    }
    *quota = sized ? limit : plain ? 8192u : 0;
    return OS_OK;
}

static bool os_nb_permission(os_json_t *json, size_t index, void *user)
{
    os_nb_meta_t *meta = (os_nb_meta_t *)user;
    size_t i;
    if (index >= OS_MAX_PERMISSIONS ||
        !os_json_string(json, meta->permissions[index], sizeof(meta->permissions[index]), NULL) ||
        !os_manifest_valid_permission(meta->permissions[index])) return false;
    for (i = 0; i < index; i++)
        if (!strcmp(meta->permissions[i], meta->permissions[index])) return false;
    meta->permission_count++;
    return true;
}

static bool os_nb_provide(os_json_t *json, size_t index, void *user)
{
    os_nb_meta_t *meta = (os_nb_meta_t *)user;
    size_t i;
    if (index >= OS_NB_MAX_PROVIDES ||
        !os_json_string(json, meta->provides[index], sizeof(meta->provides[index]), NULL) ||
        meta->provides[index][0] == '\0') return false;
    for (i = 0; i < index; i++)
        if (!strcmp(meta->provides[i], meta->provides[index])) return false;
    meta->provides_count++;
    return true;
}

static bool os_nb_no_dependency(os_json_t *json, size_t index, void *user)
{
    (void)json; (void)index; (void)user;
    return false;
}

static bool os_nb_meta_member(os_json_t *json, const char *key, void *user)
{
    os_nb_meta_t *meta = (os_nb_meta_t *)user;
    unsigned field;
    uint64_t value;
    if (!strcmp(key, "name")) field = 1u << 0;
    else if (!strcmp(key, "version")) field = 1u << 1;
    else if (!strcmp(key, "uuid")) field = 1u << 2;
    else if (!strcmp(key, "abi")) field = 1u << 3;
    else if (!strcmp(key, "permissions")) field = 1u << 4;
    else if (!strcmp(key, "ram_required")) field = 1u << 5;
    else if (!strcmp(key, "provides_lua")) field = 1u << 6;
    else if (!strcmp(key, "flags")) field = 1u << 7;
    else if (!strcmp(key, "deps")) field = 1u << 8;
    else return os_json_skip(json);
    if (meta->fields & field) return false;
    meta->fields |= field;
    switch (field) {
    case 1u << 0:
        return os_json_string(json, meta->name, sizeof(meta->name), NULL) &&
               meta->name[0] != '\0';
    case 1u << 1:
        return os_json_string(json, meta->version, sizeof(meta->version), NULL) &&
               os_version_valid(meta->version);
    case 1u << 2:
        return os_json_string(json, meta->uuid, sizeof(meta->uuid), NULL) &&
               os_manifest_valid_uuid(meta->uuid);
    case 1u << 3:
    case 1u << 5:
    case 1u << 7:
        if (!os_json_uint(json, &value) || value > UINT32_MAX) return false;
        if (field == (1u << 3)) meta->abi = (uint32_t)value;
        else if (field == (1u << 5)) meta->ram = (uint32_t)value;
        else meta->flags = (uint32_t)value;
        return true;
    case 1u << 4: return os_json_array(json, os_nb_permission, meta);
    case 1u << 6: return os_json_array(json, os_nb_provide, meta);
    case 1u << 8: return os_json_array(json, os_nb_no_dependency, NULL);
    default: return false;
    }
}

static int os_nb_hex(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool os_nb_uuid_matches(const char *text, const uint8_t uuid[16])
{
    size_t i, n = 0;
    for (i = 0; text[i] != '\0';) {
        int high, low;
        if (text[i] == '-') { i++; continue; }
        high = os_nb_hex(text[i++]);
        low = os_nb_hex(text[i++]);
        if (high < 0 || low < 0 || n >= 16 || uuid[n++] != (uint8_t)((high << 4) | low))
            return false;
    }
    return n == 16;
}

static os_err_t os_nb_metadata(const os_pal_t *pal, const os_nb_section_t *section,
                               const uint8_t *header, os_nb_meta_t **out)
{
    os_nb_reader_t reader = { section->data, section->size, 0 };
    os_nb_meta_t *meta = (os_nb_meta_t *)pal->mem_alloc(sizeof(*meta));
    os_json_t json;
    os_err_t result = OS_OK;
    if (meta == NULL) return OS_ERR_NO_MEMORY;
    memset(meta, 0, sizeof(*meta));
    os_json_init_stream(&json, os_nb_read, &reader);
    if (!os_json_object(&json, os_nb_meta_member, meta) || !os_json_done(&json) ||
        (meta->fields & 0x7fu) != 0x7fu)
        result = OS_ERR_MANIFEST_INVALID;
    else if (meta->abi != ONENB_ABI_VERSION) result = OS_ERR_MANIFEST_VERSION;
    else if (meta->ram != os_nb_u32(header + 16) || meta->flags > 15 ||
             (meta->flags | (meta->provides_count != 0 ? 8u : 0u)) != header[7] ||
             !os_nb_uuid_matches(meta->uuid, header + 28))
        result = OS_ERR_MANIFEST_INVALID;
    if (result == OS_OK) {
        const char *permissions[OS_MAX_PERMISSIONS];
        size_t i, quota;
        for (i = 0; i < meta->permission_count; i++) permissions[i] = meta->permissions[i];
        result = os_nb_heap_quota(permissions, meta->permission_count, &quota);
    }
    if (result == OS_OK && out != NULL) *out = meta;
    else pal->mem_free(meta);
    return result;
}

os_err_t os_nb_verify_details(const os_pal_t *pal, const uint8_t *data, size_t len,
                              const uint8_t public_key[32], bool allow_unsigned,
                              os_nb_meta_t **meta)
{
    os_nb_section_t sections[ONENB_SECTION_COUNT];
    os_sha256_t sha;
    uint8_t digest[32], arch;
    char digest_hex[65];
    size_t i, end, previous = OS_NB_TABLE_END;
    uint32_t imports, unused, text_size, entry;
    os_err_t result;
    if (meta != NULL) *meta = NULL;
    if (pal == NULL || pal->arch == NULL || pal->mem_alloc == NULL ||
        pal->mem_free == NULL || data == NULL) return OS_ERR_INVALID_ARG;
    if (len < OS_NB_TABLE_END + ONENB_SIGNATURE_SIZE || len > UINT32_MAX ||
        os_nb_u32(data + 12) != len) return OS_ERR_BAD_FORMAT;
    if (os_nb_u32(data) != ONENB_MAGIC || data[4] != ONENB_VERSION ||
        (data[7] & 0xf0u) != 0 || !os_nb_zero(data + 20, 8) ||
        !os_nb_zero(data + 48, 12)) return OS_ERR_BAD_FORMAT;
    if (os_nb_u32(data + 60) != os_crc32(data, 60)) return OS_ERR_CHECKSUM;
    if (!strcmp(pal->arch, "xtensa")) arch = ONENB_ARCH_XTENSA;
    else if (!strcmp(pal->arch, "riscv32")) arch = ONENB_ARCH_RISCV32;
    else if (!strcmp(pal->arch, "x86_64")) arch = ONENB_ARCH_X86_64;
    else return OS_ERR_ARCH;
    if (data[5] != arch) return OS_ERR_ARCH;
    if (data[6] != ONENB_ABI_VERSION) return OS_ERR_MANIFEST_VERSION;
    end = len - ONENB_SIGNATURE_SIZE;
    memset(sections, 0, sizeof(sections));
    for (i = 0; i < ONENB_SECTION_COUNT; i++) {
        const uint8_t *record = data + 64 + i * 16;
        uint32_t offset = os_nb_u32(record + 4), size = os_nb_u32(record + 8);
        uint8_t alignment = record[1];
        if (record[0] != i + 1 || alignment > 16 || os_nb_u16(record + 2) != 0 ||
            os_nb_u32(record + 12) != 0) return OS_ERR_BAD_FORMAT;
        sections[i].size = size;
        if (i == ONENB_SEC_BSS - 1 || size == 0) {
            if (offset != 0) return OS_ERR_BAD_FORMAT;
        } else {
            if (offset < previous || offset > end || size > end - offset ||
                (offset & (((uint32_t)1 << alignment) - 1u)) != 0)
                return OS_ERR_BAD_FORMAT;
            sections[i].data = data + offset;
            previous = (size_t)offset + size;
        }
    }
    text_size = (uint32_t)sections[ONENB_SEC_TEXT - 1].size;
    entry = os_nb_u32(data + 8);
    if (text_size == 0 || entry >= text_size ||
        (uint64_t)sections[ONENB_SEC_DATA - 1].size +
        sections[ONENB_SEC_BSS - 1].size > os_nb_u32(data + 16))
        return OS_ERR_BAD_FORMAT;
    result = os_nb_symbols(&sections[ONENB_SEC_EXPORTS - 1], false,
                           text_size, entry, &unused);
    if (result != OS_OK) return result;
    result = os_nb_symbols(&sections[ONENB_SEC_IMPORTS - 1], true,
                           text_size, entry, &imports);
    if (result != OS_OK) return result;
    result = os_nb_relocations(sections, arch, imports);
    if (result != OS_OK) return result;
    if (sections[ONENB_SEC_META - 1].size == 0) return OS_ERR_MANIFEST_INVALID;
    os_sha256_init(&sha);
    os_sha256_update(&sha, data, end);
    os_sha256_final(&sha, digest);
    os_sha256_hex(digest, digest_hex);
    if (memcmp(data + end, digest_hex, 64) != 0) return OS_ERR_CHECKSUM;
    if (os_nb_zero(data + end + 64, 64)) {
        if (!allow_unsigned) return OS_ERR_SIGNATURE;
    } else {
        if (public_key == NULL || pal->ed25519_verify == NULL ||
            pal->ed25519_verify(public_key, digest, sizeof(digest), data + end + 64) != 0)
            return OS_ERR_SIGNATURE;
    }
    return os_nb_metadata(pal, &sections[ONENB_SEC_META - 1], data, meta);
}

os_err_t os_nb_verify(const os_pal_t *pal, const uint8_t *data, size_t len,
                      const uint8_t public_key[32], bool allow_unsigned)
{
    return os_nb_verify_details(pal, data, len, public_key, allow_unsigned, NULL);
}
