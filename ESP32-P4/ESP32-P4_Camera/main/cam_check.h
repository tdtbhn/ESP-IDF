/*
 * SCCB-level connection check for the camera module.
 */

#pragma once

#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Scan the SCCB bus and verify an OV5647 is on the other end.
 *
 * Tries the configured SCL/SDA pins first, then the alternates, and reads the
 * sensor chip ID once something answers. Everything is logged.
 *
 * @return the I2C bus handle to hand to camera_init(), or NULL if no working
 *         camera was found. The caller does not own the handle.
 */
i2c_master_bus_handle_t cam_check_sccb(void);

#ifdef __cplusplus
}
#endif
