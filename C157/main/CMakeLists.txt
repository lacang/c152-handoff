idf_component_register(SRCS "main.cpp" "orbit.cpp" "wifi.cpp" INCLUDE_DIRS "."
    REQUIRES M5Unified esp_timer nvs_flash esp_driver_usb_serial_jtag
             esp_netif esp_wifi esp_event esp-hosted-mcu esp_wifi_remote esp-tls lwip)
