#ifndef OS_MANIFEST_H
#define OS_MANIFEST_H

#include "os_json.h"
#include "os_store.h"

#define OS_MANIFEST_LIMIT (32u * 1024u)

typedef os_err_t (*os_manifest_index_cb)(os_app_info_t *app, size_t index, void *user);

os_err_t os_manifest_parse_index(os_json_t *json, char (*seen)[OS_ID_SIZE],
                                 size_t capacity, os_manifest_index_cb callback,
                                 void *user, size_t *count);
os_err_t os_manifest_parse_detail(os_json_t *json, os_app_detail_t *detail);
os_err_t os_manifest_parse_package(os_json_t *json, os_app_detail_t *detail);
os_err_t os_manifest_read_package_file(const os_pal_t *pal, const char *path,
                                       os_app_detail_t *detail);
bool os_manifest_valid_id(const char *id);
bool os_manifest_valid_path(const char *path);
bool os_manifest_valid_permission(const char *permission);
bool os_manifest_valid_uuid(const char *uuid);
bool os_version_valid(const char *version);
bool os_manifest_confirmation_matches(const os_app_detail_t *a,
                                      const os_app_detail_t *b);

#endif
