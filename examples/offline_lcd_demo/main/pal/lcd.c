#include "lcd.h"
#include "scale.h"
#include "os_store.h"
#include "lvgl.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#define OS_LCD_SCK 18
#define OS_LCD_MOSI 17
#define OS_LCD_CS 21
#define OS_LCD_DC 16
#define OS_LCD_RESET 15

static spi_device_handle_t os_lcd_spi;
static uint8_t *os_lcd_transfer;
static lv_color_t *os_lcd_pixels;
static lv_disp_draw_buf_t os_lcd_buffer;
static lv_disp_drv_t os_lcd_driver;
static bool os_lcd_failed;

static int os_lcd_write(bool data, const uint8_t *bytes, size_t len)
{
    spi_transaction_t transaction = {0};
    esp_err_t result = gpio_set_level(OS_LCD_DC, data);
    if (result == ESP_OK) {
        transaction.length = len * 8;
        if (len <= sizeof(transaction.tx_data)) {
            transaction.flags = SPI_TRANS_USE_TXDATA;
            memcpy(transaction.tx_data, bytes, len);
        } else transaction.tx_buffer = bytes;
        result = spi_device_polling_transmit(os_lcd_spi, &transaction);
    }
    if (result != ESP_OK) {
        ESP_LOGE("LCD", "SPI write failed: %s (%d)", esp_err_to_name(result), OS_ERR_IO);
        return OS_ERR_IO;
    }
    return OS_OK;
}

static int os_lcd_command(uint8_t command, const uint8_t *data, size_t len)
{
    int result = os_lcd_write(false, &command, 1);
    if (result == OS_OK && len != 0) result = os_lcd_write(true, data, len);
    return result;
}

static int os_lcd_window(uint8_t top, uint8_t bottom)
{
    const uint8_t x[] = {0, 0, 0, 159};
    const uint8_t y[] = {0, top, 0, bottom};
    int result = os_lcd_command(0x2a, x, sizeof(x));
    if (result == OS_OK) result = os_lcd_command(0x2b, y, sizeof(y));
    if (result == OS_OK) result = os_lcd_command(0x2c, NULL, 0);
    return result;
}

static void os_lcd_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    int y, result = OS_OK;
    if (!os_lcd_failed) {
        if (area->x1 != 0 || area->y1 != 0 || area->x2 != 319 || area->y2 != 239) {
            ESP_LOGE("LCD", "Full framebuffer required (%d)", OS_ERR_INVALID_ARG);
            result = OS_ERR_INVALID_ARG;
        } else result = os_lcd_window(4, 123);
        for (y = 0; y < 120 && result == OS_OK; y += 8) {
            os_demo_scale_rows((const uint16_t *)(pixels + y * 640), os_lcd_transfer, 8);
            result = os_lcd_write(true, os_lcd_transfer, 160 * 8 * 2);
        }
        if (result != OS_OK) os_lcd_failed = true;
    }
    lv_disp_flush_ready(driver);
}

int os_demo_lcd_init(void)
{
    static const struct { uint8_t command, len, data[16]; } commands[] = {
        {0xb1, 3, {0x00, 0x2c, 0x2b}}, {0xb2, 3, {0, 1, 1}},
        {0xb3, 6, {0, 1, 1, 0, 1, 1}}, {0xb4, 1, {3}},
        {0xb9, 3, {0xff, 0x83, 0x47}}, {0xc0, 3, {0xa2, 2, 0x84}},
        {0xc1, 1, {2}}, {0xc2, 2, {0x0a, 0}},
        {0xc3, 2, {0x8a, 0x2a}}, {0xc4, 2, {0x8a, 0xee}},
        {0xc5, 1, {9}}, {0x20, 0, {0}}, {0xc7, 1, {0x10}},
        {0x36, 1, {0x60}},
        {0xe0, 16, {0x0c, 0x1c, 0x1b, 0x1a, 0x2f, 0x28, 0x20, 0x24,
                    0x23, 0x22, 0x2a, 0x36, 0, 5, 0, 0x10}},
        {0xe1, 16, {0x0c, 0x1a, 0x1a, 0x1a, 0x2e, 0x27, 0x21, 0x24,
                    0x24, 0x22, 0x2a, 0x35, 0, 5, 0, 0x10}},
        {0x35, 1, {0}}, {0x3a, 1, {5}}, {0x29, 0, {0}}
    };
    gpio_config_t pins = {
        .pin_bit_mask = (1ULL << OS_LCD_DC) | (1ULL << OS_LCD_RESET),
        .mode = GPIO_MODE_OUTPUT
    };
    spi_bus_config_t bus = {
        .mosi_io_num = OS_LCD_MOSI, .miso_io_num = -1, .sclk_io_num = OS_LCD_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 2560
    };
    spi_device_interface_config_t device = {
        .clock_speed_hz = 40000000, .mode = 0, .spics_io_num = OS_LCD_CS, .queue_size = 1
    };
    esp_err_t error;
    int result, row;
    size_t i;
    os_lcd_pixels = heap_caps_malloc(320 * 240 * sizeof(lv_color_t), MALLOC_CAP_8BIT);
    os_lcd_transfer = heap_caps_malloc(2560, MALLOC_CAP_DMA);
    if (os_lcd_pixels == NULL || os_lcd_transfer == NULL) return OS_ERR_NO_MEMORY;
    error = gpio_config(&pins);
    if (error == ESP_OK) error = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
    if (error == ESP_OK) error = spi_bus_add_device(SPI3_HOST, &device, &os_lcd_spi);
    if (error != ESP_OK) {
        ESP_LOGE("LCD", "SPI initialization failed: %s (%d)", esp_err_to_name(error), OS_ERR_IO);
        return OS_ERR_IO;
    }
    gpio_set_level(OS_LCD_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(1));
    gpio_set_level(OS_LCD_RESET, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(OS_LCD_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(240));
    result = os_lcd_command(0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    for (i = 0; result == OS_OK && i < sizeof(commands) / sizeof(commands[0]); i++)
        result = os_lcd_command(commands[i].command, commands[i].data, commands[i].len);
    if (result != OS_OK) return result;
    result = os_lcd_window(0, 127);
    memset(os_lcd_transfer, 0, 2560);
    for (row = 0; row < 128 && result == OS_OK; row += 8)
        result = os_lcd_write(true, os_lcd_transfer, 2560);
    if (result != OS_OK) return result;
    lv_disp_draw_buf_init(&os_lcd_buffer, os_lcd_pixels, NULL, 320 * 240);
    lv_disp_drv_init(&os_lcd_driver);
    os_lcd_driver.hor_res = 320;
    os_lcd_driver.ver_res = 240;
    os_lcd_driver.draw_buf = &os_lcd_buffer;
    os_lcd_driver.full_refresh = 1;
    os_lcd_driver.flush_cb = os_lcd_flush;
    if (lv_disp_drv_register(&os_lcd_driver) == NULL) return OS_ERR_NO_MEMORY;
    ESP_LOGI("LCD", "Landscape 160x128, 320x240 logical view, RGB565 box filter");
    return OS_OK;
}
