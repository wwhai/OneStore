#include "os_manifest.h"
#include "os_json.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); return 1; \
} } while (0)

static const char os_valid_index[] =
    "{\"generated\":1,\"categories\":[\"tools\"],\"apps\":[{"
    "\"id\":\"hello\",\"name\":\"Hello\",\"version\":\"1.2.3\",\"build\":2,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Hi \\u4e16\\u754c\","
    "\"size\":10,\"icon\":\"icons/hello.bin\","
    "\"publisher\":{\"id\":\"example\",\"verified\":false},\"updated\":5,"
    "\"detail\":\"apps/hello/detail.json\","
    "\"future\":{\"anything\":[true,null,{\"value\":-1.25e2}]}}]}";

static const char os_valid_detail[] =
    "{\"id\":\"hello\",\"name\":\"Hello\",\"version\":\"1.2.3\",\"build\":2,"
    "\"category\":\"tools\",\"type\":\"app\",\"summary\":\"Hi\","
    "\"description\":\"Long description\",\"size\":10,"
    "\"publisher\":{\"id\":\"example\",\"name\":\"Example\",\"verified\":false},"
    "\"updated\":5,\"created\":1,\"min_sdk\":\"1.0.0\","
    "\"arch\":[\"xtensa\",\"x86_64\"],\"permissions\":[\"gpio\",\"mem_8k\"],"
    "\"deps\":[{\"uuid\":\"01234567-89ab-cdef-0123-456789abcdef\","
    "\"id\":\"sensor\",\"version\":\"^1.0.0\",\"optional\":true}]}";

typedef struct {
    const uint8_t *data;
    size_t size;
    size_t position;
    size_t fail_after;
} os_test_reader_t;

typedef struct {
    char text[32];
    bool flag;
} os_test_json_result_t;

static int os_test_read_byte(void *user, uint8_t *data, size_t capacity, size_t *len)
{
    os_test_reader_t *reader = (os_test_reader_t *)user;
    if (reader->position >= reader->fail_after) return OS_ERR_IO;
    *len = reader->position < reader->size && capacity != 0 ? 1 : 0;
    if (*len != 0) *data = reader->data[reader->position++];
    return OS_OK;
}

static bool os_test_json_member(os_json_t *json, const char *key, void *user)
{
    os_test_json_result_t *result = (os_test_json_result_t *)user;
    if (!strcmp(key, "text"))
        return os_json_string(json, result->text, sizeof(result->text), NULL);
    if (!strcmp(key, "flag")) return os_json_bool(json, &result->flag);
    return os_json_skip(json);
}

static int os_test_stream_json(void)
{
    static const char data[] =
        "{\"text\":\"A\\ud83d\\ude00\xc3\xa9\","
        "\"future\":[-1.25e2,{\"x\":true}],\"flag\":true}";
    os_test_reader_t reader = { (const uint8_t *)data, sizeof(data) - 1, 0, SIZE_MAX };
    os_test_json_result_t result = { {0}, false };
    os_json_t json;
    os_json_init_stream(&json, os_test_read_byte, &reader);
    CHECK(os_json_object(&json, os_test_json_member, &result) && os_json_done(&json));
    CHECK(os_json_error(&json) == OS_OK);
    CHECK(!strcmp(result.text, "A\xf0\x9f\x98\x80\xc3\xa9") && result.flag);
    reader.position = 0;
    reader.fail_after = 12;
    os_json_init_stream(&json, os_test_read_byte, &reader);
    CHECK(!os_json_object(&json, os_test_json_member, &result));
    CHECK(os_json_error(&json) == OS_ERR_IO);
    return 0;
}

static os_err_t os_test_collect_app(os_app_info_t *app, size_t index, void *user)
{
    os_app_info_t *apps = (os_app_info_t *)user;
    apps[index] = *app;
    return OS_OK;
}

static os_err_t os_test_parse_index(const char *data, size_t len, os_app_info_t *apps,
                                     size_t capacity, size_t *count)
{
    char seen[2][OS_ID_SIZE];
    os_test_reader_t reader = { (const uint8_t *)data, len, 0, SIZE_MAX };
    os_json_t json;
    if (capacity > 2) return OS_ERR_INVALID_ARG;
    os_json_init_stream(&json, os_test_read_byte, &reader);
    return os_manifest_parse_index(&json, seen, capacity, os_test_collect_app, apps, count);
}

static os_err_t os_test_parse_detail(const char *data, os_app_detail_t *detail)
{
    os_test_reader_t reader = { (const uint8_t *)data, strlen(data), 0, SIZE_MAX };
    os_json_t json;
    os_json_init_stream(&json, os_test_read_byte, &reader);
    return os_manifest_parse_detail(&json, detail);
}

static int os_test_index(void)
{
    os_app_info_t apps[2];
    size_t count;
    char modified[2048];
    char *value;
    CHECK(os_test_parse_index(os_valid_index, strlen(os_valid_index),
                              apps, 2, &count) == OS_OK);
    CHECK(count == 1 && !strcmp(apps[0].id, "hello"));
    CHECK(!strcmp(apps[0].summary, "Hi \xe4\xb8\x96\xe7\x95\x8c"));
    CHECK(os_test_parse_index(os_valid_index, strlen(os_valid_index),
                              apps, 0, &count) == OS_ERR_LIMIT);
    strcpy(modified, os_valid_index);
    value = strstr(modified, "\"category\":\"tools\"");
    CHECK(value != NULL);
    memcpy(value + strlen("\"category\":\""), "other", 5);
    CHECK(os_test_parse_index(modified, strlen(modified),
                              apps, 2, &count) == OS_ERR_MANIFEST_INVALID);
    strcpy(modified, os_valid_index);
    value = strstr(modified, "\"updated\":5,");
    CHECK(value != NULL);
    memcpy(value + 1, "unknown", 7);
    CHECK(os_test_parse_index(modified, strlen(modified),
                              apps, 2, &count) == OS_ERR_MANIFEST_INVALID);
    strcpy(modified, os_valid_index);
    value = strstr(modified, "apps/hello/detail.json");
    CHECK(value != NULL);
    memcpy(value, "../x/hello/detail.json", strlen("../x/hello/detail.json"));
    CHECK(os_test_parse_index(modified, strlen(modified),
                              apps, 2, &count) == OS_ERR_MANIFEST_INVALID);
    CHECK(os_test_parse_index("{\"generated\":1,\"categories\":[],\"apps\":[],}",
                              strlen("{\"generated\":1,\"categories\":[],\"apps\":[],}"),
                              apps, 2, &count) == OS_ERR_MANIFEST_INVALID);
    CHECK(os_test_parse_index(
              "{\"generated\":1,\"categories\":[],\"apps\":[],"
              "\"future\":1234567890123456789012345678901234567890}",
              strlen("{\"generated\":1,\"categories\":[],\"apps\":[],"
                     "\"future\":1234567890123456789012345678901234567890}"),
              apps, 2, &count) == OS_OK);
    CHECK(os_test_parse_index(
              "{\"generated\":1,\"categories\":[],\"apps\":[],\"future\":- 1}",
              strlen("{\"generated\":1,\"categories\":[],\"apps\":[],\"future\":- 1}"),
              apps, 2, &count) == OS_ERR_MANIFEST_INVALID);
    return 0;
}

static int os_test_detail(void)
{
    os_app_detail_t detail;
    char modified[2048];
    char *value;
    CHECK(os_test_parse_detail(os_valid_detail, &detail) == OS_OK);
    CHECK(detail.arch_count == 2 && detail.permission_count == 2 && detail.dep_count == 1);
    CHECK(detail.deps[0].optional && !strcmp(detail.deps[0].version, "^1.0.0"));
    strcpy(modified, os_valid_detail);
    value = strstr(modified, "\"verified\":false");
    CHECK(value != NULL);
    memcpy(value + 1, "ignored_", 8);
    CHECK(os_test_parse_detail(modified, &detail) == OS_ERR_MANIFEST_INVALID);
    strcpy(modified, os_valid_detail);
    value = strstr(modified, "\"summary\":\"Hi\"");
    CHECK(value != NULL);
    memcpy(value + strlen("\"summary\":\""), "\\u", 2);
    CHECK(os_test_parse_detail(modified, &detail) == OS_ERR_MANIFEST_INVALID);
    return 0;
}

static int os_test_versions(void)
{
    CHECK(os_version_cmp("1.2.3", "1.2.4") < 0);
    CHECK(os_version_cmp("1.10.0", "1.2.9") > 0);
    CHECK(os_version_cmp("1.02.0", "1.2.0") == OS_VERSION_INVALID);
    CHECK(os_version_satisfies("1.9.9", "^1.2.3"));
    CHECK(!os_version_satisfies("2.0.0", "^1.2.3"));
    CHECK(os_version_satisfies("0.2.9", "^0.2.3"));
    CHECK(!os_version_satisfies("0.3.0", "^0.2.3"));
    CHECK(!os_version_satisfies("0.0.4", "^0.0.3"));
    CHECK(os_version_satisfies("0.0.3", "0.0.3"));
    CHECK(!os_version_satisfies("1.0", "^1.0.0"));
    return 0;
}

int main(void)
{
    CHECK(!os_manifest_valid_id("demo."));
    CHECK(!os_manifest_valid_id("CON.txt"));
    CHECK(!os_manifest_valid_path("assets/name?.bin"));
    CHECK(!os_manifest_valid_path("assets/LPT1.bin"));
    CHECK(os_manifest_valid_path("assets/image.bin"));
    if (os_test_stream_json() || os_test_index() || os_test_detail() || os_test_versions())
        return 1;
    return 0;
}
