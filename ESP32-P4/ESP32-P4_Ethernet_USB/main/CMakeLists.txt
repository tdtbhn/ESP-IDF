# Get all source files
# CONFIGURE_DEPENDS re-runs the glob on every build, so newly added source
# files are picked up without a manual `idf.py reconfigure`. It is rejected in
# the script-mode pass IDF uses to expand component requirements, where the
# source list is ignored anyway.
set(glob_opts "")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(glob_opts CONFIGURE_DEPENDS)
endif()

file(GLOB_RECURSE app_sources ${glob_opts}
    "Src/*.c"
    "Src/*.cpp"
    "Src/*.cc"
)

# Get all component directories
file(GLOB component_dirs "${CMAKE_SOURCE_DIR}/components/*")
set(component_list "")

# Extract component names from directories
foreach(comp_dir ${component_dirs})
    if(IS_DIRECTORY ${comp_dir})
        get_filename_component(comp_name ${comp_dir} NAME)
        list(APPEND component_list ${comp_name})
    endif()
endforeach()

# Add required ESP-IDF components
list(APPEND component_list esp_eth esp_event esp_timer)

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "Include"
                       REQUIRES ${component_list})