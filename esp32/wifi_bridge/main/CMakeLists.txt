idf_component_register(
    SRCS "main.c" "tdof_usb.c" "bridge.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES usb lwip esp_wifi esp_netif esp_event nvs_flash
)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
