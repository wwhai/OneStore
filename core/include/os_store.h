#ifndef OS_STORE_H
#define OS_STORE_H

#include "os_pal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OS_SDK_VERSION "1.0.0"
#define OS_MAX_APPS 50
#define OS_MAX_DEPS 8
#define OS_MAX_PERMISSIONS 16
#define OS_ID_SIZE 65
#define OS_NAME_SIZE 129
#define OS_SUMMARY_SIZE 121
#define OS_VERSION_SIZE 32
#define OS_PATH_SIZE 256
#define OS_VERSION_INVALID (-2)

typedef enum {
    OS_OK = 0,
    OS_ERR_INVALID_ARG = -1,
    OS_ERR_NOT_INITIALIZED = -2,
    OS_ERR_NO_MEMORY = -3,
    OS_ERR_IO = -4,
    OS_ERR_NETWORK = -5,
    OS_ERR_MANIFEST_INVALID = -6,
    OS_ERR_MANIFEST_VERSION = -7,
    OS_ERR_NOT_FOUND = -8,
    OS_ERR_BUSY = -9,
    OS_ERR_CANCELLED = -10,
    OS_ERR_ARCH = -11,
    OS_ERR_PERMISSION = -12,
    OS_ERR_DEPENDENCY = -13,
    OS_ERR_STORAGE = -14,
    OS_ERR_BAD_FORMAT = -15,
    OS_ERR_CHECKSUM = -16,
    OS_ERR_SIGNATURE = -17,
    OS_ERR_UNRESOLVED_SYM = -18,
    OS_ERR_RELOCATION = -19,
    OS_ERR_NATIVE = -20,
    OS_ERR_LUA = -21,
    OS_ERR_UNSUPPORTED = -22,
    OS_ERR_LIMIT = -23,
    OS_ERR_ALREADY_EXISTS = -24
} os_err_t;

typedef enum {
    OS_DOWNLOAD_IDLE,
    OS_DOWNLOAD_DOWNLOADING,
    OS_DOWNLOAD_DONE,
    OS_DOWNLOAD_ERROR
} os_download_state_t;

typedef struct {
    char id[OS_ID_SIZE];
    char name[OS_NAME_SIZE];
    char version[OS_VERSION_SIZE];
    uint32_t build;
    char category[16];
    char type[16];
    char summary[OS_SUMMARY_SIZE];
    uint32_t size;
    char icon[OS_PATH_SIZE];
    char publisher_id[OS_ID_SIZE];
    bool publisher_verified;
    uint64_t updated;
    char detail[OS_PATH_SIZE];
} os_app_info_t;

typedef struct {
    char uuid[37];
    char id[OS_ID_SIZE];
    char version[OS_VERSION_SIZE];
    bool optional;
} os_dependency_t;

typedef struct {
    os_app_info_t info;
    char description[2049];
    char whats_new[513];
    char publisher_name[OS_NAME_SIZE];
    char min_sdk[OS_VERSION_SIZE];
    char arch[3][16];
    size_t arch_count;
    char permissions[OS_MAX_PERMISSIONS][24];
    size_t permission_count;
    os_dependency_t deps[OS_MAX_DEPS];
    size_t dep_count;
    uint64_t created;
    char package_sha256[65];
    bool metadata_trusted;
} os_app_detail_t;

typedef struct {
    os_download_state_t download;
    os_err_t last_error;
    size_t downloaded;
    size_t download_total;
    size_t app_count;
    bool open;
} os_state_t;

typedef void (*os_detail_cb)(os_err_t result,
                             const os_app_detail_t *detail, void *user);
typedef void (*os_progress_cb)(size_t received, size_t total, void *user);
typedef bool (*os_confirm_cb)(const os_app_detail_t *detail, void *user);

typedef struct {
    const char *repo_url;
    bool use_gui;
    const os_pal_t *pal;
    bool allow_unsigned_native;
    const uint8_t *native_public_key;
    size_t native_pool_bytes;
    bool allow_unsigned_repo;
    const uint8_t *repo_public_key;
    /* OS_ERR_BUSY means startup failed but resources for id remain live;
       the store retains ownership and retries stop before replacement. */
    int (*launch)(const char *id, void *user);
    /* A failed stop must leave the runtime available for a later retry. */
    int (*stop)(void *user);
    void *runtime_user;
} os_config_t;

os_err_t os_init(const os_config_t *config);
/* On failure the store and its runtime remain initialized. */
os_err_t os_deinit(void);
os_err_t os_open(void);
void os_close(void);
os_err_t os_refresh(void);
os_err_t os_get_app_detail(const char *id, os_detail_cb cb, void *user);
os_err_t os_download(const char *id, os_progress_cb cb, void *user);
os_err_t os_install(const char *id, os_confirm_cb confirm,
                    os_progress_cb progress, void *user);
os_err_t os_uninstall(const char *id);
os_err_t os_launch(const char *id);
os_err_t os_stop(void);
os_err_t os_get_state(os_state_t *state);
/* Copies one item; callers requiring a consistent list must exclude refreshes. */
os_err_t os_get_app(size_t index, os_app_info_t *app);
void os_poll(void);
os_err_t os_get_installed_list(os_fs_entry_cb cb, void *user);
int os_version_cmp(const char *a, const char *b);
bool os_version_satisfies(const char *version, const char *constraint);
const char *os_error_string(os_err_t error);
void os_set_home_button(int gpio);

#ifdef __cplusplus
}
#endif
#endif
