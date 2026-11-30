#ifndef OS_JSON_H
#define OS_JSON_H

#include "os_pal.h"

typedef struct {
    const char *cur;
    const char *end;
    os_stream_read_cb read;
    void *reader;
    uint8_t buffer[512];
    int error;
    unsigned depth;
    bool exhausted;
} os_json_t;

typedef bool (*os_json_member_fn)(os_json_t *json, const char *key, void *user);
typedef bool (*os_json_item_fn)(os_json_t *json, size_t index, void *user);

void os_json_init_stream(os_json_t *json, os_stream_read_cb read, void *user);
int os_json_error(const os_json_t *json);
bool os_json_done(os_json_t *json);
bool os_json_object(os_json_t *json, os_json_member_fn fn, void *user);
bool os_json_array(os_json_t *json, os_json_item_fn fn, void *user);
bool os_json_string(os_json_t *json, char *out, size_t size, size_t *characters);
bool os_json_uint(os_json_t *json, uint64_t *value);
bool os_json_bool(os_json_t *json, bool *value);
bool os_json_skip(os_json_t *json);

#endif
