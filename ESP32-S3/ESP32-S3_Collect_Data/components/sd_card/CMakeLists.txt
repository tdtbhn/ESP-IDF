idf_component_register(SRCS "lib_sdcard.c"
                       INCLUDE_DIRS "."
                       REQUIRES driver fatfs sdmmc vfs esp_common log
                       WHOLE_ARCHIVE)
