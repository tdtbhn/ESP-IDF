#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Volume persistence
#define VOLUME_FILE_PATH     "/spiffs/config/volume.txt"
#define VOLUME_STEP          (1)
#define VOLUME_MIN           (1)
#define VOLUME_MAX           (5)

// Current logical volume level [VOLUME_MIN..VOLUME_MAX]
int volume_get(void);

// Load persisted volume from SPIFFS and apply softgain (call once after audio init)
void volume_load_apply(void);

// Clamp, apply softgain and persist the new level
void volume_apply_save(int new_vol);

// Play the voice prompt matching a (pre-clamp) level
void play_volume_level_prompt(int lvl);

#ifdef __cplusplus
}
#endif
