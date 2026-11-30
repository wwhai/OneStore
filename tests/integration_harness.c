#include "os_pal_sdl.h"
#include "os_store.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const os_pal_t *os_real_pal;
static const char *os_fault;
static char os_destination[OS_PATH_SIZE];
static char os_stage[OS_PATH_SIZE];
static char os_backup[OS_PATH_SIZE];
static char os_backup_data[OS_PATH_SIZE];
static char os_journal[OS_PATH_SIZE];
static char os_temporary[OS_PATH_SIZE];
static size_t os_allocated, os_peak;

typedef union {
    size_t size;
    long double alignment;
    void *pointer;
} os_allocation_t;

static void *os_track_alloc(size_t size)
{
    os_allocation_t *header;
    if (size > SIZE_MAX - sizeof(*header)) return NULL;
    header = (os_allocation_t *)os_real_pal->mem_alloc(sizeof(*header) + size);
    if (header == NULL) return NULL;
    header->size = size;
    os_allocated += size;
    if (os_allocated > os_peak) os_peak = os_allocated;
    return header + 1;
}

static void os_track_free(void *ptr)
{
    if (ptr != NULL) {
        os_allocation_t *header = (os_allocation_t *)ptr - 1;
        os_allocated -= header->size;
        os_real_pal->mem_free(header);
    }
}

static void os_crash_after(const char *phase)
{
    if (os_fault != NULL && !strcmp(os_fault, phase)) _Exit(77);
}

static int os_fault_rename(const char *from, const char *to)
{
    int result;
    if (os_fault != NULL && !strcmp(os_fault, "fail-data") && !strcmp(from, os_backup_data))
        return OS_ERR_STORAGE;
    result = os_real_pal->fs_rename(from, to);
    if (result != OS_OK) return result;
    if (!strcmp(to, os_journal)) os_crash_after("journal");
    if (!strcmp(from, os_destination) && !strcmp(to, os_backup)) os_crash_after("backup");
    if (!strcmp(from, os_stage) && !strcmp(to, os_destination)) os_crash_after("install");
    if (!strcmp(from, os_backup_data)) os_crash_after("data");
    if (!strcmp(from, os_backup) && !strcmp(to, os_destination)) os_crash_after("restore");
    return result;
}

static int os_fault_write(const char *path, const uint8_t *data, size_t len)
{
    int result = os_real_pal->fs_write(path, data, len);
    if (result == OS_OK && !strcmp(path, os_temporary)) os_crash_after("temporary");
    return result;
}

static int os_fault_delete(const char *path)
{
    int result = os_real_pal->fs_delete(path);
    size_t len = strlen(os_backup);
    if (result == OS_OK && !strncmp(path, os_backup, len) && path[len] == '/')
        os_crash_after("cleanup");
    len = strlen(os_destination);
    if (result == OS_OK && !strncmp(path, os_destination, len) && path[len] == '/')
        os_crash_after("rollback");
    return result;
}

static bool os_confirm(const os_app_detail_t *detail, void *user)
{
    (void)detail;
    (void)user;
    return true;
}

typedef struct {
    const char *id;
    unsigned calls;
    os_err_t result;
} os_detail_pair_t;

static void os_pair_detail(os_err_t result, const os_app_detail_t *detail, void *user)
{
    os_detail_pair_t *pair = (os_detail_pair_t *)user;
    pair->calls++;
    if (result != OS_OK) pair->result = result;
    else if (detail == NULL || strcmp(detail->info.id, pair->id) != 0)
        pair->result = OS_ERR_MANIFEST_INVALID;
}

int main(int argc, char **argv)
{
    os_config_t config;
    os_pal_t fault_pal;
    uint8_t repo_key[32];
    os_err_t result;
    bool recovery_only, measuring;
    if (argc != 5 && argc != 6) {
        fputs("usage: integration_harness ROOT REPO COMMAND ID [PUBLIC_KEY]\n",
              stderr);
        return 2;
    }
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_TIMER) != 0) return 3;
    result = (os_err_t)os_pal_sdl_configure(argv[1], false);
    if (result != OS_OK) return 4;
    memset(&config, 0, sizeof(config));
    config.repo_url = argv[2];
    config.allow_unsigned_repo = true;
    if (argc == 6) {
        FILE *key = fopen(argv[5], "rb");
        size_t count;
        int extra, read_error, closed;
        if (key == NULL) return 5;
        count = fread(repo_key, 1, sizeof(repo_key), key);
        extra = fgetc(key);
        read_error = ferror(key);
        closed = fclose(key);
        if (count != sizeof(repo_key) || extra != EOF || read_error || closed != 0) return 5;
        config.repo_public_key = repo_key;
    }
    recovery_only = !strcmp(argv[3], "recover") || !strncmp(argv[3], "recover-crash-", 14);
    measuring = !strcmp(argv[3], "install-measure");
    if (measuring || !strncmp(argv[3], "crash-", 6) ||
        !strncmp(argv[3], "recover-crash-", 14)) {
        os_real_pal = os_pal_default();
        fault_pal = *os_real_pal;
        if (measuring) {
            fault_pal.mem_alloc = os_track_alloc;
            fault_pal.mem_free = os_track_free;
        } else {
            os_fault = argv[3] + (recovery_only ? 14 : 6);
            fault_pal.fs_rename = os_fault_rename;
            fault_pal.fs_delete = os_fault_delete;
            fault_pal.fs_write = os_fault_write;
        }
        config.pal = &fault_pal;
        snprintf(os_destination, sizeof(os_destination), "/store/apps/%s", argv[4]);
        snprintf(os_stage, sizeof(os_stage), "/store/staging/%s", argv[4]);
        snprintf(os_backup, sizeof(os_backup), "/store/backup/%s", argv[4]);
        snprintf(os_backup_data, sizeof(os_backup_data), "/store/backup/%s/data", argv[4]);
        snprintf(os_journal, sizeof(os_journal), "/store/transactions/%s.txn", argv[4]);
        snprintf(os_temporary, sizeof(os_temporary), "/store/transactions/%s.tmp", argv[4]);
    }
    result = os_init(&config);
    if (result == OS_OK && !recovery_only) result = os_refresh();
    if (result == OS_OK && (!strcmp(argv[3], "install") || measuring ||
                            (os_fault != NULL && !recovery_only)))
        result = os_install(argv[4], os_confirm, NULL, NULL);
    else if (result == OS_OK && !strcmp(argv[3], "uninstall"))
        result = os_uninstall(argv[4]);
    else if (result == OS_OK && !strcmp(argv[3], "detail-pair")) {
        os_detail_pair_t pair = { argv[4], 0, OS_OK };
        uint32_t start = SDL_GetTicks();
        result = os_get_app_detail(argv[4], os_pair_detail, &pair);
        if (result == OS_OK) result = os_get_app_detail(argv[4], os_pair_detail, &pair);
        while (result == OS_OK && pair.calls < 2 && SDL_GetTicks() - start < 10000) {
            os_poll();
            if (pair.calls < 2) SDL_Delay(5);
        }
        if (result == OS_OK) result = pair.calls == 2 ? pair.result : OS_ERR_NETWORK;
    }
    else if (result == OS_OK && !recovery_only) result = OS_ERR_INVALID_ARG;
    fprintf(stderr, "result=%d (%s)\n", result, os_error_string(result));
    {
        os_err_t stopped = os_deinit();
        if (stopped != OS_OK) {
            fprintf(stderr, "shutdown=%d (%s)\n", stopped, os_error_string(stopped));
            if (result == OS_OK) result = stopped;
        }
    }
    if (measuring)
        fprintf(stderr, "pal-peak=%lu pal-live=%lu\n",
                (unsigned long)os_peak, (unsigned long)os_allocated);
    os_pal_sdl_shutdown();
    SDL_Quit();
    return result == OS_OK ? 0 : -result;
}
