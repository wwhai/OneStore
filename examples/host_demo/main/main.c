#include "os_pal_esp32.h"
#include "os_store.h"
#include "os_lua_rt.h"
#include "store_cli.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "protocol_examples_common.h"
#include "sdkconfig.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    os_lua_rt_t *runtime;
    os_store_cli_t *cli;
    bool initialized;
    bool lv_initialized;
} host_store_t;

static host_store_t host_store;
static lv_color_t host_pixels[320 * 5];
static lv_disp_draw_buf_t host_draw;
static lv_disp_drv_t host_display;

static void host_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    (void)area;
    (void)pixels;
    lv_disp_flush_ready(driver);
}

static int host_launch(const char *id, void *user)
{
    return os_rt_start((os_lua_rt_t *)user, id);
}

static int host_stop(void *user)
{
    return os_rt_stop((os_lua_rt_t *)user);
}

static int host_cli_write(const char *text, size_t len, void *user)
{
    (void)user;
    return fwrite(text, 1, len, stdout) == len && fflush(stdout) == 0 ? OS_OK : OS_ERR_IO;
}

static void host_cleanup(host_store_t *host)
{
    os_err_t result;
    if (host->cli != NULL) {
        os_store_cli_destroy(host->cli);
        host->cli = NULL;
    }
    if (host->initialized) {
        result = os_deinit();
        if (result != OS_OK) {
            ESP_LOGE("host", "Store shutdown failed; resources retained: %s (%d)",
                     os_error_string(result), result);
            return;
        }
        host->initialized = false;
    }
    if (host->runtime != NULL) {
        result = os_rt_destroy(host->runtime);
        if (result != OS_OK) {
            ESP_LOGE("host", "Runtime shutdown failed; resources retained: %s (%d)",
                     os_error_string(result), result);
            return;
        }
        host->runtime = NULL;
    }
    if (host->lv_initialized) lv_deinit();
    result = (os_err_t)os_pal_esp32_unmount();
    if (result != OS_OK) ESP_LOGE("host", "Unmount failed: %s (%d)", os_error_string(result), result);
    memset(host, 0, sizeof(*host));
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_public_key(const char *text, uint8_t key[32])
{
    size_t i;
    if (strlen(text) != 64) return false;
    for (i = 0; i < 32; i++) {
        int high = hex_digit(text[i * 2]);
        int low = hex_digit(text[i * 2 + 1]);
        if (high < 0 || low < 0) return false;
        key[i] = (uint8_t)((high << 4) | low);
    }
    return true;
}

static void store_task(void *argument)
{
    host_store_t *host = (host_store_t *)argument;
    char line[256];
    size_t used = 0;
    bool invalid = false, overflow = false, active = true;
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    uint32_t previous;
    os_err_t result;
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) {
        ESP_LOGE("host", "Cannot enable nonblocking console input: errno %d", errno);
        host_cleanup(host);
        vTaskDelete(NULL);
        return;
    }
    result = os_refresh();
    if (result != OS_OK)
        ESP_LOGE("host", "Refresh failed: %s (%d)", os_error_string(result), result);
    {
        const char *help = "Commands: store list | store detail/download/run/uninstall <id>\n> ";
        if (host_cli_write(help, strlen(help), NULL) != OS_OK) active = false;
    }
    previous = (uint32_t)(esp_timer_get_time() / 1000);
    while (active) {
        char input[32];
        ssize_t count = read(STDIN_FILENO, input, sizeof(input));
        size_t i;
        if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            ESP_LOGE("host", "Console read failed: errno %d", errno);
            break;
        }
        if (count == 0) {
            ESP_LOGE("host", "Console input closed (%d)", OS_ERR_IO);
            break;
        }
        for (i = 0; i < (count > 0 ? (size_t)count : 0); i++) {
            unsigned char c = (unsigned char)input[i];
            if (c == '\r' || c == '\n') {
                if (used == 0 && !invalid && !overflow) continue;
                if (host_cli_write("\n", 1, NULL) != OS_OK) { active = false; break; }
                if (invalid || overflow) {
                    const char *error = invalid ? "Error -1: invalid console input\n" :
                                                  "Error -23: command too long\n";
                    if (host_cli_write(error, strlen(error), NULL) != OS_OK) active = false;
                } else {
                    line[used] = '\0';
                    result = os_store_cli_command(host->cli, line);
                    if (result == OS_ERR_IO) active = false;
                }
                used = 0;
                invalid = false;
                overflow = false;
                if (active && host_cli_write("> ", 2, NULL) != OS_OK) active = false;
            } else if (c == 0x08 || c == 0x7f) {
                if (used > 0 && !invalid && !overflow) {
                    used--;
                    if (host_cli_write("\b \b", 3, NULL) != OS_OK) active = false;
                }
            } else if (c < 0x20 && c != '\t') {
                invalid = true;
            } else if (!invalid && !overflow) {
                if (used + 1 >= sizeof(line)) overflow = true;
                else {
                    line[used++] = (char)c;
                    if (host_cli_write((const char *)&input[i], 1, NULL) != OS_OK) active = false;
                }
            }
            if (!active) break;
        }
        os_poll();
        {
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
            uint32_t elapsed = now - previous;
            previous = now;
            lv_tick_inc(elapsed);
            os_rt_loop(host->runtime, elapsed);
            if (os_rt_running(host->runtime) && os_rt_error(host->runtime)[0] != '\0') {
                ESP_LOGE("host", "Application failed: %s", os_rt_error(host->runtime));
                result = os_stop();
                if (result != OS_OK)
                    ESP_LOGE("host", "Stop failed: %s (%d)", os_error_string(result), result);
            }
            lv_timer_handler();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (!active) ESP_LOGE("host", "Console output failed (%d)", OS_ERR_IO);
    if (fcntl(STDIN_FILENO, F_SETFL, flags) < 0)
        ESP_LOGE("host", "Cannot restore console input flags: errno %d", errno);
    host_cleanup(host);
    vTaskDelete(NULL);
}

static bool host_create_runtime(host_store_t *host, const os_pal_t *pal)
{
    lv_init();
    host->lv_initialized = true;
    lv_disp_draw_buf_init(&host_draw, host_pixels, NULL, 320 * 5);
    lv_disp_drv_init(&host_display);
    host_display.hor_res = 320;
    host_display.ver_res = 240;
    host_display.flush_cb = host_flush;
    host_display.draw_buf = &host_draw;
    if (lv_disp_drv_register(&host_display) == NULL) return false;
    host->runtime = os_rt_create(pal, lv_scr_act(), 0);
    return host->runtime != NULL;
}

void app_main(void)
{
    static uint8_t key[32], native_key[32];
    os_config_t config = {0};
    const os_pal_t *pal;
    os_err_t result;
    esp_err_t network;
    bool format_store = false;
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    network = example_connect();
    if (network != ESP_OK) ESP_LOGW("host", "Network unavailable: %s", esp_err_to_name(network));
#ifdef CONFIG_ONESTORE_FORMAT_STORE
    format_store = true;
#endif
    result = (os_err_t)os_pal_esp32_mount(format_store);
    if (result != OS_OK) {
        ESP_LOGE("host", "Store mount failed: %s", os_error_string(result));
        return;
    }
    pal = os_pal_default();
    result = (os_err_t)os_pal_esp32_configure_adc(CONFIG_ONESTORE_ADC_GPIO);
    if (result != OS_OK) {
        ESP_LOGE("host", "ADC configuration failed: %s (%d)", os_error_string(result), result);
        host_cleanup(&host_store);
        return;
    }
    if (!host_create_runtime(&host_store, pal)) {
        ESP_LOGE("host", "Headless runtime initialization failed (%d)", OS_ERR_NO_MEMORY);
        host_cleanup(&host_store);
        return;
    }
    config.repo_url = CONFIG_ONESTORE_REPO_URL;
    config.pal = pal;
    config.use_gui = false;
    config.launch = host_launch;
    config.stop = host_stop;
    config.runtime_user = host_store.runtime;
#ifdef CONFIG_ONESTORE_ALLOW_UNSIGNED
    config.allow_unsigned_repo = true;
#endif
    if (CONFIG_ONESTORE_REPO_KEY_HEX[0] != '\0') {
        if (!read_public_key(CONFIG_ONESTORE_REPO_KEY_HEX, key)) {
            ESP_LOGE("host", "Repository public key must contain 64 hexadecimal characters");
            host_cleanup(&host_store);
            return;
        }
        config.repo_public_key = key;
    }
#ifdef CONFIG_ONESTORE_ALLOW_UNSIGNED_NATIVE
    config.allow_unsigned_native = true;
#endif
    if (CONFIG_ONESTORE_NATIVE_KEY_HEX[0] != '\0') {
        if (!read_public_key(CONFIG_ONESTORE_NATIVE_KEY_HEX, native_key)) {
            ESP_LOGE("host", "Native public key must contain 64 hexadecimal characters");
            host_cleanup(&host_store);
            return;
        }
        config.native_public_key = native_key;
    }
    config.native_pool_bytes = CONFIG_ONESTORE_NATIVE_POOL_BYTES;
    result = os_rt_configure_native(host_store.runtime, config.native_public_key,
                                    config.allow_unsigned_native, config.native_pool_bytes);
    if (result != OS_OK) {
        ESP_LOGE("host", "Native runtime configuration failed: %s", os_error_string(result));
        host_cleanup(&host_store);
        return;
    }
    result = os_init(&config);
    if (result != OS_OK) {
        ESP_LOGE("host", "Store initialization failed: %s", os_error_string(result));
        host_cleanup(&host_store);
        return;
    }
    host_store.initialized = true;
    host_store.cli = os_store_cli_create(pal, host_cli_write, NULL);
    if (host_store.cli == NULL) {
        ESP_LOGE("host", "Cannot initialize command interface (%d)", OS_ERR_NO_MEMORY);
        host_cleanup(&host_store);
        return;
    }
    result = os_open();
    if (result != OS_OK) {
        ESP_LOGE("host", "Cannot open store: %s (%d)", os_error_string(result), result);
        host_cleanup(&host_store);
        return;
    }
    if (xTaskCreate(store_task, "store", 8192, &host_store, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        ESP_LOGE("host", "Cannot start store task (%d)", OS_ERR_NO_MEMORY);
        host_cleanup(&host_store);
        return;
    }
    ESP_LOGI("host", "Headless store started");
}
