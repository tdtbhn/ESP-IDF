#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"

#include "audio_player.h"
#include "fs_guard.h"
#include "soundbox_audio_res.h"
#include "volume_ctrl.h"

static const char *TAG = "VOLUME_CTRL";

// Logical volume level 1..5
static int s_volume = 4; // default level per SRS (mức 4)

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// 5 discrete steps, level->percent (giữ nguyên biên 4%..66% của thang cũ)
// static const uint8_t s_vol_map[VOLUME_MAX] = {5, 10, 25, 35, 45};
static const uint8_t s_vol_map[VOLUME_MAX] = {8, 12, 14, 16, 24};

int volume_get(void)
{
    return s_volume;
}

void volume_apply_save(int new_vol)
{
    s_volume = clampi(new_vol, VOLUME_MIN, VOLUME_MAX);
    int idx = clampi(s_volume, VOLUME_MIN, VOLUME_MAX) - VOLUME_MIN;
    int percent = s_vol_map[idx];
    ESP_LOGI(TAG, "Applying volume level %d (percent=%d)", s_volume, percent);
    audio_player_set_softgain_percent(percent);
    // process_task 不允许在 fs_guard 上无限等待：超时则跳过本次持久化
    if (!fs_guard_take_timeout(pdMS_TO_TICKS(2000))) {
        ESP_LOGW(TAG, "fs_guard busy, skip persisting volume (vol=%d)", s_volume);
        return;
    }
    mkdir("/spiffs/config", 0775);
    // persist
    FILE *f = fopen(VOLUME_FILE_PATH, "w");
    if (f) {
        fprintf(f, "%d\n", s_volume);
        fclose(f);
    } else {
        ESP_LOGW(TAG, "Failed to save volume to %s", VOLUME_FILE_PATH);
    }
    fs_guard_give();
}

void volume_load_apply(void)
{
    int vol = s_volume;
    fs_guard_take();
    FILE *f = fopen(VOLUME_FILE_PATH, "r");
    if (f) {
        if (fscanf(f, "%d", &vol) != 1) {
            vol = s_volume;
        }
        fclose(f);
    }
    fs_guard_give();
    s_volume = clampi(vol, VOLUME_MIN, VOLUME_MAX);
    int idx = clampi(s_volume, VOLUME_MIN, VOLUME_MAX) - VOLUME_MIN;
    int percent = s_vol_map[idx];
    audio_player_set_softgain_percent(percent);
    ESP_LOGI(TAG, "Volume set to %d", s_volume);
}

void play_volume_level_prompt(int lvl)
{
    // char path[64];
    if (lvl > VOLUME_MAX){
        //audio_player_play_asyncTTS_ID_VOLUME_MAX, false);
        // snprintf(path, sizeof(path), "/spiffs/resource/en/%s.mp3", TTS_ID_VOLUME_MAX);
    }else if (lvl < VOLUME_MIN){
        //audio_player_play_asyncTTS_ID_VOLUME_MIN, false);
        // snprintf(path, sizeof(path), "/spiffs/resource/en/%s.mp3", TTS_ID_VOLUME_MIN);
    }else{
        //audio_player_play_asyncTTS_ID_VOLUME_UP, false);
        // snprintf(path, sizeof(path), "/spiffs/resource/en/%s.mp3", s_vol_map_tts[lvl]);
    }
    // 播放提示音量等级，使用异步以免阻塞
}
