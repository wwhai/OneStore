#include "demo.h"
#include "lcd.h"
#include "os_pal_esp32.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static void os_demo_task(void *argument)
{
    int flags, result;
    uint32_t previous;
    (void)argument;
    result = os_pal_esp32_mount(false);
    if (result != OS_OK) {
        ESP_LOGE("demo", "Preloaded store mount failed (%d); no formatting", result);
        vTaskDelete(NULL);
        return;
    }
    lv_init();
    result = os_demo_lcd_init();
    if (result == OS_OK) result = os_demo_init(os_pal_default());
    if (result != OS_OK) {
        ESP_LOGE("demo", "Startup failed (%d), heap=%u", result,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
        vTaskDelete(NULL);
        return;
    }
    flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0) {
        ESP_LOGE("demo", "Console initialization failed (%d)", OS_ERR_IO);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI("demo", "Console ready; heap=%u; ADC disabled until host GPIO is configured",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    previous = (uint32_t)(esp_timer_get_time() / 1000);
    for (;;) {
        char keys[16];
        ssize_t count = read(STDIN_FILENO, keys, sizeof(keys));
        ssize_t i;
        if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            ESP_LOGE("demo", "Console read failed (%d), errno=%d", OS_ERR_IO, errno);
            break;
        }
        for (i = 0; i < count; i++) {
            result = os_demo_key(keys[i]);
            if (result != OS_OK) ESP_LOGW("demo", "Key rejected (%d)", result);
        }
        {
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
            os_demo_poll(now - previous);
            previous = now;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    result = os_demo_close();
    if (result != OS_OK) ESP_LOGE("demo", "Shutdown failed (%d)", result);
    vTaskDelete(NULL);
}

void app_main(void)
{
    if (xTaskCreate(os_demo_task, "demo", 12288, NULL, 2, NULL) != pdPASS)
        ESP_LOGE("demo", "Cannot create demo task (%d)", OS_ERR_NO_MEMORY);
}
