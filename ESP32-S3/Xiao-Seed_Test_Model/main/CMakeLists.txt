file(GLOB_RECURSE app_sources
    "Src/*.c"
    "Src/*.cpp"
    "Src/*.cc"
)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Include" "model" "test_data"
                       REQUIRES esp-tflite-micro esp_timer)
