cmake_minimum_required(VERSION 3.5)

# 自动获取 ADF git 提交数量
execute_process(
    COMMAND git rev-list --count HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/../..
    OUTPUT_VARIABLE ADF_COMMIT_COUNT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
)

# 如果获取成功，添加到编译定义中
if(ADF_COMMIT_COUNT AND NOT ADF_COMMIT_COUNT STREQUAL "")
    message(STATUS "ADF commit count: ${ADF_COMMIT_COUNT}")
    add_compile_definitions(ADF_COMMIT_INDEX=${ADF_COMMIT_COUNT})
else()
    message(WARNING "Failed to get ADF commit count, using default value 0")
    add_compile_definitions(ADF_COMMIT_INDEX=0)
endif()


include($ENV{ADF_PATH}/CMakeLists.txt)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Embed the firmware version into the app descriptor (esp_app_desc_t.version)
# so OTA can compare running vs remote image. Single source of truth is
# VERSION_FIRMWARE in app_device/app_device.h — bump it there for each release.
# file(READ) alone does not register a dependency: without this, editing
# VERSION_FIRMWARE and running "idf.py build" keeps the OLD version in
# esp_app_desc_t.version (PROJECT_VER is only refreshed on reconfigure),
# which makes the OTA same-version check reject genuinely new images.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${CMAKE_CURRENT_SOURCE_DIR}/app_device/app_device.h")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/app_device/app_device.h" APP_DEVICE_H_CONTENT)
string(REGEX MATCH "\n#define[ \t]+VERSION_FIRMWARE[ \t]+\"([^\"]+)\"" _ "${APP_DEVICE_H_CONTENT}")
if(CMAKE_MATCH_1)
    set(PROJECT_VER "${CMAKE_MATCH_1}")
    message(STATUS "PROJECT_VER from app_device.h: ${PROJECT_VER}")
else()
    message(WARNING "VERSION_FIRMWARE not found in app_device.h, app version will default to '1'")
endif()

project(soundbox_app)
