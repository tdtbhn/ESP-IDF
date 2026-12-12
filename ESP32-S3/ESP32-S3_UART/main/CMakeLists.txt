idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES "driver" "lib_math" "lib_uart" "esp_common"
)
