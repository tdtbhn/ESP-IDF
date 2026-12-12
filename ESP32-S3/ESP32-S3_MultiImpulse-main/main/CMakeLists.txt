cmake_minimum_required(VERSION 3.13.1)

set(MODEL_FOLDER ..)
set(EI_SDK_FOLDER ../edge-impulse-sdk)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
add_definitions(-DEI_CLASSIFIER_TFLITE_ENABLE_ESP_NN=1) # enables ESP-NN optimizations by Espressif
# disabled by default - enable if you use ESP32S3
# add_definitions(-DEI_CLASSIFIER_TFLITE_ENABLE_ESP_NN_S3=1) # enables ESP-NN S3 optimizations by Espressif
endif()

OPTION(DEFINE_DEBUG
    "Build the project using debugging code"
    OFF)
IF(DEFINE_DEBUG)
    MESSAGE("Adding Debug flag...")
    ADD_DEFINITIONS(-DDEBUG)
    SET(CMAKE_BUILD_TYPE Debug)
    MESSAGE("Build type is " ${CMAKE_BUILD_TYPE})
ENDIF(DEFINE_DEBUG)

# Extra include paths for esp-dsp (dsp_err.h lives here)
set(EI_ESP_DSP_PATH ${EI_SDK_FOLDER}/porting/espressif/esp-dsp/modules)

set(include_dirs
    ${MODEL_FOLDER}
    ${MODEL_FOLDER}/tflite-model
    ${MODEL_FOLDER}/model-parameters
    ${EI_SDK_FOLDER}
    ../components/camera
    ${EI_ESP_DSP_PATH}/common/include
    ${EI_ESP_DSP_PATH}/fft/include
)

include(${EI_SDK_FOLDER}/cmake/utils.cmake)

# Collect Edge Impulse SDK source files.
# The original pattern was grabbing *.cpp everywhere, leading to references to non-existing
# TensorFlow Lite sources (which use .cc) and other platform porting layers we don't need.
# We'll:
# 1. Explicitly add .cc (TFLM) and .c sources.
# 2. Only add the Espressif porting .cpp files instead of every porting backend.
# 3. Exclude CMSIS as before.

RECURSIVE_FIND_FILE_EXCLUDE_DIR(CC_FILES    "../edge-impulse-sdk" "CMSIS" "*.cc")
RECURSIVE_FIND_FILE_EXCLUDE_DIR(C_FILES     "../edge-impulse-sdk" "CMSIS" "*.c")
RECURSIVE_FIND_FILE_EXCLUDE_DIR(MODEL_FILES "../tflite-model"     "CMSIS" "*.cpp")

# Manually add only the required Espressif porting layer (.cpp)
set(PORTING_CPP
    ${EI_SDK_FOLDER}/porting/espressif/debug_log.cpp
    ${EI_SDK_FOLDER}/porting/espressif/ei_classifier_porting.cpp
)

set(SOURCE_FILES
    ${CC_FILES}
    ${C_FILES}
    ${MODEL_FILES}
    ${PORTING_CPP}
)

idf_component_register(
    SRCS
        main.cpp
        ${SOURCE_FILES}
    INCLUDE_DIRS
        ${include_dirs}
    REQUIRES
        esp32-camera
        esp_timer
        camera
)

# Set C++ standard to gnu++17 to avoid designated initializer issues with TensorFlow Lite
# Also disable nonnull-compare warnings which cause issues with Edge Impulse SDK
target_compile_options(${COMPONENT_LIB} PRIVATE 
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>
    $<$<COMPILE_LANGUAGE:CXX>:-Wno-nonnull-compare>
)