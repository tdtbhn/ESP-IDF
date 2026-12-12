#include "audio_PlayMP3.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "audio_player.h"
#include "audio_hal.h"
#include "board.h"
#include "board_pins_config.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "AUDIO_PLAY_MP3";
static audio_voice_region_t s_voice_region = AUDIO_VOICE_REGION_NORTH;

/*============= DAV Test Battery  ===============*/
#define BATTERY_AUDIO_FILE_COUNT  3
#define BATTERY_URI_LIST_SIZE     384
/* Bac % pin doc ra: 5 chu khong phai 10, dung bang bac ma
 * battery_percent_from_mv() sinh ra. Khong con bang tra ten file vi ca 21 muc
 * (0,5,...,100) deu co san file "<n>.mp3" trong /spiffs/<mien>_general. */
#define BATTERY_VOICE_STEP        5
/*===========================================*/

/*============================= DAV Test APP Wifi TCP ===================================*/
/*
 * Prepare the codec once with PA disabled. Keeping codec enable stable avoids
 * recreating a DC transient immediately before every MP3 file.
 */
#define AUDIO_MP3_CODEC_PRECHARGE_MS  100

static audio_board_handle_t s_mp3_board = NULL;
static bool s_mp3_player_initialized = false;
static bool s_mp3_codec_ready = false;

static void audio_mp3_gpio_set(int gpio_num, int level)
{
    if (gpio_num < 0) {
        return;
    }

    gpio_hold_dis((gpio_num_t)gpio_num);
    gpio_set_level((gpio_num_t)gpio_num, level);
    gpio_hold_en((gpio_num_t)gpio_num);
}

static bool audio_mp3_has_discrete_power_gpio(void)
{
    return get_pa_enable_gpio() >= 0 && get_reset_codec_gpio() >= 0;
}

static void audio_mp3_prepare_codec(void)
{
    if (s_mp3_codec_ready || !audio_mp3_has_discrete_power_gpio()) {
        return;
    }

    audio_mp3_gpio_set(get_pa_enable_gpio(), 0);
    audio_mp3_gpio_set(get_reset_codec_gpio(), 1);
    vTaskDelay(pdMS_TO_TICKS(AUDIO_MP3_CODEC_PRECHARGE_MS));
    s_mp3_codec_ready = true;
    ESP_LOGI(TAG, "Codec precharged for %d ms; PA remains off",
             AUDIO_MP3_CODEC_PRECHARGE_MS);
}

static void audio_mp3_power_hook(bool on)
{
    if (!s_mp3_board || !s_mp3_board->audio_hal) {
        return;
    }

    if (!audio_mp3_has_discrete_power_gpio()) {
        audio_hal_enable_pa(s_mp3_board->audio_hal, on);
        return;
    }

    audio_mp3_prepare_codec();
    audio_mp3_gpio_set(get_pa_enable_gpio(), on ? 1 : 0);

    /* Do not reset the codec here. Only PA is toggled between MP3 files. */
}

esp_err_t Audio_PlayMP3Init(void)
{
    if (s_mp3_player_initialized) {
        return ESP_OK;
    }

    s_mp3_board = audio_board_get_handle();
    if (!s_mp3_board || !s_mp3_board->audio_hal) {
        ESP_LOGE(TAG, "Audio board is not initialized");
        return ESP_ERR_INVALID_STATE;
    }

    audio_player_set_power_hook(audio_mp3_power_hook);
    esp_err_t ret = audio_player_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot initialize shared audio player: %s",
                 esp_err_to_name(ret));
        return ret;
    }

    if (audio_mp3_has_discrete_power_gpio()) {
        audio_mp3_prepare_codec();
    } else {
        audio_hal_enable_pa(s_mp3_board->audio_hal, false);
    }

    s_mp3_player_initialized = true;
    return ESP_OK;
}
/*================================================================*/

static const char *voice_region_name(audio_voice_region_t region)
{
    switch (region) {
        case AUDIO_VOICE_REGION_NORTH:
            return "north";
        case AUDIO_VOICE_REGION_CENTRAL:
            return "central";
        case AUDIO_VOICE_REGION_SOUTH:
            return "south";
        default:
            return NULL;
    }
}

static bool is_default_voice(const char *audio_file_name)
{
    static const char *const default_voices[] = {
        "No9.mp3", "on.mp3", "off.mp3", "r.mp3"
    };

    for (size_t i = 0; i < sizeof(default_voices) / sizeof(default_voices[0]); ++i) {
        if (strcasecmp(audio_file_name, default_voices[i]) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_http_uri(const char *uri)
{
    return strncmp(uri, "http://", strlen("http://")) == 0 ||
           strncmp(uri, "https://", strlen("https://")) == 0;
}

static bool has_mp3_extension(const char *audio_file_name)
{
    const char *extension = strrchr(audio_file_name, '.');
    return extension != NULL && strcasecmp(extension, ".mp3") == 0;
}

static bool audio_voice_file_exists(const char *path)
{
    struct stat file_info;

    return path != NULL && stat(path, &file_info) == 0 &&
           S_ISREG(file_info.st_mode) && file_info.st_size > 0;
}

esp_err_t Audio_SetVoiceRegion(audio_voice_region_t region)
{
    if (voice_region_name(region) == NULL) {
        ESP_LOGE(TAG, "Invalid voice region: %d", (int)region);
        return ESP_ERR_INVALID_ARG;
    }

    s_voice_region = region;
    ESP_LOGI(TAG, "Voice region: %s", voice_region_name(region));
    return ESP_OK;
}

audio_voice_region_t Audio_GetVoiceRegion(void)
{
    return s_voice_region;
}

esp_err_t Audio_ParseMP3Path(const char *audio_file_name,
                             audio_voice_region_t region,
                             char *path,
                             size_t path_size)
{
    const char *region_name = voice_region_name(region);
    if (audio_file_name == NULL || audio_file_name[0] == '\0' ||
        path == NULL || path_size == 0 || region_name == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* PlayMP3File chi nhan ten file, khong nhan duong dan tu ben ngoai. */
    if (strchr(audio_file_name, '/') != NULL || strchr(audio_file_name, '\\') != NULL ||
        !has_mp3_extension(audio_file_name)) {
        return ESP_ERR_INVALID_ARG;
    }

    int length;
    if (is_default_voice(audio_file_name)) {
        length = snprintf(path, path_size,
                          "/spiffs/voice_multibank/voice_multibank_%s/%s",
                          region_name, audio_file_name);
        if (length < 0 || (size_t)length >= path_size) {
            return ESP_ERR_INVALID_SIZE;
        }

        if (audio_voice_file_exists(path)) {
            ESP_LOGI(TAG, "Use multibank voice: %s", path);
            return ESP_OK;
        }

        ESP_LOGD(TAG, "Multibank voice not found, use regional default: %s",
                 audio_file_name);
        length = snprintf(path, path_size, "/spiffs/%s_default/%s",
                          region_name, audio_file_name);
    } else {
        length = snprintf(path, path_size, "/spiffs/%s_general/%s",
                          region_name, audio_file_name);
    }
    if (length < 0 || (size_t)length >= path_size) {
        return ESP_ERR_INVALID_SIZE;
    }

    return ESP_OK;
}

esp_err_t Audio_PlayMP3File(const char *audio_file_name)
{
    char play_path[256];

    if (audio_file_name == NULL || audio_file_name[0] == '\0') {
        ESP_LOGE(TAG, "Audio file name is NULL or empty");
        return ESP_ERR_INVALID_ARG;
    }

    /*============================= DAV Test APP Wifi TCP ===================================*/
    esp_err_t ret = Audio_PlayMP3Init();
    if (ret != ESP_OK) {
        return ret;
    }
    /*================================================================*/

    ret = Audio_ParseMP3Path(audio_file_name, s_voice_region,
                             play_path, sizeof(play_path));
    if (ret != ESP_OK) {
        if (is_http_uri(audio_file_name)) {
            ESP_LOGE(TAG, "HTTP/HTTPS is not supported: %s", audio_file_name);
            return ESP_ERR_NOT_SUPPORTED;
        }
        ESP_LOGE(TAG, "Invalid MP3 file name: %s", audio_file_name);
        return ret;
    }

    ESP_LOGI(TAG, "Play MP3: %s", play_path);
    ret = audio_player_play_sync(play_path);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to play %s: %s", play_path, esp_err_to_name(ret));
    }

    return ret;
}

/*============= DAV Test Battery  ===============*/
static esp_err_t battery_percent_sequence(const char *network_file, int percent,
                                          char *uri_list, size_t uri_list_size)
{
    if (percent < 0 || percent > 100) {
        ESP_LOGE(TAG, "Invalid battery percent: %d", percent);
        return ESP_ERR_INVALID_ARG;
    }

    /* Bao muc pin theo tung bac 5%: 75, 80, 85, 90, 95, 100... battery_get_percent()
     * da tra ve boi cua 5 san nen phep cat duoi chi la luoi an toan cho nguoi goi
     * truyen vao gia tri le. */
    int mapped_percent = (percent / BATTERY_VOICE_STEP) * BATTERY_VOICE_STEP;
    char percent_file[16];
    snprintf(percent_file, sizeof(percent_file), "%d.mp3", mapped_percent);

    const char *audio_files[1 + BATTERY_AUDIO_FILE_COUNT];
    size_t file_count = 0;
    if (network_file && network_file[0]) {
        audio_files[file_count++] = network_file;
    }
    audio_files[file_count++] = NO20;
    audio_files[file_count++] = percent_file;
    audio_files[file_count++] = "phan_tram.mp3";

    size_t uri_length = 0;
    audio_voice_region_t region = Audio_GetVoiceRegion();

    for (size_t i = 0; i < file_count; ++i) {
        char path[128];
        esp_err_t ret = Audio_ParseMP3Path(audio_files[i], region, path, sizeof(path));
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Cannot resolve battery audio file %s",
                     audio_files[i]);
            return ret;
        }

        int length = snprintf(uri_list + uri_length,
                              uri_list_size - uri_length,
                              "%s%s", i == 0 ? "" : ",", path);
        if (length < 0 || (size_t)length >= uri_list_size - uri_length) {
            ESP_LOGE(TAG, "Battery audio URI list is too long");
            return ESP_ERR_INVALID_SIZE;
        }
        uri_length += (size_t)length;
    }

    ESP_LOGI(TAG, "Battery percent %d%% mapped to %d%%", percent, mapped_percent);
    return ESP_OK;
}

esp_err_t Audio_PlayMP3BatteryPercent(int percent)
{
    esp_err_t ret = Audio_PlayMP3Init();
    if (ret != ESP_OK) {
        return ret;
    }

    char uri_list[BATTERY_URI_LIST_SIZE] = {0};
    ret = battery_percent_sequence(NULL, percent, uri_list, sizeof(uri_list));
    if (ret != ESP_OK) {
        return ret;
    }
    return audio_player_play_path_sequence_sync(uri_list);
}

esp_err_t Audio_PlayMP3NetworkStatusAndBattery(const char *network_file, int percent)
{
    if (network_file == NULL || network_file[0] == '\0') {
        ESP_LOGE(TAG, "Network status file is NULL or empty");
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret = Audio_PlayMP3Init();
    if (ret != ESP_OK) {
        return ret;
    }

    char uri_list[BATTERY_URI_LIST_SIZE] = {0};
    ret = battery_percent_sequence(network_file, percent, uri_list, sizeof(uri_list));
    if (ret != ESP_OK) {
        /* Pin loi khong duoc keo tin hieu mang theo: van phat rieng file mang
         * de giu hanh vi nhu truoc khi gop (Audio_PlayMP3File luon phat du
         * pin co hop le hay khong). */
        ESP_LOGW(TAG, "Battery part invalid, phat rieng tin hieu mang");
        return Audio_PlayMP3File(network_file);
    }
    return audio_player_play_path_sequence_sync(uri_list);
}
/*===========================================*/

void PlayMP3File(const char *audio_file_name)
{
    (void)Audio_PlayMP3File(audio_file_name);
}
