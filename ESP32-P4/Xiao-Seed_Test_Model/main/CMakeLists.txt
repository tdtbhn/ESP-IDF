file(GLOB_RECURSE app_sources
    "Src/*.c"
    "Src/*.cpp"
    "Src/*.cc"
)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Include" "model" "test_data"
                       REQUIRES esp-tflite-micro esp_timer
                       PRIV_REQUIRES espressif__esp-nn)

# Route esp-nn PIE conv calls through Src/esp_nn_pie_guard.c
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=esp_nn_conv_s8_riscv_pie"
    "-Wl,--wrap=esp_nn_depthwise_conv_s8_riscv_pie"
    "-Wl,--wrap=esp_nn_get_conv_scratch_size_riscv_pie"
    "-Wl,-u,__wrap_esp_nn_get_conv_scratch_size_riscv_pie"
    "-Wl,-u,__wrap_esp_nn_conv_s8_riscv_pie"
    "-Wl,-u,__wrap_esp_nn_depthwise_conv_s8_riscv_pie")
