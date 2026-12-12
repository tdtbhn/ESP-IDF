cmake_minimum_required(VERSION 3.13.1)

set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/edge-impulse-sdk
    ${CMAKE_CURRENT_LIST_DIR}/model-parameters
    ${CMAKE_CURRENT_LIST_DIR}/tflite-model
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ESP32-S3_MultiImpulse-main)

