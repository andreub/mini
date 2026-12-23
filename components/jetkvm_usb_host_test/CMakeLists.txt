idf_component_register(
    SRCS "jetkvm_usb_host_test.c"
         "jetkvm_usb_host_test_core.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_gpio esp_hal_usb esp_netif esp_timer freertos jetkvm_serial_bridge
                  jetkvm_usb_debugging log lwip soc
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Werror)
