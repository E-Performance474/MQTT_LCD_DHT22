#include <inttypes.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_rom_gpio.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "DHT.h"
#include "lcd.h"
#include "network.h"



static const char *TAG = "APP_Main";

void DHT_task(void *pvParameter)
{
    char read_count = 0;
    setDHTgpio(GPIO_NUM_4);
    ESP_LOGI(TAG, "Starting DHT Task");

    while (1) {
        int ret = readDHT();

        if (ret == DHT_OK) {
            float humidity = getHumidity();
            float temperature = getTemperature();

            ESP_LOGI(TAG, "Hum: %.1f %%RH, Tmp: %.1f C",
                     humidity, temperature);

            if (read_count > 9) {
                network_upload_dht_data(temperature, humidity);
                read_count = 0;
            }
        } else {
            errorHandler(ret);
        }

        /* 每 3 秒读取一次，每 30 秒上传一次；DHT22 最小读取间隔为 2 秒。 */
        read_count++;
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

void app_main(void)
{
    /* NVS 是 Wi-Fi 初始化的前置依赖。 */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI(TAG, "[APP] Startup..");
    ESP_LOGI(TAG, "[APP] Free memory: %" PRIu32 " bytes", esp_get_free_heap_size());
    ESP_LOGI(TAG, "[APP] IDF version: %s", esp_get_idf_version());

    esp_log_level_set("*", ESP_LOG_INFO);

    /* Wi-Fi/以太网连接和 OneNET MQTT 初始化。 */
    network_start();

    esp_rom_gpio_pad_select_gpio(GPIO_NUM_4);

    /* 初始化 LCD 并创建显示、传感器任务。 */
    ESP_ERROR_CHECK(lcd_init());
    printf("LCD init OK (%dx%d, ST7789V)\n", LCD_WIDTH, LCD_HEIGHT);
    xTaskCreate(lcd_task, "lcd_task", 6144, NULL, 6, NULL);
    xTaskCreate(DHT_task, "DHT_task", 6144, NULL, 5, NULL);
}
