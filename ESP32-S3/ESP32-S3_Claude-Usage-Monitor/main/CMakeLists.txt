# main/
#   Incl/    header của ứng dụng
#   Src/     source của ứng dụng (main.c chứa app_main)
#   Ui/      export từ SquareLine Studio (screens, images, fonts)
#
# Source được gom bằng GLOB: thêm/xoá file .c thì chạy lại `idf.py reconfigure`.

file(GLOB_RECURSE APP_SRCS  ${CMAKE_CURRENT_LIST_DIR}/Src/*.c)
file(GLOB_RECURSE UI_SRCS   ${CMAKE_CURRENT_LIST_DIR}/Ui/*.c)

idf_component_register(SRCS ${APP_SRCS}
                            ${UI_SRCS}
                    INCLUDE_DIRS "Incl"
                                 "Ui"
                    REQUIRES esp_lcd
                             esp_driver_gpio
                             esp_driver_spi
                             esp_driver_i2c
                             esp_timer
                             esp_wifi
                             esp_netif
                             esp_event
                             esp_http_client
                             esp-tls
                             mbedtls
                             nvs_flash
                             my_wifi
                             cjson)
