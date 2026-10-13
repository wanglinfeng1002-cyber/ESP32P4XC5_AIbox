idf_component_register(SRCS "bridge.c" INCLUDE_DIRS "." PRIV_REQUIRES fatfs sdmmc esp_driver_sdmmc esp_driver_usb_serial_jtag esp_timer mbedtls)
