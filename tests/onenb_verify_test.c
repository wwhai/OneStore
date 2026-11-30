#include "os_native.h"
#include "os_sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static void os_test_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static uint32_t os_test_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;
    size_t i;
    unsigned bit;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
    }
    return crc ^ 0xffffffffu;
}

static void os_test_seal(uint8_t *data, size_t len)
{
    os_sha256_t sha;
    uint8_t digest[32];
    os_test_u32(data + 60, os_test_crc32(data, 60));
    os_sha256_init(&sha);
    os_sha256_update(&sha, data, len - ONENB_SIGNATURE_SIZE);
    os_sha256_final(&sha, digest);
    os_sha256_hex(digest, (char *)(data + len - ONENB_SIGNATURE_SIZE));
}

static size_t os_test_file(uint8_t *data, size_t capacity)
{
    static const char meta[] =
        "{\"name\":\"probe\",\"version\":\"1.0.0\","
        "\"uuid\":\"f24beac4-7f6b-4b13-8799-6ec222550f75\","
        "\"abi\":2,\"permissions\":[],\"ram_required\":0,\"provides_lua\":[]}";
    static const uint8_t uuid[16] = {
        0xf2,0x4b,0xea,0xc4,0x7f,0x6b,0x4b,0x13,
        0x87,0x99,0x6e,0xc2,0x22,0x55,0x0f,0x75
    };
    const size_t metadata = 228, body_len = metadata + sizeof(meta) - 1;
    size_t i, len = body_len + ONENB_SIGNATURE_SIZE;
    if (len > capacity) return 0;
    memset(data, 0, len);
    os_test_u32(data, ONENB_MAGIC);
    data[4] = ONENB_VERSION;
    data[5] = ONENB_ARCH_X86_64;
    data[6] = ONENB_ABI_VERSION;
    os_test_u32(data + 12, (uint32_t)len);
    memcpy(data + 28, uuid, sizeof(uuid));
    for (i = 0; i < ONENB_SECTION_COUNT; i++) data[64 + i * 16] = (uint8_t)(i + 1);
    os_test_u32(data + 68, 192);
    os_test_u32(data + 72, 1);
    data[64 + 5 * 16 + 1] = 2;
    os_test_u32(data + 64 + 5 * 16 + 4, 196);
    os_test_u32(data + 64 + 5 * 16 + 8, 25);
    data[64 + 6 * 16 + 1] = 2;
    os_test_u32(data + 64 + 6 * 16 + 4, 224);
    os_test_u32(data + 64 + 6 * 16 + 8, 4);
    os_test_u32(data + 64 + 7 * 16 + 4, (uint32_t)metadata);
    os_test_u32(data + 64 + 7 * 16 + 8, (uint32_t)(sizeof(meta) - 1));
    data[192] = 0xc3;
    os_test_u32(data + 196, 1);
    os_test_u32(data + 200, 16);
    data[208] = 9;
    memcpy(data + 212, "esnb_main", 9);
    memcpy(data + metadata, meta, sizeof(meta) - 1);
    os_test_seal(data, len);
    data[body_len + 64] = 0;
    return len;
}

static int os_test_signature(const uint8_t key[32], const uint8_t *message,
                             size_t len, const uint8_t signature[64])
{
    return key[0] == 7 && message != NULL && len == 32 && signature[0] == 0x55 ? 0 : -1;
}

static size_t os_test_allocations;
static bool os_test_fail_alloc;

static void *os_test_alloc(size_t size)
{
    void *result;
    if (os_test_fail_alloc) return NULL;
    result = malloc(size);
    if (result != NULL) os_test_allocations++;
    return result;
}

static void os_test_free(void *ptr)
{
    if (ptr != NULL) {
        os_test_allocations--;
        free(ptr);
    }
}

static size_t os_test_relocation_file(uint8_t *data, size_t capacity)
{
    size_t len = os_test_file(data, capacity);
    if (len == 0 || len + 8 > capacity) return 0;
    memmove(data + 204, data + 196, len - 196);
    len += 8;
    memset(data + 196, 0, 8);
    os_test_u32(data + 12, (uint32_t)len);
    os_test_u32(data + 72, 4);
    data[64 + 4 * 16 + 1] = 2;
    os_test_u32(data + 64 + 4 * 16 + 4, 196);
    os_test_u32(data + 64 + 4 * 16 + 8, 8);
    os_test_u32(data + 64 + 5 * 16 + 4, 204);
    os_test_u32(data + 64 + 6 * 16 + 4, 232);
    os_test_u32(data + 64 + 7 * 16 + 4, 236);
    data[196 + 4] = ONENB_SEC_TEXT;
    data[196 + 5] = ONENB_R_ABS32;
    data[196 + 6] = 0x80 | ONENB_SEC_TEXT;
    os_test_seal(data, len);
    return len;
}

int main(void)
{
    uint8_t data[1024], key[32] = { 7 };
    os_pal_t pal = { .arch = "x86_64", .mem_alloc = os_test_alloc, .mem_free = os_test_free,
                     .ed25519_verify = os_test_signature };
    size_t len = os_test_file(data, sizeof(data));
    CHECK(len != 0);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_OK);
    CHECK(os_nb_verify(&pal, data, len, NULL, false) == OS_ERR_SIGNATURE);
    CHECK(os_nb_verify(&pal, data, len - 1, NULL, true) == OS_ERR_BAD_FORMAT);
    data[6] = 1;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_MANIFEST_VERSION);
    data[6] = ONENB_ABI_VERSION;
    os_test_seal(data, len);
    pal.arch = "riscv32";
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_ARCH);
    pal.arch = "x86_64";
    data[6] = ONENB_ABI_VERSION + 1;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_MANIFEST_VERSION);
    data[6] = ONENB_ABI_VERSION;
    os_test_seal(data, len);
    data[60] ^= 1;
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_CHECKSUM);
    os_test_seal(data, len);
    data[192] ^= 1;
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_CHECKSUM);
    data[192] ^= 1;
    os_test_u32(data + 68, 64);
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_BAD_FORMAT);
    os_test_u32(data + 68, 192);
    os_test_seal(data, len);
    data[len - 64] = 0x55;
    CHECK(os_nb_verify(&pal, data, len, key, false) == OS_OK);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_SIGNATURE);
    data[len - 64] = 0x56;
    CHECK(os_nb_verify(&pal, data, len, key, true) == OS_ERR_SIGNATURE);
    len = os_test_file(data, sizeof(data));
    os_test_fail_alloc = true;
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_NO_MEMORY);
    os_test_fail_alloc = false;
    data[28] ^= 1;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_MANIFEST_INVALID);
    data[28] ^= 1;
    data[7] = 8;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_MANIFEST_INVALID);
    len = os_test_relocation_file(data, sizeof(data));
    CHECK(len != 0 && os_nb_verify(&pal, data, len, NULL, true) == OS_OK);
    data[196 + 5] = ONENB_R_XTENSA_L32R;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_RELOCATION);
    data[196 + 5] = ONENB_R_ABS32;
    data[196 + 6] = 0;
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_UNRESOLVED_SYM);
    data[196 + 6] = 0x80 | ONENB_SEC_TEXT;
    os_test_u32(data + 196, 1);
    os_test_seal(data, len);
    CHECK(os_nb_verify(&pal, data, len, NULL, true) == OS_ERR_RELOCATION);
    CHECK(os_test_allocations == 0);
    return 0;
}
