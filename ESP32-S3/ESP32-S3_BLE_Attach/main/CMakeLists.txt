idf_component_register(SRCS "Src/main.c"
                            "Src/ble_conn.c"
                            "Src/ble_scan.c"
                            "Src/ble_attack.c"
                    INCLUDE_DIRS "Inc"
                    REQUIRES bt nvs_flash esp_driver_uart esp_driver_usb_serial_jtag)
