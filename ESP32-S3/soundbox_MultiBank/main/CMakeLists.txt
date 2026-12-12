idf_component_register(SRCS  "main.c"
                             "../app_process/app_process.c"
                             "../wifi_ctrl/wifi_tcp.c"
                             "../mqtt_ctrl/mqtt_ctrl.c"
                             "../volume_ctrl/volume_ctrl.c"
                             "../app_device/app_device.c"
                             "../data_login/data_login.c"
                             "../Battery/battery.c"
                             "../Battery/battery_charger.c"
                             "../low_power/low_power_flow.c"
                             "../at_server/at_server.c"
                             "../audio_player/audio_prompt.c"
                             "../audio_player/audio_PlayMP3.c"
                             "../audio_player/audio_PlayMP3_Transaction.c"
                             "../sound_box/soundbox_app.c"
                             "../sound_box/soundbox_function.c"
                             "../factory/factory.c" "../factory/dev_info.c" "../factory/qr_portal.c" "../factory/factory_wrap.c" "../factory/factory_cmds.c" "../factory/factory_core.c"
                             "../led/led.c" "../led/led_task.c"
                             "../power_ctrl/power_ctrl.c"
                             "../audio_player/osi_fifo.c" "../audio_player/audio_player.c" "../audio_player/seq_spiffs_stream.c" "../audio_player/fs_guard.c" "../audio_player/audio_start_gate.c"
                             "../minizip/ioapi.c" "../minizip/miniunz.c" "../minizip/audio_Unzip.c" "../minizip/mztools.c" "../minizip/unzip.c" "../minizip/zip.c"
                             "../http_download/http_download.c"
                             "../ota_handler/ota_handler.c"
                             "../agent/agent.c" "../agent/message.c"
                             "../config_bank/config_bank.c"
                             "../transaction/transaction_handle.c"
                             "../update_vocie/voice_update.c"
                             "../KalmanFilter/kalman_filter.c"
                       INCLUDE_DIRS "." "../transaction" "../app_process" "../wifi_ctrl" "../mqtt_ctrl" "../volume_ctrl" "../app_device" "../data_login" "../Battery" "../low_power" "../at_server" "../sound_box" "../factory" "../led" "../power_ctrl" "../audio_player" "../minizip" "../http_download" "../ota_handler" "../agent" "../config_bank" "../update_vocie" "../KalmanFilter"
                       REQUIRES esp_wifi esp_event esp_timer nvs_flash esp_netif driver esp_adc esp_http_server lwip spiffs
                                audio_pipeline audio_stream esp_peripherals
                                soundbox_input playlist battery_service wifi_service
                                esp-adf-libs coredump_upload_service console
                                softgain ota_service mqtt espressif__qrcode
                                esp_https_ota app_update
)

# Package SPIFFS tips directory into the 'storage' partition
spiffs_create_partition_image(storage ../spiffs FLASH_IN_PROJECT)

# Serve spiffs/config/vnpt_portal.html for the AP Wi-Fi config portal instead of
# the ADF web_portal component's default spiffs/config/index.html. That file is
# generated at boot (qr_portal_render()) from the VNPT.html template with the
# device-linking QR code substituted in.
idf_component_get_property(web_portal_lib web_portal COMPONENT_LIB)
if(web_portal_lib)
    target_compile_definitions(${web_portal_lib} PRIVATE WEB_PORTAL_INDEX_PATH="/spiffs/config/vnpt_portal.html")
endif()

# Optional preset helper: allow selecting a preset path via -DSOUNDBOX_PRESET
# Usage: idf.py -D SOUNDBOX_PRESET=box3 build
if(DEFINED SOUNDBOX_PRESET)
    if(SOUNDBOX_PRESET STREQUAL "box3")
        set(PRESET_PATH "${CMAKE_CURRENT_LIST_DIR}/../presets/sdkconfig.defaults.box3")
    elseif(SOUNDBOX_PRESET STREQUAL "soundbox_v1_0")
        set(PRESET_PATH "${CMAKE_CURRENT_LIST_DIR}/../presets/sdkconfig.defaults.soundbox_v1_0")
    else()
        set(PRESET_PATH "${SOUNDBOX_PRESET}")
    endif()
    message(STATUS "Using SDKCONFIG_DEFAULTS: ${PRESET_PATH}")
    # Export to the top-level cache so idf.py sees it (note: idf.py prefers CLI -D SDKCONFIG_DEFAULTS)
    set(SDKCONFIG_DEFAULTS "${PRESET_PATH}" CACHE STRING "sdkconfig defaults for this build" FORCE)
endif()

# Use a prebuilt bootloader binary (skip rebuilding) when CONFIG_APP_BUILD_BOOTLOADER is off.
# Pass the file path via: idf.py -D PREBUILT_BOOTLOADER=/abs/path/bootloader.bin flash
if(NOT CONFIG_APP_BUILD_BOOTLOADER)
    if(DEFINED PREBUILT_BOOTLOADER)
        message(STATUS "Soundbox: Using prebuilt bootloader: ${PREBUILT_BOOTLOADER} at offset ${CONFIG_BOOTLOADER_OFFSET_IN_FLASH}")
        # Register bootloader bin into the standard 'flash' target
        esptool_py_flash_target_image(flash bootloader ${CONFIG_BOOTLOADER_OFFSET_IN_FLASH} ${PREBUILT_BOOTLOADER})
    else()
        message(WARNING "APP_BUILD_BOOTLOADER is disabled but PREBUILT_BOOTLOADER not set; 'idf.py flash' won't flash bootloader.")
    endif()
endif()
