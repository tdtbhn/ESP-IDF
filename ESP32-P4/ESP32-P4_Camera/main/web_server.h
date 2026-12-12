/*
 * MJPEG-over-HTTP server.
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the web server on port 80.
 *
 * Routes:
 *   /        viewer page
 *   /stream  multipart/x-mixed-replace MJPEG stream
 *   /jpg     single JPEG snapshot
 */
esp_err_t web_server_start(void);

#ifdef __cplusplus
}
#endif
