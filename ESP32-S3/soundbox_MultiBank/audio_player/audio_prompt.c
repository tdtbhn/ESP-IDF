#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <stdio.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "audio_idf_version.h"
#include "audio_player.h"
#include "soundbox_audio_res.h"
#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
#include "soc/clk_tree_defs.h"
#include "driver/i2s_std.h"
#include "driver/i2s_types.h"
#endif

#if (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0))
#ifndef I2S_CLK_SRC_DEFAULT
#define I2S_CLK_SRC_DEFAULT 0
#endif
#endif

static const char *TAG_AP = "AUDIO_PROMPT";

static bool play_uri_internal(const char *uri)
{
    // 只支持本地 SPIFFS 资源
    if (strstr(uri, "http://") == uri || strstr(uri, "https://") == uri) {
        ESP_LOGW(TAG_AP, "HTTP not supported in prompt player: %s", uri);
        return false;
    }
    return audio_player_play_sync(uri) == ESP_OK;
}

bool audio_prompt_play_uri(const char *uri)
{
    return play_uri_internal(uri);
}

void audio_prompt_speak_battery_percent(int percent)
{
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    play_uri_internal(RES_VOICE_BATTERY);
    play_uri_internal(RES_VOICE_IS);
    if (percent == 100) {
        play_uri_internal(RES_VOICE_D1);
        play_uri_internal(RES_VOICE_D0);
        play_uri_internal(RES_VOICE_D0);
    } else if (percent >= 10) {
        int tens = percent / 10;
        int ones = percent % 10;
        play_uri_internal(res_digit_path(tens));
        if (ones) play_uri_internal(res_digit_path(ones));
    } else {
        play_uri_internal(res_digit_path(percent));
    }
    play_uri_internal(RES_VOICE_PERCENT);
}

static void speak_digits(int value)
{
    if (value < 0) value = -value;
    if (value == 0) {
        play_uri_internal(RES_VOICE_D0);
        return;
    }
    int digits[12];
    int nd = 0;
    while (value > 0 && nd < 12) { digits[nd++] = value % 10; value /= 10; }
    for (int i = nd - 1; i >= 0; --i) play_uri_internal(res_digit_path(digits[i]));
}

void audio_prompt_speak_number_digits(int value)
{
    speak_digits(value);
}

void audio_prompt_speak_transaction_amount(int amount)
{
    char path[128];
    snprintf(path, sizeof(path), RES_BASE_AMOUNT_COMB "/%d.amr", amount);
    struct stat st;
    if (stat(path, &st) == 0) {
        play_uri_internal(path);
        return;
    }
    play_uri_internal(RES_VOICE_AMOUNT);
    speak_digits(amount);
}
