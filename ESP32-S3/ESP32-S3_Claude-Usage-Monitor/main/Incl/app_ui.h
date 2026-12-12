/*
 * UI task: runs LVGL with the SquareLine screens (ui_Main, ui_WifiSetup) and connects them to
 * the Wi-Fi manager (my_wifi). All LVGL calls happen in this one task; other tasks only talk
 * to it through my_wifi's thread-safe status snapshot.
 */
#pragma once

#ifdef __cplusplus
extern "C"
{
#endif

    /** @brief Creates the LVGL task (Core 1, priority 2). Call my_wifi_start() separately. */
    void app_ui_start(void);

#ifdef __cplusplus
}
#endif
