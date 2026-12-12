file(GLOB_RECURSE app_sources
    "Src/*.c"
    "Src/*.cpp"
    "Src/*.cc"
    "Data/c_arrays/*.c"
)

# Output INT8 thô do esp-ppq mô phỏng trên PC, dùng để so với output trên chip
file(GLOB ref_outputs "Data/ref_outputs/test_*_box?.bin" "Data/ref_outputs/test_*_score?.bin")

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Incl" "Data/c_arrays"
                       REQUIRES esp-dl esp_timer
                       EMBED_FILES ${ref_outputs})

# Nhúng mô hình .espdl vào flash rodata, căn 16 byte (symbol _binary_coffee_model_espdl_start)
idf_build_get_property(component_targets __COMPONENT_TARGETS)
if("___idf_espressif__esp-dl" IN_LIST component_targets)
    idf_component_get_property(espdl_dir espressif__esp-dl COMPONENT_DIR)
elseif("___idf_esp-dl" IN_LIST component_targets)
    idf_component_get_property(espdl_dir esp-dl COMPONENT_DIR)
endif()
set(cmake_dir ${espdl_dir}/fbs_loader/cmake)
include(${cmake_dir}/utilities.cmake)
target_add_aligned_binary_data(${COMPONENT_LIB} "Model/coffee_model.espdl" BINARY)
