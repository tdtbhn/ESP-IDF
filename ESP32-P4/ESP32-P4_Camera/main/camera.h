/*
 * MIPI-CSI camera capture with hardware JPEG encoding.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Bring up the CSI + ISP pipeline and the JPEG encoder, and start streaming.
 *
 * @param sccb_bus I2C bus the sensor sits on, from cam_check_sccb()
 */
esp_err_t camera_init(i2c_master_bus_handle_t sccb_bus);

/**
 * @brief Grab the next frame and return it JPEG-encoded.
 *
 * Holds an internal lock until camera_release_frame() is called, so the
 * returned buffer stays valid while you send it. Every successful call must be
 * paired with camera_release_frame().
 */
esp_err_t camera_get_frame(uint8_t **jpeg, size_t *jpeg_len);

/** @brief Release the buffer returned by camera_get_frame(). */
void camera_release_frame(void);

/** @brief Frame dimensions the sensor is running at. */
void camera_get_size(uint32_t *width, uint32_t *height);

#ifdef __cplusplus
}
#endif
