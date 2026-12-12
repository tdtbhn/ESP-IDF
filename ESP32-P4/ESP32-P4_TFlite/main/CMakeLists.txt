file(GLOB_RECURSE app_sources 
    "Src/*.c"
    "Src/*.cpp" 
    "Src/*.cc"
)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Include" "Data" "Model" 
                       REQUIRES esp-tflite-micro esp_timer opencv cjson sd_card esp_driver_ppa esp_mm)