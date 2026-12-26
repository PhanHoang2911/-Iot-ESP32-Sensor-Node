idf_component_register(SRCS "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_wifi nvs_flash esp_event esp_netif driver json mqtt lwip esp_hw_support esp_http_client esp_adc)
