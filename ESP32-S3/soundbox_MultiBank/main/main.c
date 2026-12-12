#include "sdkconfig.h"
#include "nvs_flash.h"
#include "esp_event.h"
#include "esp_err.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "driver/gpio.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "esp_peripherals.h"
#include "periph_spiffs.h"
#include "board.h"
#include "audio_hal.h"

#include "soundbox_buttons.h"
#include "soundbox_app.h"
#include "battery_charger.h"
#include "factory.h"
#include "dev_info.h"
#include "led_task.h"
#include "power_ctrl.h"
#include "audio_player.h"
#include "board_def.h"

#include "app_device.h"
#include "app_process.h"
#include "data_login.h"
#include "volume_ctrl.h"
#include "wifi_tcp.h"
#include "audio_PlayMP3.h"
#include "transaction_handle.h"
#include  "audio_Unzip.h"
#include "voice_update.h"
#include "factory_cmds.h"
#include "factory_core.h"

static const char *TAG = "SOUNDBOX_MAIN";

static audio_board_handle_t s_board = NULL;
// Shared with factory_core so factory mode can process button events.
QueueHandle_t btn_q = NULL;
uint8_t voice_general_have_set = 0;

static audio_voice_region_t region_from_string(const char *r)
{
    if (r) {
        if (strcasecmp(r, "central") == 0) return AUDIO_VOICE_REGION_CENTRAL;
        if (strcasecmp(r, "south") == 0) return AUDIO_VOICE_REGION_SOUTH;
    }
    return AUDIO_VOICE_REGION_NORTH;
}

// Audio player power hook: enable/disable PA at proper time
static void amp_codec_power(bool on)
{
    // Prefer board HAL when available
    if (s_board && s_board->audio_hal) {
        audio_hal_enable_pa(s_board->audio_hal, on);
        return;
    }
}

void app_main(void)
{
    power_off_flag_t offFlag = POWER_OFF_FLAG_UNKNOWN;
    bool p_keystate = false;
    bool softoffflag = false;
    char sw_ver[32] = {0};

    // esp_log_level_set("*", ESP_LOG_WARN);
    // esp_log_level_set(TAG, ESP_LOG_INFO);
    // esp_log_level_set("APP_PROCESS", ESP_LOG_INFO);
    // esp_log_level_set("WIFI_CTRL", ESP_LOG_INFO);
    // esp_log_level_set("VOLUME_CTRL", ESP_LOG_INFO);
    // esp_log_level_set("APP_DEVICE", ESP_LOG_INFO);
    // esp_log_level_set("OTA_HANDLER", ESP_LOG_INFO);
    // esp_log_level_set("[MY_MQTT]", ESP_LOG_INFO);
    // esp_log_level_set("DATA_LOGIN",ESP_LOG_INFO);
    // esp_log_level_set("AGENT",ESP_LOG_INFO);
    // esp_log_level_set("WIFI_TCP",ESP_LOG_INFO);
    // esp_log_level_set("AUDIO_UNZIP",ESP_LOG_INFO);
    // esp_log_level_set("VOICE_UPDATE",ESP_LOG_INFO);
    // esp_log_level_set("HTTP",ESP_LOG_INFO);

    gpio_install_isr_service(0);
    power_ctrl_init(BUTTON_POWER_ID, true /*active low*/, GPIO_POWER_HOLD);

    p_keystate = get_power_status();

    // NVS
    ESP_ERROR_CHECK(nvs_flash_init());

    // Initialize TCP/IP/LwIP (required before creating default netifs)
    ESP_ERROR_CHECK(esp_netif_init());

    // Peripherals set
    esp_periph_config_t periph_cfg = DEFAULT_ESP_PERIPH_SET_CONFIG();
    esp_periph_set_handle_t set = esp_periph_set_init(&periph_cfg);

    // Mount SPIFFS
    periph_spiffs_cfg_t spiffs_cfg = {
        .root = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true
    };
    esp_periph_handle_t spiffs = periph_spiffs_init(&spiffs_cfg);
    esp_periph_start(set, spiffs);
    while (!periph_spiffs_is_mounted(spiffs)) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    // Create config dir if missing
    mkdir("/spiffs/config", 0775);

    offFlag = appGetPoweroffFlag();
    appSetPoweroffFlag(POWER_OFF_FLAG_UNKNOWN);
    config_manager_init();
    // Nap SN/client_id da provision tu NVS vao cache RAM (g_dev_info).
    // Thieu buoc nay thi _get_device_sn()/app_device_sn() luon rong sau
    // moi lan reboot (ke ca reboot do OTA), du SN van con trong NVS.
    _init_device_info();
    if(_get_device_sn()[0] == '\0'){
        ESP_LOGW(TAG, "Device SN is empty, setting default SN");
    }
    else
    {
        ESP_LOGI(TAG, "Device SN set successfully: %s", _get_device_sn());
    }
    led_task_start(RGB_LED_R_GPIO, RGB_LED_G_GPIO, RGB_LED_B_GPIO, true);

    if (p_keystate && offFlag == POWER_OFF_FLAG_CHARGE) {
        softoffflag = true;
    }
    app_process_set_softoff(softoffflag);
    if (softoffflag) {
        led_task_post(LED_EVT_SOFT_OFF_ENTER);
    }
    ESP_LOGI(TAG, "p_keystate[%d],offFlag[%d]", p_keystate, offFlag);
    ESP_LOGI(TAG, "Boot state: softoff=%d factory=%d", softoffflag, factory_core_is_active());

    esp_periph_set_change_waiting_time(set, 200);

    // Init audio board and start codec
    s_board = audio_board_init();
    audio_hal_ctrl_codec(s_board->audio_hal, AUDIO_HAL_CODEC_MODE_DECODE, AUDIO_HAL_CTRL_START);
    volume_load_apply();

    // Register power hook for unified audio player
    audio_player_set_power_hook(amp_codec_power);
    audio_player_init();
    audio_player_set_speed(1.0f);

    // Queues
    app_process_init();
    btn_q = xQueueCreate(12, sizeof(sb_btn_msg_t));
    get_data_login();
    Audio_SetVoiceRegion(region_from_string(g_data_login.voiceRegion));

    // Battery + Charger + NTC 统一模块
    battery_init(battery_event_forward_cb, NULL);

    // Start buttons.
    // SRS muc 4.1: moi thao tac "an giu" deu la ~3s (bat/tat nguon, vao che do
    // Wi-Fi bang (+), cau hinh giong doc bang FUNC, to hop reset factory).
    ESP_LOGI(TAG, "Starting button subsystem with long-press threshold=%d ms", 3000);
    soundbox_buttons_start(set, btn_q, 3000);

    // Factory mode starts its own button processing and stays in the AT loop.
    factory_cmds_init();
    factory_core_check_and_start("/spiffs/.factory_mode");

    // No factory flag: start normal application processing once.
    app_process_start(btn_q);

    app_device_init();
    // get_app_softerware_version(sw_ver);
    ESP_LOGI(TAG, "Soundbox initialized SW: %s SN: %s IMEI: %s", VERSION_FIRMWARE, app_device_sn(), app_device_imei());

    vTaskDelay(500 / portTICK_PERIOD_MS);
    power_hold_set(true);


    if(!state_off)
    {
        print_data_login();
        audio_unzip_startup(); // DAV unzip Audio 3 miền

        if(strcmp(g_data_login.brandName, "default") != 0)
        {
            audio_unzip_multibank(g_data_login.brandName); // DAV unzip Audio 3 miền
        }
        else
        {
            ESP_LOGW(TAG, "Brand name is default, skipping multibank unzip");
        }
        /* Va le tung file voice tu /spiffs/voice_VNPT.zip. Phai chay SAU hai
         * buoc giai nen o tren vi chung ghi de ca thu muc voice. */
        VoiceUpdate_Startup();

        volume_apply_save(g_data_login.volume);
        /* Doc luon o day de quy version cu ("Audio_Multibank_V1.0") ve chuan
         * moi va nap cache TRUOC khi loa bat dau phat: sau do task MQTT chi cho
         * fs_guard vai tram ms nen co the roi vao luc dang phat va phai dung
         * cache. */
        ESP_LOGI(TAG, "brandName=%s voiceVersion=%s voiceGeneralVersion=%s voiceRegion=%s",
                 g_data_login.brandName, g_data_login.voiceVersion,
                 Audio_ReadVersion(AUDIO_VERSION_FILE), g_data_login.voiceRegion);

        PlayMP3File("on.mp3");
        /* Nap lich su giao dich da luu vao buffer RAM cua module transaction
         * de tinh nang xem lich su bang phim bam dung duoc ngay sau boot. */
        if (get_transactionFromfile() == 0) {
            ESP_LOGI(TAG, "Loaded %d saved transaction(s)", get_numTransactions());
        } else {
            ESP_LOGI(TAG, "No saved transactions yet");
        }
        esp_err_t wifi_err = wifi_tcp_start_task(app_device_sn());
        if (wifi_err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot start WiFi/TCP task: %s", esp_err_to_name(wifi_err));
        }
    }
}
