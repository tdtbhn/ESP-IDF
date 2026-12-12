idf_component_register(SRCS "Src/main.c"
                            "Src/ble_conn.c"
                    INCLUDE_DIRS "Inc"
                    REQUIRES bt nvs_flash)
