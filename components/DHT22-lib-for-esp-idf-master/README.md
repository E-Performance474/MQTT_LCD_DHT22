# DHT22 / AM2302 C/C++ library for ESP32 (ESP-IDF)

This is an ESP32 C/C++ (esp-idf) library for the DHT22 low cost temperature/humidity sensors.

C version Based on: https://github.com/gosouth/DHT22

C++ version Based on: https://github.com/gosouth/DHT22-cpp


**USE IN C**

See examples/Example on C/main.c

```C
void DHT_task(void *pvParameter)
{
    setDHTgpio(GPIO_NUM_4);
    ESP_LOGI(TAG, "Starting DHT Task\n\n");

    while (1)
    {
        ESP_LOGI(TAG, "=== Reading DHT ===\n");
        int ret = readDHT();

        errorHandler(ret);

        ESP_LOGI(TAG, "Hum: %.1f Tmp: %.1f\n", getHumidity(), getTemperature());

        // -- wait at least 3 sec before reading again ------------
        // The interval of whole process must be beyond 2 seconds !!
        vTaskDelay(3000 / portTICK_PERIOD_MS);
    }
}

void app_main()
{
    // Initialize NVS
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    esp_log_level_set("*", ESP_LOG_INFO);

    esp_rom_gpio_pad_select_gpio(GPIO_NUM_4);

    xTaskCreate(&DHT_task, "DHT_task", 2048, NULL, 5, NULL);
}
```

LCD_PIN_SCL         12      /* SCL -> SPI2 FSPICLK（IO_MUX 默认脚） */
LCD_PIN_SDA         11      /* SDA -> SPI2 FSPID/MOSI（IO_MUX 默认脚） */
LCD_PIN_CS          10      /* CS  -> SPI2 FSPICS0（IO_MUX 默认脚） */
LCD_PIN_DC          8       /* DC  数据/命令选择 */
LCD_PIN_RES         9       /* RES 硬件复位 */
LCD_PIN_BLK         18      /* BLK 背光 */

DHT_Pin             4

Copyright (c) 2022 ANDREY MITROKHIN.

All rights reserved.