#include "os_sha256.h"

#include <stdio.h>
#include <string.h>

static int os_check_hash(const char *text, const char *expected)
{
    os_sha256_t ctx;
    uint8_t digest[32];
    char hex[65];
    size_t len = strlen(text), i;
    os_sha256_init(&ctx);
    for (i = 0; i < len; i++) os_sha256_update(&ctx, (const uint8_t *)text + i, 1);
    os_sha256_final(&ctx, digest);
    os_sha256_hex(digest, hex);
    if (strcmp(hex, expected)) {
        fprintf(stderr, "SHA-256 mismatch: %s\n", hex);
        return 1;
    }
    return 0;
}

int main(void)
{
    return os_check_hash("", "e3b0c44298fc1c149afbf4c8996fb924"
                             "27ae41e4649b934ca495991b7852b855") ||
           os_check_hash("abc", "ba7816bf8f01cfea414140de5dae2223"
                                "b00361a396177a9cb410ff61f20015ad") ||
           os_check_hash("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                         "248d6a61d20638b8e5c026930c3e6039"
                         "a33ce45964ff2167f6ecedd419db06c1");
}
