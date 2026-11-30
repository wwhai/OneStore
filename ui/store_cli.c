#include "store_cli.h"
#include "os_manifest.h"

#include <stdio.h>
#include <string.h>

typedef enum {
    OS_CLI_IDLE,
    OS_CLI_DETAIL,
    OS_CLI_INSTALL_DETAIL,
    OS_CLI_INSTALL_CONFIRM,
    OS_CLI_REMOVE_CONFIRM
} os_cli_mode_t;

struct os_store_cli {
    const os_pal_t *pal;
    os_store_cli_write_cb write;
    void *user;
    os_cli_mode_t mode;
    bool executing;
    bool callback_active;
    bool output_failed;
    char selected[OS_ID_SIZE];
    os_app_detail_t detail;
};

static void os_cli_emit(os_store_cli_t *cli, const char *text, bool field)
{
    char chunk[128];
    size_t used = 0;
    if (cli->output_failed) return;
    while (*text != '\0') {
        unsigned char c = (unsigned char)*text++;
        chunk[used++] = field && (c < 0x20 || c == 0x7f) ? ' ' : (char)c;
        if (used == sizeof(chunk) || *text == '\0') {
            int result = cli->write(chunk, used, cli->user);
            if (result != OS_OK) {
                cli->output_failed = true;
                cli->pal->log(3, "store-cli", "Output failed: %d", result);
                return;
            }
            used = 0;
        }
    }
}

static void os_cli_error(os_store_cli_t *cli, os_err_t error)
{
    char text[96];
    snprintf(text, sizeof(text), "Error %d: %s\n", (int)error, os_error_string(error));
    os_cli_emit(cli, text, false);
}

static void os_cli_detail_text(os_store_cli_t *cli, const os_app_detail_t *detail)
{
    char size[48];
    size_t i;
    os_cli_emit(cli, "ID: ", false);
    os_cli_emit(cli, detail->info.id, true);
    os_cli_emit(cli, "\nName: ", false);
    os_cli_emit(cli, detail->info.name, true);
    os_cli_emit(cli, "\nVersion: ", false);
    os_cli_emit(cli, detail->info.version, true);
    os_cli_emit(cli, "\nPublisher: ", false);
    os_cli_emit(cli, detail->info.publisher_id, true);
    if (detail->info.publisher_verified) os_cli_emit(cli, " (verified)", false);
    snprintf(size, sizeof(size), "\nSize: %lu bytes\nPermissions:",
             (unsigned long)detail->info.size);
    os_cli_emit(cli, size, false);
    if (detail->permission_count == 0) os_cli_emit(cli, " none", false);
    for (i = 0; i < detail->permission_count; i++) {
        os_cli_emit(cli, " ", false);
        os_cli_emit(cli, detail->permissions[i], true);
    }
    os_cli_emit(cli, "\nUpdates: ", false);
    os_cli_emit(cli, detail->whats_new[0] ? detail->whats_new : "-", true);
    if (detail->dep_count > 0) os_cli_emit(cli, "\nComponents:", false);
    for (i = 0; i < detail->dep_count; i++) {
        const os_dependency_t *dep = &detail->deps[i];
        os_cli_emit(cli, "\n  ", false);
        os_cli_emit(cli, dep->id, true);
        os_cli_emit(cli, " ", false);
        os_cli_emit(cli, dep->version, true);
        os_cli_emit(cli, dep->optional ? " (optional, not installed automatically)" :
                                         " (required)", false);
    }
    os_cli_emit(cli, "\n", false);
}

static void os_cli_detail_done(os_err_t result, const os_app_detail_t *detail, void *user)
{
    os_store_cli_t *cli = (os_store_cli_t *)user;
    bool installing = cli->mode == OS_CLI_INSTALL_DETAIL;
    cli->callback_active = true;
    cli->mode = OS_CLI_IDLE;
    if (result != OS_OK || detail == NULL || strcmp(detail->info.id, cli->selected)) {
        os_cli_error(cli, result != OS_OK ? result : OS_ERR_MANIFEST_INVALID);
        cli->callback_active = false;
        return;
    }
    cli->detail = *detail;
    os_cli_detail_text(cli, detail);
    if (installing && !cli->output_failed) {
        os_cli_emit(cli, "Confirm installation? Type yes or no: ", false);
        if (!cli->output_failed) cli->mode = OS_CLI_INSTALL_CONFIRM;
    }
    cli->callback_active = false;
}

static bool os_cli_confirm(const os_app_detail_t *detail, void *user)
{
    const os_store_cli_t *cli = (const os_store_cli_t *)user;
    return !cli->output_failed && os_manifest_confirmation_matches(detail, &cli->detail);
}

static void os_cli_progress(size_t received, size_t total, void *user)
{
    os_store_cli_t *cli = (os_store_cli_t *)user;
    char text[80];
    snprintf(text, sizeof(text), "Downloaded: %lu / %lu bytes\n",
             (unsigned long)received, (unsigned long)total);
    os_cli_emit(cli, text, false);
}

static os_err_t os_cli_list(os_store_cli_t *cli)
{
    os_state_t state;
    os_app_info_t app;
    size_t i;
    os_err_t result = os_get_state(&state);
    if (result != OS_OK) return result;
    if (state.app_count == 0) os_cli_emit(cli, "No applications.\n", false);
    for (i = 0; i < state.app_count && !cli->output_failed; i++) {
        result = os_get_app(i, &app);
        if (result != OS_OK) return result;
        os_cli_emit(cli, app.id, true);
        os_cli_emit(cli, "  ", false);
        os_cli_emit(cli, app.name, true);
        os_cli_emit(cli, app.publisher_verified ? " (verified)\n" : "\n", false);
    }
    return OS_OK;
}

static os_err_t os_cli_request_detail(os_store_cli_t *cli, const char *id, bool install)
{
    os_err_t result;
    if (!os_manifest_valid_id(id)) return OS_ERR_INVALID_ARG;
    memcpy(cli->selected, id, strlen(id) + 1);
    cli->mode = install ? OS_CLI_INSTALL_DETAIL : OS_CLI_DETAIL;
    result = os_get_app_detail(id, os_cli_detail_done, cli);
    if (result != OS_OK) cli->mode = OS_CLI_IDLE;
    return result;
}

static bool os_cli_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static os_err_t os_cli_execute(os_store_cli_t *cli, const char *line)
{
    char buffer[256], *words[4], *p;
    size_t count = 0, len = strlen(line);
    os_err_t result;
    if (len >= sizeof(buffer)) return OS_ERR_LIMIT;
    memcpy(buffer, line, len + 1);
    p = buffer;
    while (*p != '\0') {
        while (os_cli_space(*p)) p++;
        if (*p == '\0') break;
        if (count == sizeof(words) / sizeof(words[0])) return OS_ERR_INVALID_ARG;
        words[count++] = p;
        while (*p != '\0' && !os_cli_space(*p)) p++;
        if (*p != '\0') *p++ = '\0';
    }
    if (cli->mode == OS_CLI_DETAIL || cli->mode == OS_CLI_INSTALL_DETAIL)
        return OS_ERR_BUSY;
    if (cli->mode == OS_CLI_INSTALL_CONFIRM || cli->mode == OS_CLI_REMOVE_CONFIRM) {
        os_cli_mode_t pending = cli->mode;
        if (count != 1 || (strcmp(words[0], "yes") && strcmp(words[0], "no")))
            return OS_ERR_INVALID_ARG;
        cli->mode = OS_CLI_IDLE;
        if (!strcmp(words[0], "no")) return OS_ERR_CANCELLED;
        if (pending == OS_CLI_INSTALL_CONFIRM)
            result = os_install(cli->selected, os_cli_confirm, os_cli_progress, cli);
        else result = os_uninstall(cli->selected);
        if (result == OS_OK) {
            os_cli_emit(cli, pending == OS_CLI_INSTALL_CONFIRM ? "Installed " : "Uninstalled ",
                        false);
            os_cli_emit(cli, cli->selected, true);
            os_cli_emit(cli, "\n", false);
        }
        return result;
    }
    if (count < 2 || strcmp(words[0], "store")) return OS_ERR_INVALID_ARG;
    if (!strcmp(words[1], "list") && count == 2) return os_cli_list(cli);
    if (count != 3 || !os_manifest_valid_id(words[2])) return OS_ERR_INVALID_ARG;
    if (!strcmp(words[1], "detail")) return os_cli_request_detail(cli, words[2], false);
    if (!strcmp(words[1], "download")) return os_cli_request_detail(cli, words[2], true);
    if (!strcmp(words[1], "run")) {
        result = os_launch(words[2]);
        if (result == OS_OK) {
            os_cli_emit(cli, "Running ", false);
            os_cli_emit(cli, words[2], true);
            os_cli_emit(cli, "\n", false);
        }
        return result;
    }
    if (!strcmp(words[1], "uninstall")) {
        memcpy(cli->selected, words[2], strlen(words[2]) + 1);
        os_cli_emit(cli, "Confirm uninstall of ", false);
        os_cli_emit(cli, cli->selected, true);
        os_cli_emit(cli, " and its data? Type yes or no: ", false);
        if (!cli->output_failed) cli->mode = OS_CLI_REMOVE_CONFIRM;
        return OS_OK;
    }
    return OS_ERR_INVALID_ARG;
}

os_store_cli_t *os_store_cli_create(const os_pal_t *pal,
                                    os_store_cli_write_cb write, void *user)
{
    os_store_cli_t *cli;
    if (pal == NULL || write == NULL || pal->mem_alloc == NULL || pal->mem_free == NULL ||
        pal->delay_ms == NULL || pal->log == NULL) return NULL;
    cli = (os_store_cli_t *)pal->mem_alloc(sizeof(*cli));
    if (cli == NULL) return NULL;
    memset(cli, 0, sizeof(*cli));
    cli->pal = pal;
    cli->write = write;
    cli->user = user;
    return cli;
}

void os_store_cli_destroy(os_store_cli_t *cli)
{
    if (cli == NULL) return;
    if (cli->executing || cli->callback_active) {
        cli->pal->log(3, "store-cli", "Cannot destroy CLI during a callback (%d)", OS_ERR_BUSY);
        return;
    }
    while (cli->mode == OS_CLI_DETAIL || cli->mode == OS_CLI_INSTALL_DETAIL) {
        os_poll();
        if (cli->mode == OS_CLI_DETAIL || cli->mode == OS_CLI_INSTALL_DETAIL)
            cli->pal->delay_ms(1);
    }
    cli->pal->mem_free(cli);
}

os_err_t os_store_cli_command(os_store_cli_t *cli, const char *line)
{
    os_err_t result;
    if (cli == NULL || line == NULL) return OS_ERR_INVALID_ARG;
    if (cli->executing || cli->callback_active) return OS_ERR_BUSY;
    if (cli->output_failed) return OS_ERR_IO;
    cli->executing = true;
    result = os_cli_execute(cli, line);
    if (result != OS_OK) os_cli_error(cli, result);
    cli->executing = false;
    return cli->output_failed ? OS_ERR_IO : result;
}
