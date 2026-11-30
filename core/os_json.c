#include "os_json.h"
#include "os_store.h"

#include <limits.h>
#include <string.h>

#define OS_JSON_MAX_DEPTH 16

static int os_json_peek(os_json_t *json)
{
    size_t len = 0;
    int result;
    if (json->cur != json->end) return (unsigned char)*json->cur;
    if (json->read == NULL || json->exhausted || json->error != OS_OK) return -1;
    result = json->read(json->reader, json->buffer, sizeof(json->buffer), &len);
    if (result != OS_OK || len > sizeof(json->buffer)) {
        json->error = result < 0 ? result : OS_ERR_IO;
        return -1;
    }
    if (len == 0) {
        json->exhausted = true;
        return -1;
    }
    json->cur = (const char *)json->buffer;
    json->end = json->cur + len;
    return (unsigned char)*json->cur;
}

static int os_json_get(os_json_t *json)
{
    int ch = os_json_peek(json);
    if (ch >= 0) json->cur++;
    return ch;
}

static void os_json_ws(os_json_t *json)
{
    int ch = os_json_peek(json);
    while (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
        json->cur++;
        ch = os_json_peek(json);
    }
}

static bool os_json_take(os_json_t *json, char ch)
{
    os_json_ws(json);
    if (os_json_peek(json) != ch) return false;
    json->cur++;
    return true;
}

static int os_json_hex(int ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static bool os_json_hex4(os_json_t *json, uint32_t *value)
{
    unsigned i;
    uint32_t result = 0;
    for (i = 0; i < 4; i++) {
        int digit = os_json_hex(os_json_get(json));
        if (digit < 0) return false;
        result = (result << 4) | (uint32_t)digit;
    }
    *value = result;
    return true;
}

static bool os_json_codepoint(os_json_t *json, uint32_t *value)
{
    uint32_t cp;
    unsigned count, i;
    int ch = os_json_get(json);
    if (ch < 0) return false;
    if (ch == '\\') {
        ch = os_json_get(json);
        if (ch == '"' || ch == '\\' || ch == '/') cp = (uint32_t)ch;
        else if (ch == 'b') cp = '\b';
        else if (ch == 'f') cp = '\f';
        else if (ch == 'n') cp = '\n';
        else if (ch == 'r') cp = '\r';
        else if (ch == 't') cp = '\t';
        else if (ch == 'u') {
            if (!os_json_hex4(json, &cp)) return false;
            if (cp >= 0xd800 && cp <= 0xdbff) {
                uint32_t low;
                if (os_json_get(json) != '\\' || os_json_get(json) != 'u' ||
                    !os_json_hex4(json, &low) || low < 0xdc00 || low > 0xdfff)
                    return false;
                cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
            } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
        } else return false;
    } else if (ch < 0x20 || ch == '"') return false;
    else if (ch < 0x80) cp = (uint32_t)ch;
    else {
        if (ch >= 0xc2 && ch <= 0xdf) { cp = (uint32_t)ch & 0x1f; count = 1; }
        else if (ch >= 0xe0 && ch <= 0xef) { cp = (uint32_t)ch & 0x0f; count = 2; }
        else if (ch >= 0xf0 && ch <= 0xf4) { cp = (uint32_t)ch & 0x07; count = 3; }
        else return false;
        for (i = 0; i < count; i++) {
            ch = os_json_get(json);
            if (ch < 0 || (ch & 0xc0) != 0x80) return false;
            cp = (cp << 6) | ((uint32_t)ch & 0x3f);
        }
        if ((count == 2 && cp < 0x800) || (count == 3 && cp < 0x10000) ||
            (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return false;
    }
    *value = cp;
    return true;
}

static bool os_json_string_impl(os_json_t *json, char *out, size_t capacity,
                                size_t *characters, bool truncate, bool *cut)
{
    size_t bytes = 0, count = 0;
    bool overflow = false;
    int ch;
    if (!os_json_take(json, '"')) return false;
    while ((ch = os_json_peek(json)) >= 0 && ch != '"') {
        uint32_t cp;
        unsigned char encoded[4];
        size_t n, i;
        if (!os_json_codepoint(json, &cp)) return false;
        count++;
        if (cp < 0x80) { encoded[0] = (unsigned char)cp; n = 1; }
        else if (cp < 0x800) {
            encoded[0] = (unsigned char)(0xc0 | (cp >> 6));
            encoded[1] = (unsigned char)(0x80 | (cp & 0x3f)); n = 2;
        } else if (cp < 0x10000) {
            encoded[0] = (unsigned char)(0xe0 | (cp >> 12));
            encoded[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
            encoded[2] = (unsigned char)(0x80 | (cp & 0x3f)); n = 3;
        } else {
            encoded[0] = (unsigned char)(0xf0 | (cp >> 18));
            encoded[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
            encoded[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
            encoded[3] = (unsigned char)(0x80 | (cp & 0x3f)); n = 4;
        }
        if (out != NULL) {
            if (cp == 0 || bytes >= capacity || n >= capacity - bytes) {
                if (!truncate) return false;
                overflow = true;
            } else if (!overflow) {
                for (i = 0; i < n; i++) out[bytes++] = (char)encoded[i];
            }
        }
    }
    if (ch != '"') return false;
    json->cur++;
    if (out != NULL) {
        if (capacity == 0) return false;
        out[bytes] = '\0';
    }
    if (characters != NULL) *characters = count;
    if (cut != NULL) *cut = overflow;
    return true;
}

void os_json_init_stream(os_json_t *json, os_stream_read_cb read, void *user)
{
    memset(json, 0, sizeof(*json));
    json->cur = json->end = (const char *)json->buffer;
    json->read = read;
    json->reader = user;
    if (read == NULL) json->error = OS_ERR_INVALID_ARG;
}

int os_json_error(const os_json_t *json)
{
    return json->error;
}

bool os_json_done(os_json_t *json)
{
    os_json_ws(json);
    return os_json_peek(json) < 0 && json->error == OS_OK;
}

bool os_json_string(os_json_t *json, char *out, size_t size, size_t *characters)
{
    return os_json_string_impl(json, out, size, characters, false, NULL);
}

bool os_json_object(os_json_t *json, os_json_member_fn fn, void *user)
{
    int ch;
    if (json->depth >= OS_JSON_MAX_DEPTH || !os_json_take(json, '{')) return false;
    json->depth++;
    os_json_ws(json);
    if (os_json_peek(json) == '}') {
        json->cur++;
        json->depth--;
        return true;
    }
    for (;;) {
        char key[96];
        bool cut;
        if (!os_json_string_impl(json, key, sizeof(key), NULL, true, &cut) ||
            !os_json_take(json, ':') ||
            !(cut ? os_json_skip(json) : fn(json, key, user))) return false;
        os_json_ws(json);
        ch = os_json_get(json);
        if (ch == '}') {
            json->depth--;
            return true;
        }
        if (ch != ',') return false;
    }
}

bool os_json_array(os_json_t *json, os_json_item_fn fn, void *user)
{
    size_t index = 0;
    int ch;
    if (json->depth >= OS_JSON_MAX_DEPTH || !os_json_take(json, '[')) return false;
    json->depth++;
    os_json_ws(json);
    if (os_json_peek(json) == ']') {
        json->cur++;
        json->depth--;
        return true;
    }
    for (;;) {
        if (!fn(json, index++, user)) return false;
        os_json_ws(json);
        ch = os_json_get(json);
        if (ch == ']') {
            json->depth--;
            return true;
        }
        if (ch != ',') return false;
    }
}

static bool os_json_digit(int ch)
{
    return ch >= '0' && ch <= '9';
}

bool os_json_uint(os_json_t *json, uint64_t *value)
{
    uint64_t result = 0;
    int ch;
    os_json_ws(json);
    ch = os_json_peek(json);
    if (!os_json_digit(ch)) return false;
    if (ch == '0') {
        json->cur++;
        if (os_json_digit(os_json_peek(json))) return false;
    } else {
        while (os_json_digit(ch)) {
            unsigned digit = (unsigned)(ch - '0');
            json->cur++;
            if (result > (UINT64_MAX - digit) / 10) return false;
            result = result * 10 + digit;
            ch = os_json_peek(json);
        }
    }
    *value = result;
    return true;
}

static bool os_json_literal(os_json_t *json, const char *text)
{
    os_json_ws(json);
    while (*text != '\0') {
        if (os_json_get(json) != (unsigned char)*text++) return false;
    }
    return true;
}

bool os_json_bool(os_json_t *json, bool *value)
{
    os_json_ws(json);
    if (os_json_peek(json) == 't') {
        *value = true;
        return os_json_literal(json, "true");
    }
    *value = false;
    return os_json_literal(json, "false");
}

static bool os_json_skip_member(os_json_t *json, const char *key, void *user)
{
    (void)key;
    (void)user;
    return os_json_skip(json);
}

static bool os_json_skip_item(os_json_t *json, size_t index, void *user)
{
    (void)index;
    (void)user;
    return os_json_skip(json);
}

static bool os_json_skip_number(os_json_t *json)
{
    int ch = os_json_peek(json);
    if (ch == '-') {
        json->cur++;
        ch = os_json_peek(json);
    }
    if (!os_json_digit(ch)) return false;
    if (ch == '0') {
        json->cur++;
        if (os_json_digit(os_json_peek(json))) return false;
    } else {
        do {
            json->cur++;
            ch = os_json_peek(json);
        } while (os_json_digit(ch));
    }
    ch = os_json_peek(json);
    if (ch == '.') {
        json->cur++;
        ch = os_json_peek(json);
        if (!os_json_digit(ch)) return false;
        do {
            json->cur++;
            ch = os_json_peek(json);
        } while (os_json_digit(ch));
    }
    if (ch == 'e' || ch == 'E') {
        json->cur++;
        ch = os_json_peek(json);
        if (ch == '+' || ch == '-') {
            json->cur++;
            ch = os_json_peek(json);
        }
        if (!os_json_digit(ch)) return false;
        do {
            json->cur++;
            ch = os_json_peek(json);
        } while (os_json_digit(ch));
    }
    return true;
}

bool os_json_skip(os_json_t *json)
{
    int ch;
    os_json_ws(json);
    ch = os_json_peek(json);
    if (ch < 0) return false;
    if (ch == '{') return os_json_object(json, os_json_skip_member, NULL);
    if (ch == '[') return os_json_array(json, os_json_skip_item, NULL);
    if (ch == '"') return os_json_string(json, NULL, 0, NULL);
    if (ch == 't') return os_json_literal(json, "true");
    if (ch == 'f') return os_json_literal(json, "false");
    if (ch == 'n') return os_json_literal(json, "null");
    return os_json_skip_number(json);
}
