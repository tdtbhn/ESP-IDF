file(GLOB_RECURSE app_sources 
    "Source/*.c"
    "Source/*.cpp" 
    "Source/*.cc"
)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Include"
                       REQUIRES esp_http_server esp_http_client cjson my_mqtt my_wifi sd_card)
