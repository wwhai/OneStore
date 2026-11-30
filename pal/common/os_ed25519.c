#include "os_ed25519.h"
#include "os_store.h"

#include <monocypher-ed25519.h>

int os_ed25519_verify_stream(const uint8_t public_key[32],
                             const uint8_t signature[64],
                             os_stream_read_cb read, void *user)
{
    crypto_sha512_ctx context;
    uint8_t buffer[512], digest[64], reduced[32];
    int result;
    size_t len;
    if (public_key == NULL || signature == NULL || read == NULL)
        return OS_ERR_INVALID_ARG;
    /* Ed25519 verifies the reduced SHA-512(R || public key || message). */
    crypto_sha512_init(&context);
    crypto_sha512_update(&context, signature, 32);
    crypto_sha512_update(&context, public_key, 32);
    for (;;) {
        len = 0;
        result = read(user, buffer, sizeof(buffer), &len);
        if (result != OS_OK || len > sizeof(buffer)) {
            crypto_wipe(&context, sizeof(context));
            return result < 0 ? result : OS_ERR_IO;
        }
        if (len == 0) break;
        crypto_sha512_update(&context, buffer, len);
    }
    crypto_sha512_final(&context, digest);
    crypto_eddsa_reduce(reduced, digest);
    result = crypto_eddsa_check_equation(signature, public_key, reduced);
    crypto_wipe(digest, sizeof(digest));
    crypto_wipe(reduced, sizeof(reduced));
    return result == 0 ? OS_OK : OS_ERR_SIGNATURE;
}
