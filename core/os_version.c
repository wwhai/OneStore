#include "os_manifest.h"

#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t major, minor, patch;
} os_semver_t;

static bool os_semver_parse(const char *text, os_semver_t *version)
{
    uint32_t *parts[3] = { &version->major, &version->minor, &version->patch };
    size_t i;
    if (text == NULL) return false;
    for (i = 0; i < 3; i++) {
        uint32_t n = 0;
        const char *start = text;
        if (*text < '0' || *text > '9') return false;
        while (*text >= '0' && *text <= '9') {
            unsigned digit = (unsigned)(*text++ - '0');
            if (n > (UINT32_MAX - digit) / 10) return false;
            n = n * 10 + digit;
        }
        if (text - start > 1 && *start == '0') return false;
        *parts[i] = n;
        if (i != 2 && *text++ != '.') return false;
    }
    return *text == '\0';
}

static int os_semver_compare(const os_semver_t *a, const os_semver_t *b)
{
    if (a->major != b->major) return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor) return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch) return a->patch < b->patch ? -1 : 1;
    return 0;
}

bool os_version_valid(const char *version)
{
    os_semver_t parsed;
    return os_semver_parse(version, &parsed);
}

int os_version_cmp(const char *a, const char *b)
{
    os_semver_t av, bv;
    if (!os_semver_parse(a, &av) || !os_semver_parse(b, &bv))
        return OS_VERSION_INVALID;
    return os_semver_compare(&av, &bv);
}

bool os_version_satisfies(const char *version, const char *constraint)
{
    os_semver_t have, required;
    bool caret;
    if (constraint == NULL) return false;
    caret = *constraint == '^';
    if (caret) constraint++;
    if (!os_semver_parse(version, &have) || !os_semver_parse(constraint, &required))
        return false;
    if (!caret) return os_semver_compare(&have, &required) == 0;
    if (os_semver_compare(&have, &required) < 0) return false;
    if (required.major != 0) return have.major == required.major;
    if (required.minor != 0) return have.major == 0 && have.minor == required.minor;
    return have.major == 0 && have.minor == 0 && have.patch == required.patch;
}
