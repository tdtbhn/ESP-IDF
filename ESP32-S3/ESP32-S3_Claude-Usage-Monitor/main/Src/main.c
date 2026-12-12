#include "esp_log.h"
#include "app_time.h"
#include "app_ui.h"
#include "claude_usage.h"
#include "my_wifi.h"

static const char *TAG = "main";

void app_main(void)
{
    app_ui_start();

    /* Loads the saved networks and reconnects on its own from here on, wherever the board is. */
    if (my_wifi_start() != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init failed - no data will be fetched");
        return;
    }
    app_time_start();      /* SNTP: clock + valid dates for TLS */
    claude_usage_start();  /* polls the usage API whenever Wi-Fi and the clock are up */
}
