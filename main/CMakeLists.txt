idf_component_register(SRCS "network.c" "app_main.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_wifi
        esp_netif
        esp_event
        nvs_flash
        lwip
        mqtt
        esp_http_client
        esp-tls
        tcp_transport
        protocol_examples_common
        json
        driver esp_psram spi_flash lcd_st7789 DHT22-lib-for-esp-idf-master)
