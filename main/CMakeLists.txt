idf_component_register(
    SRCS "app_main.cpp" "wake_core.cpp" "config_store.cpp"
         "network.cpp" "wifi_trust.cpp" "mqtt_service.cpp" "mqtt_command.cpp" "captive_dns.cpp"
         "usb_wake.cpp" "web_server.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi wpa_supplicant mbedtls esp_netif esp_event esp_timer nvs_flash esp_http_server
             mqtt json lwip esp_driver_gpio esp_system esp_hw_support
    EMBED_TXTFILES "../web/index.html"
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Werror=return-type)
